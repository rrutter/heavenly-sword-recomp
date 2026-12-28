/* Native call trees for WWS job modules: the dispatcher and the checker.
 *
 * scripts/spu_native_tree_jm.py turns a function of a lifted job module and
 * everything it calls into ONE native C function (same lifter statements, same
 * order, registers as C locals). scripts/spu_jobnt_hooks.py puts a hook at the top
 * of the lifted function; the hook lands here.
 *
 * First user: the visibility-culling ("clipper") job, module 42DDB402, worker
 * function 0x57B8 = 94% of a job. On the PS5 the render build spins ~3 ms a frame
 * waiting for 29 of these jobs; the lifted worker pays a full register save and
 * reload at each of its dozens of calls per object, the tree pays none.
 *
 *   HS_CLIP_NATIVE=0   the lifted job, as before (the switch back)
 *   HS_CLIP_NATIVE=1   the native tree
 *   HS_CLIP_NATIVE=2   check: run the native tree, then put registers and local
 *                      store back and run the lifted function on the same input;
 *                      compare all 128 registers and all 256 KB byte for byte.
 *                      The lifted result is the one the game uses.
 *                      HS_CLIP_NATIVE_EVERY=N checks every Nth call (default 1),
 *                      the others run lifted.
 *
 *   HS_CLIP_NATIVE=3   the native tree with the hand-written kernel (port/ext/
 *                      hs_clip_kernel.h; a tree generated with --fast). The kernel
 *                      keeps only what the SPU ABI lets its caller use, so:
 *   HS_CLIP_NATIVE=4   check of 3 at the worker's INTERFACE: as 2, but compared are
 *                      the link register, the stack pointer, the result ($3), the
 *                      callee-saved registers ($80-$127) and all of local store
 *                      except the worker's own dead stack (HS_JOBNT_STACK bytes below
 *                      its stack pointer). The lifted result is the one kept.
 *
 * The double run is sound for the clipper worker because it only READS game
 * memory (two DMA list gets) and its two manager calls (allocate / free a DMA
 * tag) are balanced and deterministic; the output put is made by the job's main
 * after the worker returned. A root with other side effects must not be checked
 * this way.
 *
 * Unset = the build's default: HS_JOBNT_DEFAULT (0 until it has been played on).
 * Built with the job modules' own flags (port/cmake/hs_spu_extra.cmake). */
#include "spu_context.h"
#include "hs_init_wait.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(__x86_64__) || defined(_M_X64)
#  include <x86intrin.h>
#endif

#if defined(_MSC_VER) && !defined(__clang__)
#  error needs clang
#endif
#if defined(_MSC_VER)
#  define JN_TLS __declspec(thread)
#else
#  define JN_TLS __thread
#endif
/* One copy per module: hs_jobnt_bs.c includes this file with its own names
 * (JN_ENV, JN_TAG, JN_WHAT and the exported symbols renamed). */
#ifndef JN_ENV
#  define JN_CLIP_INPUT_DIAG 1       /* the clipper copy only (hs_jobnt_bs.c sets JN_ENV first) */
#  define JN_CLIP_EXACT_TREE nt_aff836ee_057B8_exact   /* port/ext/hs_clip_tree_exact.c */
#  define JN_ENV  "HS_CLIP_NATIVE"
#  define JN_TAG  "clip-native"
#  define JN_WHAT "visibility-culling job"
#  define JN_XFER_CHECK 1            /* check modes: both runs' transfers compared; a get whose source changed between the runs is not judged */
#endif
#ifndef HS_JOBNT_DEFAULT
#  define HS_JOBNT_DEFAULT 0
#endif

#ifndef HS_JOBNT_STACK
#  define HS_JOBNT_STACK 8192u       /* the clipper worker's frames: 2480 + at most 1840, and room */
#endif

int hs_jobnt_fast;                   /* read by a tree generated with --fast */
#ifdef JN_CLIP_INPUT_DIAG
int hs_clip_kcheck;                  /* HS_CLIP_KCHECK=1: port/ext/hs_clip_kernel.h checks each kernel call */
int hs_clip_kframe_off;              /* HS_CLIP_KFRAME=0: the kernel leaves its frame unwritten (before 12-15) */
#endif
unsigned long long hs_jobnt_fast_miss;   /* a hand-written callee's precondition failed (no lock: approximate) */
static int g_mode = -1;
/* HS_CLIP_NATIVE_AB=<secs> (flight 110): an A/B in one session, the native job and the lifted
 * one in turns of <secs> seconds ([clip-native] on|off), so a flight's FPS splits by state.
 * Both are exact, so a switch between two jobs changes nothing the game can see. */
static int g_ab;
static int g_ab_last = -1;
/* <JN_ENV>_SKIP=<hex root> (flight 132): that root is never taken natively, so the lifted
 * function runs and the roots it calls are taken instead. HS_ANIM_NATIVE_SKIP=D7E0 on a tree
 * built with roots D7E0 + 10EE8 is flight 129's job: the lifted job with the keyframe
 * sampler 0x10EE8 native (kernel + key cache), without rebuilding the tree. */
static unsigned g_skip_root, g_skip_root2;   /* <JN_ENV>_SKIP2: a second root that stays lifted */
/* <JN_ENV>_TIME=<hex root>: a stopwatch on that root's native calls (processor ticks), shown
 * in the report: for timing one function with a switch of its own on and off. */
static unsigned g_time_root;
static unsigned long long g_time_ticks[2], g_time_calls[2];        /* [0] native, [1] lifted (a root that JN_ROOT_LIFTED keeps lifted) */
/* differences by root (the first four roots that had one): a check of several roots at once
 * says which root each difference belongs to, beyond the 16 that are printed */
static unsigned g_bad_root[4];
static unsigned long long g_bad_n[4];
#if defined(__x86_64__) || defined(_M_X64)
static JN_TLS unsigned long long t_time_ticks[2];
static JN_TLS unsigned t_time_calls[2];
static void time_add(int which, unsigned long long d)        /* per thread, handed over every 64 calls */
{
    t_time_ticks[which] += d;
    if (++t_time_calls[which] < 64) return;
    __atomic_fetch_add(&g_time_ticks[which], t_time_ticks[which], __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_time_calls[which], t_time_calls[which], __ATOMIC_RELAXED);
    t_time_ticks[which] = 0; t_time_calls[which] = 0;
}
#endif
#if defined(JN_FSPECIAL) && (defined(__x86_64__) || defined(_M_X64))
/* Float specials of the module's native floats (a test build): per native root call and
 * between the calls, by kind: a reciprocal estimate of exponent 255 (the module's counter),
 * MXCSR invalid, MXCSR overflow. Mode 1 only. */
#include <xmmintrin.h>
uint32_t wwsjob_native_job_seq(spu_context* ctx);
static unsigned g_fs_root[6];
static unsigned long long g_fs_in[6][3], g_fs_calls[6], g_fs_out[3], g_fs_gaps, g_fs_jobs;
static JN_TLS unsigned t_fs_cnt; static JN_TLS uint32_t t_fs_seq; static JN_TLS int t_fs_have;
static void fs_before(spu_context* ctx)
{
    const unsigned csr = _mm_getcsr(), cnt = JN_FSPECIAL;
    const uint32_t seq = wwsjob_native_job_seq(ctx);
    if (!t_fs_have || seq != t_fs_seq) {             /* a new job: the flags may be another module's */
        t_fs_have = 1; t_fs_seq = seq; __atomic_fetch_add(&g_fs_jobs, 1, __ATOMIC_RELAXED);
        if (cnt != t_fs_cnt) __atomic_fetch_add(&g_fs_out[0], 1, __ATOMIC_RELAXED);
    } else {
        __atomic_fetch_add(&g_fs_gaps, 1, __ATOMIC_RELAXED);
        if (cnt != t_fs_cnt) __atomic_fetch_add(&g_fs_out[0], 1, __ATOMIC_RELAXED);
        if (csr & 0x01u) __atomic_fetch_add(&g_fs_out[1], 1, __ATOMIC_RELAXED);
        if (csr & 0x08u) __atomic_fetch_add(&g_fs_out[2], 1, __ATOMIC_RELAXED);
    }
    if (csr & 0x3Fu) _mm_setcsr(csr & ~0x3Fu);
    t_fs_cnt = cnt;
}
static void fs_after(unsigned addr)
{
    const unsigned csr = _mm_getcsr(), cnt = JN_FSPECIAL;
    int i = 0;
    for (; i < 5; i++) { unsigned r0 = 0;
        if (g_fs_root[i] == addr || __atomic_compare_exchange_n(&g_fs_root[i], &r0, addr, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED) || r0 == addr) break; }
    __atomic_fetch_add(&g_fs_calls[i], 1, __ATOMIC_RELAXED);
    if (cnt != t_fs_cnt) __atomic_fetch_add(&g_fs_in[i][0], 1, __ATOMIC_RELAXED);
    if (csr & 0x01u) __atomic_fetch_add(&g_fs_in[i][1], 1, __ATOMIC_RELAXED);
    if (csr & 0x08u) __atomic_fetch_add(&g_fs_in[i][2], 1, __ATOMIC_RELAXED);
    if (csr & 0x3Fu) _mm_setcsr(csr & ~0x3Fu);
    t_fs_cnt = cnt;
}
static void fs_report(void)
{
    fprintf(stderr, "[" JN_TAG "] float specials: %llu jobs; between the root calls (%llu gaps): estimate %llu, invalid %llu, overflow %llu\n",
            g_fs_jobs, g_fs_gaps, g_fs_out[0], g_fs_out[1], g_fs_out[2]);
    for (int i = 0; i < 6; i++) if (g_fs_calls[i])
        fprintf(stderr, "[" JN_TAG "]   inside root 0x%05X (%llu calls): estimate %llu, invalid %llu, overflow %llu\n",
                g_fs_root[i], g_fs_calls[i], g_fs_in[i][0], g_fs_in[i][1], g_fs_in[i][2]);
}
#  define JN_FS_BEFORE(ctx) fs_before(ctx)
#  define JN_FS_AFTER(addr) fs_after(addr)
#  define JN_FS_REPORT()    fs_report()
#else
#  define JN_FS_BEFORE(ctx) ((void)0)
#  define JN_FS_AFTER(addr) ((void)0)
#  define JN_FS_REPORT()    ((void)0)
#endif
static int ab_off(void)
{
    struct timespec ts;
#if defined(_WIN32)
    timespec_get(&ts, TIME_UTC);
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
    const int w = (int)((ts.tv_sec / g_ab) & 1);          /* window 0 native, 1 lifted */
    if (__atomic_exchange_n(&g_ab_last, w, __ATOMIC_RELAXED) != w)
        fprintf(stderr, "[" JN_TAG "] %s\n", w ? "off" : "on");
    return w;
}
static unsigned g_every = 1;
/* <JN_ENV>_SPOT=<n> (flight 139): in mode 1 every n-th call is also run as the lifted function and
 * compared, as in mode 2, while all the other calls stay native (mode 2 runs the lifted function
 * for the calls it does not check, so it cannot time the tree). A first PS5 flight of a tree gets
 * its speed and a check in one run. */
