/* Native call tree for the army2 job, module 423DC202 (army2_spu_ps3.mod): the same dispatcher and
 * checker as the clipper's (hs_jobnt.c), compiled once more under its own names.
 *
 * Why (PS5 log 157, Dawn Siege barrage, and the fresh-eyes report of 2026-12-10): army2 is
 * 18.5 worker-ms a frame in 41 jobs, 83% of it one loop; army3 is ONE job of 5.3-5.9 ms that
 * cannot start before the army2 jobs end, so main's "every job finished" wait is at least
 * as long as army3.
 *
 *   HS_ARMY2_NATIVE=0|1|2   lifted / native tree / check (see hs_jobnt.c).
 *
 *   HS_ARMY2_MEMO=1         the LIFTED job with its divide loop remembered (scripts/spu_lift_memo.py on
 *                           loop 0x7A58: a bit-by-bit divide by 13 of a per-soldier value, run again for
 *                           every neighbour: 31% of the job's samples on the PS5). Bit-identical by
 *                           construction; every 4096th remembered result is recomputed and compared.
 *   HS_ARMY2_MEMO=2         every remembered result recomputed and compared (the PC proof).
 *   HS_ARMY2_MEMO_AB=<s>    on/off turns of s seconds, "[army2-memo] on|off".
 *   HS_ARMY2_UDIV=1         the LIFTED job with that divide loop worked out in one step, no memory of
 *                           anything (port/ext/hs_spu_udiv.h, scripts/spu_lift_memo.py --udiv): the
 *                           line-level PS5 profile of flight 172 puts 29% of chunk 0x7A58's samples
 *                           (14% of the job) on the loop's seven statements.
 *                           About one use in 4096 (a hash of the dividend) still runs the loop as well
 *                           and compares: "[army2-udiv] ... divides run both ways ... MISMATCHES n".
 *   HS_ARMY2_UDIV=2         the loop runs as well and every result is compared (the PC proof).
 *   HS_ARMY2_UDIV_AB=<s>    on/off turns, "[army2-udiv] on|off". A start-up self-test of made-up
 *                           states runs whenever the switch is on.
 *   HS_ARMY2_FAST=1         the LIFTED job with three exact cuts in its per-neighbour pass 0x7A58
 *                           (port/ext/hs_army2_fast.h, scripts/spu_lift_memo.py --fast; from the
 *                           instruction-level read of flight 184's profile, log 225): the divide loop round
 *                           by round in vector form, the pass's four integer-to-float conversions as plain
 *                           conversions when every word is below 2^24, and the reciprocal estimate of the
 *                           constant 25.0 kept. Each is guarded on every use, so any input outside its
 *                           short form takes the lift's statement. About one divide in 4096 still runs
 *                           the loop as well and compares.
 *   HS_ARMY2_FAST=2         check mode: every use also runs the lift's statement and compares;
 *                           "[army2-fast] check: ..." counts the uses, those outside the short form, and
 *                           MISMATCHES.
 *   HS_ARMY2_FAST_AB=<s>    on/off turns, "[army2-fast] on|off".
 *   HS_ARMY2_FAST_CUTS=<n>  which cuts the switch turns on: 1 divide + 2 conversions + 4 reciprocal
 *                           (default 7, all). For measuring them one at a time on the PC.
 *                           A start-up self-test runs whenever the switch is on; a failure turns it off.
 *
 *   HS_ARMY2_SKIP=1         the LIFTED job with a skip-ahead in its soldier scan (loop 0x74AC..0x75DC, 41%
 *                           of the job's samples on the PS5): for every soldier of the battalion the scan
 *                           walks ALL soldiers (32 B records) and rejects most of them on two bytes of the
 *                           record and one flag byte of a table. hs_army2_skip_fn, called at 0x74B8
 *                           (scripts/spu_lift_call.py), moves $7 over records the lift would reject, and
 *                           only over those that are followed by another round of the loop, so every
 *                           register the lift reads afterwards is written by the lift itself.
 *   HS_ARMY2_SKIP=2         the same, and every record stepped over is also put through the lift's own
 *                           statements (a2_ref_pass, copied from the lifted block) and compared.
 *   HS_ARMY2_SKIP_AB=<s>    on/off turns, "[army2-skip] on|off". HS_ARMY2_SKIP_BREAK=1: the control.
 *   HS_ARMY2_SKIP_SELFTEST=<k>  start-up self-test size in thousands of made-up records (default 20, 0 = none).
 *
 * The tree's generated code calls hs_jobnt_army2_* (scripts/army_native_gen.sh renames them),
 * and its hook calls hs_jobnt_army2_hook (scripts/spu_jobnt_hooks.py --fn). */
