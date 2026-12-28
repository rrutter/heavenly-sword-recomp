/* hs_spu_fill.c -- the run-time switch, the start-up proof and the on/off turns for
 * port/ext/hs_spu_fill.h (a job program's start-up clear of its scratch memory in one go).
 *
 *   HS_SPU_FILL=0|1|2     the lifted loops / the one-go clear and the empty countdown loops in one step
 *                         (in the lean bodies of the modules scripts/spu_fill_native.py was run on:
 *                         batch render, renderer) / the same, and every countdown loop also run
 *                         literally and compared ("... compared, MISMATCHES n" in the 10 s line).
 *   HS_SPU_FILL_AB=<s>    on/off turns of s seconds, "[spu-fill] on|off".
 * Proof in a run: HS_SPU_LEAN=2 (hs_lean.c) runs the lean body (with the one-go clear) and the old
 * body (with the loop) from the same state on sampled calls and compares registers, pc and the whole
 * local store. At start-up 2,000 made-up clears are run both ways on a scratch local store; a
 * difference switches the feature off for the run. One line every 10 s: clears done and bytes.
 * hs_spu_fill_tick() rides on the job hooks (hs_lean_tick in hs_lean.c). */
#include "hs_spu_fill.h"
#include "hs_init_wait.h"
#include "spu_helpers.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#ifndef HS_SPU_FILL_DEFAULT
#  define HS_SPU_FILL_DEFAULT 0
#endif

int hs_spu_fill_fast;
unsigned long long hs_spu_fill_n, hs_spu_fill_bytes, hs_spu_fill_checked, hs_spu_fill_cnt;
static unsigned long long g_cnt_cmp, g_cnt_bad;
spu_context* hs_spu_fill_verify_ctx;
static int g_mode = -1, g_ab, g_last = -1;
static long long g_report;
static unsigned long long g_rep_n, g_rep_b;

void hs_spu_fill_tick(void);

static long long fill_now_s(void)
{
    struct timespec ts;
#if defined(_WIN32)
    timespec_get(&ts, TIME_UTC);
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
    return (long long)ts.tv_sec;
}

/* The closed forms of hs_spu_fill.h, written out again so the check does not lean on the inline copies. */
static void cnt_closed(int kind, u128* r, u128* f)
{
    const uint32_t d = kind ? r->_u32[0] + 1u : r->_u32[0];
    for (int i = 0; i < 4; i++) {
        r->_u32[i] -= d;
        if (kind) f->_u32[i] = r->_u32[i] == 0xFFFFFFFFu ? 0xFFFFFFFFu : 0u;
    }
}

/* The two lifted countdown loops, word for word. */
static void cnt_loop(int kind, u128* rp, u128* fp)
{
    u128 r = *rp;
    if (!kind) {
        do { r = spu_ai(r, -1); } while (r._u32[0] != 0);
    } else {
        u128 f;
        do { r = spu_ai(r, -1); f = spu_ceqi(r, -1); } while (f._u32[0] == 0);
        *fp = f;
    }
    *rp = r;
}

/* HS_SPU_FILL=2: the literal loop decides, the closed form is compared with it. */
int hs_spu_cnt_check(int kind, u128* r, u128* f)
{
    const uint32_t turns = kind ? r->_u32[0] + 1u : r->_u32[0];
    if (turns == 0 || turns > (1u << 22)) return 0;            /* too long to run twice: leave it to the lifted loop */
    u128 a = *r, fa, b = *r, fb;
    memset(&fa, 0, sizeof fa); memset(&fb, 0, sizeof fb);
    if (kind) { fa = *f; fb = *f; }
    cnt_loop(kind, &a, &fa);
    cnt_closed(kind, &b, &fb);
    __atomic_add_fetch(&g_cnt_cmp, 1, __ATOMIC_RELAXED);
    if (memcmp(&a, &b, sizeof a) || (kind && memcmp(&fa, &fb, sizeof fa))) {
        const unsigned long long n = __atomic_add_fetch(&g_cnt_bad, 1, __ATOMIC_RELAXED);
        if (n <= 8) fprintf(stderr, "[spu-fill] MISMATCH #%llu: countdown loop kind %d, %u turns: the closed form differs from the loop\n", n, kind, turns);
    }
    *r = a; if (kind) *f = fa;
    __atomic_add_fetch(&hs_spu_fill_cnt, 1, __ATOMIC_RELAXED);
    return 1;
}