static unsigned g_spot;
static unsigned long long g_calls, g_native, g_bail_root, g_bail_callee, g_skipped, g_checked, g_bad, g_halt;
static JN_TLS int t_bypass;
static JN_TLS uint32_t t_bypass_job;      /* the job check() was in (a job that ends inside it, by its own assertion, never comes back to count t_bypass down) */
uint32_t wwsjob_native_job_seq(spu_context* ctx);
static JN_TLS uint8_t* t_buf;          /* check mode: LS before, LS after native, registers */
static JN_TLS unsigned t_n;
#ifdef JN_KERNEL_ROOT
/* A module with ONE function written by hand (hs_jobnt_army3.c: the sort 0x8BA8): modes 3 and 4 are
 * the LIFTED job with that function native (JN_KERNEL_FN after JN_KERNEL_OK said the call can be
 * taken); every other root stays lifted. Mode 4 checks it at the interface, and the function is
 * void: $3 is not compared. <JN_ENV>_STRESS=<n>: n made-up inputs checked before each real call. */
static unsigned g_stress;
static unsigned long long g_stressed, g_stress_declined;
static JN_TLS uint8_t* t_sbuf;
static JN_TLS uint32_t t_ab_job;
static JN_TLS int t_ab_have, t_ab_val;
#  include JN_KERNEL_HEADER
#endif

#ifdef JN_XFER_CHECK
/* A root that makes transfers itself (the batch render worker gets its draw's blocks and puts its command
 * blocks). The check's double run is sound for such a root only if both runs make the same transfers: the
 * same commands in the same order to the same addresses, and for a put the same bytes. So in check mode
 * every MFC command of both runs is noted (wwsjob_mfc_watch, SDK) and the two lists are compared; a
 * difference counts as a MISMATCH. An atomic update (reservation commands) would make a second run see
 * what the first left: counted and reported, and a root that makes one must not be checked this way.
 * A get is noted with the bytes it brought in (summed in local store right after it ran, so there is no gap
 * between the sum and the copy): the second run reads game memory again, and when another thread changed
 * a source in between, the two runs would work on different input. So the first run's bytes are kept, and where the
 * second run's same get brought other bytes, it is handed the first run's ("handed the first run's input", counted):
 * both runs work on one input and every call is judged. Only past the room for those bytes (JN_KEEP_MAX a call) does
 * the older rule hold: counted apart ("input changed between the two runs"), not as a MISMATCH. */
extern void wwsjob_mfc_watch(void (*fn)(spu_context*, uint32_t));
extern void wwsjob_mfc_watch_after(void (*fn)(spu_context*, uint32_t));
extern uint8_t* vm_base;
typedef struct { uint32_t cmd, lsa, ea, size; unsigned long long sum, got; uint32_t keep; } JnXfer;   /* keep: where the get's bytes are, ~0 = not kept */
enum { JN_XFER_MAX = 2048 };
static JN_TLS JnXfer* t_xf;
enum { JN_KEEP_MAX = 4 << 20 };
static JN_TLS uint8_t* t_xf_keep;
static JN_TLS uint32_t t_xf_keep_n;
static unsigned long long g_xf_same;          /* gets of the second run handed the first run's bytes */
static JN_TLS JnXfer* t_xf_got;
static JN_TLS unsigned t_xf_n[2];
static JN_TLS int t_xf_run;
static unsigned long long g_xf_cmds, g_xf_puts, g_xf_put_bytes, g_xf_bad, g_xf_atomic, g_xf_over, g_xf_input, g_xf_input_only, g_xf_self;
static unsigned long long xfer_sum(unsigned long long h, const uint8_t* p, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) { h ^= p[i]; h *= 0x100000001B3ull; }
    return h;
}
static void xfer_note(spu_context* ctx, uint32_t cmd)
{
    const unsigned n = t_xf_n[t_xf_run]++;
    if (n >= JN_XFER_MAX || !t_xf) return;
    JnXfer* const x = &t_xf[t_xf_run * JN_XFER_MAX + n];
    const uint32_t lsa = ctx->mfc_lsa & 0x3FFFFu, size = ctx->mfc_size;
    x->cmd = cmd & 0xFFu; x->lsa = lsa; x->ea = ctx->mfc_eal; x->size = size; x->sum = 0xCBF29CE484222325ull; x->got = 0; x->keep = ~0u;
    if ((x->cmd & 0xF4u) == 0x20u) {                    /* put: the bytes that go out */
        const uint32_t m = lsa + size <= SPU_LS_SIZE ? size : SPU_LS_SIZE - lsa;
        x->sum = xfer_sum(x->sum, ctx->ls + lsa, m);
    } else if ((x->cmd & 0xF4u) == 0x40u) {             /* get: summed after it ran (xfer_got) */
        t_xf_got = x;
    } else if ((x->cmd & 0xF4u) == 0x24u || (x->cmd & 0xF4u) == 0x44u) {   /* a list: its elements, and for a put list the bytes */
        const uint32_t la = ctx->mfc_eal & 0x3FFF8u, lm = la + size <= SPU_LS_SIZE ? size : SPU_LS_SIZE - la;
        x->sum = xfer_sum(x->sum, ctx->ls + la, lm);
        if ((x->cmd & 0xF4u) == 0x44u) t_xf_got = x;       /* what it brought in: xfer_got */
        if ((x->cmd & 0xF4u) == 0x24u) {
            uint32_t at = lsa;
            for (uint32_t o = 0; o + 8 <= lm; o += 8) {
                const uint32_t es = (((uint32_t)ctx->ls[la + o + 2] << 8) | ctx->ls[la + o + 3]) & 0x7FFFu;
                if (at + es <= SPU_LS_SIZE) x->sum = xfer_sum(x->sum, ctx->ls + at, es);
                at += (es + 15u) & ~15u;
            }
        }
    } else if (x->cmd == 0xD0u || (x->cmd & 0xF0u) == 0xB0u) __atomic_fetch_add(&g_xf_atomic, 1, __ATOMIC_RELAXED);
}
/* n bytes a get brought to local store: dir 0 = keep them, 1 = put the kept ones in their place; how many, or 0 = no room */
static int keep_part(spu_context* ctx, uint32_t* at, uint32_t lsa, uint32_t n, int dir)
{
    if (*at + n > JN_KEEP_MAX) return 0;
    if (dir) memcpy(ctx->ls + lsa, t_xf_keep + *at, n); else memcpy(t_xf_keep + *at, ctx->ls + lsa, n);
    *at += n; return 1;
}
static int keep_get(spu_context* ctx, const JnXfer* x, uint32_t* at, int dir)
{
    if ((x->cmd & 0xF4u) == 0x40u) return keep_part(ctx, at, x->lsa, x->lsa + x->size <= SPU_LS_SIZE ? x->size : SPU_LS_SIZE - x->lsa, dir);
    const uint32_t la = x->ea & 0x3FFF8u, lm = la + x->size <= SPU_LS_SIZE ? x->size : SPU_LS_SIZE - la;
    uint32_t to = x->lsa;
    for (uint32_t o = 0; o + 8 <= lm; o += 8) {
        const uint32_t es = (((uint32_t)ctx->ls[la + o + 2] << 8) | ctx->ls[la + o + 3]) & 0x7FFFu;
        if (to + es <= SPU_LS_SIZE && !keep_part(ctx, at, to, es, dir)) return 0;
        to += (es + 15u) & ~15u;
    }
    return 1;
}
static void xfer_got(spu_context* ctx, uint32_t cmd);
static void xfer_got_keep(spu_context* ctx, uint32_t cmd)
{
    JnXfer* const x = t_xf_got;
    if (t_xf_run && x) {                                  /* <JN_ENV>_RACE=1|2 (a test): every 64th read of a second run spoiled as another thread would; 2: and not made good */
        static int s_race = -1; static JN_TLS unsigned t_n;
        if (s_race < 0) { const char* e = getenv(JN_ENV "_RACE"); s_race = e ? atoi(e) : 0; }
        if (s_race && (x->cmd & 0xF4u) == 0x40u && !(++t_n & 63u)) { ctx->ls[(x->lsa + x->size / 2) & 0x3FFFFu] ^= 0x10u; if (s_race == 2) { xfer_got(ctx, cmd); return; } }
    }
    xfer_got(ctx, cmd);                                   /* its sum */
    if (!x || (cmd & 0xFFu) != x->cmd || !t_xf_keep) return;
    if (!t_xf_run) {
        uint32_t at = t_xf_keep_n;
        if (keep_get(ctx, x, &at, 0)) { x->keep = t_xf_keep_n; t_xf_keep_n = at; }
        return;
    }
    const JnXfer* const a = x - JN_XFER_MAX;              /* the first run's command at the same place */
    if ((unsigned)(a - t_xf) >= t_xf_n[0] || a->keep == ~0u || a->got == x->got) return;
    if (a->cmd != x->cmd || a->lsa != x->lsa || a->ea != x->ea || a->size != x->size || a->sum != x->sum) return;
    uint32_t at = a->keep;
    if (keep_get(ctx, x, &at, 1)) { x->got = a->got; __atomic_fetch_add(&g_xf_same, 1, __ATOMIC_RELAXED); }
}
/* after a get or get list has run: the bytes it brought into local store (exactly what this run was handed) */
static void xfer_got(spu_context* ctx, uint32_t cmd)
{
    JnXfer* const x = t_xf_got;
    t_xf_got = NULL;
    if (!x || (cmd & 0xFFu) != x->cmd) return;
    if ((x->cmd & 0xF4u) == 0x40u) {
        const uint32_t m = x->lsa + x->size <= SPU_LS_SIZE ? x->size : SPU_LS_SIZE - x->lsa;
        x->got = xfer_sum(0xCBF29CE484222325ull, ctx->ls + x->lsa, m);
    } else {
        const uint32_t la = x->ea & 0x3FFF8u, lm = la + x->size <= SPU_LS_SIZE ? x->size : SPU_LS_SIZE - la;
        uint32_t at = x->lsa;
        x->got = 0xCBF29CE484222325ull;
        for (uint32_t o = 0; o + 8 <= lm; o += 8) {
            const uint32_t es = (((uint32_t)ctx->ls[la + o + 2] << 8) | ctx->ls[la + o + 3]) & 0x7FFFu;
            if (at + es <= SPU_LS_SIZE) x->got = xfer_sum(x->got, ctx->ls + at, es);
            at += (es + 15u) & ~15u;
        }
    }
}
static void xfer_begin(void)
{
    if (!t_xf) t_xf = (JnXfer*)malloc(2 * JN_XFER_MAX * sizeof(JnXfer));
    if (!t_xf_keep) t_xf_keep = (uint8_t*)malloc(JN_KEEP_MAX);
    t_xf_keep_n = 0;
    t_xf_n[0] = t_xf_n[1] = 0; t_xf_run = 0;
    wwsjob_mfc_watch(xfer_note);
    wwsjob_mfc_watch_after(xfer_got_keep);
}
/* 1 = the two runs' transfers differ; 2 = only in what a get's source held (the input changed between the runs) */
static int xfer_end(unsigned addr)
{
    wwsjob_mfc_watch(NULL);
    wwsjob_mfc_watch_after(NULL);
    const unsigned n0 = t_xf_n[0], n1 = t_xf_n[1];
    int bad = n0 != n1, input = 0, self = 0;
    unsigned at = 0, puts = 0; unsigned long long bytes = 0;
    if (n0 > JN_XFER_MAX || n1 > JN_XFER_MAX) __atomic_fetch_add(&g_xf_over, 1, __ATOMIC_RELAXED);
    const unsigned m = n0 < n1 ? n0 : n1, lim = m < JN_XFER_MAX ? m : JN_XFER_MAX;
    for (unsigned i = 0; i < lim; i++) {
        const JnXfer* const a = &t_xf[i], * const b = &t_xf[JN_XFER_MAX + i];
        if ((a->cmd & 0xF4u) == 0x20u || (a->cmd & 0xF4u) == 0x24u) { puts++; bytes += a->size; }
        if (a->cmd == b->cmd && ((a->cmd & 0xF4u) == 0x40u || (a->cmd & 0xF4u) == 0x44u) && a->lsa == b->lsa && a->ea == b->ea && a->size == b->size &&
            a->sum == b->sum && a->got != b->got) {
            input = 1;
            /* was it the first run's own output? (a put of that run into the block this get reads: then the
             * second run would see what the first wrote, and the double run would not be a fair check) */
            for (unsigned k = 0; k < (n0 < JN_XFER_MAX ? n0 : JN_XFER_MAX); k++) {
                const JnXfer* const w = &t_xf[k];
                if ((w->cmd & 0xF4u) == 0x24u || ((w->cmd & 0xF4u) == 0x20u && w->ea < a->ea + a->size && a->ea < w->ea + w->size)) { self = 1; break; }
            }
            continue;
        }
        if (!bad && (a->cmd != b->cmd || a->lsa != b->lsa || a->ea != b->ea || a->size != b->size || a->sum != b->sum)) { bad = 1; at = i; }
    }
    if (input) __atomic_fetch_add(&g_xf_input, 1, __ATOMIC_RELAXED);
    if (self) __atomic_fetch_add(&g_xf_self, 1, __ATOMIC_RELAXED);
    if (input && !bad) return 2;
    __atomic_fetch_add(&g_xf_cmds, n1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_xf_puts, puts, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_xf_put_bytes, bytes, __ATOMIC_RELAXED);
    if (!bad) return 0;
    const unsigned long long k = __atomic_add_fetch(&g_xf_bad, 1, __ATOMIC_RELAXED);
    if (k <= 8) {
        const JnXfer* const a = &t_xf[at], * const b = &t_xf[JN_XFER_MAX + at];
        fprintf(stderr, "[" JN_TAG "] TRANSFER MISMATCH #%llu root 0x%05X: native %u commands, lifted %u; first difference at #%u: "
                        "native cmd %02X lsa %05X ea %08X size %X sum %016llX | lifted cmd %02X lsa %05X ea %08X size %X sum %016llX\n",
                k, addr, n0, n1, at, a->cmd, a->lsa, a->ea, a->size, a->sum, b->cmd, b->lsa, b->ea, b->size, b->sum);
    }
    return 1;
}
#endif