#include "spu_context.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
int hs_army2_memo;                      /* read by the lifted divide loop */
static unsigned long long g_memo_bad, g_memo_n, g_memo_h;
void hs_army2_memo_bad(void)
{
    const unsigned long long n = __atomic_add_fetch(&g_memo_bad, 1, __ATOMIC_RELAXED);
    if (n <= 8) fprintf(stderr, "[army2-memo] MISMATCH #%llu: a remembered divide differs from the loop\n", n);
}
void hs_army2_memo_stat(unsigned long long lookups, unsigned long long hits)
{
    (void)lookups; (void)hits;           /* a thread's running totals; the global line counts 2^20 lookups a call */
    const unsigned long long n = __atomic_add_fetch(&g_memo_n, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&g_memo_h, hits * 1000ull / (lookups ? lookups : 1), __ATOMIC_RELAXED);
    if (n == 1 || !(n & 63))
        fprintf(stderr, "[army2-memo] %llu M divides looked up, about %.1f%% remembered (this thread), MISMATCHES %llu\n",
                n * 1048576ull / 1000000ull, (double)__atomic_load_n(&g_memo_h, __ATOMIC_RELAXED) / 10.0,
                __atomic_load_n(&g_memo_bad, __ATOMIC_RELAXED));
}
static void army2_memo_tick(spu_context* ctx);
#define JN_PRE_HOOK army2_memo_tick
#define JN_ENV  "HS_ARMY2_NATIVE"
#define JN_TAG  "army2-native"
#define JN_WHAT "army, second job (a battalion's soldiers against their neighbours)"
#define hs_jobnt_hook        hs_jobnt_army2_hook
#define hs_jobnt_fast        hs_jobnt_army2_fast
#define hs_jobnt_fast_miss   hs_jobnt_army2_fast_miss
#define hs_jobnt_callee_bail hs_jobnt_army2_callee_bail
#ifdef HS_ARMY2_DEFAULT
#  define HS_JOBNT_DEFAULT HS_ARMY2_DEFAULT
#endif
#include "hs_jobnt.c"

#ifndef HS_ARMY2_MEMO_DEFAULT
#  define HS_ARMY2_MEMO_DEFAULT 0
#endif
#ifndef HS_ARMY2_SKIP_DEFAULT
#  define HS_ARMY2_SKIP_DEFAULT 0
#endif
#include "spu_helpers.h"

int hs_army2_skip;                      /* read by the lifted soldier scan */
static int g_skip_break;
static unsigned long long g_skip_calls, g_skip_recs, g_skip_checked, g_skip_bad;
static int g_skip_quiet;

/* the lift's own test of one record, statement for statement (0x74B8..0x753C): 1 = the scan goes on
 * with this record (not the soldier itself, and its flag byte is 0xCx) */
static int a2_ref_pass(spu_context* ctx, u128 r_7, u128 r_10, u128 r_11, u128 r_29, u128 r_43, u128 r_12)
{
    u128 r_2, r_3, r_4, r_5, r_6;
    r_3 = spu_a(r_7, r_10);
    r_6 = spu_ls_read128(ctx, r_7._u32[0] + r_10._u32[0]);
    r_2 = spu_a(r_7, r_11);
    r_4 = spu_ls_read128(ctx, r_7._u32[0] + r_11._u32[0]);
    r_3 = spu_ai(r_3, 13);
    r_2 = spu_ai(r_2, 13);
    r_5 = spu_ceq(r_7, r_29);
    r_3 = spu_rotqby(r_6, r_3);
    r_4 = spu_rotqby(r_4, r_2);
    r_3 = spu_shli(r_3, 24);
    r_4 = spu_andi(r_4, 48);
    r_2 = spu_rotmi(r_3, -25);
    r_2 = spu_rotqmbyi(r_2, -12);
    r_2 = spu_shlqbyi(r_2, 12);
    r_2 = spu_mpyui(r_2, 384);
    r_2 = spu_ai(r_2, 128);
    r_2 = spu_a(r_43, r_2);
    r_2 = spu_a(r_2, r_4);
    r_2 = spu_ai(r_2, 104);
    if (r_5._u32[0] != 0) return 0;
    r_3 = spu_a(r_2, r_12);
    r_2 = spu_ls_read128(ctx, r_2._u32[0] + r_12._u32[0]);
    r_3 = spu_ai(r_3, 13);
    r_2 = spu_rotqby(r_2, r_3);
    r_2 = spu_andi(r_2, 255);
    r_2 = spu_rotqmbyi(r_2, -12);
    r_2 = spu_shlqbyi(r_2, 12);
    r_2 = spu_andbi(r_2, -16);
    r_2 = spu_ceqbi(r_2, -64);
    r_2 = spu_xsbh(r_2);
    if (r_2._u16[0] == 0) return 0;
    return 1;
}
/* the same test on plain bytes */
static inline int a2_pass(const uint8_t* ls, uint32_t r7, uint32_t r10, uint32_t r11, uint32_t r29, uint32_t r43, uint32_t r12)
{
    if (r7 == r29) return 0;
    const uint32_t a = ls[(r7 + r10) & SPU_LS_MASK], b = ls[(r7 + r11) & SPU_LS_MASK];
    const uint32_t p = r43 + (a >> 1) * 384u + 128u + (b & 48u) + 104u;
    if (__builtin_expect(g_skip_break, 0) && ((r7 >> 5) & 7u) == 3u) return 0;      /* the control: wrong for one record in eight */
    return (ls[(p + r12) & SPU_LS_MASK] & 0xF0u) == 0xC0u;
}
/* Called at 0x74B8, where the lift is about to test the record at $7. Returns $7 moved forward over
 * records that fail the test AND are followed by another round (the lift's own "$7 += 32; $41 > $7"
 * holds), so the lift itself runs the round that passes, or the last one. A round stepped over would
 * have written $2..$6 only, and the next round writes all five before it reads any. */
