// Extra PPU-side Havok worker threads ("helpers") for the collision jobs.
//
// What the game does: Havok's multithreaded step (hkpWorld::stepProcessMt, func_00BEDE0C)
// runs on the main thread, and five SPURS tasks on the SPUs take the collide and solve jobs
// from the job queue (simulation + 0x140). HS_HK_MODE=3 (hs_hooks.cpp) lets main take the
// SPU collide jobs too. A collide job runs several times faster through the PPU code than
// through the emulated SPU code, so the step ends with main waiting for the jobs the SPU
// tasks happened to take (PS5 flight 114: 3.8 ms of waiting in a 7.6 ms step).
//
// What Havok provides: stepProcessMt takes a thread token; token 1 is a second PPU thread
// (job-queue thread type 1, with its own rule at queue + 0x31). The game links Havok's
// worker-thread function for it (hkpMultithreadingUtil's, func_009B603C: thread memory,
// hkBaseSystem::initThread, a stack area, then stepProcessMt in a loop) but never starts
// one. This file starts such threads and runs the same initialisation; the loop is ours:
//
//   - a helper is a guest PPU thread (sys_ppu_thread_create, entry = func_009B603C's
//     descriptor); scripts/hook_lifted.py --override 0x009B603C hands the entry to
//     hs_hkw_thread here. The game never calls that function, so nothing else changes.
//   - init, as func_009B603C does it: hkThreadMemory(memory, 16) on the guest stack
//     (func_00B68618), hkBaseSystem::initThread (func_00B63114: registers the thread in
//     Havok's two per-thread tables, keyed by r13), setStackArea (func_00B67AA4). The stack
//     area is a part of the helper's own guest stack, not a block of the game's Havok heap.
//     The helper's timer stream stays empty (no Havok timers on it).
//   - per world step (main's hooks at func_00BD5C88 entry / exit, hs_hooks.cpp): main opens
//     the step, a helper calls stepProcessMt(simulation, token 1) whenever the SPU collide
//     queue (queue 3) holds jobs, main closes the step and waits until no helper is inside.
//   - thread type 1's rule is {1; 3}: the SPU collide queue only (written with HS_HK_MODE's
//     rules, hs_hooks.cpp). Jobs of the CPU queues (0, 1: the ones that may call back into
//     game code) and the SPU dynamics queue stay where they are.
//   - a level (re)load rebuilds Havok's memory: the game frees its hkMemory object and makes a
//     new one, and builds a new thread memory for main (runs f199b / rfh1-2, 2026-12-13/14: the
//     helper kept the old one, its next allocation called through the freed object's first word,
//     "unresolved indirect call -> 0x05000000", lr 0x00B68108). Main's step entry sees the object or
//     main's thread memory change and bumps a generation; a helper that wakes into a newer generation
//     builds its thread memory again on the new object (the same three calls) before it takes part.
//     Its old thread memory is dropped, not destroyed: the blocks it cached were in the freed heap.
//   - a helper never sleeps on the queue's semaphore: its calls of func_00E24108
//     (finishJobAndGetNextJob) get waitStatus 1 (do not wait) from the hook, so it cannot
//     swallow a wake-up meant for main (the queue wakes one CPU waiter per new CPU job, and
//     a helper could not take that job). Between jobs it polls the queue's count.
//
// Not bit-equal to the all-SPU step, in the same way as HS_HK_MODE=3 already is: which
// thread runs a collide job depends on timing, and the PPU code path computes it.
//
//   HS_HK_HELPERS=1       one helper (needs HS_HK_MODE=3; more are not possible, see kMax).
//                         0 or unset: none, no thread is created and nothing here runs.
//   HS_HK_HELPERS_AB=s    helpers take part / stay out in turns of s seconds, "[hk-help]
//                         on|off" at each switch (the threads exist in both states). Each turn
//                         that ends prints its own line ("[hk-help] turn <state>: frames, FPS")
//                         and, with HS_HK_PHASELOG, its own phase table (hs_hk_turn). With
//                         HS_HK_SPU_COLLIDE=2 the cycle is off, on, off, on+out ("on, SPU
//                         collide out": the SPU collide tasks get no sector jobs in that turn).
//   HS_HK_HELPERS_LOG=1   every 10 s: steps, calls that got jobs and busy time per helper.
//   HS_HK_HELPER_AREA=kb  size of a helper's Havok stack area (default: main's).
#ifdef _WIN32
#include <windows.h>
#else
#include "win32_compat.h"
#endif
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "ppu_context.h"

