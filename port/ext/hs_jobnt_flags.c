/* Native call tree for the cloth ("flags") job, module 56273C8E (lift
 * jobmod_56273c8e9287_e17E0): the same dispatcher and checker as the clipper's
 * (hs_jobnt.c), compiled once more under its own names.
 *
 * Why (PS5 log 156, 2026-12-10): at the chapter 1 catapults the flags job is 22 ms of
 * lane time a frame (137 jobs), 30 ms at the cliff clearing, and main waits ~6 ms a
 * frame for that queue to drain with all five lanes busy. One function, the constraint
 * relaxation 0x4138, is 75-81% of a job; it calls nothing and does no DMA, so the
 * check mode can run it twice.
 *
 *   HS_FLAGS_NATIVE=0|1|2        lifted / native tree / check (see hs_jobnt.c)
 *   HS_FLAGS_NATIVE_KERNEL=1     with the hand-written loop (hs_flags_kernel.c), any mode
 *   HS_FLAGS_NATIVE_AB=<secs>    native and lifted in turns
 *
 * scripts/flags_native_gen.sh writes the tree and renames its dispatcher calls to
 * hs_jobnt_flags_*; the build hooks the root with spu_jobnt_hooks.py --fn hs_jobnt_flags_hook. */
#define JN_ENV  "HS_FLAGS_NATIVE"
#define JN_TAG  "flags-native"
#define JN_WHAT "cloth (flags) job"
#define hs_jobnt_hook        hs_jobnt_flags_hook
#define hs_jobnt_fast        hs_jobnt_flags_fast
#define hs_jobnt_fast_miss   hs_jobnt_flags_fast_miss
#define hs_jobnt_callee_bail hs_jobnt_flags_callee_bail
#ifdef HS_FLAGS_DEFAULT
#  define HS_JOBNT_DEFAULT HS_FLAGS_DEFAULT
#endif
#include "hs_jobnt.c"
