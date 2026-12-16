// The lifted vector ops checked in a running game (a PPU_VMX_VERIFY build:
// -DHS_VMX_VERIFY=ON, port/cmake/hs_spu_extra.cmake). A diagnostic build only.
//
// In such a build every vperm, vsldoi, lvsl / lvsr and every vector float add,
// subtract, multiply-add, reciprocal and reciprocal square root the game executes
// is computed twice in ps3recomp/runtime/ppu/ppu_vmx.h: by the fast form a normal
// build uses (shuffles, palignr, the lean special-value test) and by the exact
// reference. The two results are compared byte for byte; the reference's is the
// one the game gets, so the game itself runs as the reference build does.
//
// This file holds the two functions the header calls: the counters and the
// report. Every 10 seconds one line:
//   [vmx-verify] checked: vperm N, vsldoi N, lvsl/lvsr N, add/sub N, madd/nmsub N,
//                refp/rsqrte N; MISMATCHES M
// and the first 16 differences with their operands. In a normal build nothing
// calls these functions.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#ifdef _WIN32
#include <windows.h>
#endif

namespace {
constexpr int kKinds = 9;     // 0-5 checked ops; 6-8 a census of helpers that are still scalar (compares, min/max, conversions)
std::atomic<unsigned long long> g_n[kKinds], g_bad;
std::atomic<long long> g_next_ms{0};
thread_local unsigned t_n[kKinds];
thread_local unsigned t_since;

// Per thread, so that the report can say how much of the work is the main guest
// thread's (the one near 100% CPU): its op counts and its CPU time.
struct Thr {
    std::atomic<unsigned long long> n[kKinds];
    unsigned long long last_n = 0, last_cpu = 0;
#ifdef _WIN32
    HANDLE h = nullptr;
    DWORD tid = 0;
#endif
};
constexpr int kMaxThr = 256;
Thr g_thr[kMaxThr];
std::atomic<int> g_nthr{0};
thread_local Thr* t_thr;
long long g_last_report_ms;

Thr* my_thr() {
    if (t_thr) return t_thr;
    const int i = g_nthr.fetch_add(1);
    if (i >= kMaxThr) { g_nthr = kMaxThr; return t_thr = &g_thr[kMaxThr - 1]; }
    Thr* t = &g_thr[i];
#ifdef _WIN32
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &t->h, 0, FALSE, DUPLICATE_SAME_ACCESS);
    t->tid = GetCurrentThreadId();
#endif
    return t_thr = t;
}

long long now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
void hex16(char* out, const void* p) {
    if (!p) { std::strcpy(out, "-"); return; }
    const uint8_t* b = static_cast<const uint8_t*>(p);
    for (int i = 0; i < 16; i++) std::sprintf(out + 2 * i + i / 4, i % 4 == 3 ? "%02X " : "%02X", b[i]);
    out[35] = 0;
}
void report() {
    std::fprintf(stderr, "[vmx-verify] checked: vperm %llu, vsldoi %llu, lvsl/lvsr %llu, add/sub %llu, madd/nmsub %llu, "
                         "refp/rsqrte %llu; MISMATCHES %llu; census: compares %llu, min/max %llu, conversions %llu\n",
                 g_n[0].load(), g_n[1].load(), g_n[2].load(), g_n[3].load(), g_n[4].load(), g_n[5].load(), g_bad.load(),
                 g_n[6].load(), g_n[7].load(), g_n[8].load());
#ifdef _WIN32
    // the three busiest threads of the last interval: ops per second by kind and CPU ms per second
    const long long t = now_ms();
    const double sec = g_last_report_ms ? (t - g_last_report_ms) / 1000.0 : 0.0;
    g_last_report_ms = t;
    struct Row { int i; unsigned long long d[kKinds], tot; double cpu; } top[3] = {};
    const int nt = g_nthr.load() < kMaxThr ? g_nthr.load() : kMaxThr;
    for (int i = 0; i < nt; i++) {
        Thr& th = g_thr[i];
        Row r = {}; r.i = i;
        unsigned long long sum = 0;
        for (int k = 0; k < kKinds; k++) sum += th.n[k].load(std::memory_order_relaxed);
        FILETIME cr, ex, kt, ut;
        unsigned long long cpu = th.last_cpu;
        if (th.h && GetThreadTimes(th.h, &cr, &ex, &kt, &ut))
            cpu = (((unsigned long long)kt.dwHighDateTime << 32) | kt.dwLowDateTime) + (((unsigned long long)ut.dwHighDateTime << 32) | ut.dwLowDateTime);
        r.tot = sum - th.last_n;
        r.cpu = (cpu - th.last_cpu) / 1e4;
        static unsigned long long prev[kMaxThr][kKinds];
        for (int k = 0; k < kKinds; k++) { const unsigned long long v = th.n[k].load(std::memory_order_relaxed); r.d[k] = v - prev[i][k]; prev[i][k] = v; }
        th.last_n = sum; th.last_cpu = cpu;
        for (int j = 0; j < 3; j++)
            if (r.tot > top[j].tot) { for (int m = 2; m > j; m--) top[m] = top[m - 1]; top[j] = r; break; }
    }
    if (sec > 0)
        for (int j = 0; j < 3; j++)
            if (top[j].tot)
                std::fprintf(stderr, "[vmx-verify]   thread %lu: cpu %.0f ms/s; per s: vperm %.0f, vsldoi %.0f, lvsl/lvsr %.0f, add/sub %.0f, madd/nmsub %.0f, refp/rsqrte %.0f; compares %.0f, min/max %.0f, conversions %.0f\n",
                             (unsigned long)g_thr[top[j].i].tid, top[j].cpu / sec, top[j].d[0] / sec, top[j].d[1] / sec, top[j].d[2] / sec,
                             top[j].d[3] / sec, top[j].d[4] / sec, top[j].d[5] / sec, top[j].d[6] / sec, top[j].d[7] / sec, top[j].d[8] / sec);
#endif
}
}  // namespace

extern "C" void ppu_vmx_verify_tick(int kind) {
    t_n[kind]++;
    if (++t_since < 4096) return;
    t_since = 0;
    for (int k = 0; k < kKinds; k++)
        if (t_n[k]) {
            g_n[k].fetch_add(t_n[k], std::memory_order_relaxed);
            my_thr()->n[k].fetch_add(t_n[k], std::memory_order_relaxed);
            t_n[k] = 0;
        }
    const long long t = now_ms();
    long long due = g_next_ms.load(std::memory_order_relaxed);
    if (t >= due && g_next_ms.compare_exchange_strong(due, t + 10000)) report();
}

extern "C" void ppu_vmx_verify_fail(const char* op, const void* fast, const void* ref, const void* a, const void* b, const void* c) {
    const unsigned long long n = g_bad.fetch_add(1) + 1;
    if (n > 16) return;
    char f[40], w[40], sa[40], sb[40], sc[40];
    hex16(f, fast); hex16(w, ref);
    if (op[0] == 'l') {      // lvsl / lvsr: a points at the 64-bit effective address
        uint64_t ea; std::memcpy(&ea, a, 8);
        std::fprintf(stderr, "[vmx-verify] MISMATCH #%llu %s ea 0x%llX: fast %s ref %s\n", n, op, (unsigned long long)ea, f, w);
        return;
    }
    hex16(sa, a); hex16(sb, b); hex16(sc, c);
    std::fprintf(stderr, "[vmx-verify] MISMATCH #%llu %s: fast %s ref %s | a %s b %s c %s\n", n, op, f, w, sa, sb, sc);
}