extern "C" uint8_t* vm_base;
extern "C" void ps3_indirect_call_to(ppu_context* ctx, uint32_t target);
extern "C" int64_t sys_ppu_thread_create(ppu_context* ctx);
extern "C" void hs_hk_turn(const char* tag, const char* ended);   // hs_hooks.cpp

namespace {
constexpr uint32_t kWorkerOpd      = 0x00ED06E8u;   // descriptor of func_009B603C
constexpr uint32_t kTocGame        = 0x00F34308u;
constexpr uint32_t kTocHavok       = 0x00F44304u;
constexpr uint32_t kFnTmCtor       = 0x00B68618u;   // hkThreadMemory::hkThreadMemory(this, hkMemory*, 16)
constexpr uint32_t kFnInitThread   = 0x00B63114u;   // hkBaseSystem::initThread(hkThreadMemory*)
constexpr uint32_t kFnSetStackArea = 0x00B67AA4u;   // hkThreadMemory::setStackArea(this, buf, size)
constexpr uint32_t kFnStepProcess  = 0x00BEDE0Cu;   // stepProcessMt(simulation, const hkThreadToken*)
constexpr uint32_t kMemInstanceRef = kTocGame + 0x52CCu;   // -> address of hkMemory's instance pointer
constexpr uint32_t kTlsThreadMem   = 0x1036DEB0u;   // per-thread table: hkThreadMemory*
constexpr uint32_t kTlsMonitor     = 0x1036DEF0u;   // per-thread table: hkMonitorStream
constexpr uint32_t kArgMagic       = 0x48480000u;
// One helper only. Havok's two per-thread tables hold three registered threads; a fourth
// slot is shared by every other thread. The game fills slot 0 (main) and slot 1, a helper
// gets slot 2. A second helper found no slot (run hkq16, 2026-12-08) and its initThread
// wrote the shared slot, so it is not offered.
constexpr int      kMax            = 1;

int env_int(const char* name, int dflt) { const char* e = std::getenv(name); return e && *e ? (int)std::strtol(e, nullptr, 0) : dflt; }
uint32_t rd32(uint32_t ea) { uint32_t v; std::memcpy(&v, vm_base + ea, 4); return __builtin_bswap32(v); }
uint64_t rd64(uint32_t ea) { uint64_t v; std::memcpy(&v, vm_base + ea, 8); return __builtin_bswap64(v); }
void wr32(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v); std::memcpy(vm_base + ea, &v, 4); }
void wr64(uint32_t ea, uint64_t v) { v = __builtin_bswap64(v); std::memcpy(vm_base + ea, &v, 8); }
long long now_us() {
    static LARGE_INTEGER f; static bool init = (QueryPerformanceFrequency(&f), true); (void)init;
    LARGE_INTEGER t; QueryPerformanceCounter(&t);
    return (long long)((double)t.QuadPart * 1e6 / (double)f.QuadPart);
}

struct Helper {
    std::atomic<int> state{0};          // 0 none, 1 starting, 2 ready, 3 failed
    std::atomic<int> running{0};        // inside a step (may be in guest code)
    ppu_context* ctx = nullptr;
    std::atomic<uint32_t> tm{0};          // its hkThreadMemory (guest address), for the memory watch
    uint32_t gen = 0;                     // Havok memory generation its thread memory was built on
    uint32_t inits = 0;                   // times built (1 = only at start)
    // stats (the helper writes, the report reads)
    std::atomic<unsigned long long> steps{0}, calls{0}, busy_us{0};
};
Helper g_h[kMax];
int g_n = -1;                           // HS_HK_HELPERS, read at the first step
int g_ab = 0, g_log = 0, g_area_kb = 0;
bool g_started = false;
std::atomic<int> g_open{0};
std::atomic<int> g_spu_out{0};          // this turn takes the SPU collide tasks out (HS_HK_SPU_COLLIDE=2)
std::atomic<uint32_t> g_seq{0}, g_sim{0};
std::atomic<uint32_t> g_gen{0};         // bumped when the game rebuilds Havok's memory (a level load)
SRWLOCK g_lock = SRWLOCK_INIT;
CONDITION_VARIABLE g_cv = CONDITION_VARIABLE_INIT;
// set at thread start, for hs_hkhelp_is (read by every thread that runs func_00E24108)
std::atomic<ppu_context*> g_ctx[kMax];