static void report(const char* why)
{
    fprintf(stderr, "[" JN_TAG "] %s: mode %d, calls %llu, native %llu, left in root %llu, left in a callee %llu, "
                    "not taken %llu, stopped %llu, kernel declined %llu, checked %llu, MISMATCHES %llu\n",
            why, g_mode, __atomic_load_n(&g_calls, __ATOMIC_RELAXED), __atomic_load_n(&g_native, __ATOMIC_RELAXED),
            __atomic_load_n(&g_bail_root, __ATOMIC_RELAXED), __atomic_load_n(&g_bail_callee, __ATOMIC_RELAXED),
            __atomic_load_n(&g_skipped, __ATOMIC_RELAXED), __atomic_load_n(&g_halt, __ATOMIC_RELAXED), hs_jobnt_fast_miss,
            __atomic_load_n(&g_checked, __ATOMIC_RELAXED), __atomic_load_n(&g_bad, __ATOMIC_RELAXED));
    if (g_bad_root[0])
        fprintf(stderr, "[" JN_TAG "] differences by root: 0x%05X %llu, 0x%05X %llu, 0x%05X %llu, 0x%05X %llu\n",
                g_bad_root[0], g_bad_n[0], g_bad_root[1], g_bad_n[1], g_bad_root[2], g_bad_n[2], g_bad_root[3], g_bad_n[3]);
#ifdef JN_XFER_CHECK
    if (g_mode == 2 || g_mode == 4)
        fprintf(stderr, "[" JN_TAG "] transfers of the checked calls: %llu commands in the lifted runs (%llu puts, %llu bytes put), all compared with the native runs': "
                        "calls with a difference %llu; atomic updates seen %llu; calls with more than %d commands (the rest not compared) %llu; "
                        "calls whose input changed between the two runs %llu (of them with a different result, not counted as MISMATCH: %llu; "
                        "of them where the changed block is one the job itself put to, or it made a put list: %llu); "
                        "reads of the second run handed the first run's input: %llu\n",
                __atomic_load_n(&g_xf_cmds, __ATOMIC_RELAXED), __atomic_load_n(&g_xf_puts, __ATOMIC_RELAXED), __atomic_load_n(&g_xf_put_bytes, __ATOMIC_RELAXED),
                __atomic_load_n(&g_xf_bad, __ATOMIC_RELAXED), __atomic_load_n(&g_xf_atomic, __ATOMIC_RELAXED), (int)JN_XFER_MAX, __atomic_load_n(&g_xf_over, __ATOMIC_RELAXED),
                __atomic_load_n(&g_xf_input, __ATOMIC_RELAXED), __atomic_load_n(&g_xf_input_only, __ATOMIC_RELAXED), __atomic_load_n(&g_xf_self, __ATOMIC_RELAXED), __atomic_load_n(&g_xf_same, __ATOMIC_RELAXED));
#endif
    JN_FS_REPORT();
    if (g_time_root) {
        const unsigned long long n = __atomic_load_n(&g_time_calls[0], __ATOMIC_RELAXED), t = __atomic_load_n(&g_time_ticks[0], __ATOMIC_RELAXED);
        const unsigned long long nl = __atomic_load_n(&g_time_calls[1], __ATOMIC_RELAXED), tl = __atomic_load_n(&g_time_ticks[1], __ATOMIC_RELAXED);
        fprintf(stderr, "[" JN_TAG "] root 0x%05X stopwatch: native %llu calls %llu ticks (%.1f a call); lifted %llu calls %llu ticks (%.1f a call)\n",
                g_time_root, n, t, n ? (double)t / (double)n : 0.0, nl, tl, nl ? (double)tl / (double)nl : 0.0);
    }
}
#ifdef JN_KERNEL_ROOT
static void kernel_report(void)
{
    JN_KERNEL_REPORT();
    if (g_stress) fprintf(stderr, "[" JN_TAG "] stress test: %llu made-up inputs checked (they are part of 'checked' above), %llu not taken by the native function\n",
                          __atomic_load_n(&g_stressed, __ATOMIC_RELAXED), __atomic_load_n(&g_stress_declined, __ATOMIC_RELAXED));
}
#endif
static void at_exit(void)
{
    if (g_mode > 0) report("at exit");
#ifdef JN_KERNEL_ROOT
    if (g_mode >= 3) kernel_report();
#endif
}

