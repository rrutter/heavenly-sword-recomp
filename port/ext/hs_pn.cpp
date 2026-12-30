/* hs_pn.cpp -- the switch, the check and the timing of the native call trees (hs_pn.h, scripts/native/ppu_native.py).
 *
 * HS_PN=0 off (default), 1 on. HS_PN_AB=<s>: with HS_PN=1, on and off in turns of s seconds, "[pn] on" / "[pn] off" in the log.
 *
 * HS_PN=2, check (a build with HS_PN_CHECK): a call of a function that has a native version, now and then, runs twice.
 *   1. The lifted function runs for real, on the real context, and its result is what the game keeps. Every guest read and
 *      write is recorded, and every step that is not a function of memory and registers (library and system calls, the
 *      atomic stores, the clock, calls out of the game's own code) is recorded with its result.
 *   2. The native function runs on a copy of the context in the shadow: reads give what the lifted run saw, writes go to a
 *      side table and never to memory, and the recorded steps are not done again but answered from the record.
 *   Compared: every byte written, live memory only (the stack below the caller's frame is dead, and the slots of the
 *   caller's frame that hold the return address, the condition register and the table pointer are the callee's), the order
 *   and kind of the recorded steps with their first argument, and the result registers the caller may read.
 *   HS_PN_EVERY=<n>: after a function's first 40 checks (HS_PN_FIRST), one call in n (default 199). HS_PN_ONLY=<hex,...>: these alone.
 *   HS_PN_BREAK=<hex>: the control. The native result of that function is spoiled on purpose; the check must report it.
 * HS_PN=3, timing: HS_PN_TIME=<hex,...> run lifted and native in turns, call by call, cycles of both in the log.
 *
 * HS_PN_RELEASE (cmake -DHS_PN_LAB=OFF, the release builder): only on and off are left. No turns, no timing, no count of the other threads' calls (a table
 * lookup at each of them), HS_PN_ALL is always 1: native main for main only has never been proven on the PS5, so no settings file can ask for it. */
#include "ppu_context.h"
#include "hs_native_note.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <string>
#include <vector>
#include <x86intrin.h>
#ifdef _WIN32
#include <windows.h>
#else
#include "win32_compat.h"   /* the toolkit's POSIX Win32 shim: main's CPU clock for the turn line */
#endif

#ifdef HS_PN_CHECK
#include "sys_ppu_thread.h"
#endif
struct pn_entry { uint32_t addr; uint8_t hard, must; uint16_t more; };   /* bit 0 r3, 1 f1, 2 v2: read by a direct caller; returned; set but not returned, as nobody was found to read it */
extern "C" const pn_entry pn_table[];
extern "C" const unsigned pn_table_n;
extern "C" uint8_t* vm_base;
extern "C" { void hs_pn_junk_run(uint32_t addr, ppu_context* ctx, int results); void hs_pn_junk_clean(uint32_t ea); void hs_pn_junk_report(void); }      /* hs_pn_junk.cpp, check builds */
#if !PS3RECOMP_PPU_CTX_TRAMP
extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
#endif
extern "C" uint32_t ppu_hle_inject_base;
extern "C" { int hs_pn_on = -1; int hs_pn_busy = 0; int hs_pn_direct = 0; int hs_pn_two = 0; void hs_replay_lazy_turn(int on); }
/* direct calls through pointers (HS_PN_DIRECT): the expected targets and the lifted function each must be registered to */
struct pn_dtarget { uint32_t addr; void (*lifted)(ppu_context*); };
extern "C" { extern const pn_dtarget pn_dtable[]; extern const unsigned pn_dtable_n; extern void (*ppu_on_replace)(uint32_t addr);
             void (*ps3_icall_probe(ppu_context* ctx, uint32_t addr, int* active))(ppu_context*); }
static int g_dbreak = 0;
static void pn_replaced(uint32_t addr)
{
    for (unsigned i = 0; i < pn_dtable_n; i++) if (pn_dtable[i].addr == addr && __atomic_exchange_n(&hs_pn_direct, 0, __ATOMIC_ACQ_REL))
        std::fprintf(stderr, "[pnd] %08X gets another function: direct calls off for good\n", addr);
}
static void pn_direct_init(int on, ppu_context* ctx)
{
#ifdef HS_PN_RELEASE
    (void)on; (void)ctx; return;      // flown with HS_PN_DIRECT=0: every call through a pointer goes the old way
#endif
    const char* e = std::getenv("HS_PN_DIRECT"); int d = e ? std::atoi(e) : 0;
    if (!on || d <= 0 || !pn_dtable_n) return;
    ppu_on_replace = pn_replaced;
    for (unsigned i = 0; i < pn_dtable_n; i++) { int a; if (ps3_icall_probe(ctx, pn_dtable[i].addr, &a) != pn_dtable[i].lifted) {
        std::fprintf(stderr, "[pnd] %08X is not registered to its lifted function: direct calls off\n", pn_dtable[i].addr); return; } }
    if (const char* q = std::getenv("HS_PN_DIRECT_BREAK")) g_dbreak = std::atoi(q);
    std::fprintf(stderr, "[pnd] direct calls through pointers: %u targets, all registered as expected%s\n", pn_dtable_n, g_dbreak ? ", CONTROL: wrong jumps on purpose" : "");
    __atomic_store_n(&hs_pn_direct, d, __ATOMIC_RELEASE);
    const char* q = std::getenv("HS_PN_DIRECT_AB"); const int ab = q ? std::atoi(q) : 0;
    if (ab > 0) std::thread([ab, d] { int v = 1; for (;;) { std::fprintf(stderr, "[pnd] %s\n", v ? "on" : "off"); std::this_thread::sleep_for(std::chrono::seconds(ab)); v ^= 1;
        int was = v ? 0 : d; if (!__atomic_compare_exchange_n(&hs_pn_direct, &was, v ? d : 0, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return; } }).detach();
}

namespace {
inline void drain(ppu_context* ctx) { while (PPU_TRAMP(ctx)) { void (*f)(void*) = PPU_TRAMP(ctx); PPU_TRAMP(ctx) = nullptr; f(ctx); } }
struct Stat { std::atomic<uint32_t> pad{0}, calls{0}, checked{0}, bad{0}, given{0}, ptr{0}, lent{0}, unread{0}, raced{0}, big{0}, inner{0}; };      /* inner: how often the old run went through it inside a compared call of another function */
std::unordered_map<uint32_t, unsigned>* g_ix; Stat* g_st;
/* the same counts by game thread (HS_PN=2 with HS_PN_ALL=1): each thread has its own turns (HS_PN_FIRST, _EVERY, _BURST). HS_PN_THREADS=2: only the other threads are compared, main runs what HS_PN_REST says */
struct Th { uint32_t id = 0; std::atomic<uint64_t> in{0}, ok{0}, bad{0}, give{0}, race{0}; std::atomic<uint32_t>*n = nullptr, *b = nullptr, *c = nullptr; }; std::atomic<Th*> g_th[512]; std::atomic<uint32_t> g_thn{0}; int g_threads = 1;
Th* th_of(uint32_t id)
{
    static thread_local Th* t = nullptr; if (t && t->id == id) return t;
    t = new Th; t->id = id; t->n = new std::atomic<uint32_t>[pn_table_n](); t->b = new std::atomic<uint32_t>[pn_table_n](); t->c = new std::atomic<uint32_t>[pn_table_n](); const uint32_t k = g_thn++; if (k < 512) g_th[k] = t; return t;
}
/* the same table flat, for the way in of check mode: every call of a function with a native version looks itself up there */
struct Fx { uint32_t addr, i; }; Fx g_fx[1 << 14]; inline uint32_t fx_at(uint32_t a) { return (a * 2654435761u) >> 18; }
inline int fx_find(uint32_t a) { for (uint32_t k = fx_at(a);; k = (k + 1) & 0x3FFF) { if (g_fx[k].addr == a) return (int)g_fx[k].i; if (!g_fx[k].addr) return -1; } }
 int g_oldmark = 0, g_markhit = -1; uint8_t* g_only; int g_every = 199, g_first = 40, g_rest = 0, g_keep = 0, g_self = 0, g_oldrule = 0, g_slots = 0; uint32_t g_break = 0, g_drop = 0, g_spoil = 0; uint32_t g_wrong = 0; uint64_t g_maxops = 3000000ull; size_t g_maxrd = 1500000, g_maxev = 60000; uint32_t g_burst_n = 0; std::string g_burst_file; std::atomic<int> g_burst{0}; std::atomic<uint32_t>* g_bn = nullptr; std::atomic<uint64_t> g_bchecked{0}; std::map<uint64_t, uint32_t> g_args; int g_final = 0; std::map<std::array<uint32_t, 9>, uint32_t> g_unsites; std::mutex g_unmx; std::atomic<uint32_t> g_planted{0}, g_caught{0}, g_handed{0}, g_orderly{0}, g_plend{0}, g_plover{0}, g_plsame{0}, g_plstay{0}, g_plmany{0}, g_plby[4]; int g_trace = 0; bool g_any_only = false;
struct Tm { uint64_t t[2] = {0, 0}, n[2] = {0, 0}; }; std::unordered_map<uint32_t, Tm>* g_tm;
std::mutex g_mu;
std::vector<uint32_t> hexlist(const char* e) { std::vector<uint32_t> v; while (e && *e) { char* q; const unsigned long x = std::strtoul(e, &q, 16); if (q == e) break; v.push_back((uint32_t)x); e = *q ? q + 1 : q; } return v; }
#ifdef HS_PN_CHECK
void report();
#ifdef _WIN32
LONG CALLBACK fault(EXCEPTION_POINTERS* x);
#endif
#endif
/* one line a turn of HS_PN_AB, on every system: the game's own frames (flips, not presents), main's CPU time and its three waits for SPU
 * jobs, each a flip. The first quarter of a second of a turn does not count. The waits spin, so most of them is inside the CPU time too. */
extern "C" unsigned long long cellGcm_flips_completed(void); extern "C" volatile unsigned long g_hs_main_tid; extern "C" { extern int hs_pn_waits; extern uint64_t hs_pn_wait_tsc[3]; }
/* main's own CPU time in 100 ns, noted by main itself once a physics step while turns are on: on the PS5 no thread can read another one's (flight 234's lines had 0.00) */
static uint64_t g_main_cpu = 0;
extern "C" void hs_pn_main_tick(void)
{
    if (!hs_pn_waits) return; FILETIME c, x, k, u; if (!GetThreadTimes(GetCurrentThread(), &c, &x, &k, &u)) return;
    const auto f = [](FILETIME a) { return (uint64_t)a.dwHighDateTime << 32 | a.dwLowDateTime; }; __atomic_store_n(&g_main_cpu, f(k) + f(u), __ATOMIC_RELAXED);
}
extern "C" { extern volatile uint32_t g_rsx_turn_clock; extern volatile int g_rsx_turn_native, g_rsx_turn_geo; }     /* rsx_draw_engine.c: the renderer's turns (HS_GEO) change with ours */
/* HS_PN_PAIR=1, with HS_PN_AB=<s>: the geometry cache's four places take turns on this clock too, two native turns on, two off: all four states in 4 * s seconds,
 * "[pair] <turn> native on|off, cache on|off" as each begins. want: asked of the render thread, which changes over at its next frame; is: what it runs with */
extern "C" volatile int rsx_eng_vcw_want, rsx_eng_vcw_is;
namespace {
void turn_line(int v, int secs, int cache)
{
    static int no = 0; using C = std::chrono::steady_clock; const auto begin = C::now();
    const auto cpu = [] { const uint64_t t = __atomic_load_n(&g_main_cpu, __ATOMIC_RELAXED); return t ? (double)t / 1e4 : -1.0; };
#if defined(__x86_64__) || defined(_M_X64)
    const auto tsc = [] { return (uint64_t)__builtin_ia32_rdtsc(); };
#else
    const auto tsc = [] { return (uint64_t)C::now().time_since_epoch().count(); };
#endif
    std::this_thread::sleep_for(std::chrono::milliseconds(250)); hs_pn_waits = 1;
    const auto t0 = C::now(); const uint64_t c0 = tsc(); const unsigned long long f0 = cellGcm_flips_completed(); const double p0 = cpu(); uint64_t w0[3]; for (int i = 0; i < 3; i++) w0[i] = __atomic_load_n(&hs_pn_wait_tsc[i], __ATOMIC_RELAXED);
    std::this_thread::sleep_until(begin + std::chrono::seconds(secs));
    const double s = std::chrono::duration<double>(C::now() - t0).count(); const uint64_t c1 = tsc(); const unsigned long long f = cellGcm_flips_completed() - f0; const double p1 = cpu(); const double ms = s * 1000 / (double)(c1 - c0), n = f ? (double)f : 1; double w[3];
    for (int i = 0; i < 3; i++) w[i] = (double)(__atomic_load_n(&hs_pn_wait_tsc[i], __ATOMIC_RELAXED) - w0[i]) * ms / n;
    std::fprintf(stderr, "[pnturn] %d %s: %.2f s, %llu flips, %.2f a second, %.2f ms a flip; main's cpu %.2f, list wait %.2f, drain wait %.2f, culling wait %.2f ms a flip%s\n", ++no, v ? "native" : "old", s, f, f / s, s * 1000 / n, p0 >= 0 && p1 >= 0 ? (p1 - p0) / n : -1.0, w[0], w[1], w[2],
        g_rsx_turn_geo == '-' ? "; geometry in place NOT AVAILABLE, today's way" : g_rsx_turn_geo == 'n' ? "; geometry in place, cache on" : g_rsx_turn_geo == 'c' ? "; geometry today's way, cache on" : g_rsx_turn_geo == 't' ? "; geometry today's way, cache off" : g_rsx_turn_geo == 'k' ? "; geometry compared, cache on (no timing)" : cache < 0 ? "" : rsx_eng_vcw_is != cache ? "; cache NOT AS ASKED" : cache ? "; cache on" : "; cache off");
}
}
#ifdef _WIN32
/* HS_PN_PROF=<file>, with HS_PN=1 and HS_PN_AB: samples the game's main thread about 2000 times a second and keeps the turns with
 * and without native code apart, so both sides are the same fight in the same run. The first half second of a turn does not count.
 * One "[pnprof]" line a turn: frames, time, samples in the exe, in the three waits for SPU jobs, outside the exe (asleep in the
 * system, mostly). The file, rewritten every minute: samples by address (rva) for both sides, for scripts/native/pnprof.py. */
}
extern "C" unsigned ppu_boot_frames_presented(void); extern "C" unsigned long long cellGcm_flips_completed(void); extern "C" volatile unsigned long g_hs_main_tid;
void func_00CAE0E8(ppu_context*); void func_00CADCC8(ppu_context*); void func_00CAE13C(ppu_context*);
namespace {
void prof(std::string file)
{
    while (!g_hs_main_tid) std::this_thread::sleep_for(std::chrono::milliseconds(200));
    HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, FALSE, g_hs_main_tid);
    if (!h) { std::fprintf(stderr, "[pnprof] cannot open the main thread\n"); return; }
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr), end = base + ((IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew))->OptionalHeader.SizeOfImage;
    uintptr_t w[3][2] = {}; { const uintptr_t f[3] = {(uintptr_t)func_00CAE0E8, (uintptr_t)func_00CADCC8, (uintptr_t)func_00CAE13C};
        for (int i = 0; i < 3; i++) { DWORD64 b = 0; if (PRUNTIME_FUNCTION e = RtlLookupFunctionEntry(f[i], &b, nullptr)) { w[i][0] = b + e->BeginAddress; w[i][1] = b + e->EndAddress; } } }
    std::unordered_map<uint32_t, uint32_t> hist[2]; hist[0].reserve(1 << 17); hist[1].reserve(1 << 17);
    double secs[2] = {}, frames[2] = {}; auto saved = std::chrono::steady_clock::now();
    for (int turn = 0;; turn++) {
        const auto side = [] { return __atomic_load_n(&hs_pn_on, __ATOMIC_ACQUIRE) && !__atomic_load_n(&hs_pn_two, __ATOMIC_ACQUIRE) ? 1 : 0; };
        const int on = side(); std::this_thread::sleep_for(std::chrono::milliseconds(500));
        const auto t0 = std::chrono::steady_clock::now(); const LONG f0 = (LONG)ppu_boot_frames_presented(); const unsigned long long fl0 = cellGcm_flips_completed(); uint32_t in = 0, wt = 0, out = 0, k = 0; FILETIME c, x, k0, u0, k1, u1; GetThreadTimes(h, &c, &x, &k0, &u0);
        while (side() == on && k < 60000) {
            CONTEXT cx; cx.ContextFlags = CONTEXT_CONTROL; if (SuspendThread(h) == (DWORD)-1) return;
            const BOOL ok = GetThreadContext(h, &cx); ResumeThread(h); k++;
            if (ok) { const uintptr_t pc = cx.Rip; bool wa = false; for (auto& q : w) wa |= pc >= q[0] && pc < q[1];
                if (pc < base || pc >= end) out++; else { in++; wt += wa; } hist[on][pc < base || pc >= end ? 0u : (uint32_t)(pc - base)]++; }
            const auto next = t0 + std::chrono::microseconds(500ll * k); while (std::chrono::steady_clock::now() < next) YieldProcessor();
        }
        const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); const LONG f = (LONG)ppu_boot_frames_presented() - f0; GetThreadTimes(h, &c, &x, &k1, &u1);
        auto ft = [](FILETIME a) { return ((uint64_t)a.dwHighDateTime << 32 | a.dwLowDateTime) / 1e4; }; const double cpu = ft(k1) + ft(u1) - ft(k0) - ft(u0);
        secs[on] += s; frames[on] += f; const double n = in + out ? in + out : 1, m = f > 0 ? s * 1000 / f : 0;
        std::fprintf(stderr, "[pnprof] turn %d %s: %.2f s, %ld frames, %.2f ms a frame; main's own %.3f, waits %.3f, outside %.3f, cpu %.3f ms a frame; samples %u; flips %llu\n", turn, on ? "native" : "lifted", s, (long)f, m, m * (in - wt) / n, m * wt / n, m * out / n, f > 0 ? cpu / f : 0, k, cellGcm_flips_completed() - fl0);
        if (std::chrono::steady_clock::now() - saved > std::chrono::seconds(60)) { saved = std::chrono::steady_clock::now();
            if (FILE* o = std::fopen(file.c_str(), "w")) { for (int i = 0; i < 2; i++) { std::fprintf(o, "side %d secs %.3f frames %.0f\n", i, secs[i], frames[i]); for (auto& q : hist[i]) std::fprintf(o, "%d %X %u\n", i, q.first, q.second); } std::fclose(o); } }
    }
}
#endif
#ifdef HS_PN_CHECK
/* HS_PN=4: nothing native, only counting, untimed: how often the game's main thread enters each function that has a native version, and how
 * many register saves the native text leaves out (by size: 16 a vector, 8 a register, the return address or r2, 4 cr). Every 10 s to HS_PN_COUNT=<file>. */