/* the lifted loop, word for word */
static void fill_loop(spu_context* ctx, u128* r_3p, u128 r_4, u128 r_5, u128* r_6p, u128 r_126)
{
    u128 r_3 = *r_3p, r_6;
    do {
        spu_ls_write128(ctx, r_3._u32[0] + r_126._u32[0], r_5);
        r_3 = spu_ai(r_3, 16);
        r_6 = spu_clgt(r_4, r_3);
    } while (r_6._u32[0] != 0);
    *r_3p = r_3; *r_6p = r_6;
}

static uint32_t g_seed = 0x9E3779B9u;
static uint32_t fill_rnd(void) { g_seed ^= g_seed << 13; g_seed ^= g_seed >> 17; g_seed ^= g_seed << 5; return g_seed; }

static int fill_selftest(void)      /* 1 = passed, -1 = could not run (a write diagnostic is armed) */
{
    spu_context* ctx = (spu_context*)calloc(1, sizeof *ctx);
    uint8_t* lsA = (uint8_t*)malloc(SPU_LS_SIZE), * lsB = (uint8_t*)malloc(SPU_LS_SIZE);
    if (!ctx || !lsA || !lsB) { free(ctx); free(lsA); free(lsB); return -1; }
    unsigned bad = 0, done = 0, declined = 0;
    const int was = hs_spu_fill_fast;
    for (int t = 0; t < 2000; t++) {
        u128 r3, r4, r5, r6a, r6b, r126;
        for (int i = 0; i < 4; i++) { r3._u32[i] = fill_rnd(); r4._u32[i] = fill_rnd(); r5._u32[i] = (t & 3) ? 0u : fill_rnd(); r6a._u32[i] = r6b._u32[i] = fill_rnd(); r126._u32[i] = fill_rnd(); }
        const uint32_t start = fill_rnd() & 0x3FFFFu, len = 1u + (fill_rnd() % ((t & 7) == 7 ? 0x30000u : 0x1400u));
        r126._u32[0] = (t & 1) ? 0u : (fill_rnd() & 0x3FFF0u);
        r3._u32[0] = start; r4._u32[0] = start + len;
        if ((t % 97) == 96) r4._u32[0] = start;                     /* an end not above the start: the helper must decline */
        for (uint32_t i = 0; i < SPU_LS_SIZE; i += 4) { const uint32_t w = fill_rnd(); memcpy(lsA + i, &w, 4); }
        memcpy(lsB, lsA, SPU_LS_SIZE);
        u128 a3 = r3, b3 = r3;
        ctx->ls = lsA; fill_loop(ctx, &a3, r4, r5, &r6a, r126);
        if (g_spu_ls_wdiag != 0) { free(ctx); free(lsA); free(lsB); return -1; }
        ctx->ls = lsB;
        hs_spu_fill_fast = 1;
        const int took = hs_spu_fill16(ctx, &b3, &r4, &r5, &r6b, r126._u32[0]);
        hs_spu_fill_fast = was;
        if (!took) { declined++; fill_loop(ctx, &b3, r4, r5, &r6b, r126); } else done++;
        if (memcmp(lsA, lsB, SPU_LS_SIZE) || memcmp(&a3, &b3, sizeof a3) || memcmp(&r6a, &r6b, sizeof r6a)) bad++;
    }
    unsigned cbad = 0, cdone = 0;
    for (int t = 0; t < 4000; t++) {                               /* the countdown loops: closed form against the loop */
        const int kind = t & 1;
        u128 r, f, a, fa, b, fb;
        for (int i = 0; i < 4; i++) { r._u32[i] = fill_rnd(); f._u32[i] = fill_rnd(); }
        r._u32[0] = (t % 13) == 0 ? (kind ? 0u : 1u) : (fill_rnd() % 5000u) + (kind ? 0u : 1u);
        if ((t % 7) == 3) for (int i = 1; i < 4; i++) r._u32[i] = r._u32[0];      /* as the game has it: il fills every word */
        a = b = r; fa = fb = f;
        cnt_loop(kind, &a, &fa);
        ctx->int_enable = 0;
        hs_spu_fill_fast = 1;
        const int took = kind ? hs_spu_cnt_m1(ctx, &b, &fb) : hs_spu_cnt_nz(ctx, &b);
        hs_spu_fill_fast = was;
        cdone += took != 0;
        if (!took || memcmp(&a, &b, sizeof a) || (kind && memcmp(&fa, &fb, sizeof fa))) cbad++;
        u128 c = r, fc = f;                                         /* interrupts enabled: it must decline and touch nothing */
        ctx->int_enable = 1;
        hs_spu_fill_fast = 1;
        const int took2 = kind ? hs_spu_cnt_m1(ctx, &c, &fc) : hs_spu_cnt_nz(ctx, &c);
        hs_spu_fill_fast = was;
        ctx->int_enable = 0;
        if (took2 || memcmp(&c, &r, sizeof r) || memcmp(&fc, &f, sizeof f)) cbad++;
    }
    fprintf(stderr, "[spu-fill] self-test: 4000 made-up countdown loops in one step against the loop (%u taken), MISMATCHES %u\n", cdone, cbad);
    bad += cbad;
    free(ctx); free(lsA); free(lsB);
    __atomic_store_n(&hs_spu_fill_cnt, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&hs_spu_fill_n, 0, __ATOMIC_RELAXED); __atomic_store_n(&hs_spu_fill_bytes, 0, __ATOMIC_RELAXED); __atomic_store_n(&hs_spu_fill_checked, 0, __ATOMIC_RELAXED);
    fprintf(stderr, "[spu-fill] self-test: 2000 made-up clears run both ways on a scratch local store (%u in one go, %u left to the loop), MISMATCHES %u\n", done, declined, bad);
    return bad == 0 && done > 0;
}

