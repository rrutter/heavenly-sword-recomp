/* hs_spu_ctl.c -- the run-time switch, the start-up proof and the on/off turns for
 * port/ext/hs_spu_ctl.h (the SPU's insertion masks computed in a register).
 *
 *   HS_SPU_CTL=0|1|2     the helpers as they are / the register forms / both on every use, compared
 *                        ("[spu-ctl] ... MISMATCHES n" at every turn and every 10 s in mode 2).
 *   HS_SPU_CTL_AB=<s>    on/off turns of s seconds, "[spu-ctl] on|off".
 * At start-up every position (0..63, so every low-four-bit pattern four times over) of every kind
 * is compared with the helper's result; a difference switches the feature off for the run.
 * hs_spu_ctl_tick() rides on the job hooks (hs_lean_tick in hs_lean.c, hs_flags_hook). */
#define HS_SPU_CTL_NO_MACROS
#include "hs_spu_ctl.h"
#include "hs_init_wait.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef HS_SPU_CTL_DEFAULT
#  define HS_SPU_CTL_DEFAULT 0
#endif

int hs_spu_ctl_fast;
static int g_mode = -1, g_ab, g_last = -1;
static unsigned long long g_bad, g_used;
static long long g_report;

void hs_spu_ctl_tick(void);
void hs_spu_ctl_used(void) { __atomic_add_fetch(&g_used, 1, __ATOMIC_RELAXED); }
void hs_spu_ctl_bad(int kind)
{
    static const char* const names[7] = { "cwx", "chx", "cbx", "cdx", "chd", "cbd", "cdd" };
    const unsigned long long n = __atomic_add_fetch(&g_bad, 1, __ATOMIC_RELAXED);
    if (n <= 8) fprintf(stderr, "[spu-ctl] MISMATCH #%llu: the register form of %s differs from the helper\n", n, names[kind >= 0 && kind < 7 ? kind : 0]);
}

static long long ctl_now_s(void)
{
    struct timespec ts;
#if defined(_WIN32)
    timespec_get(&ts, TIME_UTC);
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
    return (long long)ts.tv_sec;
}

#if SPU_X86
static int ctl_selftest(void)       /* 1 = passed */
{
    unsigned bad = 0, n = 0;
    for (uint32_t pos = 0; pos < 64; pos++) {
        u128 a, b;
        memset(&a, 0, sizeof a); memset(&b, 0, sizeof b);
        /* the position split over both operands, with other words filled to show they are not read */
        a._u32[0] = 0x3F000u + pos * 5u; b._u32[0] = (uint32_t)(0u - pos * 4u) + 0x40u; a._u32[1] = 0xDEADBEEFu; b._u32[2] = 0x12345678u;
        const uint32_t p = a._u32[0] + b._u32[0];
        const int i7 = (int)(pos & 63u) - 32;
        const uint32_t q = a._u32[0] + (uint32_t)i7;
        n += 7;
        bad += !hs_ctl_same(hs_ctl_w(p), spu_cwx(a, b));
        bad += !hs_ctl_same(hs_ctl_h(p), spu_chx(a, b));
        bad += !hs_ctl_same(hs_ctl_b(p), spu_cbx(a, b));
        bad += !hs_ctl_same(hs_ctl_d(p), spu_cdx(a, b));
        bad += !hs_ctl_same(hs_ctl_h(q), spu_chd(a, i7));
        bad += !hs_ctl_same(hs_ctl_b(q), spu_cbd(a, i7));
        bad += !hs_ctl_same(hs_ctl_d(q), spu_cdd(a, i7));
    }
    fprintf(stderr, "[spu-ctl] self-test: %u masks (every kind, every position) against the helpers, MISMATCHES %u\n", n, bad);
    return !bad;
}
#else
static int ctl_selftest(void) { return 0; }
#endif

static void ctl_init(void)
{
    static int s_lock;
    while (__atomic_exchange_n(&s_lock, 1, __ATOMIC_ACQUIRE)) HS_INIT_WAIT();   /* the holder prints: give up the CPU */
    if (g_mode < 0) {
        const char* e = getenv("HS_SPU_CTL");
        int mode = e && *e ? atoi(e) : HS_SPU_CTL_DEFAULT;
        if (mode < 0 || mode > 2) mode = 0;
        e = getenv("HS_SPU_CTL_AB");
        g_ab = e && atoi(e) > 0 ? atoi(e) : 0;
        fprintf(stderr, "[spu-ctl] insertion masks of the lifted job code computed in a register: %s\n",
                mode == 1 ? "ON" : mode == 2 ? "ON, and every use compared with the helper" : "off (HS_SPU_CTL=1)");
        if (mode && !ctl_selftest()) { mode = 0; fprintf(stderr, "[spu-ctl] self-test failed: switched OFF\n"); }
        if (!g_ab) __atomic_store_n(&hs_spu_ctl_fast, mode, __ATOMIC_RELAXED);
        g_report = ctl_now_s();
        __atomic_store_n(&g_mode, mode, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&s_lock, 0, __ATOMIC_RELEASE);
}

void hs_spu_ctl_tick(void)
{
    int mode = __atomic_load_n(&g_mode, __ATOMIC_ACQUIRE);
    if (__builtin_expect(mode < 0, 0)) { ctl_init(); mode = g_mode; }
    if (!mode) return;
    if (!g_ab && mode != 2) return;
    const long long t = ctl_now_s();
    if (g_ab) {
        const int w = (int)((t / g_ab) & 1);                  /* window 0 on, 1 off */
        if (__atomic_exchange_n(&g_last, w, __ATOMIC_RELAXED) != w) {
            __atomic_store_n(&hs_spu_ctl_fast, w ? 0 : mode, __ATOMIC_RELAXED);
            fprintf(stderr, "[spu-ctl] %s\n", w ? "off" : "on");
        }
    }
    if (mode == 2) {
        const long long r = __atomic_load_n(&g_report, __ATOMIC_RELAXED);
        if (t - r >= 10 && __atomic_compare_exchange_n(&g_report, (long long*)&r, t, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            fprintf(stderr, "[spu-ctl] %llu uses compared with the helper so far, MISMATCHES %llu\n",
                    __atomic_load_n(&g_used, __ATOMIC_RELAXED), __atomic_load_n(&g_bad, __ATOMIC_RELAXED));
    }
}