std::atomic<uint64_t> g_cn[8192], g_cs[17]; std::string g_cfile;
/* FMOD's parameter functions: which kind of unit (table of functions, kind word +0xC4) they get and what its description holds: parameters +0x8C, callbacks +0x94, +0x9C */
std::mutex g_dspm; std::map<std::array<uint32_t, 6>, uint64_t> g_dsp;
void dsp_use(uint32_t f, uint32_t o) { const auto rd = [](uint32_t e) { uint32_t v; memcpy(&v, vm_base + e, 4); return __builtin_bswap32(v); }; const std::array<uint32_t, 6> k{ f, rd(o), rd(o + 0xC4), rd(o + 0x8C), rd(o + 0x94), rd(o + 0x9C) }; std::lock_guard<std::mutex> l(g_dspm); if (g_dsp.size() < 4000 || g_dsp.count(k)) g_dsp[k]++; }
inline bool on_main() { static thread_local int m = -1; if (m < 0) { const unsigned long t = g_hs_main_tid; if (!t) return false; m = GetCurrentThreadId() == t; } return m == 1; }
void count_out() { static uint64_t f0 = 0; static uint64_t c0[8192], s0[17]; const uint64_t f = cellGcm_flips_completed(); FILE* o = std::fopen(g_cfile.c_str(), "a"); if (!o) return;
    std::fprintf(o, "frames %llu saves8 %llu saves16 %llu saves4 %llu\n", (unsigned long long)(f - f0), (unsigned long long)(g_cs[8] - s0[8]), (unsigned long long)(g_cs[16] - s0[16]), (unsigned long long)(g_cs[4] - s0[4]));
    for (unsigned i = 0; i < pn_table_n; i++) { const uint64_t c = g_cn[i]; if (c != c0[i]) std::fprintf(o, "%08X %llu\n", pn_table[i].addr, (unsigned long long)(c - c0[i])); c0[i] = c; }
    { std::lock_guard<std::mutex> l(g_dspm); for (auto& q : g_dsp) std::fprintf(o, "dsp %08X table %08X kind %u params %d set %08X config %08X: %llu\n", q.first[0], q.first[1], q.first[2], (int)q.first[3], q.first[4], q.first[5], (unsigned long long)q.second); g_dsp.clear(); }
    for (int i = 0; i < 17; i++) s0[i] = g_cs[i]; f0 = f; std::fclose(o); }
#endif
void init(ppu_context* ctx)
{
    static std::once_flag f;
    std::call_once(f, [ctx] {
        const char* e = std::getenv("HS_PN"); int on = e && *e ? std::atoi(e) : 0; const char* off = e && *e ? "HS_PN=0 in the settings" : "not switched on (HS_PN=1 in hs-env.txt runs it)";
#ifdef HS_PN_RELEASE
        on = on != 0;
#endif
        if (!pn_table_n) on = 0;
        if (on && ppu_hle_inject_base != 0x20000000u) {      /* hs_pn_mem.h has the GCM poll and put words as numbers */
            std::fprintf(stderr, "[pn] the GCM window is at %08X, not where the native code expects it: off\n", ppu_hle_inject_base); on = 0; off = "the GCM window is not where the native code expects it"; }
        g_ix = new std::unordered_map<uint32_t, unsigned>; for (unsigned i = 0; on && i < pn_table_n; i++) { (*g_ix)[pn_table[i].addr] = i;
            if (pn_table_n > 8192) { std::fprintf(stderr, "[pn] table too small for %u functions\n", pn_table_n); on = 0; break; }
            uint32_t k = fx_at(pn_table[i].addr); while (g_fx[k].addr) k = (k + 1) & 0x3FFF; g_fx[k] = {pn_table[i].addr, i}; }
        g_tm = new std::unordered_map<uint32_t, Tm>;
        if (on == 3) for (uint32_t a : hexlist(std::getenv("HS_PN_TIME"))) (*g_tm)[a];
#ifdef HS_PN_CHECK
        if (on == 4) { const char* q = std::getenv("HS_PN_COUNT"); g_cfile = q && *q ? q : "pn_count.txt"; hs_pn_busy = 1; std::thread([] { for (;;) { std::this_thread::sleep_for(std::chrono::seconds(10)); count_out(); } }).detach(); }
        if (on == 2) {
            g_st = new Stat[pn_table_n]; g_only = new uint8_t[pn_table_n]();
            for (uint32_t a : hexlist(std::getenv("HS_PN_ONLY"))) if (g_ix->count(a)) { g_only[(*g_ix)[a]] = 1; g_any_only = true; }
            if (const char* q = std::getenv("HS_PN_EVERY")) g_every = std::atoi(q) > 0 ? std::atoi(q) : g_every;
            if (const char* q = std::getenv("HS_PN_FIRST")) g_first = std::atoi(q);
            if (const char* q = std::getenv("HS_PN_TWO")) { hs_pn_two = std::atoi(q) > 0; if (hs_pn_two) std::fprintf(stderr, "[pn] the native set WITHOUT the three cuts (HS_PN_TWO builds only)\n"); }
            if (const char* q = std::getenv("HS_PN_REST")) g_rest = std::atoi(q) > 0 ? 1 : 0;      /* what a call that is not checked runs: 0 the lifted code, 1 the native code (for playing) */
            if (const char* q = std::getenv("HS_PN_THREADS")) g_threads = std::atoi(q);
            if (const char* q = std::getenv("HS_PN_KEEP")) g_keep = std::atoi(q);
            /* tests of the check itself. HS_PN_SELF=1: the second run is the OLD code again; =2: and it starts with other values in f30, f31 and cr4, registers the
             * caller owns, which must come back as they went in. HS_PN_OLDRULE=1: the rule for the run's own stack as it was until 2026-12-25 05:30; =2: no such rule, always the run's own byte */
            /* HS_PN_SLOTS=<n>, with HS_PN_TRACE=1 and HS_PN_OLDRULE=2: for the first n stack words in which the runs differ, every access of both runs to the word */
            if (const char* q = std::getenv("HS_PN_SLOTS")) g_slots = std::atoi(q);
            if (const char* q = std::getenv("HS_PN_OLDMARK")) g_oldmark = std::atoi(q); if (const char* q = std::getenv("HS_PN_MARKHIT")) g_markhit = (int)std::strtoul(q, nullptr, 16) & 255;
            if (g_oldmark || g_markhit >= 0) std::fprintf(stderr, "[pn] TEST of the marks: %s rule, mark %d\n", g_oldmark ? "old" : "new", g_markhit);
            if (const char* q = std::getenv("HS_PN_SELF")) g_self = std::atoi(q); if (const char* q = std::getenv("HS_PN_OLDRULE")) g_oldrule = std::atoi(q);
            if (g_self || g_oldrule) std::fprintf(stderr, "[pn] TEST of the check: second run %s, stack rule %s\n", g_self == 3 ? "the PowerPC code itself, junk marked" : g_self == 2 ? "the old code with other values in f30, f31, cr4" : g_self ? "the old code" : "native", g_oldrule == 5 ? "strict, leftovers A5" : g_oldrule == 4 ? "strict, own leftovers" : g_oldrule == 3 ? "strict, import stubs' table pointer unknown" : g_oldrule == 2 ? "strict" : g_oldrule ? "old" : "corrected");
            g_trace = std::getenv("HS_PN_TRACE") ? std::atoi(std::getenv("HS_PN_TRACE")) : 0;
            /* HS_PN_FINAL=1: the pass rule for code that is exact by construction (ppu_native.py --exact 2). Rule 4 (nothing handed over for stack nobody set), and also: the dead frames below the stack
             * pointer and the callee's slots are compared byte for byte, and a value the old run wrote and the native one did not is a difference, no longer only noted ("lent").
             * HS_PN_SPOIL=<n>: control, in every n-th checked call one register the caller keeps comes back wrong */
            if (const char* q = std::getenv("HS_PN_FINAL")) if (std::atoi(q)) { g_final = std::atoi(q); g_oldrule = 4;      /* =2 (code from --exact 3): r3, f1 and v2 must come back the same from every function, whether a result or not */
 std::fprintf(stderr, "[pn] FINAL check: dead frames compared, nothing handed over\n"); }
            /* HS_PN_LONG=1: for the functions that hold half a frame of the game: room for a call of 60 million accesses */
            if (const char* q = std::getenv("HS_PN_LONG")) if (std::atoi(q)) { g_maxops = 60000000ull; g_maxrd = 30000000; g_maxev = 600000; }
            /* HS_PN_BURST=<n>, HS_PN_BURST_FILE=<file>: once that file exists (the battle is on), the next n calls of every function are all compared */
            if (const char* q = std::getenv("HS_PN_BURST")) { g_burst_n = (uint32_t)std::strtoul(q, nullptr, 10); if (const char* z = std::getenv("HS_PN_BURST_FILE")) g_burst_file = z; g_bn = new std::atomic<uint32_t>[pn_table_n](); }
            if (const char* q = std::getenv("HS_PN_WRONG")) g_wrong = (uint32_t)std::strtoul(q, nullptr, 10);      /* control: every n-th value the native run stores into its own stack is wrong in one bit, one in a call at most. Its later reads still get the right one: nothing but the comparison can tell */
            if (const char* q = std::getenv("HS_PN_SPOIL")) g_spoil = (uint32_t)std::strtoul(q, nullptr, 10);
            if (const char* q = std::getenv("HS_PN_DROP")) g_drop = (uint32_t)std::strtoul(q, nullptr, 10);      /* control: every n-th store of the native run into its own stack is lost */
            if (const char* q = std::getenv("HS_PN_BREAK")) g_break = (uint32_t)std::strtoul(q, nullptr, 16);
            if (const char* q = std::getenv("HS_PN_RANGE")) { char* e = nullptr; const uint32_t lo = (uint32_t)std::strtoul(q, &e, 16), hi = *e ? (uint32_t)std::strtoul(e + 1, nullptr, 16) : lo; g_any_only = true; for (unsigned i = 0; i < pn_table_n; i++) if (pn_table[i].addr >= lo && pn_table[i].addr <= hi) g_only[i] = 1; }   /* finding a culprit: HS_PN_RANGE=lo-hi */
#ifdef _WIN32
            AddVectoredExceptionHandler(0, fault);
#endif
            std::thread([] { for (;;) { std::this_thread::sleep_for(std::chrono::seconds(10)); report(); } }).detach();
        }
#else
        if (on == 2) { std::fprintf(stderr, "[pn] this build has no check mode (HS_PN_CHECK): off\n"); on = 0; }
#endif
        pn_direct_init(on, ctx);
#ifdef HS_PN_RELEASE
        const int ab = 0;
#else
        const int ab = std::getenv("HS_PN_AB") ? std::atoi(std::getenv("HS_PN_AB")) : 0;
#endif
        hs_native_say(on, pn_table_n, off);
        std::fprintf(stderr, "[pn] HS_PN=%d, %u native functions%s\n", on, on ? pn_table_n : 0, on == 1 && ab > 0 ? ", in turns" : "");
        /* HS_PN_AB_CUTS=1 (a program with both sets): native code all the time, "on" = with the three cuts, "off" = the first native set without them */
        const bool cuts = std::getenv("HS_PN_AB_CUTS") && std::atoi(std::getenv("HS_PN_AB_CUTS")) > 0; if (cuts) std::fprintf(stderr, "[pn] turns: with and without the three cuts, native both\n");
        /* HS_GEO's turns (port/main.cpp) take this clock as well, a letter a native turn, and hold the cache's switch themselves (c four places, t one) */
        const bool geo = std::getenv("RSX_GEO_TURNS") && on == 1 && ab > 0; if (geo) std::fprintf(stderr, "[pn] the renderer's geometry turns (%s) change with native main's, every %d s\n", std::getenv("RSX_GEO_TURNS"), ab);
        const bool pair = std::getenv("HS_PN_PAIR") && std::atoi(std::getenv("HS_PN_PAIR")) > 0 && on == 1 && ab > 0 && !geo; if (pair) std::fprintf(stderr, "[pair] native main in turns of %d s, the geometry cache in turns of %d s on the same clock\n", ab, 2 * ab);
        if (on == 1 && ab > 0) std::thread([ab, cuts, pair] { int v = 1; for (int t = 0;; t++) { const int c = pair ? !(t & 2) : -1;
            if (pair) { rsx_eng_vcw_want = c; std::fprintf(stderr, "[pair] %d native %s, cache %s\n", t + 1, v ? "on" : "off", c ? "on" : "off"); }
            std::fprintf(stderr, "[pn] %s\n", v ? "on" : "off"); g_rsx_turn_native = v; __atomic_fetch_add(&g_rsx_turn_clock, 1u, __ATOMIC_RELEASE); hs_replay_lazy_turn(v); __atomic_store_n(cuts ? &hs_pn_two : &hs_pn_on, cuts ? !v : v ? 1 : 0, __ATOMIC_RELEASE); turn_line(v, ab, c); v = !v; } }).detach();
        if (on == 3) std::thread([] { for (;;) { std::this_thread::sleep_for(std::chrono::seconds(10)); std::lock_guard<std::mutex> l(g_mu);
            for (auto& p : *g_tm) if (p.second.n[0] > 50 && p.second.n[1] > 50) { const double a = (double)p.second.t[0] / p.second.n[0], b = (double)p.second.t[1] / p.second.n[1];
                std::fprintf(stderr, "[pntime] %08X lifted %.0f native %.0f cycles a call, %+.1f%% (%llu + %llu calls)\n", p.first, a, b, 100 * (b - a) / a, (unsigned long long)p.second.n[0], (unsigned long long)p.second.n[1]); } } }).detach();
        __atomic_store_n(&hs_pn_on, on, __ATOMIC_RELEASE);
#ifdef _WIN32
#ifndef HS_PN_RELEASE
        if (const char* q = std::getenv("HS_PN_PROF")) if (*q && on == 1) std::thread(prof, std::string(q)).detach();
#endif
#endif
    });
}
thread_local int t_force = 0;      /* timing: 1 lifted, 2 native, for everything below the timed call */
#ifdef HS_PN_CHECK
struct Ev { uint8_t kind; uint32_t id; uint64_t arg; uint64_t g[13]; double f[14]; u128 v[20]; uint32_t cr; uint64_t ctr; uint64_t ig[7]; double jf[13]; };      /* ig, jf: r4-r10 and f1-f13 as the call was made */
struct Obs { uint16_t m, ov, bo; uint8_t b[16]; uint32_t by[4]; };      /* ov: bytes the run had written itself and somebody else (a library call, another thread) changed since;
   bo: bytes the run had written itself before the last library call, which may have written the same value over it; by: the store that had written them.
   When the native run's byte there comes from that very store, a function both runs execute put it there for itself (a caller's register it saves), and its own value stands */
