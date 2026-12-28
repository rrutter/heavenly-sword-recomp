/* HS_INIT_WAIT(): one turn of waiting for a lock whose holder may print, read files or sleep.
 *
 * It gives up the CPU. On the PS5 every game thread runs SCHED_FIFO at one priority: a thread that waits in a tight loop is never pushed
 * aside, so enough waiters keep the holder from ever running again (flight 216 froze that way). Rules for every lock in this port and the
 * SDK: do not print while you hold one; if the holder can enter the system at all, wait with this, never in a tight loop. */
#ifndef HS_INIT_WAIT_H
#define HS_INIT_WAIT_H
#if defined(_WIN32)
#  ifdef __cplusplus
extern "C"
#  endif
__declspec(dllimport) int __stdcall SwitchToThread(void);
#  define HS_INIT_WAIT() ((void)SwitchToThread())
#else
#  include <sched.h>
#  define HS_INIT_WAIT() ((void)sched_yield())
#endif
#endif
