// Hooks on lifted PPU functions (scripts/hook_lifted.py wraps them to call
// hs_hook(addr, ctx, after)). Each feature is inert unless its variable is set.
//
//   HS_JOBPROF=1  the PPU's job-list waits (func_00CAE0E8 / func_00CAE13C):
//                 calls, waits and time per second, and PS3_FTRACE kind-20
//                 spans when a trace is recording.
//   HS_JOBWAIT_PAUSE=1  the job-list wait func_00CAE0E8 spins natively with
//                 PAUSE until its condition holds, then the lifted function runs
//                 once (and finds it true at once). The lifted loop polls with a
//                 full fence and no PAUSE, which on an SMT core takes the sibling's
//                 issue slots -- often an SPU worker running the very jobs waited
//                 for. Same memory reads, same exit; only the spin changes.
//   HS_JOBOBS=1   the job-list publishes (func_00CAE364 / func_00CAE3EC):
//                 per second, commands per job list and by command class; the
//                 first time a class is seen, the 128 bytes its address names.
//
// Job list (the game's, PPU side): base+0x10 = u32 (pushed << 16 | completed),
// base+0x20 = ring of 8-byte commands; func_00CAE364(r3, r4 = handle with the
// base at +4, r5 = command) claims the next empty slot and bumps "pushed".
#ifdef _WIN32
#include <windows.h>
#else
#include "win32_compat.h"   /* the toolkit's POSIX Win32 shim */
#endif
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <string>
#include "ppu_context.h"
#include "ps3emu/ps3_ftrace.h"
#include "ps3emu/thread_name.h"

extern "C" uint8_t* vm_base;
extern "C" { void (*hs_main_lend_fn)(int on) = nullptr; }   /* HS_MAIN_LEND: set by the PS5 title */
extern "C" { uintptr_t hs_main_lend_target = 0; }           /* HS_MAIN_LEND=2: the worker thread to lend to (0 = the title's own pick) */

#ifdef _WIN32
extern "C" int hs_cloth_trace_on(void); extern "C" void hs_cloth_trace_close(void); extern "C" void hs_cloth_trace_drained(uint32_t list);   /* hs_cloth_trace.cpp */
#else                                                /* a page watch for the PC only; the PS5 build does not compile that file */
static inline int hs_cloth_trace_on(void) { return 0; }
static inline void hs_cloth_trace_close(void) {}
static inline void hs_cloth_trace_drained(uint32_t) {}
#endif
extern volatile uint32_t hs_fight_world;
namespace {
LARGE_INTEGER g_freq;
int flag(const char* name) { const char* e = std::getenv(name); return e && *e && *e != '0'; }
static int flag_int(const char* name) { const char* e = std::getenv(name); return e && *e ? std::atoi(e) : 0; }
uint32_t be32(uint32_t ea) { uint32_t v; std::memcpy(&v, vm_base + ea, 4); return __builtin_bswap32(v); }
long long now_ticks() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
uint16_t be16(uint32_t ea) { uint16_t v; std::memcpy(&v, vm_base + ea, 2); return __builtin_bswap16(v); }

inline void cpu_relax()
{
#if defined(__x86_64__) || defined(_M_X64)
    __builtin_ia32_pause();
#elif defined(__aarch64__)
    __asm__ volatile("yield");
#endif
}

/* HS_MAIN_JOBS=1 (opt-in, 2026-12-10): a thread waiting in one of the two job-list waits runs
 * queued jobs itself (SDK wwsjob_native_help: the list's sixth lane word, only jobs the wait is
 * for). PS5 log 157, Dawn Siege: main waits ~17 ms of a 43 ms frame, 9 ms of it with all five
 * workers busy and jobs still unclaimed, on a core of its own. */
extern "C" int wwsjob_native_help(uint32_t list_ea, uint32_t limit);
/* WWSJOB_HELPERS=<n> (SDK wwsjob_native.c): helper threads that run jobs beside main, only while one of the
 * two waits below is published to them. HelpWait publishes the wait and takes it back when the wait is over. */
extern "C" int wwsjob_helpers_on(void);
extern "C" void wwsjob_helpers_turn(void);
extern "C" int wwsjob_helpers_epoch(void);
extern "C" int wwsjob_helpers_begin(uint32_t list_ea, uint32_t limit);
extern "C" void wwsjob_helpers_limit(uint32_t list_ea, uint32_t limit);
extern "C" void wwsjob_helpers_end(void);
extern "C" void wwsjob_helpers_wait_ended(uint32_t list_ea, uint32_t limit);
extern "C" volatile int g_ps3_hk_step;
extern "C" void wwsjob_helpers_early(uint32_t list_ea);
extern "C" void wwsjob_helpers_early_end(void);
#include "hs_anim_late.h"
extern "C" int wwsjob_helpers_early_state(void);
extern "C" void wwsjob_core_census(int cores[3], int* helping);
extern "C" int wwsjob_waitsplit_on(void);             /* WWSJOB_WAITSPLIT=1 (needs HS_JOBPROF=3): what a job wait is made of */
extern "C" void wwsjob_waitsplit_wait(int which, uint32_t list_ea, uint32_t target, long long t0, long long t1);
extern "C" void wwsjob_waitsplit_report(double sec);
extern "C" int wwsjob_waitsplit_rec(uint32_t list_ea, uint32_t ix, long long out[5]);
extern "C" const char* wwsjob_module_label(uint32_t sig);
extern "C" unsigned cellGcm_flip_request_count(void);
struct HelpWait {
    bool mine = false; uint32_t list = 0, limit = 0;
    void want(uint32_t l, uint32_t lim) {             /* cheap while nothing changes: called once a look */
        if (l == list && lim == limit) return;
        if (mine && l == list) { limit = lim; wwsjob_helpers_limit(l, lim); return; }
        if (mine) wwsjob_helpers_end();
        list = l; limit = lim; mine = wwsjob_helpers_begin(l, lim) != 0;
    }
    ~HelpWait() { if (mine) wwsjob_helpers_end(); }
};
/* HS_JOBPROF=3, [jobcores]: cores (CPU pairs) with 0, 1, 2 siblings in a job, [0] as a wait begins, [1] while main
 * waits with nothing to run itself (a look every 256 turns of the pause loop) */
std::atomic<long long> g_cc[2][5];                    /* looks, cores with 0, 1, 2, helping threads in a job */
bool g_cc_on = false;
void core_look(int which)
{
    int c[3], h; wwsjob_core_census(c, &h);
    g_cc[which][0]++; for (int i = 0; i < 3; i++) g_cc[which][1 + i] += c[i];
    g_cc[which][4] += h;
}
/* HS_MAIN_JOBS_AB=<secs>: helping and not helping in turns of <secs> seconds ("[main-jobs] on|off"),
 * so one flight's FPS splits by state on the same scene. Read once per wait, not per spin. */
int main_jobs()
{
    static const int v = [] { const char* e = std::getenv("HS_MAIN_JOBS"); return e ? std::atoi(e) : 0; }();   /* 1 = help; 2 = and keep helping through the drain wait */
    if (v <= 0) return 0;
    static const int ab = [] { const char* e = std::getenv("HS_MAIN_JOBS_AB"); return e ? std::atoi(e) : 0; }();
    if (ab <= 0) return v;
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t);
    const int w = (int)((t.QuadPart / f.QuadPart / ab) & 1);            /* window 0 on, 1 off */
    static std::atomic<int> last{-1};
    if (last.exchange(w) != w) fprintf(stderr, "[main-jobs] %s\n", w ? "off" : "on");
    return w ? 0 : v;
}

/* HS_MAIN_LEND=1 (opt-in, 2026-12-10; PS5 only, the title supplies the function): while the main
 * thread sits in a long job wait its core is idle (it has CPUs 0-1 to itself, HS_MAIN_EXCL) and the
 * six threads it waits for -- five job workers and the render thread -- share four and a half cores,
 * where a thread with a busy sibling runs at about half speed. A wait that has lasted about 0.2 ms
 * lends the main core to one worker until the wait ends (two affinity calls a lend). Scheduling
 * only: nothing the game computes changes. HS_MAIN_LEND_AB=<secs>: on and off in turns,
 * "[main-lend] on|off". The waits must be the pausing ones (HS_JOBWAIT_PAUSE; the drain wait
 * takes drain_help's loop while lending is on). */
std::atomic<long long> g_lend_n{0}, g_lend_ticks{0};
int main_lend()
{
    static const int v = [] {
        const char* e = std::getenv("HS_MAIN_LEND"); const int m = e ? std::atoi(e) : 0;
        if (m > 0 && !hs_main_lend_fn && std::getenv("HS_MAIN_LEND_DRY")) hs_main_lend_fn = [](int) {};   /* PC: the choosing code runs, nothing moves */
        return m > 0 && hs_main_lend_fn ? m : 0; }();
    if (!v) return 0;
    static const int ab = [] { const char* e = std::getenv("HS_MAIN_LEND_AB"); return e ? std::atoi(e) : 0; }();
    if (ab <= 0) return v;
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t);
    const int w = (int)((t.QuadPart / f.QuadPart / ab) & 1);            /* window 0 on, 1 off */
    static std::atomic<int> last{-1};
    if (last.exchange(w) != w)
        fprintf(stderr, "[main-lend] %s (so far %lld lends, %.1f ms lent in all)\n", w ? "off" : "on", g_lend_n.load(),
                (double)g_lend_ticks.load() * 1000.0 / (double)f.QuadPart);
    return w ? 0 : v;
}
/* HS_MAIN_LEND=2 (flight 145): the lend goes to the worker the wait is for, not to a fixed one.
 * Flight 141: lending to a fixed worker gave +1.4 FPS; logs 163-166: the drain wait is about as long as
 * the one army3 job of the frame (4.8 ms against a 5.2 ms wait), and the list wait ends with the last of
 * five animation jobs. So: in the drain wait the worker that runs army3 (else the one whose job was
 * claimed last), in the list wait the worker whose job, among those the wait is for, was claimed last.
 * HS_MAIN_LEND_AIM_AB=<secs>: aimed and fixed in turns ("[lend-aim] on|off"). */
uint32_t job_module(uint32_t desc, uint32_t bytes);
extern "C" uintptr_t wwsjob_native_lane_thread(unsigned spu_num);
std::atomic<long long> g_aim_n[2], g_aim_hit[2], g_aim_moved[2], g_aim_army3{0};
std::atomic<long long> g_a3_seen{0}, g_a3_t_seen{0}, g_a3_t_run{0}, g_a3_t_tail{0}, g_a3_none_t{0};
void lend_aim_report();
int lend_aim_on()
{
    static const int ab = [] { const char* e = std::getenv("HS_MAIN_LEND_AIM_AB"); return e ? std::atoi(e) : 0; }();
    if (ab <= 0) return 1;
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t);
    const int w = (int)((t.QuadPart / f.QuadPart / ab) & 1);            /* window 0 aimed, 1 fixed */
    static std::atomic<int> last{-1};
    if (last.exchange(w) != w) { fprintf(stderr, "[lend-aim] %s\n", w ? "off" : "on"); lend_aim_report(); }
    return !w;
}
void lend_aim_report()
{
    LARGE_INTEGER f; QueryPerformanceFrequency(&f);
    const double ms = 1000.0 / (double)f.QuadPart;
    const long long nd = g_aim_n[1].load(), seen = g_a3_seen.load(), none = nd - seen;
    fprintf(stderr, "[lend-aim] list wait: %lld lends, %lld aimed, %lld moved | drain wait: %lld lends, %lld aimed, %lld moved, army3 seen in %lld"
            " (mean ms: lend start to army3 claimed %.2f, army3 running %.2f, army3 done to the wait's end %.2f); without army3: %.2f ms a lend\n",
            g_aim_n[0].load(), g_aim_hit[0].load(), g_aim_moved[0].load(), nd, g_aim_hit[1].load(), g_aim_moved[1].load(), seen,
            seen ? (double)g_a3_t_seen.load() * ms / (double)seen : 0.0, seen ? (double)g_a3_t_run.load() * ms / (double)seen : 0.0,
            seen ? (double)g_a3_t_tail.load() * ms / (double)seen : 0.0, none > 0 ? (double)g_a3_none_t.load() * ms / (double)none : 0.0);
}
/* The lane to lend to: which 0 = list wait (jobs below `target` count), 1 = drain wait (every job counts).
 * Drain wait: army3's lane if it runs now. Otherwise the lane lent to already while its job still counts,
 * else the lane whose job was claimed last. -1 = no lane holds a job the wait is for. */
int lend_pick(uint32_t list, int which, uint32_t target, int cur, bool* is_army3)
{
    int best = -1, army3 = -1; uint32_t best_k = 0; bool cur_ok = false;
    for (int l = 0; l < 5; l++) {
        const uint32_t k = be16(list + 0x14 + 2 * l);
        if (k == 0xFFFF || (which == 0 && k >= target)) continue;
        if (l == cur) cur_ok = true;
        if (best < 0 || k > best_k) { best = l; best_k = k; }
        if (which == 1 && army3 < 0) {
            const uint32_t slot = list + 0x20 + 8 * k, m = job_module(be32(slot + 4), be16(slot));
            if (m && m < 0xF0000000u && be32(m) == 0x4242AE02u) army3 = l;
        }
    }
    *is_army3 = army3 >= 0;
    return army3 >= 0 ? army3 : cur_ok ? cur : best;
}
/* about 0.2 ms of the pause loop below, then a look every ~50 us; HS_MAIN_LEND_SPINS=<n> for tests (a multiple of 256) */
enum { LEND_LOOK = 256 };
const unsigned LEND_SPINS = [] { const char* e = std::getenv("HS_MAIN_LEND_SPINS"); const int n = e ? std::atoi(e) : 0; return n > 0 ? (unsigned)n & ~255u : 1024u; }();
struct Lend {
    bool on = false, aimed = false; long long t0 = 0; int which = 0, lane = -1;
    long long a3_seen = 0, a3_gone = 0;
    static long long now() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
    void begin(int mode, uint32_t list, int which_, uint32_t target) {
        t0 = now(); on = true; which = which_;
        uintptr_t th = 0;
        if (mode >= 2 && lend_aim_on()) {
            aimed = true; g_aim_n[which]++;
            bool a3; lane = lend_pick(list, which, target, -1, &a3);
            if (a3) { a3_seen = t0; g_aim_army3++; }
            if (lane >= 0 && (th = wwsjob_native_lane_thread((unsigned)lane)) != 0) g_aim_hit[which]++;
        }
        hs_main_lend_target = th; hs_main_lend_fn(1);
    }
    /* while lent: follow the job the wait is for (the lane's job ended, or army3 has just been claimed) */
    void look(uint32_t list, uint32_t target) {
        if (!aimed) return;
        bool a3; const int l = lend_pick(list, which, target, lane, &a3);
        if (which == 1) {
            if (a3 && !a3_seen) { a3_seen = now(); g_aim_army3++; }
            else if (!a3 && a3_seen && !a3_gone) a3_gone = now();
        }
        if (l < 0 || l == lane) return;
        const uintptr_t th = wwsjob_native_lane_thread((unsigned)l);
        if (!th) return;
        lane = l; g_aim_moved[which]++;
        hs_main_lend_fn(0); hs_main_lend_target = th; hs_main_lend_fn(1);
    }
    ~Lend() {
        if (!on) return;
        hs_main_lend_fn(0); hs_main_lend_target = 0;
        const long long t = now(); g_lend_n++; g_lend_ticks += t - t0;
        if (aimed && which == 1) {
            if (a3_seen) { g_a3_seen++; g_a3_t_seen += a3_seen - t0; g_a3_t_run += (a3_gone ? a3_gone : t) - a3_seen; g_a3_t_tail += a3_gone ? t - a3_gone : 0; }
            else g_a3_none_t += t - t0;
            if (!(g_aim_n[1].load() & 2047)) lend_aim_report();
        }
    }
};

/* HS_MAIN_JOBS_GROUP (hs_animsplit.cpp): the soldier loop, on this context, will wait for every job below `limit` of this
 * handle's list before it does anything else. Written and read by the one thread that runs the loop. */
struct MainGroup { const ppu_context* ctx; uint32_t handle, limit; } g_mg{};
std::atomic<long long> g_mg_jobs{0}, g_mg_waits{0}, g_mg_bad{0};
long long g_mg_next = 0;
void mg_report()
{
    LARGE_INTEGER f, t; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t);
    if (t.QuadPart < g_mg_next) return;
    if (g_mg_next) std::fprintf(stderr, "[main-group] so far: %lld waits of the soldier loop, %lld jobs of its later lists run by main; "
                                "limit below the wait's own target or past the pushed jobs %lld\n", g_mg_waits.load(), g_mg_jobs.load(), g_mg_bad.load());
    g_mg_next = t.QuadPart + 10 * f.QuadPart;
}

/* func_00CAE0E8's condition, read as it reads it: list = [r3+4]; done =
 * min([list+0x12], [list+0x14..0x1E]) (u16); it returns once r4 <= done. */
void jobwait_pause(const ppu_context* ctx)
{
    const int help = main_jobs();
    const int lend = main_lend(); Lend lent;
    const int helpers = help ? wwsjob_helpers_on() : 0; HelpWait hw;
    const uint32_t h = (uint32_t)ctx->gpr[3], target = (uint32_t)ctx->gpr[4];
    uint32_t group = 0;                                               /* HS_MAIN_JOBS_GROUP: main's own limit in this wait */
    if (help && g_mg.ctx == ctx && g_mg.handle == h) {
        g_mg_waits++;
        if (g_mg.limit < target || g_mg.limit > be16(be32(h + 4) + 0x10)) g_mg_bad++;
        else if (g_mg.limit > target) group = g_mg.limit;
        mg_report();
    }
    for (unsigned spin = 0; spin < (1u << 30); spin++) {
        const uint32_t list = be32(h + 4);
        uint32_t done = be16(list + 0x12);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        for (int i = 0; i < 6; i++) {
            const uint32_t v = be16(list + 0x14 + 2 * i);
            if (v < done) done = v;
        }
        if (target <= done) { if (helpers) wwsjob_helpers_wait_ended(list, target); return; }
        if (helpers) hw.want(list, target | 0x80000000u);          /* bit 31: with WWSJOB_HELPERS_LATER helper threads may take jobs behind the target */
        if (g_cc_on && (spin & 255u) == 255u) core_look(1);
        if (help && wwsjob_native_help(list, target)) continue;   /* ran a job it was waiting for */
        if (group && wwsjob_native_help(list, group)) { g_mg_jobs++; continue; }   /* one the loop waits for next */
        if (lend && spin >= LEND_SPINS) {
            if (spin == LEND_SPINS) lent.begin(lend, list, 0, target);
            else if (!(spin & (LEND_LOOK - 1))) lent.look(list, target);
        }
        for (int k = 0; k < 8; k++) cpu_relax();
    }
}

/* func_00CAE13C's condition, read as it reads it: end = the first command slot from [list+0x10] on whose
 * u16 at +2 is 0; it waits until min([list+0x12], the six lane words) >= end, then reads end again and
 * returns when it has not moved. HS_MAIN_JOBS=2 (fresh-eyes report 12-10, item 1): through that wait main
 * keeps looking for a job to run (flight 137's helper looked once, at the start). It leaves as soon as the
 * condition holds; the lifted function then runs as always and decides for itself. */
/* HS_DRAIN_START=1 (reads only): what lies unclaimed as main's drain wait begins, cloth and other jobs apart, by turn of WWSJOB_HELPERS_EARLY. Every 10 s. */
uint32_t job_module(uint32_t desc, uint32_t bytes);
void drain_start(uint32_t list)
{
    static const int on = flag("HS_DRAIN_START"); if (!on) return;
    static long long n[2], cloth[2], other[2], none[2], next = 0;
    const int s = wwsjob_helpers_early_state() ? 1 : 0; uint32_t c = 0, o = 0;
    for (uint32_t i = be16(list + 0x12), k = 0; k < 1024 && i < 0x10000u; i++, k++) {
        const uint32_t slot = list + 0x20 + 8 * i, ty = be16(slot + 2);
        if (!ty) break;
        if (ty != 1) continue;
        const uint32_t m = job_module(be32(slot + 4), be16(slot));
        if (m && m < 0xF0000000u && be32(m) == 0x43E2EA02u) c++; else o++;
    }
    n[s]++; cloth[s] += c; other[s] += o; none[s] += !c;
    LARGE_INTEGER f, t; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t);
    if (t.QuadPart < next) return;
    if (next) for (int i = 0; i < 2; i++) if (n[i])
        fprintf(stderr, "[drain-start] early help %s: %lld drains, unclaimed as they begin: %.1f cloth, %.1f other; no cloth left in %.0f%%\n", i ? "on" : "off",
                n[i], (double)cloth[i] / (double)n[i], (double)other[i] / (double)n[i], 100.0 * (double)none[i] / (double)n[i]);
    next = t.QuadPart + 10 * f.QuadPart; for (int i = 0; i < 2; i++) n[i] = cloth[i] = other[i] = none[i] = 0;
}
void drain_help(const ppu_context* ctx, int help, int lend)
{
    drain_start(be32((uint32_t)ctx->gpr[3] + 4));
    const uint32_t h = (uint32_t)ctx->gpr[3]; Lend lent;
    const int helpers = help ? wwsjob_helpers_on() : 0; HelpWait hw;
    for (unsigned spin = 0; spin < (1u << 30); spin++) {
        const uint32_t list = be32(h + 4);
        uint32_t end = be16(list + 0x10);
        while (be16(list + 0x20 + 8 * end + 2) != 0 && end < 0x10000u) end++;
        uint32_t done = be16(list + 0x12);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        for (int i = 0; i < 6; i++) {
            const uint32_t v = be16(list + 0x14 + 2 * i);
            if (v < done) done = v;
        }
        if (done >= end) { if (helpers) wwsjob_helpers_wait_ended(list, end); return; }
        if (helpers) hw.want(list, end);
        if (g_cc_on && (spin & 255u) == 255u) core_look(1);
        if (help && wwsjob_native_help(list, 0x10000u)) continue;
        if (lend && spin >= LEND_SPINS) {
            if (spin == LEND_SPINS) lent.begin(lend, list, 1, 0x10000u);
            else if (!(spin & (LEND_LOOK - 1))) lent.look(list, 0x10000u);
        }
        for (int k = 0; k < 8; k++) cpu_relax();
    }
}