struct Rd { uint32_t ea, ep; uint16_t n, ov, own, bo, un, sv; uint8_t b[16]; uint32_t by; };      /* one read of the lifted run, in order: bytes, who wrote them (own: this run; ov: this run, and somebody else since; bo: this run, before the last library call;
   un: stack bytes nobody has set since the frame they lie in was opened, so whatever an earlier call left there: struct padding that gets copied along;
   sv: a register of the caller's, saved there by the lifted code (Havok's job queue copies 128 bytes of a smaller struct and takes such slots along) */
struct Tr { uint32_t ea; uint8_t n, wr; uint32_t ep; uint64_t v; uint32_t by; };
struct Wr { uint16_t m1 = 0, m2 = 0; uint32_t e[16], e2[16], by1[16] = {}, by2[16] = {}, h1[16] = {}, h2[16] = {}; uint8_t old[16], a[16], s[16]; };      /* h1, h2: all values the two runs stored to the byte, in order */
struct Lw { uint32_t ep, ea; uint8_t v; };      /* a byte of the called function's stack that a library call changed */
struct Chk { uint32_t argbad = 0, arg_id = 0; int arg_k = 0;      /* calls out made with another r4 to r10 or f1 (HS_PN_FINAL=3) */
   
    std::vector<Lw> lw; size_t lwc = 0; std::vector<uint8_t> snap, mark;
    int mode = 0; bool give = false; const char* why = ""; uint32_t epoch = 0; size_t ei = 0; uint64_t ops = 0, budget = 0; uint32_t below = 0, planted = 0, pl_ea = 0, pl_by = 0, pl_seq = 0; uint8_t pl_v = 0; bool pl_live = false, endbad = false; uint32_t raced = 0, sp = 0, out_ep = 0, lent = 0, lent_ea = 0; uint32_t unseen = 0, un_ea = 0, un_ep = 0, un_step = 0, un_near = 0; int evbad = 0; char evmsg[160];
    ppu_context* ctx = nullptr; std::vector<uint8_t> unset, unset2; uint32_t lo = 0; uint64_t copied = 0;      /* unset[a - (sp - 0x40000)]: 1 = not set since its frame was opened, 2 = holds a saved register, 4 = set by a function from inside its frame; unset2: 1 = not set since its frame was opened, native run; lo: lowest address marked */
    std::vector<Ev> ev; std::unordered_map<uint64_t, Obs> obs; std::unordered_map<uint32_t, Wr> wr; std::vector<Rd> rd; size_t rc = 0; std::vector<Tr> tr[2]; void* jb[5]; ppu_context sh;
};
thread_local Chk* t_c = nullptr; thread_local uint32_t t_addr = 0, t_ptr = 0; thread_local int t_out = 0;      /* t_out: in a step outside the game's code, where a callback may enter it again */
__attribute__((noinline)) void give(const char* w) { Chk* c = t_c; if (!c->give) { c->give = true; c->why = w; } if (c->mode == 2) __builtin_longjmp(c->jb, 1); }

void traced(uint32_t ea, const void* v, uint32_t n, int wr, uint32_t by = 0) { Chk* c = t_c; auto& t = c->tr[c->mode - 1]; if (t.size() < (g_slots ? 6000000u : g_trace == 4 ? 20000000u : 400000u)) { Tr x{ea, (uint8_t)n, (uint8_t)wr, c->epoch, 0, by}; memcpy(&x.v, v, n < 8 ? n : 8); t.push_back(x); } }
/* HS_PN_TRACE: the first place where the two runs' reads and writes part, leaving out the called function's own stack
 * (HS_PN_TRACE=2: with it, less the lifted code's register saves) */
void told_trace(const Chk& c, uint32_t addr, uint32_t sp)
{
    std::vector<Tr> l[2]; for (int k = 0; k < 2; k++) for (const Tr& t : c.tr[k]) if (g_trace == 2 || !((t.ea < sp && t.ea >= sp - 0x40000u) || (t.ea >= sp + 8 && t.ea < sp + 24) || (t.ea >= sp + 40 && t.ea < sp + 48))) l[k].push_back(t);
    const auto& a = l[0]; const auto& b = l[1]; size_t i = 0, j = 0;
    for (; j < b.size(); i++, j++) {
        size_t y = i; while (y < a.size() && y < i + 600 && !(a[y].ea == b[j].ea && a[y].n == b[j].n && a[y].wr == b[j].wr) && (g_trace == 2 || !a[y].wr)) y++;
        if (y < a.size() && a[y].ea == b[j].ea && a[y].n == b[j].n && a[y].wr == b[j].wr) i = y; else break;
        if (a[i].v != b[j].v && !(a[i].wr && a[i].ea < sp && a[i].ea >= sp - 0x40000u)) {
            const uint64_t p = __builtin_bswap64(a[i].v), q = __builtin_bswap64(b[j].v);
            if (!a[i].wr && a[i].n == 8 && a[i].ea < sp && a[i].ea >= sp - 0x40000u && p < 0xE80000u && q < 0xE80000u && p > 0x10000u && q > 0x10000u) continue;      /* a return address */
            break; }      /* (a saved register written to the stack: other values, no harm) */
    }
    if (j >= b.size()) { std::fprintf(stderr, "[pntrace] %08X the same reads and writes\n", addr); return; }
    std::string s; char q[80];
    { s += " calls"; int n = 0; for (size_t y = i < a.size() ? i : a.size(); y-- > 0 && n < 5;) if (a[y].wr && a[y].ea < 0xE80000u) { snprintf(q, sizeof q, " %08X", a[y].ea); s += q; n++; } s += ";"; }
    for (int k = 0; k < 2; k++) { const auto& t = l[k]; size_t z = k ? j : i; s += k ? " | native" : " lifted";
        for (size_t y = z > 7 ? z - 7 : 0; y < z + 3 && y < t.size(); y++) { snprintf(q, sizeof q, " %s%c%u[%08X]=%llX@%u", y == z ? "**" : "", t[y].wr ? 'W' : 'R', t[y].n, t[y].ea, (unsigned long long)(t[y].n == 4 ? __builtin_bswap32((uint32_t)t[y].v) : t[y].n == 8 ? __builtin_bswap64(t[y].v) : t[y].v), t[y].ep); s += q; } }
    std::fprintf(stderr, "[pntrace] %08X sp %08X at %zu / %zu:%s\n", addr, sp, i, j, s.c_str());
    if (i < a.size() && !a[i].wr) for (int k = 0; k < 2; k++) {      /* who wrote it last, in each run */
        const auto& t = c.tr[k]; const Tr& at = k ? b[j] : a[i]; size_t e = t.size(); while (e-- > 0 && !(t[e].ea == at.ea && t[e].n == at.n && !t[e].wr && t[e].v == at.v && t[e].ep == at.ep)) {}
        if (e == (size_t)-1) continue;
        std::string m; int got = 0; for (size_t y = e; y-- > 0 && got < 4;) if (t[y].wr && t[y].ea < at.ea + at.n && at.ea < t[y].ea + t[y].n && t[y].ea >= 0xE80000u) { snprintf(q, sizeof q, " W%u[%08X]=%llX@%u step back %zu by exe+%X", t[y].n, t[y].ea, (unsigned long long)__builtin_bswap64(t[y].v), t[y].ep, e - y, t[y].by); m += q; got++; }
        if (!k) { int f = 0; for (size_t y = e; y-- > 0 && f < 4;) { const uint64_t w = __builtin_bswap64(t[y].v); if (t[y].wr && t[y].n == 8 && t[y].ea <= at.ea && w > at.ea && w <= sp + 0x1000u) { snprintf(q, sizeof q, "; frame %08X-%llX opened, step back %zu by exe+%X", t[y].ea, (unsigned long long)w, e - y, t[y].by); m += q; f++; } } }
        std::fprintf(stderr, "[pnlast] %08X %s read of %08X by exe+%X: written%s\n", addr, k ? "native" : "lifted", at.ea, t[e].by, got ? m.c_str() : " by nobody"); }
}
#ifdef _WIN32
LONG CALLBACK fault(EXCEPTION_POINTERS* x)      /* last in line: the port's own handlers (pages on demand) come first */
{
    static std::atomic<int> n{0}; const auto* r = x->ExceptionRecord;
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && t_c && n++ < 20)
        std::fprintf(stderr, "[pn] FAULT while checking %08X, run %d: at exe+%llX, address %llX, guest base %llX\n", t_addr, t_c->mode, (unsigned long long)((uintptr_t)r->ExceptionAddress - (uintptr_t)GetModuleHandleA(nullptr)), (unsigned long long)r->ExceptionInformation[1], (unsigned long long)(uintptr_t)vm_base);
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif
/* where in the exe the first strange read of a check came from (scripts/native/where.py names the functions) */
__attribute__((noinline)) void trail()
{
#ifdef _WIN32
    static std::atomic<int> n{0}; if (!g_any_only || n++ >= 6) return;
    void* a[14]; const int k = RtlCaptureStackBackTrace(1, 14, a, nullptr); char s[400]; int p = 0; const uintptr_t b = (uintptr_t)GetModuleHandleA(nullptr);
    for (int i = 0; i < k; i++) p += snprintf(s + p, sizeof s - p, " %llX", (unsigned long long)((uintptr_t)a[i] - b));
    std::fprintf(stderr, "[pntrail] %08X:%s\n", t_addr, s);
#endif
}
bool safe_copy(void* d, uint32_t ea, uint32_t n)
{
#if defined(__MINGW32__)      /* no __try in C++ there. A page the game never touched answers "not there": the call is then not compared, never compared wrongly */
    SIZE_T got = 0; if (ReadProcessMemory(GetCurrentProcess(), vm_base + ea, d, n, &got) && got == n) return true; memset(d, 0, n); return false;
#elif defined(_WIN32)
    __try { memcpy(d, vm_base + ea, n); return true; } __except (1) { memset(d, 0, n); return false; }
#else
    memcpy(d, vm_base + ea, n); return true;
#endif
}
#endif
}

