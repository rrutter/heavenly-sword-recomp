/* Force-included in the soldier animation job's sources by a test build (cmake
 * HS_ANIM_FSPECIAL_DIAG, never flown): counts where the job's native floats meet a value the
 * host and the SPU disagree on.
 *
 * With the host's plain floats (SPU_FAST_FLOAT_ONLY) a word of biased exponent 255 is an
 * infinity or a not-a-number; on the SPU it is a large number. Such a word first appears as
 * (1) an overflow or (2) an invalid operation of a native op -- both leave a sticky flag in
 * MXCSR -- or (3) as the reciprocal estimate of zero (frest / frsqest / fi are exact
 * emulations and return the SPU's large number), which leaves no flag: counted here.
 * Read by the dispatcher (hs_jobnt.c, JN_FSPECIAL) around every native root call. */
#ifndef HS_ANIM_FGUARD_H
#define HS_ANIM_FGUARD_H
#include "spu_context.h"
#include "spu_helpers.h"
#if defined(_MSC_VER)
extern __declspec(thread) unsigned hs_anim_fspecial;
#else
extern __thread unsigned hs_anim_fspecial;
#endif
static inline __attribute__((always_inline)) u128 hs_anim_fnote(u128 r)
{
    const __m128i v = _mm_loadu_si128((const __m128i*)&r), e = _mm_set1_epi32(0x7F800000);
    if (__builtin_expect(_mm_movemask_epi8(_mm_cmpeq_epi32(_mm_and_si128(v, e), e)) != 0, 0)) hs_anim_fspecial++;
    return r;
}
#define spu_fi(a, b)   hs_anim_fnote(spu_fi(a, b))
#define spu_frest(a)   hs_anim_fnote(spu_frest(a))
#define spu_frsqest(a) hs_anim_fnote(spu_frsqest(a))
#endif
