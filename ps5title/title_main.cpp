/*
 * Heavenly Sword (recompiled) for the PS5 -- the title's program.
 *
 * ps5/src/main.cpp calls ps5_title_main once the platform layer is up (klog,
 * the pad, the splash) and volk points at the RADV linked in. This hands the
 * port (HS-clean, built as a static library: main() is hs_port_main) the
 * console's pad and sound through ps3emu/host_io.h, and runs it.
 *
 * Files, all inside the title's folder (/app0 -- a title can open nothing else):
 *   /app0/hs-eboot.elf                      the decrypted EBOOT the port loads
 *   /app0/games/Heavenly Sword BCUS98132/   the disc (PS3_GAME, PS3_DISC.SFB) and
 *                                           the dev_hdd0/1 directories the port writes
 *   /app0/hs-log.txt                        the port's log (stdout + stderr), readable
 *                                           by putting the drive back in the PC
 *   /app0/hs-env.txt                        optional: NAME=value lines, set before start
 *
 * The pad: player 1..4 = the console's controllers. OPTIONS = START, the touch
 * pad's click = SELECT; the PS button stays the console's.
 */
#include <dlfcn.h>
#include "platform.h"
#include "ps3emu/host_io.h"
#include "ps3emu/ps3_ftrace.h"   /* ps3_ft_trigger: PS3_FTRACE=trigger:<s>:<path> opens on L3+R3 */
extern "C" void rsx_vulkan_backend_request_shot(const char* path);   /* SELECT+L1 */
extern "C" unsigned long long ps3_qpc_us(void);                      /* the clock and the flip number of the [padlog] lines */
extern "C" unsigned long long cellGcm_flips_completed(void);
extern "C" volatile int g_rsx_overlay_padnote, g_padlog_notice_taken;
#include "hs_pad_lost_press.h"
/* the console side of the button log (added to the platform file by the lab build; absent elsewhere) */
// Only the lab's console file has these. The kit's own has not, and the PS5's link tool takes no name that nothing defines:
// so these empty ones stand in (0 = not there), and a console file that has them replaces them.
extern "C" __attribute__((weak)) void pad_console_state(int*, int*, int*, unsigned*) {}
extern "C" __attribute__((weak)) int pad_console_info(int, long long*) { return 0; }
extern "C" __attribute__((weak)) int pad_console_lost(void) { return 0; }
extern "C" __attribute__((weak)) int pad_console_fresh(void) { return 0; }
extern "C" __attribute__((weak)) int pad_console_raw(unsigned char*) { return 0; }
extern "C" __attribute__((weak)) int pad_console_device(int, unsigned char*) { return 0; }
/* Ordinary imports, on purpose: as weak ones the console left them empty (flight 264, log 84). */
extern "C" int sceSystemServiceGetStatus(void* status);
extern "C" int sceSystemServiceReceiveEvent(void* event);
static volatile int g_pad_marked = -1;          /* 1 = the newest readings carry the shell's mark */
static int g_launch;                                                  /* this launch's number (hs-log-<n>.txt) */

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <ctime>
#include <string>
#include <algorithm>
#include <unistd.h>
#include <sched.h>
#include <sys/stat.h>
#include <pthread.h>
#include <fcntl.h>
#include <poll.h>
#include <cerrno>
#include <immintrin.h>
#include <signal.h>
#include <ucontext.h>
#include <sys/mman.h>

extern "C" int32_t scePthreadGetaffinity(pthread_t thread, uint64_t* mask);   /* ps5platform/kernel.h */
extern "C" int32_t scePthreadSetaffinity(pthread_t thread, uint64_t mask);

extern int hs_port_main(int argc, char** argv);
#include "hs_env_best.h"
#include "hs_wait_probe.h"
int hs_wait_probe::pin(int cpu) { return scePthreadSetaffinity(pthread_self(), 1ull << cpu); }
#include "hs_lineup.h"
#include "hs_save_over.h"
#include "hs_vblank.h"

/* ---------------------------------------------------------------------------
 * The cycle-counter clock (flight 16). On the console clock_gettime is a
 * kernel call, ~940 ns (flight 15's prim line); rdtsc is 11 ns. The guest
 * timebase (mftb, which the game's own job-wait loop polls), the runtime's
 * QueryPerformanceCounter and every timer read go through clock_gettime, so
 * the link wraps it (hs.cmake --wrap=clock_gettime) and, with HS_TSC_CLOCK on,
 * CLOCK_MONOTONIC is served from the TSC:
 *   value = base_ns + (tsc - base_tsc) * mult >> 32
 * Once a second the first reader re-anchors at the current value (continuous)
 * and picks a slope that closes the gap to the kernel's clock over the next
 * second, the correction capped at +-500 ppm: never backwards, never drifting.
 * Parameters live in a ring of 16 slots published by index, so a reader never
 * sees a half-written set (a slot is rewritten 16 s after it was retired).
 * Every other clock id passes straight through.
 * -------------------------------------------------------------------------*/
extern "C" int __real_clock_gettime(clockid_t, struct timespec*);
extern "C" void hs_defaults_rz_mods(void);   /* port/ext/hs_defaults.cpp */
namespace {
struct TscParams { unsigned long long base_tsc, base_ns, mult; };
TscParams g_tsc[16];
volatile unsigned g_tsc_slot;
volatile int g_tsc_on;
volatile int g_tsc_busy;
unsigned long long g_tsc_next;                 /* tsc of the next re-anchor */
unsigned long long g_tsc_t0, g_tsc_n0;         /* the long baseline's start */
unsigned long long g_tsc_per_s;                /* ticks per second, measured */

unsigned long long real_mono_ns()
{
    timespec t; __real_clock_gettime(CLOCK_MONOTONIC, &t);
    return (unsigned long long)t.tv_sec * 1000000000ull + (unsigned long long)t.tv_nsec;
}
/* one (tsc, ns) pair: the TSC read on both sides of the kernel clock, midpoint */
void tsc_pair(unsigned long long& tsc, unsigned long long& ns)
{
    unsigned long long best = ~0ull;
    for (int i = 0; i < 5; i++) {
        const unsigned long long a = __builtin_ia32_rdtsc();
        const unsigned long long n = real_mono_ns();
        const unsigned long long b = __builtin_ia32_rdtsc();
        if (b - a < best) { best = b - a; tsc = a + (b - a) / 2; ns = n; }
    }
}
inline unsigned long long tsc_value(const TscParams& p, unsigned long long tsc)
{
    return p.base_ns + (unsigned long long)(((unsigned __int128)(tsc - p.base_tsc) * p.mult) >> 32);
}
void tsc_reanchor(unsigned long long now_tsc)
{
    if (__atomic_exchange_n(&g_tsc_busy, 1, __ATOMIC_ACQUIRE)) return;
    if (now_tsc >= g_tsc_next) {
        const TscParams& cur = g_tsc[__atomic_load_n(&g_tsc_slot, __ATOMIC_ACQUIRE) & 15];
        unsigned long long tsc, real;
        tsc_pair(tsc, real);
        const unsigned long long mine = tsc_value(cur, tsc);
        /* ticks per second over everything since the start: ever more exact */
        if (real > g_tsc_n0) g_tsc_per_s = (unsigned long long)((unsigned __int128)(tsc - g_tsc_t0) * 1000000000ull / (real - g_tsc_n0));
        /* aim to reach the kernel's clock one second from now */
        long long gap = (long long)(real - mine);
        const long long cap = 500000;           /* 500 ppm of a second, in ns */
        if (gap > cap) gap = cap;
        if (gap < -cap) gap = -cap;
        const unsigned long long ns_next = 1000000000ull + (unsigned long long)gap;
        TscParams np;
        np.base_tsc = tsc; np.base_ns = mine;
        np.mult = (unsigned long long)(((unsigned __int128)ns_next << 32) / g_tsc_per_s);
        const unsigned nslot = (__atomic_load_n(&g_tsc_slot, __ATOMIC_RELAXED) + 1) & 15;
        g_tsc[nslot] = np;
        __atomic_store_n(&g_tsc_slot, nslot, __ATOMIC_RELEASE);
        g_tsc_next = tsc + g_tsc_per_s;
    }
    __atomic_store_n(&g_tsc_busy, 0, __ATOMIC_RELEASE);
}
/* start: a 50 ms measurement of the TSC's rate against the kernel's clock */
void tsc_clock_start()
{
    unsigned long long t0, n0, t1, n1;
    tsc_pair(t0, n0);
    do { tsc_pair(t1, n1); } while (n1 - n0 < 50000000ull);
    g_tsc_t0 = t0; g_tsc_n0 = n0;
    g_tsc_per_s = (unsigned long long)((unsigned __int128)(t1 - t0) * 1000000000ull / (n1 - n0));
    TscParams p;
    p.base_tsc = t1; p.base_ns = n1;
    p.mult = (unsigned long long)(((unsigned __int128)1000000000ull << 32) / g_tsc_per_s);
    g_tsc[0] = p;
    g_tsc_next = t1 + g_tsc_per_s;
    __atomic_store_n(&g_tsc_slot, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_tsc_on, 1, __ATOMIC_RELEASE);
}
} // namespace

/* ---------------------------------------------------------------------------
 * SCHED_RR for every thread (flight 17). Titles run SCHED_FIFO (priority 700)
 * on the console, and FIFO never preempts a thread that spins: a spinning
 * thread keeps its core until it blocks. The guest PPU spins in its job wait
 * (func_00CAE0E8, ~30% of the main thread) while the SPU workers it waits on
 * need cores. The RPCS3 fork's HS fix was exactly this (PS3emu AGENTS.md:
 * "5 polling kernels + spinning PPU gridlocked 7 cores. SCHED_RR restores the
 * timeslicing"; Utilities/Thread.cpp). With HS_SCHED_RR on, the main thread
 * turns SCHED_RR at its own priority before the game starts, and every thread
 * after it inherits that (the platform's pthread_create wrap keeps the
 * inherit setting; the probe thread below shows what a new thread gets).
 * -------------------------------------------------------------------------*/
static void* rr_probe(void* p)
{
    int pol = -1; sched_param sp; std::memset(&sp, 0, sizeof sp);
    pthread_getschedparam(pthread_self(), &pol, &sp);
    ((int*)p)[0] = pol; ((int*)p)[1] = sp.sched_priority;
    return nullptr;
}

extern "C" int __wrap_clock_gettime(clockid_t id, struct timespec* ts)
{
    if (id != CLOCK_MONOTONIC || !__atomic_load_n(&g_tsc_on, __ATOMIC_ACQUIRE))
        return __real_clock_gettime(id, ts);
    const unsigned long long tsc = __builtin_ia32_rdtsc();
    if (__builtin_expect(tsc >= g_tsc_next, 0)) tsc_reanchor(tsc);
    const TscParams& p = g_tsc[__atomic_load_n(&g_tsc_slot, __ATOMIC_ACQUIRE) & 15];
    const unsigned long long ns = tsc_value(p, tsc < p.base_tsc ? p.base_tsc : tsc);
    ts->tv_sec = (time_t)(ns / 1000000000ull);
    ts->tv_nsec = (long)(ns % 1000000000ull);
    return 0;
}
extern "C" void ps3_sample_trigger(void);   /* ps3recomp runtime/platform/thread_place.c */

/* ---------------------------------------------------------------------------
 * Thread-local census (flight 41, HS_TLSCOUNT=1; off since flight 42). The PS5 SDK
 * builds with -femulated-tls: every thread-local access is a call to
 * __emutls_get_address(control). Moving the pending-transfer slot out of TLS
 * (PPU/SPU_CTX_TRAMP) was worth +9% (flight 24). This counts the calls that
 * remain, per control variable, split into the guest main thread ("ppu main")
 * and every other thread, and prints the top ones every 5 s as offsets from
 * g_tls_anchor (resolve with eboot.map: anchor address + offset = the
 * __emutls_v.<name> symbol). Counters are per CPU (RDPID), plain increments:
 * a rare lost count from a migration mid-update does not matter here.
 * -------------------------------------------------------------------------*/
extern "C" void* __real___emutls_get_address(void* control);
static volatile int g_tls_anchor;
static volatile int g_tls_on = -1;              /* -1 until the env is read */
static volatile pthread_t g_tls_main_thread;    /* the "ppu main" host thread */
struct TlsSlot { uintptr_t key; unsigned long long n_main, n_other; };
static constexpr int kTlsCpus = 16, kTlsSlots = 512;
static TlsSlot g_tls_tab[kTlsCpus][kTlsSlots] __attribute__((aligned(128)));
static volatile unsigned g_tls_cpu_seen;
/* HS_TLS_FAST (2026-12-13): the main thread's lookups from a table of its own (hs_tls_fast.h) */
extern "C" char __ehdr_start[];
static inline void* hs_tls_real(void* control) { return __real___emutls_get_address(control); }
static inline uintptr_t hs_tls_image_base(void) { return (uintptr_t)__ehdr_start; }
static inline uintptr_t hs_tls_emutls_code(void) { return (uintptr_t)&__real___emutls_get_address; }
#include "hs_tls_fast.h"
extern "C" void* __wrap___emutls_get_address(void* control)
{
    if (void* const fast = hs_tls_fast(control)) return fast;
    if (__builtin_expect(g_tls_on > 0, 0)) {   /* off in flights: the census is the rare case */
        unsigned long long cpu;
        __asm__ volatile("rdpid %0" : "=r"(cpu));
        cpu &= kTlsCpus - 1;
        const uintptr_t key = (uintptr_t)control;
        TlsSlot* tab = g_tls_tab[cpu];
        unsigned h = (unsigned)((key >> 4) * 0x9E3779B1u) >> (32 - 9);
        for (int probe = 0; probe < 8; probe++, h = (h + 1) & (kTlsSlots - 1)) {
            TlsSlot& s = tab[h];
            if (s.key == key || s.key == 0) {
                s.key = key;
                if (pthread_self() == g_tls_main_thread) s.n_main++; else s.n_other++;
                break;
            }
        }
        if (!(g_tls_cpu_seen >> cpu & 1)) __atomic_or_fetch(&g_tls_cpu_seen, 1u << cpu, __ATOMIC_RELAXED);
    }
    return __real___emutls_get_address(control);
}
/* ---------------------------------------------------------------------------
 * Thread-library census (flight 62, HS_PTHREAD_WATCH=0 turns the report off).
 * Flights 59-61 ran out of "ScePthread Internal Memory" after ~50,000 Havok SPURS
 * tasks (with or without the thread pool), then froze or crashed. On this libc a
 * pthread_mutex_t / cond / rwlock / attr is a POINTER to an object the thread
 * library allocates -- at *_init, or lazily on first use of a zeroed (static
 * initializer) one -- and frees only at *_destroy. Every call into those reaches a
 * __wrap_ here (hs.cmake --wrap=...): it counts objects made and destroyed by kind,
 * and the code address that made each (lazy creations caught at lock/wait/signal
 * when the handle is still NULL). Every 10 s: totals, and the creators by count,
 * as offsets from g_pt_anchor (eboot.map: anchor address + offset = the caller).
 * A leak is a creator whose count climbs with the fight.
 * -------------------------------------------------------------------------*/
