/* hs_spu_fill.h -- a job program's start-up clear of its scratch memory, done in one go.
 *
 * Every SPU job program starts (crt0) by clearing its .bss with this loop:
 *
 *     loc:  spu_ls_write128(ctx, r_3 + r_126, r_5);      r_5 = 0, r_126 = the load offset
 *           r_3 = spu_ai(r_3, 16);
 *           r_6 = spu_clgt(r_4, r_3);
 *           if (r_6._u32[0] != 0) goto loc;
 *
 * The batch render job (module f5715cfdd695) clears 79,984 bytes this way at EVERY job start, about
 * 6,900 times a second in chapter 5-1 on the PS5 (flight 177's line profile: 16.8% of that job's
 * samples sit on the store), the renderer job (3a8ceb08ce63) 63,600 bytes.
 *
 * hs_spu_fill16() writes the same bytes with wide stores and leaves r_3 and r_6 exactly as the loop
 * leaves them (r_3: every word + 16 * writes; r_6: the last compare, word by word). It declines
 * (returns 0, the loop runs) whenever the plain rule might not hold: a write diagnostic armed, an
 * end address not above the start or out of range, or a run that would wrap the local store.
 *
 * The same two job programs also run, at every job start, the empty constructors of two static arrays
 * (crt0 calls the one entry of .ctors, 0x4088; 1,200 and 192 elements): two countdown loops with no body,

 *     loc:  r_2 = spu_ai(r_2, -1);  if (r_2._u32[0] != 0) goto loc;
 *     loc:  r_3 = spu_ai(r_3, -1);  r_2 = spu_ceqi(r_3, -1);  if (r_2._u32[0] == 0) goto loc;
 *
 * (7.7% of the batch render job's samples on flight 177). hs_spu_cnt_nz / hs_spu_cnt_m1 leave the
 * registers as the loops leave them, whatever the count (every word moves by the number of turns the
 * first word decides); they decline with interrupts enabled, where the lifted loop looks for an event at
 * every turn. HS_SPU_FILL=2 runs the literal loop beside the closed form at every use and compares.
 *
 * scripts/spu_fill_native.py puts the call in front of the loop in the lean bodies only, so the old
 * bodies keep the loop and HS_SPU_LEAN=2 (hs_lean_verify: registers, pc and the WHOLE local store of
 * both bodies compared on sampled calls) is the proof. Switch and turns: hs_spu_fill.c. */
#ifndef HS_SPU_FILL_H
#define HS_SPU_FILL_H
#include <string.h>
#include "spu_context.h"
#if defined(__SSE2__) || defined(_M_X64) || defined(__x86_64__)
#  include <emmintrin.h>
#  define HS_SPU_FILL_X86 1
#  if defined(__AVX2__)
#    include <immintrin.h>
#  endif
#else
#  define HS_SPU_FILL_X86 0
#endif

extern int hs_spu_fill_fast;                    /* 0: the loop; 1: the one-go clear (hs_spu_fill.c) */
extern unsigned long long hs_spu_fill_n, hs_spu_fill_bytes, hs_spu_fill_checked;
extern unsigned long long hs_spu_fill_cnt;     /* empty countdown loops done in one step */
extern int hs_spu_cnt_check(int kind, u128* r, u128* f);   /* mode 2: the literal loop beside the closed form */
extern spu_context* hs_spu_fill_verify_ctx;    /* hs_lean_verify sets it while it runs a lean body it will compare with the old one */