u128 hs_army2_skip_fn(spu_context* ctx, u128 r_7, u128 r_41, u128 r_10, u128 r_11, u128 r_29, u128 r_43, u128 r_12)
{
    const uint8_t* const ls = ctx->ls;
    const uint32_t r41 = r_41._u32[0], r10 = r_10._u32[0], r11 = r_11._u32[0], r29 = r_29._u32[0], r43 = r_43._u32[0], r12 = r_12._u32[0];
    static JN_TLS unsigned t_calls, t_recs;
    /* =2: every record; =1: every record of one call in 256 (the flight's spot check) */
    const int check = __atomic_load_n(&hs_army2_skip, __ATOMIC_RELAXED) == 2 || !((t_calls + 1) & 255u);
    uint32_t r7 = r_7._u32[0], n = 0;
    for (;;) {
        const int pass = a2_pass(ls, r7, r10, r11, r29, r43, r12);
        if (__builtin_expect(check, 0)) {
            u128 t = r_7;
            for (int l = 0; l < 4; l++) t._u32[l] += 32u * n;
            const int ref = a2_ref_pass(ctx, t, r_10, r_11, r_29, r_43, r_12);
            __atomic_fetch_add(&g_skip_checked, 1, __ATOMIC_RELAXED);
            if (ref != pass) {
                const unsigned long long b = __atomic_add_fetch(&g_skip_bad, 1, __ATOMIC_RELAXED);
                if (b <= 8) fprintf(stderr, "[army2-skip] MISMATCH #%llu: record 0x%05X, the lift says %d, the helper %d\n", b, r7 & SPU_LS_MASK, ref, pass);
            }
        }
        if (pass) break;
        const uint32_t nx = r7 + 32u;
        if (!(r41 > nx)) break;            /* the last round: the lift runs it and leaves the loop itself */
        r7 = nx; n++;
    }
    if (n) for (int l = 0; l < 4; l++) r_7._u32[l] += 32u * n;      /* spu_ai on all four lanes, n times */
    t_recs += n;
    if (!(++t_calls & 0x3FFFu)) {
        const unsigned long long c = __atomic_add_fetch(&g_skip_calls, 0x4000u, __ATOMIC_RELAXED);
        const unsigned long long r = __atomic_add_fetch(&g_skip_recs, t_recs, __ATOMIC_RELAXED);
        t_recs = 0;
        if (!g_skip_quiet && (!((c >> 14) & 63) || (c >> 14) == 1))
            fprintf(stderr, "[army2-skip] %llu K calls, %.2f records stepped over a call; checked against the lift %llu, MISMATCHES %llu\n",
                    c >> 10, (double)r / (double)c, __atomic_load_n(&g_skip_checked, __ATOMIC_RELAXED), __atomic_load_n(&g_skip_bad, __ATOMIC_RELAXED));
    }
    return r_7;
}

/* Start-up proof on made-up memory, whatever the level does: (1) the byte test against the lift's own
 * statements on random records, (2) the helper's landing place against a walk with the lift's statements. */