// A guest call from host code on this thread's context: the callee's TOC in r2, a return
// address of the game's own worker function in lr (nothing jumps there).
void gcall(ppu_context* ctx, uint32_t fn, uint32_t toc, uint32_t lr) {
    const uint64_t r2 = ctx->gpr[2], l0 = ctx->lr;
    ctx->gpr[2] = toc;
    ctx->lr = lr;
    ps3_indirect_call_to(ctx, fn);
    ctx->gpr[2] = r2;
    ctx->lr = l0;
}

// Is this thread's key (r13) among the first three of a per-thread table? Those are the
// ones the lifted lookups compare; any other thread shares the fourth slot.
int tls_index(uint32_t table, uint64_t r13) {
    for (int i = 0; i < 3; ++i)
        if (rd64(table + 8 + 8 * (uint32_t)i) == r13) return i;
    return -1;
}

void run_step(Helper& h, ppu_context* ctx, uint32_t tok) {
    const uint32_t sim = g_sim.load(std::memory_order_acquire);
    if (!sim) return;
    const uint32_t queue = sim + 0x140u;
    h.steps.fetch_add(1, std::memory_order_relaxed);
    unsigned idle = 0;
    while (g_open.load(std::memory_order_acquire)) {
        const uint32_t qd = rd32(queue + 0x28u);                 // the queue's data (what its lock returns)
        if (qd && rd32(qd + 0x58u) != 0) {                       // jobs in queue 3 (SPU collide)
            const long long t0 = g_log ? now_us() : 0;
            ctx->gpr[3] = sim;
            ctx->gpr[4] = tok;
            gcall(ctx, kFnStepProcess, kTocHavok, 0x009B6224u);
            if (g_log) {
                h.calls.fetch_add(1, std::memory_order_relaxed);
                h.busy_us.fetch_add((unsigned long long)(now_us() - t0), std::memory_order_relaxed);
            }
            idle = 0;
        } else {
            for (int i = 0; i < 8; ++i) __builtin_ia32_pause();
            if (++idle > 4096) { idle = 0; SwitchToThread(); }   // a long quiet stretch: let others run
        }
    }
}

void report() {
    static long long next = 0;
    const long long now = now_us();
    if (now < next) return;
    const bool first = next == 0;
    next = now + 10000000;
    for (int i = 0; i < g_n; ++i) {
        Helper& h = g_h[i];
        const unsigned long long s = h.steps.exchange(0), c = h.calls.exchange(0), b = h.busy_us.exchange(0);
        if (!first && s)
            std::fprintf(stderr, "[hk-help] helper %d: %llu steps, %.2f calls with jobs a step, busy %.0f us a step\n",
                         i, s, (double)c / (double)s, (double)b / (double)s);
    }
    std::fflush(stderr);
}
}  // namespace