/* ---- HS_FRAME_TRACE=<secs> (measures only, off by default; needs WWSJOB_WAITSPLIT=1): every <secs> seconds one frame of a job
 * list is written out event by event (HS_FRAME_TRACE_N=<n>: n frames in a row): each push (index, module, main or another thread,
 * the guest call chain), each of the PPU's two waits (what it covered as it began), each job (runner, claimed, body, end).
 * A frame runs from the first push after the list was reset to the next such push. Outside a traced frame it costs one test per
 * push and wait. In one: a clock reading and a stack walk per push or wait. The jobs' times are the records WWSJOB_WAITSPLIT keeps
 * anyway; they are copied before the new frame's first push and written by a thread of their own. */
uint32_t job_module(uint32_t desc, uint32_t bytes);
struct FtEv { long long t0, t1; int kind; bool main; uint32_t a[8], lr[5]; };   /* 0 push: index, module sig, type, first wait word; 1 list wait, 2 drain wait: target, next, unclaimed, running, done, later, calls */
struct FtJob { uint32_t ix; long long v[5]; };
struct FtFrame {
    std::atomic<int> state{0};                        /* 0 free, 1 being filled, 2 being written */
    std::atomic<int> n{0}; FtEv ev[700]; int nj = 0; FtJob job[1024];
    long long t0 = 0, t1 = 0, copy = 0; uint32_t list = 0, end = 0; unsigned frame = 0; int quick[2] = { 0, 0 };
};
struct FtList { std::atomic<uint32_t> ea{0}; uint32_t last = 0; int left = 0; long long next = 0; std::atomic<FtFrame*> cur{nullptr}; };
FtList g_ftl[2];
FtFrame g_ftf[6];
std::atomic<int> g_ft_live{0};                        /* lists with a frame being traced */
DWORD g_ft_main = 0;
int ft_secs() { static const int v = [] { const char* e = std::getenv("HS_FRAME_TRACE"); const int n = e ? std::atoi(e) : 0; return n > 0 && wwsjob_waitsplit_on() ? n : 0; }(); return v; }
FtList* ft_list(uint32_t ea) {
    for (auto& l : g_ftl) { uint32_t e = l.ea.load(); if (e == ea) return &l; if (!e && l.ea.compare_exchange_strong(e, ea)) return &l; if (e == ea) return &l; }
    return nullptr;
}
void ft_chain(const ppu_context* ctx, uint32_t out[5]) {
    out[0] = (uint32_t)ctx->lr; uint32_t sp = (uint32_t)ctx->gpr[1];
    for (int i = 1; i < 5; i++) {
        out[i] = 0;
        if (sp < 0x10000u || sp >= 0xF0000000u || (sp & 7)) return;
        const uint32_t up = be32(sp + 4);
        if (up <= sp || up - sp > 0x100000u) return;
        out[i] = be32(up + 20); sp = up;
    }
}
DWORD WINAPI ft_write(LPVOID p) {
    FtFrame& f = *(FtFrame*)p;
    const double us = 1e6 / (double)g_freq.QuadPart;
    auto T = [&](long long t) { return t ? (double)(t - f.t0) * us : -1.0; };
    std::string s; char b[400];
    const int n = f.n.load() < 700 ? f.n.load() : 700;
    snprintf(b, sizeof b, "[ft] frame %u list %08X: %d events (%d dropped), %d commands, %.1f us; waits that returned at once: list %d, drain %d; copy %.1f us\n",
             f.frame, f.list, n, f.n.load() - n, f.nj, T(f.t1), f.quick[0], f.quick[1], (double)f.copy * us); s += b;
    for (int i = 0; i < n; i++) {
        const FtEv& e = f.ev[i];
        if (e.kind == 0) snprintf(b, sizeof b, "[ft] P %.1f ix %u %s type %u %s", T(e.t1), e.a[0], e.a[2] == 1 ? wwsjob_module_label(e.a[1]) : "-", e.a[2], e.main ? "main" : "other");
        else snprintf(b, sizeof b, "[ft] W %s %.1f %.1f target %u next %u unclaimed %u running %u done %u later %u %s", e.kind == 1 ? "list" : "drain", T(e.t0), T(e.t1),
                      e.a[0], e.a[1], e.a[2], e.a[3], e.a[4], e.a[5], e.main ? "main" : "other");
        s += b; s += " lr";
        for (int k = 0; k < 5 && e.lr[k]; k++) { snprintf(b, sizeof b, " %08X", e.lr[k]); s += b; }
        s += "\n";
    }
    for (int i = 0; i < f.nj; i++) {
        const FtJob& j = f.job[i];
        if (j.v[4] == 1) snprintf(b, sizeof b, "[ft] B %u %.1f\n", j.ix, T(j.v[0]));
        else snprintf(b, sizeof b, "[ft] J %u %s %lld %.1f %.1f %.1f\n", j.ix, j.v[4] ? wwsjob_module_label((uint32_t)j.v[4]) : "?", j.v[3], T(j.v[0]), T(j.v[1]), T(j.v[2]));
        s += b;
    }
    s += "[ft] end\n";
    fwrite(s.data(), 1, s.size(), stderr);
    f.state = 0;
    return 0;
}
/* ---- HS_HK_TRACE=<ms> (measures only, off by default; needs HS_FRAME_TRACE): whenever HS_FRAME_TRACE starts a traced frame, the
 * event trace of ps3_ftrace.h (Havok tasks and their reservation spins, the wake delay, main's world step, job loop and system calls)
 * records for <ms> milliseconds and is written out as "[hkt]" lines. A thread of its own opens, closes and writes: a dump on a game
 * thread froze flight 107 for 1.4 s. Between windows the trace reads as off, so its hooks cost one load. Not together with PS3_FTRACE.
 * Lines: kind who a b t0 t1, us from the window's start (the kinds: ps3_ftrace.h, 21-27 at their hooks). */
std::atomic<int> g_hkt_go{0};
unsigned g_hkt_frame = 0; uint64_t g_hkt_req = 0;
int hkt_ms() { static const int v = [] { const char* e = std::getenv("HS_HK_TRACE"); const int n = e ? std::atoi(e) : 0; return n > 0 && !std::getenv("PS3_FTRACE") ? (n > 500 ? 500 : n) : 0; }(); return v; }
DWORD WINAPI hkt_thread(LPVOID) {
    ps3_thread_name("hk trace");                          /* named: the PS5 keeps named threads off main's and the mixer's cores */
    ps3_ft_state* s = &g_ps3_ft;
    (void)ps3_ft_on();                                    /* PS3_FTRACE is not set: this settles the state at 3, off */
    const uint32_t cap = 32768;
    s->buf = (ps3_ft_rec*)calloc(cap, sizeof(ps3_ft_rec));
    if (!s->buf) { fprintf(stderr, "[hkt] no memory\n"); return 0; }
    s->cap = cap; s->min = 2000; s->merge = 300000; s->trig_len = 0; s->dumped = 1; s->start = 0; s->end = ~0ull;   /* end: a span never triggers the dump */
    fprintf(stderr, "[hkt] HS_HK_TRACE: %d ms with each traced frame\n", hkt_ms());
    for (;;) {
        if (!g_hkt_go.exchange(0)) { Sleep(1); continue; }
        memset(s->us, 0, sizeof s->us);
        s->n = 0; s->dropped = 0; s->base = ps3_ft_now(); s->start = s->base;
        __atomic_store_n(&s->on, 2, __ATOMIC_RELEASE);
        Sleep((DWORD)hkt_ms());
        __atomic_store_n(&s->on, 3, __ATOMIC_RELEASE);
        const uint64_t t1 = ps3_ft_now();
        Sleep(20);                                        /* a writer that had already claimed its slot fills it */
        const uint32_t n = s->n < cap ? s->n : cap;
        std::string o; char b[160];
        snprintf(b, sizeof b, "[hkt] frame %u: %.1f us, %u spans, %u dropped; opened %.1f us after the traced frame began\n", g_hkt_frame, (double)(t1 - s->base) / 1e3, n, s->dropped, (double)(s->base - g_hkt_req) / 1e3); o += b;
        for (uint32_t i = 0; i < n; i++) {
            const ps3_ft_rec& r = s->buf[i];
            if (!r.kind || r.kind == 20 || r.kind == PS3_FT_SPU_BUSY || r.kind == PS3_FT_SPU_WAIT || r.kind == PS3_FT_HLE) continue;   /* the job workers: HS_FRAME_TRACE has them */
            snprintf(b, sizeof b, "[hkt] %u %u %x %x %.1f %.1f\n", r.kind, r.who, r.a, r.b, ((double)r.t0 - (double)s->base) / 1e3, ((double)r.t1 - (double)s->base) / 1e3); o += b;
        }
        o += "[hkt] end\n";
        fwrite(o.data(), 1, o.size(), stderr);
        memset(s->buf, 0, (size_t)n * sizeof(ps3_ft_rec));
    }
}
void hkt_open(unsigned frame) {
    if (!hkt_ms()) return;
    static std::atomic<int> once{0};
    if (!once.exchange(1)) { HANDLE h = CreateThread(nullptr, 1u << 20, hkt_thread, nullptr, 0, nullptr); if (h) CloseHandle(h); }
    g_hkt_frame = frame; g_hkt_req = ps3_ft_now(); g_hkt_go = 1;
}

/* a push is about to happen: was the list reset since the last one? then the frame before is over and a new one starts */
void ft_before_push(ppu_context* ctx) {
    const uint32_t list = be32((uint32_t)ctx->gpr[4] + 4);
    if (!list || list >= 0xF0000000u) return;
    FtList* l = ft_list(list); if (!l) return;
    const uint32_t pushed = be16(list + 0x10);
    if (pushed >= l->last && pushed) { l->last = pushed; return; }
    if (pushed == 0 && l->last == 0) return;          /* another push of the same moment has done this */
    const uint32_t end = l->last + 64; l->last = pushed;
    const long long t = now_ticks();
    if (FtFrame* f = l->cur.exchange(nullptr)) {
        g_ft_live--; f->t1 = t; f->nj = 0; f->end = end;
        for (uint32_t i = end > 1024 ? end - 1024 : 0; i < end && f->nj < 1024; i++) {
            FtJob& j = f->job[f->nj];
            if (wwsjob_waitsplit_rec(list, i, j.v) && j.v[0] >= f->t0) { j.ix = i; f->nj++; }
        }
        f->copy = now_ticks() - t; f->state = 2;
        HANDLE h = CreateThread(nullptr, 1u << 20, ft_write, f, 0, nullptr);
        if (h) CloseHandle(h); else f->state = 0;
    }
    static const int nf = [] { const char* e = std::getenv("HS_FRAME_TRACE_N"); const int n = e ? std::atoi(e) : 1; return n < 1 ? 1 : n > 5 ? 5 : n; }();
    if (t >= l->next) { if (l->next) l->left = nf; l->next = t + ft_secs() * g_freq.QuadPart; }
    if (l->left <= 0) return;
    l->left--;
    for (auto& f : g_ftf) {
        int z = 0; if (!f.state.compare_exchange_strong(z, 1)) continue;
        f.n = 0; f.nj = 0; f.t0 = now_ticks(); f.list = list; f.frame = cellGcm_flip_request_count(); f.quick[0] = f.quick[1] = 0;
        l->cur = &f; g_ft_live++;
        hkt_open(f.frame);
        return;
    }
}
void ft_after_push(ppu_context* ctx) {
    const uint32_t list = be32((uint32_t)ctx->gpr[4] + 4);
    FtList* l = ft_list(list); FtFrame* f = l ? l->cur.load() : nullptr; if (!f) return;
    const int i = f->n++; if (i >= 700) return;
    FtEv& e = f->ev[i]; const uint32_t hi = (uint32_t)(ctx->gpr[5] >> 32), ea = (uint32_t)ctx->gpr[5];
    e.t0 = e.t1 = now_ticks(); e.kind = 0; e.main = GetCurrentThreadId() == g_ft_main;
    e.a[0] = ((uint32_t)ctx->gpr[10] & 0xFFFF) - 1; e.a[2] = hi & 0xFFFF; e.a[1] = 0;
    if (e.a[2] == 1) { const uint32_t m = job_module(ea, hi >> 16); e.a[1] = m && m < 0xF0000000u ? be32(m) : 0; }
    ft_chain(ctx, e.lr);
}
/* the animation lists come through func_00B45E04, which pushes by its own copy of the push code: hs_animsplit.cpp tells of those.
 * `ctx` as at func_00B45E04's entry (r3 = record; `owner` = the list object: r5, or the batch in r4); the handle it leaves in the record holds index + 1 */
void ft_anim_push(ppu_context* ctx, uint32_t rec, uint32_t owner, int after) {
    if (!after) { const uint64_t r4 = ctx->gpr[4]; ctx->gpr[4] = owner; ft_before_push(ctx); ctx->gpr[4] = r4; return; }
    const uint32_t list = be32(owner + 4);
    FtList* l = ft_list(list); FtFrame* f = l ? l->cur.load() : nullptr; if (!f) return;
    const int i = f->n++; if (i >= 700) return;
    FtEv& e = f->ev[i];
    e.t0 = e.t1 = now_ticks(); e.kind = 0; e.main = GetCurrentThreadId() == g_ft_main;
    e.a[0] = (uint32_t)be16(rec + 0x160) - 1; e.a[2] = 1; e.a[1] = 0x42D88E02u;
    ft_chain(ctx, e.lr);
}
thread_local FtEv t_ft; thread_local bool t_ft_on = false; thread_local uint32_t t_ft_list = 0;
void ft_wait(int which, int after, ppu_context* ctx) {
    if (!after) {
        t_ft_on = false;
        g_ft_main = GetCurrentThreadId();                 /* (both waits are the main thread's; the log's "other" would show if not) */
        if (!g_ft_live.load()) return;
        const uint32_t list = be32((uint32_t)ctx->gpr[3] + 4);
        FtList* l = ft_list(list); FtFrame* f = l ? l->cur.load() : nullptr; if (!f) return;
        uint32_t end = be16(list + 0x10); while (end < 0x10000u && be16(list + 0x20 + 8 * end + 2) != 0) end++;
        const uint32_t target = which ? end : (uint32_t)ctx->gpr[4], next = be16(list + 0x12);
        t_ft.kind = which ? 2 : 1; t_ft.t0 = now_ticks(); t_ft.main = true;
        uint32_t run = 0, done = 0, un = 0; long long v[5];
        for (uint32_t i = target > 1024 ? target - 1024 : 0; i < target; i++) {
            if (i >= next) { if (be16(list + 0x20 + 8 * i + 2) == 1) un++; }
            else if (wwsjob_waitsplit_rec(list, i, v) && v[0] >= f->t0 && v[4] != 1) { if (v[2]) done++; else run++; }
        }
        t_ft.a[0] = target; t_ft.a[1] = next; t_ft.a[2] = un; t_ft.a[3] = run; t_ft.a[4] = done; t_ft.a[5] = end > (target > next ? target : next) ? end - (target > next ? target : next) : 0;
        ft_chain(ctx, t_ft.lr); t_ft_list = list; t_ft_on = true;
        return;
    }
    if (!t_ft_on) return;
    t_ft_on = false; t_ft.t1 = now_ticks();
    FtList* l = ft_list(t_ft_list); FtFrame* f = l ? l->cur.load() : nullptr; if (!f) return;
    if (!t_ft.a[2] && !t_ft.a[3]) { f->quick[t_ft.kind - 1]++; return; }
    const int i = f->n++; if (i < 700) f->ev[i] = t_ft;
}

/* ---- job-list waits ---- */
struct WaitAcc { std::atomic<long long> calls{0}, waited{0}, ticks{0}; };
WaitAcc g_wait[2];
thread_local long long t_wait_t0;
std::atomic<long long> g_wait_last{0};

/* A job's module EA: the first load command (type (w0 >> 9) & 7 == 2) among
 * the descriptor's 8-byte commands. anim declares two buffer sets first, so
 * its module sits at +20, not +12 (docs/wws_job_manager.md). */
uint32_t job_module(uint32_t desc, uint32_t bytes) {
    if (!desc) return 0;
    for (uint32_t o = 0; o + 8 <= bytes && o < 256; o += 8)
        if (((be32(desc + o) >> 9) & 7) == 2) return be32(desc + o + 4);
    return 0;
}

/* HS_CLIP_SPIN (opt-in, 2026-12-13; off unless set): the render preparation's culling spin.
 *
 * func_0078DD30 keeps up to five culling (clipper) jobs in flight: it fills a free slot with up to 63
 * render objects and publishes a job, then asks func_00CADCC8(handle, target) for every busy slot.
 * That function never waits: it returns 1 once target <= min([list+0x12], the six lane words), list =
 * [handle+4], which is func_00CAE0E8's condition read once. A slot that answers 1 has its results taken
 * and is free again; the function returns only when every object was handed out and all five slots are
 * free. With nothing finished the loop goes round and round over the busy slots: PS5 log 211 (5-1) has
 * 3.9% of main's samples in func_00CADCC8, about 1.45 ms a frame, and neither HS_MAIN_JOBS nor
 * HS_MAIN_LEND reaches it (they live in the hooks of 0xCAE0E8 / 0xCAE13C).
 *
 * The hook is func_00CADCC8's "after" call from that one call site (lr 0x0078E078). The lifted function
 * has run and answered; nothing it left is changed. After HS_CLIP_SPIN_FAILS answers of 0 in a row
 * (default 10: every busy slot was asked at least twice since the last 1) main is only waiting, and then
 *   =1  it runs the next unclaimed job of that list itself (wwsjob_native_help, limit = the target just
 *       asked for: a job this very spin cannot end without; the caller cannot leave before every slot
 *       has answered 1). Only when that job is a culling job (module 42DDB402), so main is never held
 *       longer than one short job while finished slots wait for it; HS_CLIP_SPIN_ANY=1 takes any job
 *       below the target. After a job the count starts over, so every slot is asked again first.
 *   =2  the same, and after about 0.2 ms without a 1 main's core is lent to a job worker until the
 *       next 1 (hs_main_lend_fn, as HS_MAIN_LEND; PS5 only).
 *   =3  the lend alone.
 * Scheduling only: a job runs on a private context exactly as on a worker, and which runner takes a job
 * is not something the game can see. HS_CLIP_SPIN_AB=<secs>: on and off in turns ("[clip-spin] on|off"),
 * read once per spin, never per poll. "[clip-spin] 10 s:" counts the spins, the jobs main ran, the lends. */
/* read at the first poll, not at load: the PS5 title puts hs-env.txt into the environment after static initialisation */
inline int clip_spin_v()
{
    static const int v = [] { const char* e = std::getenv("HS_CLIP_SPIN"); const int n = e ? std::atoi(e) : 0; return n > 0 && n <= 3 ? n : 0; }();
    return v;
}
int clip_spin_mode()
{
    const int g_cs_v = clip_spin_v();
    static const int ab = [] { const char* e = std::getenv("HS_CLIP_SPIN_AB"); return e ? std::atoi(e) : 0; }();
    static const bool said = (fprintf(stderr, "[clip-spin] HS_CLIP_SPIN=%d: in the culling spin main %s%s%s\n", g_cs_v,
                                      g_cs_v != 3 ? "runs queued jobs" : "", g_cs_v == 2 ? " and " : "", g_cs_v >= 2 ? "lends its core" : ""), true);
    (void)said;
    if (ab <= 0) return g_cs_v;
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t);
    const int w = (int)((t.QuadPart / f.QuadPart / ab) & 1);            /* window 0 on, 1 off */
    static int last = -1;
    if (last != w) { last = w; fprintf(stderr, "[clip-spin] %s\n", w ? "off" : "on"); }
    return w ? 0 : g_cs_v;
}
/* Called after every func_00CADCC8 while HS_CLIP_SPIN is set. One thread only (the first to ask from the
 * render preparation: the game's main thread), so the state is plain statics. After the lifted body:
 * r3 = its answer, r10 = the list ([handle+4]), r8 = the target (its copy of r4); only read here. */