static void a2_skip_selftest(spu_context* ctx)
{
    spu_context* f = (spu_context*)malloc(sizeof *f);
    uint8_t* buf = (uint8_t*)malloc(SPU_LS_SIZE + 64);
    if (!f || !buf) { free(f); free(buf); return; }
    memcpy(f, ctx, sizeof *f);
    f->ls = buf;
    uint64_t x = 0x9E3779B97F4A7C15ull;
#define A2_RND() (x ^= x << 13, x ^= x >> 7, x ^= x << 17, (uint32_t)(x >> 16))
    for (uint32_t i = 0; i < SPU_LS_SIZE + 64; i++) buf[i] = (uint8_t)A2_RND();
    for (uint32_t i = 0; i < SPU_LS_SIZE; i += 3) if (!(A2_RND() & 3)) buf[i] = (uint8_t)(0xC0u | (A2_RND() & 15u));   /* more 0xCx flags */
    const unsigned long long bad0 = g_skip_bad, chk0 = g_skip_checked;
    const unsigned long long calls0 = g_skip_calls, recs0 = g_skip_recs;
    g_skip_quiet = 1;
    unsigned long long tests = 0, pass = 0, bad = 0, walks = 0, wbad = 0;
    u128 r7, r41, r10, r11, r29, r43, r12;
    /* size in thousands of records (HS_ARMY2_SKIP_SELFTEST, default 20; flight 151 ran 2000 and that
     * cost one 7.9 FPS second on the PS5); a hundredth of that many walks */
    const char* se = getenv("HS_ARMY2_SKIP_SELFTEST");
    const int kilo = se && *se ? atoi(se) : 20;
    for (int t = 0; t < kilo * 1000; t++) {
        for (int l = 0; l < 4; l++) {
            r7._u32[l] = A2_RND(); r10._u32[l] = A2_RND(); r11._u32[l] = A2_RND(); r29._u32[l] = A2_RND(); r43._u32[l] = A2_RND(); r12._u32[l] = A2_RND();
        }
        const uint32_t k = A2_RND();
        r7._u32[0] = (k & 7) ? (A2_RND() & SPU_LS_MASK) : A2_RND();
        r10._u32[0] = (k & 8) ? 22u : (A2_RND() & 63u);
        r11._u32[0] = (k & 16) ? 7u : (A2_RND() & 63u);
        r12._u32[0] = (k & 32) ? 4u : (A2_RND() & 63u);
        r43._u32[0] = (k & 64) ? (A2_RND() & SPU_LS_MASK) : A2_RND();
        r29._u32[0] = (k & 0xF00) ? A2_RND() : r7._u32[0];
        const int ref = a2_ref_pass(f, r7, r10, r11, r29, r43, r12);
        const int got = a2_pass(buf, r7._u32[0], r10._u32[0], r11._u32[0], r29._u32[0], r43._u32[0], r12._u32[0]);
        tests++; pass += (unsigned)ref; bad += ref != got;
    }
    for (int t = 0; t < kilo * 10; t++) {
        for (int l = 0; l < 4; l++) {
            r7._u32[l] = A2_RND(); r41._u32[l] = A2_RND(); r10._u32[l] = 22; r11._u32[l] = 7; r12._u32[l] = 4; r43._u32[l] = A2_RND() & SPU_LS_MASK; r29._u32[l] = 0;
        }
        const uint32_t first = (A2_RND() & 0x3FFE0u), cnt = A2_RND() % 300u;
        r7._u32[0] = first; r41._u32[0] = first + 32u * cnt + ((A2_RND() & 1) ? (A2_RND() & 31u) : 0u);
        r29._u32[0] = (A2_RND() & 3) ? first + 32u * (A2_RND() % 300u) : A2_RND();
        /* the lift's walk: where is $7 when a round passes the test, or when the last round is entered */
        u128 w = r7;
        for (;;) {
            if (a2_ref_pass(f, w, r10, r11, r29, r43, r12)) break;
            if (!(r41._u32[0] > w._u32[0] + 32u)) break;
            for (int l = 0; l < 4; l++) w._u32[l] += 32u;
        }
        const u128 h = hs_army2_skip_fn(f, r7, r41, r10, r11, r29, r43, r12);
        walks++; wbad += memcmp(&h, &w, sizeof h) != 0;
    }
#undef A2_RND
    __atomic_store_n(&g_skip_bad, bad0, __ATOMIC_RELAXED); __atomic_store_n(&g_skip_checked, chk0, __ATOMIC_RELAXED);
    __atomic_store_n(&g_skip_calls, calls0, __ATOMIC_RELAXED); __atomic_store_n(&g_skip_recs, recs0, __ATOMIC_RELAXED);
    g_skip_quiet = 0;
    fprintf(stderr, "[army2-skip] self-test: %llu made-up records against the lift's own statements (%llu accepted), MISMATCHES %llu; %llu walks, landing place different in %llu\n",
            tests, pass, bad, walks, wbad);
    free(buf); free(f);
}