// hkThreadMemory(memory, 16) on the new or current Havok memory object, initThread, setStackArea,
// then the check that Havok's tables hold it. On a rebuild (a level load) the same three calls run
// again on the same place in the helper's frame. false: not registered as Havok expects.
bool build_thread_memory(Helper& h, ppu_context* ctx, uint32_t tm, uint64_t sp0, int idx) {
    h.gen = g_gen.load(std::memory_order_acquire);             // first the generation, then the object
    std::memset(vm_base + tm, 0, 0x500);
    const uint32_t mem = rd32(rd32(kMemInstanceRef));           // hkMemory's instance
    ctx->gpr[3] = tm; ctx->gpr[4] = mem; ctx->gpr[5] = 0x10;
    gcall(ctx, kFnTmCtor, kTocHavok, 0x009B60A0u);
    ctx->gpr[3] = tm;
    gcall(ctx, kFnInitThread, kTocHavok, 0x009B60ACu);

    // The stack area: the low part of this thread's guest stack. The stack was created with
    // area + 0x120000 bytes (hs_hkhelp_begin); the call stack keeps the megabyte above it.
    const uint32_t area = (uint32_t)g_area_kb * 1024u;
    const uint32_t top = ((uint32_t)sp0 + 0xFFFu) & ~0xFFFu;
    const uint32_t base = (top - (area + 0x120000u) + 0x10000u + 15u) & ~15u;
    ctx->gpr[3] = tm; ctx->gpr[4] = base; ctx->gpr[5] = area;
    gcall(ctx, kFnSetStackArea, kTocHavok, 0x009B6110u);

    const uint64_t r13 = ctx->gpr[13];
    const int i_mem = tls_index(kTlsThreadMem, r13), i_mon = tls_index(kTlsMonitor, r13);
    const uint32_t slot = i_mem >= 0 ? rd32(kTlsThreadMem + 0x28u + 4u * (uint32_t)i_mem) : 0;
    std::fprintf(stderr, "[hk-help] helper %d: %s guest thread %llu, r13 0x%08llX, thread memory 0x%08X on Havok memory 0x%08X (generation %u, "
                         "table slot %d holds 0x%08X), timer table slot %d, stack area 0x%08X + %u KB\n",
                 idx, h.inits ? "rebuilt after a Havok memory rebuild:" : "", (unsigned long long)ctx->thread_id, (unsigned long long)r13,
                 tm, mem, h.gen, i_mem, slot, i_mon, base, area / 1024u);
    if (i_mem < 0 || i_mon < 0 || slot != tm) {
        std::fprintf(stderr, "[hk-help] helper %d: not registered as Havok expects, it stays out\n", idx);
        std::fflush(stderr);
        return false;
    }
    std::fflush(stderr);
    ++h.inits;
    return true;
}

// The thread body: scripts/hook_lifted.py --override 0x009B603C, via hs_override.
extern "C" void hs_hkw_thread(ppu_context* ctx, void (*body)(ppu_context*)) {
    const uint32_t arg = (uint32_t)ctx->gpr[3];
    if ((arg & 0xFFFFFF00u) != kArgMagic || (int)(arg & 0xFFu) >= kMax) { body(ctx); return; }
    Helper& h = g_h[arg & 0xFFu];
    const int idx = (int)(arg & 0xFFu);
    h.ctx = ctx;
    g_ctx[idx].store(ctx, std::memory_order_release);

    // A frame like func_009B603C's own: back chain, the token at +0x70, the hkThreadMemory at +0x80.
    const uint64_t sp0 = ctx->gpr[1];
    const uint32_t sp = (uint32_t)sp0 - 0x600u;
    wr64(sp, sp0);
    ctx->gpr[1] = sp;
    const uint32_t tok = sp + 0x70u, tm = sp + 0x80u;
    wr32(tok, 1);                                                // HK_THREAD_TOKEN_SECOND
    h.tm.store(tm, std::memory_order_release);

    if (!build_thread_memory(h, ctx, tm, sp0, idx)) {
        h.state.store(3, std::memory_order_release);
        for (;;) Sleep(1000);
    }
    h.state.store(2, std::memory_order_release);

    uint32_t last = 0;
    for (;;) {
        AcquireSRWLockExclusive(&g_lock);
        while (!(g_open.load(std::memory_order_acquire) && g_seq.load(std::memory_order_acquire) != last))
            SleepConditionVariableSRW(&g_cv, &g_lock, 1000, 0);
        ReleaseSRWLockExclusive(&g_lock);
        h.running.store(1);                                      // then look again: main closes, then waits for this
        last = g_seq.load();
        if (h.gen != g_gen.load(std::memory_order_acquire) && !build_thread_memory(h, ctx, tm, sp0, idx)) {
            h.state.store(3, std::memory_order_release);         // stays out from now on
            h.running.store(0);
            for (;;) Sleep(1000);
        }
        if (g_open.load()) run_step(h, ctx, tok);
        h.running.store(0);
    }
}

