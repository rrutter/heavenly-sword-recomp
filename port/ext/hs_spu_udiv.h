/* The SPU compiler's bit-by-bit unsigned divide loop, worked out in one step.
 *
 * The lifted loop (army2 0x7A58 is the first user; scripts/spu_lift_memo.py --udiv finds the shape):
 *     do { T = Q | M;  M >>= 1 (the whole 128 bits);  G = D >u N;  S = N - D;  D >>= 1 (128 bits);
 *          Q = G ? Q : T;  N = G ? N : S; } while (M.word0 != 0);
 * is a restoring division: M holds one bit, D the divisor shifted up to it, N the dividend, Q the
 * quotient so far. army2 divides THREE numbers side by side (words 0-2, each with its own mask bit;
 * word 3 is zero) and stops when word 0's mask bit has left word 0, so the round count is
 * R = (position of word 0's highest mask bit) + 1, 5 to 9 in the game.
 *
 * Round j (0..R-1) reads M >> j and D >> j as 128-bit values. For one word that is its own value
 * shifted right by j plus the low j bits of the word before it. A word is "plain" when nothing
 * reaches it from the word before (that word's M and D have their low R-1 bits clear), its own D has
 * its low R-1 bits clear, and its M is zero or one bit at position >= R-1. For a plain word the R
 * rounds are R steps of dividing N by D' = D >> (R-1):
 *     q = min(N / D', 2^R - 1)   (all R bits when D' == 0: the loop then "subtracts" every round)
 *     Q |= q << e  (e = mask position - (R-1); nothing when M == 0);  N -= D' * q
 * and the last round leaves T = Q-before-it | its mask bit, G = all ones unless it subtracted,
 * S = N (it subtracted) or N - D' (it did not). A word that is not plain is stepped through the R
 * rounds on its own with the exact shifted values, so EVERY arrival state is handled and every
 * register the loop writes gets, in all four words, exactly what the loop leaves. M and D end as the
 * 128-bit values shifted right by R.
 * Checked against the loop itself: at start-up on made-up states (hs_jobnt_army2.c) and, with the
 * switch at 2, on every use in the game. Returns 1 + the number of words that were not plain. */
#ifndef HS_SPU_UDIV_H
#define HS_SPU_UDIV_H
#include <stdint.h>
static inline __attribute__((always_inline)) int hs_spu_udiv_closed(u128* q, u128* m, u128* d, u128* n, u128* t, u128* g, u128* s)
{
    const uint32_t M0 = m->_u32[0];
    const unsigned R = M0 ? 32u - (unsigned)__builtin_clz(M0) : 1u;          /* rounds, 1..32 */
    const uint32_t low = R == 1 ? 0u : (0xFFFFFFFFu >> (33u - R));           /* the low R-1 bits */
    const uint32_t full = R == 32 ? 0xFFFFFFFFu : (1u << R) - 1u;
    int slow = 0;
    uint32_t pm = 0, pd = 0;                                                  /* the word before */
    for (int i = 0; i < 4; i++) {
        const uint32_t Mi = m->_u32[i], Di = d->_u32[i];
        uint32_t Q = q->_u32[i], N = n->_u32[i];
        if (__builtin_expect(((pm | pd | Di) & low) == 0 && (Mi & (Mi - 1u)) == 0 && (Mi == 0 || (Mi & low) == 0), 1)) {
            const uint32_t dp = Di >> (R - 1u);
            if (dp == 0 && Mi == 0) {                                         /* nothing to do (army2's word 3) */
                t->_u32[i] = Q; g->_u32[i] = 0; s->_u32[i] = N;
            } else {
                uint32_t qq;
                if (dp == 0 || (uint64_t)N >= ((uint64_t)dp << R)) qq = full;
                else qq = N / dp;
                N -= dp * qq;
                const unsigned e = Mi ? (unsigned)__builtin_ctz(Mi) - (R - 1u) : 0u;
                const uint32_t last = qq & 1u;
                if (Mi) { t->_u32[i] = Q | ((qq | 1u) << e); Q |= qq << e; }
                else t->_u32[i] = Q;
                g->_u32[i] = last ? 0u : 0xFFFFFFFFu;
                s->_u32[i] = last ? N : N - dp;
                q->_u32[i] = Q; n->_u32[i] = N;
            }
        } else {                                                              /* the rounds themselves, this word only */
            uint32_t T = 0, G = 0, S = 0;
            for (unsigned j = 0; j < R; j++) {
                const uint32_t mj = j ? (Mi >> j) | (pm << (32u - j)) : Mi;
                const uint32_t dj = j ? (Di >> j) | (pd << (32u - j)) : Di;
                T = Q | mj; G = dj > N ? 0xFFFFFFFFu : 0u; S = N - dj;
                if (!G) { Q = T; N = S; }
            }
            t->_u32[i] = T; g->_u32[i] = G; s->_u32[i] = S; q->_u32[i] = Q; n->_u32[i] = N;
            slow++;
        }
        pm = Mi; pd = Di;
    }
    {   /* M and D: the 128-bit values shifted right by R (word 0 is the most significant) */
        uint64_t hi = ((uint64_t)m->_u32[0] << 32) | m->_u32[1], lo = ((uint64_t)m->_u32[2] << 32) | m->_u32[3];
        lo = (lo >> R) | (hi << (64u - R)); hi >>= R;
        m->_u32[0] = (uint32_t)(hi >> 32); m->_u32[1] = (uint32_t)hi; m->_u32[2] = (uint32_t)(lo >> 32); m->_u32[3] = (uint32_t)lo;
        hi = ((uint64_t)d->_u32[0] << 32) | d->_u32[1]; lo = ((uint64_t)d->_u32[2] << 32) | d->_u32[3];
        lo = (lo >> R) | (hi << (64u - R)); hi >>= R;
        d->_u32[0] = (uint32_t)(hi >> 32); d->_u32[1] = (uint32_t)hi; d->_u32[2] = (uint32_t)(lo >> 32); d->_u32[3] = (uint32_t)lo;
    }
    return 1 + slow;
}
/* The same loop, ROUND BY ROUND, in four-lane vector form (2026-12-13, HS_ARMY2_FAST cut 1).
 *
 * Nothing is worked out ahead: every round does the lift's seven statements on whole registers, so
 * every arrival state gives what the loop gives by construction. What changes is the cost of a round.
 * The lift's 128-bit shift by one bit (spu_rotqmbii) goes through two 64-bit general registers and
 * four 32-bit stores, and the PS5 compiler carried the round through a 256-bit shuffle: 45
 * instructions a round in flight 184's profile (log 225), 23% of the neighbour pass. Here the shift
 * is each word >> 1 plus the low bit of the word before it moved to bit 31 (word 0 is the most
 * significant and sits in lane 0), the unsigned compare is min == D, and the two selects are blends:
 * about 15 instructions a round, all in vector registers.
 * In 5-1 the one-step form above gained nothing (flight 173): 86% of the divides have a word it must
 * step on its own. This form has no such case.
 * Checked against the lift's statements: run/scratch/a2fast (made-up states), at start-up
 * (hs_jobnt_army2.c), and with the switch in check mode on every use in the game. Returns 1. */