/* ---- HS_ARMY2_UDIV: the divide loop in one step (hs_spu_udiv.h) ---- */
#include "hs_spu_udiv.h"
int hs_army2_udiv;                      /* read by the lifted divide loop */
void hs_army2_udiv_bad(void);
void hs_army2_udiv_note(int handled, const void* q, const void* m, const void* d, const void* nn);
static unsigned long long g_udiv_bad, g_udiv_n, g_udiv_slow, g_udiv_rounds;
void hs_army2_udiv_bad(void)
{
    const unsigned long long n = __atomic_add_fetch(&g_udiv_bad, 1, __ATOMIC_RELAXED);
    if (n <= 8) fprintf(stderr, "[army2-udiv] MISMATCH #%llu: the one-step divide differs from the loop\n", n);
}
void hs_army2_udiv_note(int handled, const void* q, const void* m, const void* d, const void* nn)    /* check mode only: once a divide */
{
    const u128* M = (const u128*)m;
    const unsigned long long n = __atomic_add_fetch(&g_udiv_n, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_udiv_rounds, M->_u32[0] ? 32u - (unsigned)__builtin_clz(M->_u32[0]) : 1u, __ATOMIC_RELAXED);
    if (handled > 1) {
        const unsigned long long k = __atomic_add_fetch(&g_udiv_slow, (unsigned long long)(handled - 1), __ATOMIC_RELAXED);
        if (k <= 3) {
            const u128* Q = (const u128*)q; const u128* D = (const u128*)d; const u128* N = (const u128*)nn;
            fprintf(stderr, "[army2-udiv] a word stepped round by round: Q %08X %08X %08X %08X  M %08X %08X %08X %08X  D %08X %08X %08X %08X  N %08X %08X %08X %08X\n",
                    Q->_u32[0], Q->_u32[1], Q->_u32[2], Q->_u32[3], M->_u32[0], M->_u32[1], M->_u32[2], M->_u32[3],
                    D->_u32[0], D->_u32[1], D->_u32[2], D->_u32[3], N->_u32[0], N->_u32[1], N->_u32[2], N->_u32[3]);
        }
    }
    if (!(n & 0xFFFFFFu) || (n < 0x1000000u && n >= 4096 && !(n & (n - 1))))
        fprintf(stderr, "[army2-udiv] %llu divides run both ways (%.1f rounds each), words stepped round by round %llu, MISMATCHES %llu\n",
                n, (double)__atomic_load_n(&g_udiv_rounds, __ATOMIC_RELAXED) / (double)n,
                __atomic_load_n(&g_udiv_slow, __ATOMIC_RELAXED), __atomic_load_n(&g_udiv_bad, __ATOMIC_RELAXED));
}
/* the lift's seven statements, as in spu_recomp.c at 0x7A58 */
static void a2_udiv_loop(u128* q, u128* m, u128* d, u128* n, u128* t, u128* g, u128* s)
{
    u128 r_2 = *q, r_50 = *m, r_16 = *d, r_4 = *n, r_53, r_51, r_52;
    do {
        r_53 = spu_or(r_2, r_50);
        r_50 = spu_rotqmbii(r_50, -1);
        r_51 = spu_clgt(r_16, r_4);
        r_52 = spu_sf(r_16, r_4);
        r_16 = spu_rotqmbii(r_16, -1);
        r_2 = spu_selb(r_53, r_2, r_51);
        r_4 = spu_selb(r_52, r_4, r_51);
    } while (r_50._u32[0] != 0);
    *q = r_2; *m = r_50; *d = r_16; *n = r_4; *t = r_53; *g = r_51; *s = r_52;
}
/* a made-up arrival state of the divide loop: mostly the game's kind, some with anything in a word */
static void a2_udiv_made_up(uint64_t* prs, u128* pq, u128* pm, u128* pd, u128* pn)
{
    uint64_t rs = *prs;
#define A2U_RND() (rs ^= rs << 13, rs ^= rs >> 7, rs ^= rs << 17, (uint32_t)(rs >> 16))
#define A2U_RND_SH() (sa = A2U_RND(), sb = A2U_RND(), sa >> (sb & 31u))
    uint32_t sa, sb;
    u128 q, m, d, n;
    const uint32_t kind = A2U_RND();
    for (int l = 0; l < 4; l++) {
        /* the game's kind of state: a mask bit, a small divisor shifted up to it, a dividend near it */
        const unsigned k = A2U_RND() & 31u;
        uint32_t dv = A2U_RND_SH();
        if (!(kind & 0x70)) dv = (kind & 0x80) ? 13u : 0u;
        dv = k ? dv & (0xFFFFFFFFu >> k) : dv;
        m._u32[l] = 1u << k; d._u32[l] = dv << k;
        q._u32[l] = (A2U_RND() & 3) ? 0u : A2U_RND();
        n._u32[l] = A2U_RND_SH();
        if (l == 3 && (kind & 0x100)) { m._u32[l] = 0; d._u32[l] = 0; q._u32[l] = 0; n._u32[l] = 0; }
    }
    if (!(kind & 0xE00)) {                                              /* odd states: anything at all in some word */
        const int l = (int)((kind >> 16) & 3);
        switch ((kind >> 18) & 3) {
        case 0: m._u32[l] = A2U_RND(); break;
        case 1: d._u32[l] = A2U_RND(); break;
        case 2: m._u32[l] = 0; break;
        default: m._u32[l] = A2U_RND(); d._u32[l] = A2U_RND(); n._u32[l] = A2U_RND(); break;
        }
    }
    if (!(kind & 0xF000)) { const unsigned k = A2U_RND() & 7u; m._u32[0] = 1u << k; d._u32[0] = 13u << k; }   /* few rounds */
    *pq = q; *pm = m; *pd = d; *pn = n; *prs = rs;
#undef A2U_RND
#undef A2U_RND_SH
}
static int a2_udiv_selftest(void)       /* 1 = passed */
{
    uint64_t rs = 0x9E3779B97F4A7C15ull;
    unsigned long long tests = 0, plain = 0, bad = 0;
    for (int it = 0; it < 20000; it++) {
        u128 q, m, d, n;
        a2_udiv_made_up(&rs, &q, &m, &d, &n);
        u128 cq = q, cm = m, cd = d, cn = n, ct, cg, cs, lq = q, lm = m, ld = d, ln = n, lt, lg, ls;
        memset(&ct, 0xA5, sizeof ct); memset(&cg, 0xA5, sizeof cg); memset(&cs, 0xA5, sizeof cs);
        const int h = hs_spu_udiv_closed(&cq, &cm, &cd, &cn, &ct, &cg, &cs);
        tests++; plain += (unsigned long long)(5 - h);
        a2_udiv_loop(&lq, &lm, &ld, &ln, &lt, &lg, &ls);
        if (memcmp(&cq, &lq, 16) || memcmp(&cm, &lm, 16) || memcmp(&cd, &ld, 16) || memcmp(&cn, &ln, 16) ||
            memcmp(&ct, &lt, 16) || memcmp(&cg, &lg, 16) || memcmp(&cs, &ls, 16)) {
            if (bad++ < 4) fprintf(stderr, "[army2-udiv] self-test DIFFERENCE: M %08X %08X %08X %08X D %08X %08X %08X %08X N %08X %08X %08X %08X Q %08X %08X %08X %08X\n",
                                   m._u32[0], m._u32[1], m._u32[2], m._u32[3], d._u32[0], d._u32[1], d._u32[2], d._u32[3],
                                   n._u32[0], n._u32[1], n._u32[2], n._u32[3], q._u32[0], q._u32[1], q._u32[2], q._u32[3]);
        }
    }
    fprintf(stderr, "[army2-udiv] self-test: %llu made-up states run both ways (%llu words by the one-step form, %llu round by round), MISMATCHES %llu\n",
            tests, plain, tests * 4 - plain, bad);
    return !bad;
}