void clip_spin_after(const ppu_context* ctx)
{
    static const ppu_context* owner = nullptr;
    static const unsigned kFails = [] { const char* e = std::getenv("HS_CLIP_SPIN_FAILS"); const int n = e ? std::atoi(e) : 0; return n > 0 ? (unsigned)n : 10u; }();
    static const int any = flag("HS_CLIP_SPIN_ANY");
    static const bool dry = (!hs_main_lend_fn && std::getenv("HS_MAIN_LEND_DRY") ? (hs_main_lend_fn = [](int) {}, true) : false);   /* PC: as HS_MAIN_LEND */
    (void)dry;
    static unsigned fails = 0, polls = 0;
    static int mode = 0; static bool open = false, lent = false;
    static long long t0 = 0, t_wait = 0, next_report = 0;
    static long long n_spins = 0, n_ticks = 0, n_jobs = 0, n_lends = 0, n_polls = 0;
    if (__builtin_expect(owner != ctx, 0)) { if (owner) return; owner = ctx; }
    if (ctx->gpr[3] != 0) {                           /* a slot has finished: main has work again */
        fails = 0;
        if (!open) return;
        open = false;
        if (lent) { lent = false; hs_main_lend_fn(0); }
        const long long now = now_ticks();
        n_spins++; n_ticks += now - t0; n_polls += polls;
        if (!next_report) next_report = now + 10 * g_freq.QuadPart;
        else if (now >= next_report) {
            next_report = now + 10 * g_freq.QuadPart;
            fprintf(stderr, "[clip-spin] 10 s: %lld spins (mean %.1f us, %.0f polls), %lld jobs run by main in them, %lld lends\n",
                    n_spins, n_spins ? (double)n_ticks * 1e6 / (double)g_freq.QuadPart / (double)n_spins : 0.0,
                    n_spins ? (double)n_polls / (double)n_spins : 0.0, n_jobs, n_lends);
            n_spins = n_ticks = n_jobs = n_lends = n_polls = 0;
        }
        return;
    }
    if (++fails < kFails) return;
    if (!open) {                                      /* a spin begins: the switch is read here, once */
        if (fails != kFails) return;                  /* an off turn's spin: nothing until the next 1 */
        mode = clip_spin_mode();
        if (!mode) return;
        open = true; polls = 0; t0 = t_wait = now_ticks();
    }
    polls++;
    if (mode != 3) {
        const uint32_t list = (uint32_t)ctx->gpr[10], target = (uint32_t)ctx->gpr[8];
        const uint32_t next = be32(list + 0x10) & 0xFFFFu;
        if (next < target) {
            const uint32_t slot = list + 0x20 + 8 * next;
            bool take = be16(slot + 2) == 1;
            if (take && !any) { const uint32_t m = job_module(be32(slot + 4), be16(slot)); take = m && m < 0xF0000000u && be32(m) == 0x42DDB402u; }
            if (take && wwsjob_native_help(list, target)) {
                n_jobs++; fails = 0;                  /* every slot is asked again before the next job */
                if (mode == 2 && !lent) t_wait = now_ticks();
                return;
            }
        }
    }
    if (mode >= 2 && !lent && hs_main_lend_fn && !(polls & 63u) && now_ticks() - t_wait >= g_freq.QuadPart / 5000) {
        lent = true; n_lends++;
        hs_main_lend_target = 0; hs_main_lend_fn(1);
    }
}
/* HS_JOBPROF=2: for the first long waits, the lanes as the wait began (the
 * wait ends when the target <= min(+0x12, lanes +0x14..+0x1E)). */
thread_local uint16_t t_lanes[7]; thread_local uint32_t t_target;
/* HS_JOBPROF=3: the SPU side as each wait begins -- how many SPU lanes hold a
 * running job, and how many published jobs nobody has claimed yet -- and the
 * wait time that followed, summed per (busy lanes, unclaimed) bucket.
 * Unclaimed jobs with idle lanes = the workers were not there to take them
 * (hand-off latency); all lanes busy = SPU throughput. Every 2 s, [jobstate]. */
thread_local int t_bucket = -1;
thread_local uint32_t t_ws_list = 0, t_ws_target = 0; /* WWSJOB_WAITSPLIT: the list and the first index the wait is not for */
std::atomic<long long> g_bk_ticks[2][7][4], g_bk_n[2][7][4];
int job_state_bucket(uint32_t handle) {
    const uint32_t list = be32(handle + 4);
    if (!list || list >= 0xF0000000u) return -1;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    const uint32_t next = be16(list + 0x12);
    int busy = 0;
    for (int l = 0; l < 6; l++) if (be16(list + 0x14 + 2 * l) != 0xFFFF) busy++;
    int un = 0;
    for (uint32_t k = next; k < next + 64 && k < 0x10000; k++) {
        if (!be16(list + 0x20 + 8 * k + 2)) break;   /* an empty slot ends the published run */
        un++;
    }
    return busy * 4 + (un == 0 ? 0 : un <= 2 ? 1 : un <= 8 ? 2 : 3);
}
/* HS_JOBPROF=3, part two ([jobwho]): WHICH jobs were running while main
 * waited. Flight 120 showed two shapes: 2-10 waits with one lane busy and
 * nothing queued (a straggler), the prologue with all five lanes busy and
 * jobs queued (throughput). Each wait's time goes to the modules of the jobs
 * in the busy lanes as it began (split evenly), under its shape: straggler
 * (1 busy, 0 queued), full (5+ busy), other. Every 2 s, ms/s per module. */
extern "C" const char* wwsjob_module_label(uint32_t sig);
thread_local uint32_t t_sigs[6]; thread_local int t_nsig = 0, t_cls = -1;
struct WhoAcc { std::atomic<uint32_t> sig{0}; std::atomic<long long> ticks[3]; };
WhoAcc g_who[32];
void who_add(uint32_t sig, int cls, long long dt) {
    for (int i = 0; i < 32; i++) {
        uint32_t cur = g_who[i].sig.load();
        if (!cur) { uint32_t z = 0; if (g_who[i].sig.compare_exchange_strong(z, sig)) cur = sig; else cur = z; }
        if (cur == sig) { g_who[i].ticks[cls] += dt; return; }
    }
}
void job_state_who(uint32_t handle, int bucket) {
    t_nsig = 0; t_cls = -1;
    const uint32_t list = be32(handle + 4);
    if (!list || list >= 0xF0000000u || bucket < 0) return;
    const int busy = bucket / 4, q = bucket % 4;
    t_cls = (busy == 1 && q == 0) ? 0 : busy >= 5 ? 1 : 2;
    for (int l = 0; l < 6; l++) {
        const uint32_t k = be16(list + 0x14 + 2 * l);
        if (k == 0xFFFF) continue;
        const uint32_t slot = list + 0x20 + 8 * k, m = job_module(be32(slot + 4), be16(slot));
        t_sigs[t_nsig++] = m ? be32(m) : 1;
    }
}
/* HS_JOBPROF=3, part three ([animwait]): the list wait is held open by the long animation job that ends
 * last. For each list wait of 1 ms or more that such a job ended in: was that job claimed before the wait
 * began (it only had to finish) or after (it sat published while main already waited: hand-off), how long
 * its staging and its run took, and how long after its end the wait ended. Every 2 s. */
extern "C" int wwsjob_long_anim_last(long long t0, long long t1, long long out[3]);
struct AnimWait { std::atomic<long long> n_before{0}, wait_before{0}, n_after{0}, wait_after{0}, late{0}, late_max{0},
                  stage{0}, run{0}, tail{0}, h[5]; };
AnimWait g_aw;
std::atomic<int> g_lane_dumps{0};
void wait_report(double sec, int level);
void wait_hook(int which, int after, ppu_context* ctx, int level) {
    if (!after) {
        if (wwsjob_helpers_on()) {                    /* WWSJOB_HELPERS_AB: each turn's figures by themselves */
            wwsjob_helpers_turn();
            static std::atomic<int> s_ep{0};
            const int ep = wwsjob_helpers_epoch(); int was = s_ep.load();
            if (ep != was && s_ep.compare_exchange_strong(was, ep)) {
                const long long t = now_ticks(), last = g_wait_last.exchange(t);
                if (last && t > last) { fprintf(stderr, "[jobwait] end of a helper turn, %.2f s:\n", double(t - last) / g_freq.QuadPart); wait_report(double(t - last) / g_freq.QuadPart, level); }
            }
        }
        if (level >= 3) { g_cc_on = true; core_look(0); }
        t_ws_list = 0;
        if (level >= 3 && wwsjob_waitsplit_on()) {
            const uint32_t list = be32((uint32_t)ctx->gpr[3] + 4);
            uint32_t end = (uint32_t)ctx->gpr[4];
            if (list && list < 0xF0000000u) {
                if (which == 1) { end = be16(list + 0x10); while (end < 0x10000u && be16(list + 0x20 + 8 * end + 2) != 0) end++; }
                t_ws_list = list; t_ws_target = end;
            }
        }
        t_wait_t0 = now_ticks();
        if (level >= 3) { t_bucket = job_state_bucket((uint32_t)ctx->gpr[3]); job_state_who((uint32_t)ctx->gpr[3], t_bucket); }
        if (level >= 2 && which == 0) {
            const uint32_t base = be32((uint32_t)ctx->gpr[3] + 4);
            for (int i = 0; i < 7; i++) t_lanes[i] = be16(base + 0x12 + 2 * i);
            t_target = (uint32_t)ctx->gpr[4];
        }
        return;
    }
    const long long t = now_ticks(), dt = t - t_wait_t0;
    if (t_ws_list && dt * 1000000 / g_freq.QuadPart > 2) wwsjob_waitsplit_wait(which, t_ws_list, t_ws_target, t_wait_t0, t);
    static const long long lanes_after = [] { const char* e = std::getenv("HS_LANES_AFTER"); return e ? std::atoll(e) : 0LL; }();
    static const long long t_start = now_ticks();
    if (level >= 2 && which == 0 && dt * 1000000 / g_freq.QuadPart > 300 &&
        (t - t_start) >= lanes_after * g_freq.QuadPart && g_lane_dumps.fetch_add(1) < 400) {
        /* each in-flight job: index:descriptor bytes/module EA (the module is the
         * descriptor's first load) */
        const uint32_t base = be32((uint32_t)ctx->gpr[3] + 4);
        char jobs[256]; int n = 0;
        for (int l = 1; l < 7 && n < 200; l++) {
            const uint32_t k = t_lanes[l];
            if (k == 0xFFFF) continue;
            const uint32_t slot = base + 0x20 + 8 * k, desc = be32(slot + 4);
            { const uint32_t m = job_module(desc, be16(slot));
              n += snprintf(jobs + n, sizeof jobs - n, " %u:%u/%08X=%08X", k, be16(slot), m, m ? be32(m) : 0); }
        }
        jobs[n] = 0;
        fprintf(stderr, "[lanes] wait %lld us target %u: head %u in flight%s\n",
                dt * 1000000 / g_freq.QuadPart, t_target, t_lanes[0], jobs);
    }
    if (ps3_ft_on())
        ps3_ft_span(20, 0xA0u + (uint32_t)which, (uint32_t)which, 0,
                    (uint64_t)((double)t_wait_t0 * 1e9 / (double)g_freq.QuadPart),
                    (uint64_t)((double)t * 1e9 / (double)g_freq.QuadPart));
    /* [maincpu]: the main guest thread's own CPU time, ~every 2 s. Unlike FPS
     * it barely moves with what the fight does, so a 2-3% codegen change
     * shows in one flight (ms/s divided by that window's FPS = CPU ms/frame). */
    if (ctx->thread_id == 1) {
        static long long c_t = 0; static unsigned long long c_cpu = 0;
        if (!c_t || t - c_t >= 2 * g_freq.QuadPart) {
            FILETIME cr, ex, k, u;
            GetThreadTimes(GetCurrentThread(), &cr, &ex, &k, &u);
            const unsigned long long cpu =
                (((unsigned long long)k.dwHighDateTime << 32) | k.dwLowDateTime) +
                (((unsigned long long)u.dwHighDateTime << 32) | u.dwLowDateTime);
            if (c_t)
                fprintf(stderr, "[maincpu] %.1f ms/s\n",
                        (cpu - c_cpu) / 1e4 / (double(t - c_t) / g_freq.QuadPart));
            c_t = t; c_cpu = cpu;
        }
    }
    if (level >= 3 && which == 0 && dt * 1000 >= g_freq.QuadPart) {
        long long r[3];
        if (wwsjob_long_anim_last(t_wait_t0, t, r)) {
            const long long late = r[0] - t_wait_t0;
            if (late <= 0) { g_aw.n_before++; g_aw.wait_before += dt; }
            else {
                g_aw.n_after++; g_aw.wait_after += dt; g_aw.late += late;
                if (late > g_aw.late_max.load()) g_aw.late_max = late;
                const double us = (double)late * 1e6 / (double)g_freq.QuadPart;
                g_aw.h[us < 100 ? 0 : us < 500 ? 1 : us < 1000 ? 2 : us < 2000 ? 3 : 4]++;
            }
            g_aw.stage += r[1] - r[0]; g_aw.run += r[2] - r[1]; g_aw.tail += t - r[2];
        }
    }
    if (level >= 3 && t_bucket >= 0 && t_bucket < 28) {
        g_bk_ticks[which][t_bucket / 4][t_bucket % 4] += dt;
        g_bk_n[which][t_bucket / 4][t_bucket % 4]++;
        t_bucket = -1;
        if (t_cls >= 0 && t_nsig) for (int i = 0; i < t_nsig; i++) who_add(t_sigs[i], t_cls, dt / t_nsig);
        t_cls = -1; t_nsig = 0;
    }
    WaitAcc& a = g_wait[which];
    a.calls++; a.ticks += dt;
    if (dt * 1000000 / g_freq.QuadPart > 2) a.waited++;
    long long last = g_wait_last.load();
    if (!last) { g_wait_last = t; return; }
    if (t - last < 2 * g_freq.QuadPart || !g_wait_last.compare_exchange_strong(last, t)) return;
    wait_report(double(t - last) / g_freq.QuadPart, level);
}
void wait_report(double sec, int level) {
    if (level >= 3) wwsjob_waitsplit_report(sec);
    if (level >= 3) {
        char line[400]; int n = snprintf(line, sizeof line, "[jobcores] mean cores with 0/1/2 siblings in a job, helping threads in one:");
        for (int w = 0; w < 2; w++) {
            long long v[5]; for (int i = 0; i < 5; i++) v[i] = g_cc[w][i].exchange(0);
            if (v[0]) n += snprintf(line + n, sizeof line - n, " %s %.2f/%.2f/%.2f, %.2f (%lld looks);", w ? "while waiting" : "as a wait begins",
                                    (double)v[1] / v[0], (double)v[2] / v[0], (double)v[3] / v[0], (double)v[4] / v[0], v[0]);
        }
        fprintf(stderr, "%s\n", line);
    }
    for (int w = 0; w < 2; w++) {
        WaitAcc& b = g_wait[w];
        const long long c = b.calls.exchange(0), wt = b.waited.exchange(0), tk = b.ticks.exchange(0);
        const double ms = 1000.0 * tk / g_freq.QuadPart;
        fprintf(stderr, "[jobwait] %s: %.0f calls/s, %.0f waited/s, mean %.1f us, %.0f ms/s\n",
                w ? "func_00CAE13C" : "func_00CAE0E8", c / sec, wt / sec, c ? 1000.0 * ms / c : 0.0, ms / sec);
    }
    if (level >= 3) {
        const long long nb = g_aw.n_before.exchange(0), na = g_aw.n_after.exchange(0), wb = g_aw.wait_before.exchange(0),
                        wa = g_aw.wait_after.exchange(0), lt = g_aw.late.exchange(0), lm = g_aw.late_max.exchange(0),
                        sg = g_aw.stage.exchange(0), rn = g_aw.run.exchange(0), tl = g_aw.tail.exchange(0);
        long long h[5]; for (int i = 0; i < 5; i++) h[i] = g_aw.h[i].exchange(0);
        const double ms = 1000.0 / (double)g_freq.QuadPart;
        if (nb + na)
            fprintf(stderr, "[animwait] list waits of 1 ms+ held by a long anim job: %lld a second; its claim came before the wait began in %lld (wait mean %.2f ms), "
                            "after in %lld (wait mean %.2f ms; claimed %.2f ms into the wait on average, max %.2f; by ms <0.1 <0.5 <1 <2 2+: %lld %lld %lld %lld %lld); "
                            "that job: staging %.2f ms, run %.2f ms, its end to the wait's end %.2f ms\n",
                    (long long)((nb + na) / sec + 0.5), nb, nb ? wb * ms / nb : 0.0, na, na ? wa * ms / na : 0.0, na ? lt * ms / na : 0.0, lm * ms,
                    h[0], h[1], h[2], h[3], h[4], sg * ms / (nb + na), rn * ms / (nb + na), tl * ms / (nb + na));
    }
    if (level >= 3)
        for (int w = 0; w < 2; w++) {
            char line[1024]; int n = snprintf(line, sizeof line, "[jobstate] %s ms/s,waits/s by busy lanes x unclaimed (0|1-2|3-8|9+):",
                                               w ? "13C" : "0E8");
            for (int b2 = 0; b2 < 7; b2++) {
                long long any = 0;
                for (int u = 0; u < 4; u++) any += g_bk_n[w][b2][u].load();
                if (!any) continue;
                n += snprintf(line + n, sizeof line - n, " | %d busy:", b2);
                for (int u = 0; u < 4; u++) {
                    const long long tk = g_bk_ticks[w][b2][u].exchange(0), cnt = g_bk_n[w][b2][u].exchange(0);
                    n += snprintf(line + n, sizeof line - n, " %.1f,%lld", 1000.0 * tk / g_freq.QuadPart / sec, (long long)(cnt / sec));
                }
            }
            fprintf(stderr, "%s\n", line);
        }
    if (level >= 3) {
        static const char* cname[3] = {"straggler(1 busy,0 queued)", "full(5 busy)", "other"};
        for (int c = 0; c < 3; c++) {
            char line[1024]; int n = snprintf(line, sizeof line, "[jobwho] %s ms/s:", cname[c]);
            for (int i = 0; i < 32; i++) {
                const uint32_t sig = g_who[i].sig.load(); if (!sig) break;
                const double ms = 1000.0 * g_who[i].ticks[c].exchange(0) / g_freq.QuadPart / sec;
                if (ms >= 0.5 && n < (int)sizeof line - 64) {
                    const char* lb = sig > 1 ? wwsjob_module_label(sig) : "nomodule";
                    n += snprintf(line + n, sizeof line - n, " %s %08X=%.1f", lb ? lb : "?", sig, ms);
                }
            }
            fprintf(stderr, "%s\n", line);
        }
    }
}

/* ---- job-list publishes ---- */
std::mutex g_obs_mu;
std::map<uint32_t, uint64_t> g_obs_lists;            // list base -> commands
std::map<uint32_t, uint64_t> g_obs_classes;          // command high word -> commands
std::map<uint32_t, uint64_t> g_obs_seen;             // classes already dumped
long long g_obs_last = 0;

void obs_publish(ppu_context* ctx, int typed) {
    const uint32_t list = be32((uint32_t)ctx->gpr[4] + 4);
    const uint64_t cmd = typed ? 0 : ctx->gpr[5];
    const uint32_t cls = typed ? 0xFFFFFFFFu : (uint32_t)(cmd >> 32);
    std::lock_guard<std::mutex> lk(g_obs_mu);
    g_obs_lists[list]++;
    g_obs_classes[cls]++;
    if (!g_obs_seen.count(cls)) {
        g_obs_seen[cls] = 1;
        const uint32_t ea = (uint32_t)cmd;
        fprintf(stderr, "[jobobs] new class hi=0x%08X list=0x%08X cmd=0x%016llX lr=0x%08X%s",
                cls, list, (unsigned long long)cmd, (uint32_t)ctx->lr, typed ? " (typed publish)" : "");
        if (!typed && ea >= 0x10000 && ea < 0xF0000000u) {
            fprintf(stderr, "\n[jobobs]   @0x%08X:", ea & ~0xFu);
            for (int i = 0; i < 128; i += 4) {
                if (i % 32 == 0) fprintf(stderr, "\n[jobobs]    ");
                fprintf(stderr, " %08X", be32((ea & ~0xFu) + i));
            }
        }
        fprintf(stderr, "\n");
    }
    const long long t = now_ticks();
    if (!g_obs_last) g_obs_last = t;
    if (t - g_obs_last >= 2 * g_freq.QuadPart) {
        const double sec = double(t - g_obs_last) / g_freq.QuadPart;
        fprintf(stderr, "[jobobs] per second:");
        for (auto& kv : g_obs_lists) fprintf(stderr, " list 0x%08X %.0f;", kv.first, kv.second / sec);
        fprintf(stderr, " classes:");
        for (auto& kv : g_obs_classes) fprintf(stderr, " %08X=%.0f", kv.first, kv.second / sec);
        fprintf(stderr, "\n");
        g_obs_lists.clear(); g_obs_classes.clear(); g_obs_last = t;
    }
}
}  // namespace