static int init(void)
{
    const char* e = getenv(JN_ENV);
    int m = e && *e ? atoi(e) : HS_JOBNT_DEFAULT;
    if (m < 0 || m > 4) m = 0;
    e = getenv(JN_ENV "_AB");
    if (e && atoi(e) > 0) g_ab = atoi(e);
    e = getenv(JN_ENV "_EVERY");
    if (e && atoi(e) > 0) g_every = (unsigned)atoi(e);
    e = getenv(JN_ENV "_SPOT");
    if (e && atoi(e) > 0) g_spot = (unsigned)atoi(e);
#ifdef JN_KERNEL_ROOT
    e = getenv(JN_ENV "_STRESS");
    if (e && atoi(e) > 0) g_stress = (unsigned)atoi(e);
#endif
    e = getenv(JN_ENV "_TIME");
    if (e && *e) g_time_root = (unsigned)strtoul(e, NULL, 16);
    e = getenv(JN_ENV "_SKIP");
    if (e && *e) {
        g_skip_root = (unsigned)strtoul(e, NULL, 16);
        if (g_skip_root) fprintf(stderr, "[" JN_TAG "] root 0x%05X stays lifted (" JN_ENV "_SKIP)\n", g_skip_root);
    }
    e = getenv(JN_ENV "_SKIP2");
    if (e && *e) {
        g_skip_root2 = (unsigned)strtoul(e, NULL, 16);
        if (g_skip_root2) fprintf(stderr, "[" JN_TAG "] root 0x%05X stays lifted (" JN_ENV "_SKIP2)\n", g_skip_root2);
    }
#ifdef JN_CLIP_INPUT_DIAG
    e = getenv("HS_CLIP_KCHECK");
    if (e && atoi(e) > 0 && !hs_clip_kcheck) { hs_clip_kcheck = 1; fprintf(stderr, "[clip-kcheck] every kernel call checked against the lifted 0x5518 (result and frame)\n"); }
    e = getenv("HS_CLIP_KFRAME");
    if (e && *e == '0' && !hs_clip_kframe_off) { hs_clip_kframe_off = 1; fprintf(stderr, "[clip-native] HS_CLIP_KFRAME=0: the kernel leaves its stack frame unwritten (as before 12-15)\n"); }
    if (e && *e == '2' && !hs_clip_kframe_off) { hs_clip_kframe_off = 2; fprintf(stderr, "[clip-native] HS_CLIP_KFRAME=2: the kernel fills its stack frame with poison 4BADxxxx (test)\n"); }
#endif
    int was = -1;
    e = getenv(JN_ENV "_KERNEL");     /* =1: the hand-written kernel in modes 1 and 2 too (2: a full check of it) */
    __atomic_store_n(&hs_jobnt_fast, m >= 3 || (e && atoi(e) > 0), __ATOMIC_RELAXED);
    if (__atomic_compare_exchange_n(&g_mode, &was, m, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
        fprintf(stderr, "[" JN_TAG "] " JN_WHAT ": %s\n",
                m == 1 ? "native tree (" JN_ENV "=0 for the lifted job)" :
                m == 2 ? "CHECK mode: native tree against the lifted job, byte for byte" :
#ifdef JN_KERNEL_ROOT
                m == 3 ? "the lifted job with " JN_KERNEL_WHAT " written by hand (" JN_ENV "=0 for the lifted job)" :
                m == 4 ? "CHECK mode: " JN_KERNEL_WHAT " written by hand against the lifted function, at its interface" :
#else
                m == 3 ? "native tree with the hand-written kernel (" JN_ENV "=0 for the lifted job)" :
                m == 4 ? "CHECK mode: native tree with the hand-written kernel against the lifted job, at the worker's interface" :
#endif
                         "lifted (" JN_ENV "=1 for the native tree)");
        if (m) atexit(at_exit);
    }
    return g_mode;
}

/* called by a tree after the lift finished a callee it had left (generated code) */
void hs_jobnt_callee_bail(spu_context* ctx, uint32_t pc)
{
    const unsigned long long n = __atomic_add_fetch(&g_bail_callee, 1, __ATOMIC_RELAXED);
    if (n <= 8) fprintf(stderr, "[" JN_TAG "] left the tree inside a callee at 0x%05X (image %d); the lift finished it\n",
                        pc & 0x3FFFCu, (int)ctx->image_id);
}

#ifdef JN_CLIP_INPUT_DIAG
/* The tree ran into a `stop`: in the culling job that is the game's own assertion (0x675C,
 * stop 0x3FFF: the box of a shadow cascade's frustum has max > min in no component). Show
 * the camera block the job was handed (input +0x00..+0x110: matrices, near/far/fov/aspect at
 * +0xD0, cascade fractions at +0xE0, item count +0x100, cascade count +0x104). First 12. */
static JN_TLS uint32_t t_diag_in;
static void clip_stop_diag(spu_context* ctx, unsigned addr)
{
    static int s_n;
    const int i = __atomic_add_fetch(&s_n, 1, __ATOMIC_RELAXED);
    if (i > 12) return;
    static char buf[4096];
    static int s_lock;
    while (__atomic_exchange_n(&s_lock, 1, __ATOMIC_ACQUIRE)) HS_INIT_WAIT();
    const uint32_t in = t_diag_in & 0x3FFF0u;
    int o = snprintf(buf, sizeof buf, "[clip-input] STOP #%d: root 0x%05X stopped itself (stop code 0x%04X, pc 0x%05X); input block at LS 0x%05X:\n",
                     i, addr, (unsigned)ctx->stop_code, ctx->pc & 0x3FFFCu, in);
    for (uint32_t a = 0; a < 0x110 && o < (int)sizeof buf - 128; a += 16)
        o += snprintf(buf + o, sizeof buf - o, "[clip-input]     +%03X: %08X %08X %08X %08X\n", a,
                      spu_ls_read32(ctx, in + a), spu_ls_read32(ctx, in + a + 4),
                      spu_ls_read32(ctx, in + a + 8), spu_ls_read32(ctx, in + a + 12));
    fputs(buf, stderr);
    fflush(stderr);
    __atomic_store_n(&s_lock, 0, __ATOMIC_RELEASE);
}

/* HS_CLIP_KCHECK=1 (test tool): each call of the hand-written kernel (port/ext/hs_clip_kernel.h)
 * is checked against the lifted function 0x5518 on the same registers and local store: the
 * result and every byte of [$sp-0x100, $sp+0x20) (its frame, the link save, and room). The
 * lifted run is the one kept. The first 8 differences are written out with the function's
 * whole input (six planes, the point and its radius, the direction). */
#include "hs_clip_kernel.h"
static unsigned long long g_kc_calls, g_kc_bad;
#define KC_LO 0x100u
#define KC_N  0x120u
u128 hs_clip_5518_kcheck(spu_context* ctx, u128 r0, u128 r1, u128 r3, u128 r4, u128 r5,
                         u128 s80, u128 s81, u128 s82, u128 s83, u128 s84, u128 s85, u128 s86)
{
    uint8_t* const ls = ctx->ls;
    const uint32_t lo = r1._u32[0] - KC_LO;       /* hs_clip_5518_ok: $sp >= 0x8000, <= 0x3FFE0 */
    uint8_t pre[KC_N], kern[KC_N];
    memcpy(pre, ls + lo, KC_N);
    const u128 kres = hs_clip_5518(ls, r1, r3, r4, r5, s80, s81, s82, s83, s84, s85, s86);
    memcpy(kern, ls + lo, KC_N);
    memcpy(ls + lo, pre, KC_N);
    u128 save[128];
    memcpy(save, ctx->gpr, sizeof save);
    ctx->gpr[0] = r0; ctx->gpr[1] = r1; ctx->gpr[3] = r3; ctx->gpr[4] = r4; ctx->gpr[5] = r5;
    ctx->gpr[80] = s80; ctx->gpr[81] = s81; ctx->gpr[82] = s82; ctx->gpr[83] = s83; ctx->gpr[84] = s84; ctx->gpr[85] = s85; ctx->gpr[86] = s86;
    const uint32_t link = r0._u32[0] & 0x3FFFCu;
    { int32_t _si = (int32_t)ctx->image_id; uint32_t _dr = ctx->drain_ret_pc; ctx->drain_ret_pc = link; ctx->pc = 0x5518;
      ctx->host_depth++; spu_indirect_branch(ctx); spu_drain_call(ctx, link); ctx->host_depth--; ctx->drain_ret_pc = _dr; spu_img_restore(ctx, _si); }
    const u128 lres = ctx->gpr[3];
    const u128 sv[7] = { s80, s81, s82, s83, s84, s85, s86 };
    const int same_regs = !memcmp(&ctx->gpr[80], sv, sizeof sv) && !memcmp(&ctx->gpr[1], &r1, sizeof r1);   /* the lifted run leaves them as they came */
    memcpy(ctx->gpr, save, sizeof save);
    const unsigned long long c = __atomic_add_fetch(&g_kc_calls, 1, __ATOMIC_RELAXED);
    int nb = 0; uint32_t first = 0;
    for (uint32_t i = 0; i < KC_N; i++) if (kern[i] != ls[lo + i]) { if (!nb) first = lo + i; nb++; }
    if (lres._u32[0] != kres._u32[0] || nb || !same_regs) {
        const unsigned long long n = __atomic_add_fetch(&g_kc_bad, 1, __ATOMIC_RELAXED);
        if (n <= 8) {
            static char buf[8192];
            static int s_lock;
            while (__atomic_exchange_n(&s_lock, 1, __ATOMIC_ACQUIRE)) HS_INIT_WAIT();
            int o = snprintf(buf, sizeof buf, "[clip-kcheck] %sDIFF #%llu (call %llu): result kernel %08X lifted %08X; frame %d bytes differ (first at %05X); sp %05X planes %05X point %05X dir %05X\n",
                             hs_clip_kcheck == 2 ? "(observe) " : "", n, c, kres._u32[0], lres._u32[0], nb, first, r1._u32[0], r3._u32[0], r4._u32[0], r5._u32[0]);
            for (uint32_t a = 0; a < KC_N && o < (int)sizeof buf - 256; a += 16) {
                if (!memcmp(kern + a, ls + lo + a, 16)) continue;
                o += snprintf(buf + o, sizeof buf - o, "[clip-kcheck]   %05X (sp-%03X) kernel", lo + a, KC_LO - a);
                for (int k = 0; k < 16; k += 4) o += snprintf(buf + o, sizeof buf - o, " %02X%02X%02X%02X", kern[a + k], kern[a + k + 1], kern[a + k + 2], kern[a + k + 3]);
                o += snprintf(buf + o, sizeof buf - o, " | lifted");
                for (int k = 0; k < 16; k += 4) o += snprintf(buf + o, sizeof buf - o, " %02X%02X%02X%02X", ls[lo + a + k], ls[lo + a + k + 1], ls[lo + a + k + 2], ls[lo + a + k + 3]);
                o += snprintf(buf + o, sizeof buf - o, "\n");
            }
            const uint32_t at[3] = { r3._u32[0], r4._u32[0], r5._u32[0] }, len[3] = { 0xC0, 0x20, 0x10 };
            static const char* const what[3] = { "plane", "point", "dir" };
            for (int k = 0; k < 3; k++)
                for (uint32_t a = 0; a < len[k] && o < (int)sizeof buf - 128; a += 16)
                    o += snprintf(buf + o, sizeof buf - o, "[clip-kcheck]   %-5s +%02X: %08X %08X %08X %08X\n", what[k], a,
                                  spu_ls_read32(ctx, at[k] + a), spu_ls_read32(ctx, at[k] + a + 4),
                                  spu_ls_read32(ctx, at[k] + a + 8), spu_ls_read32(ctx, at[k] + a + 12));
            fputs(buf, stderr);
            fflush(stderr);
            __atomic_store_n(&s_lock, 0, __ATOMIC_RELEASE);
        }
    }
    if ((c & 0x3FFFFu) == 0)
        fprintf(stderr, "[clip-kcheck] %llu calls, %llu differences\n", c, g_kc_bad);
    if (hs_clip_kcheck == 2) { memcpy(ls + lo, kern, KC_N); return kres; }   /* observe only: the kernel's run is the one kept */
    return lres;
}
#endif

/* run the tree; on return the function is done (ctx->pc = ret) or the caller's drain goes on in the lift */
#ifdef HS_ANIM_PLACE_LIST
#  include "hs_anim_place.h"
#endif
#ifndef JN_CALL
#  define JN_CALL(ctx, nat, addr) nat(ctx)
#endif
static void run(spu_context* ctx, int (*nat)(spu_context*), unsigned addr, uint32_t ret)
{
    const int rc = JN_CALL(ctx, nat, addr);
    if (rc == 0) { ctx->pc = ret; __atomic_fetch_add(&g_native, 1, __ATOMIC_RELAXED); return; }
    if (rc == 1) {
        const unsigned long long n = __atomic_add_fetch(&g_bail_root, 1, __ATOMIC_RELAXED);
        if (n <= 8) fprintf(stderr, "[" JN_TAG "] root 0x%05X left the tree at 0x%05X; the lift goes on\n", addr, ctx->pc & 0x3FFFCu);
        g_spu_trampoline_fn = spu_indirect_branch;
        return;
    }
    if (rc == 2) {
        __atomic_fetch_add(&g_halt, 1, __ATOMIC_RELAXED);
#ifdef JN_CLIP_INPUT_DIAG
        clip_stop_diag(ctx, addr);
#endif
        return;
    }
    fprintf(stderr, "[" JN_TAG "] FATAL: root 0x%05X: return stack overflow at 0x%05X\n", addr, ctx->pc & 0x3FFFCu);
    abort();
}

#ifdef JN_NAN_SIGN
/* The host's floats have not-a-number patterns, which the SPU has not. A product or sum of TWO of them is the first operand, and
 * which one is first is the compiler's choice, for the lifted code as for a kernel. So, for the leaf functions alone:
 *   - a word that is a not-a-number in both runs may differ (sign or contents): "invalid in both";
 *   - a register that no caller reads after the function (JN_LEFT(addr, r), from the call sites) may differ if such a word is there
 *     too: a loop that works ahead leaves a half-computed group from past the end of its list: "leftovers".
 * Both counted, per call; anything else is a mismatch. With exact SPU floats (HS_ANIM_FLOATS_EXACT) nothing of this can happen and
 * the check is bit for bit: any count here is then a fault. */
static unsigned long long g_nan_both, g_nan_left, g_nan_ls;
static inline int nan_word(uint32_t a) { return (a & 0x7FFFFFFFu) > 0x7F800000u; }
static int nan_only(spu_context* ctx, unsigned addr, const uint8_t* g0, const uint8_t* g1, const uint8_t* ls0, const uint8_t* ls1)
{
    int left = 0, both = 0, inls = 0; uint32_t at = 0, av = 0, bv = 0;
    for (int r = 0; r < 128; r++) for (int w = 0; w < 4; w++) {
        uint32_t a; memcpy(&a, g1 + 16 * r + 4 * w, 4); const uint32_t b = ctx->gpr[r]._u32[w];
        if (a == b) continue;
        if (nan_word(a) && nan_word(b)) { both++; continue; }
        if (!JN_LEFT(addr, r)) return 0;
        left++;
    }
    for (uint32_t i = 0; i < SPU_LS_SIZE; i += 4) {
        uint32_t a, b; memcpy(&a, ls1 + i, 4); memcpy(&b, ctx->ls + i, 4);
        if (a == b) continue;
        a = __builtin_bswap32(a); b = __builtin_bswap32(b);
        if (!nan_word(a) || !nan_word(b)) return 0;
        if (!inls) { at = i; av = a; bv = b; }
        both++; inls++;
    }
    if (!both) return 0;
    if (left) __atomic_fetch_add(&g_nan_left, 1, __ATOMIC_RELAXED);
    if (inls) __atomic_fetch_add(&g_nan_ls, 1, __ATOMIC_RELAXED);
    const unsigned long long n = __atomic_add_fetch(&g_nan_both, 1, __ATOMIC_RELAXED);
    if (n <= 24 || (n & (n - 1)) == 0) {
        uint32_t p[4]; for (int r = 0; r < 4; r++) memcpy(&p[r], g0 + 16 * (3 + r), 4);
        fprintf(stderr, "[" JN_TAG "] root 0x%05X: words invalid in both runs differ (%d; %d of them stored, first at 0x%05X %08X / %08X; %d leftover register words); "
                        "calls like this so far %llu, with a stored one %llu, with leftovers %llu; $3-$6 %05X %05X %05X %05X\n",
                addr, both, inls, at, av, bv, left, n, g_nan_ls, g_nan_left, p[0], p[1], p[2], p[3]);
    }
    return 1;
}
#endif
static void check(spu_context* ctx, void (*lifted)(spu_context*), int (*nat)(spu_context*), unsigned addr, uint32_t ret)
{
    enum { LS = SPU_LS_SIZE, G = (int)sizeof ctx->gpr };
    if (!t_buf) t_buf = (uint8_t*)malloc(2 * LS + 2 * G);
    uint8_t* const ls0 = t_buf, * const ls1 = t_buf + LS, * const g0 = t_buf + 2 * LS, * const g1 = g0 + G;
    const uint32_t ie0 = ctx->int_enable;
    memcpy(ls0, ctx->ls, LS);
    memcpy(g0, ctx->gpr, G);

#ifdef JN_XFER_CHECK
    xfer_begin();
#endif
    /* 1: the native tree (a bail is finished by the lift, with the hook off) */
    t_bypass_job = wwsjob_native_job_seq(ctx);
    t_bypass++;
    run(ctx, nat, addr, ret);
    spu_drain_call(ctx, ret);
    t_bypass--;
    const uint32_t ie1 = ctx->int_enable, pc1 = ctx->pc & 0x3FFFCu;
    memcpy(ls1, ctx->ls, LS);
    memcpy(g1, ctx->gpr, G);

    /* 2: the lifted function on the same input; its result stays */
#ifdef JN_XFER_CHECK
    t_xf_run = 1;
#endif
    memcpy(ctx->ls, ls0, LS);
    memcpy(ctx->gpr, g0, G);
    ctx->int_enable = ie0;
    ctx->pc = addr;
    t_bypass++;
    lifted(ctx);
    spu_drain_call(ctx, ret);
    t_bypass--;

#ifdef JN_XFER_CHECK
    const int xf = xfer_end(addr), bad_xf = xf == 1, in_xf = xf == 2;
#else
    enum { bad_xf = 0, in_xf = 0 };
#endif
    __atomic_fetch_add(&g_checked, 1, __ATOMIC_RELAXED);
    {   /* <JN_ENV>_NANDIAG=<hex word or 0>: in check mode, show the first quadwords the lifted call
         * wrote that hold a not-a-number pattern (exponent all ones), or whose second word is the
         * given one (to find the same value in a build with other floats). Off by default. */
        static int s_nd = -1; static uint32_t s_sig, s_z0, s_z1 = 0xFFFFFFFFu, s_prev; static int s_shown, s_x0;
        if (__builtin_expect(s_nd < 0, 0)) { const char* e = getenv(JN_ENV "_NANDIAG"); s_sig = e ? (uint32_t)strtoul(e, NULL, 16) : 0; s_nd = e && *e;
            e = getenv(JN_ENV "_NANDIAG_Z"); if (e) { char* d; s_z0 = (uint32_t)strtoul(e, &d, 16); if (*d == ',') s_z1 = (uint32_t)strtoul(d + 1, NULL, 16); }
            /* _NANDIAG_PREV=<hex>: also the quadwords written over (0, a word within 8 of this, 0, any) -- one slot by what it held */
            e = getenv(JN_ENV "_NANDIAG_PREV"); if (e) s_prev = (uint32_t)strtoul(e, NULL, 16);
            /* _NANDIAG_X0=1: of those, only a first word of 0, a second word not 3Dxxxxxx, or a third word BE47..BE4C (the 1-1 case) */
            e = getenv(JN_ENV "_NANDIAG_X0"); s_x0 = e && atoi(e); }
        if (s_nd && s_shown < 24)
            for (uint32_t a = 0; a < 0x3E000u;   /* below the stack */ a += 16) {
                if (!memcmp(ls0 + a, ctx->ls + a, 16)) continue;
                const uint8_t* q = ctx->ls + a; int hit = 0;
                for (int w = 0; w < 4; w++) if ((q[4 * w] & 0x7F) == 0x7F && (q[4 * w + 1] & 0x80)) hit = 1;
                { const uint32_t w1 = ((uint32_t)q[4] << 24) | ((uint32_t)q[5] << 16) | ((uint32_t)q[6] << 8) | q[7];
                  const uint32_t w2 = ((uint32_t)q[8] << 24) | ((uint32_t)q[9] << 16) | ((uint32_t)q[10] << 8) | q[11];
                  /* the second word within 2 of the given one and the third in the given range: one track, whatever the float path */
                  if (s_sig && w1 + 2 >= s_sig && w1 <= s_sig + 2 && w2 >= s_z0 && w2 <= s_z1) hit = 1; }
                const uint8_t* b = ls0 + a;
                if (s_prev) { const uint32_t p1 = ((uint32_t)b[4] << 24) | ((uint32_t)b[5] << 16) | ((uint32_t)b[6] << 8) | b[7];
                    if (p1 + 8 >= s_prev && p1 <= s_prev + 8 && !(b[0] | b[1] | b[2] | b[3] | b[8] | b[9] | b[10] | b[11])
                        && (!s_x0 || !(q[0] | q[1] | q[2] | q[3]) || q[4] != 0x3D || q[8] == 0xBE && q[9] >= 0x47 && q[9] <= 0x4C)) hit = 1; }
                if (!hit) continue;
                if (__atomic_add_fetch(&s_shown, 1, __ATOMIC_RELAXED) > 24) break;
                fprintf(stderr, "[" JN_TAG "] nandiag root 0x%05X at 0x%05X: before %02X%02X%02X%02X %02X%02X%02X%02X %02X%02X%02X%02X %02X%02X%02X%02X "
                                "| lifted %02X%02X%02X%02X %02X%02X%02X%02X %02X%02X%02X%02X %02X%02X%02X%02X\n", addr, a,
                        b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15],
                        q[0], q[1], q[2], q[3], q[4], q[5], q[6], q[7], q[8], q[9], q[10], q[11], q[12], q[13], q[14], q[15]);
            }
    }
    if (g_mode >= 3) {
        /* at the interface: what the scratch registers and the worker's dead stack hold is
         * not compared; make them equal so that the report below shows real differences only */
        const uint32_t sp = ctx->gpr[1]._u32[0] & 0x3FFFFu, lo = sp > HS_JOBNT_STACK ? sp - HS_JOBNT_STACK : 0;
        memcpy(g1 + 16 * 2, &ctx->gpr[2], 16);
        memcpy(g1 + 16 * 4, &ctx->gpr[4], 16 * 76);
#ifdef JN_KERNEL_ROOT
        if (addr == JN_KERNEL_ROOT) memcpy(g1 + 16 * 3, &ctx->gpr[3], 16);       /* a void function */
#endif
        memcpy(ls1 + lo, ctx->ls + lo, sp - lo);
    }
#ifdef JN_IFACE
    {   /* a function taken whole by a hand kernel: its scratch registers and its own dead frame are not part of its result */
        unsigned frame; const int ifc = JN_IFACE(addr, &frame);
        if (ifc) {
            const uint32_t sp = ctx->gpr[1]._u32[0] & 0x3FFFFu, lo = sp > frame ? sp - frame : 0;
            memcpy(g1 + 16 * 2, &ctx->gpr[2], 16);
            memcpy(g1 + 16 * 4, &ctx->gpr[4], 16 * 76);
            if (ifc == 1) memcpy(g1 + 16 * 3, &ctx->gpr[3], 16);
            memcpy(ls1 + lo, ctx->ls + lo, sp - lo);
        }
    }
#endif
#ifdef JN_WHERE
    JN_WHERE(addr, g0, ls0, ls1, ctx->ls);        /* test: where the invalid numbers are */
#endif
    const int bad_g = memcmp(g1, ctx->gpr, G) != 0, bad_ls = memcmp(ls1, ctx->ls, LS) != 0;
    const int bad_x = ie1 != ctx->int_enable || pc1 != (ctx->pc & 0x3FFFCu);
    if (!bad_g && !bad_ls && !bad_x && !bad_xf) return;
#ifdef JN_XFER_CHECK
    if (in_xf) {       /* the two runs read different input: no verdict on the tree */
        const unsigned long long k = __atomic_add_fetch(&g_xf_input_only, 1, __ATOMIC_RELAXED);
        if (k <= 4) fprintf(stderr, "[" JN_TAG "] root 0x%05X: a get's source changed between the two runs and the results differ (call not judged)\n", addr);
        return;
    }
#endif
#ifdef JN_NAN_SIGN
    if (!bad_x && !bad_xf && JN_NAN_SIGN(addr) && nan_only(ctx, addr, g0, g1, ls0, ls1)) return;
#endif
    const unsigned long long n = __atomic_add_fetch(&g_bad, 1, __ATOMIC_RELAXED);
    for (int i = 0; i < 4; i++) {
        unsigned r0 = 0;
        if (g_bad_root[i] == addr || __atomic_compare_exchange_n(&g_bad_root[i], &r0, addr, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED) || r0 == addr) {
            __atomic_fetch_add(&g_bad_n[i], 1, __ATOMIC_RELAXED); break;
        }
    }
    if (n > 16) return;
    fprintf(stderr, "[" JN_TAG "] MISMATCH #%llu root 0x%05X (image %d): pc native 0x%05X lifted 0x%05X, int_enable %u/%u\n",
            n, addr, (int)ctx->image_id, pc1, ctx->pc & 0x3FFFCu, ie1, ctx->int_enable);
#ifdef JN_CLIP_INPUT_DIAG
    if (n <= 4) {   /* every differing word of local store (outside the dead stack), then the job once more natively, each kernel call observed */
        int shown = 0;
        for (uint32_t a = 0; a < LS && shown < 40; a += 4)
            if (memcmp(ls1 + a, ctx->ls + a, 4)) { shown++;
                fprintf(stderr, "[" JN_TAG "]   word 0x%05X before %02X%02X%02X%02X native %02X%02X%02X%02X lifted %02X%02X%02X%02X\n", a,
                        ls0[a], ls0[a + 1], ls0[a + 2], ls0[a + 3], ls1[a], ls1[a + 1], ls1[a + 2], ls1[a + 3],
                        ctx->ls[a], ctx->ls[a + 1], ctx->ls[a + 2], ctx->ls[a + 3]); }
        uint8_t* const keep = (uint8_t*)malloc(LS + G);
        if (keep) {
            const uint32_t ie2 = ctx->int_enable, pc2 = ctx->pc;
            memcpy(keep, ctx->ls, LS); memcpy(keep + LS, ctx->gpr, G);
            memcpy(ctx->ls, ls0, LS); memcpy(ctx->gpr, g0, G); ctx->int_enable = ie0; ctx->pc = addr;
            const int old = hs_clip_kcheck;
            hs_clip_kcheck = 2;
            fprintf(stderr, "[" JN_TAG "]   third run (native, every kernel call observed) of mismatch #%llu:\n", n);
            t_bypass_job = wwsjob_native_job_seq(ctx);
            t_bypass++;
            run(ctx, nat, addr, ret);
            spu_drain_call(ctx, ret);
            t_bypass--;
            hs_clip_kcheck = old;
            int same1 = 1, same_l = 1; uint32_t d1 = 0, dl = 0;
            for (uint32_t a = 0x9C00; a < 0xA0D0; a++) { if (ctx->ls[a] != ls1[a]) { same1 = 0; d1++; } if (ctx->ls[a] != keep[a]) { same_l = 0; dl++; } }
            fprintf(stderr, "[" JN_TAG "]   third run's output block 0x9C00..0xA0D0: %s the first native run (%u bytes differ), %s the lifted run (%u bytes differ)\n",
                    same1 ? "SAME as" : "differs from", d1, same_l ? "SAME as" : "differs from", dl);
            /* a fourth run: the tree WITHOUT the kernel (mode 2's code; hs_jobnt_fast is global, so other
             * workers' jobs skip the kernel for this moment too -- a test build only) */
            memcpy(ctx->ls, ls0, LS); memcpy(ctx->gpr, g0, G); ctx->int_enable = ie0; ctx->pc = addr;
            const int fast_was = __atomic_load_n(&hs_jobnt_fast, __ATOMIC_RELAXED);
            __atomic_store_n(&hs_jobnt_fast, 0, __ATOMIC_RELAXED);
            t_bypass_job = wwsjob_native_job_seq(ctx);
            t_bypass++;
            run(ctx, nat, addr, ret);
            spu_drain_call(ctx, ret);
            t_bypass--;
            __atomic_store_n(&hs_jobnt_fast, fast_was, __ATOMIC_RELAXED);
            same1 = 1; same_l = 1; d1 = 0; dl = 0;
            for (uint32_t a = 0x9C00; a < 0xA0D0; a++) { if (ctx->ls[a] != ls1[a]) { same1 = 0; d1++; } if (ctx->ls[a] != keep[a]) { same_l = 0; dl++; } }
            fprintf(stderr, "[" JN_TAG "]   fourth run (tree WITHOUT the kernel): output block %s the first native run (%u bytes differ), %s the lifted run (%u bytes differ)\n",
                    same1 ? "SAME as" : "differs from", d1, same_l ? "SAME as" : "differs from", dl);
            /* a fifth run: the lifted function again (is it the same as itself?) */
            memcpy(ctx->ls, ls0, LS); memcpy(ctx->gpr, g0, G); ctx->int_enable = ie0; ctx->pc = addr;
            t_bypass_job = wwsjob_native_job_seq(ctx);
            t_bypass++;
            lifted(ctx);
            spu_drain_call(ctx, ret);
            t_bypass--;
            same1 = 1; same_l = 1; d1 = 0; dl = 0;
            for (uint32_t a = 0x9C00; a < 0xA0D0; a++) { if (ctx->ls[a] != ls1[a]) { same1 = 0; d1++; } if (ctx->ls[a] != keep[a]) { same_l = 0; dl++; } }
            fprintf(stderr, "[" JN_TAG "]   fifth run (lifted again): output block %s the first native run (%u bytes differ), %s the lifted run (%u bytes differ)\n",
                    same1 ? "SAME as" : "differs from", d1, same_l ? "SAME as" : "differs from", dl);
            /* a sixth run: the exact twin of the tree (SPU floats) */
            {   extern int JN_CLIP_EXACT_TREE(spu_context*);
                memcpy(ctx->ls, ls0, LS); memcpy(ctx->gpr, g0, G); ctx->int_enable = ie0; ctx->pc = addr;
                t_bypass_job = wwsjob_native_job_seq(ctx);
                t_bypass++;
                run(ctx, JN_CLIP_EXACT_TREE, addr, ret);
                spu_drain_call(ctx, ret);
                t_bypass--;
                same1 = 1; same_l = 1; d1 = 0; dl = 0;
                for (uint32_t a = 0x9C00; a < 0xA0D0; a++) { if (ctx->ls[a] != ls1[a]) { same1 = 0; d1++; } if (ctx->ls[a] != keep[a]) { same_l = 0; dl++; } }
                fprintf(stderr, "[" JN_TAG "]   sixth run (exact twin tree, SPU floats): output block %s the first native run (%u bytes differ), %s the lifted run (%u bytes differ)\n",
                        same1 ? "SAME as" : "differs from", d1, same_l ? "SAME as" : "differs from", dl); }
            memcpy(ctx->ls, keep, LS); memcpy(ctx->gpr, keep + LS, G); ctx->int_enable = ie2; ctx->pc = pc2;
            free(keep);
        }
    }
#endif
    if (bad_g) {
        int shown = 0;
        for (int r = 0; r < 128 && shown < 8; r++) {
            const uint32_t* a = (const uint32_t*)(g1 + 16 * r); const uint32_t* b = ctx->gpr[r]._u32;
            if (memcmp(a, b, 16)) { shown++;
                fprintf(stderr, "[" JN_TAG "]   r%d native %08X %08X %08X %08X lifted %08X %08X %08X %08X\n", r,
                        a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3]); }
        }
    }
    if (bad_ls) {
        uint32_t first = 0, last = 0, cnt = 0;
        for (uint32_t i = 0; i < LS; i++) if (ls1[i] != ctx->ls[i]) { if (!cnt) first = i; last = i; cnt++; }
        fprintf(stderr, "[" JN_TAG "]   local store: %u bytes differ, 0x%05X..0x%05X (stack pointer 0x%05X); at 0x%05X native "
                        "%02X%02X%02X%02X lifted %02X%02X%02X%02X\n", cnt, first, last, ctx->gpr[1]._u32[0] & 0x3FFFFu, first & ~3u,
                ls1[first & ~3u], ls1[(first & ~3u) + 1], ls1[(first & ~3u) + 2], ls1[(first & ~3u) + 3],
                ctx->ls[first & ~3u], ctx->ls[(first & ~3u) + 1], ctx->ls[(first & ~3u) + 2], ctx->ls[(first & ~3u) + 3]);
        /* the quadword of the first difference and its neighbours: before the call, native, lifted */
        for (int q = -1; q <= 1; q++) {
            const uint32_t a = ((first & ~15u) + (uint32_t)(q * 16)) & (LS - 16);
            const uint8_t* const src[3] = { ls0 + a, ls1 + a, ctx->ls + a };
            char line[3][40];
            for (int k = 0; k < 3; k++)
                for (int i = 0; i < 16; i++) snprintf(line[k] + 2 * i + i / 4, 4, "%02X%s", src[k][i], (i & 3) == 3 ? " " : "");
            fprintf(stderr, "[" JN_TAG "]   0x%05X before %s| native %s| lifted %s\n", a, line[0], line[1], line[2]);
        }
    }
}