/* ---- HS_ARMY2_FAST: three exact cuts in the pass 0x7A58 (hs_army2_fast.h) ---- */
#include "hs_army2_fast.h"
int hs_army2_fast;                      /* the bits in force, read by the lifted pass */
u128 hs_army2_fast_k[2];                /* frest(25.0), fi(25.0, frest(25.0)): set before the switch is */
static int g_fast_cuts = HS_A2F_DIV | HS_A2F_CONV | HS_A2F_RECIP;
static unsigned long long g_fast_n[4], g_fast_out[4], g_fast_bad[4];
static const char* const g_fast_name[4] = { "the divide", "a conversion", "the reciprocal estimate", "the reciprocal's interpolation" };
void hs_army2_fast_bad(int which)
{
    const unsigned long long n = __atomic_add_fetch(&g_fast_bad[which & 3], 1, __ATOMIC_RELAXED);
    if (n <= 8) fprintf(stderr, "[army2-fast] MISMATCH #%llu: %s differs from the lift's statement\n", n, g_fast_name[which & 3]);
}
static void a2_fast_report(const char* when)
{
    unsigned long long n[4], o[4], b = 0;
    for (int i = 0; i < 4; i++) {
        n[i] = __atomic_load_n(&g_fast_n[i], __ATOMIC_RELAXED); o[i] = __atomic_load_n(&g_fast_out[i], __ATOMIC_RELAXED);
        b += __atomic_load_n(&g_fast_bad[i], __ATOMIC_RELAXED);
    }
    fprintf(stderr, "[army2-fast] check%s: %llu divides, %llu conversions (%llu outside the short form), %llu reciprocal estimates (%llu outside), "
                    "%llu interpolations (%llu outside), all run both ways: MISMATCHES %llu\n",
            when, n[0], n[1], o[1], n[2], o[2], n[3], o[3], b);
}
void hs_army2_fast_count(int which, int taken)          /* check mode only */
{
    const unsigned long long n = __atomic_add_fetch(&g_fast_n[which & 3], 1, __ATOMIC_RELAXED);
    if (!taken) {
        const unsigned long long k = __atomic_add_fetch(&g_fast_out[which & 3], 1, __ATOMIC_RELAXED);
        if (k <= 4) fprintf(stderr, "[army2-fast] %s: an input outside the short form (the lift's statement took it), #%llu\n", g_fast_name[which & 3], k);
    }
    if (which == 0 && (!(n & 0xFFFFFFu) || (n < 0x1000000u && n >= 4096 && !(n & (n - 1))))) a2_fast_report("");
}
/* the arrival state the game's own code builds for the divide (0x7A10): dividend = a 12-bit field
 * in each word, divisor 13, mask and divisor shifted up by the difference of their leading zeros */