/* the game main thread (it runs the physics step): for HS_PROF_GSTACK (hs_prof.cpp) */
extern "C" void* volatile g_hs_main_ctx = nullptr;
#ifndef _WIN32
extern "C" void ps3_prof_gstack_set(void* ctx);   /* SDK runtime/platform/thread_place.c */
#endif
extern "C" void hs_pn_main_tick(void); extern "C" void hs_pn_main_is(ppu_context* ctx);   /* hs_pn.cpp */
extern "C" volatile unsigned long g_hs_main_tid = 0;
/* HS_HK_MODE=<0|1> (2026-12-07, docs/perf_assessment_2026-12-07.md 'Evening update', finding 1):
 * let the main thread take Havok's SPU jobs while it waits in the physics step.
 * The game calls func_00E23C64(queue, 2) (via setMultithreadConfig {1,0}), which sets the
 * per-thread-type job rules at queue+0x2C (5 bytes a type: count, 4 queue indexes) so the
 * CPU thread types (0, 1) only look at the CPU queues 0 and 1, and main sleeps on the
 * queue's semaphore while five emulated SPU tasks run collide and solve. Here, at main's
 * first finishJobAndGetNextJob (0xE24108, r3 = the queue) once the game has set mode 2,
 * the rule bytes are rewritten exactly as func_00E23C64 writes them for mode 1 (CPU queues
 * first, then SPU dynamics and collide) or mode 0 (0, 2, 1, 3). Bytes 0x36-0x3D (the SPU
 * types' rules) are the same in every mode and stay. The queue's line is one the SPU tasks
 * reserve, so the write takes the lock-line lock and raises lost-reservation like a guest
 * store. Unset = untouched (the shipped game's mode 2). Results are no longer bit-equal to
 * the all-SPU path: which side runs a job depends on timing. */
extern "C" void spu_lockline_lock(void);
extern "C" void spu_lockline_unlock(void);
extern "C" void spu_coh_notify_write(uint32_t addr);
/* HS_HK_MODE_AB=<secs> (with HS_HK_MODE): an A/B in one session, the game's rules and
 * HS_HK_MODE in turns of <secs> seconds, each switch logged as [hk-mode] on|off, so the
 * FPS of the same fight splits by state. Switched only here, at the entry of a job-loop
 * call (the caller is not waiting on the queue then), under the lock-line lock. */
/* HS_HK_HELPERS (hs_hkhelp.cpp): extra PPU-side Havok workers for the SPU collide jobs. */
extern "C" int hs_hkhelp_count(void);
extern "C" int hs_hkhelp_is(const ppu_context* ctx);
extern "C" void hs_hkhelp_begin(ppu_context* ctx, int rules_on);
extern "C" void hs_hkhelp_end(ppu_context* ctx);
extern "C" int hs_hkhelp_on(void);
extern "C" int hs_hkhelp_spu_out(void);   /* HS_HK_HELPERS_AB with HS_HK_SPU_COLLIDE=2: is this the "SPU collide tasks out" turn */
static int g_hk_rules_on = 0;               /* HS_HK_MODE's rules are in the queue (main's thread only) */
static std::atomic<uint32_t> g_hk_queue{0}; /* the job queue, once hk_mode_apply has its game rules */
static void hk_rules_write(uint32_t q, const uint8_t r[10])
{
    uint8_t* w = vm_base + q + 0x2C;
    spu_lockline_lock();
    /* a reader never sees a count over valid indexes: a count that shrinks goes first,
     * one that grows goes last */
    for (int t = 0; t < 10; t += 5) {
        if (r[t] < w[t]) w[t] = r[t];
        for (int i = 1; i < 5; i++) w[t + i] = r[t + i];
        w[t] = r[t];
    }
    spu_coh_notify_write(q + 0x2C);
    spu_lockline_unlock();
}
/* Called at 0xE24108 entry (step=0: learns the queue and the game's rules) and at the world
 * step's entry 0xBD5C88 (step=1: the only place rules change). Between world steps the queue
 * holds no jobs and no thread waits on it; a change inside a step hung the PC A/B (run hk4ab:
 * main asleep on the queue semaphore at 0xE245EC right after a switch to mode 1). */
static void hk_mode_apply(ppu_context* ctx, int step)
{
    static const int mode = [] { const char* e = std::getenv("HS_HK_MODE"); return (e && *e) ? std::atoi(e) : -1; }();
    static const int ab = [] { const char* e = std::getenv("HS_HK_MODE_AB"); return (e && *e) ? std::atoi(e) : 0; }();
    static std::atomic<uint32_t> q0{0};      /* the queue, once its game rules are saved */
    static uint8_t game[10], ours[10];
    static int state = 0;                    /* touched by the stepping thread only */
    static long long next = 0;
    if (mode < 0) return;
    if (!step) {
        if (q0.load(std::memory_order_acquire)) return;
        const uint32_t q = (uint32_t)ctx->gpr[3];
        if (q < 0x10000u || q >= 0x30000000u) return;
        const uint8_t* b = vm_base + q + 0x2C;
        /* the game's mode 2: {2; 0,1} and {2; 1,0}; anything else (not set yet, another queue): wait */
        if (!(b[0] == 2 && b[1] == 0 && b[2] == 1 && b[5] == 2 && b[6] == 1 && b[7] == 0)) {
            static std::atomic<int> odd{0};
            if (odd.fetch_add(1) < 4)
                fprintf(stderr, "[hk-mode] queue 0x%08X rules %02X %02X %02X %02X %02X | %02X %02X %02X %02X %02X: not mode 2, left alone\n",
                        q, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9]);
            return;
        }
        static std::atomic<int> once{0};
        if (once.exchange(1)) return;
        std::memcpy(game, b, 10);
        /* func_00E23C64: mode 1 -> type 0 {4; 0,1,2,3}, type 1 {4; 1,0,2,3};
         *                mode 0 -> type 0 {4; 0,2,1,3}, type 1 {4; 1,0,2,3} */
        const uint8_t r[10] = { 4, 0, (uint8_t)(mode == 0 ? 2 : 1), (uint8_t)(mode == 0 ? 1 : 2), 3,
                                4, 1, 0, 2, 3 };
        std::memcpy(ours, r, 10);
        /* mode 3 (not one of Havok's): the CPU type takes the CPU queues and SPU COLLIDE jobs
         * (queue 3) only; dynamics (queue 2: integrate/solve, split across SPUs with their own
         * barriers) stays on the SPUs. Mode 1 hung the PC 2-2 fight (run hk7on: an SPU
         * integrate task spinning on its barrier line 0x1BC02F80, main on the queue lock).
         * Count 4 (queue 3 listed twice) keeps the "wake a CPU waiter for SPU jobs" path. */
        if (mode == 3) { const uint8_t c[10] = { 4, 0, 1, 3, 3, game[5], game[6], game[7], game[8], game[9] }; std::memcpy(ours, c, 10); }
        /* HS_HK_HELPERS (hs_hkhelp.cpp): thread type 1, which the game never runs, is the
         * helpers': the SPU collide queue only. */
        if (mode == 3 && hs_hkhelp_count() > 0) { const uint8_t h[5] = { 1, 3, 3, 3, 3 }; std::memcpy(ours + 5, h, 5); }
        q0.store(q, std::memory_order_release);
        g_hk_queue.store(q, std::memory_order_release);
        fprintf(stderr, "[hk-mode] queue 0x%08X: game rules %02X %02X %02X %02X %02X | %02X %02X %02X %02X %02X; mode %d from the next world step%s\n",
                q, game[0], game[1], game[2], game[3], game[4], game[5], game[6], game[7], game[8], game[9], mode, ab ? ", A/B" : "");
        return;
    }
    const uint32_t q = q0.load(std::memory_order_acquire);
    if (!q) return;
    {   /* the game may set its rules again (a new world, a reset): say so */
        const uint8_t* b = vm_base + q + 0x2C;
        static int seen = 0;
        if (std::memcmp(b, state ? ours : game, 10) != 0) {
            if (seen < 20) {
                seen++;
                fprintf(stderr, "[hk-mode] the game set its rules again (state %d): now %02X %02X %02X %02X %02X | %02X %02X %02X %02X %02X; %s\n",
                        state, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], state ? "mode re-applied" : "taken as the game's");
            }
            std::memcpy(game, b, 10);
            if (state) hk_rules_write(q, ours);   /* a new world: our rules again */
        }
    }
    const long long t = now_ticks();
    static bool started = false;             /* the first step switches on; after that only the A/B clock */
    if (started && (!ab || t < next)) return;
    started = true;
    {
        state = !state;
        g_hk_rules_on = state;
        hk_rules_write(q, state ? ours : game);
        next = t + (long long)ab * g_freq.QuadPart;
        if (ab) fprintf(stderr, "[hk-mode] %s\n", state ? "on" : "off");
        else fprintf(stderr, "[hk-mode] mode %d on (main takes SPU jobs while it waits)\n", mode);
    }
}
/* HS_HK_SPU_COLLIDE=0 (2026-12-08; with HS_HK_MODE=3 and HS_HK_HELPERS=1): in every world step
 * the helper takes part in, the SPU collide tasks take no jobs, so all agent sector jobs run
 * through the PPU code on main and the helper. The SPU collide thread type (3) has the rule
 * {1; 3} at queue+0x3B in every mode of func_00E23C64; its count becomes 0 for such a step
 * and 1 again for any other (the game's rules, the helper's off turn of HS_HK_HELPERS_AB, a
 * helper that did not start). Written at the world step's entry by the stepping thread, like
 * the rules above. Why: a sector job takes several times longer on an emulated SPU than
 * through the PPU code, and the step ends only when the last one an SPU took is done.
 * PC, 2-2 fight, step time against the game's rules in the same fight: mode 3 0.83, with the
 * helper 0.79, with the helper and the SPU tasks out 0.63 to 0.71 (runs hkq19 to hkq21);
 * main alone with the SPU tasks out was 0.98, so the switch follows the helper. */
static void hk_spu_collide_apply(int helper_in)
{
    /* 0: out in every step the helper is in; 2: only in the helper's "SPU collide out" turns (HS_HK_HELPERS_AB) */
    static const int out = [] { const char* e = std::getenv("HS_HK_SPU_COLLIDE"); return (e && *e == '0') ? 1 : (e && *e == '2') ? 2 : 0; }();
    if (!out) return;
    if (out == 2 && helper_in && !hs_hkhelp_spu_out()) helper_in = 0;
    const uint32_t q = g_hk_queue.load(std::memory_order_acquire);
    if (!q) return;
    uint8_t* w = vm_base + q + 0x2C;
    const uint8_t want = (g_hk_rules_on && helper_in) ? 0 : 1;
    if (w[15] == want || w[15] > 1 || w[16] != 3) return;   /* as wanted, or not the game's {1; 3}: left alone */
    spu_lockline_lock();
    w[15] = want;
    spu_coh_notify_write(q + 0x3B);
    spu_lockline_unlock();
}
/* HS_HK_QUIET=1 (2026-12-08): contact callbacks as on the SPU.
 *
 * In the game as shipped, every narrowphase (agent sector) job goes to the job queue's
 * SPU collide queue (queue 3; func_00BF03F8 is the only place that adds them) and runs on
 * an SPU, where Havok cannot call the PPU's contact listeners: for those collisions the
 * game's listeners are simply never called. The PPU handler of that job type,
 * func_00BEFA84 (job type 13; its one caller is the job loop func_00BEDA94), never runs
 * in the shipped game (timeline run/hktl2: no job-loop call from inside it; run hkq4:
 * main never takes a job from queue 3, and every narrowphase entry it processes comes
 * from outside the job loop). With HS_HK_MODE=3 (and the helpers, hs_hkhelp.cpp) a PPU
 * thread runs such jobs through func_00BEFA84, and the PPU code does fire the callbacks:
 * the game's listeners (func_009B48E4 added / 009B4844 removed / 009B3DF0 world /
 * 009B492C confirmed: contact tables in the game's physics objects, an impact collector,
 * a world listener that allocates) ran far more often than in the shipped game. Same
 * fight, the game's rules and mode 3 in turns of 20 s (HS_HK_MODE_AB, run hkq14, about
 * 10.4 thousand world steps each): contact added 258 calls against 15392, removed 2264
 * against 18161, world 129 against 7696, confirmed 132 against 1391.
 *
 * Here: inside func_00BEFA84 on a PPU thread, Havok's eight contact callback-firing
 * functions return at once, as if no listener were registered, which is what the SPU
 * does. World level: func_00BF6ED4 added, 00BF7070 confirmed, 00BF720C removed, 00BF73A8
 * process; entity level: func_00BCDCC0, 00BCDE64, 00BCE008, 00BCD63C
 * (scripts/hook_lifted.py --override, via hs_override). Everything else (the other job
 * types, fires outside the job loop) is untouched, and with the game's own rules the
 * switch changes nothing: func_00BEFA84 is never entered.
 *
 * With the rule (run hkq13, mode 3 + one helper, the same A/B): added 106 against 594,
 * removed 1718 against 2196, world 53 against 297, confirmed 50 against 82. What is left
 * is fired by code the shipped game also runs on the PPU (TOI handling func_00C4C310,
 * entity removal, the integrate job): with PPU-run sector jobs the TOI handling adds
 * three to six times as many contact points, with the rule or without it (hkq14: 129
 * world-level added fires outside the sector job against 444), while the number of TOI
 * events is the same. Open: why (a difference between the PPU and the SPU narrowphase
 * in what they leave for the TOI pass), a property of mode 3 itself.
 *
 * A first rule, by the queue the job was taken from (queue 3), was not enough: main
 * still ran sector jobs with callbacks (run hkq3).
 *
 * HS_HK_QUIET_LOG=1 (diagnostic): every 10 s [hk-quiet] the fires inside and outside
 * func_00BEFA84 by kind and [hk-toi] TOI events added on PPU threads (func_00C4D504) and
 * handled (func_00C4BE74); every minute [hk-chain] the fires outside by guest call chain
 * and [hk-state] the game's listener calls, fires and steps per rules state (for
 * HS_HK_MODE_AB). Replays of one recording differ too much from run to run (3x in
 * contact activity) to compare counts across runs: compare states of one session.
 * HS_HK_HELPERS switches the quiet path on (a helper must not run game listeners at all). */
namespace {
thread_local int t_hk_sector = 0;           /* inside func_00BEFA84 on this thread */
std::atomic<unsigned long long> g_hk_fires[2][8], g_hk_skipped{0};   /* [in the sector handler][fire function] */
int hk_quiet_need()
{
    static const int v = (flag("HS_HK_QUIET") ? 1 : 0) | (flag("HS_HK_QUIET_LOG") ? 2 : 0) | (hs_hkhelp_count() > 0 ? 1 : 0);
    return v;
}
/* per rules state (0 the game's, 1 HS_HK_MODE's): 0-3 calls of the game's listeners (contact added
 * func_009B48E4, removed 009B4844, world 009B3DF0, confirmed 009B492C), 4 world steps, 5 ticks,
 * 6-13 fires outside the sector job by kind, 14 fires inside it, 15 TOI events handled */
std::atomic<unsigned long long> g_hk_st[2][16];
std::atomic<unsigned long long> g_hk_sector_jobs{0};   /* func_00BEFA84 entries on PPU threads (HS_HK_STEPLOG) */
std::atomic<unsigned long long> g_hk_toi[3];   /* TOI events added in the sector job / elsewhere on PPU threads, handled */
std::mutex g_hk_site_mx;                   /* HS_HK_QUIET_LOG: fires outside the sector job, by guest call chain */
std::map<std::string, std::pair<unsigned long long, unsigned long long>> g_hk_sites;
/* the guest call chain at a fire function's entry: its return address, then the saved LR
 * of each frame up the back chain (PPU64 ABI: back chain at 0(sp), LR save at 16(sp)) */
void hk_chain(const ppu_context* ctx, char* out, size_t cap)
{
    int n = snprintf(out, cap, "%08X", (uint32_t)ctx->lr);
    uint32_t sp = (uint32_t)ctx->gpr[1];
    for (int i = 0; i < 17 && n < (int)cap - 12; i++) {
        if (sp < 0x10000u || sp >= 0xF0000000u) break;
        const uint32_t up = be32(sp + 4u);
        if (up <= sp || up - sp > 0x100000u) break;
        n += snprintf(out + n, cap - (size_t)n, " < %08X", be32(up + 0x14u));
        sp = up;
    }
}
int hk_fire_kind(unsigned addr)
{
    switch (addr) {
    case 0x00BF6ED4u: return 0; case 0x00BF7070u: return 1; case 0x00BF720Cu: return 2; case 0x00BF73A8u: return 3;
    case 0x00BCDCC0u: return 4; case 0x00BCDE64u: return 5; case 0x00BCE008u: return 6; default: return 7;
    }
}
void hk_quiet_report()
{
    static std::atomic<long long> next{0};
    const long long t = now_ticks();
    long long n = next.load(std::memory_order_relaxed);
    if (t < n || !next.compare_exchange_strong(n, t + 10 * g_freq.QuadPart)) return;
    if (!n) return;
    unsigned long long f[2][8];
    for (int s = 0; s < 2; s++) for (int k = 0; k < 8; k++) f[s][k] = g_hk_fires[s][k].exchange(0);
    fprintf(stderr, "[hk-quiet] 10 s of contact callback fires on PPU threads (world added/confirmed/removed/process, entity the same): "
                    "in the sector job %llu/%llu/%llu/%llu %llu/%llu/%llu/%llu (skipped %llu), elsewhere %llu/%llu/%llu/%llu %llu/%llu/%llu/%llu\n",
            f[1][0], f[1][1], f[1][2], f[1][3], f[1][4], f[1][5], f[1][6], f[1][7], g_hk_skipped.exchange(0),
            f[0][0], f[0][1], f[0][2], f[0][3], f[0][4], f[0][5], f[0][6], f[0][7]);
    fprintf(stderr, "[hk-toi] 10 s: TOI events added on PPU threads in the sector job %llu, elsewhere %llu; TOI events handled %llu\n",
            g_hk_toi[1].exchange(0), g_hk_toi[0].exchange(0), g_hk_toi[2].exchange(0));
    /* once a minute: the fires outside the sector job by guest call chain, totals since
     * the start (world-level added / removed / process; entity-level ones whose entity
     * has listeners, u16 count at entity + 0x1D4, with the listener calls they make) */
    static int tick = 0;
    if (++tick % 6) return;
    for (int s = 0; s < 2; s++) {
        unsigned long long v[16];
        for (int i = 0; i < 16; i++) v[i] = g_hk_st[s][i].load(std::memory_order_relaxed);
        fprintf(stderr, "[hk-state] %s: %.1f s, %llu steps; game listener calls added %llu, removed %llu, world %llu, confirmed %llu; "
                        "fires outside the sector job world a/c/r/p %llu/%llu/%llu/%llu entity %llu/%llu/%llu/%llu, inside %llu; TOI events handled %llu\n",
                s ? "HS_HK_MODE rules" : "game rules", (double)v[5] / (double)g_freq.QuadPart, v[4], v[0], v[1], v[2], v[3],
                v[6], v[7], v[8], v[9], v[10], v[11], v[12], v[13], v[14], v[15]);
    }
    std::lock_guard<std::mutex> lk(g_hk_site_mx);
    for (const auto& kv : g_hk_sites)
        fprintf(stderr, "[hk-chain] %8llu fires %8llu listener calls  %s\n", kv.second.first, kv.second.second, kv.first.c_str());
    fprintf(stderr, "[hk-chain] ---\n");
}
}  // namespace
/* HS_HK_NOTES=1 (2026-12-12, with HS_HK_MODE=3 and the quiet rule): a sector job run on a PPU thread
 * reports its contacts the way the SPU collide program does (image 71a901c9), instead of not at all.
 *
 * What the SPU does (the game's own callbacks, set at 0x3220 into 0x25D00 / 0x25CF0 / 0x25CE0):
 *   contact added   0x34D0: the game's world listener logic (back-face reject for triangles, grip and
 *                   bounce from the material table; PPU twin func_009B3DF0), then one 64-byte event for
 *                   main: {u16 64, u16 0, entity A, entity B, contact mgr, material id A, material id B,
 *                   u16 contact id, pad, f32 approach speed, position, normal + distance}
 *   contact removed 0x4648: one 32-byte event {u16 32, u16 2, entity A, entity B, contact mgr, u16 id}
 *   process         0x4360: a slope rule for bodies with filter bits 0x06000000 (0x3E98), then an event
 *                   only if an entity asks for process events (filter bit 2; the game sets 05, never 2)
 * Event rule (0x3A64 / 0x4674): util A | util B (entity + 0x1F0), (filter A | filter B) & bit (entity +
 * 0x1F6; 1 added, 4 removed), user A & user B (entity + 0x1F7); sent once per distinct util, to A's if A
 * has one and asks, then to B's if it differs. Send (0x3250 / 0x4560): old = atomic add of the size to
 * util + 0xC; if old < util + 0x10 + capacity * 16 (entity + 0x1F4), put the event at old (16 bytes only
 * when it would cross the end). Main reads the queue after every world step (func_00BC0B34).
 *
 * Here, inside func_00BEFA84 on a PPU thread: the world-level "added" fire runs (the game's world
 * listener, the twin of the SPU's inline logic), then the event is queued by the SPU's rule; a back-face
 * reject (status 1 after the listener) queues nothing, as on the SPU. The world-level "removed" fire
 * queues its event. Entity-level fires stay skipped (the SPU has none: the listeners get the events).
 * Not carried over: the slope rule of 0x3E98 (counted), the SPU's extra filter-bit cases for flagged
 * triangle meshes (counted). */
