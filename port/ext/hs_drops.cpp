// hs_drops.cpp -- what the runtime refuses, counted (2026-12-26). Two checks drop an access and used to go silent after eight lines, so a log could not say how
// many there were: a guest store into the null page (ppu_loader.cpp, [null-write]) and a malformed SPU transfer (spu_dma.h, [mfc] REJECTED).
// The first eight of each stay in full as before. Here every one is counted by who did it; a line every 10 s when a count grew, and once at exit:
//   [drops] null-page stores 25: 00A1B2C4 x20, 005EF018 x5 | refused transfers 3: image 4 pc 01A40 x3
// The place is looked up when the line is written, never when the store is dropped. HS_DROPS=0: off.
// NOT seen by the store check: vector and byte-reversed stores, 128-byte clears, 0x1000 to 0xFFFF. "No line" is not "no null stores".
// HS_DROPS_TEST=<n>: n planted stores to 0x10 and n planted refusals at the first poll, to show the count is right. Never in a flight.
#include "port_extension.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
extern "C" { extern void (*ppu_null_store_hook)(void*); uint32_t ppu_prof_resolve_host(void*); void vm_write32(uint64_t, uint32_t);
             extern void (*ps3_mfc_reject_hook)(const void*, int, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t); }
namespace {
constexpr int N = 64;
struct Table {                                                   // open addressing, never emptied; when full the rest counts under "others"
    std::atomic<uint64_t> key[N], n[N], others, all; uint64_t said = 0;
    void add(uint64_t k)
    {
        all.fetch_add(1, std::memory_order_relaxed);
        for (int i = 0, at = (int)((k * 0x9E3779B97F4A7C15ull) >> 58); i < N; i++, at = (at + 1) % N) {
            uint64_t have = key[at].load(std::memory_order_relaxed);
            if (!have && key[at].compare_exchange_strong(have, k, std::memory_order_relaxed)) have = k;
            if (have == k) { n[at].fetch_add(1, std::memory_order_relaxed); return; }
        }
        others.fetch_add(1, std::memory_order_relaxed);
    }
};
Table g_null, g_mfc;
void on_null(void* ra) { g_null.add((uint64_t)(uintptr_t)ra); }
void on_mfc(const void*, int image, uint32_t pc, uint32_t, uint32_t, uint32_t, uint32_t) { g_mfc.add(1ull << 63 | (uint64_t)(uint32_t)image << 32 | pc); }
int part(char* o, int cap, const char* what, Table& t, bool spu)
{
    int w = snprintf(o, cap, "%s %llu", what, (unsigned long long)t.all.load()); const char* sep = ": ";
    bool done[N] = {};
    for (int k = 0; k < 8 && w < cap - 60; k++) {                // the eight busiest
        int b = -1; for (int i = 0; i < N; i++) if (!done[i] && t.n[i].load() && (b < 0 || t.n[i].load() > t.n[b].load())) b = i;
        if (b < 0) break;
        done[b] = true; const uint64_t key = t.key[b].load();
        if (spu) w += snprintf(o + w, cap - w, "%simage %d pc %05X x%llu", sep, (int)(key >> 32 & 0x7FFFFFFF), (unsigned)key, (unsigned long long)t.n[b].load());
        else     w += snprintf(o + w, cap - w, "%s%08X x%llu", sep, ppu_prof_resolve_host((void*)(uintptr_t)key), (unsigned long long)t.n[b].load());
        sep = ", ";
    }
    if (const uint64_t r = t.others.load()) w += snprintf(o + w, cap - w, ", others x%llu", (unsigned long long)r);
    return w;
}
void say(const char* when)
{
    const uint64_t a = g_null.all.load(), b = g_mfc.all.load(); if (a == g_null.said && b == g_mfc.said && !*when) return;
    g_null.said = a; g_mfc.said = b; char s[1400]; int w = part(s, 700, "null-page stores", g_null, false);
    w += snprintf(s + w, sizeof s - w, " | "); part(s + w, (int)sizeof s - w, "refused transfers", g_mfc, true);
    fprintf(stderr, "[drops]%s %s\n", when, s);
}
void poll()
{
    static unsigned k; static std::chrono::steady_clock::time_point last;
    if (!k) if (const char* e = getenv("HS_DROPS_TEST")) for (int i = 0, n = atoi(e); i < n; i++) { vm_write32(0x10, i); on_mfc(nullptr, 7, 0x1234, 0, 0, 0, 0); }
    if (k++ & 63) return;                                        // the clock is a system call on the PS5
    const auto now = std::chrono::steady_clock::now(); if (now - last < std::chrono::seconds(10)) return;
    last = now; say("");
}
const int g_registered = [] {
    const char* e = getenv("HS_DROPS"); if (e && *e == '0') return 0;
    ppu_null_store_hook = on_null; if (!ps3_mfc_reject_hook) ps3_mfc_reject_hook = on_mfc;      // hs_trap.cpp's own hook, a test tool, goes first
    atexit([] { say(" at exit:"); });
    PortExtensionCallbacks c{}; c.frame_poll = poll; return port_extension_register(&c);
}();
}  // namespace