static void a2_fast_game_state(uint32_t n0, uint32_t n1, uint32_t n2, uint32_t n3, u128* q, u128* m, u128* d, u128* n)
{
    u128 r_17, r_21 = spu_il(13), r_52, r_16, r_50, r_2, r_4;
    r_17._u32[0] = n0; r_17._u32[1] = n1; r_17._u32[2] = n2; r_17._u32[3] = n3;
    r_52 = spu_clz(r_21);
    r_16 = spu_clz(r_17);
    r_50 = spu_il(1);
    r_2 = spu_fsmbi(0x0);
    r_52 = spu_sf(r_16, r_52);
    r_4 = spu_ori(r_17, 0);
    r_50 = spu_shl(r_50, r_52);
    r_16 = spu_shl(r_21, r_52);
    *q = r_2; *m = r_50; *d = r_16; *n = r_4;
}
static int a2_fast_selftest(void)       /* 1 = passed; sets hs_army2_fast_k */
{
    unsigned long long bad[3] = { 0, 0, 0 }, nd = 0, nc = 0;
    uint64_t rs = 0xD1B54A32D192ED03ull;
#define A2F_RND() (rs ^= rs << 13, rs ^= rs >> 7, rs ^= rs << 17, (uint32_t)(rs >> 16))
    /* 1. the divide: made-up states of every kind, then the game's kind (12-bit dividends over 13) */
    for (int it = 0; it < 60000; it++) {
        u128 q, m, d, n;
        if (it < 20000) a2_udiv_made_up(&rs, &q, &m, &d, &n);
        else if (it < 40000) a2_fast_game_state(A2F_RND() & 0xFFFu, A2F_RND() & 0xFFFu, A2F_RND() & 0xFFFu, (it & 1) ? 0u : A2F_RND() & 0xFFFu, &q, &m, &d, &n);
        else { const uint32_t v = (uint32_t)(it - 40000) & 0xFFFu; a2_fast_game_state(v, (v * 7u + 3u) & 0xFFFu, 0xFFFu - v, 0u, &q, &m, &d, &n); }
        u128 cq = q, cm = m, cd = d, cn = n, ct, cg, cs, lq = q, lm = m, ld = d, ln = n, lt, lg, ls;
        memset(&ct, 0xA5, sizeof ct); memset(&cg, 0xA5, sizeof cg); memset(&cs, 0xA5, sizeof cs);
        hs_spu_udiv_rounds(&cq, &cm, &cd, &cn, &ct, &cg, &cs);
        a2_udiv_loop(&lq, &lm, &ld, &ln, &lt, &lg, &ls);
        nd++;
        if (memcmp(&cq, &lq, 16) || memcmp(&cm, &lm, 16) || memcmp(&cd, &ld, 16) || memcmp(&cn, &ln, 16) ||
            memcmp(&ct, &lt, 16) || memcmp(&cg, &lg, 16) || memcmp(&cs, &ls, 16)) {
            if (bad[0]++ < 4) fprintf(stderr, "[army2-fast] self-test DIFFERENCE in the divide: M %08X %08X %08X %08X D %08X %08X %08X %08X N %08X %08X %08X %08X Q %08X %08X %08X %08X\n",
                                      m._u32[0], m._u32[1], m._u32[2], m._u32[3], d._u32[0], d._u32[1], d._u32[2], d._u32[3],
                                      n._u32[0], n._u32[1], n._u32[2], n._u32[3], q._u32[0], q._u32[1], q._u32[2], q._u32[3]);
        }
    }
    /* 2. the conversion: EVERY value below 2^24 (four a call), then the edge of the range */
    for (uint32_t v = 0; v < 0x1000000u; v += 4) {
        u128 a; a._u32[0] = v; a._u32[1] = v + 1; a._u32[2] = v + 2; a._u32[3] = v + 3;
        nc += 4;
        if (!hs_a2f_small(a) || !hs_a2f_same(hs_a2f_conv(a), spu_cuflt(a, 155))) {
            if (bad[1]++ < 4) fprintf(stderr, "[army2-fast] self-test DIFFERENCE in the conversion at %08X..%08X\n", v, v + 3);
        }
    }
    for (int it = 0; it < 200000; it++) {
        u128 a; for (int l = 0; l < 4; l++) a._u32[l] = A2F_RND() & 0xFFFFFFu;
        const int l = (int)(A2F_RND() & 3);
        const uint32_t k = A2F_RND();
        a._u32[l] = (k & 3) == 0 ? 0x1000000u : (k & 3) == 1 ? 0x80000000u | (k >> 2) : (k & 3) == 2 ? 0xFFFFFFFFu : 0x1000000u << ((k >> 2) & 7);
        if (hs_a2f_small(a)) {            /* a word at 2^24 or above must never pass the test */
            if (bad[1]++ < 4) fprintf(stderr, "[army2-fast] self-test: the range test let %08X through\n", a._u32[l]);
        }
    }
    /* 3. the reciprocal: the kept values are this build's own frest and fi of 25.0; a near miss is not taken */
    {
        u128 c; for (int l = 0; l < 4; l++) c._u32[l] = HS_A2F_C25;
        hs_army2_fast_k[0] = spu_frest(c);
        hs_army2_fast_k[1] = spu_fi(c, hs_army2_fast_k[0]);
        if (!hs_a2f_is25(c)) bad[2]++;
        for (int l = 0; l < 4; l++)
            for (int bit = 0; bit < 32; bit++) {
                u128 x = c; x._u32[l] ^= 1u << bit;
                if (hs_a2f_is25(x)) bad[2]++;
            }
        if (bad[2]) fprintf(stderr, "[army2-fast] self-test DIFFERENCE in the test for the constant 25.0\n");
    }
#undef A2F_RND
    fprintf(stderr, "[army2-fast] self-test: %llu divide states run both ways, MISMATCHES %llu; all %llu values below 2^24 converted both ways, MISMATCHES %llu; "
                    "reciprocal of 25.0 kept as %08X then %08X, test for the constant: %s\n",
            nd, bad[0], nc, bad[1], hs_army2_fast_k[0]._u32[0], hs_army2_fast_k[1]._u32[0], bad[2] ? "FAILED" : "passed");
    return !(bad[0] | bad[1] | bad[2]);
}