void func_00937FF8(ppu_context* ctx);       /* the game's material lookup for a hkCdBody */
namespace {
std::atomic<unsigned long long> g_note_n[12];   /* 0 added sent, 1 removed sent, 2 added nobody asked, 3 added rejected,
                                                   4 flagged triangle case, 5 queue full, 6 process event wanted,
                                                   7 slope-rule bodies in process, 8 TOI type in the job, 9 removed nobody asked,
                                                   10 bad pointers, 11 material not in the table */
std::atomic<unsigned long long> g_note_flag[3];   /* flagged triangle cases: 0 no event, 1 rejected with an event, 2 plain */
/* A guest pointer worth reading: the game's memory below 0x40000000, or a guest thread stack (0xD0000000 up).
 * The stack window matters for the helper thread (hs_hkhelp.cpp): its Havok stack area, where Havok builds a
 * job's temporary bodies, shapes and contact points, is part of its guest stack, while main's is a block of the
 * game's Havok heap. Without the window every such event of a helper-run job counted as "bad pointers" and was
 * not queued (run f199t: 9,892 in the 2-2 fight, against 0 without the helper). g_note_win counts the pointers
 * that pass by the window only, main's and the helper's apart: main's count stays 0 if the window changes
 * nothing for the flown, helper-less path. */
thread_local int t_note_helper = 0;
std::atomic<unsigned long long> g_note_win[2];
std::atomic<unsigned long long> g_note_toi[2][2];   /* TOI-type added events sent: [main, helper][id FFFF, id FFFE = rejected: the hit the game resolves itself] */
inline bool hk_ptr_ok(uint32_t p)
{
    if (p >= 0x10000u && p < 0x40000000u) return true;
    if (p >= 0xD0000000u && p < 0xE0000000u) { g_note_win[t_note_helper].fetch_add(1, std::memory_order_relaxed); return true; }
    return false;
}
inline void b_put16(uint8_t* b, unsigned o, uint16_t v) { b[o] = (uint8_t)(v >> 8); b[o + 1] = (uint8_t)v; }
inline void b_put32(uint8_t* b, unsigned o, uint32_t v) { b[o] = (uint8_t)(v >> 24); b[o + 1] = (uint8_t)(v >> 16); b[o + 2] = (uint8_t)(v >> 8); b[o + 3] = (uint8_t)v; }
/* 0x3250 / 0x4560 */
void hk_note_send(uint32_t ent, const uint8_t* ev, unsigned size)
{
    const uint32_t util = be32(ent + 0x1F0u), cap = be16(ent + 0x1F4u);
    spu_lockline_lock();
    const uint32_t old = be32(util + 0xCu), end = util + 0x10u + cap * 16u;
    uint8_t nf[4]; b_put32(nf, 0, old + size);
    std::memcpy(vm_base + util + 0xCu, nf, 4);
    spu_coh_notify_write(util + 0xCu);
    if (old < end) {
        const unsigned n = (old + size > end) ? 16u : size;
        std::memcpy(vm_base + old, ev, n);
        for (uint32_t line = old & ~127u; line < old + n; line += 128u) spu_coh_notify_write(line);
    } else g_note_n[5].fetch_add(1, std::memory_order_relaxed);
    spu_lockline_unlock();
}
/* true if an event goes out; sends it */
bool hk_note_rule(uint32_t ea, uint32_t eb, unsigned bit, const uint8_t* ev, unsigned size, bool dry)
{
    const uint32_t ua = be32(ea + 0x1F0u), ub = be32(eb + 0x1F0u);
    if (!(ua | ub)) return false;
    const unsigned fa = vm_base[ea + 0x1F6u] & bit, fb = vm_base[eb + 0x1F6u] & bit;
    if (!(fa | fb)) return false;
    if (!(vm_base[ea + 0x1F7u] & vm_base[eb + 0x1F7u])) return false;
    if (dry) return true;
    if (ua && fa) hk_note_send(ea, ev, size);
    const uint32_t ub2 = be32(eb + 0x1F0u);
    if (ub2 && fb && ub2 != be32(ea + 0x1F0u)) hk_note_send(eb, ev, size);
    return true;
}
uint32_t hk_body_root(uint32_t body)
{
    for (int i = 0; i < 8 && hk_ptr_ok(body); i++) {
        const uint32_t up = be32(body + 0xCu);
        if (!up) return body;
        body = up;
    }
    return 0;
}
/* 0x3418: the material id of a body. A triangle of a mesh (shape type 5 under a parent of type 12) asks
 * the mesh by shape key (on the PPU: func_00937FF8, which returns the material object; its place in
 * the material table + 1 is the id); everything else carries the id in the shape's user data. */
uint32_t hk_note_material(ppu_context* ctx, uint32_t body)
{
    const uint32_t shape = be32(body), parent = be32(body + 0xCu);
    if (!hk_ptr_ok(shape)) return 0;
    if (parent && be32(shape + 0xCu) == 5u) {
        const uint32_t ps = be32(parent);
        if (hk_ptr_ok(ps) && be32(ps + 0xCu) == 12u) {
            const uint64_t r2 = ctx->gpr[2];
            ctx->gpr[2] = 0x00F34308u;
            ctx->gpr[3] = body;
            func_00937FF8(ctx);
            ctx->gpr[2] = r2;
            const uint32_t m = (uint32_t)ctx->gpr[3];
            if (!m) return 0;
            const uint32_t holder = be32(0x00F34308u + 0x2750u), mgr = hk_ptr_ok(holder) ? be32(holder) : 0;
            const uint32_t arr = hk_ptr_ok(mgr) ? be32(mgr + 4u) : 0;
            if (hk_ptr_ok(arr)) for (uint32_t i = 0; i < 64u; i++) if (be32(arr + 4u * i) == m) return i + 1u;
            g_note_n[11].fetch_add(1, std::memory_order_relaxed);
            return 0;
        }
    }
    return be32(shape + 8u);
}
inline float hk_bef(uint32_t ea) { const uint32_t raw = be32(ea); float f; std::memcpy(&f, &raw, 4); return f; }
inline void hk_wr32(uint32_t ea, uint32_t v) { uint8_t b[4]; b_put32(b, 0, v); std::memcpy(vm_base + ea, b, 4); }
/* func_00938EA8 + the dot at 0x9B41C4 (SPU 0x3398 + 0x36E4): the triangle's normal (B - A) x (C - A),
 * vertices at shape + 0x20 / 0x30 / 0x40, turned by the body's transform (body + 8: three columns),
 * against the contact normal (contact point + 0x10) */
bool hk_tri_dot(uint32_t body, uint32_t cp, float* out)
{
    const uint32_t shape = be32(body), xf = be32(body + 8u);
    if (!hk_ptr_ok(shape) || !hk_ptr_ok(xf) || !hk_ptr_ok(cp)) return false;
    float e1[3], e2[3], c[3];
    for (unsigned i = 0; i < 3; i++) {
        const float a = hk_bef(shape + 0x20u + 4u * i);
        e1[i] = hk_bef(shape + 0x30u + 4u * i) - a;
        e2[i] = hk_bef(shape + 0x40u + 4u * i) - a;
    }
    static const unsigned yzx[3] = { 1, 2, 0 }, zxy[3] = { 2, 0, 1 };
    for (unsigned i = 0; i < 3; i++) c[i] = __builtin_fmaf(-e1[zxy[i]], e2[yzx[i]], e1[yzx[i]] * e2[zxy[i]]);
    float p[3];
    for (unsigned i = 0; i < 3; i++) {
        const float n = __builtin_fmaf(hk_bef(xf + 0x20u + 4u * i), c[2], __builtin_fmaf(hk_bef(xf + 0x10u + 4u * i), c[1], hk_bef(xf + 4u * i) * c[0]));
        p[i] = n * hk_bef(cp + 0x10u + 4u * i);
    }
    *out = (p[0] + p[2]) + p[1];
    return true;
}
std::recursive_mutex g_note_listener_mx;    /* one PPU thread at a time in the game's world listener and material lookup (main and the
                                              * helper both run sector jobs; the flagged-triangle path also switches a global off for its call) */
/* the world-level "contact added" fire inside a PPU-run sector job, as the SPU's 0x34D0 does it */
void hk_note_added(ppu_context* ctx, uint32_t ev, void (*body)(ppu_context*))
{
    const uint32_t ba = be32(ev), bb = be32(ev + 4u);
    const uint32_t ra = hk_body_root(ba), rb = hk_body_root(bb);
    const uint32_t ea = ra ? ra + (uint32_t)(int32_t)(int8_t)vm_base[ra + 0x10u] : 0, eb = rb ? rb + (uint32_t)(int32_t)(int8_t)vm_base[rb + 0x10u] : 0;
    if (!ra || !rb || !hk_ptr_ok(ea) || !hk_ptr_ok(eb) || !hk_ptr_ok(be32(ba)) || !hk_ptr_ok(be32(bb))) {
        g_note_n[10].fetch_add(1, std::memory_order_relaxed);
        { std::lock_guard<std::recursive_mutex> lk(g_note_listener_mx); body(ctx); }
        return;
    }
    const uint32_t wa = be32(ra + 0x1Cu), wb = be32(rb + 0x1Cu), type = be32(ev + 8u), cp = be32(ev + 0x10u);
    const bool a5 = be32(be32(ba) + 0xCu) == 5u, b5 = be32(be32(bb) + 0xCu) == 5u;
    if (!type) g_note_n[8].fetch_add(1, std::memory_order_relaxed);
    if (!((a5 && (wa & 0x40000000u)) || (b5 && (wb & 0x40000000u)))) {
        /* the plain case: the game's world listener is the twin of the SPU's code (back-face reject for
         * triangles, grip and bounce). Its TOI case (which records the hit at once) is the handler's job
         * on the SPU path (event id 0xFFFE), so the listener is called as for a manifold point. */
        if (!type) hk_wr32(ev + 8u, 1u);
        { std::lock_guard<std::recursive_mutex> lk(g_note_listener_mx); body(ctx); }
        if (!type) hk_wr32(ev + 8u, 0u);
        if (be32(ev + 0x20u) == 1u) { g_note_n[3].fetch_add(1, std::memory_order_relaxed); return; }
    } else {
        /* a triangle of a body with filter bit 0x40000000: the SPU's cases at 0x36B0 - 0x37CC, 0x3D50 - 0x3DE8 */
        g_note_n[4].fetch_add(1, std::memory_order_relaxed);
        hk_wr32(ev + 0xCu, 0u);
        int r83 = 0; float d;
        if (a5) {
            bool chk = true;
            if (wa & 0x40000000u) { r83 = 1; chk = ((wa >> 8) & 8u) != 0; }
            if (chk && hk_tri_dot(ba, cp, &d) && d < 0.0f) { hk_wr32(ev + 0x20u, 1u); g_note_n[3].fetch_add(1, std::memory_order_relaxed); return; }
        }
        if (b5) {
            bool chk = true;
            if (wb & 0x40000000u) { r83 = 2; chk = ((wb >> 8) & 8u) != 0; }
            if (chk && hk_tri_dot(bb, cp, &d) && d > 0.0f) { hk_wr32(ev + 0x20u, 1u); g_note_n[3].fetch_add(1, std::memory_order_relaxed); return; }
        }
        bool st1 = false, material = true;
        const uint32_t wf = r83 == 1 ? wa : wb, wo = r83 == 1 ? wb : wa;
        if (r83 && ((wf >> 8) & 2u)) {
            if (!((wo >> 24) & 0x26u)) material = false;
            else if (wo & 4u) { if (((wf >> 5) & wo & 3u) == 0) material = false; else st1 = true; }
            else { if (((wf >> 7) & wo & 3u) != 0) st1 = true; else material = false; }
        }
        if (!material) {   /* 0x3610 / 0x3DA8: no grip and bounce, no event */
            if (!type && ((wa & wb) & 0x8000u)) hk_wr32(ev + 0x20u, 1u);
            g_note_flag[0].fetch_add(1, std::memory_order_relaxed);
            return;
        }
        {   /* grip and bounce only: the listener with its triangle cases (a global switch) and its TOI case off */
            std::lock_guard<std::recursive_mutex> lk(g_note_listener_mx);
            const uint32_t g = be32(be32(0x00F34308u + 0x5280u)), sw = hk_ptr_ok(g) ? g + 0x136u : 0;
            const uint8_t old = sw ? vm_base[sw] : 0;
            if (sw) vm_base[sw] = 0;
            if (!type) hk_wr32(ev + 8u, 1u);
            body(ctx);
            if (!type) hk_wr32(ev + 8u, 0u);
            if (sw) vm_base[sw] = old;
        }
        if (st1) hk_wr32(ev + 0x20u, 1u);
        g_note_flag[st1 ? 1 : 2].fetch_add(1, std::memory_order_relaxed);
    }
    if (!type && ((wa & wb) & 0x8000u)) hk_wr32(ev + 0x20u, 1u);   /* 0x3CC4 */
    const uint32_t status = be32(ev + 0x20u);
    if (!hk_note_rule(ea, eb, 1u, nullptr, 0, true)) { g_note_n[2].fetch_add(1, std::memory_order_relaxed); return; }
    uint8_t b[64] = {0};
    b_put16(b, 0, 64); b_put16(b, 2, 0);
    b_put32(b, 4, ea); b_put32(b, 8, eb); b_put32(b, 0xC, be32(ev + 0x24u));
    { std::lock_guard<std::recursive_mutex> lk(g_note_listener_mx);
      b_put32(b, 0x10, hk_note_material(ctx, ba)); b_put32(b, 0x14, hk_note_material(ctx, bb)); }
    b_put16(b, 0x18, type ? be16(ev + 0x30u) : (uint16_t)(status == 1u ? 0xFFFEu : 0xFFFFu));
    /* +0x1C: the projected velocity; for a rejected TOI point the SPU puts the time of impact there instead
     * (0x3E68, its event + 0xC0 = hkToiPointAddedEvent::m_toi, PPU event + 0x30). The game's handler for id
     * 0xFFFE (0x9B4C18) hands it to func_00963218, which keeps the earliest such hit of an object: the hit
     * the game resolves itself (a catapult bomb's impact). */
    std::memcpy(b + 0x1C, vm_base + ev + ((!type && status == 1u) ? 0x30u : 0x1Cu), 4);
    if (hk_ptr_ok(cp)) std::memcpy(b + 0x20, vm_base + cp, 32);
    hk_note_rule(ea, eb, 1u, b, 64, false);
    g_note_n[0].fetch_add(1, std::memory_order_relaxed);
    if (!type) g_note_toi[t_note_helper][status == 1u ? 1 : 0].fetch_add(1, std::memory_order_relaxed);
}
void hk_note_removed(uint32_t ev)
{
    const uint32_t ea = be32(ev + 8u), eb = be32(ev + 0xCu);
    if (!hk_ptr_ok(ea) || !hk_ptr_ok(eb)) { g_note_n[10].fetch_add(1, std::memory_order_relaxed); return; }
    uint8_t b[32] = {0};
    b_put16(b, 0, 32); b_put16(b, 2, 2);
    b_put32(b, 4, ea); b_put32(b, 8, eb); b_put32(b, 0xC, be32(ev + 0x14u));
    b_put16(b, 0x10, be16(ev));
    if (hk_note_rule(ea, eb, 4u, b, 32, false)) g_note_n[1].fetch_add(1, std::memory_order_relaxed);
    else g_note_n[9].fetch_add(1, std::memory_order_relaxed);
}
/* the world's contact listeners, once per list: who the world-level fire calls */
void hk_note_listeners(uint32_t world)
{
    static std::atomic<uint32_t> seen{0};
    if (!(hk_quiet_need() & 2) || !hk_ptr_ok(world)) return;
    const uint32_t arr = be32(world + 0x17Cu), n = be32(world + 0x180u);
    const uint32_t key = arr ^ (n << 24);
    if (seen.exchange(key) == key) return;
    static std::atomic<int> lines{0};
    if (lines.fetch_add(1) > 12) return;
    fprintf(stderr, "[hk-notes] world %08X: %u contact listener(s)", world, n);
    for (uint32_t i = 0; i < n && i < 6u && hk_ptr_ok(arr); i++) {
        const uint32_t l = be32(arr + 4u * i), vt = hk_ptr_ok(l) ? be32(l) : 0;
        if (hk_ptr_ok(vt) || vt >= 0x10000000u)
            fprintf(stderr, "; %08X: added %08X confirmed %08X removed %08X process %08X", l,
                    be32(be32(vt)), be32(be32(vt + 4u)), be32(be32(vt + 8u)), be32(be32(vt + 0xCu)));
        else fprintf(stderr, "; %08X (empty slot)", l);
    }
    fprintf(stderr, "\n");
}
void hk_notes_fire(unsigned addr, ppu_context* ctx, void (*body)(ppu_context*))
{
    const uint32_t world = (uint32_t)ctx->gpr[3], ev = (uint32_t)ctx->gpr[4];
    t_note_helper = hs_hkhelp_count() > 0 && hs_hkhelp_is(ctx) ? 1 : 0;
    switch (addr) {
    case 0x00BF6ED4u:
        hk_note_listeners(world);
        hk_note_added(ctx, ev, body);
        return;
    case 0x00BF720Cu:
        hk_note_removed(ev);
        return;
    case 0x00BF73A8u: {
        /* hkContactProcessEvent: collidable A, B at +0, +4 (root collidables) */
        const uint32_t ca = be32(ev), cb = be32(ev + 4u);
        if (hk_ptr_ok(ca) && hk_ptr_ok(cb)) {
            if ((be32(ca + 0x1Cu) | be32(cb + 0x1Cu)) & 0x06000000u) g_note_n[7].fetch_add(1, std::memory_order_relaxed);
            const uint32_t ea = ca + (uint32_t)(int32_t)(int8_t)vm_base[ca + 0x10u], eb = cb + (uint32_t)(int32_t)(int8_t)vm_base[cb + 0x10u];
            if (hk_ptr_ok(ea) && hk_ptr_ok(eb) && hk_note_rule(ea, eb, 2u, nullptr, 0, true)) g_note_n[6].fetch_add(1, std::memory_order_relaxed);
        }
        return;
    }
    default:
        return;
    }
}
/* HS_HK_QUIET_LOG: 10 s of HS_HK_NOTES */
void hk_notes_report()
{
    static unsigned long long last[12];
    unsigned long long nn[12]; bool any = false;
    for (int i = 0; i < 12; i++) { const unsigned long long c = g_note_n[i].load(std::memory_order_relaxed); nn[i] = c - last[i]; last[i] = c; any = any || nn[i]; }
    if (!any) return;
    fprintf(stderr, "[hk-notes] 10 s, sector jobs on PPU threads: added events sent %llu (nobody asked %llu, rejected by the world listener %llu), removed sent %llu (nobody asked %llu); "
                    "flagged triangle cases %llu (since the start: no event %llu, rejected with an event %llu, plain %llu), TOI type %llu, process events wanted %llu, "
                    "slope-rule bodies in process %llu, queue full %llu, bad pointers %llu, material not found %llu; pointers into a guest stack since the start: main %llu, helper %llu; TOI events sent since the start: main %llu + %llu rejected, helper %llu + %llu rejected\n",
            nn[0], nn[2], nn[3], nn[1], nn[9], nn[4], g_note_flag[0].load(), g_note_flag[1].load(), g_note_flag[2].load(), nn[8], nn[6], nn[7], nn[5], nn[10], nn[11],
            g_note_win[0].load(), g_note_win[1].load(), g_note_toi[0][0].load(), g_note_toi[0][1].load(), g_note_toi[1][0].load(), g_note_toi[1][1].load());
}
}  // namespace
/* HS_HK_BODYLOG=1: a census of the physics world's bodies at the world step's entry (the stepping thread, between
 * steps: no job runs, the island lists are at rest). READ ONLY: it reads guest memory and prints, it writes
 * nothing the game or the SPU programs read and changes no register. Every step a cheap pass (the two island
 * lists and each island's body count); every 10 s a full pass over the awake bodies and one line.
 * Layout (Havok 4.6, from the game's own reflection tables, run/scratch/hkmembers.py, and a dump of the live
 * world): world +0x20 fixed island, +0x28 awake islands {ptr, size}, +0x34 asleep islands, +0xD0 flags
 * {-, sleep wanted, old style, -}, +0x1E0 solver info (its six sleep classes at +0x64, 32 bytes each:
 * 1/linear speed limit, 1/angular speed limit, slow-object factor, relative sleep speed, a word, max
 * distance^2 for the short and the long period, max rotation^2 for both as the top halves of two floats;
 * frame flags +0x13D/E, step counter +0x13F). Island (vtable 0x102055B0): +0x4C bodies {ptr, size}.
 * Body: +0x2C collision filter word, +0x90 old-style checker object, +0xA8 motion type (6 keyframed,
 * 7 fixed), +0xA9 its step counter (0xFF = set never to sleep), +0xAA/+0xAC still counts of the short and
 * the long period (bits 0-6 the count, saturating; 7-13 the count before the last reset; 14-15 the world's
 * frame flag), +0x100 position, +0x164 sleep class, +0x180 linear velocity, +0x190 angular velocity,
 * +0x1A0/+0x1B0 the two reference positions.
 * The still test itself is in the SPU integrate program (image 00cf582e, 0x8D98-0x9568): a body's own counter
 * goes up each step; every 4th step (short period) and every 16th (long period) its position and rotation
 * are compared with the reference: inside the class's limits the still count goes up, outside it is reset
 * and the reference renewed. An island's figure is the lowest, over its bodies, of the larger of the two
 * still counts (0x9098).
 * HS_HK_BODYLOG=2 (flight 198): also the MOVERS of the largest awake group, when it has 16 bodies or more. Every
 * step the group's bodies over their class's speed limit are noted in a small table (how many steps of the last
 * 10 s, and how many in a row); the 10 s report then lists the group's size and extent and up to 16 movers, the
 * fastest against their limit first: the body's address, its name string and user object (world object +0x48 /
 * +0x0C, with the user object's and the shape's first word, their class), filter word, motion type, sleep
 * class, position, speeds, and for how long it has been over the limit. Still read only. */
