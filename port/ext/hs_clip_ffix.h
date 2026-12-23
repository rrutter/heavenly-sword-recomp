/* Force-included in the culling ("clipper") job's fast sources (cmake HS_CLIP_FI_FINITE): the
 * reciprocal (root) estimate of zero stays an ordinary large number, as it is on the SPU.
 *
 * 0x57F0 makes a sphere from an object's box: radius = x * rsqrt(x), x = the half size squared. A box
 * of size zero has x = 0. On the SPU the estimate of 0 is a large number, 0 times it is 0, and the
 * object goes only into the shadow maps it lies in. The job's native floats read that word as infinity: the
 * radius became a not-a-number, every "is it outside?" compare said no, and the object went into all
 * three shadow maps (docs/spu_zero_divide_census_2026-12-23.md: prologue, 1-4, Raven King, Roach;
 * about two objects in such a job, none ever lost). Same clamp as the animation, cloth jobs
 * (hs_anim_ffix.h), with a switch at run time, read only when an estimate really is out of range:
 *   HS_CLIP_FI_FINITE=0     as before
 *   HS_CLIP_FI_FINITE_AB=n  on and off in turns of n seconds ([clip-fi] on|off)
 * What stays: 0x5518 sweeps the sphere along the light and asks for the points where it crosses a
 * plane whether they are inside. With radius 0 such a point lies ON the plane, and the last bit of
 * the rounding decides (the SPU cuts off, the host rounds to nearest): in 356 of Roach's 2,177
 * affected jobs, 8 of 13 in 1-4, 1 of 398 elsewhere, the lists still differ from the exact twin's; before,
 * all of them did. Only the exact tree would settle those (0.75 ms a job on the PS5).
 * [clip-fi] lines count the estimates that were clamped (or would have been). The exact twin of the
 * tree (hs_clip_tree_exact.c) has the SPU's own floats and must not include this. */
#ifndef HS_CLIP_FFIX_H
#define HS_CLIP_FFIX_H
#include "spu_context.h"
#include "spu_helpers.h"
#include <smmintrin.h>
#ifdef __cplusplus
extern "C" {
#endif
u128 hs_clip_fi_big(u128 r);                 /* port/ext/hs_clip_exact.c */
#ifdef __cplusplus
}
#endif
static inline __attribute__((always_inline)) u128 hs_clip_fi_finite(u128 r)
{
    const __m128i v = _mm_loadu_si128((const __m128i*)&r);
    const __m128i big = _mm_cmpgt_epi32(_mm_and_si128(v, _mm_set1_epi32(0x7FFFFFFF)), _mm_set1_epi32(0x7E000000));
    if (__builtin_expect(_mm_movemask_epi8(big) != 0, 0)) return hs_clip_fi_big(r);
    return r;
}
#define spu_fi(a, b) hs_clip_fi_finite(spu_fi(a, b))
#endif