static volatile int g_pt_anchor;
enum { PT_MUTEX, PT_COND, PT_RWLOCK, PT_ATTR, PT_MATTR, PT_CATTR, PT_THREAD, PT_KEY, PT_KINDS };   /* PT_THREAD unused: the platform layer wraps pthread_create itself */
static const char* const kPtName[PT_KINDS] = { "mutex", "cond", "rwlock", "attr", "mutexattr", "condattr", "thread", "key" };
static unsigned long long g_pt_made[PT_KINDS], g_pt_gone[PT_KINDS];
struct PtSite { uintptr_t ra; unsigned kind; unsigned long long n; };
static constexpr int kPtSites = 1024;
static PtSite g_pt_site[kPtSites];
static void pt_made(int kind, void* ra)
{
    __atomic_add_fetch(&g_pt_made[kind], 1, __ATOMIC_RELAXED);
    const uintptr_t key = (uintptr_t)ra ^ ((uintptr_t)kind << 60);
    unsigned h = (unsigned)((key >> 2) * 0x9E3779B1u) >> 22;
    for (int probe = 0; probe < 32; probe++, h = (h + 1) & (kPtSites - 1)) {
        PtSite& st = g_pt_site[h];
        uintptr_t cur = __atomic_load_n(&st.ra, __ATOMIC_ACQUIRE);
        if (cur == 0) {
            uintptr_t z = 0;
            if (__atomic_compare_exchange_n(&st.ra, &z, key, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) cur = key;
            else cur = z;
        }
        if (cur == key) { st.kind = (unsigned)kind; __atomic_add_fetch(&st.n, 1, __ATOMIC_RELAXED); return; }
    }
}
static inline void pt_gone(int kind) { __atomic_add_fetch(&g_pt_gone[kind], 1, __ATOMIC_RELAXED); }
#define PT_RA __builtin_return_address(0)
extern "C" {
int __real_pthread_mutex_init(pthread_mutex_t*, const pthread_mutexattr_t*);
int __real_pthread_mutex_destroy(pthread_mutex_t*);
int __real_pthread_mutex_lock(pthread_mutex_t*);
int __real_pthread_mutex_trylock(pthread_mutex_t*);
int __real_pthread_cond_init(pthread_cond_t*, const pthread_condattr_t*);
int __real_pthread_cond_destroy(pthread_cond_t*);
int __real_pthread_cond_wait(pthread_cond_t*, pthread_mutex_t*);
int __real_pthread_cond_timedwait(pthread_cond_t*, pthread_mutex_t*, const struct timespec*);
int __real_pthread_cond_signal(pthread_cond_t*);
int __real_pthread_cond_broadcast(pthread_cond_t*);
int __real_pthread_rwlock_init(pthread_rwlock_t*, const pthread_rwlockattr_t*);
int __real_pthread_rwlock_destroy(pthread_rwlock_t*);
int __real_pthread_rwlock_rdlock(pthread_rwlock_t*);
int __real_pthread_rwlock_wrlock(pthread_rwlock_t*);
int __real_pthread_attr_init(pthread_attr_t*);
int __real_pthread_attr_destroy(pthread_attr_t*);
int __real_pthread_mutexattr_init(pthread_mutexattr_t*);
int __real_pthread_mutexattr_destroy(pthread_mutexattr_t*);
int __real_pthread_condattr_init(pthread_condattr_t*);
int __real_pthread_condattr_destroy(pthread_condattr_t*);
int __real_pthread_key_create(pthread_key_t*, void (*)(void*));
int __real_pthread_key_delete(pthread_key_t);

int __wrap_pthread_mutex_init(pthread_mutex_t* m, const pthread_mutexattr_t* a)
{ int r = __real_pthread_mutex_init(m, a); if (!r) pt_made(PT_MUTEX, PT_RA); return r; }
int __wrap_pthread_mutex_destroy(pthread_mutex_t* m)
{ const bool live = m && *m; int r = __real_pthread_mutex_destroy(m); if (!r && live) pt_gone(PT_MUTEX); return r; }
int __wrap_pthread_mutex_lock(pthread_mutex_t* m)
{ if (__builtin_expect(m && !*m, 0)) pt_made(PT_MUTEX, PT_RA); return __real_pthread_mutex_lock(m); }
int __wrap_pthread_mutex_trylock(pthread_mutex_t* m)
{ if (__builtin_expect(m && !*m, 0)) pt_made(PT_MUTEX, PT_RA); return __real_pthread_mutex_trylock(m); }
int __wrap_pthread_cond_init(pthread_cond_t* c, const pthread_condattr_t* a)
{ int r = __real_pthread_cond_init(c, a); if (!r) pt_made(PT_COND, PT_RA); return r; }
int __wrap_pthread_cond_destroy(pthread_cond_t* c)
{ const bool live = c && *c; int r = __real_pthread_cond_destroy(c); if (!r && live) pt_gone(PT_COND); return r; }
int __wrap_pthread_cond_wait(pthread_cond_t* c, pthread_mutex_t* m)
{ if (__builtin_expect(c && !*c, 0)) pt_made(PT_COND, PT_RA); return __real_pthread_cond_wait(c, m); }
int __wrap_pthread_cond_timedwait(pthread_cond_t* c, pthread_mutex_t* m, const struct timespec* t)
{ if (__builtin_expect(c && !*c, 0)) pt_made(PT_COND, PT_RA); return __real_pthread_cond_timedwait(c, m, t); }
int __wrap_pthread_cond_signal(pthread_cond_t* c)
{ if (__builtin_expect(c && !*c, 0)) pt_made(PT_COND, PT_RA); return __real_pthread_cond_signal(c); }
int __wrap_pthread_cond_broadcast(pthread_cond_t* c)
{ if (__builtin_expect(c && !*c, 0)) pt_made(PT_COND, PT_RA); return __real_pthread_cond_broadcast(c); }
int __wrap_pthread_rwlock_init(pthread_rwlock_t* l, const pthread_rwlockattr_t* a)
{ int r = __real_pthread_rwlock_init(l, a); if (!r) pt_made(PT_RWLOCK, PT_RA); return r; }
int __wrap_pthread_rwlock_destroy(pthread_rwlock_t* l)
{ const bool live = l && *l; int r = __real_pthread_rwlock_destroy(l); if (!r && live) pt_gone(PT_RWLOCK); return r; }
int __wrap_pthread_rwlock_rdlock(pthread_rwlock_t* l)
{ if (__builtin_expect(l && !*l, 0)) pt_made(PT_RWLOCK, PT_RA); return __real_pthread_rwlock_rdlock(l); }
int __wrap_pthread_rwlock_wrlock(pthread_rwlock_t* l)
{ if (__builtin_expect(l && !*l, 0)) pt_made(PT_RWLOCK, PT_RA); return __real_pthread_rwlock_wrlock(l); }
int __wrap_pthread_attr_init(pthread_attr_t* a)
{ int r = __real_pthread_attr_init(a); if (!r) pt_made(PT_ATTR, PT_RA); return r; }
int __wrap_pthread_attr_destroy(pthread_attr_t* a)
{ int r = __real_pthread_attr_destroy(a); if (!r) pt_gone(PT_ATTR); return r; }
int __wrap_pthread_mutexattr_init(pthread_mutexattr_t* a)
{ int r = __real_pthread_mutexattr_init(a); if (!r) pt_made(PT_MATTR, PT_RA); return r; }
int __wrap_pthread_mutexattr_destroy(pthread_mutexattr_t* a)
{ int r = __real_pthread_mutexattr_destroy(a); if (!r) pt_gone(PT_MATTR); return r; }
int __wrap_pthread_condattr_init(pthread_condattr_t* a)
{ int r = __real_pthread_condattr_init(a); if (!r) pt_made(PT_CATTR, PT_RA); return r; }
int __wrap_pthread_condattr_destroy(pthread_condattr_t* a)
{ int r = __real_pthread_condattr_destroy(a); if (!r) pt_gone(PT_CATTR); return r; }
int __wrap_pthread_key_create(pthread_key_t* k, void (*d)(void*))
{ int r = __real_pthread_key_create(k, hs_tls_fast_key_hook(d)); if (!r) pt_made(PT_KEY, PT_RA); return r; }   /* HS_TLS_FAST: compiler-rt's own key gets our end-of-thread step first */
int __wrap_pthread_key_delete(pthread_key_t k)
{ int r = __real_pthread_key_delete(k); if (!r) pt_gone(PT_KEY); return r; }
}
static void* pt_report(void*)
{
    for (;;) {
        sleep(10);
        char line[512]; int o = 0;
        o += std::snprintf(line + o, sizeof line - o, "[pthread] live (made-destroyed):");
        for (int k = 0; k < PT_KINDS && o < (int)sizeof line; k++)
            o += std::snprintf(line + o, sizeof line - o, " %s %llu-%llu", kPtName[k],
                               (unsigned long long)g_pt_made[k], (unsigned long long)g_pt_gone[k]);
        std::fprintf(stderr, "%s\n", line);
        /* the 12 busiest creators */
        static int idx[kPtSites]; int ns = 0;
        for (int i = 0; i < kPtSites; i++) if (g_pt_site[i].ra) idx[ns++] = i;
        const int nt = ns < 12 ? ns : 12;
        std::partial_sort(idx, idx + nt, idx + ns, [](int x, int y) { return g_pt_site[x].n > g_pt_site[y].n; });
        const int* top = idx;
        for (int j = 0; j < nt; j++) {
            const PtSite& st = g_pt_site[top[j]];
            const uintptr_t ra = st.ra & ~((uintptr_t)0xF << 60);
            std::fprintf(stderr, "[pthread]   %-9s %8llu made at anchor%+lld\n", kPtName[st.kind],
                         (unsigned long long)st.n, (long long)(ra - (uintptr_t)&g_pt_anchor));
        }
    }
    return nullptr;
}
/* ---------------------------------------------------------------------------
 * The log off the game threads (flights 45-46; HS_LOG_DIRECT=1 in hs-env.txt: the old
 * direct writes). stdout and stderr went straight to hs-log-<n>.txt on the USB
 * drive, stderr unbuffered: every line a write to exFAT on USB, made by the
 * thread that printed it. Flight 43: every 5 s, the second the per-module job
 * report (13 lines, printed by an SPU worker between jobs) and the usleep
 * table (printed by guest threads) came out, the frame rate fell ~17.5 -> ~11.6
 * and the PPU's mean job wait doubled -- a game thread stuck in USB writes.
 * ps3_log_drain (called by the runtime's fault handler, runtime/ppu/
 * ppu_loader.cpp) writes out what is still buffered when it crashes.
 * -------------------------------------------------------------------------*/
/* Flight 45's pipe never came up: dup2 onto the log's descriptors fails on the
 * console, and its libc has no funopen. Flight 46 does what the PC build does
 * (runtime/platform/ps3_stdio.c): stdout and stderr fully buffered (256 KiB
 * each), so a print is a copy into memory, and log_flusher, a thread of its
 * own, writes them out every 100 ms. A game thread waits on the drive only if
 * it prints during one of those writes. */
static char g_obuf[256 << 10], g_ebuf[256 << 10];
static volatile int g_log_on;
static void* log_flusher(void*)
{
    for (;;) {
        usleep(100000);
        std::fflush(stdout);
        std::fflush(stderr);
    }
    return nullptr;
}
/* A fatal fault: write out what is buffered, unless another thread is inside
 * stdio right now (then waiting could hang the dying process). */
extern "C" void ps3_log_drain(void)
{
    if (!g_log_on) return;
    FILE* const f[2] = { stdout, stderr };
    for (FILE* x : f)
        if (ftrylockfile(x) == 0) { std::fflush(x); funlockfile(x); }
}
static void log_buffered()
{
    const char* e = std::getenv("HS_LOG_DIRECT");
    if (e && *e == '1') { std::printf("[ps5] log: direct writes (HS_LOG_DIRECT=1)\n"); return; }
    std::fflush(stdout); std::fflush(stderr);
    pthread_t th;
    if (pthread_create(&th, nullptr, log_flusher, nullptr) != 0) {
        std::printf("[ps5] log: flusher thread failed, direct writes\n");
        return;
    }
    pthread_detach(th);
    setvbuf(stdout, g_obuf, _IOFBF, sizeof g_obuf);
    setvbuf(stderr, g_ebuf, _IOFBF, sizeof g_ebuf);
    g_log_on = 1;
    std::printf("[ps5] log: buffered, written every 100 ms by its own thread (HS_LOG_DIRECT=1: direct)\n");
}

extern "C" uint32_t cellGcm_flip_request_count(void);   /* libs/video/cellGcmSys.c */
extern "C" void ppu_report_guest_lrs(void);              /* runtime/ppu/ppu_loader.cpp */
extern "C" void sys_event_queue_dump(void);             /* runtime/syscalls/sys_event.c */
extern "C" void spu_taskset_dump(void);                 /* runtime/spu/spu_workload.c */
extern "C" void spu_ctx_census(void);                   /* runtime/spu/spu_coherency.c */
#include "../runtime/platform/freeze_watch.h"
/* HS_FREEZE_DUMP=ea:len[,ea:len...] (hex): guest memory to hex-dump with the freeze
 * report. The Havok job queue, its semaphores and main's job node sat at the same
 * addresses in flights 69-71, so the state the deadlock is made of can be read. */
extern "C" uint8_t* vm_base;
extern "C" void hs_trap_freeze(void);   /* port/ext/hs_trap.cpp: how deep each host stack got, the last frees */
static void freeze_mem_dump(void)
{
    hs_trap_freeze();
    const char* e = std::getenv("HS_FREEZE_DUMP");
    if (!e || !vm_base) return;
    while (*e) {
        char* end = nullptr;
        unsigned long ea = std::strtoul(e, &end, 16);
        if (!end || *end != ':') break;
        unsigned long len = std::strtoul(end + 1, &end, 16);
        ea &= ~0xFul;
        if (ea >= 0x10000ul && ea + len < 0x30000000ul && len <= 0x1000ul)
            for (unsigned long a = ea; a < ea + len; a += 32) {
                const uint8_t* q = vm_base + a;
                ps3_rep("[fmem] %08lX:", a);
                for (int k = 0; k < 32; k += 4) ps3_rep(" %02X%02X%02X%02X", q[k], q[k + 1], q[k + 2], q[k + 3]);
                ps3_rep("\n");
            }
        if (!end || *end != ',') break;
        e = end + 1;
    }
}
/* The watch itself is the SDK's (runtime/platform/freeze_watch.c) since flight 216, whose freeze silenced the one that stood here: it
 * printed through stderr, and a stuck thread held that lock. The new one writes hs-freeze-<n>.txt with plain writes at a priority
 * above the game's (HS_FREEZE_PRIO, 256 highest .. 767 lowest, default 400) and says where every named thread is. */
/* Crash report (flight 68): flight 66 and 67 both "froze" in a 1-1 fight with the log
 * simply ending -- [fps] lines still coming a second before, and the 10 s freeze
 * watch never firing, so the process most likely died. A fault now prints the signal,
 * the faulting address and host rip (resolve against the map: rip - crash_handler's
 * printed address + its link address), the frame-pointer chain and the raw stack,
 * then every guest thread's lr/stack, flushes, and re-raises. HS_CRASH_REPORT=0: off. */
static void crash_handler(int sig, siginfo_t* si, void* ucv)
{
    static volatile int s_in = 0;
    if (__atomic_exchange_n(&s_in, 1, __ATOMIC_SEQ_CST)) { for (;;) sleep(1); }   /* one report */
    const ucontext_t* uc = (const ucontext_t*)ucv;
    const uintptr_t rip = (uintptr_t)uc->uc_mcontext.mc_rip, rsp = (uintptr_t)uc->uc_mcontext.mc_rsp,
                    rbp = (uintptr_t)uc->uc_mcontext.mc_rbp;
    std::printf("[crash] signal %d code %d, fault address %p, rip %p, rsp %p, rbp %p; crash_handler at %p, thread %p\n",
                sig, si ? si->si_code : 0, si ? si->si_addr : nullptr, (void*)rip, (void*)rsp, (void*)rbp,
                (void*)&crash_handler, (void*)pthread_self());
    std::fflush(stdout);
    uintptr_t fp = rbp;
    for (int i = 0; i < 24 && fp && !(fp & 7) && fp >= rsp && fp < rsp + (64u << 20); i++) {
        const uintptr_t* f = (const uintptr_t*)fp;
        std::printf("[crash]   frame %2d return %p\n", i, (void*)f[1]);
        if (f[0] <= fp) break;
        fp = f[0];
    }
    if (rsp && !(rsp & 7))
        for (int i = 0; i < 64; i += 4) {
            const uintptr_t* q = (const uintptr_t*)rsp + i;
            std::printf("[crash]   stack +%03x: %p %p %p %p\n", i * 8, (void*)q[0], (void*)q[1], (void*)q[2], (void*)q[3]);
        }
    std::fflush(stdout);
    std::printf("[crash] guest threads:\n");
    std::fflush(stdout);
    ppu_report_guest_lrs();
    std::fflush(stdout); std::fflush(stderr);
    sleep(1);
    signal(sig, SIG_DFL);
    raise(sig);
}
static void crash_report_install(void)
{
    const char* e = std::getenv("HS_CRASH_REPORT");
    if (e && *e == '0') { std::printf("[ps5] HS_CRASH_REPORT off\n"); return; }
    struct sigaction sa;
    std::memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = crash_handler;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    const int sigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };
    int ok = 0;
    for (int s : sigs) ok += sigaction(s, &sa, nullptr) == 0;
    std::printf("[ps5] HS_CRASH_REPORT on: %d of 5 fault signals -> [crash] report (crash_handler at %p)\n", ok, (void*)&crash_handler);
}
static void* tls_report(void*)
{
    struct Row { uintptr_t key; unsigned long long m, o; };
    static Row prev[kTlsCpus * kTlsSlots]; static int nprev;
    for (;;) {
        sleep(5);
        static Row cur[kTlsCpus * kTlsSlots]; int ncur = 0;
        for (int c = 0; c < kTlsCpus; c++)
            for (int i = 0; i < kTlsSlots; i++) {
                const TlsSlot& s = g_tls_tab[c][i];
                if (!s.key) continue;
                int j = 0;
                while (j < ncur && cur[j].key != s.key) j++;
                if (j == ncur) cur[ncur++] = Row{ s.key, 0, 0 };
                cur[j].m += s.n_main; cur[j].o += s.n_other;
            }
        /* this window = cumulative now - cumulative at the last report */
        Row win[kTlsCpus * kTlsSlots]; int nwin = 0;
        unsigned long long tm = 0, to = 0;
        for (int j = 0; j < ncur; j++) {
            Row r = cur[j];
            for (int k = 0; k < nprev; k++) if (prev[k].key == r.key) { r.m -= prev[k].m; r.o -= prev[k].o; break; }
            tm += r.m; to += r.o;
            if (r.m + r.o) win[nwin++] = r;
        }
        std::sort(win, win + nwin, [](const Row& a, const Row& b) { return a.m + a.o > b.m + b.o; });
        std::printf("[tls] per 5 s: %llu calls on ppu main, %llu on other threads; cpus seen 0x%x; anchor %p\n",
                    tm, to, g_tls_cpu_seen, (void*)&g_tls_anchor);
        for (int j = 0; j < nwin && j < 20; j++)
            std::printf("[tls]   %+lld  main %llu  other %llu\n",
                        (long long)(win[j].key - (uintptr_t)&g_tls_anchor), win[j].m, win[j].o);
        std::memcpy(prev, cur, sizeof(Row) * (size_t)ncur); nprev = ncur;
    }
    return nullptr;
}