static inline __attribute__((always_inline)) int
hs_spu_fill16(spu_context* ctx, u128* r3, const u128* r4, const u128* r5, u128* r6, uint32_t bias)
{
    if (!hs_spu_fill_fast || g_spu_ls_wdiag != 0) return 0;
    const uint32_t a0 = r3->_u32[0], end = r4->_u32[0];
    if (end > 0x40000000u || a0 >= end) return 0;
    const uint32_t n = (end - a0 + 15u) >> 4;                      /* writes the loop makes */
    const uint32_t lo = (a0 + bias) & (SPU_LS_MASK & ~0xFu);       /* where its first write lands */
    if ((uint64_t)lo + 16ull * n > SPU_LS_SIZE) return 0;          /* the loop would wrap: leave it to the loop */
    uint8_t* p = ctx->ls + lo;
    uint8_t pat[16];                                               /* the 16 bytes one spu_ls_write128 stores */
    for (int i = 0; i < 4; i++) {
        const uint32_t w = r5->_u32[i];
        pat[4 * i] = (uint8_t)(w >> 24); pat[4 * i + 1] = (uint8_t)(w >> 16); pat[4 * i + 2] = (uint8_t)(w >> 8); pat[4 * i + 3] = (uint8_t)w;
    }
    uint32_t k = 0;
#if HS_SPU_FILL_X86
    const __m128i v = _mm_loadu_si128((const __m128i*)pat);
#  if defined(__AVX2__)
    const __m256i vv = _mm256_broadcastsi128_si256(v);
    for (; k + 4 <= n; k += 4) {
        _mm256_storeu_si256((__m256i*)(p + 16u * k), vv);
        _mm256_storeu_si256((__m256i*)(p + 16u * k + 32u), vv);
    }
#  else
    for (; k + 4 <= n; k += 4) {
        _mm_storeu_si128((__m128i*)(p + 16u * k), v);
        _mm_storeu_si128((__m128i*)(p + 16u * k + 16u), v);
        _mm_storeu_si128((__m128i*)(p + 16u * k + 32u), v);
        _mm_storeu_si128((__m128i*)(p + 16u * k + 48u), v);
    }
#  endif
    for (; k < n; k++) _mm_storeu_si128((__m128i*)(p + 16u * k), v);
#else
    for (; k < n; k++) memcpy(p + 16u * k, pat, 16);
#endif
    for (int i = 0; i < 4; i++) {
        r3->_u32[i] += 16u * n;
        r6->_u32[i] = r4->_u32[i] > r3->_u32[i] ? 0xFFFFFFFFu : 0u;
    }
    if (__builtin_expect(__atomic_load_n(&hs_spu_fill_verify_ctx, __ATOMIC_RELAXED) == ctx, 0)) __atomic_add_fetch(&hs_spu_fill_checked, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&hs_spu_fill_n, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&hs_spu_fill_bytes, 16ull * n, __ATOMIC_RELAXED);
    return 1;
}

/* loc: r = spu_ai(r, -1); if (r._u32[0] != 0) goto loc;   (at least one turn; the first word counts) */
static inline __attribute__((always_inline)) int hs_spu_cnt_nz(spu_context* ctx, u128* r)
{
    const int f = hs_spu_fill_fast;
    if (!f || ctx->int_enable) return 0;
    if (__builtin_expect(f == 2, 0)) return hs_spu_cnt_check(0, r, (u128*)0);
    const uint32_t d = r->_u32[0];                 /* turns (0 means 2^32 turns: every word back where it was) */
    for (int i = 0; i < 4; i++) r->_u32[i] -= d;
    __atomic_add_fetch(&hs_spu_fill_cnt, 1, __ATOMIC_RELAXED);
    return 1;
}

/* loc: r = spu_ai(r, -1); f = spu_ceqi(r, -1); if (f._u32[0] == 0) goto loc; */
static inline __attribute__((always_inline)) int hs_spu_cnt_m1(spu_context* ctx, u128* r, u128* fl)
{
    const int f = hs_spu_fill_fast;
    if (!f || ctx->int_enable) return 0;
    if (__builtin_expect(f == 2, 0)) return hs_spu_cnt_check(1, r, fl);
    const uint32_t d = r->_u32[0] + 1u;            /* turns until the first word is -1 */
    for (int i = 0; i < 4; i++) {
        r->_u32[i] -= d;
        fl->_u32[i] = r->_u32[i] == 0xFFFFFFFFu ? 0xFFFFFFFFu : 0u;
    }
    __atomic_add_fetch(&hs_spu_fill_cnt, 1, __ATOMIC_RELAXED);
    return 1;
}
#endif