#ifdef JN_CLIP_INPUT_DIAG
/* Roach cutscene freeze (PS5 flight 125, log 144, 2026-12-09): every culling job of one frame
 * came in with a garbage item count, ran 0x4600's per-item loop through all of local store and
 * returned into data; main then waited on the job list for ever. The job is built for at most
 * 64 items (two 64-entry DMA lists on 0x4600's stack, 64 x 32 B at 0x77C0, 64 x 64 B at
 * 0x7FD0, 64 output slots). Report what such a job was handed: the input block (the count is
 * at +0x100, the 12 B entries from +0x110), the output block and the descriptor the manager
 * keeps at 0xC00 (the buffer sets' EAs). First 12 only. */
static void clip_input_diag(spu_context* ctx)
{
    const uint32_t p = ctx->gpr[3]._u32[0] & 0x3FFFCu;    /* 0x57B8 takes its two block addresses from p and p + 0x10 */
    const uint32_t in = spu_ls_read32(ctx, p) & 0x07FFFFFFu, out = spu_ls_read32(ctx, p + 0x10) & 0x07FFFFFFu;
    /* a block address outside the job's buffer area (module data ends at 0x9010, the stack is above 0x3E000) */
    const int wild = in < 0x9000u || out < 0x9000u || in > 0x3E000u - 0x420u || out > 0x3E000u - 0x2D0u;
    const uint32_t n = spu_ls_read32(ctx, (in & 0x3FFF0u) + 0x100);
    t_diag_in = in;
    static unsigned long long s_jobs, s_max;
    static int s_hist[5];                        /* 0, 1-16, 17-48, 49-64, more */
    const unsigned long long k = __atomic_add_fetch(&s_jobs, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_hist[n == 0 ? 0 : n <= 16 ? 1 : n <= 48 ? 2 : n <= 64 ? 3 : 4], 1, __ATOMIC_RELAXED);
    if (n <= 64 && n > __atomic_load_n(&s_max, __ATOMIC_RELAXED)) __atomic_store_n(&s_max, n, __ATOMIC_RELAXED);
    if ((k & 0xFFFFu) == 0)
        fprintf(stderr, "[clip-input] %llu jobs; items per job: none %d, 1-16 %d, 17-48 %d, 49-64 %d, OVER 64 %d; most (within 64) %llu\n",
                k, s_hist[0], s_hist[1], s_hist[2], s_hist[3], s_hist[4], __atomic_load_n(&s_max, __ATOMIC_RELAXED));
    if (n <= 64 && !wild) return;
    static int s_n;
    const int i = __atomic_add_fetch(&s_n, 1, __ATOMIC_RELAXED);
    if (i > 12) return;
    static char buf[8192];
    static int s_lock;
    while (__atomic_exchange_n(&s_lock, 1, __ATOMIC_ACQUIRE)) HS_INIT_WAIT();
    int o = snprintf(buf, sizeof buf, "[clip-input] BAD #%d (job %llu): %u items (the job holds 64)%s; params at LS 0x%05X, input 0x%07X, "
                     "output 0x%07X, image %d\n", i, k, n, wild ? ", block address outside the buffer area" : "", p, in, out, (int)ctx->image_id);
    for (int blk = 0; blk < 4; blk++) {
        const uint32_t base = blk == 0 ? 0xC00u : blk == 1 ? p : blk == 2 ? (in & 0x3FFF0u) : (in & 0x3FFF0u) + 0xC0u;
        const uint32_t len = blk == 0 ? 0x100u : blk == 1 ? 0x80u : blk == 2 ? 0x40u : 0xC0u;
        o += snprintf(buf + o, sizeof buf - o, "[clip-input]   %s\n", blk == 0 ? "descriptor (LS 0xC00):" : blk == 1 ? "block table:" : blk == 2 ? "input +0x00:" : "input +0xC0:");
        for (uint32_t a = 0; a < len && o < (int)sizeof buf - 128; a += 16)
            o += snprintf(buf + o, sizeof buf - o, "[clip-input]     +%03X: %08X %08X %08X %08X\n", a,
                          spu_ls_read32(ctx, base + a), spu_ls_read32(ctx, base + a + 4),
                          spu_ls_read32(ctx, base + a + 8), spu_ls_read32(ctx, base + a + 12));
    }
    fputs(buf, stderr);
    fflush(stderr);
    __atomic_store_n(&s_lock, 0, __ATOMIC_RELEASE);
}
#endif