/* timegm: declared by the SDK's <time.h>, exported by no module a title loads
 * (cellRtc uses it). UTC broken-down time -> seconds since 1970, normalising
 * the month as timegm does; days from the civil date (H. Hinnant's algorithm). */
extern "C" time_t timegm(struct tm* t)
{
    long long y = (long long)t->tm_year + 1900;
    long long m = t->tm_mon;
    y += m / 12; m %= 12;
    if (m < 0) { m += 12; y -= 1; }
    m += 1;                                     /* 1..12 */
    y -= m <= 2;
    const long long era = (y >= 0 ? y : y - 399) / 400;
    const long long yoe = y - era * 400;
    const long long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + t->tm_mday - 1;
    const long long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const long long days = era * 146097 + doe - 719468;
    return (time_t)(days * 86400 + (long long)t->tm_hour * 3600 + (long long)t->tm_min * 60 + t->tm_sec);
}

namespace {

const char* const kDisc = "/app0/games/Heavenly Sword BCUS98132";
const char* const kElf = "/app0/hs-eboot.elf";

bool g_motion = true;

uint8_t axis_u8(float v)   /* -1..1 -> 0..255, 128 at rest */
{
    float x = v * 127.5f + 128.0f;
    if (x < 0.0f) x = 0.0f;
    if (x > 255.0f) x = 255.0f;
    return (uint8_t)x;
}
uint8_t trig_u8(float v) { float x = v * 255.0f; return (uint8_t)(x < 0 ? 0 : x > 255 ? 255 : x); }
uint16_t ten_bit(float v) { return (uint16_t)(v < 0.0f ? 0 : v > 1023.0f ? 1023 : (int)(v + 0.5f)); }

/* HS_PADLOG=1 (lab builds): what the PS5 itself says about its menu, from a thread of its own, so a slow answer cannot hold the pad up. Asked four
 * times a second for the first 3 minutes, then once a second; a line at the start, at the first frame, on every change and every 5 s for 3 minutes.
 * The layout is from public homebrew headers, NOT checked here: a 32-bit count of waiting events, then one byte each for "a system screen lies
 * over the title", "the title runs in the background", ...; so the raw bytes are printed too. Events: a 32-bit kind (0x10000000 = resumed), then data. */
volatile int g_sys_over = -1;      /* the last answer: 0 = no system screen over the title and the title not in the background, 1 = one of them, -1 = not known */
void* system_status_log(void*)
{
    alignas(16) static unsigned char st[4096], ev[16384]; unsigned char was[32] = {}; int was_r = 0, was_m = -1, first = 1, frame0 = 0, evs = 0, ev_err = 0, lines = 0;
    const unsigned long long b0 = ps3_qpc_us(); unsigned long long said = 0;
    /* Said before the first call, so a call that brings the program down leaves its name as the last word. By name: does the console know the two calls
     * under their names, and are they the ones the loader filled in? */
    void* const a = (void*)(uintptr_t)&sceSystemServiceGetStatus; void* const c = (void*)(uintptr_t)&sceSystemServiceReceiveEvent;
    void* const na = dlsym(RTLD_DEFAULT, "sceSystemServiceGetStatus"); void* const nc = dlsym(RTLD_DEFAULT, "sceSystemServiceReceiveEvent");
    std::printf("[sysstat] status call %p (by name %p), event call %p (by name %p); first call now\n", a, na, c, nc); std::fflush(stdout);
    for (;;) {
        const unsigned long long t = ps3_qpc_us(), fl = cellGcm_flips_completed();
        std::memset(st, 0, sizeof st);
        const int r = sceSystemServiceGetStatus(st); const unsigned long long took = ps3_qpc_us() - t; const int m = g_pad_marked;
        const char* why = first ? "at the start" : !frame0 && fl ? "at the first frame" : (r != was_r || std::memcmp(st, was, sizeof was)) ? "CHANGED" : m != was_m ? "the pad's mark changed" :
                          t - said >= 5000000 && t - b0 < 180000000 ? "unchanged" : nullptr;
        g_sys_over = r == 0 ? (st[4] || st[5]) : -1;
        if (fl) frame0 = 1;
        if (why && lines < 4000) {
            lines++; said = t; int32_t n; std::memcpy(&n, st, 4);
            std::printf("[sysstat] %s: answer 0x%08x, %d events waiting, over the title %u, in the background %u, raw", why, (unsigned)r, n, st[4], st[5]);
            for (int i = 0; i < 16; i++) std::printf(" %02x", st[i]);
            std::printf(", pad mark %d, took %llu us | %.3f s flip %llu\n", m, took, t / 1e6, fl);
        }
        first = 0; was_r = r; was_m = m; std::memcpy(was, st, sizeof was);
        for (int k = 0; sceSystemServiceReceiveEvent && k < 8; k++) {
            std::memset(ev, 0, 64);
            const int e = sceSystemServiceReceiveEvent(ev);
            if (e != 0) { if (e != ev_err) { ev_err = e; std::printf("[sysstat] event call answers 0x%08x (no event, or an error)\n", (unsigned)e); } break; }
            if (evs++ < 1000) {
                uint32_t kind; std::memcpy(&kind, ev, 4);
                std::printf("[sysstat] EVENT 0x%08x%s, raw", kind, kind == 0x10000000u ? " (resumed)" : "");
                for (int i = 4; i < 20; i++) std::printf(" %02x", ev[i]);
                const unsigned long long te = ps3_qpc_us(); std::printf(" | %.3f s flip %llu\n", te / 1e6, (unsigned long long)cellGcm_flips_completed());
            }
        }
        usleep(t - b0 < 180000000 ? 250000 : 1000000);
    }
}

void poll_pad(int port, ps3recomp_host_pad* out)
{
    struct pad p;
    std::memset(&p, 0, sizeof p);
    if (port == 0) pad_poll(&p);
    else if (!pad_player(port, &p)) { out->connected = 0; return; }
    if (port != 0 && (uint32_t)port >= pad_players()) { out->connected = 0; return; }
    out->connected = 1;
    if (port == 0) {        /* the newest reading decides; no reading: as before */
        const struct pad_reading* r = nullptr; const int n = pad_readings(&r);
        if (n > 0) g_pad_marked = (r[n - 1].buttons & PAD_INTERCEPTED) ? 1 : 0;
        out->intercepted = g_pad_marked == 1;
        /* lab builds: a line under the counter, only while presses of X are being lost at the start-up notice (hs_pad_lost_press.h). The notice comes up at about flip 300 */
        static const bool s_note = [] { const char* e = std::getenv("HS_PADLOG"); return e && *e == '1'; }();
        if (s_note) {
            static pad_lost_press s_lp; const int waits = !g_padlog_notice_taken && cellGcm_flips_completed() > 300, was = g_rsx_overlay_padnote; int show = waits ? was : 0;
            for (int i = 0; i < n; i++) show = pad_lost_press_step(&s_lp, (r[i].buttons & PAD_INTERCEPTED) != 0, (r[i].buttons & PAD_CROSS) != 0, waits);
            if (show != was) { g_rsx_overlay_padnote = show; std::printf("[padlog] 1 the line \"X LOST: PRESS PS\" goes %s | %.3f s flip %llu\n", show ? "on: two presses of X lost" : "off", ps3_qpc_us() / 1e6, cellGcm_flips_completed()); }
        }
    }
    /* HS_PAD_FRESH=1 (off by default, never flown; needs HS_PADLOG=1 for the status): the stuck start-up notice. Flight 265's first start: the PS5 marked
     * every reading as its own menu's for 16.5 s while it said that no menu was open; another controller was then taken at once (the first one's battery had died). Whether a fresh open helps is NOT known. Only while the
     * notice waits for its first button (never in play), the mark standing for more than 3 s and the PS5 saying "no screen over the title, not in the
     * background", close the pad and open it again for the same user. At most three times, 5 s apart. The log says whether the mark went. */
    if (port == 0) {
        static const bool s_fresh = [] { const char* e = std::getenv("HS_PAD_FRESH"); return e && *e == '1'; }();
        if (s_fresh && pad_console_fresh && !g_padlog_notice_taken) {
            static unsigned long long s_since, s_did; static int s_tries, s_seen; const unsigned long long t = ps3_qpc_us();
            if (g_pad_marked != 1) {
                if (s_did && !s_seen) { s_seen = 1; std::printf("[pad] opened afresh: the mark went %llu ms later | %.3f s\n", (t - s_did) / 1000, t / 1e6); }
                s_since = 0;
            } else {
                if (!s_since) s_since = t;
                if (cellGcm_flips_completed() > 300 && g_sys_over == 0 && t - s_since > 3000000 && (!s_did || t - s_did > 5000000) && s_tries < 3) {
                    s_tries++; s_did = t; s_seen = 0;
                    std::printf("[pad] marked for %llu ms with no screen over the title: closed and opened again, try %d of 3 | %.3f s flip %llu\n", (t - s_since) / 1000, s_tries, t / 1e6, (unsigned long long)cellGcm_flips_completed());
                    std::printf("[pad] opened afresh: answer %d\n", pad_console_fresh());
                }
            }
        }
    }
    /* HS_PAD_REOPEN=1 (off by default, never flown): a controller that gives no readings is reported to the game as not connected, as a PS3 does (the game then
     * shows its own message), and the pad is opened again for the same user. Without it port 0 stays "connected, nothing pressed". */
    if (port == 0) {
        static const bool s_reopen = [] { const char* e = std::getenv("HS_PAD_REOPEN"); return e && *e == '1'; }();
        if (s_reopen && pad_console_lost) {
            const int lost = pad_console_lost(); static int s_lost; static int s_n;
            if (lost != s_lost && s_n < 400) { s_n++; std::printf("[pad] the controller is %s | %.3f s flip %llu\n", lost ? "GONE: reported as not connected, opened again once a second" : "back", ps3_qpc_us() / 1e6, cellGcm_flips_completed()); }
            s_lost = lost;
            if (lost) out->connected = 0;      /* the rest goes on: the log and the picture combination look at the same poll */
        }
    }
    const uint32_t h = p.held;
    uint16_t b = 0;
    if (h & PAD_UP) b |= PS3RECOMP_PAD_UP;
    if (h & PAD_DOWN) b |= PS3RECOMP_PAD_DOWN;
    if (h & PAD_LEFT) b |= PS3RECOMP_PAD_LEFT;
    if (h & PAD_RIGHT) b |= PS3RECOMP_PAD_RIGHT;
    if (h & PAD_CROSS) b |= PS3RECOMP_PAD_CROSS;
    if (h & PAD_CIRCLE) b |= PS3RECOMP_PAD_CIRCLE;
    if (h & PAD_SQUARE) b |= PS3RECOMP_PAD_SQUARE;
    if (h & PAD_TRIANGLE) b |= PS3RECOMP_PAD_TRIANGLE;
    if (h & PAD_L1) b |= PS3RECOMP_PAD_L1;
    if (h & PAD_R1) b |= PS3RECOMP_PAD_R1;
    if (h & PAD_L3) b |= PS3RECOMP_PAD_L3;
    if (h & PAD_R3) b |= PS3RECOMP_PAD_R3;
    if (h & PAD_OPTIONS) b |= PS3RECOMP_PAD_START;
    if (h & PAD_TOUCH_PAD) b |= PS3RECOMP_PAD_SELECT;
    if (p.l2 > 0.12f) b |= PS3RECOMP_PAD_L2;
    if (p.r2 > 0.12f) b |= PS3RECOMP_PAD_R2;
    out->buttons = b;
    /* HS_PADLOG=1 (lab builds, cheap: a line only on a change). [padlog] 1 = the console, 2 = what the game is given (cellPad.c), 3 = what main makes
     * of it (hs_hooks.cpp); all with the same clock and flip number. Also said here: a button that went down and up between two polls (only the
     * newest reading of a poll reaches the game), the shell taking the pad away, and a gap of more than 100 ms between polls. */
    if (port == 0) {
        static const bool s_log = [] { const char* e = std::getenv("HS_PADLOG"); return e && *e == '1'; }();
        if (s_log) {
            static uint32_t s_was, s_shell; static int s_lines; static unsigned long long s_t, s_b0;
            const unsigned long long t = ps3_qpc_us(), fl = cellGcm_flips_completed();
            const struct pad_reading* r = nullptr; const int n = pad_readings(&r); uint32_t any = 0, shell = 0;
            for (int i = 0; i < n; i++) { if (r[i].buttons & PAD_INTERCEPTED) shell = 1; else any |= r[i].buttons; }
            if (n == 0) shell = s_shell;
            /* flight 263: every reading of the first 27 s carried the shell's mark, and what was pressed under it was not said. Never given to the game */
            { static uint32_t s_u; static int s_un;
              for (int i = 0; i < n; i++) { const uint32_t u = (r[i].buttons & PAD_INTERCEPTED) ? r[i].buttons & ~(uint32_t)PAD_INTERCEPTED : 0;
                  if (u != s_u && s_un < 2000) { s_un++; std::printf("[padlog] 1 console: pressed WHILE THE SHELL HAS THE PAD (not given to the game) %08x -> %08x | %.3f s flip %llu\n", s_u, u, t / 1e6, fl); }
                  s_u = u; } }
            const uint32_t lost = any & ~(h | s_was);
            if ((h != s_was || lost || shell != s_shell || (s_t && t - s_t > 100000)) && s_lines < 20000 && (!s_b0 || t - s_b0 < 3600000000ull)) {
                s_lines++;
                std::printf("[padlog] 1 console: held %08x -> %08x, to the game %04x%s | %d readings, %llu ms since the last poll", s_was, h, (unsigned)b, shell ? ", THE SHELL HAS THE PAD" : "", n, s_t ? (t - s_t) / 1000 : 0);
                if (lost) std::printf(", DOWN AND UP BETWEEN POLLS %08x", lost);
                std::printf(" | %.3f s flip %llu\n", t / 1e6, fl);
            }
            s_was = h; s_shell = shell; s_t = t;
            int user = -9, handle = -9, last = 0; unsigned fails = 0;
            if (pad_console_state) pad_console_state(&user, &handle, &last, &fails);
            /* the reading's undecoded bytes, marked readings too: at the first look and on a change, at most every 5 s */
            { static unsigned char was[32], now[32]; static int got, lines2; static unsigned long long at; if (pad_console_raw && (!got || t - at > 5000000) && pad_console_raw(now) && (!got || std::memcmp(was, now, 32)) && lines2 < 400) {
                got = 1; at = t; lines2++; std::memcpy(was, now, 32); std::printf("[padlog] 0 raw behind the clock:"); for (int i = 0; i < 32; i++) std::printf(" %02x", now[i]); std::printf(" | %.3f s\n", t / 1e6); } }
            /* the console's own words about the controller (how it is connected, what it is): with the first reading, when one connects or goes, once a minute */
            if (pad_console_info && pad_console_device) { static long long cnt = -1, con = -1; static unsigned long long at; long long v[10]; unsigned char d[32];
                if (pad_console_info(0, v) && v[1] >= 0 && v[6] > 0 && (v[3] != cnt || v[2] != con || t - at > 60000000)) {
                    cnt = v[3]; con = v[2]; at = t; const int rc = pad_console_device(0, d); const unsigned long long took = ps3_qpc_us() - t;
                    std::printf("[padlog] 0 device, controller 1, handle %lld, connected %lld times: answer %d in %llu us, raw", v[1], v[3], rc, took); for (int i = 0; i < 32; i++) std::printf(" %02x", d[i]); std::printf(" | %.3f s\n", t / 1e6); } }
            /* at the start-up notice: X on another player's controller (the game reads the first only), and whose press it was that the game took */
            if (pad_console_info) { static int said_x[4], said_taken; long long v[10];
                if (!g_padlog_notice_taken) for (int k = 1; k < 4; k++) { struct pad q; if (pad_player(k, &q) && (q.held & PAD_CROSS) && !said_x[k] && pad_console_info(k, v)) { said_x[k] = 1;
                    std::printf("[padlog] 0 X on controller %d (user %lld, handle %lld): the game reads controller 1 only, so this one cannot answer the notice | %.3f s\n", k + 1, v[0], v[1], t / 1e6); } }
                else if (!said_taken && pad_console_info(0, v)) { said_taken = 1;
                    std::printf("[padlog] 4b answered by controller 1: user %lld, handle %lld, connected %lld times, mark %d | %.3f s\n", v[0], v[1], v[3], (int)g_pad_marked, t / 1e6); } }
            /* what the console says about each controller: once when it is opened, once with its first reading, and on any change; any time of the run */
            if (pad_console_info) for (int k = 0; k < 4; k++) {
                static long long s_i[4][10]; static int s_have[4], s_ni; long long v[10];
                if (!pad_console_info(k, v) || (!s_have[k] && v[1] < 0)) continue;
                if (s_have[k] && v[0] == s_i[k][0] && v[1] == s_i[k][1] && v[2] == s_i[k][2] && v[3] == s_i[k][3] && v[7] == s_i[k][7] && v[8] == s_i[k][8]) continue;
                if (s_ni < 400) { s_ni++;
                    std::printf("[padlog] 0 controller %d: user %lld, handle %lld, %s, connected %lld times, first reading at %.3f s, newest %.3f s of its clock, %lld readings, opened %lld times",
                                k + 1, v[0], v[1], v[2] < 0 ? "no reading yet" : v[2] ? "connected" : "NOT CONNECTED", v[3], v[4] / 1e6, v[5] / 1e6, v[6], v[7]);
                    if (v[8] != s_i[k][8] && v[8]) std::printf(", ITS CLOCK JUMPED by %.3f s", v[9] / 1e6);
                    std::printf(" | %.3f s flip %llu\n", t / 1e6, fl); }
                s_have[k] = 1; std::memcpy(s_i[k], v, sizeof v);
            }
            /* readings stop or fail: said once when it starts and once when it ends, at any time of the run */
            static unsigned long long s_got; static int s_dry, s_said;
            if (!s_got) s_got = t;
            if (n > 0) { if (s_dry) { s_dry = 0; std::printf("[padlog] 1 console: READINGS ARE BACK after %llu ms | %.3f s flip %llu\n", (t - s_got) / 1000, t / 1e6, fl); } s_got = t; }
            else if (!s_dry && t - s_got > 500000 && s_said < 200) { s_dry = 1; s_said++;
                std::printf("[padlog] 1 console: NO READINGS for 500 ms: user %d, handle %d, last answer 0x%08x, %u failed reads so far | %.3f s flip %llu\n", user, handle, (unsigned)last, fails, t / 1e6, fl); }
            /* a stuck start (flights 237, 262) changes nothing, so say every 5 s for the first 3 minutes what the console gives us at all */
            static unsigned long long s_bt; static unsigned s_polls, s_reads, s_empty, s_taken, s_off;
            if (!s_b0) s_b0 = s_bt = t;
            s_polls++; s_reads += (unsigned)n; s_empty += n == 0;
            for (int i = 0; i < n; i++) { if (r[i].buttons & PAD_INTERCEPTED) s_taken++; if (!r[i].connected) s_off++; }
            if (t - s_bt >= 5000000 && t - s_b0 < 180000000) {
                std::printf("[padlog] 1 console, 5 s: %u polls, %u readings (%u polls without any), %u with the shell's mark, %u not connected; pads connected %x; user %d, handle %d, last answer 0x%08x, %u failed reads; held %08x | %.3f s flip %llu\n",
                            s_polls, s_reads, s_empty, s_taken, s_off, (unsigned)pad_players(), user, handle, (unsigned)last, fails, h, t / 1e6, fl);
                s_polls = s_reads = s_empty = s_taken = s_off = 0; s_bt = t;
            }
        }
    }
    /* SELECT+L1 (on the DualSense: touch pad click + L1), the PS3 logger's combination: a picture of
     * the next frame into the title's folder, hs-shot-<launch>-<n>.ppm, once per press (the backend
     * logs "[shot] n: path" when it is written; pulled over FTP afterwards). The game sees the buttons too. */
    if (port == 0) {
        static bool s_down; static int s_n;
        const bool down = (h & PAD_TOUCH_PAD) && (h & PAD_L1);
        if (down && !s_down) {
            char path[128]; std::snprintf(path, sizeof path, "/app0/hs-shot-%d-%03d.ppm", g_launch, ++s_n);
            rsx_vulkan_backend_request_shot(path);
            std::printf("[ps5] SELECT+L1: picture %d asked for (%s)\n", s_n, path);
        }
        s_down = down;
    }
    /* L3+R3 (both sticks in): start the profiler's 20 s window, once */
    if (port == 0 && (h & PAD_L3) && (h & PAD_R3)) {
        static bool s_fired; static const bool s_auto = std::getenv("HS_SAMPLE_ARMY") != nullptr;      /* the windows start by themselves then */
        if (!s_fired && !s_auto) {
            s_fired = true;
            ps3_sample_trigger();
            ps3_ft_trigger();
            std::printf("[ps5] L3+R3: sampling profiler started (20 s)\n");
        }
    }
    out->lx = axis_u8(p.left_x);  out->ly = axis_u8(p.left_y);
    out->rx = axis_u8(p.right_x); out->ry = axis_u8(p.right_y);
    out->l2 = trig_u8(p.l2);      out->r2 = trig_u8(p.r2);
    /* SIXAXIS from the console's IMU (G, rad/s), as the Windows DualSense path
     * converts it (RPCS3's DualSense -> SIXAXIS): accel negated * 113 + 512;
     * yaw rate in deg/s negated * 123/90 + 512. HS_PS5_MOTION=0: at rest. */
    out->has_motion = g_motion;
    if (g_motion) {
        /* As before 12-09 (12-15: the 12-09 tilt change broke aiming up in play; reverted):
         * the G word from gyro X again, and no tilt gain / pitch offset code (HS_TILT_GAIN*,
         * HS_TILT_PITCH0 are ignored now). The motion readout below stays. */
        out->sensor[0] = ten_bit(-p.accel_x * 113.0f + 512.0f);
        out->sensor[1] = ten_bit(-p.accel_y * 113.0f + 512.0f);
        out->sensor[2] = ten_bit(-p.accel_z * 113.0f + 512.0f);
        out->sensor[3] = ten_bit(-(p.gyro_x * 57.29578f) * (123.0f / 90.0f) + 512.0f);
    }
    /* HS_PS5_MOTION_LOG=1: four times a second, the console's IMU floats and
     * the four SIXAXIS words we hand the game, to compare with the real
     * DualShock 3 (level 520/399/519/512, full left 396/499/519, full right
     * 622/515/527, forward 520/458/411, back 512/476/619). Also how many
     * polls a second ask for the pad. */
    if (port == 0) {
        static int lg = -1; static double lt = 0; static int polls = 0;
        if (lg < 0) { const char* e = std::getenv("HS_PS5_MOTION_LOG"); lg = e && *e == '1'; }
        polls++;
        if (lg) {
            struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
            const double t = ts.tv_sec + ts.tv_nsec * 1e-9;
            if (t - lt >= 0.25) {
                std::printf("[ps5 motion] t=%.2f accel %+.3f %+.3f %+.3f gyro %+.3f %+.3f %+.3f -> words %u %u %u %u (polls %.0f/s)\n",
                            t, p.accel_x, p.accel_y, p.accel_z, p.gyro_x, p.gyro_y, p.gyro_z,
                            out->sensor[0], out->sensor[1], out->sensor[2], out->sensor[3],
                            lt > 0 ? polls / (t - lt) : 0.0);
                lt = t; polls = 0;
            }
        }
    }
}

void fill_audio(int16_t* frames, int count, void*)
{
    ps3recomp_host_audio_pull(frames, count);
}

/* The console's sleep and yield granularity, measured: what a guest usleep(30)
 * really costs here. */
double probe_us(int kind, long arg, int reps)
{
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    for (int i = 0; i < reps; i++) {
        if (kind == 0) usleep((useconds_t)arg);
        else sched_yield();
    }
    clock_gettime(CLOCK_MONOTONIC, &b);
    return ((b.tv_sec - a.tv_sec) * 1e9 + (b.tv_nsec - a.tv_nsec)) / 1e3 / reps;
}
void sleep_probe()
{
    /* (no clock_getres: only calls already proven on the console here) */
    std::printf("[ps5] timer: usleep(30) %.1f us, usleep(200) %.1f us, "
                "usleep(1000) %.1f us, sched_yield %.2f us\n",
                probe_us(0, 30, 20), probe_us(0, 200, 10), probe_us(0, 1000, 5), probe_us(1, 0, 1000));
}

/* What the console's primitives cost, once at start (flight 15): the clock,
 * thread-local access, an uncontended lock, a wake with nobody waiting, and a
 * thread-to-thread wake round trip -- the things the runtime does per job. */
static thread_local volatile int t_bench_tls;
static pthread_mutex_t s_bm = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_bc = PTHREAD_COND_INITIALIZER;
static volatile int s_bturn, s_bstop;
static void* bench_partner(void*)
{
    pthread_mutex_lock(&s_bm);
    while (!s_bstop) {
        while (s_bturn != 1 && !s_bstop) pthread_cond_wait(&s_bc, &s_bm);
        if (s_bstop) break;
        s_bturn = 0;
        pthread_cond_broadcast(&s_bc);
    }
    pthread_mutex_unlock(&s_bm);
    return nullptr;
}
static double now_ns()
{
    timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e9 + t.tv_nsec;
}
/* ---------------------------------------------------------------------------
 * The core topology (flight 21): which of the title's CPUs share a physical
 * core (SMT siblings) and how far apart they are (one L3 cluster or two).
 *   smt: a thread on CPU 0 runs 8 independent chains of 256-bit FMAs (the FP
 *        units' whole width) alone, then with the same load on CPU j; its rate
 *        with company / alone -- ~0.5 when j shares its core, ~1.0 otherwise.
 *   ns : a cache line bounced between CPU 0 and CPU j, per round trip.
 * -------------------------------------------------------------------------*/
struct TopoArg { int cpu; volatile int* go; double ns; int pinned; };
__attribute__((target("avx2,fma"))) static double fma_burn(long iters)
{
    __m256d a0 = _mm256_set1_pd(1.0), a1 = a0, a2 = a0, a3 = a0, a4 = a0, a5 = a0, a6 = a0, a7 = a0;
    const __m256d m = _mm256_set1_pd(0.999999), c = _mm256_set1_pd(1e-9);
    const double t0 = now_ns();
    for (long i = 0; i < iters; i++) {
        a0 = _mm256_fmadd_pd(a0, m, c); a1 = _mm256_fmadd_pd(a1, m, c);
        a2 = _mm256_fmadd_pd(a2, m, c); a3 = _mm256_fmadd_pd(a3, m, c);
        a4 = _mm256_fmadd_pd(a4, m, c); a5 = _mm256_fmadd_pd(a5, m, c);
        a6 = _mm256_fmadd_pd(a6, m, c); a7 = _mm256_fmadd_pd(a7, m, c);
    }
    const double t = now_ns() - t0;
    __m256d s = _mm256_add_pd(_mm256_add_pd(_mm256_add_pd(a0, a1), _mm256_add_pd(a2, a3)),
                              _mm256_add_pd(_mm256_add_pd(a4, a5), _mm256_add_pd(a6, a7)));
    volatile double sink = _mm256_cvtsd_f64(s); (void)sink;
    return t;
}
static void* topo_burn(void* p)
{
    TopoArg* a = (TopoArg*)p;
    a->pinned = scePthreadSetaffinity(pthread_self(), 1ull << a->cpu) == 0;
    /* sleep, never spin, while waiting: titles run SCHED_FIFO, and a spinner
     * pinned to the CPU the starter is on never lets it run (flight 21 hung
     * here, with the main thread left pinned to CPU 0) */
    while (!*a->go) usleep(1000);
    a->ns = fma_burn(3000000);
    return nullptr;
}
static double topo_pair(int cpu_a, int cpu_b)   /* thread on cpu_a's time, with cpu_b busy too (-1: alone) */
{
    volatile int go = 0;
    TopoArg A = { cpu_a, &go, 0, 0 }, B = { cpu_b, &go, 0, 0 };
    pthread_t ta, tb; int hb = 0;
    if (pthread_create(&ta, nullptr, topo_burn, &A) != 0) return -1;
    if (cpu_b >= 0 && pthread_create(&tb, nullptr, topo_burn, &B) == 0) hb = 1;
    usleep(20000);
    go = 1;
    pthread_join(ta, nullptr);
    if (hb) pthread_join(tb, nullptr);
    return A.pinned ? A.ns : -1;
}
static volatile int g_pp_line[32] __attribute__((aligned(128)));
static void* topo_pong(void* p)
{
    TopoArg* a = (TopoArg*)p;
    scePthreadSetaffinity(pthread_self(), 1ull << a->cpu);
    for (int i = 0; i < 20000; i++) {
        while (__atomic_load_n(&g_pp_line[0], __ATOMIC_ACQUIRE) != 1) _mm_pause();
        __atomic_store_n(&g_pp_line[0], 2, __ATOMIC_RELEASE);
    }
    return nullptr;
}
static double topo_pingpong(int cpu_a, int cpu_b)
{
    TopoArg B = { cpu_b, nullptr, 0, 0 };
    uint64_t keep = 0;
    scePthreadGetaffinity(pthread_self(), &keep);
    scePthreadSetaffinity(pthread_self(), 1ull << cpu_a);
    g_pp_line[0] = 0;
    pthread_t tb;
    if (pthread_create(&tb, nullptr, topo_pong, &B) != 0) return -1;
    usleep(20000);
    const double t0 = now_ns();
    for (int i = 0; i < 20000; i++) {
        __atomic_store_n(&g_pp_line[0], 1, __ATOMIC_RELEASE);
        while (__atomic_load_n(&g_pp_line[0], __ATOMIC_ACQUIRE) != 2) _mm_pause();
    }
    const double ns = (now_ns() - t0) / 20000;
    pthread_join(tb, nullptr);
    scePthreadSetaffinity(pthread_self(), keep ? keep : 0x1fffull);   /* unpinned again */
    return ns;
}
/* 2026-12-07: the logical CPUs the system keeps (13-15; a title's mask is 0x1fff).
 * One throwaway thread per CPU asks to run there and, if allowed, times the same
 * FMA burn as above. A log line each; nothing else in the title changes. */
static void* cpu_reserve_try(void* p)
{
    TopoArg* a = (TopoArg*)p;
    a->pinned = scePthreadSetaffinity(pthread_self(), 1ull << a->cpu);   /* the return code */
    a->ns = a->pinned == 0 ? fma_burn(3000000) : -1;
    return nullptr;
}
void topo_probe()
{
    uint64_t mask = 0;
    scePthreadGetaffinity(pthread_self(), &mask);
    std::printf("[ps5] topo: main thread affinity mask 0x%llx\n", (unsigned long long)mask);
    const double solo = topo_pair(0, -1);
    std::printf("[ps5] topo: FMA burn alone on cpu 0: %.1f ms\n", solo / 1e6);
    for (int j = 1; j < 13; j++) {
        const double with = topo_pair(0, j);
        const double rt = topo_pingpong(0, j);
        std::printf("[ps5] topo: cpu 0 + cpu %2d: smt %.2f (rate with company / alone), round trip %.0f ns\n",
                    j, with > 0 ? solo / with : -1.0, rt);
    }
    /* the second cluster's view: cpu 8 against its neighbours */
    for (int j : { 9, 10, 12 }) {
        const double rt = topo_pingpong(8, j);
        std::printf("[ps5] topo: cpu 8 + cpu %2d: round trip %.0f ns\n", j, rt);
    }
    for (int j : { 13, 14, 15 }) {
        TopoArg A = { j, nullptr, -1, -1 };
        pthread_t t;
        if (pthread_create(&t, nullptr, cpu_reserve_try, &A) != 0) continue;
        pthread_join(t, nullptr);
        if (A.pinned == 0) std::printf("[ps5] topo: cpu %d (system's): a title thread may run there, FMA burn %.1f ms (cpu 0 alone: %.1f)\n", j, A.ns / 1e6, solo / 1e6);
        else std::printf("[ps5] topo: cpu %d (system's): refused, setaffinity rc 0x%x\n", j, (unsigned)A.pinned);
    }
    scePthreadSetaffinity(pthread_self(), mask ? mask : 0x1fffull);   /* back as it was */
}

/* ---------------------------------------------------------------------------
 * Thread placement (flight 22, HS_PIN). Flight 21's topology: SMT siblings
 * (0,1) (2,3) ... (10,11), 12 alone; two L3 clusters, CPUs 0-7 (4 cores) and
 * 8-12 (2.5 cores); a line bounced inside a cluster takes 53-71 ns, across
 * them ~480 ns. The PPU and the SPU job system share job lists, atomics and
 * the data the jobs read, so they go together in cluster A -- the main PPU
 * thread on core 0, the SPURS workers/kernel on CPUs 1-7 -- and every other
 * named thread (RSX, FMOD's SPU, audio, fios, timers, the other guest
 * threads) in cluster B. Called by the runtime (ps3_thread_place_hook) on
 * each thread as it is named. Unnamed threads inherit their creator's set.
 * -------------------------------------------------------------------------*/
extern "C" void (*ps3_thread_place_hook)(const char* name);
static volatile int g_pin_logged;
static int g_pin_on;
/* Audio threads ahead of the game (flight 52): HS_AUDIO_PRIO=<priority> in
 * hs-env.txt, 0 = off. Every title thread runs SCHED_FIFO at 700, equal, so
 * in the army battle the guest's FMOD mixer (prio 0 on the PS3, the highest
 * there is) waited behind the SPU workers and the main thread: flight 51
 * played 31-50 audio holes per 5 s in the fight ("[audio-rate] ... holes",
 * the guest late filling its port -- the host mixer itself is never short),
 * the sputter heard when the cannonballs land. The FMOD mixer and stream
 * threads, the FMOD SPU mixer and the host mix thread get this priority
 * (Sony: 256 highest .. 767 lowest). They sleep between blocks, so they take
 * a core only for the few hundred microseconds a block needs. */
static int g_audio_prio = 500;
static int is_audio_thread(const char* name)
{
    return !std::strcmp(name, "audio mix") || !std::strncmp(name, "ppu FMOD mixer", 14) ||
           !std::strncmp(name, "ppu FMOD stream", 15) || !std::strncmp(name, "spu FMOD mixer", 14);
}
/* The FMOD SPU mixer on a core of its own (flight 53): HS_AUDIO_CPU=<cpu> in
 * hs-env.txt, -1 = off. Flight 52 raised the audio threads' priority and the
 * battle still had ~50 holes per 5 s: the mixer is short of CPU, not of turns
 * (on the PC it takes ~40% of a 5.7 GHz core in the battle). A thread sharing
 * a PS5 core with a busy sibling gets about half the core (topo probe: SMT
 * rate 0.48). CPU 12 is the last core's only CPU we have (its sibling is the
 * system's), so the mixer there runs alone; at priority 500 it always wins
 * that CPU, and every other thread keeps all 13 (nobody's set narrows). Only
 * the SPU mixer moves: the PPU mixer thread waits for it and must not share
 * its one CPU under FIFO. */
static int g_audio_cpu = 12;
static int g_audio_excl = 0;   /* HS_AUDIO_EXCL, see pin_place */
static pthread_t g_audio_thr[8]; static const char* g_audio_name[8]; static int g_audio_n;
static void* audio_cpu_report(void*)
{
    long long last[8] = {}; 
    for (;;) {
        sleep(5);
        char line[512]; int n = std::snprintf(line, sizeof line, "[audiocpu]");
        const int cnt = __atomic_load_n(&g_audio_n, __ATOMIC_ACQUIRE);
        for (int i = 0; i < cnt && n < 440; i++) {
            clockid_t cid; timespec ts;
            if (pthread_getcpuclockid(g_audio_thr[i], &cid) != 0 || clock_gettime(cid, &ts) != 0) continue;
            const long long ns = ts.tv_sec * 1000000000LL + ts.tv_nsec;
            n += std::snprintf(line + n, sizeof line - n, " %s %.0f ms/s;", g_audio_name[i], (ns - last[i]) / 5e6);
            last[i] = ns;
        }
        std::printf("%s\n", line);
    }
    return nullptr;
}
/* HS_MAIN_EXCL (flight 97): the main thread's physical core (CPUs 0-1) kept for
 * it alone. The main thread is the 30 FPS wall (~36 ms of its own work a frame,
 * flight 96) and a PS5 CPU whose SMT sibling is busy runs at ~0.5x (topo probe):
 * with ~13 busy threads on 13 CPUs (Havok tasks that spin on their semaphore,
 * SPURS workers, RSX, FMOD) its sibling is often busy. The main thread itself is
 * not pinned (its unnamed children would inherit a narrowed set, the flight 22
 * freeze); every other named thread loses CPUs 0-1, so the scheduler keeps it
 * there. 1 = on; 2 = an A/B in one session: on and off in turns of
 * HS_MAIN_EXCL_SECS (default 15) seconds, each switch logged as [mainexcl]
 * on|off, so the FPS of the same fight splits by state. 0 = off (default).
 * Needs HS_AUDIO_EXCL=1 (it rides on that placement path). */
/* HS_MAIN_CORE=<n> (flight 104, default 0): which physical core (CPUs 2n, 2n+1) HS_MAIN_EXCL
 * keeps for the main thread. 4 = CPUs 8-9, in the second L3 cluster (8-12), which then
 * holds only the main thread, the FMOD mixer core (HS_AUDIO_CPU=10) and CPU 12: the
 * main thread's own work stalls on guest-memory loads (f101 profile: the hot spots of
 * 0xF02E4 / 0x7A21DC are the instruction after a load), and in cluster A it shares
 * 4 MB of L3 with the SPURS workers and Havok. The price: main <-> job hand-offs cross
 * clusters (a line bounce ~480 ns vs ~60). */
static int g_main_core = 0, g_main_core_b = 0;   /* HS_MAIN_EXCL=3: A/B of core 0 vs HS_MAIN_CORE */
static int g_main_excl = 0, g_main_excl_secs = 15;
static volatile int g_main_excl_state = 0;
static pthread_mutex_t g_mx_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t g_mx_thr[512]; static uint64_t g_mx_mask[512]; static int g_mx_n;
/* HS_CLUSTER_A=<name prefixes, comma-separated> (flight 106): those threads stay in the
 * main thread's L3 cluster (CPUs 0-7; minus the main core under HS_MAIN_EXCL). Flight 105:
 * the main thread lost 0.6-2.2 FPS when it sat across the clusters from the SPU workers,
 * so the threads it hands work to and polls (the SPURS job workers: func_00CADCC8, 7% of
 * main) should not land on CPUs 8-12 either. HS_CLUSTER_A_AB=1: on/off in alternate
 * HS_MAIN_EXCL_SECS windows, logged as [cluster-a] on|off (needs HS_MAIN_EXCL=2/3 off). */
static char g_ca_names[256]; static int g_ca_ab = 0; static volatile int g_ca_state = 0;
/* HS_RSX_ALONE=<cpu> (fresh-eyes report 12-10, item 5; off by default): the render thread
 * ('rsx frame') gets that CPU to itself (12: its sibling is the system's) and every other
 * named thread but main loses it, so the five job workers keep CPUs 2-9 without the render
 * thread landing on a worker's sibling. HS_RSX_ALONE_AB=1: on and off in turns of
 * HS_MAIN_EXCL_SECS seconds, logged as [rsx-alone] on|off. Rides on HS_AUDIO_EXCL's path. */
static int g_ra_cpu = -1, g_ra_ab = 0; static volatile int g_ra_state = 0;
/* HS_AUDIO_SIDE=1 (off by default): the FMOD mixer's PPU thread and the output's "audio mix" thread run on the SPU mixer's
 * sibling CPU (HS_AUDIO_CPU ^ 1, idle under HS_AUDIO_EXCL) instead of sharing CPUs with the game. HS_AUDIO_SIDE_AB=1: on and
 * off in turns of HS_MAIN_EXCL_SECS seconds, first turn off, logged as [audio-side] on|off. Rides on HS_AUDIO_EXCL's path. */
static int g_as_on = 0, g_as_ab = 0; static volatile int g_as_state = 0;
/* HS_MAIN_LEND=1 (port/ext/hs_hooks.cpp; off by default): while the main thread sits in a long job
 * wait, one job worker (the 'spurs pm' thread that registered last) is moved onto the main thread's
 * core, and back to its own set when the wait ends. The scheduler puts it on the idle sibling; the
 * main thread only spins with pauses there. Needs HS_MAIN_EXCL=1 (a core that is main's alone). */
extern "C" { extern void (*hs_main_lend_fn)(int on); extern uintptr_t hs_main_lend_target; }
static pthread_t g_lend_thr; static uint64_t g_lend_mask; static volatile int g_lend_have = 0;
static uint64_t mx_effective(uint64_t m);
static void main_lend(int on)
{
    /* HS_MAIN_LEND=2: the port names the worker (hs_main_lend_target, a thread the job runtime saw
     * running that lane); it is lent only if it is one of the placed threads, with its own CPU set
     * to go back to. The thread lent is the thread given back. */
    static pthread_t lent_thr; static uint64_t lent_mask; static int lent = 0;   /* 1 the fixed worker, 2 a named one */
    if (pthread_self() != g_tls_main_thread) return;   /* only the main thread's own waits: its core is idle only then */
    if (!on) {
        if (lent == 1) scePthreadSetaffinity(lent_thr, mx_effective(lent_mask));
        else if (lent == 2) {                          /* a named worker: only while it is still registered (alive) */
            pthread_mutex_lock(&g_mx_lock);
            for (int i = 0; i < g_mx_n; i++)
                if (pthread_equal(g_mx_thr[i], lent_thr)) { scePthreadSetaffinity(lent_thr, mx_effective(g_mx_mask[i])); break; }
            pthread_mutex_unlock(&g_mx_lock);
        }
        lent = 0;
        return;
    }
    if (lent) return;
    if (hs_main_lend_target) {
        const pthread_t want = (pthread_t)hs_main_lend_target;
        pthread_mutex_lock(&g_mx_lock);                /* an exiting thread leaves the registry under this lock */
        for (int i = 0; i < g_mx_n; i++)
            if (pthread_equal(g_mx_thr[i], want)) {
                lent_thr = want; lent_mask = g_mx_mask[i]; lent = 2;
                scePthreadSetaffinity(want, 3ull << (2 * g_main_core));
                break;
            }
        pthread_mutex_unlock(&g_mx_lock);
        if (lent) return;
    }
    if (!__atomic_load_n(&g_lend_have, __ATOMIC_ACQUIRE)) return;
    lent_thr = g_lend_thr; lent_mask = g_lend_mask; lent = 1;
    scePthreadSetaffinity(lent_thr, 3ull << (2 * g_main_core));
}
static bool ca_match(const char* name)
{
    if (!g_ca_names[0]) return false;
    for (const char* p = g_ca_names; *p; ) {
        const char* c = std::strchr(p, ',');
        const size_t n = c ? (size_t)(c - p) : std::strlen(p);
        if (n && !std::strncmp(name, p, n)) return true;
        p = c ? c + 1 : p + n;
    }
    return false;
}
static uint64_t mx_effective(uint64_t m)
{
    if ((m >> 61) & 1) { m &= ~(1ull << 61); if (g_as_state) return 1ull << (g_audio_cpu ^ 1); }     /* bit 61: HS_AUDIO_SIDE's two threads */
    if ((m >> 62) & 1) { m &= ~(1ull << 62); if (g_ra_state) return 1ull << g_ra_cpu; }          /* bit 62: the render thread */
    else if (g_ra_state && (m & ~(1ull << 63) & ~(1ull << g_ra_cpu))) m &= ~(1ull << g_ra_cpu);
    if ((m >> 63) & 1) { m &= ~(1ull << 63); if (g_ca_state && (m & 0xFFull)) m &= 0xFFull; }   /* bit 63: a cluster-A thread */
    const uint64_t r = g_main_excl_state ? (m & ~(3ull << (2 * g_main_core))) : m; return r ? r : m;
}
/* a registered thread leaves the registry when it exits (key destructor), so
 * the toggler never names a dead thread */
static pthread_key_t g_mx_key; static pthread_once_t g_mx_once = PTHREAD_ONCE_INIT;
static void mx_unregister(void*)
{
    pthread_mutex_lock(&g_mx_lock);
    const pthread_t me = pthread_self();
    if (g_lend_have && pthread_equal(g_lend_thr, me)) __atomic_store_n(&g_lend_have, 0, __ATOMIC_RELEASE);   /* HS_MAIN_LEND's worker is gone */
    for (int i = 0; i < g_mx_n; i++)
        if (pthread_equal(g_mx_thr[i], me)) { g_mx_n--; g_mx_thr[i] = g_mx_thr[g_mx_n]; g_mx_mask[i] = g_mx_mask[g_mx_n]; break; }
    pthread_mutex_unlock(&g_mx_lock);
}
static void mx_key_make(void) { pthread_key_create(&g_mx_key, mx_unregister); }
static void mx_register(uint64_t m)
{
    pthread_once(&g_mx_once, mx_key_make);
    pthread_setspecific(g_mx_key, (void*)1);
    pthread_mutex_lock(&g_mx_lock);
    const pthread_t me = pthread_self(); int i = 0;
    while (i < g_mx_n && !pthread_equal(g_mx_thr[i], me)) i++;
    if (i == g_mx_n && g_mx_n < 512) g_mx_n++;
    if (i < 512) { g_mx_thr[i] = me; g_mx_mask[i] = m; }
    pthread_mutex_unlock(&g_mx_lock);
}
static void mx_apply_all(void)
{
    pthread_mutex_lock(&g_mx_lock);
    int ok = 0;
    for (int i = 0; i < g_mx_n; i++) if (scePthreadSetaffinity(g_mx_thr[i], mx_effective(g_mx_mask[i])) == 0) ok++;
    pthread_mutex_unlock(&g_mx_lock);
    if (g_as_ab) std::printf("[audio-side] %s (%d of %d threads moved)\n", g_as_state ? "on" : "off", ok, g_mx_n);
    else if (g_ra_ab) std::printf("[rsx-alone] %s (%d of %d threads moved)\n", g_ra_state ? "on" : "off", ok, g_mx_n);
    else if (g_ca_ab) std::printf("[cluster-a] %s (%d of %d threads moved)\n", g_ca_state ? "on" : "off", ok, g_mx_n);
    else if (g_main_core_b) std::printf("[mainexcl] core %d (%d of %d threads moved)\n", g_main_core, ok, g_mx_n);
    else std::printf("[mainexcl] %s (%d of %d threads moved)\n", g_main_excl_state ? "on" : "off", ok, g_mx_n);
}
static void* mx_toggler(void*)
{
    for (;;) {
        sleep((unsigned)g_main_excl_secs);
        if (g_as_ab) g_as_state = !g_as_state;
        else if (g_ra_ab) g_ra_state = !g_ra_state;
        else if (g_ca_ab) g_ca_state = !g_ca_state;
        else if (g_main_core_b) g_main_core = g_main_core ? 0 : g_main_core_b;   /* the main core moves, exclusion stays on */
        else g_main_excl_state = !g_main_excl_state;
        mx_apply_all();
    }
    return nullptr;
}
/* PS3_VA_SUPER_REPORT=<sec> (flight 99): every <sec> seconds, how much of the
 * guest memory and of the eboot's loaded segments the kernel maps with 2 MB
 * superpages (mincore MINCORE_SUPER). The guest code and data are far larger
 * than the 4 KB-page TLB reach, so this says whether TLB misses can be a cost. */
extern "C" void ps3_va_super_report(void);
static int g_super_secs = 0;
/* The eboot image from its ELF header on, walked in 2 MB chunks (a chunk
 * mincore refuses is a hole between segments, or the end). */
extern "C" char __ehdr_start[];
extern "C" uint8_t* vm_base;
static void super_range(const char* what, uintptr_t lo, uintptr_t hi)
{
    static unsigned char vec[512];
    lo &= ~(uintptr_t)4095;
    size_t mapped = 0, res = 0, sup = 0; int fails = 0;
    for (uintptr_t c = lo; c < hi && fails < 64; c += (2u << 20)) {
        const size_t n = (hi - c) < (2u << 20) ? (size_t)((hi - c + 4095) / 4096) : 512;
        if (mincore((void*)c, n * 4096, (char*)vec) != 0) { fails++; continue; }
        fails = 0; mapped += n;
        for (size_t k = 0; k < n; k++) { if (vec[k] & MINCORE_INCORE) res++; if (vec[k] & MINCORE_SUPER) sup++; }
    }
    std::printf("[superpage] %s %p: mapped %zu MB, resident %zu MB, in superpages %zu MB (2MB-aligned %d)\n",
                what, (void*)lo, (mapped * 4096) >> 20, (res * 4096) >> 20, (sup * 4096) >> 20, (int)((lo & ((2u << 20) - 1)) == 0));
}
static void* super_reporter(void*)
{
    for (;;) {
        sleep((unsigned)g_super_secs);
        ps3_va_super_report();
        super_range("eboot", (uintptr_t)__ehdr_start, (uintptr_t)__ehdr_start + (1024u << 20));
        if (vm_base) super_range("guest 0-256MB", (uintptr_t)vm_base, (uintptr_t)vm_base + (256u << 20));
        std::fflush(stdout);
    }
    return nullptr;
}
static void pin_place_1(const char* name)
{
    if (!std::strcmp(name, "ppu main")) g_tls_main_thread = pthread_self();   /* the TLS census */
    hs_tls_fast_named_thread(!std::strcmp(name, "ppu main"));       /* HS_TLS_FAST: this thread's own table */
    if (is_audio_thread(name)) {
        /* a name seen again (the game makes its FMOD mixer group anew per
         * level) replaces the old thread: only the newest is reported */
        const int cnt = __atomic_load_n(&g_audio_n, __ATOMIC_RELAXED);
        int i = 0;
        while (i < cnt && std::strcmp(g_audio_name[i], name)) i++;
        if (i < cnt) g_audio_thr[i] = pthread_self();
        else if (i < 8) { g_audio_thr[i] = pthread_self(); g_audio_name[i] = strdup(name); __atomic_store_n(&g_audio_n, i + 1, __ATOMIC_RELEASE); }
        if (cnt == 0) { pthread_t th; if (pthread_create(&th, nullptr, audio_cpu_report, nullptr) == 0) pthread_detach(th); }
    }
    if (g_audio_cpu >= 0 && !std::strncmp(name, "spu FMOD mixer", 14)) {
        const int rc = scePthreadSetaffinity(pthread_self(), 1ull << g_audio_cpu);
        std::printf("[ps5] '%s' -> cpu %d%s\n", name, g_audio_cpu, rc == 0 ? "" : " FAILED");
    }
    if (g_audio_prio > 0 && is_audio_thread(name)) {
        sched_param sp; std::memset(&sp, 0, sizeof sp);
        sp.sched_priority = g_audio_prio;
        const int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
        std::printf("[ps5] audio thread '%s' -> FIFO priority %d%s (%d)\n", name, g_audio_prio,
                    rc == 0 ? "" : " FAILED", rc);
    }
    /* HS_AUDIO_EXCL=1 (flight 64): the FMOD SPU mixer gets a whole PHYSICAL core.
     * Flight 63's profile: in a 1-1 fight the mixer computes ~8 ms per 5.33 ms
     * block (no lock waits: it is all FMOD's own code), and the CPU it is pinned to
     * shares its core with a busy SMT sibling (CPU 12's sibling is the system's;
     * flight 21's topology: a sibling with company runs at ~0.5x). Here the mixer
     * goes on HS_AUDIO_CPU (pick an even CPU, e.g. 10) and every other named thread
     * is kept off that CPU and its sibling (cpu ^ 1). Unnamed threads inherit their
     * creator's set. The game keeps 11 of its 13 CPUs. */
    if (g_audio_excl && g_audio_cpu >= 0 && g_audio_cpu < 12 && std::strncmp(name, "spu FMOD mixer", 14)) {
        uint64_t m = 0x1FFFull & ~(3ull << (g_audio_cpu & ~1));
        const bool is_main = !std::strcmp(name, "ppu main");
        if (!std::strcmp(name, "wws helper")) {      /* WWSJOB_HELPERS_CPUS=<mask>: the job helpers' CPUs, out of these */
            const char* e = std::getenv("WWSJOB_HELPERS_CPUS"); const uint64_t w = e ? std::strtoull(e, nullptr, 0) & m : 0;
            if (w) m = w;
        }
        if (!is_main && ca_match(name)) m |= 1ull << 63;   /* mx_effective keeps it in cluster A while g_ca_state */
        if (g_ra_cpu >= 0 && !std::strcmp(name, "rsx frame")) m |= 1ull << 62;   /* mx_effective: that CPU alone while g_ra_state */
        if (g_as_on && (!std::strcmp(name, "audio mix") || !std::strncmp(name, "ppu FMOD mixer", 14))) m |= 1ull << 61;
        if ((g_main_excl || g_ca_names[0] || g_ra_cpu >= 0 || g_as_on) && !is_main) mx_register(m);
        if (g_main_excl == 1 && !std::strcmp(name, "spurs pm")) {   /* HS_MAIN_LEND's worker: the newest */
            __atomic_store_n(&g_lend_have, 0, __ATOMIC_RELEASE);
            g_lend_thr = pthread_self(); g_lend_mask = m;
            __atomic_store_n(&g_lend_have, 1, __ATOMIC_RELEASE);
        }
        const int rc = scePthreadSetaffinity(pthread_self(), !is_main ? mx_effective(m) : m);
        if (__atomic_add_fetch(&g_pin_logged, 1, __ATOMIC_RELAXED) <= 64)
            std::printf("[ps5] audio-excl '%s' -> 0x%llx%s\n", name, (unsigned long long)m, rc == 0 ? "" : " FAILED");
        return;
    }
    if (!g_pin_on) return;
    uint64_t mask;
    /* HS_PIN=2 (flight 44): keep core 0 (CPUs 0-1) for the main thread
     * WITHOUT pinning it. Every named thread but "ppu main" gets CPUs 2-12
     * (11 CPUs, as many as before minus one core); the main thread and every
     * unnamed thread keep the whole set, so the scheduler is free to run the
     * main thread on a core whose sibling is idle. What froze 22b/22c: the
     * main thread confined to CPUs 0-1, and threads it created later
     * (unnamed: they inherit their creator's set) confined with it, spinning
     * under SCHED_FIFO against the thread they waited for. Here nothing
     * inherits a narrowed set. */
    if (g_pin_on == 2) {
        if (!std::strcmp(name, "ppu main")) return;
        mask = 0x1FFC;
    }
    else if (!std::strcmp(name, "ppu main"))                         mask = 0x003;   /* core 0 */
    else if (!std::strncmp(name, "spurs pm", 8) || !std::strncmp(name, "spurs kernel", 12) ||
             !std::strncmp(name, "spurs jc", 8) || !std::strcmp(name, "spu job"))
                                                                     mask = 0x0FE;   /* CPUs 1-7 */
    /* everything else: anywhere but core 0. Flight 22 confined it to CPUs 8-12
     * and the game froze entering gameplay: ~20 threads, several of them
     * spinners (an SPU polled one line 4M times), on 5 CPUs under SCHED_FIFO
     * -- the one it waited for never ran. Never confine a set to fewer CPUs
     * than it may have spinners. */
    else                                                             mask = 0x1FFC;  /* CPUs 2-12 */
    const int rc = scePthreadSetaffinity(pthread_self(), mask);
    if (__atomic_add_fetch(&g_pin_logged, 1, __ATOMIC_RELAXED) <= 64)
        std::printf("[ps5] pin '%s' -> 0x%llx%s\n", name, (unsigned long long)mask, rc == 0 ? "" : " FAILED");
}
/* The drawing stage's processor (RSX_STAGE_STATES, cpu=<n>): the calling thread on that one alone, -1 = where it was. The sound mixer's own is refused. */
extern "C" int ps3_host_thread_cpu(int cpu)
{
    static uint64_t was;      /* one thread asks: the drawing stage */
    if (!was) scePthreadGetaffinity(pthread_self(), &was);
    if (cpu < 0) return scePthreadSetaffinity(pthread_self(), was);
    if (cpu > 12 || cpu == g_audio_cpu) return -1;
    return scePthreadSetaffinity(pthread_self(), 1ull << cpu);
}
/* What the system really gives each kind of thread (the question after flight 216: is there no turn-taking on the PS5?): one line per
 * thread name, as it signs in, read back from the system. FIFO = 1 takes no turns; RR = 3 can be asked for (HS_SCHED_RR=1, flown in
 * flights 17 and 22c: no change in FPS). */
static void pin_place(const char* name)
{
    pin_place_1(name);
    static char seen[40][32]; static volatile int n;
    char cut[32]; std::snprintf(cut, sizeof cut, "%s", name);
    if (char* q = std::strchr(cut, ':')) *q = 0;
    const int k = __atomic_load_n(&n, __ATOMIC_ACQUIRE);
    for (int i = 0; i < k && i < 40; i++) if (!std::strcmp(seen[i], cut)) return;
    if (k >= 40) return;
    const int me = __atomic_fetch_add(&n, 1, __ATOMIC_ACQ_REL);      /* two at once: at worst a name twice */
    if (me >= 40) return;
    std::memcpy(seen[me], cut, sizeof cut);
    int pol = -1; sched_param sp; std::memset(&sp, 0, sizeof sp); uint64_t cpus = 0;
    pthread_getschedparam(pthread_self(), &pol, &sp);
    scePthreadGetaffinity(pthread_self(), &cpus);
    std::printf("[ps5] sched '%s': policy %s, priority %d, CPUs 0x%llx\n", cut, pol == SCHED_FIFO ? "FIFO" : pol == SCHED_RR ? "RR" : "other",
                sp.sched_priority, (unsigned long long)cpus);
}

/* ---------------------------------------------------------------------------
 * Guest-memory TLB probe (flight 27). Guest memory is committed through
 * ps5_vrange_commit: direct memory in 64 KiB units, each allocated and mapped
 * on its own, so no mapping is ever larger than 64 KiB. The probe times
 * dependent random reads over 256 MiB of such memory, and over 256 MiB that
 * is one 2 MiB-aligned direct-memory allocation mapped in one call with 2 MiB
 * alignment -- what large (2 MiB) pages need. Much faster = the large-page
 * mapping helps a game whose working set is spread over hundreds of MiB.
 * -------------------------------------------------------------------------*/
extern "C" int ps5_vrange_reserve(size_t bytes, void* hint, size_t alignment, void** base);
extern "C" int ps5_vrange_release(void* base, size_t bytes);
extern "C" int ps5_vrange_commit(void* address, size_t bytes, int protection);
extern "C" int32_t sceKernelAllocateDirectMemory(int64_t search_start, int64_t search_end, size_t length,
                                                 size_t alignment, int memory_type, int64_t* start);
extern "C" int32_t sceKernelReleaseDirectMemory(int64_t start, size_t length);
extern "C" int32_t sceKernelMapDirectMemory(void** address, size_t length, int protection, int flags,
                                            int64_t start, size_t alignment);
extern "C" int64_t sceKernelGetDirectMemorySize(void);
extern "C" int32_t sceKernelAvailableDirectMemorySize(int64_t search_start, int64_t search_end, size_t alignment,
                                                      int64_t* physical_start, size_t* available);
extern "C" int32_t sceKernelAvailableFlexibleMemorySize(size_t* available);
/* HS_MEM_LINE=<s> (lab, off by default, measures only): every <s> seconds, how much memory the console still has: the largest
 * free piece of direct memory (graphics memory, the guest's memory and malloc all come out of that one pool), flexible memory,
 * and what malloc's heap holds. Asked for by the size of the resident geometry pool (PS3RECOMP_VK_GEO_MB). */
struct hs_ps5_heap_stats { uintptr_t range_base; size_t range_bytes, mapped_bytes, peak_bytes; unsigned segments; unsigned long long libc_fallbacks; unsigned arenas; };
extern "C" void ps5_heap_stats(struct hs_ps5_heap_stats* stats);      /* ps5platform/heap.h */
static void* mem_line_main(void* arg)
{
    const unsigned every = (unsigned)(uintptr_t)arg;
    for (;;) {
        int64_t at = 0; size_t big = 0, flex = 0; hs_ps5_heap_stats h; std::memset(&h, 0, sizeof h);
        const int64_t all = sceKernelGetDirectMemorySize();
        const int rc = sceKernelAvailableDirectMemorySize(0, all, 0x10000, &at, &big);
        const int rf = sceKernelAvailableFlexibleMemorySize(&flex);
        ps5_heap_stats(&h);
        std::printf("[mem] direct memory %lld MB in all, largest free piece %zu MB (rc %d); flexible free %zu MB (rc %d); malloc heap %zu MB, most so far %zu MB, %llu calls it could not serve\n",
                    (long long)(all >> 20), big >> 20, rc, flex >> 20, rf, h.mapped_bytes >> 20, h.peak_bytes >> 20, h.libc_fallbacks);
        sleep(every);
    }
    return nullptr;
}
static void mem_line_start(void)
{
    const char* e = std::getenv("HS_MEM_LINE"); const int n = e ? std::atoi(e) : 0; pthread_t t;
    if (n > 0 && pthread_create(&t, nullptr, mem_line_main, (void*)(uintptr_t)n) == 0) pthread_detach(t);
}
extern "C" int32_t sceKernelMunmap(void* address, size_t length);

static double chase_ns(uint8_t* mem, size_t bytes)
{
    /* a random cyclic chain of 64-byte-spaced slots, one per 16 KiB page
     * region visited at random: each step is a TLB and cache miss candidate */
    const size_t slots = bytes / 4096;
    uint32_t* idx = (uint32_t*)std::malloc(slots * sizeof(uint32_t));
    if (!idx) return -1;
    for (size_t i = 0; i < slots; i++) idx[i] = (uint32_t)i;
    uint64_t r = 0x9E3779B97F4A7C15ull;
    for (size_t i = slots - 1; i > 0; i--) {
        r ^= r << 13; r ^= r >> 7; r ^= r << 17;
        const size_t j = (size_t)(r % (i + 1));
        const uint32_t t = idx[i]; idx[i] = idx[j]; idx[j] = t;
    }
    for (size_t i = 0; i < slots; i++) {
        const size_t from = (size_t)idx[i] * 4096 + ((idx[i] * 64u) & 4032u);
        const size_t to = (size_t)idx[(i + 1) % slots] * 4096 + ((idx[(i + 1) % slots] * 64u) & 4032u);
        *(uint64_t*)(mem + from) = (uint64_t)to;
    }
    std::free(idx);
    size_t at = 0;
    const int steps = 2000000;
    const double t0 = now_ns();
    for (int i = 0; i < steps; i++) at = *(volatile uint64_t*)(mem + at);
    const double ns = (now_ns() - t0) / steps;
    volatile size_t sink = at; (void)sink;
    return ns;
}
void tlb_probe()
{
    const size_t bytes = 256u << 20;
    double units = -1, big = -1;
    void* a = nullptr;
    if (ps5_vrange_reserve(bytes, nullptr, 0x200000, &a) == 0 && a) {
        if (ps5_vrange_commit(a, bytes, 0x3) == 0) units = chase_ns((uint8_t*)a, bytes);
        ps5_vrange_release(a, bytes);
    }
    int64_t start = -1;
    int rc_alloc = sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), bytes, 0x200000, 12, &start);
    int rc_map = -1;
    if (rc_alloc == 0) {
        void* b = nullptr;
        rc_map = sceKernelMapDirectMemory(&b, bytes, 0x3, 0, start, 0x200000);
        if (rc_map == 0 && b) {
            std::memset(b, 0, bytes);
            big = chase_ns((uint8_t*)b, bytes);
            sceKernelMunmap(b, bytes);
        }
        sceKernelReleaseDirectMemory(start, bytes);
    }
    std::printf("[ps5] tlb: random reads over 256 MiB: 64 KiB units %.1f ns, one 2 MiB-aligned mapping %.1f ns"
                " (alloc %d, map %d)\n", units, big, rc_alloc, rc_map);
}