// 1 if ctx is a helper's: hs_hooks.cpp makes its func_00E24108 calls non-waiting.
extern "C" int hs_hkhelp_is(const ppu_context* ctx) {
    for (int i = 0; i < kMax; ++i)
        if (g_ctx[i].load(std::memory_order_relaxed) == ctx) return 1;
    return 0;
}

// Is the running world step open for the helpers? (after hs_hkhelp_begin; for HS_HK_STEPLOG)
extern "C" int hs_hkhelp_on(void) { return g_open.load(std::memory_order_acquire); }
extern "C" int hs_hkhelp_spu_out(void) { return g_spu_out.load(std::memory_order_acquire); }

// How many helpers are asked for (HS_HK_MODE's rule for thread type 1 follows it).
extern "C" int hs_hkhelp_count(void) {
    if (g_n < 0) {
        int n = env_int("HS_HK_HELPERS", 0);
        if (n < 0) n = 0;
        if (n > kMax) n = kMax;
        g_ab = env_int("HS_HK_HELPERS_AB", 0);
        g_log = env_int("HS_HK_HELPERS_LOG", 0);
        g_area_kb = env_int("HS_HK_HELPER_AREA", 0);
        g_n = n;
    }
    return g_n;
}

// Main, at the world step's entry (func_00BD5C88, r3 = the world). rules_on: HS_HK_MODE's
// rules are the ones in the queue now (thread type 1 = {1; 3}).
extern "C" void hs_hkhelp_begin(ppu_context* ctx, int rules_on) {
    if (hs_hkhelp_count() <= 0 || !rules_on) return;
    const uint32_t world = (uint32_t)ctx->gpr[3];
    const uint32_t sim = rd32(world + 8u);
    if (!g_started) {
        g_started = true;
        // main's own stack area gives the size (hkThreadMemory + 0x20), unless HS_HK_HELPER_AREA says
        const uint64_t r13 = ctx->gpr[13];
        const int im = tls_index(kTlsThreadMem, r13);
        const uint32_t main_tm = rd32(kTlsThreadMem + 0x28u + 4u * (uint32_t)(im >= 0 ? im : 3));
        const uint32_t main_area = main_tm ? rd32(main_tm + 0x20u) : 0;
        if (g_area_kb <= 0) g_area_kb = (int)((main_area ? main_area : 0x200000u) / 1024u);
        if (g_area_kb < 256) g_area_kb = 256;
        if (g_area_kb > 16384) g_area_kb = 16384;
        std::fprintf(stderr, "[hk-help] %d helper(s): main's thread memory 0x%08X (table slot %d), its stack area %u KB, helpers get %d KB%s\n",
                     g_n, main_tm, im, main_area / 1024u, g_area_kb, g_ab ? ", A/B" : "");
        const uint32_t scratch = ((uint32_t)ctx->gpr[1] - 0x800u) & ~15u;   // free guest stack below main's frame
        for (int i = 0; i < g_n; ++i) {
            g_h[i].state.store(1, std::memory_order_release);
            char name[32];
            std::snprintf(name, sizeof name, "hs hk helper %d", i);
            std::memset(vm_base + scratch, 0, 0x40);
            std::memcpy(vm_base + scratch + 0x10u, name, std::strlen(name) + 1);
            ppu_context c = *ctx;
            c.gpr[3] = scratch;                                  // thread id out
            c.gpr[4] = kWorkerOpd;                               // entry: func_009B603C (hs_hkw_thread)
            c.gpr[5] = kArgMagic | (uint32_t)i;
            c.gpr[6] = 1000;                                     // priority
            c.gpr[7] = (uint32_t)g_area_kb * 1024u + 0x120000u;  // guest stack: the area + the call stack
            c.gpr[8] = 0;                                        // not joinable
            c.gpr[9] = scratch + 0x10u;
            const int64_t rc = sys_ppu_thread_create(&c);
            if (rc != 0) {
                std::fprintf(stderr, "[hk-help] helper %d: thread create failed (0x%llX)\n", i, (unsigned long long)rc);
                g_h[i].state.store(3, std::memory_order_release);
            }
        }
        std::fflush(stderr);
    }
    {
        // Watch (2026-12-13 night, the Roach freeze of run f199a3): Havok's memory object as the game holds it
        // now, its first word, main's thread memory and the object that one points to, against what each helper
        // was built with. A line whenever any of them changes.
        static uint32_t s_mem = 0, s_vt = 0, s_mtm = 0, s_mmem = 0;
        const uint32_t mem = rd32(rd32(kMemInstanceRef)), vt = mem ? rd32(mem) : 0;
        const int im = tls_index(kTlsThreadMem, ctx->gpr[13]);
        const uint32_t mtm = rd32(kTlsThreadMem + 0x28u + 4u * (uint32_t)(im >= 0 ? im : 3));
        const uint32_t mmem = mtm ? rd32(mtm + 4u) : 0;
        if ((s_mem || s_mtm) && (mem != s_mem || mtm != s_mtm)) {
            g_gen.fetch_add(1, std::memory_order_acq_rel);       // a rebuild: helpers build their thread memory again
            std::fprintf(stderr, "[hk-help] Havok memory rebuilt (0x%08X -> 0x%08X, main's thread memory 0x%08X -> 0x%08X): helpers build theirs again, generation %u\n",
                         s_mem, mem, s_mtm, mtm, g_gen.load());
        }
        if (mem != s_mem || vt != s_vt || mtm != s_mtm || mmem != s_mmem) {
            const uint32_t htm = g_h[0].tm.load(std::memory_order_acquire);
            std::fprintf(stderr, "[hk-help] memory watch: Havok memory object 0x%08X (first word 0x%08X), was 0x%08X (0x%08X); main's thread memory 0x%08X "
                                 "points to 0x%08X, was 0x%08X -> 0x%08X; helper 0's thread memory 0x%08X points to 0x%08X\n",
                         mem, vt, s_mem, s_vt, mtm, mmem, s_mtm, s_mmem, htm, htm ? rd32(htm + 4u) : 0);
            std::fflush(stderr);
            s_mem = mem; s_vt = vt; s_mtm = mtm; s_mmem = mmem;
        }
    }
    if (g_ab > 0) {
        // two states: on, off. With HS_HK_SPU_COLLIDE=2 four turns: off, on, off, on with the SPU collide tasks out.
        static int last = -1;
        static const int three = [] { const char* e = std::getenv("HS_HK_SPU_COLLIDE"); return (e && *e == '2') ? 1 : 0; }();
        static const char* const name2[2] = { "on", "off" };
        static const char* const name4[4] = { "off", "on", "off", "on, SPU collide out" };
        const int w = (int)((now_us() / 1000000 / g_ab) & (three ? 3 : 1));
        if (w != last) {
            hs_hk_turn("hk-help", last < 0 ? nullptr : (three ? name4[last] : name2[last]));
            last = w;
            std::fprintf(stderr, "[hk-help] %s\n", three ? name4[w] : name2[w]); std::fflush(stderr);
        }
        g_spu_out.store(three && w == 3, std::memory_order_release);
        if (three ? !(w & 1) : w) return;
    }
    bool any = false;
    for (int i = 0; i < g_n; ++i) any = any || g_h[i].state.load(std::memory_order_acquire) == 2;
    if (!any) return;
    g_sim.store(sim, std::memory_order_release);
    AcquireSRWLockExclusive(&g_lock);
    g_seq.fetch_add(1);
    g_open.store(1);
    ReleaseSRWLockExclusive(&g_lock);
    WakeAllConditionVariable(&g_cv);
    if (g_log) report();
}

// Main, at the world step's exit: close the step and wait until no helper is inside it.
// All jobs are finished when main gets here, so a helper is at most between two polls.
extern "C" void hs_hkhelp_end(ppu_context* ctx) {
    (void)ctx;
    if (g_n <= 0 || !g_open.load(std::memory_order_relaxed)) return;
    g_open.store(0);
    for (int i = 0; i < g_n; ++i)
        while (g_h[i].running.load()) __builtin_ia32_pause();
}
