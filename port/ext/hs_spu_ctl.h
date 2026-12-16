/* Force-included in a lifted job module's sources (cmake HS_SPU_CTL_MODS): the SPU's insertion
 * masks (cbx / chx / cwx / cdx and cbd / chd / cdd) computed in a register.
 *
 * The SPU stores a byte, halfword, word or doubleword into a quadword in three steps: a mask from
 * the address (cwx and friends), the old quadword and the new value merged through shufb with that
 * mask, the quadword written back. runtime/spu/spu_helpers.h builds the mask by writing a 16-byte
 * base pattern to the stack as four words and then overwriting one element at a variable index;
 * the shufb that follows reads all 16 bytes back at once, and a processor cannot forward that load
 * from the narrower stores before it: it waits for them to retire (about a dozen cycles on a PS5
 * core). PS5 profile of flight 172 (cloth job's vertex output loop 0x4BA0, 12 word stores a point):
 * 58% of the loop's samples sit on its ten cwx lines. spu_cwd already has a register form on x86;
 * the others get one here: compare an index vector with the position and blend, no memory.
 *
 * The result is the same 16 bytes for every position (the mask depends on the low four bits of the
 * address only, so the proof is exhaustive: hs_spu_ctl.c compares all positions of every kind with
 * the helpers at start-up). Run-time switch hs_spu_ctl_fast (HS_SPU_CTL, hs_spu_ctl.c): 0 = the
 * helpers as they are, 1 = the register forms, 2 = both on every use, compared.
 * spu_helpers.h is NOT edited: that would recompile every lifted SPU file of the PS5 build. */
#ifndef HS_SPU_CTL_H
#define HS_SPU_CTL_H
#include "spu_context.h"
#include "spu_helpers.h"
#if SPU_X86
#include <smmintrin.h>
extern int hs_spu_ctl_fast;
extern void hs_spu_ctl_bad(int kind);
extern void hs_spu_ctl_used(void);     /* check mode: counts the uses compared */
#define HS_CTL_INL static inline __attribute__((always_inline))
#define HS_CTL_BASE _mm_setr_epi32(0x10111213, 0x14151617, 0x18191A1B, 0x1C1D1E1F)
/* = spu_cwd_pos: host word ((pos & 15) >> 2) = 0x00010203 */
HS_CTL_INL u128 hs_ctl_w(uint32_t pos)
{
    const __m128i m = _mm_cmpeq_epi32(_mm_setr_epi32(0, 1, 2, 3), _mm_set1_epi32((int)((pos >> 2) & 3u)));
    return spu__xs(_mm_blendv_epi8(HS_CTL_BASE, _mm_set1_epi32(0x00010203), m));
}
/* = spu_chd_pos: host halfword ((((pos & 15) & ~1) >> 1) ^ 1) = 0x0203 */
HS_CTL_INL u128 hs_ctl_h(uint32_t pos)
{
    const __m128i m = _mm_cmpeq_epi16(_mm_setr_epi16(0, 1, 2, 3, 4, 5, 6, 7), _mm_set1_epi16((short)(((pos & 0xEu) >> 1) ^ 1u)));
    return spu__xs(_mm_blendv_epi8(HS_CTL_BASE, _mm_set1_epi16(0x0203), m));
}
/* = spu_cbd_pos: host byte SPU_W(pos & 15) = 0x03 */
HS_CTL_INL u128 hs_ctl_b(uint32_t pos)
{
    const __m128i m = _mm_cmpeq_epi8(_mm_setr_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15), _mm_set1_epi8((char)SPU_W(pos & 0xFu)));
    return spu__xs(_mm_blendv_epi8(HS_CTL_BASE, _mm_set1_epi8(0x03), m));
}
/* = spu_cdd_pos: host words w, w+1 (w = ((pos & 15) & ~7) >> 2) = 0x00010203, 0x04050607 */
HS_CTL_INL u128 hs_ctl_d(uint32_t pos)
{
    const __m128i lo = _mm_setr_epi32(0x00010203, 0x04050607, 0x18191A1B, 0x1C1D1E1F);
    const __m128i hi = _mm_setr_epi32(0x10111213, 0x14151617, 0x00010203, 0x04050607);
    return spu__xs(_mm_blendv_epi8(lo, hi, _mm_set1_epi32(-(int)((pos >> 3) & 1u))));
}
HS_CTL_INL int hs_ctl_same(u128 a, u128 b) { return a._u64[0] == b._u64[0] && a._u64[1] == b._u64[1]; }
/* the wrappers: defined BEFORE the macros below, so the names inside them are the helpers themselves */
#define HS_CTL_WRAP(name, kind, form, posexpr, argdecl, args) \
    HS_CTL_INL u128 hs_ctl_##name argdecl { \
        const int f = hs_spu_ctl_fast; \
        if (__builtin_expect(!f, 0)) return spu_##name args; \
        const u128 r = form((uint32_t)(posexpr)); \
        if (__builtin_expect(f == 2, 0)) { const u128 o = spu_##name args; hs_spu_ctl_used(); if (!hs_ctl_same(o, r)) { hs_spu_ctl_bad(kind); return o; } } \
        return r; }
HS_CTL_WRAP(cwx, 0, hs_ctl_w, a._u32[0] + b._u32[0], (u128 a, u128 b), (a, b))
HS_CTL_WRAP(chx, 1, hs_ctl_h, a._u32[0] + b._u32[0], (u128 a, u128 b), (a, b))
HS_CTL_WRAP(cbx, 2, hs_ctl_b, a._u32[0] + b._u32[0], (u128 a, u128 b), (a, b))
HS_CTL_WRAP(cdx, 3, hs_ctl_d, a._u32[0] + b._u32[0], (u128 a, u128 b), (a, b))
HS_CTL_WRAP(chd, 4, hs_ctl_h, a._u32[0] + (uint32_t)i7, (u128 a, int i7), (a, i7))
HS_CTL_WRAP(cbd, 5, hs_ctl_b, a._u32[0] + (uint32_t)i7, (u128 a, int i7), (a, i7))
HS_CTL_WRAP(cdd, 6, hs_ctl_d, a._u32[0] + (uint32_t)i7, (u128 a, int i7), (a, i7))
#ifndef HS_SPU_CTL_NO_MACROS
#define spu_cwx(a, b) hs_ctl_cwx((a), (b))
#define spu_chx(a, b) hs_ctl_chx((a), (b))
#define spu_cbx(a, b) hs_ctl_cbx((a), (b))
#define spu_cdx(a, b) hs_ctl_cdx((a), (b))
#define spu_chd(a, i) hs_ctl_chd((a), (i))
#define spu_cbd(a, i) hs_ctl_cbd((a), (i))
#define spu_cdd(a, i) hs_ctl_cdd((a), (i))
#endif
#endif /* SPU_X86 */
#endif