#ifdef JN_KERNEL_ROOT
/* made-up inputs for the hand-written function, each checked like a real call; then everything back */
static void stress(spu_context* ctx, void (*lifted)(spu_context*), int (*nat)(spu_context*), unsigned addr, uint32_t ret)
{
    enum { LS = SPU_LS_SIZE, G = (int)sizeof ctx->gpr };
    static unsigned long long s_seed;
    if (!t_sbuf) t_sbuf = (uint8_t*)malloc(LS + G);
    memcpy(t_sbuf, ctx->ls, LS);
    memcpy(t_sbuf + LS, ctx->gpr, G);
    const uint32_t ie = ctx->int_enable, pc = ctx->pc;
    for (unsigned i = 0; i < g_stress; i++) {
        JN_KERNEL_STRESS_PREP(ctx, __atomic_add_fetch(&s_seed, 1, __ATOMIC_RELAXED));
        if (JN_KERNEL_OK(ctx)) { check(ctx, lifted, nat, addr, ret); __atomic_fetch_add(&g_stressed, 1, __ATOMIC_RELAXED); }
        else __atomic_fetch_add(&g_stress_declined, 1, __ATOMIC_RELAXED);
        memcpy(ctx->ls, t_sbuf, LS);
        memcpy(ctx->gpr, t_sbuf + LS, G);
        ctx->int_enable = ie;
        ctx->pc = pc;
    }
}
/* the on/off turn of the job this call belongs to: one look at the clock a job, not one a call
 * (the lifted sort calls itself, and a clock read is a system call on the PS5) */
