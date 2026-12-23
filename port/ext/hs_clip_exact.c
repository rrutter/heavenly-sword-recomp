/* Visibility-culling ("clipper") job, module 42DDB402: its shadow-cascade setup
 * (function 0x4088) with exact SPU floats when the cascade ranges are degenerate.
 *
 * The job modules are compiled with the host's own floats (SPU_FAST_FLOAT_ONLY). The
 * SPU has no infinity and no NaN: a reciprocal of zero is a huge ordinary number, and
 * arithmetic saturates. 0x4088 builds three shadow-cascade frusta from four distances
 *
 *     d[i] = near + (far - near) * fraction[i] * 0.01        (input block +0xD0, +0xD4, +0xE0..)
 *
 * and divides by d[i+1] - d[i]. In the cutscene after the Roach's first shell rip the
 * fractions are 0.005, 0.05, 0.05, 0.5: the middle cascade has zero depth. The host gives
 * infinity, then NaN (inf * 0), every frustum corner is NaN, and the game's own assertion
 * in 0x6290 (`stop 0x3FFF` unless the corners' box has max > min) fires: the job is lost
 * (black background: nothing is visible), and before 2026-12-09 it then ran on into
 * garbage (PS5: one job never ended, the picture froze with the audio playing on).
 *
 * So: when the input is degenerate, 0x4088 (with its callee 0x6290) is run by the SDK's
 * SPU interpreter instead, whose float helpers are the exact ones (SPU_FAST_FLOAT=0, the
 * default) -- what the PS3 computes. Every other call takes the fast code as before; the
 * test costs a few float operations a job.
 *
 *   HS_CLIP_EXACT=1   (default) exact when the cascade input is degenerate
 *   HS_CLIP_EXACT=0   never (the old behaviour: the assertion fires)
 *   HS_CLIP_EXACT=2   always exact (test: the interpreter on every culling job)
 *
 * The second case (12-15, chapter 5 "Bohan's Army"): an object whose bounding box (main
 * memory, 32 bytes: min, max; the worker fetches it with its GETL into LS 0x77C0 + 32*i) holds
 * min = 0xFFF50000, max = 0x7FF50000 in all four words: about -/+6.5e38 on the SPU, an
 * "everywhere" box the game gives some objects. On the host both are NaN. The box's centre
 * (min + max) * 0.5 is then whichever NaN the compiled add returns first, and the compiler
 * may put the operands either way round: the lifted worker gets +NaN, the native tree -NaN,
 * and the culling compares (integer keys, the sign counts) put the object into three shadow
 * cascades in one and none in the other (HS_CLIP_NATIVE=4: 2 of 5 chapter-5 runs mismatched,
 * 1.0 in a box's fourth word where the lifted job leaves 5,000,000). Neither is what the PS3
 * computes (centre 0, a huge radius): no host-float build can be exact here. So a job whose
 * object boxes hold any word with exponent 255 runs, as a whole, on the exact tree too
 * (hs_clip_root_need: the boxes are read from main memory at the worker's entry, by the input
 * block's object records: count at +0x100, 12-byte records from +0x110, word 0 = the box's
 * address). HS_CLIP_EXACT_BOX=0 turns this case off (the fast job, as before); =2 only counts
 * such jobs (a test: they run as before).
 *
 * Two callers: the lifted function's first line (scripts/spu_native_hooks.py
 * 4088=hs_clip_casc_hook, port/cmake/hs_spu_extra.cmake) and the native tree's call site
 * (scripts/spu_native_tree_jm.py --pre 4088=hs_clip_casc). */
#include "spu_context.h"
#include "spu_interp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(__x86_64__) || defined(_M_X64)
#  include <x86intrin.h>
#endif

static int g_mode = -1, g_box = 1, g_box_time;
int hs_clip_exact_timing;                                         /* = g_box_time, for port/ext/hs_jobnt.c */
static unsigned long long g_x_runs, g_x_tsc;                      /* the exact tree's runs and their time */
void hs_clip_exact_time(unsigned long long ticks) { __atomic_fetch_add(&g_x_runs, 1, __ATOMIC_RELAXED); __atomic_fetch_add(&g_x_tsc, ticks, __ATOMIC_RELAXED); }
static unsigned long long g_box_calls, g_box_recs, g_box_tsc;   /* HS_CLIP_EXACT_TIME=1: what the box test costs */
static unsigned long long g_exact, g_failed, g_root_exact, g_root_box;

