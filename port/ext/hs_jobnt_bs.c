/* Native call tree for the face-animation ("blendshape") job, module 423B8402
 * (bs_spu_ps3.mod): the same dispatcher and checker as the clipper's
 * (hs_jobnt.c), compiled once more under its own names, so both trees can be in
 * one build with their own switches.
 *
 * Why (flights 121-122, 2026-12-09): in 2-10 Shen's escape main waits ~4 ms a
 * frame for this one job (one lane busy, nothing queued); in close-ups it takes
 * 2.3-2.4 ms a job on the PS5 (max 9 ms).
 *
 *   HS_BS_NATIVE=0|1|2   lifted / native tree / check (see hs_jobnt.c).
 *
 * The tree's generated code calls hs_jobnt_bs_* (scripts/bs_native_gen.sh renames
 * them), and its hook calls hs_jobnt_bs_hook (scripts/spu_jobnt_hooks.py --fn). */
#define JN_ENV  "HS_BS_NATIVE"
#define JN_TAG  "bs-native"
#define JN_WHAT "face-animation (blendshape) job"
#define hs_jobnt_hook        hs_jobnt_bs_hook
#define hs_jobnt_fast        hs_jobnt_bs_fast
#define hs_jobnt_fast_miss   hs_jobnt_bs_fast_miss
#define hs_jobnt_callee_bail hs_jobnt_bs_callee_bail
#ifdef HS_BS_DEFAULT
#  define HS_JOBNT_DEFAULT HS_BS_DEFAULT
#endif
#include "hs_jobnt.c"
