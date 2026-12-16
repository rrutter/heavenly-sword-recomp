/* Native call tree for the batch render job, module 43754202 (bren_spu_ps3.mod): the same dispatcher and
 * checker as the clipper's (hs_jobnt.c), compiled once more under its own names.
 *
 * Why (PS5 log 225, 5-1 "Bohan's Army", docs/perf_ch5_options_2026-12-13.md item 4): 277 to 355 jobs a frame
 * of about 74 us, 20 to 24 ms of worker time a frame. The time is spread over the whole job (the largest
 * function a third, four small copy loops of 2 to 3% each), and 30% of it is entering and leaving pieces of
 * lifted code. A tree pays none of that inside the root.
 *
 * Root: 0xA8E0, the job's worker (called once a job from the job's main 0xBAC0; everything the job does to
 * the game happens in it): 149 pieces of code, the functions 0x54C0, 0x5C90, 0x7A98, 0xB750, 0xBFE0 and
 * 0xCA48 inlined. Its side effects are the manager's services (get buffer, allocate / free a transfer tag:
 * balanced), gets of the draw's blocks, and PUTS of its command blocks to addresses its input names
 * (video memory and the command buffer; no atomic update, traced 12-04 and counted in check mode). So the
 * check's double run puts the same bytes to the same places twice, and JN_XFER_CHECK compares every
 * transfer of the two runs, the bytes of every put included (most of the job's output leaves local store
 * before the root returns, so the local store comparison alone would not see it).
 *
 *   HS_BREN_NATIVE=0|1|2    lifted / native tree / check (see hs_jobnt.c).
 *   HS_BREN_NATIVE_AB=<s>   on/off turns of s seconds, "[bren-native] on|off".
 *   HS_BREN_LOOPS=0|1       with the tree: its 30 copy loops (sixteen bytes a turn, about 5,000 turns a job)
 *                           fast-forwarded by port/ext/hs_nt_loops.h (the generator's --loops). Off when unset.
 *   HS_BREN_LOOPS_AB=<s>    with HS_BREN_LOOPS=1: on/off turns of s seconds, "[bren-loops] on|off".
 *
 * The tree's generated code calls hs_jobnt_bren_* (scripts/bren_native_gen.sh renames them), and its hook
 * calls hs_jobnt_bren_hook (scripts/spu_jobnt_hooks.py --fn). */
#define JN_ENV  "HS_BREN_NATIVE"
#define JN_TAG  "bren-native"
#define JN_WHAT "batch render job (draw commands for batched objects)"
#define JN_XFER_CHECK 1
#define hs_jobnt_hook        hs_jobnt_bren_hook
#define hs_jobnt_fast        hs_jobnt_bren_fast
#define hs_jobnt_fast_miss   hs_jobnt_bren_fast_miss
#define hs_jobnt_callee_bail hs_jobnt_bren_callee_bail
#ifdef HS_BREN_DEFAULT
#  define HS_JOBNT_DEFAULT HS_BREN_DEFAULT
#endif
#include "hs_jobnt.c"

/* asked once a job by the tree. The turn clock is read about every 6 ms, not every job: a clock read is a
 * system call on the PS5 (0.94 us) and there are 300 jobs a frame. */
int hs_bren_loops_on(void)
{
    static int s_on = -1, s_ab, s_cur, s_last = -1;
    static unsigned long long s_next;
    if (__builtin_expect(s_on < 0, 0)) {
        const char* e = getenv("HS_BREN_LOOPS");
        const char* a = getenv("HS_BREN_LOOPS_AB");
        const int on = e && atoi(e) != 0;
        s_ab = a && atoi(a) > 0 ? atoi(a) : 0;
        s_cur = on;
        if (__atomic_exchange_n(&s_on, on, __ATOMIC_RELAXED) < 0 && on)
            fprintf(stderr, "[bren-loops] the batch render tree's copy loops are fast-forwarded (HS_BREN_LOOPS=1)%s\n",
                    s_ab ? ", in on/off turns" : "");
    }
    if (!s_on || !s_ab) return s_on;
#if defined(__x86_64__) || defined(_M_X64)
    const unsigned long long t = __rdtsc();
    if (t < __atomic_load_n(&s_next, __ATOMIC_RELAXED)) return __atomic_load_n(&s_cur, __ATOMIC_RELAXED);
    __atomic_store_n(&s_next, t + 20000000ull, __ATOMIC_RELAXED);
#endif
    struct timespec ts;
#if defined(_WIN32)
    timespec_get(&ts, TIME_UTC);
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
    const int w = (int)((ts.tv_sec / s_ab) & 1);              /* window 0 on, 1 off, as the tree's own turns */
    if (__atomic_exchange_n(&s_last, w, __ATOMIC_RELAXED) != w)
        fprintf(stderr, "[bren-loops] %s\n", w ? "off" : "on");
    __atomic_store_n(&s_cur, !w, __ATOMIC_RELAXED);
    return !w;
}