static void at_exit(void)
{
    fprintf(stderr, "[clip-exact] at exit: mode %d, workers run on the exact tree %llu (of them for an object box with SPU-only values; such jobs seen: %llu), cascade setups (0x4088) run by the interpreter %llu, not finished %llu\n",
            g_mode, g_root_exact, g_root_box, g_exact, g_failed);
    if (g_box_time && g_box_calls)
        fprintf(stderr, "[clip-exact] box test: %llu jobs, %.1f object records a job, %.0f TSC ticks a job\n",
                g_box_calls, (double)g_box_recs / g_box_calls, (double)g_box_tsc / g_box_calls);
    if (g_box_time && g_x_runs)
        fprintf(stderr, "[clip-exact] exact tree: %llu jobs, %.0f TSC ticks a job\n", g_x_runs, (double)g_x_tsc / g_x_runs);
}

/* hs_clip_ffix.h: an estimate of 1/0 or 1/sqrt(0), out of the host's range, becomes +-2^125 */
static int g_fi_on = 1, g_fi_ab, g_fi_last = -1;
static unsigned long long g_fi_hits[2];                          /* [1] clamped, [0] left as they were */
u128 hs_clip_fi_big(u128 r)
{
    const int on = __atomic_load_n(&g_fi_on, __ATOMIC_RELAXED);
    const unsigned long long n = __atomic_add_fetch(&g_fi_hits[on], 1, __ATOMIC_RELAXED);
    if (n <= 2 || (n & (n - 1)) == 0)
        fprintf(stderr, "[clip-fi] so far: %llu estimates of 1/0 clamped, %llu left\n",
                __atomic_load_n(&g_fi_hits[1], __ATOMIC_RELAXED), __atomic_load_n(&g_fi_hits[0], __ATOMIC_RELAXED));
    if (on)
        for (int i = 0; i < 4; i++)
            if ((r._u32[i] & 0x7FFFFFFFu) > 0x7E000000u) r._u32[i] = (r._u32[i] & 0x80000000u) | 0x7E000000u;
    return r;
}
static void fi_turn(void)                                        /* HS_CLIP_FI_FINITE_AB: once a job, at its cascade setup */
{
    struct timespec ts;
#if defined(_WIN32)
    timespec_get(&ts, TIME_UTC);
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
    const int on = !((ts.tv_sec / g_fi_ab) & 1);
    if (__atomic_exchange_n(&g_fi_last, on, __ATOMIC_RELAXED) == on) return;
    __atomic_store_n(&g_fi_on, on, __ATOMIC_RELAXED);
    fprintf(stderr, "[clip-fi] %s\n", on ? "on" : "off");
}

static int init(void)
{
    const char* e = getenv("HS_CLIP_EXACT");
    int m = e && *e ? atoi(e) : 1;
    if (m < 0 || m > 2) m = 1;
    const char* ff = getenv("SPU_FAST_FLOAT");
    if (m && ff && *ff && *ff != '0')
        fprintf(stderr, "[clip-exact] SPU_FAST_FLOAT=%s: the interpreter's floats are the fast ones too, so the exact rerun is NOT exact\n", ff);
    { const char* b = getenv("HS_CLIP_EXACT_BOX"); g_box = b && *b == '0' ? 0 : b && *b == '2' ? 2 : 1; }   /* 2: count such jobs only (test) */
    { const char* t = getenv("HS_CLIP_EXACT_TIME"); g_box_time = hs_clip_exact_timing = t && *t == '1'; }
    { const char* f = getenv("HS_CLIP_FI_FINITE"); if (f && *f == '0') __atomic_store_n(&g_fi_on, 0, __ATOMIC_RELAXED); }
    { const char* f = getenv("HS_CLIP_FI_FINITE_AB"); g_fi_ab = f ? atoi(f) : 0; if (g_fi_ab < 0) g_fi_ab = 0; }
    if (__sync_bool_compare_and_swap(&g_mode, -1, m)) {
        fprintf(stderr, "[clip-fi] 1/0 in the culling job stays a large number: %s\n", g_fi_ab ? "in turns" : g_fi_on ? "on" : "off");
        fprintf(stderr, "[clip-exact] HS_CLIP_EXACT=%d (culling job: shadow-cascade setup 0x4088 with exact SPU floats %s)\n", m,
                m == 0 ? "never" : m == 1 ? "when its ranges are degenerate" : "always");
        atexit(at_exit);
    }
    return g_mode;
}