static int ab_off_job(spu_context* ctx)
{
    const uint32_t j = wwsjob_native_job_seq(ctx);
    if (!t_ab_have || j != t_ab_job) { t_ab_job = j; t_ab_have = 1; t_ab_val = ab_off(); }
    return t_ab_val;
}
#endif

#ifdef JN_OUTER
/* one level up: the lifted function around the roots, with the roots native inside it, against itself with them lifted */
static JN_TLS int t_outer; static JN_TLS uint32_t t_outer_job; static JN_TLS void (*t_outer_fn)(spu_context*);
static unsigned long long g_outer;
static int outer_run(spu_context* ctx)
{
    const uint32_t ret = ctx->gpr[0]._u32[0] & 0x3FFFCu;
    const int b = t_bypass; void (*const fn)(spu_context*) = t_outer_fn;
    t_bypass = 0; t_outer_job = wwsjob_native_job_seq(ctx); t_outer = 1;
    fn(ctx);
    spu_drain_call(ctx, ret);
    t_outer = 0; t_bypass = b;
    const unsigned long long n = __atomic_add_fetch(&g_outer, 1, __ATOMIC_RELAXED);
    if (n == 100 || (n & 0xFFFFu) == 0) fprintf(stderr, "[" JN_TAG "] one level up: %llu calls checked, MISMATCHES %llu; whole calls inside: sampler %llu (not taken %llu), key search %llu (not taken %llu); transfers compared: %llu commands, %llu puts, %llu bytes put, calls with a difference %llu, input changed %llu\n",
                                                n, g_bad, g_full_n[0], g_full_not[0], g_full_n[1], g_full_not[1], g_xf_cmds, g_xf_puts, g_xf_put_bytes, g_xf_bad, g_xf_input);
    return 0;
}
#endif