#ifdef HS_PN_CHECK
extern "C" PPU_THREAD_LOCAL ppu_context* g_active_ctx;
extern "C" void ps3_ppu_active_mirror_reset(void);
extern "C" void ps3_ppu_ic_counters(int* depth, int* vcalls, int set);
static thread_local int g_res = 0;
/* on its own, so that nothing of the caller's lives in a register across the way back from give() */
__attribute__((noinline)) static void shadow(void (*native)(ppu_context*), ppu_context* sh) { if (__builtin_setjmp(t_c->jb) == 0) { if (g_self == 3) hs_pn_junk_run(t_addr, sh, g_res); else { native(sh); if (g_self) drain(sh); } } __asm__ volatile("" ::: "memory"); /* no tail call: the frame must stand */ }
#endif
/* a native function was called with another table pointer than the one built into it (the lifted body runs, so no harm): worth knowing */
extern "C" __attribute__((cold, noinline)) void hs_pn_other(uint32_t addr, uint32_t table)
{
    static std::atomic<uint32_t> n{0}; const uint32_t k = n++; if (k < 40 || (k & (k - 1)) == 0) std::fprintf(stderr, "[pn] %08X entered with table %08X: runs lifted (%u so far)\n", addr, table, k + 1);
}
#ifdef HS_PN_CHECK
static thread_local uint32_t t_slot[16], t_sat[16], t_sep[16], t_sown[16], t_spath[16], t_path = 0; static thread_local int t_nslot = 0;
static void told_kept(); static void told_slots(Chk*, uint32_t, uint32_t);
/* HS_PN_KEEP=1 with HS_PN_REST=1: a native call made for real, no shadow: r1, r2, r13-r31, f14-f31, v20-v31 and cr2-cr4 before and after */
static std::atomic<uint64_t> g_keptn{0}, g_keptbad{0};
static int kept_call(uint32_t addr, ppu_context* ctx, void (*native)(ppu_context*))
{
    struct K { uint64_t g[21]; double f[18]; u128 v[12]; uint32_t cr; } a, b;
    const auto take = [ctx](K& k) { memcpy(k.g, &ctx->gpr[1], 16); memcpy(k.g + 2, &ctx->gpr[13], 19 * 8); memcpy(k.f, &ctx->fpr[14], sizeof k.f); memcpy(k.v, &ctx->vr[20], sizeof k.v); k.cr = (uint32_t)ctx->cr & 0x00FFF000u; };
    take(a); native(ctx); drain(ctx); const uint64_t f31 = 0x3FF4000000000000ull; if (addr == g_break) memcpy(&ctx->fpr[31], &f31, 8); /* the control */ take(b); const uint64_t n = ++g_keptn;
    if (memcmp(a.g, b.g, sizeof a.g) || memcmp(a.f, b.f, sizeof a.f) || memcmp(a.v, b.v, sizeof a.v) || a.cr != b.cr) { if (g_keptbad++ < 40) std::fprintf(stderr, "[pnkeep] MISMATCH %08X (native, for real) came back with a changed register of its caller:%s%s%s cr2-4 %06X / %06X\n", addr, memcmp(a.g, b.g, sizeof a.g) ? " r" : "", memcmp(a.f, b.f, sizeof a.f) ? " f" : "", memcmp(a.v, b.v, sizeof a.v) ? " v" : "", a.cr, b.cr); }
    if (!(n & 0xFFFFFF)) std::fprintf(stderr, "[pnkeep] %llu native calls made for real, %llu came back with a changed register of the caller\n", (unsigned long long)n, (unsigned long long)g_keptbad.load());
    return 2;
}
#endif
/* HS_PN_TRACE=4: a byte both runs left the same but not by the same stores: both histories from three stores before they part */
#ifdef HS_PN_CHECK
static void told_hist(Chk& c, uint32_t addr, uint32_t a)
{
    std::vector<Tr> h[2]; for (int m = 0; m < 2; m++) for (auto& q : c.tr[m]) if (q.wr && q.ea <= a && a - q.ea < q.n) h[m].push_back(q);
    const auto at = [&](const Tr& q) { return (uint8_t)(q.v >> 8 * ((a - q.ea) & 7)); };
    size_t k = 0; while (k < h[0].size() && k < h[1].size() && at(h[0][k]) == at(h[1][k])) k++;
    std::fprintf(stderr, "[pnhist] %08X byte %08X: old %zu stores, native %zu, part at number %zu\n", addr, a, h[0].size(), h[1].size(), k);
    for (int m = 0; m < 2; m++) for (size_t i = k > 3 ? k - 3 : 0; i < h[m].size() && i < k + 5; i++) std::fprintf(stderr, "[pnhist]   %s %zu: %02X, %u bytes at %08X = %016llX, step %u, by exe+%X\n", m ? "native" : "old   ", i, at(h[m][i]), h[m][i].n, h[m][i].ea, (unsigned long long)__builtin_bswap64(h[m][i].v), h[m][i].ep, h[m][i].by);
}
#endif
/* a thread that is not main has called a function that has a native form: counted by thread and function, one line per thread each time its count has grown by half */
#ifdef HS_PN_RELEASE
extern "C" int hs_pn_thr(uint32_t, ppu_context*) { return 1; }
#else
extern "C" int hs_pn_thr(uint32_t addr, ppu_context* ctx)
{
    static const int all = std::getenv("HS_PN_ALL") ? std::atoi(std::getenv("HS_PN_ALL")) : 0;
    struct T { std::unordered_map<uint32_t, uint64_t> n; uint64_t sum = 0, next = 1000; }; static thread_local T* t = nullptr; if (!t) t = new T;
    t->n[addr]++;
    if (++t->sum >= t->next) { t->next = t->sum + t->sum / 2; std::vector<std::pair<uint64_t, uint32_t>> v; for (auto& q : t->n) v.push_back({q.second, q.first}); std::sort(v.rbegin(), v.rend());
        std::string s; char b[40]; for (size_t i = 0; i < v.size() && i < 14; i++) { std::snprintf(b, sizeof b, " %08X %llu", v[i].second, (unsigned long long)v[i].first); s += b; }
        std::fprintf(stderr, "[pnthr] thread %u: %llu calls of %zu functions that have a native form, run %s:%s\n", (unsigned)ctx->thread_id, (unsigned long long)t->sum, v.size(), all ? "NATIVE" : "old", s.c_str()); }
    return all;
}
#endif
/* told once where the main thread is known (hs_hooks.cpp): PN_ENTRY takes number 1 for it */
extern "C" void hs_pn_main_is(ppu_context* ctx)
{
#ifdef HS_PN_RELEASE
    const bool all = hs_pn_on > 0;      /* hs_pn_thr says yes to every thread, whatever HS_PN_ALL is */
#else
    const bool all = std::getenv("HS_PN_ALL") && std::atoi(std::getenv("HS_PN_ALL"));
#endif
    if (ctx->thread_id != 1) std::fprintf(stderr, "[pn] MAIN IS THREAD %u, NOT 1: native code will not run on it\n", (unsigned)ctx->thread_id); else std::fprintf(stderr, "[pn] main is thread 1; other threads run the %s code\n", all ? "NATIVE" : "old");
}
extern "C" int hs_pn_enter(uint32_t addr, ppu_context* ctx, void (*native)(ppu_context*), void (*lifted)(ppu_context*))
{
    if (hs_pn_on < 0) init(ctx);
    const int on = hs_pn_on;
    if (on == 0) return 0;
    if (on == 1) return 1;
#ifdef HS_PN_CHECK
    if (on == 4) { if (addr == 0xD1A318u || addr == 0xD1A548u || addr == 0xD1A528u || addr == 0xD1A708u) dsp_use(addr, (uint32_t)ctx->gpr[3]); if (on_main()) { const auto it = g_ix->find(addr); if (it != g_ix->end()) g_cn[it->second]++; } return 0; }
#endif
    if (on == 3) {
        if (t_force) return t_force - 1;
        const auto it = g_tm->find(addr); if (it == g_tm->end()) return 0;
        static std::atomic<uint32_t> turn{0}; const int nat = turn++ & 1; t_force = nat + 1;
        const uint64_t a = __rdtsc(); (nat ? native : lifted)(ctx); drain(ctx); const uint64_t d = __rdtsc() - a; t_force = 0;
        std::lock_guard<std::mutex> l(g_mu); if (d < 40000000ull) { it->second.t[nat] += d; it->second.n[nat]++; } return 2;
    }
#ifdef HS_PN_CHECK
    if (t_ptr) {
        const bool by = t_ptr == addr; t_ptr = 0; const auto q = by ? g_ix->find(addr) : g_ix->end(); static std::atomic<int> told{0};
        if (by && q != g_ix->end() && pn_table[q->second].more && !g_st[q->second].ptr.exchange(1) && told++ < 200) std::fprintf(stderr, "[pn] MISMATCH %08X is called through a pointer and sets results (%d) its native version does not return\n", addr, pn_table[q->second].more);
    }
    if (t_c && g_keep && t_c->mode == 1) {      /* HS_PN_KEEP=1: which function of the lifted run comes back with one of its caller's registers changed? */
        static thread_local uint32_t again = 0; if (again == addr) { again = 0; return 0; }
        double f[18]; memcpy(f, &ctx->fpr[14], sizeof f); const uint32_t cr = (uint32_t)ctx->cr, sp0 = (uint32_t)ctx->gpr[1]; uint64_t g[19]; memcpy(g, &ctx->gpr[13], sizeof g);
        again = addr; lifted(ctx); drain(ctx);
        static std::atomic<int> told{0}; const bool ff = memcmp(f, &ctx->fpr[14], sizeof f), cc = ((uint32_t)ctx->cr ^ cr) & 0x00FFF000u, gg = memcmp(g, &ctx->gpr[13], sizeof g);
        if ((ff || cc || gg || (uint32_t)ctx->gpr[1] != sp0) && told++ < 200) { std::fprintf(stderr, "[pnkeep] %08X in %08X came back with%s%s%s cr %08X / %08X r1 %08X / %08X lr %08X", addr, t_addr, ff ? " floats" : "", cc ? " cr" : "", gg ? " r13-r31" : "", cr, (uint32_t)ctx->cr, sp0, (uint32_t)ctx->gpr[1], (uint32_t)ctx->lr);
            for (int k = 0; k < 18; k++) if (memcmp(&f[k], &ctx->fpr[14 + k], 8)) std::fprintf(stderr, " f%d %a -> %a", 14 + k, f[k], ctx->fpr[14 + k]); std::fprintf(stderr, "\n"); }
        return 2;
    }
    if (t_c) { if (t_c->mode == 1) { const int q = fx_find(addr); if (q >= 0) g_st[q].inner.fetch_add(1, std::memory_order_relaxed); } return t_c->mode == 2 && !g_self ? 1 : 0; }
    if (t_out) return 0;
    const int at = fx_find(addr); if (at < 0) return 0;
    const unsigned i = (unsigned)at; Stat& s = g_st[i]; uint32_t k = s.calls.load(std::memory_order_relaxed); s.calls.store(k + 1, std::memory_order_relaxed); Th* const th = th_of((uint32_t)ctx->thread_id); th->in++; const bool other = ctx->thread_id != 1; if (other) k = th->n[i]++; else if (g_threads == 2) return g_rest;      /* two threads at once may count one call: it only picks which calls are checked */
    if (g_any_only && !g_only[i]) return 0;
    /* for playing, each function's turn comes at a frame of its own: without that all functions called once a frame are checked in the same frame, a visible hitch (runs tp1, tp2) */
    const uint32_t off = g_rest ? (i * 2654435761u >> 8) % (uint32_t)g_every : 0;
    bool burst = false; if (g_burst_n) { static thread_local uint32_t tick = 0; if (!g_burst.load(std::memory_order_relaxed)) { if ((++tick & 0xFFFFu) == 0) { if (FILE* q = std::fopen(g_burst_file.c_str(), "rb")) { std::fclose(q); if (!g_burst.exchange(1)) std::fprintf(stderr, "[pn] BURST: from here the next %u calls of every function are compared\n", g_burst_n); } } } else { std::atomic<uint32_t>& q = other ? th->b[i] : g_bn[i]; burst = !s.big.load(std::memory_order_relaxed) && q.load(std::memory_order_relaxed) < g_burst_n && q++ < g_burst_n; } }
    if (burst) g_bchecked++;
    if (!burst && !((g_rest ? k == 0 || k < (uint32_t)g_first * 16u && (k + off) % 16u == 0 : k < (uint32_t)g_first) || (k + off) % (uint32_t)g_every == 0)) return g_rest && g_keep ? kept_call(addr, ctx, native) : g_rest;
    if (s.given > 3 && s.checked == 0 && g_maxev == 60000) return g_rest;
    static thread_local Chk* keep = nullptr; if (!keep) keep = new Chk;   /* C++17: aligned as its context asks */
    Chk& c = *keep;
    c.argbad = 0; c.raced = 0; c.rd.clear(); c.rc = 0; c.tr[0].clear(); c.tr[1].clear(); c.mode = 1; c.give = false; c.why = ""; c.epoch = 0; c.ei = 0; c.ops = 0; c.unseen = 0; c.out_ep = 0; c.lent = 0; c.planted = 0; c.pl_ea = 0; c.pl_live = false; c.endbad = false; c.evbad = 0; c.evmsg[0] = 0; c.ev.clear(); c.lw.clear(); if (c.obs.bucket_count() > 8192) { decltype(c.obs)().swap(c.obs); decltype(c.wr)().swap(c.wr); } c.obs.clear(); c.wr.clear();
    ppu_context* const sh = &c.sh; *sh = *ctx;
    const uint32_t sp = (uint32_t)ctx->gpr[1];
    if (c.unset.empty()) { c.unset.assign(0x40000, 0); c.unset2.assign(0x40000, 0); } else if (c.lo < c.sp) { memset(&c.unset[c.lo - (c.sp - 0x40000u)], 0, c.sp - c.lo); memset(&c.unset2[c.lo - (c.sp - 0x40000u)], 0, c.sp - c.lo); }
    c.sp = c.lo = sp; c.ctx = ctx; c.copied = 0;
    const uint32_t lr0 = (uint32_t)ctx->lr; const uint32_t cr0 = (uint32_t)ctx->cr; double f0[2] = {ctx->fpr[30], ctx->fpr[31]};
    t_addr = addr; t_c = &c; __atomic_add_fetch(&hs_pn_busy, 1, __ATOMIC_ACQ_REL);
    lifted(ctx);
    drain(ctx);
    if (c.ops > 50000) s.big = 1;      /* half a frame in one call: left out of the burst, it would keep all others from their turn */
    int bad = 0; char msg[2000]; int mp = 0; msg[0] = 0;      /* never past its end, however many places differ: run eyf2 (12-25) died of that while it told a difference */
#define MSG_AT (msg + (mp < (int)sizeof msg ? mp : (int)sizeof msg - 1))
#define MSG_LEFT (mp < (int)sizeof msg ? sizeof msg - (size_t)mp : (size_t)1)
    if (!c.give) {
        c.mode = 2; c.lwc = 0; c.budget = c.ops * 4 + 20000; c.ops = 0; c.epoch = 0; c.out_ep = 0; c.sp = sp;
        /* the shadow run makes real calls through pointers with its own context: the runtime's idea of this thread's context
         * (store-conditionals ask it for the reservation) and its call counters go back to what they were */
        int depth, vcalls; ps3_ppu_ic_counters(&depth, &vcalls, 0); ppu_context* const was = g_active_ctx;
        double mf[2] = {sh->fpr[30], sh->fpr[31]}; const uint64_t mcr = sh->cr & 0x0000F000u;
        if (g_self == 2) { sh->fpr[30] = 1234.5; sh->fpr[31] = -77.25; sh->cr = (sh->cr & ~0x0000F000u) | 0x00001000u; }
        g_res = pn_table[i].hard; shadow(g_self ? lifted : native, sh);
        if (g_self == 2 && !c.give) {      /* back as they went in? then the old values again for the comparison. If not, that is a report: the value that came instead may be the first run's, which the comparison below would take for right */
            if (sh->fpr[30] != 1234.5 || sh->fpr[31] != -77.25 || (sh->cr & 0x0000F000u) != 0x00001000u) { bad = 1; mp += snprintf(MSG_AT, MSG_LEFT, " SELF TEST: went in f30 1234.5 f31 -77.25 cr4 1, came back f30 %g f31 %g cr4 %X (first run: %g %g %X);", sh->fpr[30], sh->fpr[31], (unsigned)(sh->cr >> 12 & 15), mf[0], mf[1], (unsigned)(mcr >> 12)); }
            if (sh->fpr[30] == 1234.5) sh->fpr[30] = mf[0]; if (sh->fpr[31] == -77.25) sh->fpr[31] = mf[1]; if ((sh->cr & 0x0000F000u) == 0x00001000u) sh->cr = (sh->cr & ~0x0000F000u) | mcr; }
        g_active_ctx = was; ps3_ppu_active_mirror_reset(); ps3_ppu_ic_counters(&depth, &vcalls, 1); PPU_TRAMP(ctx) = 0;
        if (g_spoil && !c.give) { static thread_local uint32_t k = 0; if (++k % g_spoil == 0) { sh->gpr[14 + (k / g_spoil) % 18] ^= 0x10; c.planted = 1; } }
        if (addr == g_break) { sh->gpr[3] ^= 0x10; for (auto& w : c.wr) for (int b = 0; b < 16; b++) if (w.second.m2 >> b & 1) w.second.s[b] ^= 1; }
    }
    if (c.give && c.mode == 2) { bad = 1; mp += snprintf(MSG_AT, MSG_LEFT, " stopped: %s (%s);", c.why, c.evmsg); }
    else if (!c.give) {
        if (c.evbad) { bad = 1; mp += snprintf(MSG_AT, MSG_LEFT, " %s;", c.evmsg); }
        if (c.ei != c.ev.size()) { bad = 1; mp += snprintf(MSG_AT, MSG_LEFT, " steps %zu of %zu;", c.ei, c.ev.size()); }
        int shown = 0;
        for (auto& w : c.wr) {
            const uint32_t line = w.first << 4; Wr& q = w.second;
            for (int b = 0; b < 16; b++) {
                const uint32_t a = line + b; const int m1 = q.m1 >> b & 1, m2 = q.m2 >> b & 1;
                if (!m1 && !m2) continue;
                const bool frame = (a < sp && a >= sp - 0x40000u) || (a >= sp + 8 && a < sp + 24) || (a >= sp + 40 && a < sp + 48);
                if (!g_final && a < sp && a >= sp - 0x40000u) continue;                                          /* dead stack */
                if (!g_final && ((a >= sp + 8 && a < sp + 24) || (a >= sp + 40 && a < sp + 48))) continue;                    /* the callee's slots */
                const uint8_t v1 = m1 ? q.a[b] : q.old[b], v2 = m2 ? q.s[b] : m1 ? q.old[b] : q.a[b];
                if (v1 == v2 && !(g_final && q.h1[b] != q.h2[b])) continue;
                if (v1 != v2) c.endbad = true;
                if (v1 == v2 && g_trace == 4 && s.bad < 3 && shown < 2) told_hist(c, addr, a);
                if (v1 == v2) { if (!bad) g_orderly++; if (shown < 5) mp += snprintf(MSG_AT, MSG_LEFT, " same at the end, not on the way:"); }
                bad = 1; if (shown++ < 5) mp += snprintf(MSG_AT, MSG_LEFT, " %s[%08X] %02X%s / %02X%s;", frame ? "frame " : "", a, v1, m1 ? "" : "(old)", v2, m2 ? "" : "(old)");
                if (shown == 1 && s.bad < 3) { char l[2][40]; for (int k = 0; k < 2; k++) { char* z = l[k]; for (int h = 0; h < 16; h++) z += snprintf(z, 3, "%02X", k ? (q.m2 >> h & 1 ? q.s[h] : q.old[h]) : (q.m1 >> h & 1 ? q.a[h] : q.old[h])); }
                    std::fprintf(stderr, "[pnby] %08X [%08X] by exe+%X / exe+%X: %s / %s\n", addr, a, q.by1[b], q.by2[b], l[0], l[1]); }
                break;
            }
        }
        pn_entry e = pn_table[i]; if (g_final > 1) e.hard = 7; const int r = e.hard | e.must;
        if ((r & 1) && ctx->gpr[3] != sh->gpr[3]) { bad |= (e.hard & 1) ? 1 : 2; mp += snprintf(MSG_AT, MSG_LEFT, " r3 %llX / %llX%s;", (unsigned long long)ctx->gpr[3], (unsigned long long)sh->gpr[3], (e.hard & 1) ? "" : " (unread)"); }
        if ((r & 2) && memcmp(&ctx->fpr[1], &sh->fpr[1], 8)) { bad |= (e.hard & 2) ? 1 : 2; mp += snprintf(MSG_AT, MSG_LEFT, " f1 %a / %a%s;", ctx->fpr[1], sh->fpr[1], (e.hard & 2) ? "" : " (unread)"); }
        if ((r & 4) && memcmp(&ctx->vr[2], &sh->vr[2], 16)) { bad |= (e.hard & 4) ? 1 : 2; mp += snprintf(MSG_AT, MSG_LEFT, " v2%s;", (e.hard & 4) ? "" : " (unread)"); }
        if (g_final > 2) {      /* code from --exact 4: r4 to r10 the same as well, at the end and at every call out */
            for (int k = 4; k < 11; k++) if (ctx->gpr[k] != sh->gpr[k]) { bad |= 1; mp += snprintf(MSG_AT, MSG_LEFT, " r%d %llX / %llX;", k, (unsigned long long)ctx->gpr[k], (unsigned long long)sh->gpr[k]); if (mp > 500) break; }
            if (c.argbad) { bad |= 1; mp += snprintf(MSG_AT, MSG_LEFT, " %u calls out with another argument register, first to %08X %s%d;", c.argbad, c.arg_id, c.arg_k < 7 ? "r" : "f", c.arg_k < 7 ? 4 + c.arg_k : c.arg_k - 6); } }
        /* what the caller owns: r1, r2, r13-r31, f14-f31, v20-v31, cr2-cr4, and the two status registers */
        if (memcmp(&ctx->gpr[1], &sh->gpr[1], 16) || memcmp(&ctx->gpr[13], &sh->gpr[13], 19 * 8) || memcmp(&ctx->fpr[14], &sh->fpr[14], 18 * 8) || memcmp(&ctx->vr[20], &sh->vr[20], 12 * 16)
            || ((ctx->cr ^ sh->cr) & 0x00FFF000u) || ctx->fpscr != sh->fpscr || ctx->vscr != sh->vscr) { bad |= 1; mp += snprintf(MSG_AT, MSG_LEFT, " a register the caller keeps:");
            for (int k = 0; k < 32; k++) { if ((k == 1 || k == 2 || k >= 13) && ctx->gpr[k] != sh->gpr[k]) mp += snprintf(MSG_AT, MSG_LEFT, " r%d %llX / %llX", k, (unsigned long long)ctx->gpr[k], (unsigned long long)sh->gpr[k]);
                if (k >= 14 && memcmp(&ctx->fpr[k], &sh->fpr[k], 8) && mp < 700) mp += snprintf(MSG_AT, MSG_LEFT, " f%d", k); if (k >= 20 && memcmp(&ctx->vr[k], &sh->vr[k], 16) && mp < 700) mp += snprintf(MSG_AT, MSG_LEFT, " v%d", k); if (mp > 700) break; }
            mp += snprintf(MSG_AT, MSG_LEFT, " cr %08X / %08X fpscr %X / %X;", (unsigned)ctx->cr, (unsigned)sh->cr, (unsigned)ctx->fpscr, (unsigned)sh->fpscr); }
    }
    if (c.planted) { g_planted++; if (bad & 1) g_caught++;
        if (c.pl_ea) {      /* what became of the wrong byte, and would looking at the end of the call alone have shown it? */
            if (c.planted > 1) g_plmany++; const auto w = c.wr.find(c.pl_ea >> 4); const int b = c.pl_ea & 15; const bool there = w != c.wr.end() && (w->second.m2 >> b & 1) && w->second.s[b] == c.pl_v;
            if (c.endbad || c.evbad) g_plend++; else if (!there) g_plover++; else g_plstay++;
            static std::atomic<int> told{0}; if (!(bad & 1) && told++ < 40) std::fprintf(stderr, "[pnplant] MISSED %08X at %08X (stack %08X) stored by exe+%X, %s\n", addr, c.pl_ea, sp, c.pl_by, there ? "still there" : "overwritten later"); } }
    c.mode = 0; t_c = nullptr; __atomic_sub_fetch(&hs_pn_busy, 1, __ATOMIC_ACQ_REL);
    static std::atomic<int> lines{0};
    if (c.give && !bad) { th->give++; if (s.given++ == 0 && lines++ < 400) std::fprintf(stderr, "[pn] %08X not checked: %s\n", addr, c.why); }
    else {
        s.checked++; th->ok++; th->c[i]++; if (c.copied) s.pad++;
        if (bad & 2) { std::lock_guard<std::mutex> l(g_unmx); std::array<uint32_t, 9> u{addr, lr0}; uint32_t f = sp;      /* the callers' callers, from the stack's back chain */
            for (int k = 2; k < 9; k++) { uint32_t up; memcpy(&up, vm_base + f + 4, 4); up = __builtin_bswap32(up); if (up <= f || up - f > 0x100000u) break; uint32_t q; memcpy(&q, vm_base + up + 0x14, 4); u[k] = __builtin_bswap32(q); f = up; }
            if (g_unsites.size() < 4000) g_unsites[u]++; }      /* where a value goes that differs and that nobody is known to read: scripts/native/unread_sites.py looks at each place */
        if (c.lent && !s.lent.exchange(1) && lines++ < 1500) std::fprintf(stderr, "[pn] lent %08X: %u reads of memory the lifted run wrote before a library call and the native one did not, first at %08X (stack %08X)\n", addr, c.lent, c.lent_ea, sp);
        if (bad && g_keep && s.bad < 3) told_kept();
        if (g_slots) told_slots(&c, addr, (uint32_t)s.checked);
        if (bad && (g_keep || g_trace) && s.bad < 3) std::fprintf(stderr, "[pnkeep] %08X at the start cr %08X f30 %a f31 %a; lifted %08X %a %a; native %08X %a %a\n", addr, cr0, f0[0], f0[1], (uint32_t)ctx->cr, ctx->fpr[30], ctx->fpr[31], (uint32_t)sh->cr, sh->fpr[30], sh->fpr[31]);
        if (bad && g_trace && g_trace != 4 && !g_slots && s.bad < 3) told_trace(c, addr, sp);
        if (bad & 1 && c.raced && (c.evbad || c.give)) { th->race++; th->ok--; th->c[i]--; s.raced++; if (s.raced == 1 && lines++ < 400) std::fprintf(stderr, "[pn] raced %08X: another thread changed [%08X] in the middle:%s\n", addr, c.raced, msg); bad = 0; s.checked--; }
        if (bad & 1) { th->bad++; if (other && lines < 1500) std::fprintf(stderr, "[pn] the next difference is thread %u's\n", (unsigned)ctx->thread_id); }
        if (bad & 1 ? (s.bad++ < 3 || s.bad == 50) : bad && s.unread++ < 1) if (lines++ < 1500) std::fprintf(stderr, "[pn] %s %08X (check %u, %zu steps, %u reads the lifted run did not make, first at %08X (stack %08X) after step %u, in the record %u epochs before; changed by another thread meanwhile %08X):%s\n", bad & 1 ? "MISMATCH" : "unread difference", addr, s.checked.load(), c.ev.size(), c.unseen, c.un_ea, sp, c.un_step, c.un_near, c.raced, msg);
    }
    return 2;
#else
    return 0;
#endif
}