static inline uint32_t rd32(const uint8_t* ls, uint32_t a)
{
    a &= 0x3FFFCu;
    return ((uint32_t)ls[a] << 24) | ((uint32_t)ls[a + 1] << 16) | ((uint32_t)ls[a + 2] << 8) | ls[a + 3];
}
static inline float f32(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
/* an ordinary number or a true zero (no infinity, NaN or denormal) */
static inline int plain(uint32_t b) { const uint32_t e = (b >> 23) & 0xFFu; return e != 0xFFu && (e != 0 || (b << 1) == 0); }
static inline float mag(float x) { return x < 0 ? -x : x; }

/* The input block's camera words: near, far, a field-of-view term, aspect, four fractions. */
static int degenerate(const uint8_t* ls, uint32_t in)
{
    uint32_t w[8];
    in &= 0x3FFF0u;
    for (int k = 0; k < 8; k++) {
        w[k] = rd32(ls, in + 0xD0u + 4u * (uint32_t)k);
        if (!plain(w[k])) return 1;
    }
    if ((w[3] << 1) == 0) return 1;                 /* aspect 0: its reciprocal */
    const float nr = f32(w[0]), range = f32(w[1]) - nr;
    float d[4];
    for (int i = 0; i < 4; i++) d[i] = range * f32(w[4 + i]) * 0.01f + nr;
    /* a cascade of no depth. The lifted code may round d differently by a unit in the
     * last place, so anything within 1e-5 of nothing counts: the exact path is the more
     * faithful one, an extra run of it costs only time. */
    for (int i = 0; i < 3; i++) {
        const float x = mag(d[i + 1] - d[i]), m = mag(d[i]) + mag(d[i + 1]);
        if (!(x > 1e-5f * m)) return 1;
    }
    return 0;
}

/* Any object box of the job (main memory) with a word of exponent 255: a number only the SPU
 * has (the host reads infinity or NaN). in = the job's input block in local store. */
extern uint8_t* vm_base;
static int box_spu_only(const uint8_t* ls, uint32_t in)
{
    in &= 0x3FFF0u;
    uint32_t n = rd32(ls, in + 0x100u);
    const uint32_t room = (0x40000u - (in + 0x110u)) / 12u;
    if (n > room) n = room;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t ea = rd32(ls, in + 0x110u + 12u * i);
        if (!ea) continue;
        const uint8_t* const p = vm_base + ea;
        uint32_t w[8];
        memcpy(w, p, 32);
        uint32_t hit = 0;
        /* the words are big-endian: exponent = low 7 bits of byte 0 and the top bit of byte 1 */
        for (int k = 0; k < 8; k++) hit |= (w[k] & 0x807Fu) == 0x807Fu;
        if (hit) return 1;
    }
    return 0;
}

/* 1 = this call of 0x4088 must be the exact one. in = its first argument ($3): the job's
 * input block in local store. */
int hs_clip_casc_need(const uint8_t* ls, uint32_t in)
{
    int mode = g_mode;
    if (__builtin_expect(mode < 0, 0)) mode = init();
    if (__builtin_expect(g_fi_ab, 0)) fi_turn();
    if (mode == 1) return degenerate(ls, in);
    return mode == 2;
}

/* Run 0x4088 from its entry to its return by interpretation. On entry the context is as
 * at the function's first instruction ($0 = return address, $1 = stack pointer, $3 = input
 * block, $4 = destination); on return it is as after the function's own `bi $r0`. */
void hs_clip_casc_exact(spu_context* ctx)
{
    const uint32_t ret = ctx->gpr[0]._u32[0] & 0x3FFFCu, sp = ctx->gpr[1]._u32[0], in = ctx->gpr[3]._u32[0] & 0x3FFF0u;
    const unsigned long long n = __atomic_add_fetch(&g_exact, 1, __ATOMIC_RELAXED);
    if (g_mode == 1 && (n <= 4 || (n & (n - 1)) == 0))
        fprintf(stderr, "[clip-exact] #%llu: degenerate shadow cascades (near %g far %g fractions %g %g %g %g): 0x4088 with exact SPU floats\n",
                n, f32(rd32(ctx->ls, in + 0xD0)), f32(rd32(ctx->ls, in + 0xD4)), f32(rd32(ctx->ls, in + 0xE0)),
                f32(rd32(ctx->ls, in + 0xE4)), f32(rd32(ctx->ls, in + 0xE8)), f32(rd32(ctx->ls, in + 0xEC)));
    ctx->pc = 0x4088u;
    if (!spu_interp_finish(ctx, ret, sp)) {
        /* the SPU stopped inside it (its assertion ends the job before we get here; this is
         * any other stop) */
        const unsigned long long k = __atomic_add_fetch(&g_failed, 1, __ATOMIC_RELAXED);
        if (k <= 8)
            fprintf(stderr, "[clip-exact] 0x4088 did not return: stopped at 0x%05X (stop 0x%04X)\n", ctx->pc & 0x3FFFCu,
                    (unsigned)ctx->stop_code);
        /* the interpreter only notes a stop; the runtime's handler ends a native job on the
         * game's assertion (it does not return then) */
        { extern void spu_stop(spu_context*); spu_stop(ctx); }
    }
}