static inline float bef32(uint32_t ea) { uint32_t v = be32(ea); float f; std::memcpy(&f, &v, 4); return f; }
static inline bool hkb_ok(uint32_t p) { return p >= 0x10000u && p < 0x40000000u && !(p & 3u); }
/* May <len> bytes at a guest address the game's data only hints at (a name string) be read? Guest memory is
 * committed piece by piece, so a stray value must not be followed. Windows asks the system. Elsewhere only the
 * always-committed first 256 MB (the program's own data) and the 64 KB blocks listed in <known> (blocks this
 * pass has already read bodies from) count. */
#if defined(__PROSPERO__)
extern "C" uint32_t g_vm_premap_end;   /* runtime/memory/vm.h: where the PS5 title's up-front mapping of guest memory ends, 0 = none */
#endif
static bool hkb_readable(uint32_t addr, uint32_t len, const uint32_t* known, unsigned nknown)
{
    if (addr < 0x10000u || addr >= 0x40000000u - len) return false;
#ifdef _WIN32
    (void)known; (void)nknown;
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery(vm_base + addr, &mbi, sizeof mbi)) return false;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) || !(mbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE))) return false;
    return (const uint8_t*)mbi.BaseAddress + mbi.RegionSize >= vm_base + addr + len;
#else
    /* the PS5 title maps the first HS_PS5_PREMAP_MB of guest main memory up front (256 by default, 512 in the proven
     * settings): g_vm_premap_end is where that mapping ends, 0 if there is none */
#if defined(__PROSPERO__)
    if (g_vm_premap_end && addr + len <= g_vm_premap_end) return true;
#endif
    if (addr + len <= 0x10010000u) return true;
    const uint32_t b0 = addr >> 16, b1 = (addr + len - 1u) >> 16;
    bool ok0 = false, ok1 = false;
    for (unsigned i = 0; i < nknown; i++) { if (known[i] == b0) ok0 = true; if (known[i] == b1) ok1 = true; }
    return ok0 && ok1;
#endif
}
static void hk_bodylog(const ppu_context* ctx, int mode)
{
    static long long next10 = 0;
    static unsigned steps = 0, rose = 0, fell = 0, woke = 0, slept = 0, last_awake = 0, last_ai = 0, have_last = 0;
    static unsigned bad = 0;
    const uint32_t w = (uint32_t)ctx->gpr[3];
    if (!hkb_ok(w) || be32(w) != 0x10204820u) { if (bad++ < 4) fprintf(stderr, "[hk-bodies] 0x%08X is not the world, skipped\n", w); return; }
    const uint32_t ap = be32(w + 0x28), an = be32(w + 0x2C), ip = be32(w + 0x34), in = be32(w + 0x38);
    if (an > 8192u || in > 65536u || (an && !hkb_ok(ap)) || (in && !hkb_ok(ip))) { if (bad++ < 4) fprintf(stderr, "[hk-bodies] odd island lists, skipped\n"); return; }
    /* the cheap pass: awake bodies and awake islands now, against the step before */
    unsigned awake = 0, largest = 0, single = 0;
    uint32_t big = 0;
    for (uint32_t i = 0; i < an; i++) {
        const uint32_t isl = be32(ap + 4 * i);
        if (!hkb_ok(isl) || be32(isl) != 0x102055B0u) continue;
        const uint32_t n = be32(isl + 0x50);
        if (n > 16384u) continue;
        awake += n; if (n > largest) { largest = n; big = isl; } if (n == 1) single++;
    }
    steps++;
    /* mode 2: the largest group's bodies over their speed limit, noted every step */
    enum { MV = 1024 };
    static struct { uint32_t e, stamp; uint16_t run, win, flips, kicks; float lv[3]; } mv[MV];
    static uint32_t stepno = 0, mv_steps = 0;
    stepno++;
    if (mode == 2 && largest >= 16u) {
        const uint32_t ep = be32(big + 0x4C), sinfo = w + 0x1E0;
        mv_steps++;
        if (hkb_ok(ep)) for (uint32_t k = 0; k < largest && k < 2048u; k++) {
            const uint32_t e = be32(ep + 4 * k);
            if (!hkb_ok(e)) continue;
            const unsigned c = be16(e + 0x164) & 7u;
            const uint32_t di = sinfo + 0x64 + 32u * (c < 6 ? c : 0);
            const float vx = bef32(e + 0x180), vy = bef32(e + 0x184), vz = bef32(e + 0x188);
            const float ax = bef32(e + 0x190), ay = bef32(e + 0x194), az = bef32(e + 0x198);
            const float r = std::fmax(std::sqrt(vx * vx + vy * vy + vz * vz) * bef32(di), std::sqrt(ax * ax + ay * ay + az * az) * bef32(di + 4));
            if (!(r >= 1.0f)) continue;
            uint32_t h = (e >> 4) & (MV - 1);
            for (unsigned t = 0; t < 16; t++, h = (h + 1) & (MV - 1)) {
                if (mv[h].e == e) break;
                if (!mv[h].e || stepno - mv[h].stamp > 4096u) { mv[h].e = e; mv[h].stamp = 0; mv[h].run = 0; mv[h].win = 0; mv[h].flips = 0; mv[h].kicks = 0; break; }
            }
            if (mv[h].e != e) continue;                       /* table full around here: not followed */
            if (mv[h].stamp == stepno - 1u) {
                /* against the step before: the velocity turned round (a body rocking in place), or the speed rose by
                 * over 1 m/s in one step (more than gravity gives: a push from a contact or from game code) */
                const float* l = mv[h].lv;
                const float s0 = std::sqrt(l[0] * l[0] + l[1] * l[1] + l[2] * l[2]), s1 = std::sqrt(vx * vx + vy * vy + vz * vz);
                if (vx * l[0] + vy * l[1] + vz * l[2] < 0.0f && mv[h].flips < 65535u) mv[h].flips++;
                if (s1 > s0 + 1.0f && mv[h].kicks < 65535u) mv[h].kicks++;
            }
            mv[h].lv[0] = vx; mv[h].lv[1] = vy; mv[h].lv[2] = vz;
            mv[h].run = (mv[h].stamp == stepno - 1u && mv[h].run < 65535u) ? (uint16_t)(mv[h].run + 1u) : (uint16_t)1;
            mv[h].stamp = stepno;
            if (mv[h].win < 65535u) mv[h].win++;
        }
    }
    if (have_last) {
        if (awake > last_awake) rose += awake - last_awake; else fell += last_awake - awake;
        if (an > last_ai) woke += an - last_ai; else slept += last_ai - an;
    }
    last_awake = awake; last_ai = an; have_last = 1;
    const long long now = now_ticks();
    if (!next10) next10 = now + 10 * g_freq.QuadPart;
    if (now < next10) return;
    next10 = now + 10 * g_freq.QuadPart;
    /* the full pass */
    unsigned asleep = 0, fixed = 0;
    for (uint32_t i = 0; i < in; i++) {
        const uint32_t isl = be32(ip + 4 * i);
        if (hkb_ok(isl) && be32(isl) == 0x102055B0u && be32(isl + 0x50) <= 16384u) asleep += be32(isl + 0x50);
    }
    { const uint32_t fi = be32(w + 0x20); if (hkb_ok(fi) && be32(fi) == 0x102055B0u && be32(fi + 0x50) <= 65536u) fixed = be32(fi + 0x50); }
    const uint32_t si = w + 0x1E0;
    unsigned never = 0, keyframed = 0, oldchk = 0, sp[3] = {0, 0, 0}, th[3] = {0, 0, 0}, ds[3] = {0, 0, 0}, still[2][3] = {{0, 0, 0}, {0, 0, 0}};
    unsigned rest_islands = 0, cls[8] = {0}, gmin[4] = {0, 0, 0, 0}, gmin_top = 0, held = 0;
    struct { uint32_t v; unsigned n; } filt[12]; unsigned nfilt = 0, filt_other = 0;
    for (uint32_t i = 0; i < an; i++) {
        const uint32_t isl = be32(ap + 4 * i);
        if (!hkb_ok(isl) || be32(isl) != 0x102055B0u) continue;
        const uint32_t n = be32(isl + 0x50), ep = be32(isl + 0x4C);
        if (n > 16384u || (n && !hkb_ok(ep))) continue;
        unsigned moving = 0, lowest = 127, at_lowest = 0;
        for (uint32_t k = 0; k < n; k++) {
            const uint32_t e = be32(ep + 4 * k);
            if (!hkb_ok(e)) continue;
            const uint8_t type = vm_base[e + 0xA8], cnt = vm_base[e + 0xA9];
            if (cnt == 0xFF) never++;
            if (type == 6) keyframed++;
            if (be32(e + 0x90)) oldchk++;
            const unsigned c = be16(e + 0x164) & 7u; cls[c]++;
            const float vx = bef32(e + 0x180), vy = bef32(e + 0x184), vz = bef32(e + 0x188);
            const float ax = bef32(e + 0x190), ay = bef32(e + 0x194), az = bef32(e + 0x198);
            const float v = std::sqrt(vx * vx + vy * vy + vz * vz), a = std::sqrt(ax * ax + ay * ay + az * az);
            sp[v < 0.05f ? 0 : v < 0.5f ? 1 : 2]++;
            /* against its class's speed limits (1.0 = at the limit) */
            const uint32_t di = si + 0x64 + 32u * (c < 6 ? c : 0);
            const float r = std::fmax(v * bef32(di), a * bef32(di + 4));
            const int tb = r < 1.0f ? 0 : r < 4.0f ? 1 : 2;
            th[tb]++; if (tb) moving++;
            /* distance from the short period's reference position against the class's limit */
            const float dx = bef32(e + 0x100) - bef32(e + 0x1A0), dy = bef32(e + 0x104) - bef32(e + 0x1A4), dz = bef32(e + 0x108) - bef32(e + 0x1A8);
            const float d2 = dx * dx + dy * dy + dz * dz, lim = bef32(di + 0x14);
            ds[d2 < lim ? 0 : d2 < 16.0f * lim ? 1 : 2]++;
            unsigned m = 0;
            for (int q = 0; q < 2; q++) { const unsigned f = be16(e + 0xAA + 2 * q) & 0x7Fu; still[q][f == 0 ? 0 : f < 5 ? 1 : 2]++; if (f > m) m = f; }
            if (cnt != 0xFF) { if (m < lowest) { lowest = m; at_lowest = 1; } else if (m == lowest) at_lowest++; }
            const uint32_t fv = be32(e + 0x2C) >> 16; unsigned j = 0;
            while (j < nfilt && filt[j].v != fv) j++;
            if (j < nfilt) filt[j].n++; else if (nfilt < 12) { filt[nfilt].v = fv; filt[nfilt].n = 1; nfilt++; } else filt_other++;
        }
        if (n && !moving) rest_islands++;
        /* the island's own figure: the lowest still count among its bodies; a big island held awake by one or two bodies shows here */
        if (n && lowest != 127) {
            gmin[lowest == 0 ? 0 : lowest < 5 ? 1 : lowest < 20 ? 2 : 3]++;
            if (lowest > gmin_top) gmin_top = lowest;
            if (n >= 4 && at_lowest * 4 <= n) held += n - at_lowest;
        }
    }
    fprintf(stderr, "[hk-bodies] %u steps in 10 s; bodies awake %u in %u groups (largest %u, of one body %u; groups with every body under its speed limit %u), "
                    "asleep %u in %u groups, fixed %u; awake count rose by %u and fell by %u over the steps, awake groups +%u -%u\n",
            steps, awake, an, largest, single, rest_islands, asleep, in, fixed, rose, fell, woke, slept);
    fprintf(stderr, "[hk-bodies]   awake bodies: set never to sleep %u, keyframed %u, with an old-style checker %u; speed under 0.05 m/s %u, to 0.5 %u, over %u; "
                    "against the class speed limit: under %u, 1-4x %u, over 4x %u; distance from the still test's reference: inside %u, within 4x %u, beyond %u; "
                    "still count (short period) 0: %u, 1-4: %u, 5+: %u; (long period) 0: %u, 1-4: %u, 5+: %u; "
                    "groups by their lowest body's still count 0: %u, 1-4: %u, 5-19: %u, 20+: %u (highest seen %u); "
                    "bodies in groups of 4+ held awake by a quarter or fewer of their bodies: %u\n",
            never, keyframed, oldchk, sp[0], sp[1], sp[2], th[0], th[1], th[2], ds[0], ds[1], ds[2],
            still[0][0], still[0][1], still[0][2], still[1][0], still[1][1], still[1][2],
            gmin[0], gmin[1], gmin[2], gmin[3], gmin_top, held);
    {   /* the awake bodies by collision filter word (the game's layer and group), most frequent first */
        char buf[512]; int o = 0;
        for (unsigned a2 = 0; a2 < nfilt; a2++) for (unsigned b2 = a2 + 1; b2 < nfilt; b2++) if (filt[b2].n > filt[a2].n) { auto t = filt[a2]; filt[a2] = filt[b2]; filt[b2] = t; }
        for (unsigned j = 0; j < nfilt && o < 440; j++) o += snprintf(buf + o, sizeof buf - o, " %04X x%u", filt[j].v, filt[j].n);
        fprintf(stderr, "[hk-bodies]   awake by the top half of the collision filter word:%s%s (others %u); by sleep class 0-5: %u %u %u %u %u %u\n", nfilt ? buf : " -", "", filt_other,
                cls[0], cls[1], cls[2], cls[3], cls[4], cls[5]);
    }
    {   /* the world's sleep settings, once and whenever they change */
        static uint32_t last_sum = 0; uint32_t sum = be32(w + 0xD0) * 31u + be32(w + 0xD4) + be32(w + 0xD8) * 7u + be32(w + 0xDC) * 13u;
        for (uint32_t o = 0x64; o < 0x124; o += 4) sum = sum * 33u + be32(si + o);
        if (sum != last_sum) {
            last_sum = sum;
            fprintf(stderr, "[hk-bodies]   world sleep settings: wanted %u, old style %u, periods %.3f / %.3f s, reference distance %.4f; flags %02X %02X counter %u\n",
                    vm_base[w + 0xD1], vm_base[w + 0xD2], bef32(w + 0xD4), bef32(w + 0xD8), bef32(w + 0xDC), vm_base[si + 0x13D], vm_base[si + 0x13E], vm_base[si + 0x13F]);
            for (int c = 0; c < 6; c++) {
                const uint32_t di = si + 0x64 + 32u * c;
                uint32_t r0 = (uint32_t)be16(di + 0x1C) << 16, r1 = (uint32_t)be16(di + 0x1E) << 16; float f0, f1;
                std::memcpy(&f0, &r0, 4); std::memcpy(&f1, &r1, 4);
                fprintf(stderr, "[hk-bodies]   sleep class %d: speed limits linear %.6f m/s angular %.6f rad/s, slow-object factor %.3f, relative sleep speed %.4g, "
                                "max distance short / long period %.4f / %.4f m, max rotation^2 %.6f / %.6f\n", c,
                        bef32(di) > 0 ? 1.0f / bef32(di) : 0.0f, bef32(di + 4) > 0 ? 1.0f / bef32(di + 4) : 0.0f, bef32(di + 8), bef32(di + 12),
                        std::sqrt(std::fmax(bef32(di + 0x14), 0.0f)), std::sqrt(std::fmax(bef32(di + 0x18), 0.0f)), f0, f1);
            }
        }
    }
    if (mode == 2 && largest >= 16u && hkb_ok(be32(big + 0x4C))) {
        const uint32_t ep = be32(big + 0x4C);
        struct M { uint32_t e; float r, v, a; };
        static M top[16]; unsigned ntop = 0, over = 0;
        float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
        static uint32_t known[256]; unsigned nknown = 0;      /* 64 KB blocks the group's bodies lie in */
        for (uint32_t k = 0; k < largest && k < 2048u; k++) {
            const uint32_t e = be32(ep + 4 * k);
            if (!hkb_ok(e)) continue;
            for (uint32_t blk = e >> 16; blk <= (e + 0x1BFu) >> 16; blk++) {
                unsigned q = 0; while (q < nknown && known[q] != blk) q++;
                if (q == nknown && nknown < 256) known[nknown++] = blk;
            }
            for (int q = 0; q < 3; q++) { const float x = bef32(e + 0x100 + 4 * q); if (x < lo[q]) lo[q] = x; if (x > hi[q]) hi[q] = x; }
            const unsigned c = be16(e + 0x164) & 7u;
            const uint32_t di = si + 0x64 + 32u * (c < 6 ? c : 0);
            const float vx = bef32(e + 0x180), vy = bef32(e + 0x184), vz = bef32(e + 0x188);
            const float ax = bef32(e + 0x190), ay = bef32(e + 0x194), az = bef32(e + 0x198);
            const float v = std::sqrt(vx * vx + vy * vy + vz * vz), a = std::sqrt(ax * ax + ay * ay + az * az);
            const float r = std::fmax(v * bef32(di), a * bef32(di + 4));
            if (!(r >= 1.0f)) continue;
            over++;
            unsigned at = ntop < 16 ? ntop++ : 16;
            if (at == 16) { if (r <= top[15].r) continue; at = 15; }
            while (at > 0 && top[at - 1].r < r) { top[at] = top[at - 1]; at--; }
            top[at] = { e, r, v, a };
        }
        /* how the 10 s went: bodies over the limit at some step, by the share of the steps */
        unsigned seen = 0, share[4] = { 0, 0, 0, 0 };
        for (unsigned h = 0; h < MV; h++) if (mv[h].e && mv[h].win) {
            seen++;
            const unsigned pc = mv_steps ? 100u * mv[h].win / mv_steps : 0;
            share[pc >= 90 ? 0 : pc >= 50 ? 1 : pc >= 10 ? 2 : 3]++;
        }
        fprintf(stderr, "[hk-bodies]   largest awake group: %u bodies, %u over their speed limit now; it spans x %.1f..%.1f y %.1f..%.1f z %.1f..%.1f; "
                        "in the last %u steps %u of its bodies were over the limit at some step: in 90%%+ of the steps %u, 50-90%% %u, 10-50%% %u, under 10%% %u\n",
                largest, over, lo[0], hi[0], lo[1], hi[1], lo[2], hi[2], mv_steps, seen, share[0], share[1], share[2], share[3]);
        for (unsigned j = 0; j < ntop; j++) {
            const uint32_t e = top[j].e;
            char name[40]; name[0] = 0;
            const uint32_t np = be32(e + 0x48);
            if (hkb_readable(np, 40, known, nknown)) {
                unsigned q = 0;
                for (; q < 39; q++) { const uint8_t ch = vm_base[np + q]; if (ch < 0x20 || ch > 0x7E) break; name[q] = (char)ch; }
                name[q] = 0;
            }
            const uint32_t ud = be32(e + 0x0C), sh = be32(e + 0x10);
            unsigned run = 0, win = 0, flips = 0, kicks = 0;
            for (unsigned h = (e >> 4) & (MV - 1), t = 0; t < 16; t++, h = (h + 1) & (MV - 1)) if (mv[h].e == e) { run = mv[h].run; win = mv[h].win; flips = mv[h].flips; kicks = mv[h].kicks; break; }
            fprintf(stderr, "[hk-bodies]     mover 0x%08X name at 0x%08X '%s' user 0x%08X (class word 0x%08X) shape class 0x%08X filter %08X type %u sleep class %u; "
                            "at %.1f %.1f %.1f; %.2f m/s, turning %.2f rad/s = %.1fx its limit; over the limit in %u of the last %u steps, the last %u in a row, velocity turned round in %u, speed up by over 1 m/s in a step %u times; still counts %u / %u\n",
                    e, np, name, ud, (hkb_ok(ud) && hkb_readable(ud, 4, known, nknown)) ? be32(ud) : 0u, hkb_ok(sh) ? be32(sh) : 0u,   /* a body's shape pointer is followed by the game's own contact code every step */
                    be32(e + 0x2C), vm_base[e + 0xA8], be16(e + 0x164) & 7u,
                    bef32(e + 0x100), bef32(e + 0x104), bef32(e + 0x108), top[j].v, top[j].a, top[j].r, win, mv_steps, run, flips, kicks,
                    be16(e + 0xAA) & 0x7Fu, be16(e + 0xAC) & 0x7Fu);
        }
    }
    for (unsigned h = 0; h < MV; h++) { mv[h].win = 0; mv[h].flips = 0; mv[h].kicks = 0; }
    mv_steps = 0;
    steps = 0; rose = 0; fell = 0; woke = 0; slept = 0;
#ifdef _WIN32
    if (mode == 9) {   /* PC only: the first bodies of the first awake and asleep islands, raw, to check the layout */
        static int nd = 0;
        if (nd++ < 3) {
            fprintf(stderr, "[hk-dump] solver info:");
            for (uint32_t o = 0; o < 0x140; o += 4) fprintf(stderr, "%s%08X", (o & 31) ? " " : "\n[hk-dump]   si+", be32(si + o));
            fprintf(stderr, "\n");
            for (int which = 0; which < 2; which++) {
                const uint32_t lp = which ? ip : ap, ln = which ? in : an;
                for (uint32_t i = 0; i < ln && i < 2; i++) {
                    const uint32_t isl = be32(lp + 4 * i);
                    if (!hkb_ok(isl) || be32(isl) != 0x102055B0u) continue;
                    const uint32_t n = be32(isl + 0x50), ep = be32(isl + 0x4C);
                    for (uint32_t k = 0; k < n && k < 2; k++) {
                        const uint32_t e = be32(ep + 4 * k);
                        fprintf(stderr, "[hk-dump] %s island %u (%u bodies) body %u at 0x%08X:", which ? "asleep" : "awake", i, n, k, e);
                        for (uint32_t o = 0; o < 0x1C0; o += 4) fprintf(stderr, "%s%08X", (o & 31) ? " " : "\n[hk-dump]   e+", be32(e + o));
                        fprintf(stderr, "\n");
                    }
                }
            }
        }
    }
#else
    (void)mode;
#endif
}
/* HS_HK_SPINLOG=1 (2026-12-13, thread "Fix spinning corpses in The Escape"): READ ONLY, like HS_HK_BODYLOG.
 * Dead soldiers were seen spinning in place in 1-4 (The Escape). A ragdoll part that keeps turning
 * fast for seconds while it hardly moves is not a fall. Every world step (at its entry, the stepping thread, no job
 * running) the awake dynamic bodies are read; a body turning faster than HS_HK_SPIN_RAD (default 6 rad/s, about
 * one turn a second) is followed in a small table. One that stays above it for 2 s gets one "[hk-spin]" line
 * (where, how fast, about which axis, how far it moved, its type, filter word, sleep class and island size) and a
 * second line if it is still turning after 10 s. Every 10 s a "[hk-spin] 10 s:" line counts bodies over the limit.
 * Writes nothing the game reads. Layout as in hk_bodylog above. */