#ifdef HS_PN_CHECK
extern "C" int hs_pn_wr(uint32_t ea, const void* v, uint32_t n);
namespace {
void report()
{
    hs_pn_junk_report();
    uint64_t ck = 0, bad = 0, gv = 0, fn = 0, fbad = 0, fgv = 0, seen = 0, un = 0, fun = 0, rc = 0, pd = 0;
    for (unsigned i = 0; i < pn_table_n; i++) { const Stat& s = g_st[i]; seen += s.calls != 0; ck += s.checked; bad += s.bad; gv += s.given; fn += s.checked != 0; fbad += s.bad != 0; fgv += s.given && !s.checked; un += s.unread; fun += s.unread != 0; rc += s.raced; pd += s.pad; }
    std::fprintf(stderr, "[pncheck] functions called %llu of %u, compared %llu, never comparable %llu; calls compared %llu, MISMATCHES %llu (in %llu functions); not comparable %llu, another thread in between %llu; values nobody reads differ %llu (in %llu); calls that read stack nobody had set %llu\n",
                 (unsigned long long)seen, pn_table_n, (unsigned long long)fn, (unsigned long long)fgv, (unsigned long long)ck, (unsigned long long)bad, (unsigned long long)fbad, (unsigned long long)gv, (unsigned long long)rc, (unsigned long long)un, (unsigned long long)fun, (unsigned long long)pd);
    if (g_thn > 1) for (uint32_t k = 0; k < g_thn && k < 512; k++) if (Th* t = g_th[k]) { unsigned f = 0, e = 0; for (unsigned i = 0; i < pn_table_n; i++) { f += t->c[i] != 0; e += t->id == 1 ? 0 : t->n[i] != 0; }
        std::fprintf(stderr, "[pnthread] thread %u: %llu calls came in%s, %llu compared in %u functions, DIFFERENT %llu; not comparable %llu, another thread in between %llu\n", t->id, (unsigned long long)t->in, t->id == 1 ? "" : (" of " + std::to_string(e) + " functions").c_str(), (unsigned long long)t->ok, f, (unsigned long long)t->bad, (unsigned long long)t->give, (unsigned long long)t->race); }
    /* HS_PN_SEEN=<file>: every native function called so far, how often compared, how often different; scripts/native/union.py puts runs together */
    static const char* seenf = std::getenv("HS_PN_SEEN");
    if (seenf && *seenf) if (FILE* o = std::fopen(seenf, "w")) { for (unsigned i = 0; i < pn_table_n; i++) if (g_st[i].calls || g_st[i].inner) std::fprintf(o, "%08X %u %u %u\n", pn_table[i].addr, (unsigned)g_st[i].checked, (unsigned)g_st[i].bad, (unsigned)g_st[i].inner); std::fclose(o); }
    if (seenf && *seenf && g_thn > 1) if (FILE* o = std::fopen((std::string(seenf) + ".threads").c_str(), "w")) { for (uint32_t k = 0; k < g_thn && k < 512; k++) if (Th* t = g_th[k]) for (unsigned i = 0; i < pn_table_n; i++) if (t->id != 1 && t->n[i]) std::fprintf(o, "%u %08X %u %u\n", t->id, pn_table[i].addr, (unsigned)t->n[i], (unsigned)t->c[i]); std::fclose(o); }
    if (g_final) { { std::lock_guard<std::mutex> l(g_unmx); for (auto& u : g_unsites) std::fprintf(stderr, "[pnsite] %08X returns to %08X %08X %08X %08X %08X %08X %08X %08X: %u\n", u.first[0], u.first[1], u.first[2], u.first[3], u.first[4], u.first[5], u.first[6], u.first[7], u.first[8], u.second); }
        { std::lock_guard<std::mutex> l(g_unmx); std::map<uint32_t, std::string> z; for (auto& a : g_args) { char q[40]; const int k = (int)(a.first >> 48 & 255); snprintf(q, sizeof q, " %c%d:%u", k < 7 ? 'r' : 'f', k < 7 ? k + 4 : k - 6, a.second); z[(uint32_t)a.first] += q; }
          for (auto& a : z) std::fprintf(stderr, "[pnarg] call to %08X made with other values in%s\n", a.first, a.second.c_str()); if (g_burst_n) std::fprintf(stderr, "[pnfinal] calls taken by the burst %llu\n", (unsigned long long)g_bchecked.load()); }
        std::string l[4]; char q[32]; for (unsigned i = 0; i < pn_table_n; i++) { const Stat& s = g_st[i]; const uint32_t v[4] = { s.unread, s.raced, s.given && s.checked ? s.given.load() : 0u, s.given && !s.checked ? s.given.load() : 0u };
        for (int k = 0; k < 4; k++) if (v[k] && l[k].size() < 6000) { snprintf(q, sizeof q, " %08X:%u", pn_table[i].addr, v[k]); l[k] += q; } }
        std::fprintf(stderr, "[pnfinal] planted %u, caught %u; handed over (counted as differences) %u; calls that differ only on the way %u\n[pnfinal] planted stack values: seen at the end of the call %u, overwritten before the end %u, still there but the same as the old run %u; calls with several %u\n[pnfinal] result differs that no caller reads:%s\n[pnfinal] another thread in between:%s\n[pnfinal] some calls not comparable:%s\n[pnfinal] never compared:%s\n",
                     g_planted.load(), g_caught.load(), g_handed.load(), g_orderly.load(), g_plend.load(), g_plover.load(), g_plstay.load(), g_plmany.load(), l[0].c_str(), l[1].c_str(), l[2].c_str(), l[3].c_str()); }
}
void save(Ev& e, const ppu_context* x) { memcpy(e.g, x->gpr, sizeof e.g); memcpy(e.f, x->fpr, sizeof e.f); memcpy(e.v, x->vr, sizeof e.v); e.cr = x->cr; e.ctr = x->ctr; }
void load(const Ev& e, ppu_context* x) { const uint64_t g1 = x->gpr[1], g2 = x->gpr[2]; memcpy(x->gpr, e.g, sizeof e.g); x->gpr[1] = g1; x->gpr[2] = g2; memcpy(x->fpr, e.f, sizeof e.f); memcpy(x->vr, e.v, sizeof e.v); x->cr = (x->cr & 0x00FFF000u) | (e.cr & 0xFF000FFFu); /* cr2-cr4 are the caller's: the native run may hold its own in variables */ x->ctr = e.ctr; }
/* one recorded step: true = done here (shadow) */
Ev* step(int kind, uint32_t id, uint64_t arg)
{
    Chk* c = t_c;
    if (c->mode == 1) { if (c->ev.size() >= g_maxev) give("too many steps"); c->ev.emplace_back(); Ev& e = c->ev.back(); e.kind = (uint8_t)kind; e.id = id; e.arg = arg; return &e; }
    if (c->ei >= c->ev.size()) { if (!c->evbad++) snprintf(c->evmsg, sizeof c->evmsg, "a step too many: kind %d %08X", kind, id); give("a step the lifted run did not make"); }
    Ev& e = c->ev[c->ei++];
    if (e.kind != kind || e.id != id) { if (!c->evbad++) snprintf(c->evmsg, sizeof c->evmsg, "step %zu: kind %d %08X, lifted had kind %d %08X", c->ei, kind, id, e.kind, e.id); give("steps in another order"); }
    if (e.arg != arg && !c->evbad++) snprintf(c->evmsg, sizeof c->evmsg, "step %zu kind %d %08X: argument %llX / %llX", c->ei, kind, id, (unsigned long long)e.arg, (unsigned long long)arg);
    return &e;
}
/* what a library call writes into the called function's stack (results in structs that lie there): seen by comparing it before and after, and told to both
 * runs as a store. A byte written over with the value it had stays unseen */
__attribute__((noinline)) void lib_wr(uint32_t ea, uint8_t v) { hs_pn_wr(ea, &v, 1); if (g_self == 3 && t_c->mode == 2) hs_pn_junk_clean(ea); }
/* bytes nobody has set since their frame was opened carry a mark during the call (another one in every call), so that a write of the value that was there before
 * is seen as well; untouched ones get their old value back */
/* The mark must not be taken for a result. Until 2026-12-25 17:00 any byte that held its mark after the call counted as untouched and got its OLD value back, so one written byte in 256
 * was undone IN THE REAL GAME: the sound library's own thread number came back as 0, it took the empty entries of its table for its own and added to counters at address 0 ([null-write]
 * in 41 of 77 such runs, in none of 190 others). Now the marks are values results seldom hold (81 to FE, never a small number), and a byte that holds its mark while the other three of
 * its word have changed was written. Left over: a result of one or two bytes that happens to be the mark (mark_seen cannot tell it from an untouched one).
 * Controls: HS_PN_OLDMARK=1 the old marks and the old rule; HS_PN_MARKHIT=<hex> every mark is this byte, so that a chosen thread number hits every time */
std::atomic<uint64_t> g_markword{0};
uint8_t mark_of(Chk* c, uint32_t a)
{
    const uint32_t h = (a * 0x9Du) ^ (c->epoch * 0x3Bu) ^ 0xC6u; const uint8_t old = vm_base[a];
    uint8_t m = g_markhit >= 0 ? (uint8_t)g_markhit : g_oldmark ? (uint8_t)h : (uint8_t)(0x81u + (h & 0xFFFFu) % 126u);
    if (m == old) m = g_oldmark || g_markhit >= 0 ? (uint8_t)(m ^ 0x55u) : (uint8_t)(m == 0xFEu ? 0x81u : m + 1u);
    return m;
}
/* byte i of the snapshot (which starts at address r1) holds its mark: was it written all the same? */
bool mark_written(Chk* c, uint32_t r1, size_t i)
{
    if (g_oldmark) return false;
    const size_t w = i - ((r1 + (uint32_t)i) & 3u); if (w > i || w + 4 > c->snap.size()) return false;
    for (size_t k = w; k < w + 4; k++) if (k != i && vm_base[r1 + (uint32_t)k] == c->mark[k]) return false;
    const uint64_t n = ++g_markword; if (n <= 10 || !(n & (n - 1))) std::fprintf(stderr, "[pnmark] in %08X a call out wrote %02X at %08X, its own mark: kept as written (%llu so far)\n", t_addr, vm_base[r1 + (uint32_t)i], r1 + (uint32_t)i, (unsigned long long)n);
    return true;
}
/* how many bytes below r1 are still this thread's own stack, 0x8000 at most. Until 12-26 it was 0x8000 always: past a small stack's end that is the NEXT thread's stack (0 when r1 is on
 * none of the threads' stacks, as in a library's callback) */
uint32_t own_below(uint32_t r1)
{
    /* main's stack is not in the table of threads */
    if (g_ppu_main_stack_size && r1 - g_ppu_main_stack_addr < g_ppu_main_stack_size) { const uint32_t n = r1 - g_ppu_main_stack_addr; return n < 0x8000u ? n : 0x8000u; }
    for (int i = 0; i < PPU_THREAD_MAX; i++) { if (g_ppu_threads[i].state == PPU_THREAD_STATE_FREE) continue; const uint32_t b = g_ppu_threads[i].stack_addr, n = g_ppu_threads[i].stack_size; if (b && r1 - b < n) return r1 - b < 0x8000u ? r1 - b : 0x8000u; }
    static std::atomic<uint32_t> k{0}; if (!k++) std::fprintf(stderr, "[pn] a call out from a stack that is no thread's (%08X): the bytes below it are not looked at\n", r1); return 0;
}
void lib_before(Chk* c, uint32_t r1)
{
    c->snap.clear(); c->mark.clear(); c->below = 0; if (r1 >= c->sp || c->sp - r1 >= 0x40000u) return;
    /* the final check: also the frames the call opens below the stack pointer. What it leaves there is what the game's next functions find in theirs */
    if (g_final) { static const bool old = std::getenv("HS_PN_OLDSNAP") != nullptr; c->below = c->sp - r1 + 0x8000u >= 0x40000u ? 0 : old ? 0x8000u : own_below(r1); }
    r1 -= c->below; c->snap.assign(vm_base + r1, vm_base + c->sp);
    /* the marks start as a copy of the copy, NOT of the stack again: what another thread stored between the two readings had the old value in the one and the new one in the other, looked
     * like a mark nobody had touched and was put back to the old value in lib_after. That broke the stacks of the sound mixer and of the Wad thread (runs tproa, tprob, 12-26; only with
     * HS_PN_ALL=1, main's stack has no neighbour within 32 KB). HS_PN_OLDSNAP=1: as it was, the control */
    static const bool old = std::getenv("HS_PN_OLDSNAP") != nullptr; if (old) c->mark.assign(vm_base + r1, vm_base + c->sp); else c->mark = c->snap;
    if (g_oldrule < 4) return;
    for (size_t i = c->below; i < c->snap.size(); i++) { const uint32_t a = r1 + (uint32_t)i; if (c->unset[a - (c->sp - 0x40000u)] == 1) vm_base[a] = c->mark[i] = mark_of(c, a); }
}
void lib_after(Chk* c, uint32_t r1)
{
    r1 -= c->below; static thread_local std::vector<size_t> kept_marks; kept_marks.clear();      /* decided before any byte is put back: the neighbours are looked at */
    for (size_t i = 0; i < c->snap.size(); i++) if (c->mark[i] != c->snap[i] && vm_base[r1 + (uint32_t)i] == c->mark[i] && mark_written(c, r1, i)) kept_marks.push_back(i);
    size_t km = 0;
    for (size_t i = 0; i < c->snap.size(); i++) { const uint32_t a = r1 + (uint32_t)i; const uint8_t v = vm_base[a]; const bool wm = km < kept_marks.size() && kept_marks[km] == i; km += wm;
        if (v == c->mark[i] && !wm) { if (v != c->snap[i]) { static std::atomic<uint32_t> k{0}; if (i < c->below && k++ < 20) std::fprintf(stderr, "[pn] FAULT OF THE CHECK: %08X below the stack pointer put back from %02X to %02X\n", a, v, c->snap[i]); vm_base[a] = c->snap[i]; } continue; }
        const auto w = c->wr.find(a >> 4); const bool had = w != c->wr.end() && (w->second.m1 >> (a & 15) & 1);
        c->lw.push_back({c->epoch, a, v}); lib_wr(a, v); if (!had) c->wr[a >> 4].old[a & 15] = c->snap[i]; }
}
void lib_again(Chk* c) { for (; c->lwc < c->lw.size() && c->lw[c->lwc].ep <= c->epoch; c->lwc++) if (c->lw[c->lwc].ep == c->epoch) lib_wr(c->lw[c->lwc].ea, c->lw[c->lwc].v); }
/* a call out of the game's own code: really done once, with the recorder off */
template <class F> void outside(int kind, uint32_t id, ppu_context* x, F f)
{
    Chk* c = t_c; Ev* e = step(kind, id, x->gpr[3]);
    if (c->mode == 2) { if (g_final) for (int k = 0; k < 20; k++) if (k < 7 ? e->ig[k] != x->gpr[4 + k] : memcmp(&e->jf[k - 7], &x->fpr[k - 6], 8) != 0) { if (g_final > 2 && k < 8 && !c->argbad++) { c->arg_id = id; c->arg_k = k; static std::atomic<int> told{0}; if (k < 7 && told++ < 30) std::fprintf(stderr, "[pnargat] call to %08X r%d %llX / %llX, lr %08X, step %zu, stack %08X\n", id, 4 + k, (unsigned long long)e->ig[k], (unsigned long long)x->gpr[4 + k], (uint32_t)x->lr, c->ei, (uint32_t)x->gpr[1]);
            if (k < 7 && told <= 30) { uint32_t f = (uint32_t)x->gpr[1]; std::fprintf(stderr, "[pnargat]   callers"); for (int q = 0; q < 8; q++) { uint32_t up, l; memcpy(&up, vm_base + f + 4, 4); up = __builtin_bswap32(up); if (up <= f || up - f > 0x100000u) break; memcpy(&l, vm_base + up + 0x14, 4); std::fprintf(stderr, " %08X", __builtin_bswap32(l)); f = up; }
                std::fprintf(stderr, "; steps before:"); for (size_t q = c->ei > 5 ? c->ei - 5 : 0; q < c->ei && q < c->ev.size(); q++) std::fprintf(stderr, " %u:%08X r%d after %llX", c->ev[q].kind, c->ev[q].id, 4 + k, (unsigned long long)c->ev[q].g[4 + k]); std::fprintf(stderr, "\n"); } } std::lock_guard<std::mutex> l(g_unmx); g_args[(uint64_t)kind << 56 | (uint64_t)k << 48 | id]++; }
        lib_again(c); load(*e, x); c->out_ep = ++c->epoch; return; }
    memcpy(e->ig, &x->gpr[4], sizeof e->ig); memcpy(e->jf, &x->fpr[1], sizeof e->jf); const size_t at = c->ev.size() - 1; const uint32_t r1 = (uint32_t)x->gpr[1]; lib_before(c, r1);
    t_c = nullptr; t_out++; f(); t_out--; t_c = c; lib_after(c, r1);
    save(c->ev[at], x); c->out_ep = ++c->epoch;
}
}
static uintptr_t exe_base() {
#ifdef _WIN32
    static const uintptr_t b = (uintptr_t)GetModuleHandleA(nullptr); return b;
#else
    return 0;
#endif
}
extern "C" void hs_pn_fr(uint32_t ea, uint32_t end)
{
    Chk* c = t_c; if (!c || (c->mode == 1 && c->give) || !c->mode || end > c->sp || ea >= end || ea + 8 < c->sp - 0x40000u + 8) return;
    const uint32_t at = ea - (c->sp - 0x40000u); if (ea < c->lo) c->lo = ea; memset(&(c->mode == 1 ? c->unset : c->unset2)[at + 8], 1, end - ea - 8);      /* but for the back chain, just written */
}
extern "C" void hs_pn_sv(uint32_t ea, uint32_t n) { if (hs_pn_on == 4) { if (on_main()) g_cs[n & 31]++; return; } Chk* c = t_c; if (c && c->mode == 1 && ea < c->sp && ea >= c->sp - 0x40000u && n <= c->sp - ea) memset(&c->unset[ea - (c->sp - 0x40000u)], 2, n); }
/* HS_PN_KEEP=1, native run: every change of f30 and cr2-cr4 in the context, with the place of the memory access that saw it first */
struct Kp { uint32_t by, r1, ei, cr; double f30; }; static thread_local Kp t_kp[16]; static thread_local uint32_t t_kn = 0;
static inline void kept(Chk* c, uintptr_t by) { ppu_context& x = c->sh; const Kp& l = t_kp[(t_kn - 1) & 15]; if (t_kn && !memcmp(&l.f30, &x.fpr[30], 8) && l.cr == ((uint32_t)x.cr & 0x00FFF000u)) return;
    t_kp[t_kn++ & 15] = {(uint32_t)(by - exe_base()), (uint32_t)x.gpr[1], (uint32_t)c->ei, (uint32_t)x.cr & 0x00FFF000u, x.fpr[30]}; }
