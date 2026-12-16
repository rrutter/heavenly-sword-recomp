// r14-r31 call-preservation probe (scripts/nv_check.py; generated files built
// with PPU_NV_CHECK 1 -- a diagnostic build only).
//
// The plan for r14-r31 as function-locals (docs/perf_backlog.md) rests on one
// assumption: every call -- direct, indirect, through the trampoline drain --
// gives the caller back r14-r31 unchanged, and no callee reads the caller's
// r14-r31 as an input (it may only save and restore them). Under that
// assumption a caller can keep them in host locals across calls.
//
//   HS_NV_CHECK=1  report calls whose callee changed r14-r31 (first 40 sites)
//   HS_NV_CHECK=2  simulate the locals design exactly: poison r14-r31 before
//                  every call, put the caller's values back after. A game that
//                  plays correctly this way is safe to transform.
//   unset/0        the probes only copy (no checks).
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "ppu_context.h"

namespace {
int mode() {
    static int m = -1;
    if (m < 0) {
        const char* e = std::getenv("HS_NV_CHECK");
        m = e ? std::atoi(e) : 0;
        if (m) std::fprintf(stderr, "[nv-check] mode %d\n", m);
    }
    return m;
}
constexpr int kMaxSites = 4096;
uint32_t s_sites[kMaxSites];
int s_nsites;
long s_reports, s_calls;
}

extern "C" void hs_nv_before(ppu_context* ctx, uint64_t* nv) {
    std::memcpy(nv, &ctx->gpr[14], 18 * sizeof(uint64_t));
    if (mode() == 2)
        for (int r = 14; r < 32; r++)
            ctx->gpr[r] = 0x5A5A5A5A00000000ull | (0xEEEE0000u + (uint32_t)r * 8u);
}

extern "C" void hs_nv_after(ppu_context* ctx, uint64_t* nv, uint32_t ret) {
    const int m = mode();
    if (m == 2) { std::memcpy(&ctx->gpr[14], nv, 18 * sizeof(uint64_t)); return; }
    if (m != 1) return;
    ++s_calls;
    if (std::memcmp(nv, &ctx->gpr[14], 18 * sizeof(uint64_t)) == 0) return;
    for (int i = 0; i < s_nsites; i++) if (s_sites[i] == ret) return;   // reported already
    if (s_nsites < kMaxSites) s_sites[s_nsites++] = ret;
    if (++s_reports > 40) return;
    char b[512]; int n = std::snprintf(b, sizeof b, "[nv-check] call returning to 0x%08X changed", ret);
    for (int r = 14; r < 32; r++)
        if (nv[r - 14] != ctx->gpr[r])
            n += std::snprintf(b + n, sizeof b - n, " r%d %llX->%llX", r,
                               (unsigned long long)nv[r - 14], (unsigned long long)ctx->gpr[r]);
    std::fprintf(stderr, "%s (site %d, %ld calls so far)\n", b, s_nsites, s_calls);
}
