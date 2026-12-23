/* Native call trees for the soldier animation job, module 42D88E02 (lift
 * jobmod_b2bca4270516_e0040): the same dispatcher and checker as the clipper's
 * (hs_jobnt.c), compiled once more under its own names.
 *
 * Why (flights 125 and 128, 2026-12-09): the prologue battle and the Roach fight are
 * paced by this job -- all five SPURS lanes busy, anim the largest share (3.6 ms a
 * job, ~1 s of worker time per second).
 *
 *   HS_ANIM_NATIVE=0|1|2   lifted / native tree / check (see hs_jobnt.c).
 *
 * scripts/anim_native_gen.sh renames the tree's dispatcher calls to hs_jobnt_anim_*,
 * and the build hooks the roots with scripts/spu_jobnt_hooks.py --fn hs_jobnt_anim_hook. */
#define JN_ENV  "HS_ANIM_NATIVE"
#define JN_TAG  "anim-native"
#define JN_WHAT "soldier animation job"
#define hs_jobnt_hook        hs_jobnt_anim_hook
#define hs_jobnt_fast        hs_jobnt_anim_fast
#define hs_jobnt_fast_miss   hs_jobnt_anim_fast_miss
#define hs_jobnt_callee_bail hs_jobnt_anim_callee_bail
#ifdef HS_ANIM_DEFAULT
#  define HS_JOBNT_DEFAULT HS_ANIM_DEFAULT
#endif
#ifdef HS_ANIM_KSEARCH_ROOT
/* the key search root (port/ext/hs_anim_ksearch.c): native only while its switch is on */
extern int hs_anim_ksearch_live(void);
/* root 0x52C0 (the joint table loop, same file): native only while HS_ANIM_K52C0 is on */
extern int hs_anim_k52c0_live(void);
#  define JN_ROOT_LIFTED(addr) (((addr) == HS_ANIM_KSEARCH_ROOT && !hs_anim_ksearch_live()) || \
                                ((addr) == 0x52C0u && !hs_anim_k52c0_live()))
#endif
#ifdef HS_ANIM_FSPECIAL_DIAG
/* the test build that counts float specials (port/ext/hs_anim_fguard.h) */
#  if defined(_WIN32)
__declspec(thread) unsigned hs_anim_fspecial;
#  else
__thread unsigned hs_anim_fspecial;
#  endif
#  define JN_FSPECIAL hs_anim_fspecial
#endif
/* HS_ANIM_PLACE_COPIES builds: the generated list of further copies of 0x10EE8 (hs_anim_place.h) */
#if defined(__has_include)
#  if __has_include("hs_anim_place_list.h")
#    include "hs_anim_place_list.h"
#  endif
#endif
#include "hs_jobnt.c"
