/* What resting in a wait loop costs and gives on this processor (flight 272, HS_WAIT_PROBE=1, at start-up only, about a second).
 * Our wait loops look, then run eight PAUSEs, then look again. Zen 2 also has MONITORX/MWAITX: rest until a line is written or a
 * timer runs out, which a program may use without the system's help if the system lets it. Printed:
 *   the processor's own flag, whether MWAITX runs or faults (the fault is caught), how long one PAUSE lasts,
 *   how long MWAITX really rests when asked for a time, how fast a rested thread sees a write, and
 *   what the other half of the core gains while a thread waits beside it in each way (two kinds of work).
 * Decides nothing, changes nothing. The same code runs on Linux (run/scratch/waitprobe) so it is tried before it flies. */
#pragma once
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <cpuid.h>
#include <x86intrin.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <time.h>
#include <unistd.h>
namespace hs_wait_probe {
int pin(int cpu);                                                  /* the platform's: 0 = pinned */
static double ns() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e9 + t.tv_nsec; }
static inline void monitorx(const volatile void* p) { __asm__ volatile(".byte 0x0f,0x01,0xfa" :: "a"(p), "c"(0), "d"(0)); }
static inline void mwaitx(uint32_t hint, uint32_t ticks) { __asm__ volatile(".byte 0x0f,0x01,0xfb" :: "a"(hint), "b"(ticks), "c"(2) : "memory", "cc"); }
static sigjmp_buf g_jmp; static volatile int g_sig;
static void on_fault(int s) { g_sig = s; siglongjmp(g_jmp, 1); }
static bool mwaitx_runs()
{
    alignas(64) static volatile uint64_t line; struct sigaction a, o1, o2, o3; std::memset(&a, 0, sizeof a); a.sa_handler = on_fault; sigemptyset(&a.sa_mask);
    sigaction(SIGILL, &a, &o1); sigaction(SIGSEGV, &a, &o2); sigaction(SIGBUS, &a, &o3); g_sig = 0;
    if (!sigsetjmp(g_jmp, 1)) { monitorx(&line); mwaitx(0, 2000); }
    sigaction(SIGILL, &o1, nullptr); sigaction(SIGSEGV, &o2, nullptr); sigaction(SIGBUS, &o3, nullptr);
    return g_sig == 0;
}
enum Way { NOBODY, SPIN, PAUSE8, REST_C0, REST_C1, SLEEP, WAYS };
static const char* const NAME[WAYS] = { "nobody", "look only", "8 pauses a look (ours)", "MWAITX light", "MWAITX deep", "sleep 50 us" };
struct Line { alignas(128) volatile uint64_t v; char pad[120]; };
static Line g_go, g_stop, g_ping, g_pong; static bool g_mw;
static double g_end;                                               /* nobody waits past this moment, whatever happens */
static void rest(Way w, const volatile uint64_t* p, uint64_t old)
{
    switch (w) {
    case PAUSE8: for (int k = 0; k < 8; k++) _mm_pause(); break;
    case REST_C0: case REST_C1: monitorx(p); if (*p == old) mwaitx(w == REST_C0 ? 0xF0 : 0x00, 40000); break;
    case SLEEP: usleep(50); break;
    default: break;
    }
}
static double work_float(long n)
{
    __m128d a[8]; for (auto& x : a) x = _mm_set1_pd(1.0); const __m128d m = _mm_set1_pd(0.999999), c = _mm_set1_pd(1e-9); const double t = ns();
    for (long i = 0; i < n; i++) for (auto& x : a) x = _mm_add_pd(_mm_mul_pd(x, m), c);
    const double d = ns() - t; volatile double s = 0; for (auto& x : a) s = s + _mm_cvtsd_f64(x); return d;
}
static uint32_t g_ring[1 << 15];                                   /* 128 KB: out of the first cache, inside the second, like much of main's own work */
static double work_memory(long n)
{
    uint32_t i = 0; uint64_t h = 0; const double t = ns();
    for (long k = 0; k < n; k++) { i = g_ring[i]; h += i ^ (h >> 3); if (h & 64) h += k; h ^= g_ring[(i + 77) & 32767]; }
    const double d = ns() - t; volatile uint64_t s = h; (void)s; return d;
}
struct Arg { int cpu; Way way; int kind; double out; int pinned; };
static void* worker(void* p) { Arg* a = (Arg*)p; a->pinned = pin(a->cpu) == 0; while (!g_go.v && ns() < g_end) usleep(500); a->out = a->kind ? work_memory(900000) : work_float(900000); g_stop.v = 1; return nullptr; }
static void* waiter(void* p) { Arg* a = (Arg*)p; a->pinned = pin(a->cpu) == 0; while (!g_go.v && ns() < g_end) usleep(500); long k = 0; while (!g_stop.v) { rest(a->way, &g_stop.v, 0); if (!(++k & 255) && ns() > g_end) break; } return nullptr; }
static double beside(int cw, int cb, Way w, int kind)              /* the work's time on cw while cb waits in way w */
{
    g_go.v = 0; g_stop.v = 0; g_end = ns() + 300e6; Arg A = { cw, w, kind, -1, 0 }, B = { cb, w, kind, 0, 0 }; pthread_t a, b; bool hb = false;
    if (pthread_create(&a, nullptr, worker, &A)) return -1;
    if (w != NOBODY) hb = pthread_create(&b, nullptr, waiter, &B) == 0;
    usleep(3000); g_go.v = 1; pthread_join(a, nullptr); if (hb) pthread_join(b, nullptr);
    return A.pinned && (w == NOBODY || B.pinned) ? A.out : -1;
}
static void* echo(void* p) { Arg* a = (Arg*)p; a->pinned = pin(a->cpu) == 0; for (uint64_t n = 1; n <= 2000; n++) { long k = 0; while (g_ping.v != n) { rest(a->way, &g_ping.v, n - 1); if (!(++k & 255) && ns() > g_end) return nullptr; } g_pong.v = n; } return nullptr; }
struct Trip { int ca, cb; Way w; double out; };
static void* trip_main(void* p)                                    /* the asker keeps looking, the echo rests: how much later does it see the write? 2 us between questions */
{
    Trip* t = (Trip*)p; t->out = -1; if (pin(t->ca)) return nullptr;
    g_ping.v = g_pong.v = 0; g_end = ns() + 200e6; Arg B = { t->cb, t->w, 0, 0, 0 }; pthread_t b; if (pthread_create(&b, nullptr, echo, &B)) return nullptr;
    usleep(2000); double sum = 0; bool ok = true;
    for (uint64_t n = 1; n <= 2000 && ok; n++) {
        const double q = ns(); while (ns() - q < 2000) _mm_pause();
        const double s = ns(); g_ping.v = n; long k = 0; while (g_pong.v != n) { _mm_pause(); if (!(++k & 255) && ns() > g_end) { ok = false; break; } } sum += ns() - s;
    }
    g_end = ok ? g_end : 0; pthread_join(b, nullptr); t->out = ok && B.pinned ? sum / 2000 : -1; return nullptr;
}
static double med(double* v, int n, double q) { std::sort(v, v + n); return v[(int)(q * (n - 1))]; }
static void run(FILE* f)
{
    const double t0 = ns(); unsigned a = 0, b = 0, c = 0, d = 0; __get_cpuid(0x80000001u, &a, &b, &c, &d); const bool flag = c >> 29 & 1;
    double q = ns(); uint64_t k0 = __rdtsc(); usleep(20000); const double ghz = (__rdtsc() - k0) / (ns() - q);
    q = ns(); for (int i = 0; i < 20000; i++) _mm_pause(); const double pz = (ns() - q) / 20000;
    q = ns(); for (int i = 0; i < 2000; i++) (void)ns(); const double clk = (ns() - q) / 2000;
    g_mw = mwaitx_runs();                                           /* tried whatever the flag says: under a hypervisor the flag can read no while the instruction runs (seen on the test PC) */
    std::fprintf(f, "[wait-probe] processor says MONITORX %s; MWAITX %s (signal %d); clock counter %.3f GHz; one PAUSE %.1f ns; one look at the clock %.0f ns\n", flag ? "yes" : "no", g_mw ? "runs" : "FAULTS", (int)g_sig, ghz, pz, clk);
    alignas(64) static volatile uint64_t line;
    if (g_mw) for (uint32_t hint : { 0xF0u, 0x00u }) for (uint32_t ask : { 1000u, 4000u, 20000u, 100000u, 400000u }) {
        static double v[100]; for (double& x : v) { monitorx(&line); const uint64_t s = __rdtsc(); mwaitx(hint, ask); x = (__rdtsc() - s) / ghz; }
        const double m = med(v, 100, .5), lo = v[5], hi = v[94];
        std::fprintf(f, "[wait-probe] MWAITX %s asked %6.2f us: rests %6.2f us (5%% to 95%%: %.2f to %.2f)\n", hint ? "light" : "deep ", ask / ghz / 1e3, m / 1e3, lo / 1e3, hi / 1e3);
    }
    { uint32_t n = 32768; for (uint32_t i = 0; i < n; i++) g_ring[i] = (i * 12345u + 6789u) & (n - 1); }     /* a full cycle: 12345 = 1 mod 4, 6789 odd */
    for (int kind = 0; kind < 2; kind++) {
        double best[WAYS]; for (double& x : best) x = 1e18;
        for (int r = 0; r < 5; r++) for (int w = 0; w < WAYS; w++) { if (!g_mw && (w == REST_C0 || w == REST_C1)) continue; const double x = beside(2, 3, (Way)w, kind); if (x > 0) best[w] = std::min(best[w], x); }
        for (int w = 0; w < WAYS; w++) if (best[w] < 1e18) std::fprintf(f, "[wait-probe] %s work, other half of the core: %-24s %.2f ms, speed %.3f of alone\n", kind ? "memory" : "float ", NAME[w], best[w] / 1e6, best[0] / best[w]);
    }
    for (int w = SPIN; w < SLEEP; w++) for (int to : { 3, 4 }) {
        if (!g_mw && (w == REST_C0 || w == REST_C1)) continue;
        Trip t = { 2, to, (Way)w, -1 }; pthread_t p; if (pthread_create(&p, nullptr, trip_main, &t)) continue; pthread_join(p, nullptr);
        std::fprintf(f, "[wait-probe] question and answer, %s: %-24s %.0f ns\n", to == 3 ? "same core " : "next core ", NAME[w], t.out);
    }
    std::fprintf(f, "[wait-probe] done in %.0f ms\n", (ns() - t0) / 1e6); std::fflush(f);
}
}