/* The hook at the top of a lifted root. 1 = done here (the lifted function returns at once);
 * 0 = run the lifted body. */
int hs_jobnt_hook(spu_context* ctx, void (*lifted)(spu_context*), int (*nat)(spu_context*), unsigned addr)
{
    int mode = g_mode;
    if (__builtin_expect(mode < 0, 0)) mode = init();
#ifdef JN_SKIP
    if (JN_SKIP(addr)) return 0;                  /* a kernel handed its call back: the lifted function runs */
#endif
    {   /* the lean-exits switch (hs_lean.c): its turns and report ride on the job hooks */
        extern void hs_lean_tick(void);
        static JN_TLS unsigned t_lt;
        if (__builtin_expect(!(++t_lt & 1023u), 0)) hs_lean_tick();
    }
#ifdef JN_PRE_HOOK
    JN_PRE_HOOK(ctx);                       /* a module's own per-call work, whatever the mode (hs_jobnt_army2.c) */
#endif
    if (__builtin_expect(t_bypass, 0) && wwsjob_native_job_seq(ctx) != t_bypass_job) t_bypass = 0;   /* left over from a job that ended inside check() */
#ifdef JN_CLIP_INPUT_DIAG
    { static int s_diag = -1;               /* HS_CLIP_DIAG=1 (off by default): what each culling job was handed */
      if (__builtin_expect(s_diag < 0, 0)) { const char* e = getenv("HS_CLIP_DIAG"); s_diag = e && *e == '1'; }
      if (s_diag && !t_bypass) clip_input_diag(ctx); }
#endif
#ifdef JN_CLIP_EXACT_TREE
    /* Degenerate shadow cascades (port/ext/hs_clip_exact.c): the worker on the exact twin of
     * the tree, whatever the mode -- the host's floats cannot run this job. */
    if (!t_bypass) {
        extern int hs_clip_root_need(spu_context*); extern int JN_CLIP_EXACT_TREE(spu_context*);
        const uint32_t xret = ctx->gpr[0]._u32[0] & 0x3FFFCu;
        if (ctx->host_depth && (ctx->drain_ret_pc & 0x3FFFCu) == xret && hs_clip_root_need(ctx)) {
#if defined(__x86_64__) || defined(_M_X64)
            extern void hs_clip_exact_time(unsigned long long ticks);
            extern int hs_clip_exact_timing;
            const unsigned long long xt0 = hs_clip_exact_timing ? __rdtsc() : 0;
            const int rc = JN_CLIP_EXACT_TREE(ctx);
            if (hs_clip_exact_timing) hs_clip_exact_time(__rdtsc() - xt0);
#else
            const int rc = JN_CLIP_EXACT_TREE(ctx);
#endif
            if (rc == 0) { ctx->pc = xret; return 1; }
            if (rc == 1) { g_spu_trampoline_fn = spu_indirect_branch; return 1; }   /* left the tree: the lift goes on (never seen) */
            if (rc == 2) return 1;                                                  /* a stop: the runtime ended the job (wwsjob_native_job_stop) */
            fprintf(stderr, "[" JN_TAG "] FATAL: exact root 0x%05X: return stack overflow\n", addr);
            abort();
        }
    }
#endif
    if (!mode || t_bypass) return 0;
#ifdef JN_OUTER
    if (__builtin_expect(t_outer, 0)) {                    /* inside the check one level up: the roots run native, nothing is checked again */
        if (wwsjob_native_job_seq(ctx) != t_outer_job) t_outer = 0;
        else {
            const uint32_t oret = ctx->gpr[0]._u32[0] & 0x3FFFCu;
            if (JN_OUTER(addr) || (g_skip_root && addr == g_skip_root) || !ctx->host_depth || (ctx->drain_ret_pc & 0x3FFFCu) != oret) return 0;
            run(ctx, nat, addr, oret);
            return 1;
        }
    }
    if (mode == 2 && JN_OUTER(addr)) {
        const uint32_t oret = ctx->gpr[0]._u32[0] & 0x3FFFCu;
        if (!ctx->host_depth || (ctx->drain_ret_pc & 0x3FFFCu) != oret) return 0;
        t_outer_fn = lifted;
        check(ctx, lifted, outer_run, addr, oret);
        return 1;
    }
#endif
    if (g_skip_root && addr == g_skip_root) return 0;
    if (g_skip_root2 && addr == g_skip_root2) return 0;
#ifdef JN_FAST
    if (mode == 1) { int done; if (JN_FAST(ctx, nat, addr, done)) return done; }
#endif
#ifdef JN_ROOT_LIFTED
    /* a root with a switch of its own (hs_jobnt_anim.c): lifted while that switch is off */
    const int root_lifted = JN_ROOT_LIFTED(addr);
    if (root_lifted && addr != g_time_root) return 0;
#else
    enum { root_lifted = 0 };
#endif
#ifdef JN_KERNEL_ROOT
    if (mode >= 3) {
        if (addr != JN_KERNEL_ROOT) return 0;             /* every other root stays lifted */
        nat = JN_KERNEL_FN;
        if (g_ab && ab_off_job(ctx)) return 0;
    } else
#endif
    if (g_ab && ab_off()) return 0;
    const unsigned long long c = __atomic_add_fetch(&g_calls, 1, __ATOMIC_RELAXED);
    if ((c & 0x3FFFu) == 0 || c == 64 || c == 1024) report("so far");
#ifdef JN_KERNEL_ROOT
    if (mode >= 3 && (c & 0x1FFu) == 0) { if (c & 0x3FFFu) report("so far"); kernel_report(); }
#endif
    /* only as a lifted call whose caller drains to this return address (the lift's own call) */
    const uint32_t ret = ctx->gpr[0]._u32[0] & 0x3FFFCu;
    if (!ctx->host_depth || (ctx->drain_ret_pc & 0x3FFFCu) != ret) {
        const unsigned long long n = __atomic_add_fetch(&g_skipped, 1, __ATOMIC_RELAXED);
        if (n <= 4) fprintf(stderr, "[" JN_TAG "] root 0x%05X not taken: depth %u, drain return 0x%05X, link 0x%05X\n",
                            addr, (unsigned)ctx->host_depth, (unsigned)(ctx->drain_ret_pc & 0x3FFFCu), ret);
        return 0;
    }
    if (root_lifted) {
#if defined(__x86_64__) || defined(_M_X64)
        /* the stopwatch on the lifted function: run from here, as the check runs it */
        const unsigned long long t0 = __rdtsc();
        t_bypass_job = wwsjob_native_job_seq(ctx);
        t_bypass++;
        lifted(ctx);
        spu_drain_call(ctx, ret);
        t_bypass--;
        time_add(1, __rdtsc() - t0);
        return 1;
#else
        return 0;
#endif
    }
#ifdef JN_KERNEL_ROOT
    if (mode >= 3) {
        if (mode == 4) {
            if (++t_n % g_every) return 0;
            if (g_stress) stress(ctx, lifted, nat, addr, ret);
        }
        if (!JN_KERNEL_OK(ctx)) { __atomic_fetch_add(&hs_jobnt_fast_miss, 1, __ATOMIC_RELAXED); return 0; }   /* the lifted function runs */
        if (mode == 4 || (g_spot && !(++t_n % g_spot))) check(ctx, lifted, nat, addr, ret);
        else run(ctx, nat, addr, ret);
        return 1;
    }
#endif
    if (mode == 2 || mode == 4) {
        if (++t_n % g_every) return 0;
        check(ctx, lifted, nat, addr, ret);
        return 1;
    }
    if (g_spot && !(++t_n % g_spot)) { check(ctx, lifted, nat, addr, ret); return 1; }
#if defined(__x86_64__) || defined(_M_X64)
    if (__builtin_expect(g_time_root && addr == g_time_root, 0)) {
        const unsigned long long t0 = __rdtsc();
        run(ctx, nat, addr, ret);
        time_add(0, __rdtsc() - t0);
        return 1;
    }
#endif
    JN_FS_BEFORE(ctx);
    run(ctx, nat, addr, ret);
    JN_FS_AFTER(addr);
    return 1;
}