static void told_slots(Chk* c, uint32_t addr, uint32_t check) {
    for (int k = 0; k < t_nslot && g_slots > 0; k++) { g_slots--; const uint32_t a = t_slot[k];
        std::fprintf(stderr, "[pnslot] == %08X check %u word %08X: read in question at epoch %u, answered by %s; own byte stored in epoch %u\n", addr, check, a, t_sep[k], t_spath[k] ? "the epoch's readings" : "the matching read", t_sown[k]);
        for (int m = 0; m < 2; m++) { std::vector<size_t> v; for (size_t i = 0; i < c->tr[m].size(); i++) { auto& q = c->tr[m][i]; if (q.ea < a + 4 && q.ea + q.n > a && (m ? i <= t_sat[k] + 40 : q.ep <= t_sep[k] + 1)) v.push_back(i); }
            size_t from = 0; if (m) { size_t w = 0; while (w < v.size() && v[w] < t_sat[k]) w++; from = w > 9 ? w - 9 : 0; } else { size_t w = 0; while (w < v.size() && c->tr[0][v[w]].ep < t_sown[k]) w++; from = w > 5 ? w - 5 : 0; }
            for (size_t x = from; x < v.size() && x < from + (m ? 14 : 44); x++) { auto& q = c->tr[m][v[x]];
                std::fprintf(stderr, "[pnslot] %08X check %u word %08X %s %zu/%zu epoch %u %s [%08X] %u bytes %016llX by exe+%X%s\n", addr, check, a, m ? "native" : "old   ", x, v.size(), q.ep, q.wr ? "WRITE" : "read ", q.ea, q.n, (unsigned long long)__builtin_bswap64(q.v), q.by, m && v[x] == t_sat[k] ? " <==" : ""); } } }
    t_nslot = 0; }
static void told_kept() { for (uint32_t k = t_kn > 16 ? t_kn - 16 : 0; k < t_kn; k++) { const Kp& q = t_kp[k & 15]; std::fprintf(stderr, "[pnkeep]   change %u at exe+%X r1 %08X step %u: cr2-4 %06X f30 %a\n", k, q.by, q.r1, q.ei, q.cr, q.f30); } t_kn = 0; }
extern "C" int hs_pn_mode(void) { return !t_c || (t_c->give && t_c->mode == 1) ? 0 : t_c->mode; }
/* the rule was used: the native run gets the old run's byte for one it had written itself. Harmless when they are the same; when not, could it hide a difference? */
static std::atomic<uint64_t> g_ruled{0}, g_ruledx{0};
static std::atomic<uint64_t> g_saves{0};
void handed(Chk* c, uint32_t ea, uint32_t by) { g_handed++; if (!c->evbad++) snprintf(c->evmsg, sizeof c->evmsg, "[%08X] read by exe+%X: the old run had written it, this one had not", ea, by); }
/* HS_PN_OLDRULE=4: strict, and stack bytes nobody has set in this frame (or that only hold a register the old code saved) are the native run's own leftovers too;
 * =5: such bytes are A5 in the native run. Whoever really uses one shows up as a mismatch. One line per reader */
