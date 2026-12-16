/* Force-included in the soldier animation job's sources (cmake HS_ANIM_FI_FINITE): the
 * reciprocal estimate of zero stays an ordinary large number, as it is on the SPU.
 *
 * The job's keyframe sampler rebuilds a quantised component as q * (1 / range), the range an
 * integer made a float; a component stored with zero bits has q = 0 and range = 0. On the SPU
 * 1/0 is a large number (frest and fi return a word of biased exponent 255, which is just a
 * big float there) and 0 times it is 0. The job's native floats (SPU_FAST_FLOAT_ONLY) read
 * that word as a not-a-number, 0 times it stays one, and the fourth component of the rotation,
 * rebuilt from the other three, falls back to 1.0 (chapter 1-1, about 100 s into the scripted
 * run, one track, every frame; 2026-12-11).
 *
 * Here: an estimate whose biased exponent is 255 becomes +-2^125, the largest value that the
 * Newton step after it (estimate + estimate * (1 - x * estimate), at most twice) still keeps
 * finite. 0 times it is 0, as on the SPU; a nonzero number times it overflows, where the SPU
 * saturates -- no closer to the SPU than before, and no further. Only spu_fi is wrapped: it
 * is what turns the estimate into a float (frest / frsqest results feed it). */
#ifndef HS_ANIM_FFIX_H
#define HS_ANIM_FFIX_H
#include "spu_context.h"
#include "spu_helpers.h"
#include <smmintrin.h>
static inline __attribute__((always_inline)) u128 hs_fi_finite(u128 r)
{
    const __m128i v = _mm_loadu_si128((const __m128i*)&r);
    const __m128i mag = _mm_and_si128(v, _mm_set1_epi32(0x7FFFFFFF));
    const __m128i big = _mm_cmpgt_epi32(mag, _mm_set1_epi32(0x7E000000));
    const __m128i lim = _mm_or_si128(_mm_and_si128(v, _mm_set1_epi32((int)0x80000000u)), _mm_set1_epi32(0x7E000000));
    _mm_storeu_si128((__m128i*)&r, _mm_blendv_epi8(v, lim, big));
    return r;
}
#define spu_fi(a, b) hs_fi_finite(spu_fi(a, b))
#endif
