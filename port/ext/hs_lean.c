/* hs_lean.c -- the run-time switch and the side-by-side check for scripts/spu_lean_exits.py --ab.
 *
 * A job module built with --ab hs_spu_lean carries two bodies of every register-promoted lifted
 * function: the old one (all registers written back at every exit) and the lean one (only the changed
 * ones, only on a taken exit, loads at first use). Its public function picks by hs_spu_lean.
 *
 *   HS_SPU_LEAN=0|1|2      old bodies / lean bodies / lean, and one call in HS_SPU_LEAN_EVERY (default
 *                          1024, a power of two) of every function that can run twice runs BOTH bodies
 *                          from the same state: all 128 registers, pc, the interrupt flag, the next
 *                          function and the whole local store must agree ("[spu-lean] ... MISMATCHES 0").
 *   HS_SPU_LEAN_AB=<s>     on/off turns of s seconds, "[spu-lean] on|off".
 *   HS_SPU_LEAN_BREAK=1    the control: one check in 64 has a register of the lean result spoiled.
 * The turns and the report are driven from the job hooks (hs_jobnt.c calls hs_lean_tick). */
#include "spu_context.h"
#include "hs_init_wait.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef HS_SPU_LEAN_DEFAULT
#  define HS_SPU_LEAN_DEFAULT 0
#endif

int hs_spu_lean;
unsigned hs_spu_lean_mask = 1023u;
static int g_mode = -1, g_ab, g_last = -1, g_break;
static unsigned long long g_checked, g_bad, g_nanonly;
static long long g_report;

static long long now_s(void)
{
    struct timespec ts;
#if defined(_WIN32)
    timespec_get(&ts, TIME_UTC);
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
    return (long long)ts.tv_sec;
}

