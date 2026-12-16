/* Native call tree for the army3 job, module 4242AE02 (army3_spu_ps3.mod): the same dispatcher and
 * checker as the clipper's (hs_jobnt.c), compiled once more under its own names.
 *
 * Why (PS5 log 157, Dawn Siege barrage, and the fresh-eyes report of 2026-12-10): army2 is
 * 18.5 worker-ms a frame in 41 jobs, 83% of it one loop; army3 is ONE job of 5.3-5.9 ms that
 * cannot start before the army2 jobs end, so main's "every job finished" wait is at least
 * as long as army3.
 *
 *   HS_ARMY3_NATIVE=0|1|2   lifted / native tree / check (see hs_jobnt.c).
 *   HS_ARMY3_NATIVE=3       the LIFTED job with its sort (0x8BA8, about 80% of the job on the PS5)
 *                           written by hand: port/ext/hs_army3_sort.h. The tree is not used.
 *   HS_ARMY3_NATIVE=4       check of 3: every sort also run lifted and compared at the function's
 *                           interface; the lifted result is the one kept.
 *                           HS_ARMY3_NATIVE_STRESS=<n>: n made-up soldier lists checked before each
 *                           real one. HS_ARMY3_SORT_BREAK=1: a deliberately wrong tie order, to see
 *                           the check catch it.
 *   HS_ARMY3_NATIVE_AB=<s>  (any mode) on/off turns of s seconds, "[army3-native] on|off".
 *
 * The tree's generated code calls hs_jobnt_army3_* (scripts/army_native_gen.sh renames them),
 * and its hook calls hs_jobnt_army3_hook (scripts/spu_jobnt_hooks.py --fn). */
#define JN_ENV  "HS_ARMY3_NATIVE"
#define JN_TAG  "army3-native"
#define JN_WHAT "army, third job (once a frame, the soldier list)"
#define hs_jobnt_hook        hs_jobnt_army3_hook
#define hs_jobnt_fast        hs_jobnt_army3_fast
#define hs_jobnt_fast_miss   hs_jobnt_army3_fast_miss
#define hs_jobnt_callee_bail hs_jobnt_army3_callee_bail
#define JN_KERNEL_ROOT        0x8BA8u
#define JN_KERNEL_WHAT        "its sort (0x8BA8)"
#define JN_KERNEL_HEADER      "hs_army3_sort.h"
#define JN_KERNEL_OK          hs_army3_sort_ok
#define JN_KERNEL_FN          hs_army3_sort
#define JN_KERNEL_STRESS_PREP hs_army3_sort_stress_prep
#define JN_KERNEL_REPORT      hs_army3_sort_report
#ifdef HS_ARMY3_DEFAULT
#  define HS_JOBNT_DEFAULT HS_ARMY3_DEFAULT
#endif
#include "hs_jobnt.c"
