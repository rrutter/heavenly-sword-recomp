// Guest memory snapshot, for diffing against an RPCS3 dump of the same moment.
//
//   HS_MEMDUMP_AT=<seconds>   when to dump, counted from guest entry (required)
//   HS_MEMDUMP_LO / _HI       guest EA range, hex (default 0x10000000-0x20000000,
//                             the lv2 user-memory region the game's heaps live in)
//   HS_MEMDUMP_FILE           output path (default memdump_<lo>.bin in the cwd)
//
// The file is the raw bytes of [LO, HI): file offset + LO == guest EA. Runs on
// the host frame-clock thread, so the guest keeps running while it is written;
// fine for structures that are stable at a stall, not for a moving target.
#include "port_extension.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#ifdef _WIN32
#include <windows.h>
#endif

extern "C" uint8_t* vm_base;

namespace {
std::chrono::steady_clock::time_point g_t0;
double   g_at = -1.0;
bool     g_done = false;
uint32_t g_lo = 0x10000000u, g_hi = 0x20000000u;

void on_start(const char*) {
    const char* at = std::getenv("HS_MEMDUMP_AT");
    if (!at || !*at) return;
    g_at = std::atof(at);
    if (const char* lo = std::getenv("HS_MEMDUMP_LO")) g_lo = (uint32_t)std::strtoul(lo, nullptr, 16);
    if (const char* hi = std::getenv("HS_MEMDUMP_HI")) g_hi = (uint32_t)std::strtoul(hi, nullptr, 16);
    g_t0 = std::chrono::steady_clock::now();
}

void on_frame() {
    if (g_at < 0 || g_done || !vm_base || g_hi <= g_lo) return;
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_t0).count();
    if (t < g_at) return;
    g_done = true;
    char def[64];
    std::snprintf(def, sizeof def, "memdump_%08X.bin", g_lo);
    const char* path = std::getenv("HS_MEMDUMP_FILE");
    if (!path || !*path) path = def;
    FILE* f = std::fopen(path, "wb");
    if (!f) { std::fprintf(stderr, "[memdump] cannot open %s\n", path); return; }
    // The guest space is reserved, not fully committed: write committed,
    // readable 64 KB chunks as-is and zero-fill the rest, so offsets stay exact.
    static uint8_t zero[0x10000];
    size_t n = 0, skipped = 0;
    for (uint32_t ea = g_lo; ea < g_hi; ea += 0x10000u) {
        const uint8_t* p = vm_base + ea;
        bool ok = false;
#ifdef _WIN32
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(p, &mbi, sizeof mbi) == sizeof mbi && mbi.State == MEM_COMMIT &&
            (mbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                            PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE)) &&
            !(mbi.Protect & PAGE_GUARD) &&
            (const uint8_t*)mbi.BaseAddress + mbi.RegionSize >= p + 0x10000)
            ok = true;
#else
        ok = true;
#endif
        n += std::fwrite(ok ? p : zero, 1, 0x10000, f);
        if (!ok) skipped++;
    }
    std::fclose(f);
    std::fprintf(stderr, "[memdump] %zu of %u chunks not committed (zero-filled)\n",
                 skipped, (g_hi - g_lo) / 0x10000u);
    std::fprintf(stderr, "[memdump] t=%.1fs wrote 0x%08X-0x%08X (%zu bytes) to %s\n",
                 t, g_lo, g_hi, n, path);
}

const int g_registered = [] {
    PortExtensionCallbacks c{};
    c.start = on_start;
    c.frame_poll = on_frame;
    return port_extension_register(&c);
}();
}  // namespace
