/* HS_ANIM_PLACE=1 (off; build option HS_ANIM_PLACE_COPIES=n): does the speed of the soldier animation's
 * root 0x10EE8 depend on where its code lies in memory? A measurement only.
 *
 * Why: on the PC the same machine code ran 25 to 40% slower in some copies of one program file than in
 * others (docs/code_placement_2026-12-23.md). The build holds n copies of the function besides the normal
 * one; each worker runs 256 calls in a row on one copy, then takes the next. All copies are the same
 * source and give the same result. The first 16 calls of a block (cold code) are not counted.
 * Off: one load and one branch a call. */
#include <string.h>
int nt_b2bca427_10EE8(spu_context*);
#define PL_DECL(k) int nt_b2bca427_10EE8_P##k(spu_context*);
HS_ANIM_PLACE_LIST(PL_DECL)
#define PL_NAME(k) nt_b2bca427_10EE8_P##k,
static int (*const pl_fn[])(spu_context*) = { nt_b2bca427_10EE8, HS_ANIM_PLACE_LIST(PL_NAME) };
enum { PL_N = (int)(sizeof pl_fn / sizeof *pl_fn), PL_SUB = 32, PL_BINS = 40 * PL_SUB };
static struct { unsigned long long n, ticks; unsigned bin[PL_BINS]; } pl_s[PL_N];
static int pl_on = -1; static unsigned pl_block, pl_said;

static int pl_bin(unsigned long long t)                 /* 32 steps to a factor of two: about 2% */
{
    if (t < PL_SUB) return (int)t;
    const int e = 63 - __builtin_clzll(t); const int b = (e - 4) * PL_SUB + (int)((t >> (e - 5)) & (PL_SUB - 1));
    return b < PL_BINS ? b : PL_BINS - 1;
}
static double pl_bin_mid(int b)
{
    if (b < PL_SUB) return b;
    const int e = b / PL_SUB + 4; return (double)(1ull << e) * (1.0 + (b % PL_SUB + 0.5) / PL_SUB);
}
static void pl_report(unsigned sec)
{
    double med[PL_N], best = 0;
    for (int k = 0; k < PL_N; k++) { unsigned long long h = 0; const unsigned long long n = __atomic_load_n(&pl_s[k].n, __ATOMIC_RELAXED); int b = 0;
        while (b < PL_BINS - 1 && (h += pl_s[k].bin[b]) * 2 < n) b++;
        med[k] = pl_bin_mid(b); if (n && (!best || med[k] < best)) best = med[k]; }
    fprintf(stderr, "[anim-place] %u s: 10EE8 at %d places, the same code (copy 0 = the normal one); ticks a call\n", sec, PL_N);
    for (int k = 0; k < PL_N; k++) { const size_t a = (size_t)pl_fn[k]; const unsigned long long n = __atomic_load_n(&pl_s[k].n, __ATOMIC_RELAXED);
        fprintf(stderr, "[anim-place]  copy %2d at %p, mod 64 %2u, mod 4096 %4u, mod 16384 %5u: %8llu calls, mean %8.0f, median %8.0f, x%.3f\n", k, (void*)a, (unsigned)(a & 63), (unsigned)(a & 4095), (unsigned)(a & 16383),
                n, n ? (double)pl_s[k].ticks / (double)n : 0.0, med[k], best ? med[k] / best : 0.0); }
}
static int pl_call(spu_context* ctx, int (*nat)(spu_context*), unsigned addr)
{
    static JN_TLS unsigned t_left, t_k;
    if (__builtin_expect(pl_on <= 0, 1)) {
        if (pl_on == 0) return nat(ctx);
        const char* e = getenv("HS_ANIM_PLACE"); pl_on = e && atoi(e) > 0;
        fprintf(stderr, "[anim-place] %s (%d copies)\n", pl_on ? "on: 10EE8 runs from several copies in turns, timed" : "off", PL_N);
        if (!pl_on) return nat(ctx);
    }
    if (addr != 0x10EE8u) return nat(ctx);
    if (!t_left) { t_left = 256; t_k = __atomic_fetch_add(&pl_block, 1, __ATOMIC_RELAXED) % PL_N;
        struct timespec ts;
#if defined(_WIN32)
        timespec_get(&ts, TIME_UTC);
#else
        clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
        const unsigned w = (unsigned)(ts.tv_sec / 30); unsigned was = __atomic_load_n(&pl_said, __ATOMIC_RELAXED);
        if (was != w && __atomic_compare_exchange_n(&pl_said, &was, w, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED) && was) pl_report((unsigned)ts.tv_sec); }
    const unsigned k = t_k; const int count = t_left-- <= 240;
    const unsigned long long t0 = __rdtsc(); const int rc = pl_fn[k](ctx); const unsigned long long d = __rdtsc() - t0;
    if (count) { __atomic_fetch_add(&pl_s[k].n, 1, __ATOMIC_RELAXED); __atomic_fetch_add(&pl_s[k].ticks, d < 20000000ull ? d : 20000000ull, __ATOMIC_RELAXED); __atomic_fetch_add(&pl_s[k].bin[pl_bin(d)], 1, __ATOMIC_RELAXED); }
    return rc;
}
#define JN_CALL(ctx, nat, addr) pl_call(ctx, nat, addr)