/* The worker 0x57B8's entry ($3 = the job's block table): 1 = this job's cascade ranges are
 * degenerate, so the WHOLE worker must run with exact floats: the frusta 0x4088 then builds
 * are huge but ordinary numbers on the SPU, and the culling that reads them overflows on the
 * host's floats just the same (replay of the captured jobs: with only 0x4088 exact the job
 * returns, but a cascade's bounds and some visibility flags differ from the all-exact job).
 * port/ext/hs_jobnt.c then runs the exact twin of the tree (hs_clip_tree_exact.c). A build
 * without the tree has only the 0x4088 hook below. */
int hs_clip_root_need(spu_context* ctx)
{
    const uint32_t p = ctx->gpr[3]._u32[0] & 0x3FFFCu;
    const uint32_t in = rd32(ctx->ls, p) & 0x3FFF0u;
    if (!hs_clip_casc_need(ctx->ls, in)) {
        if (g_mode != 1 || !g_box) return 0;
#if defined(__x86_64__) || defined(_M_X64)
        if (__builtin_expect(g_box_time, 0)) {
            const unsigned long long t0 = __rdtsc();
            const int hit = box_spu_only(ctx->ls, in);
            __atomic_fetch_add(&g_box_tsc, __rdtsc() - t0, __ATOMIC_RELAXED);
            __atomic_fetch_add(&g_box_recs, rd32(ctx->ls, in + 0x100u), __ATOMIC_RELAXED);
            const unsigned long long c = __atomic_add_fetch(&g_box_calls, 1, __ATOMIC_RELAXED);
            if ((c & 0xFFFFu) == 0)   /* runs are often ended from outside: no at-exit line then */
                fprintf(stderr, "[clip-exact] so far: box test %llu jobs, %.1f object records a job, %.0f TSC ticks a job; exact tree %llu jobs (%llu for boxes), %.0f TSC ticks a job\n",
                        c, (double)g_box_recs / c, (double)g_box_tsc / c, g_x_runs, g_root_box, g_x_runs ? (double)g_x_tsc / g_x_runs : 0.0);
            if (!hit) return 0;
        } else
#endif
        if (!box_spu_only(ctx->ls, in)) return 0;
        if (g_box == 1) __atomic_add_fetch(&g_root_exact, 1, __ATOMIC_RELAXED);
        const unsigned long long b = __atomic_add_fetch(&g_root_box, 1, __ATOMIC_RELAXED);
        if (b <= 4 || (b & (b - 1)) == 0)
            fprintf(stderr, "[clip-exact] box #%llu: an object box with SPU-only float values (exponent 255): %s\n", b,
                    g_box == 2 ? "counted only (HS_CLIP_EXACT_BOX=2), the job runs as before" : "the worker runs with exact SPU floats");
        return g_box == 1;
    }
    const unsigned long long n = __atomic_add_fetch(&g_root_exact, 1, __ATOMIC_RELAXED);
    if (g_mode == 1 && (n <= 4 || (n & (n - 1)) == 0))
        fprintf(stderr, "[clip-exact] #%llu: degenerate shadow cascades (near %g far %g fractions %g %g %g %g): the worker runs with exact SPU floats\n",
                n, f32(rd32(ctx->ls, in + 0xD0)), f32(rd32(ctx->ls, in + 0xD4)), f32(rd32(ctx->ls, in + 0xE0)),
                f32(rd32(ctx->ls, in + 0xE4)), f32(rd32(ctx->ls, in + 0xE8)), f32(rd32(ctx->ls, in + 0xEC)));
    return 1;
}

/* The lifted 0x4088's first line: 1 = done (the lifted function returns as its `bi $r0`). */
int hs_clip_casc_hook(spu_context* ctx, void (*lifted)(spu_context*))
{
    (void)lifted;
    if (!hs_clip_casc_need(ctx->ls, ctx->gpr[3]._u32[0])) return 0;
    hs_clip_casc_exact(ctx);
    return 1;
}