static void hk_spinlog(const ppu_context* ctx)
{
    struct Spin { uint32_t e; long long t0, tlast; float x0, y0, z0, amax; double asum, ax, ay, az; unsigned n, reported; };
    static Spin tab[64]; static unsigned ntab = 0;
    static long long next10 = 0; static unsigned steps = 0, over_steps = 0, over_max = 0, started = 0, long2 = 0, long10 = 0, dropped = 0;
    static const float lim = [] { const char* e = std::getenv("HS_HK_SPIN_RAD"); return (e && *e) ? (float)std::atof(e) : 6.0f; }();
    const uint32_t w = (uint32_t)ctx->gpr[3];
    if (!hkb_ok(w) || be32(w) != 0x10204820u) return;
    const uint32_t ap = be32(w + 0x28), an = be32(w + 0x2C);
    if (an > 8192u || (an && !hkb_ok(ap))) return;
    const long long now = now_ticks(), sec = g_freq.QuadPart;
    unsigned over = 0;
    steps++;
    for (uint32_t i = 0; i < an; i++) {
        const uint32_t isl = be32(ap + 4 * i);
        if (!hkb_ok(isl) || be32(isl) != 0x102055B0u) continue;
        const uint32_t n = be32(isl + 0x50), ep = be32(isl + 0x4C);
        if (n > 16384u || (n && !hkb_ok(ep))) continue;
        for (uint32_t k = 0; k < n; k++) {
            const uint32_t e = be32(ep + 4 * k);
            if (!hkb_ok(e)) continue;
            const uint8_t type = vm_base[e + 0xA8];
            if (type >= 6) continue;                       /* keyframed / fixed: driven by the game, not the solver */
            const float ax = bef32(e + 0x190), ay = bef32(e + 0x194), az = bef32(e + 0x198);
            const float a2 = ax * ax + ay * ay + az * az;
            if (!(a2 > lim * lim)) continue;               /* also skips NaN */
            over++;
            const float a = std::sqrt(a2);
            unsigned j = 0;
            while (j < ntab && tab[j].e != e) j++;
            if (j == ntab) {
                if (ntab == 64) { dropped++; continue; }
                Spin& s = tab[ntab++];
                s = Spin{}; s.e = e; s.t0 = now; s.x0 = bef32(e + 0x100); s.y0 = bef32(e + 0x104); s.z0 = bef32(e + 0x108);
                started++;
            }
            Spin& s = tab[j];
            s.tlast = now; s.n++; s.asum += a; if (a > s.amax) s.amax = a;
            s.ax += ax; s.ay += ay; s.az += az;            /* summed axis: a steady spin keeps one axis, a tumble cancels */
            const int due = (s.reported == 0 && now - s.t0 >= 2 * sec) ? 1 : (s.reported == 1 && now - s.t0 >= 10 * sec) ? 2 : 0;
            if (due) {
                s.reported = (unsigned)due;
                if (due == 1) long2++; else long10++;
                const float x = bef32(e + 0x100), y = bef32(e + 0x104), z = bef32(e + 0x108);
                const float vx = bef32(e + 0x180), vy = bef32(e + 0x184), vz = bef32(e + 0x188);
                const double am = s.asum / s.n, al = std::sqrt(s.ax * s.ax + s.ay * s.ay + s.az * s.az);
                const float dx = x - s.x0, dy = y - s.y0, dz = z - s.z0;
                fprintf(stderr, "[hk-spin] body 0x%08X turning %s %.1f s: %.1f rad/s on average (max %.1f), axis held %.0f%% (%.2f %.2f %.2f), "
                                "speed now %.2f m/s, moved %.2f m, at (%.1f %.1f %.1f); type %u, filter %08X, class %u, island of %u, %u steps\n",
                        e, due == 1 ? "for" : "STILL after", (double)(now - s.t0) / (double)sec, am, (double)s.amax,
                        am > 0 ? 100.0 * al / (am * s.n) : 0.0, al > 0 ? s.ax / al : 0.0, al > 0 ? s.ay / al : 0.0, al > 0 ? s.az / al : 0.0,
                        std::sqrt(vx * vx + vy * vy + vz * vz), std::sqrt(dx * dx + dy * dy + dz * dz), x, y, z,
                        type, be32(e + 0x2C), be16(e + 0x164) & 7u, n, s.n);
            }
        }
    }
    if (over) over_steps++;
    if (over > over_max) over_max = over;
    /* a body not over the limit for 0.25 s leaves the table */
    for (unsigned j = 0; j < ntab;) { if (now - tab[j].tlast > sec / 4) tab[j] = tab[--ntab]; else j++; }
    if (!next10) next10 = now + 10 * sec;
    if (now >= next10) {
        next10 = now + 10 * sec;
        fprintf(stderr, "[hk-spin] 10 s: %u steps, %u with a body over %.1f rad/s (most at once %u); %u bodies began turning fast, "
                        "%u kept it up 2 s, %u kept it up 10 s, %u now in the table%s\n",
                steps, over_steps, (double)lim, over_max, started, long2, long10, ntab, dropped ? " (table full at times)" : "");
        steps = over_steps = over_max = started = long2 = long10 = dropped = 0;
    }
}
extern "C" void hs_hk_fire(unsigned addr, ppu_context* ctx, void (*body)(ppu_context*))
{
    const int need = hk_quiet_need();
    if (!need) { body(ctx); return; }
    const int in = t_hk_sector > 0;
    if (need & 2) {
        const int k = hk_fire_kind(addr);
        g_hk_fires[in][k].fetch_add(1, std::memory_order_relaxed);
        g_hk_st[g_hk_rules_on ? 1 : 0][in ? 14 : 6 + k].fetch_add(1, std::memory_order_relaxed);
        const uint32_t ent = (uint32_t)ctx->gpr[3];
        const unsigned nl = (k >= 4 && ent >= 0x10000u && ent < 0x40000000u) ? be16(ent + 0x1D4u) : 0;
        if (!in && (k == 0 || k == 2 || k == 3 || nl)) {
            static const char* const kn[8] = { "world added", "world confirmed", "world removed", "world process",
                                               "entity added", "entity confirmed", "entity removed", "entity process" };
            char key[280];
            const int n = snprintf(key, sizeof key, "%-16s ", kn[k]);
            hk_chain(ctx, key + n, sizeof key - (size_t)n);
            std::lock_guard<std::mutex> lk(g_hk_site_mx);
            auto& s = g_hk_sites[key];
            s.first++; s.second += nl;
        }
    }
    if ((need & 1) && in) {
        static const int notes = flag("HS_HK_NOTES");
        if (need & 2) g_hk_skipped.fetch_add(1, std::memory_order_relaxed);
        if (notes) hk_notes_fire(addr, ctx, body);
        return;
    }
    if (hs_hkhelp_on()) { std::lock_guard<std::recursive_mutex> lk(g_note_listener_mx); body(ctx); return; }
    body(ctx);
}
/* The game's collision filter (func_009AFCCC, the pair test of its hkpCollisionFilter class, virtual table at
 * 0x101EB574: the broadphase's pair test and, through func_009AE1D4, the narrowphase's test of a mesh's children
 * both end here). In the game as shipped only one PPU thread runs it at a time: the narrowphase jobs run on the
 * SPUs with the SPU program's own filter. With the helper thread in a step (hs_hkhelp.cpp) two PPU threads run
 * narrowphase jobs, so while a step is open for the helper the filter takes one caller at a time, with the same
 * lock as the game's contact listener: the game's own code inside a narrowphase job never runs on two PPU
 * threads at once. (What the filter reaches by direct calls writes shared data only in the transform update
 * func_006D21E0, under the game's own lock; its virtual calls are not followed, hence the lock.)
 * No helper, or the helper out of the step: the plain call. */
extern "C" void hs_hk_filter(ppu_context* ctx, void (*body)(ppu_context*))
{
    if (hs_hkhelp_on()) { std::lock_guard<std::recursive_mutex> lk(g_note_listener_mx); body(ctx); return; }
    body(ctx);
}
/* HS_HK_PHASELOG=1 (read only, off unless set): where the stepping thread's time inside Havok's world step goes,
 * a table every 5 s. Built on the hooks the lifted code already has, clock = the CPU's time stamp counter (a
 * clock call is a system call on the PS5). Exclusive times:
 *   job type N    = from the job loop's last boundary to the next finishJobAndGetNextJob call (func_00E24108,
 *                   r5 = the job just done, its type the u16 at +0; 13 = agent sector = narrowphase)
 *   job queue     = inside func_00E24108 (the lock, taking the next job, and the wait for the SPU tasks: the
 *                   wait itself is also in the [waitlog] line of lr 0x00E245EC)
 *   TOI           = func_00C4BE74 (time-of-impact handling)
 *   listeners     = the game's four contact listeners (func_009B48E4 / 009B4844 / 009B3DF0 / 009B492C)
 *   pass rest     = the job loop func_00BEDA94 outside all of those
 *   step rest     = the world step func_00BD5C88 outside the job loop (broadphase, island upkeep, set-up) */
static inline uint64_t hkp_tsc() {
#if defined(__x86_64__) || defined(_M_X64)
    return __builtin_ia32_rdtsc();
#else
    return (uint64_t)now_ticks();
#endif
}
namespace hkp {
enum { C_STEP = 0, C_TOI, C_LIS, C_QUEUE, C_PASS, C_JOB0, NJ = 24, NC = C_JOB0 + NJ };
thread_local struct { int in, sp; uint8_t st[24]; uint64_t last, pend; } t;
uint64_t acc[NC], cnt[NC]; uint64_t steps, sector;
uint64_t tsc0; long long qpc0, next;
bool turns;                                  /* tables are printed at turn changes (hs_hk_turn), not by the clock */
/* the table of the steps since the last one; called on the stepping thread between two steps' events */
void flush(uint64_t now, long long q, const char* label)
{
    const double us_per = (now > tsc0) ? (double)(q - qpc0) * 1e6 / (double)g_freq.QuadPart / (double)(now - tsc0) : 0.0;
    uint64_t tot = 0; for (int c = 0; c < NC; c++) tot += acc[c];
    if (steps) {
        char line[1500]; int n = 0;
        n += snprintf(line + n, sizeof line - n, "[hk-phase]%s%s %llu world steps in %.1f s, %.0f us a step on the stepping thread: step rest %.0f, pass rest %.0f (%llu passes), "
                      "job queue %.0f (%llu calls), TOI %.0f (%llu), listeners %.0f (%llu calls); jobs by type (us a step, jobs a step):",
                      label ? " turn " : "", label ? label : "", (unsigned long long)steps, (double)(q - qpc0) / (double)g_freq.QuadPart, (double)tot * us_per / (double)steps,
                      (double)acc[C_STEP] * us_per / (double)steps, (double)acc[C_PASS] * us_per / (double)steps, (unsigned long long)cnt[C_PASS],
                      (double)acc[C_QUEUE] * us_per / (double)steps, (unsigned long long)cnt[C_QUEUE],
                      (double)acc[C_TOI] * us_per / (double)steps, (unsigned long long)cnt[C_TOI],
                      (double)acc[C_LIS] * us_per / (double)steps, (unsigned long long)cnt[C_LIS]);
        for (int j = 0; j < NJ && n < (int)sizeof line - 48; j++) if (cnt[C_JOB0 + j])
            n += snprintf(line + n, sizeof line - n, " %d: %.0f, %.1f;", j, (double)acc[C_JOB0 + j] * us_per / (double)steps, (double)cnt[C_JOB0 + j] / (double)steps);
        fprintf(stderr, "%s sector handler entries %.1f a step\n", line, (double)sector / (double)steps);
    }
    for (int c = 0; c < NC; c++) { acc[c] = 0; cnt[c] = 0; }
    steps = 0; sector = 0; qpc0 = q; next = q + 5 * g_freq.QuadPart;
    tsc0 = hkp_tsc();                                  /* after the print: its time belongs to no table */
}
}  // namespace hkp
static void hk_phase(uint32_t addr, int after, ppu_context* ctx)
{
    using namespace hkp;
    const uint64_t now = hkp_tsc();
    if (addr == 0x00BD5C88u) {
        if (!after) { if (t.in++ == 0) { t.sp = 0; t.st[0] = C_STEP; t.last = now; t.pend = 0; } return; }
        if (t.in <= 0 || --t.in > 0) return;
        acc[t.st[t.sp]] += now - t.last; steps++; cnt[C_STEP]++;
        if (turns) return;
        const long long q = now_ticks();
        if (!next) { next = q + 5 * g_freq.QuadPart; tsc0 = now; qpc0 = q; }
        if (q >= next) flush(now, q, nullptr);
        return;
    }
    if (t.in <= 0) return;                                       /* not the stepping thread, or outside the step */
    const int top = t.st[t.sp];
    const uint64_t d = now - t.last; t.last = now;
    acc[top] += d; if (top == C_PASS) t.pend += d;
    if (addr == 0x00BEFA84u) { if (!after) sector++; return; }
    int cat;
    if (addr == 0x00BEDA94u) cat = C_PASS;
    else if (addr == 0x00E24108u) cat = C_QUEUE;
    else if (addr == 0x00C4BE74u) cat = C_TOI;
    else cat = C_LIS;
    if (!after) {
        if (cat == C_QUEUE && top == C_PASS) {                    /* a job of the loop just ended: its time so far goes to its type */
            const uint32_t job = (uint32_t)ctx->gpr[5];
            const unsigned ty = hkb_ok(job) ? be16(job) : 0xFFFFu;
            if (ty < (unsigned)NJ) { acc[C_PASS] -= t.pend; acc[C_JOB0 + ty] += t.pend; cnt[C_JOB0 + ty]++; }
            t.pend = 0;
        }
        if (cat == C_PASS) t.pend = 0;
        if (t.sp < 23) t.st[++t.sp] = (uint8_t)cat;
        cnt[cat]++;
    }
    else if (t.sp > 0 && t.st[t.sp] == cat) { t.sp--; if (cat == C_PASS) t.pend = 0; }
}

extern "C" unsigned cellGcm_flip_request_count(void);   /* the game's flips (cellGcmSys.c); until 12-25 presents, which can show one flip twice */
/* A turn of an on/off switch ended (hs_hkhelp.cpp, on the stepping thread at a world step's entry): one line with
 * that turn's own frames and FPS, and with HS_HK_PHASELOG the turn's own phase table, so that no table mixes two
 * states. ended == nullptr: the first turn starts. */
extern "C" void hs_hk_turn(const char* tag, const char* ended)
{
    static long long q0 = 0; static unsigned f0 = 0;
    static const int phaselog = flag("HS_HK_PHASELOG");
    const long long q = now_ticks(); const unsigned f = cellGcm_flip_request_count();
    if (ended && q0) {
        const double sec = (double)(q - q0) / (double)g_freq.QuadPart;
        fprintf(stderr, "[%s] turn %s: %u frames in %.3f s = %.2f FPS\n", tag, ended, f - f0, sec, sec > 0 ? (double)(f - f0) / sec : 0.0);
    }
    if (phaselog) {
        const uint64_t now = hkp_tsc();
        if (hkp::turns && ended) hkp::flush(now, q, ended);
        else { for (int c = 0; c < hkp::NC; c++) { hkp::acc[c] = 0; hkp::cnt[c] = 0; } hkp::steps = 0; hkp::sector = 0; hkp::qpc0 = q; hkp::tsc0 = hkp_tsc(); }
        hkp::turns = true;
        if (hkp::t.in > 0) hkp::t.last = hkp_tsc();   /* the print's time is not the step's */
    }
    q0 = now_ticks(); f0 = cellGcm_flip_request_count();
}
/* HS_PN_AB's turn line ([pnturn], hs_pn.cpp): clock ticks main spent in its three waits for SPU jobs: 0 the list wait (0xCAE0E8),
 * 1 the drain wait (0xCAE13C), 2 the culling poll (0xCADCC8 asked from 0x78E078; the time between two asks of one spin) */
extern "C" { int hs_pn_waits = 0; uint64_t hs_pn_wait_tsc[3] = {}; }
static void pn_wait_note(unsigned addr, ppu_context* ctx, int after) {
    static uint64_t t0[2] = {}, poll = 0;
    if (ctx->thread_id != 1) return;
    const uint64_t t = hkp_tsc();
    if (addr == 0x00CADCC8u) { if ((uint32_t)ctx->lr == 0x0078E078u) { if (t - poll < 60000u) __atomic_fetch_add(&hs_pn_wait_tsc[2], t - poll, __ATOMIC_RELAXED); poll = t; } return; }
    const int w = addr == 0x00CAE13Cu;
    if (!after) t0[w] = t; else if (t0[w]) { __atomic_fetch_add(&hs_pn_wait_tsc[w], t - t0[w], __ATOMIC_RELAXED); t0[w] = 0; }
}
extern "C" void hs_longwait_hook(ppu_context*, int loop, int after);   /* hs_longwait.cpp: HS_LONGWAIT */
extern "C" void hs_heapchk(ppu_context*, const char*);   /* test only, hs_trap.cpp */
/* HS_PADLOG=1 (lab builds): what main makes of the pad, a line only on a change. main's reader 0x00B43274 (once a frame, object in r3) is the one place
 * where the game decides what is NEWLY pressed; menus and prompts take it from there. Seven pads of 0x6D0 bytes: +0 connection state, +4 buttons
 * now, +0x50 newly released, +0x54 newly pressed; +0x6C8 bit 0/1 = what kind of pad. */