#if defined(__SSE4_1__) || defined(__AVX2__)
#include <immintrin.h>
static inline __attribute__((always_inline)) __m128i hs_spu__srl128_1(__m128i x)
{
    return _mm_or_si128(_mm_srli_epi32(x, 1), _mm_slli_epi32(_mm_slli_si128(x, 4), 31));
}
static inline __attribute__((always_inline)) int hs_spu_udiv_rounds(u128* q, u128* m, u128* d, u128* n, u128* t, u128* g, u128* s)
{
    __m128i Q = _mm_loadu_si128((const __m128i*)q->_u32), M = _mm_loadu_si128((const __m128i*)m->_u32);
    __m128i D = _mm_loadu_si128((const __m128i*)d->_u32), N = _mm_loadu_si128((const __m128i*)n->_u32);
    __m128i T, S, le;
    do {
        T = _mm_or_si128(Q, M);                                   /* T = Q | M */
        M = hs_spu__srl128_1(M);                                  /* M >>= 1, the whole 128 bits */
        le = _mm_cmpeq_epi32(_mm_min_epu32(D, N), D);             /* D <= N: this round subtracts (G = not le) */
        S = _mm_sub_epi32(N, D);                                  /* S = N - D */
        D = hs_spu__srl128_1(D);                                  /* D >>= 1 */
        Q = _mm_blendv_epi8(Q, T, le);                            /* Q = G ? Q : T */
        N = _mm_blendv_epi8(N, S, le);                            /* N = G ? N : S */
    } while (_mm_cvtsi128_si32(M) != 0);                          /* word 0 of M */
    _mm_storeu_si128((__m128i*)q->_u32, Q); _mm_storeu_si128((__m128i*)m->_u32, M);
    _mm_storeu_si128((__m128i*)d->_u32, D); _mm_storeu_si128((__m128i*)n->_u32, N);
    _mm_storeu_si128((__m128i*)t->_u32, T); _mm_storeu_si128((__m128i*)s->_u32, S);
    _mm_storeu_si128((__m128i*)g->_u32, _mm_xor_si128(le, _mm_set1_epi32(-1)));
    return 1;
}
#else
static inline __attribute__((always_inline)) int hs_spu_udiv_rounds(u128* q, u128* m, u128* d, u128* n, u128* t, u128* g, u128* s)
{
    do {
        uint32_t pm = 0, pd = 0;
        for (int i = 0; i < 4; i++) {
            const uint32_t Mi = m->_u32[i], Di = d->_u32[i], Ni = n->_u32[i], Ti = q->_u32[i] | Mi;
            t->_u32[i] = Ti; g->_u32[i] = Di > Ni ? 0xFFFFFFFFu : 0u; s->_u32[i] = Ni - Di;
            if (Di <= Ni) { q->_u32[i] = Ti; n->_u32[i] = Ni - Di; }
            m->_u32[i] = (Mi >> 1) | (pm << 31); d->_u32[i] = (Di >> 1) | (pd << 31);
            pm = Mi; pd = Di;
        }
    } while (m->_u32[0] != 0);
    return 1;
}
#endif
#endif