static uint8_t leftover(uint32_t a, uint8_t old, uint8_t own, uint32_t by)
{
    if (g_oldrule == 5) own = 0xA5; t_c->copied++;
    static std::atomic<uint64_t> n{0}, d{0}; ++n; if (own != old) { ++d; static std::mutex mu; static std::unordered_map<uint64_t, uint64_t> who; std::lock_guard<std::mutex> l(mu); const uint32_t lr = (uint32_t)t_c->sh.lr; const uint64_t k = ++who[(uint64_t)lr << 32 | by];
        if (!(k & (k - 1)) && (k == 1 || k >= 256)) std::fprintf(stderr, "[pnleft] read by exe+%X: %llu leftover bytes that differ so far (in %08X at %08X: own %02X, old run %02X), lr %08X r1 %08X r3 %08X r4 %08X r5 %X; all readers %llu of %llu\n", by, (unsigned long long)k, t_addr, a, own, old, lr, (uint32_t)t_c->sh.gpr[1], (uint32_t)t_c->sh.gpr[3], (uint32_t)t_c->sh.gpr[4], (uint32_t)t_c->sh.gpr[5], (unsigned long long)d.load(), (unsigned long long)n.load()); }
    return own;
}
static thread_local uint32_t t_rby = 0;      /* the read being answered: where it is in the exe */
/* both runs wrote the byte with the very same store: a function both execute put it there for itself, so the second run reads its own back */
static bool own_save(uint32_t a, uint8_t own, uint8_t given, uint32_t by1, uint32_t by2)
{
    if (g_oldrule >= 2) {      /* strict: always its own byte, whoever stored it. What then differs is either the library's doing or a real difference, to be looked at one by one */
        static std::atomic<uint64_t> n{0}, d{0}; const uint64_t k = ++n, x = own != given ? ++d : d.load();
        if (own != given && g_slots && t_nslot < 16) { int k = 0; while (k < t_nslot && t_slot[k] != (a & ~3u)) k++; if (k == t_nslot) { t_sat[k] = (uint32_t)t_c->tr[1].size(); t_sep[k] = t_c->epoch; t_sown[k] = t_c->wr[a >> 4].e2[a & 15]; t_spath[k] = t_path; t_slot[t_nslot++] = a & ~3u; } }
        if (own != given && (x <= 60 || !(x & (x - 1)))) std::fprintf(stderr, "[pnstrict] in %08X at %08X: own byte %02X kept, the old run read %02X; stored by exe+%X / exe+%X (%llu); read by exe+%X after step %zu: kind %d %08X, r1 now %08X; stored before step %u / %u, now %u\n", t_addr, a, own, given, by1, by2, (unsigned long long)x,
            t_rby, t_c->ei, t_c->ei ? t_c->ev[t_c->ei - 1].kind : 0, t_c->ei ? t_c->ev[t_c->ei - 1].id : 0u, (uint32_t)t_c->sh.gpr[1], t_c->wr[a >> 4].e[a & 15], t_c->wr[a >> 4].e2[a & 15], t_c->epoch);
        if (!(k & 0xFFFFF)) std::fprintf(stderr, "[pnstrict] %llu bytes, %llu of them different\n", (unsigned long long)k, (unsigned long long)x);
        return true; }
    if (g_oldrule || by1 != by2) return false;
    if (own != given) { const uint64_t x = ++g_saves; if (x <= 40 || !(x & (x - 1))) std::fprintf(stderr, "[pnrule] in %08X at %08X, stored by exe+%X in both runs: own byte %02X kept, the old rule gave %02X (%llu)\n", t_addr, a, by1, own, given, (unsigned long long)x); }
    return true;
}
static bool ruled(Chk*, uint32_t a, uint8_t own, uint8_t given, uint32_t by1, uint32_t by2)
{
    const uint64_t n = ++g_ruled; if (own != given) { const uint64_t x = ++g_ruledx; if (x <= 60) std::fprintf(stderr, "[pnrule] in %08X at %08X: own byte %02X, given %02X; stored by exe+%X / exe+%X\n", t_addr, a, own, given, by1, by2); }
    if (!(n & 0xFFFFF)) std::fprintf(stderr, "[pnrule] used for %llu bytes, %llu of them different\n", (unsigned long long)n, (unsigned long long)g_ruledx.load());
    return true;
}
extern "C" __attribute__((noinline)) void hs_pn_rd(uint32_t ea, void* v, uint32_t n)
{
    Chk* c = t_c; uint8_t* o = (uint8_t*)v;
    if (g_keep && c->mode == 2) kept(c, (uintptr_t)__builtin_return_address(0));
    if (++c->ops > (c->mode == 1 ? g_maxops : c->budget)) { give(c->mode == 1 ? "too long" : "runs much longer than the lifted code"); if (c->mode == 1) return; }
    const uint32_t by = g_trace || c->mode == 2 ? (uint32_t)((uintptr_t)__builtin_return_address(0) - exe_base()) : 0; t_rby = by; t_path = 0;
    if (g_trace && c->mode == 1) traced(ea, v, n, 0, by);
    if (c->mode == 1) {
        Rd z{ea, c->epoch, (uint16_t)n, 0, 0, 0, 0, 0, {}, 0}; memcpy(z.b, o, n);
        if (ea < c->sp && ea >= c->sp - 0x40000u) for (uint32_t i = 0; i < n && ea + i < c->sp; i++) { const uint8_t u = c->unset[ea + i - (c->sp - 0x40000u)]; z.un |= (uint16_t)((uint16_t)((u & 1) || ((u & 6) && ea + i < (uint32_t)c->ctx->gpr[1])) << i);      /* below the stack pointer: what a finished call left */
            z.sv |= (uint16_t)((u >> 1 & 1) << i); }
        for (uint32_t i = 0; i < n;) {
            const uint32_t a = ea + i, ln = a >> 4, b0 = a & 15, k = n - i < 16 - b0 ? n - i : 16 - b0;
            const auto w = c->wr.find(ln); const uint16_t want = (uint16_t)(((1u << k) - 1) << b0); uint16_t own = w == c->wr.end() ? 0 : w->second.m1 & want;
            for (uint32_t j = 0; own && j < k; j++) if ((own >> (b0 + j) & 1) && w->second.a[b0 + j] != o[i + j]) own &= (uint16_t)~(1u << (b0 + j));   /* changed by someone else since */
            for (uint32_t j = 0; j < k; j++) { if (own >> (b0 + j) & 1) { z.own |= (uint16_t)(1u << (i + j)); if (w->second.e[b0 + j] < c->out_ep) { z.bo |= (uint16_t)(1u << (i + j)); z.by = w->second.by1[b0 + j]; } } else if (w != c->wr.end() && (w->second.m1 >> (b0 + j) & 1)) z.ov |= (uint16_t)(1u << (i + j)); }
            if (own != want) { Obs& q = c->obs.try_emplace((uint64_t)c->epoch << 32 | ln, Obs{0, 0, 0, {}}).first->second; for (uint32_t j = 0; j < k; j++) { const uint16_t m = (uint16_t)(1u << (b0 + j)); if (!(own & m) && (q.m & m) && q.b[b0 + j] != o[i + j]) c->raced = ea ? ea : 1; if (!(own & m) && !(q.m & m)) { q.m |= m; q.b[b0 + j] = o[i + j]; if (w != c->wr.end() && (w->second.m1 & m)) q.ov |= m; } } }
            if (own && c->out_ep) {
                uint16_t bo = 0; for (uint32_t j = 0; j < k; j++) if ((own >> (b0 + j) & 1) && w->second.e[b0 + j] < c->out_ep) bo |= (uint16_t)(1u << (b0 + j));
                if (bo) { Obs& q = c->obs.try_emplace((uint64_t)c->epoch << 32 | ln, Obs{0, 0, 0, {}}).first->second; for (uint32_t j = 0; j < k; j++) { const uint16_t m = (uint16_t)(1u << (b0 + j)); if ((bo & m) && !((q.m | q.bo) & m)) { q.bo |= m; q.b[b0 + j] = o[i + j]; q.by[(b0 + j) >> 2] = w->second.by1[b0 + j]; } } }
            }
            i += k;
        }
        for (size_t j = c->rd.size(), k = 0; j-- > 0 && k < 12 && c->rd[j].ep == c->epoch; k++) if (c->rd[j].ea == ea && c->rd[j].n == n) { for (uint32_t i = 0; i < n; i++) if (c->rd[j].b[i] != o[i] && !(z.own >> i & 1)) c->raced = ea; break; }
        if (c->rd.size() < g_maxrd) c->rd.push_back(z);
        return;
    }
    /* the native run makes the lifted run's reads in the same order, less the ones it does not need (saved registers, values
     * nobody uses): find this one and take what the lifted run saw there, unless this run wrote it itself */
    const Rd* z = nullptr;
    for (int same = 1; same >= 0 && !z; same--)      /* first among the reads of the same step: another thread may change the value from one to the next */
        for (size_t j = c->rc; j < c->rd.size() && j < c->rc + 3000; j++) if (c->rd[j].ea == ea && c->rd[j].n == n && (!same || c->rd[j].ep == c->epoch)) { z = &c->rd[j]; c->rc = j + 1; break; }
    if (z) {
        for (uint32_t i = 0; i < n; i++) {
            const uint32_t a = ea + i, b = a & 15; const auto w = c->wr.find(a >> 4); const bool mine = w != c->wr.end() && (w->second.m2 >> b & 1);
            if (g_oldrule >= 4 && a < c->sp && a >= c->sp - 0x40000u && ((z->un >> i & 1) || ((z->sv >> i & 1) && c->unset2[a - (c->sp - 0x40000u)]))) o[i] = leftover(a, z->b[i], mine ? w->second.s[b] : w != c->wr.end() && (w->second.m1 >> b & 1) ? w->second.old[b] : z->b[i], by);
            else if (z->un >> i & 1) { c->copied += o[i] != z->b[i]; o[i] = z->b[i]; }
            else if (z->ov >> i & 1) o[i] = z->b[i];
            else if (a < c->sp && a >= c->sp - 0x40000u && c->unset2[a - (c->sp - 0x40000u)]) {      /* the native run has set nothing here since it opened the frame */
                if (z->sv >> i & 1) { c->copied++; o[i] = z->b[i]; }
                else { if (mine) o[i] = w->second.s[b]; else o[i] = z->b[i];
                    if (!c->evbad++) snprintf(c->evmsg, sizeof c->evmsg, "own stack %08X read (%u bytes at %08X) by exe+%X, not set there; the lifted run had, by exe+%X", a, n, ea, by, w != c->wr.end() ? w->second.by1[b] : 0); }
            }
            else if (mine && !(z->ov && (z->bo >> i & 1) && a < c->sp && w->second.e2[b] < c->out_ep && !own_save(a, w->second.s[b], z->b[i], z->by, w->second.by2[b]) && ruled(c, a, w->second.s[b], z->b[i], z->by, w->second.by2[b]))) o[i] = w->second.s[b];
            else { o[i] = z->b[i]; if ((z->own >> i & 1) && !c->lent++) { c->lent_ea = ea; trail(); } if ((z->own >> i & 1) && g_final) handed(c, ea, by); }
        }
        if (c->pl_live && c->pl_ea - ea < n) o[c->pl_ea - ea] = c->pl_v ^ 1;
        if (g_trace) traced(ea, v, n, 0, by);
        return;
    }
    t_path = 1; for (uint32_t i = 0; i < n;) {
        const uint32_t a = ea + i, ln = a >> 4, b0 = a & 15, k = n - i < 16 - b0 ? n - i : 16 - b0;
        const auto q = c->obs.find((uint64_t)c->epoch << 32 | ln); const auto w = c->wr.find(ln);
        uint8_t real[16]; int have = 0;
        for (uint32_t j = 0; j < k; j++) {
            const uint32_t b = b0 + j;
            if (q != c->obs.end() && (q->second.ov >> b & 1)) o[i + j] = q->second.b[b];
            /* the called function's own stack, written by both runs before the last library call: the lifted run read what was there after
             * the call, which the library may have written over it with the same byte (a register the lifted code had saved there) */
            else if (q != c->obs.end() && (q->second.bo >> b & 1) && a + j < c->sp && w != c->wr.end() && (w->second.m2 >> b & 1) && w->second.e2[b] < c->out_ep && !own_save(a + j, w->second.s[b], q->second.b[b], q->second.by[b >> 2], w->second.by2[b]) && ruled(c, a + j, w->second.s[b], q->second.b[b], q->second.by[b >> 2], w->second.by2[b])) o[i + j] = q->second.b[b];
            else if (w != c->wr.end() && (w->second.m2 >> b & 1)) o[i + j] = w->second.s[b];      /* what this run wrote itself */
            else if (q != c->obs.end() && (q->second.m >> b & 1)) o[i + j] = q->second.b[b];
            else if (q != c->obs.end() && (q->second.bo >> b & 1)) { o[i + j] = q->second.b[b]; if (!c->lent++) { c->lent_ea = ea; trail(); } if (g_final) handed(c, ea, by); }
            else {
                if (!have) { have = 1; if (!c->unseen++) { c->un_ea = ea; c->un_ep = c->epoch; trail(); c->un_step = (uint32_t)c->ei; c->un_near = 0; for (uint32_t e = c->epoch; e-- > 0 && !c->un_near;) if (c->obs.count((uint64_t)e << 32 | ln)) c->un_near = c->epoch - e; } if (!safe_copy(real, ln << 4, 16)) give("reads memory that is not there"); }
                o[i + j] = w != c->wr.end() && (w->second.m1 >> b & 1) ? w->second.old[b] : real[b];
            }
        }
        i += k;
    }
    if (c->pl_live && c->pl_ea - ea < n) o[c->pl_ea - ea] = c->pl_v ^ 1;
    if (g_trace) traced(ea, v, n, 0, by);
}
extern "C" __attribute__((noinline)) int hs_pn_wr(uint32_t ea, const void* v, uint32_t n)
{
    Chk* c = t_c; const uint8_t* s = (const uint8_t*)v; const uint32_t by = (uint32_t)((uintptr_t)__builtin_return_address(0) - exe_base());      /* where the store is: scripts/native/where.py names it */
    if (c->mode == 1 && c->give) return 0;
    if (g_keep && c->mode == 2) kept(c, (uintptr_t)__builtin_return_address(0));
    if (++c->ops > (c->mode == 1 ? g_maxops : c->budget)) { give(c->mode == 1 ? "too long" : "runs much longer than the lifted code"); if (c->mode == 1) return 0; }
    if (c->mode == 2 && g_drop && ea < c->sp && ea >= c->sp - 0x40000u) { static thread_local uint32_t k = 0; if (++k % g_drop == 0) { c->planted = 1; return 1; } }
    if (c->pl_live && c->pl_ea - ea < n) c->pl_live = false;      /* overwritten */
    uint8_t wrong[16]; if (c->mode == 2 && g_wrong && !c->planted && n <= 16 && ea < c->sp && ea >= c->sp - 0x40000u) { static thread_local uint32_t k = 0; if (++k % g_wrong == 0) { c->planted++; memcpy(wrong, s, n); wrong[n - 1] ^= 1; s = wrong; c->pl_ea = ea + n - 1; c->pl_v = wrong[n - 1]; c->pl_by = by; c->pl_live = true; } }
    if (g_trace) traced(ea, v, n, 1, by);
    if (ea < c->sp && ea >= c->sp - 0x40000u) {      /* the bytes are set now; 4: from inside a frame (they die with it), not below the stack pointer */
        const uint32_t at = ea - (c->sp - 0x40000u), k = n < c->sp - ea ? n : c->sp - ea; if (ea < c->lo) c->lo = ea;
        if (c->mode == 1) memset(&c->unset[at], ea >= (uint32_t)c->ctx->gpr[1] ? 4 : 0, k); else memset(&c->unset2[at], 0, k);
    }
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t a = ea + i, b = a & 15; Wr& w = c->wr[a >> 4]; const uint16_t m = (uint16_t)(1u << b);
        if (!((w.m1 | w.m2) & m)) w.old[b] = 0;
        if (c->mode == 1) { if (!(w.m1 & m)) { w.old[b] = vm_base[a]; w.m1 |= m; } w.h1[b] = w.h1[b] * 0x01000193u + s[i] + 1; w.a[b] = s[i]; w.e[b] = c->epoch; w.by1[b] = by; }
        else { if (!((w.m1 | w.m2) & m)) { uint8_t r = 0; safe_copy(&r, a, 1); w.old[b] = r; } w.m2 |= m; w.h2[b] = w.h2[b] * 0x01000193u + s[i] + 1; w.s[b] = s[i]; w.e2[b] = c->epoch; w.by2[b] = by; if (b == (ea & 15) || !b) { const auto q = c->obs.find((uint64_t)c->epoch << 32 | a >> 4); if (q != c->obs.end()) for (uint32_t j = 0; j < n; j++) if (((ea + j) >> 4) == a >> 4) q->second.ov &= (uint16_t)~(1u << ((ea + j) & 15)); } }
    }
    return c->mode == 2;
}
#undef ppu_stwcx32
#undef ppu_stdcx64
extern "C" int ppu_stwcx32(uint64_t addr, uint32_t expected, uint32_t val);
extern "C" int ppu_stdcx64(uint64_t addr, uint64_t expected, uint64_t val);
/* recorded after the store has landed: what was there before is what it expected */
static void atomic_wr(uint32_t ea, const void* now, const void* was, uint32_t n)
{
    uint16_t had[2] = {0, 0}; auto& wr = t_c->wr; for (int j = 0; j < 2; j++) { const auto w = wr.find((ea >> 4) + j); if (w != wr.end()) had[j] = w->second.m1; }
    hs_pn_wr(ea, now, n);
    for (uint32_t i = 0; i < n; i++) { const uint32_t a = ea + i; if (!(had[(a >> 4) - (ea >> 4)] >> (a & 15) & 1)) wr[a >> 4].old[a & 15] = ((const uint8_t*)was)[i]; }
}
/* A try the recorder never saw: when another thread breaks the reservation between the load and the conditional store, the lifted code finds reserve_addr cleared and does not even call
 * ppu_stwcx32, it goes round and loads the newer value. All that is left in the record are two loads of the word in the same epoch with different values. The native run got the first and
 * no failure, went on with the outdated count and everything after it differed ("another thread in between"; run eyf2, 12-25, a leftover register and a NaN in 0078DD30). So its try fails
 * as well while a later load of the same word, with another value, is still to come in this epoch. The loop then takes that one, so this cannot go on for ever and hides nothing: the
 * value stored by the try that counts is still compared. Control: HS_PN_OLDRETRY=1, without it */