extern "C" int hs_pn_on;
extern "C" unsigned long long ps3_qpc_us(void);
extern "C" unsigned long long cellGcm_flips_completed(void);
extern "C" volatile uint32_t hs_main_pad_obj;      /* hs_shotlog.h */
static void padlog_hook(ppu_context* ctx, int after) {
    if (!after) hs_main_pad_obj = (uint32_t)ctx->gpr[3];
    static const bool on = [] { const char* e = std::getenv("HS_PADLOG"); return e && *e == '1'; }();
    if (!on) return;
    static unsigned long long first; if (!first) first = ps3_qpc_us(); if (ps3_qpc_us() - first > 3600000000ull) return;      /* the first hour */
    static thread_local uint32_t obj; static uint32_t was[7], st[7]; static int lines; static unsigned reads; static unsigned long long t0;
    if (!after) { obj = (uint32_t)ctx->gpr[3]; return; }
    const unsigned long long t = ps3_qpc_us(), f = cellGcm_flips_completed();
    if (!reads++) std::fprintf(stderr, "[padlog] 3 main's reader runs: object %08x, thread %u\n", obj, (unsigned)ctx->thread_id);
    else if (t - t0 > 200000 && lines < 20000) { lines++; std::fprintf(stderr, "[padlog] 3 main: %llu ms since its last look at the pad (the game's queue holds 20 readings) | %.3f s flip %llu\n", (t - t0) / 1000, t / 1e6, f); }
    t0 = t;
    for (uint32_t i = 0; i < 7; i++) {
        const uint32_t p = obj + i * 0x6D0u, s = be32(p), now = be32(p + 4), up = be32(p + 0x50), down = be32(p + 0x54);
        if ((now != was[i] || s != st[i]) && lines < 20000) { lines++;
            std::fprintf(stderr, "[padlog] 3 main: pad %u buttons %04x -> %04x, newly pressed %04x, released %04x, state %u -> %u, read %u, %s code | %.3f s flip %llu\n",
                         i, was[i], now, down, up, st[i], s, reads, hs_pn_on == 1 ? "native" : "old", t / 1e6, f); }
        was[i] = now; st[i] = s;
    }
}
extern "C" void hs_hook(unsigned addr, ppu_context* ctx, int after) {
    if (addr == 0x00BD5C88u) hs_heapchk(ctx, after ? "after the physics step" : "before the physics step"); else if (addr == 0x00E24108u) hs_heapchk(ctx, after ? "after the wait for the physics tasks" : "before the wait for the physics tasks");
    if (addr == 0x00B43274u) { padlog_hook(ctx, after); return; }
    if (addr == 0x00BD5C88u || addr == 0x00E24108u) hs_longwait_hook(ctx, addr == 0x00E24108u, after);
    if (hs_pn_waits && (addr == 0x00CADCC8u || addr == 0x00CAE0E8u || addr == 0x00CAE13Cu)) pn_wait_note(addr, ctx, after);
    static const int prof = flag("HS_JOBPROF"), obs = flag("HS_JOBOBS");
    static const int prof_level = prof ? std::atoi(std::getenv("HS_JOBPROF")) : 0;
    static const bool init = (QueryPerformanceFrequency(&g_freq), true);
    (void)init;
    if (addr == 0x00CADCC8u) {                        /* HS_CLIP_SPIN: the culling poll (asked in a spin: keep this short) */
        if (after && clip_spin_v() && (uint32_t)ctx->lr == 0x0078E078u) clip_spin_after(ctx);
        return;
    }
    static const int fpslog = flag("HS_FPS_LOG");
    if (addr == 0x00779C04u && fpslog && !after) {   /* the game's vblank handler: calls per second */
        static std::atomic<long> n{0}; static long long last = 0;
        n++;
        const long long t = now_ticks();
        if (!last) last = t;
        if (t - last >= 2 * g_freq.QuadPart) {
            fprintf(stderr, "[hs_fps] vblank handler %.1f calls/s\n", n.exchange(0) * (double)g_freq.QuadPart / (t - last));
            last = t;
        }
        return;
    }
    /* HS_TUT_LOG=1: calls into the CTutorialManager Lua bindings (EBOOT table at
     * 0xF10C2C: descriptors 0xEB60E0/0xEB61B0/0xEB5F08/0xEB5F10). Says whether
     * the walk-in (location) tutorials ever reach the tutorial manager. */
    static const int tutlog = flag("HS_TUT_LOG");
    if (tutlog && !after && (addr == 0x005621D0u || addr == 0x0056214Cu || addr == 0x00562328u || addr == 0x005623D8u)) {
        static std::atomic<int> lines{0};
        static const long long t0 = now_ticks();
        if (lines.fetch_add(1) < 4000)
            fprintf(stderr, "[tut] t=%.2fs func %08X r3=%08llX r4=%08llX r5=%08llX lr=%08llX\n",
                    (double)(now_ticks() - t0) / (double)g_freq.QuadPart, addr,
                    (unsigned long long)ctx->gpr[3], (unsigned long long)ctx->gpr[4],
                    (unsigned long long)ctx->gpr[5], (unsigned long long)ctx->lr);
        return;
    }
    static const int phaselog = flag("HS_HK_PHASELOG");
    if (phaselog && (addr == 0x00BD5C88u || addr == 0x00BEDA94u || addr == 0x00E24108u || addr == 0x00BEFA84u || addr == 0x00C4BE74u ||
                     addr == 0x009B48E4u || addr == 0x009B4844u || addr == 0x009B3DF0u || addr == 0x009B492Cu)) hk_phase(addr, after, ctx);
    /* PS3_FTRACE kind 24: Havok's step on the PPU. who = guest addr, a = addr,
     * b = caller lr. 0xBD5C88 the world step, 0xBEDA94 one simulation pass (its
     * phases each run 0xE24108), 0xE24108 the PPU's job loop (takes jobs, then
     * waits on hkSem at 0xE245EC until the SPU tasks finish theirs). */
    /* HS_HK_QUIET: inside the agent sector job's PPU handler (see hs_hk_fire) */
    if (addr == 0x00BEFA84u) {
        if (!after) { t_hk_sector++; g_hk_sector_jobs.fetch_add(1, std::memory_order_relaxed); }
        else if (t_hk_sector > 0) t_hk_sector--;
        return;
    }
    /* diagnostic (HS_HK_QUIET_LOG): TOI events added on PPU threads (func_00C4D504), TOI events handled (func_00C4BE74) */
    if (addr == 0x00C4D504u) { if (!after) g_hk_toi[t_hk_sector > 0 ? 1 : 0].fetch_add(1, std::memory_order_relaxed); return; }
    if (addr == 0x00C4BE74u) { if (!after) { g_hk_toi[2].fetch_add(1, std::memory_order_relaxed); g_hk_st[g_hk_rules_on ? 1 : 0][15].fetch_add(1, std::memory_order_relaxed); } return; }
    if (addr == 0x009B48E4u || addr == 0x009B4844u || addr == 0x009B3DF0u || addr == 0x009B492Cu) {   /* the game's contact listeners */
        if (!after) g_hk_st[g_hk_rules_on ? 1 : 0][addr == 0x009B48E4u ? 0 : addr == 0x009B4844u ? 1 : addr == 0x009B3DF0u ? 2 : 3].fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (addr == 0x00BD5C88u && after && (hk_quiet_need() & 2)) {
        static long long last = 0;
        const long long now = now_ticks();
        const int s = g_hk_rules_on ? 1 : 0;
        g_hk_st[s][4].fetch_add(1, std::memory_order_relaxed);
        if (last) g_hk_st[s][5].fetch_add((unsigned long long)(now - last), std::memory_order_relaxed);
        last = now;
    }
    if (addr == 0x00BD5C88u && after && (hk_quiet_need() & 2)) {
        hk_quiet_report();
        static long long nnext = 0;
        const long long nt = now_ticks();
        if (nt >= nnext) { if (nnext) hk_notes_report(); nnext = nt + 10 * g_freq.QuadPart; }
    }
    if (addr == 0x00BD5C88u || addr == 0x00BEDA94u || addr == 0x00E24108u) {
        if (addr == 0x00BD5C88u) hs_pn_main_tick();   /* main notes its own CPU time for the turn line */ if (addr == 0x00BD5C88u && !g_hs_main_ctx) { g_hs_main_tid = GetCurrentThreadId(); g_hs_main_ctx = ctx; hs_pn_main_is(ctx); }
        if (!after && addr != 0x00BEDA94u) hk_mode_apply(ctx, addr == 0x00BD5C88u);
        /* helpers: main opens and closes each world step for them; a helper's job-loop
         * call never sleeps on the queue (r8 = waitStatus, 1 = do not wait) */
        if (addr == 0x00BD5C88u) {
            g_ps3_hk_step = after ? 0 : 1;      /* HS_JOB_STEP (wwsjob_native.c) */
            if (!after) { hs_hkhelp_begin(ctx, g_hk_rules_on); hk_spu_collide_apply(hs_hkhelp_on()); }
            else hs_hkhelp_end(ctx);
        }
        else if (addr == 0x00E24108u && !after && hs_hkhelp_count() > 0 && hs_hkhelp_is(ctx)) ctx->gpr[8] = 1;
        /* HS_HK_STEPLOG=1: the world step's wall time on the stepping thread, split by state
         * (the game's rules; HS_HK_MODE's rules without / with the helper in the step), for
         * HS_HK_MODE_AB and HS_HK_HELPERS_AB; totals once a minute */
        /* HS_HK_BODYLOG=9 (PC only, a one-off look): the world object's words at the step's entry, every
         * (pointer, size, capacity) triple in them and the first elements' words, to find the island lists */
        static const int bodylog = flag_int("HS_HK_BODYLOG");
        if (addr == 0x00BD5C88u && !after) hs_fight_world = (uint32_t)ctx->gpr[3];   /* hs_fight.cpp counts its bodies, once a pass */
#ifdef _WIN32
        if (bodylog == 9 && addr == 0x00BD5C88u && !after) {
            static long long nextd = 0; static int nd = 0;
            const long long nowd = now_ticks();
            auto ok = [](uint32_t ea, uint32_t n) -> bool {
                if (ea < 0x10000u || ea > 0xE0000000u || (ea & 3u)) return false;
                MEMORY_BASIC_INFORMATION mi;
                if (!VirtualQuery(vm_base + ea, &mi, sizeof mi)) return false;
                return mi.State == MEM_COMMIT && !(mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) &&
                       (uintptr_t)(vm_base + ea) + n <= (uintptr_t)mi.BaseAddress + mi.RegionSize;
            };
            if (nowd >= nextd && nd < 8) {
                nextd = nowd + 10 * g_freq.QuadPart; nd++;
                const uint32_t w = (uint32_t)ctx->gpr[3];
                fprintf(stderr, "[hk-dump] #%d world 0x%08X (f1 %.4f, lr 0x%08X)\n", nd, w, (double)ctx->fpr[1], (uint32_t)ctx->lr);
                if (nd == 1) for (uint32_t a = 0x10000000u; a < 0x103D0000u; a += 4)
                    if (((a & 0xFFFu) || ok(a, 4096) || (a += 4092, false)) && be32(a) == w) fprintf(stderr, "[hk-dump]   static word at 0x%08X holds the world pointer\n", a);
                if (ok(w, 0x200)) {
                    for (uint32_t o = 0; o < 0x200; o += 32)
                        fprintf(stderr, "[hk-dump]   w+%03X: %08X %08X %08X %08X %08X %08X %08X %08X\n", o, be32(w + o), be32(w + o + 4), be32(w + o + 8),
                                be32(w + o + 12), be32(w + o + 16), be32(w + o + 20), be32(w + o + 24), be32(w + o + 28));
                    for (uint32_t o = 8; o + 12 <= 0x200; o += 4) {
                        const uint32_t ptr = be32(w + o), sz = be32(w + o + 4), cap = be32(w + o + 8) & 0x3FFFFFFFu;
                        if (!sz || sz > cap || cap > 100000u || !ok(ptr, 4 * sz)) continue;
                        fprintf(stderr, "[hk-dump]   array at w+%03X: ptr %08X size %u cap %u (flags %X):", o, ptr, sz, cap, be32(w + o + 8) >> 30);
                        for (uint32_t i = 0; i < sz && i < 6; i++) fprintf(stderr, " %08X", be32(ptr + 4 * i));
                        fprintf(stderr, "\n");
                        const uint32_t e = be32(ptr);
                        if (ok(e, 0xC0))
                            for (uint32_t q = 0; q < 0xC0; q += 32)
                                fprintf(stderr, "[hk-dump]     [0]+%02X: %08X %08X %08X %08X %08X %08X %08X %08X\n", q, be32(e + q), be32(e + q + 4), be32(e + q + 8),
                                        be32(e + q + 12), be32(e + q + 16), be32(e + q + 20), be32(e + q + 24), be32(e + q + 28));
                    }
                }
            }
        }
#endif
        if (bodylog && addr == 0x00BD5C88u && !after) hk_bodylog(ctx, bodylog);
        static const int spinlog = flag("HS_HK_SPINLOG");
        if (spinlog && addr == 0x00BD5C88u && !after) hk_spinlog(ctx);
        if (hs_late_on > 0 && addr == 0x00BD5C88u) hs_late_step(after);
        static const int steplog = flag("HS_HK_STEPLOG");
        if (steplog && addr == 0x00BD5C88u) {
            static long long t0 = 0, next = 0; static int st = 0;
            static unsigned long long n[3], ticks[3], jobs[3];
            const long long now = now_ticks();
            if (!after) { t0 = now; st = !g_hk_rules_on ? 0 : hs_hkhelp_on() ? 2 : 1; }
            /* every 10 s: the steps taken and their size (f1 at the step's entry = the step's time), to tell a
             * second step a frame of half the size (the step rule 0x9383CC) from two full steps; frames come from
             * the [fps] lines of the same 10 s */
            if (!after) {
                static long long next10 = 0; static unsigned n10 = 0, odd10 = 0; static double sum10 = 0.0, min10 = 1e9, max10 = 0.0;
                static uint32_t odd_lr = 0; static double odd_v = 0.0;
                const double dt = (double)ctx->fpr[1] * 1000.0;
                if (dt > 0.5 && dt < 200.0) { n10++; sum10 += dt; if (dt < min10) min10 = dt; if (dt > max10) max10 = dt; }
                else { odd10++; odd_lr = (uint32_t)ctx->lr; odd_v = dt; }
                if (!next10) next10 = now + 10 * g_freq.QuadPart;
                if (now >= next10) {
                    next10 = now + 10 * g_freq.QuadPart;
                    fprintf(stderr, "[hk-step10] %u world steps in 10 s, step size mean %.2f ms, smallest %.2f, largest %.2f; %u more with no plain size (last %.1f, called from 0x%08X)\n",
                            n10, n10 ? sum10 / (double)n10 : 0.0, n10 ? min10 : 0.0, max10, odd10, odd_v, odd_lr);
                    n10 = 0; odd10 = 0; sum10 = 0.0; min10 = 1e9; max10 = 0.0;
                }
            }
            else if (t0) {
                n[st]++; ticks[st] += (unsigned long long)(now - t0);
                jobs[st] += g_hk_sector_jobs.exchange(0, std::memory_order_relaxed);   /* a helper's last job may fall into the next step */
                if (!next) next = now + 60 * g_freq.QuadPart;
                if (now >= next) {
                    next = now + 60 * g_freq.QuadPart;
                    double us[3];
                    for (int i = 0; i < 3; i++) us[i] = n[i] ? (double)ticks[i] * 1e6 / (double)g_freq.QuadPart / (double)n[i] : 0.0;
                    fprintf(stderr, "[hk-step] world step on the stepping thread: game rules %llu steps, %.1f us a step; "
                                    "HS_HK_MODE rules %llu steps, %.1f us, %.2f sector jobs on the PPU a step; "
                                    "with the helper %llu steps, %.1f us, %.2f sector jobs\n",
                            n[0], us[0], n[1], us[1], n[1] ? (double)jobs[1] / (double)n[1] : 0.0,
                            n[2], us[2], n[2] ? (double)jobs[2] / (double)n[2] : 0.0);
                }
            }
        }
#ifndef _WIN32
        if (addr == 0x00BD5C88u) { static bool once = (ps3_prof_gstack_set(ctx), true); (void)once; }   /* PS5 sampler: guest stacks of main */
#endif
        if (PS3_FT_ON()) {
            static thread_local uint64_t st[3][8]; static thread_local int sd[3];
            const int k = addr == 0x00BD5C88u ? 0 : addr == 0x00BEDA94u ? 1 : 2;
            if (!after) { if (sd[k] < 8) st[k][sd[k]] = ps3_ft_now(); sd[k]++; }
            else if (sd[k] > 0 && --sd[k] < 8)
                ps3_ft_span(24, addr, addr, (uint32_t)ctx->lr, st[k][sd[k]], ps3_ft_now());
        }
        return;
    }
    switch (addr) {
    case 0x00CAE0E8u: {
        if (hs_late_on > 0 && !after) { hs_late_jobwait(ctx, 0); hs_late_wk(ctx, 0, 0); }
        if (ft_secs()) ft_wait(0, after, ctx);
        static const int pause = flag("HS_JOBWAIT_PAUSE");
        if (prof) wait_hook(0, after, ctx, prof_level);
        if (pause && !after) jobwait_pause(ctx);
        else if (!after && main_jobs())
            while (wwsjob_native_help(be32((uint32_t)ctx->gpr[3] + 4), (uint32_t)ctx->gpr[4])) { }
        if (hs_late_on > 0 && after) { hs_late_wk(ctx, 0, 1); hs_late_jobwait(ctx, 1); }
        break;
    }
    case 0x00CAE13Cu:
        if (!after && hs_late_pending) hs_late_drain(ctx);           /* the list is reset behind this wait */
        if (hs_late_on > 0 && !after) hs_late_wk(ctx, 1, 0);
        if (hs_cloth_trace_on()) { static thread_local uint32_t l; if (!after) { hs_cloth_trace_close(); l = be32((uint32_t)ctx->gpr[3] + 4); } else hs_cloth_trace_drained(l); }
        if (ft_secs()) ft_wait(1, after, ctx);
        if (prof) wait_hook(1, after, ctx, prof_level);
        /* the drain wait is for every job of the list: help until none is left to claim, then it spins for the running ones */
        if (!after) {
            const int mj = main_jobs(), lend = main_lend();
            if (mj >= 2 || lend) drain_help(ctx, mj >= 2, lend);
            else if (mj) while (wwsjob_native_help(be32((uint32_t)ctx->gpr[3] + 4), 0x10000u)) { }
        } else { wwsjob_helpers_early_end(); if (hs_late_on > 0) hs_late_wk(ctx, 1, 1); }        /* before the game can reset the list */
        break;
    case 0x00CAE364u:
        if (after) {                              /* WWSJOB_HELPERS_EARLY: a cloth job was pushed */
            static const bool early = std::getenv("WWSJOB_HELPERS_EARLY") || std::getenv("WWSJOB_HELPERS_EARLY_AB");
            const uint32_t hi = (uint32_t)(ctx->gpr[5] >> 32);
            if (early && (hi & 0xFFFF) == 1) {
                const uint32_t m = job_module((uint32_t)ctx->gpr[5], hi >> 16);
                if (m && m < 0xF0000000u && be32(m) == 0x43E2EA02u) wwsjob_helpers_early(be32((uint32_t)ctx->gpr[4] + 4));
            }
        }
        if (ft_secs()) { if (!after) ft_before_push(ctx); else if (g_ft_live.load()) ft_after_push(ctx); }
        if (obs && !after) obs_publish(ctx, 0); break;
    case 0x00CAE3ECu: if (obs && !after) obs_publish(ctx, 1); break;
    }
}

extern "C" void hs_main_group_set(const ppu_context* ctx, uint32_t handle, uint32_t limit) { g_mg = { ctx, handle, limit }; }
/* HS_FRAME_TRACE: a job pushed by func_00B45E04 (port/ext/hs_animsplit.cpp calls this around it) */
extern "C" int hs_ft_on(void) { return ft_secs() > 0; }
extern "C" void hs_ft_anim_push(ppu_context* ctx, uint32_t rec, uint32_t owner, int after) { ft_anim_push(ctx, rec, owner, after); }
