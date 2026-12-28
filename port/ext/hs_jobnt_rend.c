/* Native call tree for the renderer job, module 427BA002 (renderer_spu_ps3.mod): the same dispatcher and
 * checker as the clipper's (hs_jobnt.c), compiled once more under its own names.
 *
 * Why (PS5 log 221's profile, 5-1 "Bohan's Army"): about 14 jobs a frame of 655 us, the longest pieces of work
 * at the end of main's job-list wait, and still lifted code. The profile is flat: the worker 0xA968 has 40% of the
 * module's samples and its 30 hottest instructions 16% of those, most of them register saves and reloads
 * around runtime calls. There is no loop to write by hand first; the tree removes the entering and leaving.
 *
 * Root: 0xA968, the job's worker (scripts/rend_native_gen.sh): 178 pieces of code, the functions 0x42F0,
 * 0x54C0, 0x5C90, 0x7A80, 0xB6C0, 0xBF50 and 0xC9B8 inlined. For each draw it gets seven blocks and an eighth,
 * fixes their addresses, builds the commands and puts them. Its side effects are the manager's services
 * (allocate / free a transfer tag: balanced), those gets, and PUTS to addresses its input names (video memory
 * and the command buffer). So the check's double run puts the same bytes to the same places twice, and
 * JN_XFER_CHECK compares every transfer of the two runs, the bytes of every put included.
 *
 *   HS_REND_NATIVE=0|1|2    lifted / native tree / check (see hs_jobnt.c).
 *   HS_REND_NATIVE_AB=<s>   on/off turns of s seconds, "[rend-native] on|off".
 *
 * The tree's generated code calls hs_jobnt_rend_* (scripts/rend_native_gen.sh renames them), and its hook
 * calls hs_jobnt_rend_hook (scripts/spu_jobnt_hooks.py --fn). */
#define JN_ENV  "HS_REND_NATIVE"
#define JN_TAG  "rend-native"
#define JN_WHAT "renderer job (draw commands for the scene's objects)"
#define JN_XFER_CHECK 1
#define hs_jobnt_hook        hs_jobnt_rend_hook
#define hs_jobnt_fast        hs_jobnt_rend_fast
#define hs_jobnt_fast_miss   hs_jobnt_rend_fast_miss
#define hs_jobnt_callee_bail hs_jobnt_rend_callee_bail
#ifdef HS_REND_DEFAULT
#  define HS_JOBNT_DEFAULT HS_REND_DEFAULT
#endif
#include "hs_jobnt.c"