/* one run-time switch of the lifted job, with on/off turns decided once a job */
typedef struct { const char* env; const char* env_ab; const char* tag; const char* what; int* var; int def; int mode, ab, last; } a2_feat;
#ifndef HS_ARMY2_UDIV_DEFAULT
#  define HS_ARMY2_UDIV_DEFAULT 0
#endif
#ifndef HS_ARMY2_FAST_DEFAULT
#  define HS_ARMY2_FAST_DEFAULT 0
#endif
#define A2_FEATS 4
static a2_feat g_feat[A2_FEATS] = {
    { "HS_ARMY2_MEMO", "HS_ARMY2_MEMO_AB", "army2-memo", "army2's divide by 13 remembered per soldier", &hs_army2_memo, HS_ARMY2_MEMO_DEFAULT, -1, 0, -1 },
    { "HS_ARMY2_SKIP", "HS_ARMY2_SKIP_AB", "army2-skip", "army2's soldier scan steps over the records it rejects", &hs_army2_skip, HS_ARMY2_SKIP_DEFAULT, -1, 0, -1 },
    { "HS_ARMY2_UDIV", "HS_ARMY2_UDIV_AB", "army2-udiv", "army2's bit-by-bit divide worked out in one step", &hs_army2_udiv, HS_ARMY2_UDIV_DEFAULT, -1, 0, -1 },
    { "HS_ARMY2_FAST", "HS_ARMY2_FAST_AB", "army2-fast", "army2's neighbour pass: divide rounds in vector form, plain conversions, the reciprocal of 25.0 kept", &hs_army2_fast, HS_ARMY2_FAST_DEFAULT, -1, 0, -1 },
};
/* what a switch's variable holds for a mode: the mode itself, or for HS_ARMY2_FAST its bits */
static int a2_feat_val(int i, int mode)
{
    if (i != 3) return mode;
    return mode ? g_fast_cuts | (mode == 2 ? HS_A2F_CHECK : 0) : 0;
}
/* called at the top of every 0x66C8 call (once a soldier) */
static void army2_memo_tick(spu_context* ctx)
{
    static JN_TLS uint32_t t_job;
    static JN_TLS int t_have;
    static int s_init;
    if (__builtin_expect(!__atomic_load_n(&s_init, __ATOMIC_ACQUIRE), 0)) {
        static int s_lock;
        while (__atomic_exchange_n(&s_lock, 1, __ATOMIC_ACQUIRE)) HS_INIT_WAIT();   /* the holder prints: give up the CPU */
        if (!s_init) {
            const char* b = getenv("HS_ARMY2_SKIP_BREAK");
            if (b && *b == '1') { g_skip_break = 1; fprintf(stderr, "[army2-skip] HS_ARMY2_SKIP_BREAK=1: the helper's test is WRONG on purpose\n"); }
            for (int i = 0; i < A2_FEATS; i++) {
                a2_feat* f = &g_feat[i];
                const char* e = getenv(f->env);
                int mode = e && *e ? atoi(e) : f->def;
                if (mode < 0 || mode > 2) mode = 0;
                e = getenv(f->env_ab);
                f->ab = e && atoi(e) > 0 ? atoi(e) : 0;
                f->mode = mode;
                fprintf(stderr, "[%s] %s: %s\n", f->tag, f->what, mode == 1 ? "ON" : mode == 2 ? "ON, and every use checked against the lift" : "off");
                if (i == 3 && mode) {
                    const char* c = getenv("HS_ARMY2_FAST_CUTS");
                    if (c && *c && atoi(c) > 0 && atoi(c) < 8) g_fast_cuts = atoi(c);
                    if (g_fast_cuts != 7) fprintf(stderr, "[army2-fast] HS_ARMY2_FAST_CUTS=%d: only%s%s%s\n", g_fast_cuts,
                                                  (g_fast_cuts & HS_A2F_DIV) ? " the divide" : "", (g_fast_cuts & HS_A2F_CONV) ? " the conversions" : "",
                                                  (g_fast_cuts & HS_A2F_RECIP) ? " the reciprocal" : "");
                    if (!a2_fast_selftest()) {                                /* before the switch is ever set */
                        f->mode = mode = 0;
                        fprintf(stderr, "[army2-fast] self-test failed: switched OFF\n");
                    }
                }
                if (!f->ab) __atomic_store_n(f->var, a2_feat_val(i, mode), __ATOMIC_RELAXED);
            }
            if (g_feat[1].mode) a2_skip_selftest(ctx);
            if (g_feat[2].mode && !a2_udiv_selftest()) {
                g_feat[2].mode = 0;                                           /* failed: off for good */
                __atomic_store_n(&hs_army2_udiv, 0, __ATOMIC_RELAXED);
                fprintf(stderr, "[army2-udiv] self-test failed: switched OFF\n");
            }
            __atomic_store_n(&s_init, 1, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&s_lock, 0, __ATOMIC_RELEASE);
    }
    if (!((g_feat[0].mode && g_feat[0].ab) || (g_feat[1].mode && g_feat[1].ab) || (g_feat[2].mode && g_feat[2].ab) || (g_feat[3].mode && g_feat[3].ab))) return;
    const uint32_t j = wwsjob_native_job_seq(ctx);
    if (t_have && j == t_job) return;
    t_job = j; t_have = 1;
    struct timespec ts;
#if defined(_WIN32)
    timespec_get(&ts, TIME_UTC);
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
    for (int i = 0; i < A2_FEATS; i++) {
        a2_feat* f = &g_feat[i];
        if (!f->mode || !f->ab) continue;
        const int w = (int)((ts.tv_sec / f->ab) & 1);         /* window 0 on, 1 off */
        if (__atomic_exchange_n(&f->last, w, __ATOMIC_RELAXED) != w) {
            __atomic_store_n(f->var, w ? 0 : a2_feat_val(i, f->mode), __ATOMIC_RELAXED);
            fprintf(stderr, "[%s] %s\n", f->tag, w ? "off" : "on");
        }
    }
}