static void fill_init(void)
{
    static int s_lock;
    while (__atomic_exchange_n(&s_lock, 1, __ATOMIC_ACQUIRE)) HS_INIT_WAIT();   /* the holder prints: give up the CPU */
    if (g_mode < 0) {
        const char* e = getenv("HS_SPU_FILL");
        int mode = e && *e ? atoi(e) : HS_SPU_FILL_DEFAULT;
        if (mode != 1 && mode != 2) mode = 0;
        e = getenv("HS_SPU_FILL_AB");
        g_ab = e && atoi(e) > 0 ? atoi(e) : 0;
        fprintf(stderr, "[spu-fill] a job program's start-up clear of its scratch memory in one go: %s\n", mode == 2 ? "ON, and every countdown loop also run literally and compared" : mode ? "ON" : "off (HS_SPU_FILL=1)");
        if (mode) {
            const int st = fill_selftest();
            if (st == 0) { mode = 0; fprintf(stderr, "[spu-fill] self-test failed: switched OFF\n"); }
            else if (st < 0) fprintf(stderr, "[spu-fill] self-test not run (a local-store write diagnostic is armed, so the loop is used anyway)\n");
        }
        if (!g_ab) __atomic_store_n(&hs_spu_fill_fast, mode, __ATOMIC_RELAXED);
        g_report = fill_now_s();
        __atomic_store_n(&g_mode, mode, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&s_lock, 0, __ATOMIC_RELEASE);
}

void hs_spu_fill_tick(void)
{
    int mode = __atomic_load_n(&g_mode, __ATOMIC_ACQUIRE);
    if (__builtin_expect(mode < 0, 0)) { fill_init(); mode = g_mode; }
    if (!mode) return;
    const long long t = fill_now_s();
    if (g_ab) {
        const int w = (int)((t / g_ab) & 1);                  /* window 0 on, 1 off */
        if (__atomic_exchange_n(&g_last, w, __ATOMIC_RELAXED) != w) {
            __atomic_store_n(&hs_spu_fill_fast, w ? 0 : mode, __ATOMIC_RELAXED);
            fprintf(stderr, "[spu-fill] %s\n", w ? "off" : "on");
        }
    }
    const long long r = __atomic_load_n(&g_report, __ATOMIC_RELAXED);
    if (t - r >= 10 && __atomic_compare_exchange_n(&g_report, (long long*)&r, t, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
        const unsigned long long n = __atomic_load_n(&hs_spu_fill_n, __ATOMIC_RELAXED), b = __atomic_load_n(&hs_spu_fill_bytes, __ATOMIC_RELAXED);
        fprintf(stderr, "[spu-fill] 10 s: %llu clears in one go, %llu KB (since the start %llu clears, at least %llu of them inside a call that was also run with the loop and compared; %llu empty countdown loops in one step, %llu of them compared with the loop, MISMATCHES %llu)\n",
                n - g_rep_n, (b - g_rep_b) >> 10, n, __atomic_load_n(&hs_spu_fill_checked, __ATOMIC_RELAXED),
                __atomic_load_n(&hs_spu_fill_cnt, __ATOMIC_RELAXED), __atomic_load_n(&g_cnt_cmp, __ATOMIC_RELAXED), __atomic_load_n(&g_cnt_bad, __ATOMIC_RELAXED));
        g_rep_n = n; g_rep_b = b;
    }
}