static void* ghz_thread(void* p)
{
    const unsigned long long iters = 300000000ull;     /* ~0.1 s at 3 GHz */
    unsigned long long x = 0, n = iters;
    const double t0 = now_ns();
    __asm__ volatile("1:\n\tadd $1, %0\n\tadd $1, %0\n\tadd $1, %0\n\tadd $1, %0\n\tsub $4, %1\n\tjnz 1b"
                     : "+r"(x), "+r"(n));
    *(double*)p = (double)iters / (now_ns() - t0);    /* adds per ns = GHz */
    return nullptr;
}
static double ghz_run(int threads)
{
    pthread_t th[16]; double g[16] = { 0 };
    int made = 0;
    for (int i = 0; i < threads && i < 16; i++)
        if (pthread_create(&th[made], nullptr, ghz_thread, &g[made]) == 0) made++;
    double sum = 0;
    for (int i = 0; i < made; i++) { pthread_join(th[i], nullptr); sum += g[i]; }
    return made ? sum / made : 0;
}
__attribute__((noinline)) void bench_tls_touch() { t_bench_tls = t_bench_tls + 1; }
__attribute__((noinline)) void* bench_self() { return (void*)pthread_self(); }
void prim_bench()
{
    const int N = 200000;
    double t0 = now_ns();
    volatile double sink = 0;
    for (int i = 0; i < N; i++) sink += now_ns();
    const double ns_clock = (now_ns() - t0) / N;
    t0 = now_ns();
    unsigned long long tsc0 = __builtin_ia32_rdtsc(), acc = 0;
    for (int i = 0; i < N; i++) acc += __builtin_ia32_rdtsc();
    const double ns_tsc = (now_ns() - t0) / N;
    const double tsc_ghz = (double)(__builtin_ia32_rdtsc() - tsc0) / (now_ns() - t0);
    t0 = now_ns();
    for (int i = 0; i < N; i++) t_bench_tls = t_bench_tls + 1;
    const double ns_tls = (now_ns() - t0) / N;
    t0 = now_ns();
    for (int i = 0; i < N; i++) { pthread_mutex_lock(&s_bm); pthread_mutex_unlock(&s_bm); }
    const double ns_lock = (now_ns() - t0) / N;
    t0 = now_ns();
    for (int i = 0; i < N; i++) pthread_cond_broadcast(&s_bc);
    const double ns_bcast = (now_ns() - t0) / N;
    t0 = now_ns();
    for (int i = 0; i < 20000; i++) sched_yield();
    const double ns_yield = (now_ns() - t0) / 20000;
    /* round trip: this thread hands the turn over and sleeps until it comes back */
    pthread_t th; double ns_rt = -1;
    if (pthread_create(&th, nullptr, bench_partner, nullptr) == 0) {
        const int R = 2000;
        t0 = now_ns();
        pthread_mutex_lock(&s_bm);
        for (int i = 0; i < R; i++) {
            s_bturn = 1; pthread_cond_broadcast(&s_bc);
            while (s_bturn != 0) pthread_cond_wait(&s_bc, &s_bm);
        }
        s_bstop = 1; pthread_cond_broadcast(&s_bc);
        pthread_mutex_unlock(&s_bm);
        ns_rt = (now_ns() - t0) / R;
        pthread_join(th, nullptr);
    }
    std::printf("[ps5] prim: clock_gettime %.0f ns, rdtsc %.1f ns (tsc %.3f GHz), thread_local %.1f ns, "
                "mutex lock+unlock %.0f ns, cond broadcast (no waiter) %.0f ns, sched_yield %.0f ns, "
                "wake round trip %.1f us  (%g %llu)\n",
                ns_clock, ns_tsc, tsc_ghz, ns_tls, ns_lock, ns_bcast, ns_yield, ns_rt / 1000.0,
                (double)sink * 0, acc & 0);
    /* Flight 43: what a thread-local access and pthread_self() really cost (the
     * loop above is hoisted by the compiler: one lookup, not N), and what the
     * thread pointer holds -- %fs:0 read 0 here in flight 42. */
    {
        double t1 = now_ns();
        for (int i = 0; i < N; i++) bench_tls_touch();
        const double ns_emutls = (now_ns() - t1) / N;
        t1 = now_ns();
        uintptr_t x = 0;
        for (int i = 0; i < N; i++) { x ^= (uintptr_t)bench_self(); }
        const double ns_self = (now_ns() - t1) / N;
        unsigned long long f[4];
        __asm__ volatile("movq %%fs:0, %0; movq %%fs:8, %1; movq %%fs:16, %2; movq %%fs:24, %3"
                         : "=r"(f[0]), "=r"(f[1]), "=r"(f[2]), "=r"(f[3]));
        std::printf("[ps5] prim: one emulated-TLS access %.1f ns, pthread_self %.1f ns (%p); "
                    "%%fs:0/8/16/24 = %llx %llx %llx %llx (%llu)\n",
                    ns_emutls, ns_self, (void*)pthread_self(), f[0], f[1], f[2], f[3],
                    (unsigned long long)(x & 0));
    }
    /* The core clock: a chain of dependent adds runs one per cycle on Zen 2,
     * so iterations per ns is GHz -- on one thread, then on 6 and 12 at once
     * (the title gets CPUs 0-12; SMT siblings share a core). */
    std::printf("[ps5] cpu: %.2f GHz on 1 thread, %.2f GHz each on 6, %.2f GHz each on 12\n",
                ghz_run(1), ghz_run(6), ghz_run(12));
}