static std::atomic<uint64_t> g_retry{0};
static bool lost_try(uint32_t ea, const void* expected, uint32_t n)
{
    static const bool off = std::getenv("HS_PN_OLDRETRY") != nullptr; if (off) return false;
    Chk* c = t_c; for (size_t j = c->rc; j < c->rd.size() && c->rd[j].ep <= c->epoch; j++) if (c->rd[j].ep == c->epoch && c->rd[j].ea == ea && c->rd[j].n == n && memcmp(c->rd[j].b, expected, n)) { const uint64_t k = ++g_retry; if (!(k & (k - 1))) std::fprintf(stderr, "[pnretry] %08X: a try at %08X that lost its reservation in the old run fails in the native one too (%llu so far)\n", t_addr, ea, (unsigned long long)k); return true; }
    return false;
}
extern "C" int hs_pn_stwcx32(uint64_t addr, uint32_t expected, uint32_t val)
{
    if (!t_c || (t_c->give && t_c->mode == 1)) return ppu_stwcx32(addr, expected, val);
    if (t_c->mode == 2) { const uint32_t x = __builtin_bswap32(expected); if (lost_try((uint32_t)addr, &x, 4)) return 0; }
    Ev* e = step(1, (uint32_t)addr, (uint64_t)expected << 32 | val); const uint32_t be = __builtin_bswap32(val), oe = __builtin_bswap32(expected);
    if (t_c->mode == 1) { const size_t at = t_c->ev.size() - 1; const int r = ppu_stwcx32(addr, expected, val); if (r) atomic_wr((uint32_t)addr, &be, &oe, 4); t_c->ev[at].cr = r; t_c->epoch++; return r; }
    const int r = (int)e->cr; if (r) hs_pn_wr((uint32_t)addr, &be, 4); t_c->epoch++; return r;
}
extern "C" int hs_pn_stdcx64(uint64_t addr, uint64_t expected, uint64_t val)
{
    if (!t_c || (t_c->give && t_c->mode == 1)) return ppu_stdcx64(addr, expected, val);
    if (t_c->mode == 2) { const uint64_t x = __builtin_bswap64(expected); if (lost_try((uint32_t)addr, &x, 8)) return 0; }
    Ev* e = step(2, (uint32_t)addr, expected ^ val); const uint64_t be = __builtin_bswap64(val), oe = __builtin_bswap64(expected);
    if (t_c->mode == 1) { const size_t at = t_c->ev.size() - 1; const int r = ppu_stdcx64(addr, expected, val); if (r) atomic_wr((uint32_t)addr, &be, &oe, 8); t_c->ev[at].cr = r; t_c->epoch++; return r; }
    const int r = (int)e->cr; if (r) hs_pn_wr((uint32_t)addr, &be, 8); t_c->epoch++; return r;
}
extern "C" void ps3_hle_call(unsigned int nid, ppu_context* ctx);
extern "C" void lv2_syscall(ppu_context* ctx);
extern "C" uint64_t ppu_timebase_now(void);
extern "C" void ps3_indirect_call(ppu_context* ctx);
extern "C" void hs_hook(unsigned addr, ppu_context* ctx, int after);
extern "C" void hs_override(unsigned addr, ppu_context* ctx, void (*body)(ppu_context*));
#define PN_PLAIN (!t_c || (t_c->give && t_c->mode == 1))
extern "C" void hs_pn_hle(unsigned int nid, ppu_context* ctx) { if (PN_PLAIN) { ps3_hle_call(nid, ctx); return; }
    /* what every import stub does itself, whatever the function (ppu_hle.cpp: vm_write64(sp + 0x28, toc)): the caller's table pointer into its slot, which the
     * caller reads back. Known to both runs as a store of their own, before the call so that the byte that was there is the old one. HS_PN_OLDRULE=3: strict, without it */
    if (g_oldrule != 1 && g_oldrule != 3) { const uint64_t toc = __builtin_bswap64(ctx->gpr[2]); hs_pn_wr((uint32_t)ctx->gpr[1] + 0x28u, &toc, 8); if (PN_PLAIN) { ps3_hle_call(nid, ctx); return; } }
    outside(3, nid, ctx, [&] { ps3_hle_call(nid, ctx); }); }
extern "C" void hs_pn_sys(ppu_context* ctx) { if (PN_PLAIN) lv2_syscall(ctx); else outside(4, (uint32_t)ctx->gpr[11], ctx, [&] { lv2_syscall(ctx); }); }
extern "C" uint64_t hs_pn_timebase(void) { if (PN_PLAIN) return ppu_timebase_now(); Ev* e = step(5, 0, 0); if (t_c->mode == 1) e->ctr = ppu_timebase_now(); return e->ctr; }
extern "C" void hs_pn_icall(ppu_context* ctx)
{
    const uint32_t a = (uint32_t)ctx->ctr; t_ptr = a;
    if (g_trace == 2 && t_c && !(t_c->give && t_c->mode == 1)) traced(a, &ctx->gpr[1], 8, 1);
    if (PN_PLAIN || (a >= 0x10000u && a < 0xE80000u)) { ps3_indirect_call(ctx); return; }
    outside(6, a, ctx, [&] { ps3_indirect_call(ctx); drain(ctx); });
}
extern "C" void hs_pn_hook(unsigned addr, ppu_context* ctx, int after)
{
    if (PN_PLAIN) { hs_hook(addr, ctx, after); return; }
    if (t_c->mode == 2) { lib_again(t_c); t_c->out_ep = ++t_c->epoch; return; }
    Chk* c = t_c; const uint32_t r1 = (uint32_t)ctx->gpr[1]; lib_before(c, r1); t_c = nullptr; t_out++; hs_hook(addr, ctx, after); t_out--; t_c = c; lib_after(c, r1); c->out_ep = ++c->epoch;
}
extern "C" void hs_pn_override(unsigned addr, ppu_context* ctx, void (*body)(ppu_context*))
{
    if (PN_PLAIN) { hs_override(addr, ctx, body); return; }
    /* the port's stand-ins that do what the lifted body does: both runs through the body, whose writes are seen. The others
     * (setjmp, the animation lists, Havok's contact callbacks) do more: the real thing runs and the call is not compared */
    if (addr == 0x00B37824u || addr == 0x006D1508u || addr == 0x006CEFACu || addr == 0x009AFCCCu) { body(ctx); return; }
    if (!g_final) { give("reaches one of the port's own functions"); hs_override(addr, ctx, body); return; }
    outside(7, addr, ctx, [&] { hs_override(addr, ctx, body); drain(ctx); });      /* the final check: done once, what it returned and wrote handed to the second run, as with a library call */
}
#endif

#if defined(HS_PN_CHECK) || defined(HS_PN_MEMCHECK)
/* At every direct call, any thread: what would ps3_indirect_call run now, with which table pointer, and is the active context
 * right already? HS_PN_DIRECT_BREAK=1 (control): a target that is NOT the expected one is taken for it. That must be reported
 * here; the wrong jump itself is made only in the shadow of a check (HS_PN=2), where the comparison of whole calls must see it. */
static std::atomic<uint64_t> g_dhit[2], g_dmiss[2], g_dbad[2];
static int pn_dmain(ppu_context* ctx) { int a; ps3_icall_probe(ctx, 0, &a); return a & 2 ? 0 : 1; }
extern "C" void hs_pn_dmiss(ppu_context* ctx) { if (hs_pn_direct) g_dmiss[pn_dmain(ctx)].fetch_add(1, std::memory_order_relaxed); }
extern "C" int hs_pn_dcheck(ppu_context* ctx, uint32_t ctr, uint32_t r2, uint32_t want, uint32_t toc)
{
    if (!hs_pn_direct) return 0;
    const bool ok = ctr == want && (!toc || r2 == toc);
    if (hs_pn_direct == 1 && !g_dbreak) return ok;      /* =1 in a check build: the plain way, for playing */
    if (!ok && !g_dbreak) return 0;
#ifdef HS_PN_CHECK
    const bool shadow = t_c && t_c->mode == 2;
#else
    const bool shadow = false;
#endif
    int act; void (*fn)(ppu_context*) = ps3_icall_probe(ctx, ctr, &act); void (*lifted)(ppu_context*) = nullptr;
    for (unsigned i = 0; i < pn_dtable_n; i++) if (pn_dtable[i].addr == want) { lifted = pn_dtable[i].lifted; break; }
    const int o = act & 2 || shadow ? 0 : 1;
    const bool bad = !fn || fn != lifted || (toc && r2 != toc) || (!(act & 1) && !shadow);      /* the shadow has a context of its own */
    const uint64_t k = ++g_dhit[o];
    if (bad) { const uint64_t b = ++g_dbad[o]; if (b <= 10) std::fprintf(stderr, "[pnd] WRONG JUMP: pointer %08X r2 %08X, expected %08X r2 %08X, active context %s\n", ctr, r2, want, toc, act & 1 ? "right" : "WRONG"); }
    if ((k & 0x3FFFFFu) == 0) std::fprintf(stderr, "[pnd] main: %llu direct calls checked, %llu WRONG, %llu fell back; other threads: %llu, %llu WRONG, %llu\n",
        (unsigned long long)g_dhit[0].load(), (unsigned long long)g_dbad[0].load(), (unsigned long long)g_dmiss[0].load(), (unsigned long long)g_dhit[1].load(), (unsigned long long)g_dbad[1].load(), (unsigned long long)g_dmiss[1].load());
    return ok || (g_dbreak && shadow);
}
#endif

/* HS_PN_MEMCHECK (hs_pn_mem.h): old address and old test beside the new ones, at every access of native code, any thread */
extern "C" void hs_pn_memck(uint32_t ea, uint64_t at, int special, int special_now, int store)
{
    static std::atomic<uint64_t> all{0}, addr{0}, test{0}, spec{0}; thread_local uint32_t n = 0;
    if (at != ea) { const uint64_t k = ++addr; if (k <= 10) std::fprintf(stderr, "[pnmem] DIFFERENT ADDRESS: %08X, now %llX\n", ea, (unsigned long long)at); }
    if (special != special_now) { const uint64_t k = ++test; if (k <= 10) std::fprintf(stderr, "[pnmem] DIFFERENT TEST at %08X (%s): %d, now %d\n", ea, store ? "store" : "load", special, special_now); }
    if (special) spec++;
    if ((++n & 0xFFFFFFu) == 0) { const uint64_t k = all.fetch_add(0x1000000u) + 0x1000000u;
        static std::atomic<uint64_t> dirty{0}; for (uint32_t i = 0; i < 0x8000u; i += 8) { uint64_t v; memcpy(&v, vm_base + i, 8); if (v) { dirty++; break; } }      /* the null page's first 32 KB, whoever wrote there */
        if ((k & 0xFFFFFFFull) == 0) std::fprintf(stderr, "[pnmem] %llu accesses compared, other address %llu, other test %llu; poll or put word met %llu times; null page found written %llu times\n",
            (unsigned long long)k, (unsigned long long)addr.load(), (unsigned long long)test.load(), (unsigned long long)spec.load(), (unsigned long long)dirty.load()); }
}

/* The control of the write watch proof (sources written with ppu_native.py --deaf): every vector store of native code asks here.
 * Counts those on a line that is watched just now, those that change its bytes, and who makes them. HS_PN_DEAF=1: the watch is
 * told of none of them, so the watch's own check mode has to report the ones that change something it relies on. */
#ifdef _WIN32
extern "C" int vm_swatch_watched(uint32_t ea);
static uint64_t pn_watch_count(uint32_t ea, const void* s, uint32_t n, int kind, uintptr_t by)
{
    static std::atomic<uint64_t> all[2], on[2], chg[2]; static std::mutex mu; static std::unordered_map<uint32_t, uint64_t> who;
    const uint64_t k = all[kind].fetch_add(1, std::memory_order_relaxed) + 1;
    if (vm_swatch_watched(ea) || vm_swatch_watched(ea + n - 1)) {
        on[kind]++;
        if (std::memcmp(vm_base + ea, s, n)) { chg[kind]++; std::lock_guard<std::mutex> l(mu); who[(uint32_t)(by - (uintptr_t)GetModuleHandleA(nullptr))]++; }
    }
    if (kind && !(k & ((1u << 24) - 1))) {
        if (!(k & ((1u << 27) - 1))) {      /* does the question itself work: how many lines are watched at this moment? */
            uint32_t w = 0, lo = 0, hi = 0; for (uint64_t x = 0; x < 0x100000000ull; x += 128) if (vm_swatch_watched((uint32_t)x)) { if (!w++) lo = (uint32_t)x; hi = (uint32_t)x; }
            std::fprintf(stderr, "[pnwatch] lines watched now %u, %08X to %08X\n", w, lo, hi);
        }
        std::fprintf(stderr, "[pnwatch] native vector stores %llu, on a watched line %llu, changing it %llu; scalar stores %llu, on a watched line %llu, changing it %llu; by", (unsigned long long)all[0], (unsigned long long)on[0], (unsigned long long)chg[0],
                     (unsigned long long)all[1], (unsigned long long)on[1], (unsigned long long)chg[1]);
        std::lock_guard<std::mutex> l(mu); int q = 0; for (auto& w : who) if (q++ < 24) std::fprintf(stderr, " exe+%X:%llu", w.first, (unsigned long long)w.second); std::fprintf(stderr, "\n");
    }
    return k;
}
extern "C" int hs_pn_watch_st16(uint32_t ea, const void* s)
{
    static const int deaf = std::getenv("HS_PN_DEAF") ? std::atoi(std::getenv("HS_PN_DEAF")) : 0;
    pn_watch_count(ea, s, 16, 0, (uintptr_t)__builtin_return_address(0)); return deaf;
}
extern "C" void hs_pn_watch_st(uint32_t ea, uint64_t v, uint32_t n)
{
    uint8_t b[8]; for (uint32_t i = 0; i < n; i++) b[i] = (uint8_t)(v >> (8 * (n - 1 - i)));
    pn_watch_count(ea, b, n, 1, (uintptr_t)__builtin_return_address(0));
}
#endif