static void lean_init(void)
{
    static int s_lock;
    while (__atomic_exchange_n(&s_lock, 1, __ATOMIC_ACQUIRE)) HS_INIT_WAIT();   /* the holder prints: give up the CPU */
    if (g_mode < 0) {
        const char* e = getenv("HS_SPU_LEAN");
        int mode = e && *e ? atoi(e) : HS_SPU_LEAN_DEFAULT;
        if (mode < 0 || mode > 2) mode = 0;
        e = getenv("HS_SPU_LEAN_AB");
        g_ab = e && atoi(e) > 0 ? atoi(e) : 0;
        e = getenv("HS_SPU_LEAN_EVERY");
        if (e && atoi(e) > 0) { unsigned m = 1; while (m < (unsigned)atoi(e)) m <<= 1; hs_spu_lean_mask = m - 1; }
        e = getenv("HS_SPU_LEAN_BREAK");
        g_break = e && *e == '1';
        fprintf(stderr, "[spu-lean] lean exits of the lifted job code: %s%s\n",
                mode == 1 ? "ON" : mode == 2 ? "ON, with old and lean bodies run side by side on sampled calls" : "off (HS_SPU_LEAN=1)",
                g_break ? " (HS_SPU_LEAN_BREAK=1: the check is spoiled on purpose)" : "");
        if (!g_ab) __atomic_store_n(&hs_spu_lean, mode, __ATOMIC_RELAXED);
        g_report = now_s();
        __atomic_store_n(&g_mode, mode, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&s_lock, 0, __ATOMIC_RELEASE);
}

void hs_lean_tick(void)
{
    extern void hs_spu_ctl_tick(void);
    extern void hs_spu_fill_tick(void);
    hs_spu_fill_tick();                                       /* hs_spu_fill.c: likewise */
    hs_spu_ctl_tick();                                        /* hs_spu_ctl.c: its switch rides on the same hooks */
    int mode = __atomic_load_n(&g_mode, __ATOMIC_ACQUIRE);
    if (__builtin_expect(mode < 0, 0)) { lean_init(); mode = g_mode; }
    if (!mode) return;
    const long long t = now_s();
    if (g_ab) {
        const int w = (int)((t / g_ab) & 1);                  /* window 0 on, 1 off */
        if (__atomic_exchange_n(&g_last, w, __ATOMIC_RELAXED) != w) {
            __atomic_store_n(&hs_spu_lean, w ? 0 : mode, __ATOMIC_RELAXED);
            fprintf(stderr, "[spu-lean] %s\n", w ? "off" : "on");
        }
    }
    if (mode == 2) {
        const long long r = __atomic_load_n(&g_report, __ATOMIC_RELAXED);
        if (t - r >= 10 && __atomic_compare_exchange_n(&g_report, (long long*)&r, t, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            fprintf(stderr, "[spu-lean] %llu calls run both ways, NaN-bits-only differences %llu, MISMATCHES %llu\n",
                    __atomic_load_n(&g_checked, __ATOMIC_RELAXED), __atomic_load_n(&g_nanonly, __ATOMIC_RELAXED),
                    __atomic_load_n(&g_bad, __ATOMIC_RELAXED));
    }
}

/* A difference that is no fault of the lean body: every 32-bit word that differs (registers and local store)
 * is a float NaN in BOTH results. The job modules are built with native floats; a NaN operand makes the
 * result's sign and payload depend on the operand order the compiler chose for each body (x86 returns the
 * first operand's NaN), so two compiles of the same chain may disagree in a NaN's bits and in nothing else.
 * The SPU itself never makes a NaN, so such a call is already outside what the PS3 computes: an accuracy
 * item of its own (see docs/perf_backlog.md, 2026-12-11, hair job), counted apart here. */
static int lean_nan32(uint32_t v) { return (v & 0x7F800000u) == 0x7F800000u && (v & 0x007FFFFFu) != 0; }
static int lean_nan_only(const uint8_t* a, const uint8_t* b, size_t len)
{
    for (size_t i = 0; i + 4 <= len; i += 4) {
        uint32_t x, y;
        memcpy(&x, a + i, 4); memcpy(&y, b + i, 4);
        if (x == y) continue;
        /* local store is big-endian, registers are host-order words: test both readings */
        const uint32_t xs = __builtin_bswap32(x), ys = __builtin_bswap32(y);
        if (!((lean_nan32(x) && lean_nan32(y)) || (lean_nan32(xs) && lean_nan32(ys)))) return 0;
    }
    return 1;
}

/* lean and old are the isolated bodies of one function (a transfer returns instead of tail-calling). */
void hs_lean_verify(spu_context* ctx, void (*lean)(spu_context*), void (*old)(spu_context*), const char* name)
{
    static SPU_THREAD_LOCAL uint8_t* t_buf;
    if (!t_buf) t_buf = (uint8_t*)malloc(2u * SPU_LS_SIZE + 2u * sizeof ctx->gpr);
    if (!t_buf) { old(ctx); return; }
    uint8_t* const ls0 = t_buf, * const lsA = t_buf + SPU_LS_SIZE;
    uint8_t* const g0 = lsA + SPU_LS_SIZE, * const gA = g0 + sizeof ctx->gpr;
    const uint32_t pc0 = ctx->pc, ie0 = ctx->int_enable;
    void (* const tr0)(spu_context*) = g_spu_trampoline_fn;
    memcpy(g0, ctx->gpr, sizeof ctx->gpr); memcpy(ls0, ctx->ls, SPU_LS_SIZE);

    extern spu_context* hs_spu_fill_verify_ctx;              /* hs_spu_fill.c counts the clears that get compared here */
    spu_context* none = 0;
    const int marked = __atomic_compare_exchange_n(&hs_spu_fill_verify_ctx, &none, ctx, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    lean(ctx);
    if (marked) __atomic_store_n(&hs_spu_fill_verify_ctx, (spu_context*)0, __ATOMIC_RELAXED);
    const uint32_t pcA = ctx->pc, ieA = ctx->int_enable;
    void (* const trA)(spu_context*) = g_spu_trampoline_fn;
    memcpy(gA, ctx->gpr, sizeof ctx->gpr); memcpy(lsA, ctx->ls, SPU_LS_SIZE);
    const unsigned long long n = __atomic_add_fetch(&g_checked, 1, __ATOMIC_RELAXED);
    if (__builtin_expect(g_break, 0) && !(n & 63)) gA[3 * sizeof(u128)] ^= 1;

    memcpy(ctx->gpr, g0, sizeof ctx->gpr); memcpy(ctx->ls, ls0, SPU_LS_SIZE);
    ctx->pc = pc0; ctx->int_enable = ie0; g_spu_trampoline_fn = tr0;
    old(ctx);

    const int dg = memcmp(gA, ctx->gpr, sizeof ctx->gpr) != 0, dl = memcmp(lsA, ctx->ls, SPU_LS_SIZE) != 0;
    if (__builtin_expect(dg || dl || pcA != ctx->pc || ieA != ctx->int_enable || trA != g_spu_trampoline_fn, 0)) {
        const int nan_only = pcA == ctx->pc && ieA == ctx->int_enable && trA == g_spu_trampoline_fn &&
                             (!dg || lean_nan_only(gA, (const uint8_t*)ctx->gpr, sizeof ctx->gpr)) &&
                             (!dl || lean_nan_only(lsA, ctx->ls, SPU_LS_SIZE));
        const unsigned long long b = nan_only ? 100 + __atomic_add_fetch(&g_nanonly, 1, __ATOMIC_RELAXED)
                                              : __atomic_add_fetch(&g_bad, 1, __ATOMIC_RELAXED);
        if (b <= 12 || (nan_only && b <= 102)) {
            int reg = -1; uint32_t off = 0;
            if (dg) for (reg = 0; reg < 128 && !memcmp(gA + reg * sizeof(u128), &ctx->gpr[reg], sizeof(u128)); reg++) { }
            if (dl) for (off = 0; off < SPU_LS_SIZE && lsA[off] == ctx->ls[off]; off++) { }
            fprintf(stderr, nan_only ? "[spu-lean] NaN-bits-only difference #%llu in %s: %s%s%s%s%s (first register %d, first local-store byte 0x%05X, pc lean 0x%05X old 0x%05X)\n"
                                     : "[spu-lean] MISMATCH #%llu in %s: %s%s%s%s%s (first register %d, first local-store byte 0x%05X, pc lean 0x%05X old 0x%05X)\n",
                    nan_only ? b - 100 : b, name, dg ? "registers " : "", dl ? "local-store " : "", pcA != ctx->pc ? "pc " : "",
                    ieA != ctx->int_enable ? "interrupt-flag " : "", trA != g_spu_trampoline_fn ? "next-function " : "",
                    reg, off, pcA, ctx->pc);
            /* Which registers, with both results and what they held on entry; and which entry registers
             * held a float lane that is not a finite number (two compiles of the same float chain can
             * only differ there: x86 keeps the first operand's NaN, and operand order is the compiler's). */
            int shown = 0;
            for (int r = 0; dg && r < 128 && shown < 6; r++) {
                const uint32_t* a = (const uint32_t*)(gA + r * sizeof(u128));
                const uint32_t* o = (const uint32_t*)&ctx->gpr[r];
                const uint32_t* i = (const uint32_t*)(g0 + r * sizeof(u128));
                if (!memcmp(a, o, sizeof(u128))) continue;
                shown++;
                fprintf(stderr, "[spu-lean]   r%d lean %08X %08X %08X %08X | old %08X %08X %08X %08X | on entry %08X %08X %08X %08X\n",
                        r, a[0], a[1], a[2], a[3], o[0], o[1], o[2], o[3], i[0], i[1], i[2], i[3]);
            }
            char nf[400]; int n = 0; nf[0] = 0;
            for (int r = 0; r < 128 && n < (int)sizeof nf - 8; r++) {
                const uint32_t* i = (const uint32_t*)(g0 + r * sizeof(u128));
                if ((i[0] & 0x7F800000u) == 0x7F800000u || (i[1] & 0x7F800000u) == 0x7F800000u ||
                    (i[2] & 0x7F800000u) == 0x7F800000u || (i[3] & 0x7F800000u) == 0x7F800000u)
                    n += snprintf(nf + n, sizeof nf - (size_t)n, " r%d", r);
            }
            fprintf(stderr, "[spu-lean]   entry registers with a lane whose exponent is all ones (inf/NaN as a float):%s\n", n ? nf : " none");
        }
    }
}