/* NAME=value lines from /app0/hs-env.txt (a switch to try without a rebuild) */
void read_env_file()
{
    FILE* f = std::fopen("/app0/hs-env.txt", "r");
    if (!f) return;
    char line[512];
    while (std::fgets(line, sizeof line, f)) {
        line[std::strcspn(line, "\r\n")] = 0;
        char* eq = std::strchr(line, '=');
        if (!eq || line[0] == '#') continue;
        *eq = 0;
        setenv(line, eq + 1, 1);
        say("hs-env: %s=%s", line, eq + 1);
    }
    std::fclose(f);
}

} // namespace

extern "C" int ps5_title_main(void)
{
    say("Heavenly Sword (recompiled): starting");
    /* the port keeps its save data and caches under ./gamedata: the title's folder */
    if (chdir("/app0") != 0) say("chdir /app0 failed");
    /* the port's log goes to the drive, where the PC can read it afterwards */
    /* The log: truncated once, then stdout AND stderr both append (O_APPEND:
     * every write lands at the end). stdout had kept its own position and
     * wrote over stderr's lines (the platform layer points stderr at klog;
     * dup2 onto its descriptor did not reach it). */
    /* Launches are counted (/app0/hs-launch-count) and each writes its own log,
     * hs-log-<n>.txt, so a flight of several launches keeps all of them. */
    int launch = 1;
    if (FILE* c = std::fopen("/app0/hs-launch-count", "r")) { if (std::fscanf(c, "%d", &launch) != 1) launch = 0; std::fclose(c); launch++; }
    if (FILE* c = std::fopen("/app0/hs-launch-count", "w")) { std::fprintf(c, "%d\n", launch); std::fclose(c); }
    char logpath[128];
    std::snprintf(logpath, sizeof logpath, "/app0/hs-log-%d.txt", launch);
    g_launch = launch;
    if (FILE* t = std::fopen(logpath, "w")) std::fclose(t);
    if (!std::freopen(logpath, "a", stdout)) say("%s: cannot open", logpath);
    if (!std::freopen(logpath, "a", stderr)) say("%s: stderr not redirected", logpath);
    setvbuf(stdout, nullptr, _IOLBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);
#ifndef HS_BUILD_STAMP                       // the builder passes its version, so the same source gives the same program
#define HS_BUILD_STAMP __DATE__ " " __TIME__
#endif
    char flight[16] = "not given";                       /* HS_FLIGHT= in hs-env.txt, for the log's first line */
    if (FILE* e = std::fopen("/app0/hs-env.txt", "r")) {
        char l[512];
        while (std::fgets(l, sizeof l, e)) if (!std::strncmp(l, "HS_FLIGHT=", 10)) { l[10 + std::strcspn(l + 10, "\r\n")] = 0; std::snprintf(flight, sizeof flight, "%.15s", l + 10); }
        std::fclose(e);
    }
    std::printf("[ps5] FLIGHT %s, log %d: Heavenly Sword (recompiled) on the PS5, %s -- launch %d\n", flight, launch, HS_BUILD_STAMP, launch);
    sleep_probe();
    prim_bench();
    tlb_probe();
    topo_probe();
    read_env_file();
    /* a row of test flights that advances by itself at each launch (hs_lineup.h; no hs-lineup.txt: nothing) */
    hs_lineup_apply("/app0", [](const char* m) { say("%s", m); });
    hs_env_best([](const char* m) { say("%s", m); });       /* what neither names, before the threads, the clock and the per-thread variables are set up */
    /* what resting in a wait loop costs here (flight 272): HS_WAIT_PROBE=1 in hs-env.txt, about a second at start-up, prints only */
    if (const char* wp = std::getenv("HS_WAIT_PROBE"); wp && *wp == '1') {
        uint64_t mask = 0; scePthreadGetaffinity(pthread_self(), &mask);
        hs_wait_probe::run(stdout);
        scePthreadSetaffinity(pthread_self(), mask ? mask : 0x1fffull);
    }
    log_buffered();
    /* Thread placement: HS_PIN=1 in hs-env.txt. PARKED: flights 22, 22b, 22c
     * all froze entering gameplay with it on (even under SCHED_RR); unpinned
     * 9.3-9.4 FPS. Off. */
    {
        const char* e = std::getenv("HS_PIN");
        /* HS_PIN=2 (flight 44, 13.88 vs 14.48 FPS: no gain) or =1 (froze) in hs-env.txt */
        const int pin = e ? (*e - '0') : 0;   /* flight 44: =2 measured ~-4%, off */
        g_pin_on = pin;
        if (const char* a = std::getenv("HS_AUDIO_PRIO")) g_audio_prio = std::atoi(a);
        if (const char* a = std::getenv("HS_AUDIO_CPU")) g_audio_cpu = std::atoi(a);
        if (const char* a = std::getenv("HS_AUDIO_EXCL")) g_audio_excl = std::atoi(a);
        if (const char* a = std::getenv("HS_MAIN_EXCL")) g_main_excl = std::atoi(a);
        if (const char* a = std::getenv("HS_MAIN_CORE")) { g_main_core = std::atoi(a); if (g_main_core < 0 || g_main_core > 5) g_main_core = 0; }
        if (g_audio_cpu >= 0 && (g_audio_cpu >> 1) == g_main_core) { std::printf("[ps5] HS_MAIN_CORE %d is the audio core: 0\n", g_main_core); g_main_core = 0; }
        if (const char* a = std::getenv("HS_CLUSTER_A")) std::snprintf(g_ca_names, sizeof g_ca_names, "%s", a);
        if (const char* a = std::getenv("HS_CLUSTER_A_AB")) g_ca_ab = std::atoi(a) == 1 && g_ca_names[0];
        g_ca_state = g_ca_names[0] != 0;
        if (const char* a = std::getenv("HS_MAIN_EXCL_SECS")) { g_main_excl_secs = std::atoi(a); if (g_main_excl_secs < 2) g_main_excl_secs = 2; }
        if (g_main_excl && !g_audio_excl) { std::printf("[ps5] HS_MAIN_EXCL needs HS_AUDIO_EXCL=1: off\n"); g_main_excl = 0; }
        if (g_main_excl == 3) { g_main_core_b = g_main_core ? g_main_core : 4; g_main_core = 0; }   /* starts on core 0 */
        g_main_excl_state = g_main_excl == 1 || g_main_excl == 3;
        if (g_ca_ab && (g_main_excl == 2 || g_main_excl == 3)) { std::printf("[ps5] HS_CLUSTER_A_AB needs HS_MAIN_EXCL 0/1: A/B off\n"); g_ca_ab = 0; }
        std::printf("[ps5] HS_CLUSTER_A '%s'%s\n", g_ca_names, g_ca_ab ? " (A/B)" : "");
        if (const char* a = std::getenv("HS_RSX_ALONE")) { g_ra_cpu = std::atoi(a); if (g_ra_cpu < 2 || g_ra_cpu > 12 || (g_ra_cpu >> 1) == (g_audio_cpu >> 1) || !g_audio_excl) g_ra_cpu = -1; }
        if (const char* a = std::getenv("HS_RSX_ALONE_AB")) g_ra_ab = std::atoi(a) == 1 && g_ra_cpu >= 0;
        if (g_ra_ab && (g_main_excl == 2 || g_main_excl == 3 || g_ca_ab)) { std::printf("[ps5] HS_RSX_ALONE_AB needs the other A/B switches off: A/B off\n"); g_ra_ab = 0; }
        /* In turns the first turn is OFF: a thread takes its creator's CPU set, and the render thread
         * is named before it creates the Vulkan device and swapchain, so helper threads the driver
         * makes there must not be born with CPU 12 alone (they are unnamed: no later turn moves them).
         * Without turns the render thread is alone from its first moment, helpers included. */
        g_ra_state = g_ra_cpu >= 0 && !g_ra_ab;
        if (g_ra_cpu >= 0) std::printf("[ps5] HS_RSX_ALONE cpu %d%s\n", g_ra_cpu, g_ra_ab ? " (A/B)" : "");
        if (const char* a = std::getenv("HS_AUDIO_SIDE")) g_as_on = std::atoi(a) == 1 && g_audio_excl && g_audio_cpu >= 0 && g_audio_cpu < 12;
        if (const char* a = std::getenv("HS_AUDIO_SIDE_AB")) g_as_ab = std::atoi(a) == 1 && g_as_on;
        if (g_as_ab && (g_main_excl == 2 || g_main_excl == 3 || g_ca_ab || g_ra_ab)) { std::printf("[ps5] HS_AUDIO_SIDE_AB needs the other A/B switches off: A/B off\n"); g_as_ab = 0; }
        g_as_state = g_as_on && !g_as_ab;
        std::printf("[ps5] HS_AUDIO_SIDE %d%s\n", g_as_on, g_as_on ? (g_as_ab ? ": FMOD's PPU mixer thread and the output thread on the SPU mixer's sibling CPU, in turns" : ": FMOD's PPU mixer thread and the output thread on the SPU mixer's sibling CPU") : " (off)");
        if (g_main_excl == 2 || g_main_excl == 3 || g_ca_ab || g_ra_ab || g_as_ab) { pthread_t th; if (pthread_create(&th, nullptr, mx_toggler, nullptr) == 0) pthread_detach(th); }
        if (const char* a = std::getenv("PS3_VA_SUPER_REPORT")) g_super_secs = std::atoi(a);
        if (g_super_secs > 0) { pthread_t th; if (pthread_create(&th, nullptr, super_reporter, nullptr) == 0) pthread_detach(th); }
        std::printf("[ps5] PS3_VA_SUPER %s, PS3_VA_SUPER_REPORT %d\n", std::getenv("PS3_VA_SUPER") ? std::getenv("PS3_VA_SUPER") : "(off)", g_super_secs);
        std::printf("[ps5] HS_MAIN_EXCL %d%s\n", g_main_excl, g_main_excl == 1 ? ": one core kept for ppu main (HS_MAIN_CORE)"
                    : g_main_excl == 2 ? ": A/B, CPUs 0-1 kept for ppu main in alternate windows" : " (off)");
        std::printf("[ps5] HS_MAIN_CORE %d: CPUs %d-%d\n", g_main_core, 2 * g_main_core, 2 * g_main_core + 1);
        std::printf("[ps5] HS_AUDIO_EXCL %d%s\n", g_audio_excl, g_audio_excl ? ": the FMOD mixer's core (CPU and its SMT sibling) kept for it alone" : " (off)");
        std::printf("[ps5] HS_AUDIO_CPU %d%s\n", g_audio_cpu, g_audio_cpu >= 0 ? ": the FMOD SPU mixer on that CPU alone" : " (off)");
        std::printf("[ps5] HS_AUDIO_PRIO %d%s\n", g_audio_prio,
                    g_audio_prio > 0 ? ": FMOD + audio mix threads ahead of the game" : " (off)");
        /* used only under HS_MAIN_LEND. With HS_RSX_ALONE_AB too (flight 147): the render thread alone on its
         * CPU leaves the five workers CPUs 2-9, and the lend takes one of them to main's core during a wait,
         * so each worker can have a core of its own. A turn switch re-places every thread and may end a lend
         * early, once; the give-back then sets the same set again. */
        if (g_main_excl == 1 && !g_ca_ab) hs_main_lend_fn = main_lend;
        ps3_thread_place_hook = pin_place;   /* always: it also names the main thread for the TLS census */
        std::printf("[ps5] HS_PIN %d: %s\n", pin,
                    pin == 2 ? "core 0 kept for ppu main (unpinned); every other named thread on CPUs 2-12"
                  : pin == 1 ? "ppu main on core 0, SPURS on CPUs 1-7, the rest on CPUs 2-12" : "off");
    }
    {   /* lab builds: what the PS5 says about its menu, [sysstat] */
        const char* e = std::getenv("HS_PADLOG"); const char* q = std::getenv("HS_SYSSTAT"); pthread_t th;      /* HS_SYSSTAT=0: neither call is made */
        if (e && *e == '1' && !(q && *q == '0') && pthread_create(&th, nullptr, system_status_log, nullptr) == 0) pthread_detach(th);
    }
    /* The thread-local census (flight 41): HS_TLSCOUNT=1 in hs-env.txt. Off by
     * default: it costs the SPU threads measurably (flight 41 12.8 FPS). */
    {
        const char* e = std::getenv("HS_TLSCOUNT");
        const int on = e ? (*e == '1') : 0;
        if (on) {
            pthread_t th;
            if (pthread_create(&th, nullptr, tls_report, nullptr) == 0) pthread_detach(th);
        }
        __atomic_store_n(&g_tls_on, on, __ATOMIC_RELEASE);
        std::printf("[ps5] HS_TLSCOUNT %s\n", on ? "on: emulated-TLS calls counted, [tls] every 5 s" : "off");
    }
    hs_tls_fast_init();     /* HS_TLS_FAST / HS_TLS_FAST_AB (hs_tls_fast.h); off unless set */
    /* Thread-library census (flight 62): HS_PTHREAD_WATCH=0 turns the report off
     * (the counting itself is always on: it is a few increments per object). */
    {
        const char* e = std::getenv("HS_PTHREAD_WATCH");
        const int on = e ? (*e != '0') : 1;
        if (on) {
            pthread_t th;
            if (pthread_create(&th, nullptr, pt_report, nullptr) == 0) pthread_detach(th);
        }
        std::printf("[ps5] HS_PTHREAD_WATCH %s (anchor %p)\n", on ? "on: [pthread] every 10 s" : "off", (void*)&g_pt_anchor);
    }
    crash_report_install();
    mem_line_start();
    /* Freeze watchdog (flight 42, HS_FREEZE_WATCH=0 turns it off): no guest
     * flip for 10 s -> where every guest thread is (lr, r3, sp, stack), once
     * per stall. Flight 41's second launch froze mid-fight (the main thread
     * silent, two SPURS tasks spinning on GETLLAR lines that stayed 0 -- the
     * species-2 shape of the RPCS3 fork's SPURS freeze); this names the wait. */
    {
        const char* e = std::getenv("HS_FREEZE_WATCH");
        const int on = e ? (*e != '0') : 1;
        if (on) {
            char fp[128]; std::snprintf(fp, sizeof fp, "/app0/hs-freeze-%d.txt", launch);
            const char* q = std::getenv("HS_FREEZE_PRIO");
            const int rc = ps3_freeze_watch_start(fp, 10, q && *q ? std::atoi(q) : 400, cellGcm_flip_request_count, freeze_mem_dump);
            std::printf("[ps5] HS_FREEZE_WATCH on: no flip for 10 s -> where every thread is, in %s%s\n", fp, rc ? " (FAILED to start)" : "");
        } else std::printf("[ps5] HS_FREEZE_WATCH off\n");
    }
    /* SCHED_RR for every thread: HS_SCHED_RR=1 in hs-env.txt. (Flight 17's
     * A/B, FIFO 8.6 vs RR 8.8 FPS -- no change; off by default.) */
    {
        const char* e = std::getenv("HS_SCHED_RR");
        int pol = -1; sched_param sp; std::memset(&sp, 0, sizeof sp);
        pthread_getschedparam(pthread_self(), &pol, &sp);
        std::printf("[ps5] main thread: policy %d (FIFO %d, RR %d, OTHER %d), priority %d\n",
                    pol, SCHED_FIFO, SCHED_RR, SCHED_OTHER, sp.sched_priority);
        /* (flight 22c ran RR on both launches: unpinned 9.4 FPS, neutral again) */
        const int rr = e ? (*e == '1') : 0;
        if (rr) {
            const int rc = pthread_setschedparam(pthread_self(), SCHED_RR, &sp);
            std::printf("[ps5] main thread -> SCHED_RR priority %d: %s (%d)\n",
                        sp.sched_priority, rc == 0 ? "ok" : "FAILED", rc);
        }
        int got[2] = { -1, -1 };
        pthread_t th;
        if (pthread_create(&th, nullptr, rr_probe, got) == 0) pthread_join(th, nullptr);
        std::printf("[ps5] HS_SCHED_RR %s: a new thread gets policy %d, priority %d\n",
                    rr ? "on" : "off", got[0], got[1]);
    }
    /* (flight 16: the cycle-counter clock, 10.0 vs 10.1 FPS -- no change; off,
     * HS_TSC_CLOCK=1 in hs-env.txt still turns it on) */
    {
        const char* e = std::getenv("HS_TSC_CLOCK");
        const int on = e ? (*e == '1') : 0;
        if (on) {
            tsc_clock_start();
            double t0 = now_ns();
            for (int i = 0; i < 200000; i++) (void)now_ns();
            std::printf("[ps5] HS_TSC_CLOCK on: tsc %.6f GHz, clock read now %.1f ns\n",
                        g_tsc_per_s / 1e9, (now_ns() - t0) / 200000);
        } else {
            std::printf("[ps5] HS_TSC_CLOCK off (the kernel's clock)\n");
        }
    }

    /* (flight 54) the FMOD SPU mixer's time per audio block, every 2 s
     * ([spu-evtime] lines; SPU_EVTIME=0 in hs-env.txt turns it off).
     * Flight 83: =12 also logs each single block that took 12 ms or more,
     * with its time. Flights 80 and 82 show a few of 15-29 ms per fight
     * window, far more than a mix computes: the times say what they line up
     * with. */
    setenv("SPU_EVTIME", "12", 0);
    /* (flight 56) the FMOD SPU mixer faster, both checked bit-exact on PC: its floats
     * natively in round-toward-zero mode (image 322471146 = fmodex_spu.elf) and native
     * MPEG synthesis + 8-channel mix loops (port/ext/hs_fmod_native*). hs-env.txt
     * SPU_FLOAT_RZ_IMAGES= / HS_FMOD_NATIVE=0 turn them off. */
    /* flight 96: Havok too (387616796 collide, 269284738 integrate; built with
     * HS_SPU_RZ_IMAGES): every float op they use checked under RZ against the exact
     * path (run/scratch/rzt), and 6.8 M calls against the interpreter in game. */
    setenv("SPU_FLOAT_RZ_IMAGES", "322471146,387616796,269284738", 0);
    /* (flight 172) job modules the library was built for that path with (the hair and chain
     * job, HS_HAIR_FLOATS_RZ in ps5_build.sh): port/ext/hs_defaults.cpp adds them to
     * WWSJOB_RZ_MODS, whatever hs-env.txt says. */
    hs_defaults_rz_mods();
    setenv("HS_FMOD_NATIVE", "1", 0);
    /* flight 109 (played: physics looked normal, 3 runs incl. ragdolls): the main thread takes
     * Havok's SPU collide jobs while it waits in the physics step (port/ext/hs_hooks.cpp,
     * mode 3), about +1.4 FPS in fights by in-session A/B. hs-env HS_HK_MODE= (empty)
     * restores the game's rules. */
    setenv("HS_HK_MODE", "3", 0);
    /* flight 112 (two smooth 2-2 runs): the cheaper job kick in
     * cellSpursReadyCountStore (wake after unlocking, only if no kick is pending), +1.6 FPS
     * over neighbouring 20 s turns in both runs. hs-env SPURS_KICK_FAST=0 restores the old
     * kick; SPURS_KICK_FAST_AB=<s> alternates. */
    setenv("SPURS_KICK_FAST", "1", 0);
    /* flights 115-116 (2-2 second wave 34.5 then 36.4, worst 30 s 33.1 then 35.1): the
     * game's vector memcpy func_00B37824 native (exact, Kimi's N5) and the list walks
     * prefetched from the previous frame's order (prefetches only, game state unchanged;
     * +1.8 and +3.2 FPS by in-session A/B). hs-env HS_VCOPY=0 / HS_HIER_PF=0 /
     * HS_REPLAY_PF=0 turn them off. */
    setenv("HS_VCOPY", "1", 0);
    setenv("HS_HIER_PF", "8", 0);
    setenv("HS_REPLAY_PF", "8", 0);
    /* flight 119 (accuracy): with HS_HK_MODE=3 main runs Havok collide jobs through the PPU
     * handler func_00BEFA84, whose code fires contact callbacks the SPU path never fires
     * (15392 against 258 calls in one PC fight). HS_HK_QUIET=1 skips those fires inside that
     * handler, as on the PS3. hs-env HS_HK_QUIET=0 restores flights 111-118. */
    setenv("HS_HK_QUIET", "1", 0);
    /* flight 178 (12-12, played: five Dawn Siege starts, no bomb bounces, none vanishes): with the quiet
     * rule main also queues the contact events the SPU collide job queues for the game (the catapult
     * bomb's explode-on-impact hears of its hit through them). hs-env HS_HK_NOTES=0 = flights 119-177. */
    setenv("HS_HK_NOTES", "1", 0);
    /* flight 59: the main thread's job-list wait (func_00CAE0E8) spins with PAUSE
     * natively instead of the lifted fence-per-poll loop (port/ext/hs_hooks.cpp);
     * HS_JOBWAIT_PAUSE=0 restores. */
    setenv("HS_JOBWAIT_PAUSE", "1", 0);
    /* flight 61: the Havok SPURS tasks start ~360 times a second, each on a brand-new
     * host thread (65,000 in 3 minutes of 1-1 on the PC). The PS5's thread library
     * works from a fixed internal pool: flight 59 logged "Internal Memory is running
     * out" right before the Havok task went off the rails and froze. Reuse pool
     * threads instead (spu_task_pool.h: a task is only handed to an idle thread, so
     * none ever waits behind another). PS3RECOMP_SPU_TASK_POOL=0 restores. */
    setenv("PS3RECOMP_SPU_TASK_POOL", "1", 0);
    /* SPU_LR_BLOCK (Havok's semaphore waits sleep instead of spinning) stays OFF:
     * flight 87's A/B on the 2-2 jar fight, physics wait per Havok step 0.95 ms
     * with it vs 0.69 ms without -- waking costs the PS5 more than the spin. */
    /* SPU_EVSPIN_PAUSE (PAUSEs before each empty lap of that spin) stays OFF:
     * flight 91, physics wait per hand-off 0.74 ms with 64 vs 0.50 in flight 90. */
    setenv("PS3_VFS_ROOT", kDisc, 0);
    /* saves and trophies under the title folder, by absolute path: "./gamedata"
     * was never created on the console (relative paths do not reach /app0) */
    /* the first start of a new title folder: this edition's save from an older one beside it (v0.1.x: PPSA99202) */
    hs_save_over::run("/app0", std::string(kDisc) + "/PS3_GAME/PARAM.SFO", launch, hs_save_over::places(), [](const char* m) { say("%s", m); });
    mkdir("/app0/gamedata", 0777);
    /* Bench mode: /app0/hs-bench.txt present. The PC bench's run, unattended:
     * a separate save root restored every launch from /app0/bench-save (the
     * PC's frozen fresh-english snapshot; the player's own saves are not touched),
     * and the same START presses counted in flips (PAD_CLOCK=flips: a slower
     * boot presses on the same screens). Nobody touches the controller; the
     * game starts a new game and plays into the prologue battle by itself. */
    if (FILE* bf = std::fopen("/app0/hs-bench.txt", "r")) {
        std::fclose(bf);
        const char* dirs[] = { "/app0/gamedata-bench", "/app0/gamedata-bench/dev_hdd0",
                               "/app0/gamedata-bench/dev_hdd0/home",
                               "/app0/gamedata-bench/dev_hdd0/home/00000001",
                               "/app0/gamedata-bench/dev_hdd0/home/00000001/savedata",
                               "/app0/gamedata-bench/dev_hdd0/home/00000001/savedata/BCUS98132-GAMEAUTOSAVE" };
        for (const char* d : dirs) mkdir(d, 0777);
        int copied = 0;
        for (const char* n : { "PARAM.SFO", "PARAM.PFD", "USERDATA.DAT" }) {
            char src[256], dst[256];
            std::snprintf(src, sizeof src, "/app0/bench-save/%s", n);
            std::snprintf(dst, sizeof dst, "%s/%s", dirs[5], n);
            FILE* in = std::fopen(src, "rb");
            FILE* out = in ? std::fopen(dst, "wb") : nullptr;
            if (in && out) {
                char buf[16384]; size_t k;
                while ((k = std::fread(buf, 1, sizeof buf, in)) > 0) std::fwrite(buf, 1, k, out);
                copied++;
            }
            if (in) std::fclose(in);
            if (out) std::fclose(out);
        }
        setenv("PS3_GAMEDATA_ROOT", "/app0/gamedata-bench", 1);
        setenv("PAD_CLOCK", "flips", 0);
        setenv("PAD_SCRIPT", "1800:0x4000,2700:0x4000", 0);
        std::printf("[ps5] BENCH mode: save restored (%d/3 files), PAD_SCRIPT %s by flips\n",
                    copied, std::getenv("PAD_SCRIPT"));
    }
    setenv("PS3_GAMEDATA_ROOT", "/app0/gamedata", 0);
    /* (no getcwd here: calling it ended the title on the console --
     * "something went wrong with this game or app", flight 8) */
    setenv("PS3_STDIO_UNBUFFERED", "1", 0);
    setenv("PS3RECOMP_VK_WINDOW", "1", 0);     /* the display path (VK_KHR_display) */
    /* Diagnostics, off by default (hs-env.txt turns them on):
     *   PS3RECOMP_VK_PRESENT_TEST=180   three seconds of red frames first
     *   PS3RECOMP_VK_DUMP=/app0/hs-frame.ppm + PS3RECOMP_VK_DUMP_EVERY=300
     * The game's shaders, translated by glslang (20-150 ms each), kept on the
     * drive: the next launch starts warm. */
    mkdir("/app0/spirv-cache", 0777);
    setenv("PS3RECOMP_SPIRV_CACHE", "/app0/spirv-cache", 0);
    /* The wait profilers (cheap): the PPU's job-list waits per second, and the
     * guest's usleep poll sites every 10 s. */
    setenv("HS_JOBPROF", "1", 0);
    setenv("PS3_POLLTOP", "10", 0);
    /* flight 19: each job module's count and mean/max time every 5 s, to set
     * against the PC's (the PPU's job waits run ~9x the PC's, its own code
     * ~3.6x -- the hardware ratio) */
    setenv("WWSJOB_NATIVE_LOG", "3", 0);
    /* The first 256 MiB of guest memory (PS3 main memory) as one 2 MiB-aligned
     * direct-memory mapping (port/main.cpp), not 64 KiB units on first touch.
     * Flight 27: random reads 150 vs 175-183 ns (tlb probe), prologue 13.8 vs
     * 13.7 FPS, SPU jobs 2-4% faster -- small, harmless: the default.
     * HS_PS5_PREMAP_MB in hs-env.txt sets a size, 0 off. */
    setenv("HS_PS5_PREMAP_MB", "256", 0);
    /* Flight 48: a guest usleep shorter than 100 us yields to its deadline
     * (runtime/syscalls/sys_timer.c), as the PC build does for every sleep
     * under 1 ms. The console's nanosleep wakes 100+ us late (usleep(30) =
     * 125-170 us), and the PPU main thread polls with usleep(1) ~700 times a
     * second (lr 0x00E23AE8): flight 47's profile put 7.9% of the main thread,
     * ~5 ms a frame, in those sleeps. Longer sleeps still nanosleep (flight
     * 10's 1000 us threshold hitched the FMVs). PS3RECOMP_USLEEP_SPIN_US=0 in
     * hs-env.txt: off. */
    setenv("PS3RECOMP_USLEEP_SPIN_US", "100", 0);
    /* Flight 49: the audio's health every 5 s (libs/audio/cellAudio.c): holes
     * (a silent block right after one with sound: the game's audio engine
     * late with it) and frames the console's output found missing. In play there is
     * a regular "skipping CD" chop on explosions and catapults; the PC's same
     * battle has 0-1 holes per 5 s. AUDIO_RATE= (empty) in hs-env.txt: off. */
    setenv("AUDIO_RATE", "1", 0);
    /* HS_CALLPROF=1 (hs-env.txt): the guest main thread's time inside each
     * lv2 syscall and HLE import, per second (ppu_callprof.h). Off: flights
     * 28-29 measured it (gameplay ~150-300 ms/s in calls), and with it on the
     * FMV's audio port restarted 10-27 times (0-1 without) -- its report line
     * is an unbuffered USB write from the main thread mid-call. */
    std::printf("[ps5] HS_PS5_PREMAP_MB=%s\n", std::getenv("HS_PS5_PREMAP_MB") ? std::getenv("HS_PS5_PREMAP_MB") : "(off)");
    /* (flight 10's A/B: PS3RECOMP_USLEEP_SPIN_US=1000 changed nothing -- 10.1
     * vs 10.6 FPS -- and hitched the FMVs: off. The console's usleep is fine:
     * usleep(30) = 128 us.) The sampling profiler, started by L3+R3 in game
     * (ps3recomp runtime/platform/thread_place.c; scripts/ps5/prof_resolve.py) */
    /* (off by default since flight 25: even sampling 8 threads froze the game
     * a few seconds after L3+R3. PS3_SAMPLE=trigger,20 in hs-env.txt arms it.) */
    /* only the threads that matter: ~8 sampled instead of 44 (flight 18 froze
     * ~2 s into a window that signalled all of them 1000 times a second) */
    setenv("PS3_SAMPLE_THREADS", "ppu main,spurs pm,rsx frame,spu FMOD", 0);
    /* (flight 12's A/B/C -- the SPURS kernel poked on each job publish, and a
     * 2 ms worker linger -- changed nothing: 9.2 / 9.3 / 9.1 FPS. Off.) */
    /* Flight 81: the FMOD mixer lets the main thread finish its FMOD work
     * before it starts the next mix (MUTEX_POLITE, switched on for both
     * platforms in port/ext/hs_defaults.cpp; ps3recomp sys_mutex.c). Flight 80:
     * the main thread waited 5-8% of a 2-2 fight on FMOD's DSP locks, one whole
     * 4-7 ms mix per locked section, several sections per sound. The console
     * runs the code between those sections ~3x slower than the PC, so the
     * limits are longer here than the PC's 30 / 400 / 500 us.
     * MUTEX_POLITE=0 in hs-env.txt: off. */
    setenv("MUTEX_POLITE_GRACE_US", "60", 0);
    setenv("MUTEX_POLITE_IN_US", "1000", 0);
    setenv("MUTEX_POLITE_CAP_US", "1500", 0);
    /* MUTEX_POLITE_LOG=1 in hs-env.txt: the [mutex-polite] line every 2 s (lab only since the flight 216 freeze) */
    read_env_file();
    hs_lineup_apply("/app0", [](const char* m) { say("%s", m); });   /* the flight's settings again, over the second read */
    hs_env_best([](const char* m) { say("%s", m); });       /* once more, after the file's second reading */
    std::printf("[ps5] launch %d: WWSJOB_KERNEL_POKE=%s WWSJOB_NATIVE_LINGER_US=%s\n", launch,
                std::getenv("WWSJOB_KERNEL_POKE") ? std::getenv("WWSJOB_KERNEL_POKE") : "(off)",
                std::getenv("WWSJOB_NATIVE_LINGER_US") ? std::getenv("WWSJOB_NATIVE_LINGER_US") : "(default 200)");
    { const char* e = std::getenv("HS_PS5_MOTION"); g_motion = !(e && *e == '0'); }

    ps3recomp_host_pad_poll = poll_pad;
    ps3recomp_host_audio_enable(1);
    if (!audio_start(fill_audio, nullptr)) {
        std::printf("[ps5] audio_start failed: no sound\n");
        ps3recomp_host_audio_enable(0);
    }

    char a0[] = "hs";
    char a1[512], a2[512];
    std::snprintf(a1, sizeof a1, "%s", kElf);
    std::snprintf(a2, sizeof a2, "%s", kDisc);
    char* argv[] = { a0, a1, a2, nullptr };
    std::printf("[ps5] hs_port_main(%s, %s)\n", a1, a2);
    const int rc = hs_port_main(3, argv);
    std::printf("[ps5] hs_port_main returned %d\n", rc);
    audio_stop();
    return rc;
}
