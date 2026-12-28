// hs_late_trace.cpp -- test tool for HS_ANIM_LATE: two runs with the same fixed frame time, compared frame by frame.
// Only a test build calls it (scripts/anim_late_points.py --trace); Windows only. Same file format and switches as the order test of
// 2026-12-24, read by HS-halves scripts/halves_trace_cmp.py:
//   HS_HALVES_DT=<timer ticks a frame>   the frame clock func_00A401D8 moves on by this much, whatever the time is (2660000 = 1/30 s)
//   HS_HALVES_TRACE=<file>               at the end of every update half: the three random generators, and for every animation record
//                                        its place and a hash of all its bone matrices, poses and marks
//   HS_HALVES_SEED=<n>                   the generators are held at n until HS_HALVES_MIN (800) records are there
//   HS_HALVES_SEED_ALL=1, HS_LATE_DUMP=<folder>: see below. Two runs of the prologue are comparable only when the line "battle frame 0: camera" is the same
#ifdef _WIN32
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#define NOMINMAX
#include <windows.h>
#include "ppu_context.h"
extern "C" uint8_t* vm_base;
extern "C" uint64_t ppu_timebase_now(void);
namespace {
constexpr uint32_t REC_END = 0x28000000u;
inline uint32_t rd(uint32_t ea) { uint32_t v; memcpy(&v, vm_base + ea, 4); return __builtin_bswap32(v); }
bool g_init; unsigned long long g_dt; FILE* g_trace; uint32_t g_clock; long long g_tn; size_t g_min = 800; std::vector<uint32_t> g_recs;
void init()
{
    if (g_init) return;
    g_init = true;
    const char* e = getenv("HS_HALVES_DT"); g_dt = e ? strtoull(e, 0, 0) : 0;
    e = getenv("HS_HALVES_MIN"); if (e && atoi(e) > 0) g_min = (size_t)atoi(e);
    e = getenv("HS_HALVES_TRACE"); if (e && *e) g_trace = fopen(e, "wb");
    if (g_dt || g_trace) fprintf(stderr, "[late-trace] fixed frame time %llu ticks, trace %s\n", g_dt, g_trace ? "on" : "off");
}
void scan()
{
    g_recs.clear();
    for (uint32_t ea = 0x13400000u; ea < REC_END; ) {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery(vm_base + ea, &mi, sizeof mi)) break;
        const uint64_t e = (uint64_t)((uint8_t*)mi.BaseAddress + mi.RegionSize - vm_base); const uint32_t end = e < REC_END ? (uint32_t)e : REC_END;
        if (mi.State == MEM_COMMIT && !(mi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
            uint32_t key; const uint8_t k[4] = { 0x55, 0x98, 0x01, 0x00 }; memcpy(&key, k, 4);        // the job descriptor inside each record, at +100
            for (uint32_t a = ea; a < end; a += 16) { uint32_t v; memcpy(&v, vm_base + a + 0xC, 4); if (v == key && rd(a + 0x14) == 0x10065600u) g_recs.push_back(a - 0x100); }
        }
        ea = end;
    }
}
uint64_t mix(uint64_t h, const uint8_t* p, uint32_t n) { for (uint32_t i = 0; i + 8 <= n; i += 8) { uint64_t v; memcpy(&v, p + i, 8); h = (h ^ v) * 0x100000001B3ull; h ^= h >> 29; } return h; }
}  // namespace
// The holds HS_HALVES_DEC, HS_HALVES_SERIAL, HS_HALVES_JOBDELAY and HS_HALVES_ARMYSYNC=1 live in the toolkit's job runner and are no part of it:
// apply scripts/test_hold/sdk.patch there and build with HS_TEST_HOLD defined.
#ifdef HS_TEST_HOLD
extern "C" volatile unsigned g_tdec_frame; extern "C" volatile long long g_tdec_n[2]; extern "C" void wwsjob_test_army_done(void);
#else
static unsigned g_tdec_frame; static long long g_tdec_n[2]; static void wwsjob_test_army_done(void) {}
#endif
extern "C" unsigned long long hs_late_trace_tb(unsigned clock)
{
    init(); g_clock = clock; g_tdec_frame = g_tdec_frame + 1; if (g_tdec_frame % 600 == 0 && g_tdec_n[0]) fprintf(stderr, "[late-trace] SPU clock read by jobs: workers %lld, main and helpers %lld\n", g_tdec_n[0], g_tdec_n[1]);
    if (!g_dt) return ppu_timebase_now();
    return ((unsigned long long)rd(clock + 0x10) << 32 | rd(clock + 0x14)) + g_dt;
}
// HS_HALVES_ARMYSYNC=1: main waits for the army's jobs right after it pushed them; =<us>: it only pauses that long
extern "C" void hs_late_trace_army(void)
{
    static const int v = [] { const char* e = getenv("HS_HALVES_ARMYSYNC"); return e ? atoi(e) : 0; }();
    if (v == 1) wwsjob_test_army_done();
    else if (v > 1) { LARGE_INTEGER f, t, u; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t); do QueryPerformanceCounter(&u); while ((u.QuadPart - t.QuadPart) * 1000000 < (long long)v * f.QuadPart); }
}
// HS_LATE_DUMP=<folder>, HS_LATE_DUMP_FR=<first>:<last>: the guest's memory at the end of those battle frames (counted from 0 as in the trace), kept in RAM and written 20 frames later
struct Snap { long long fr; std::vector<uint32_t> at; std::vector<uint8_t> b; };
static std::vector<Snap> g_snap;
static void dump_(long long fr)
{
    static const char* dir = getenv("HS_LATE_DUMP"); static int lo = -1, hi = 0, st = 1;
    if (!dir) return;
    if (lo < 0) { const char* e = getenv("HS_LATE_DUMP_FR"); lo = e ? atoi(e) : 42; const char* c = e ? strchr(e, ':') : nullptr; hi = c ? atoi(c + 1) : 43; const char* c2 = c ? strchr(c + 1, ':') : nullptr; st = c2 ? atoi(c2 + 1) : 1; g_snap.resize((hi - lo) / st + 1); for (auto& x : g_snap) { x.b.assign(140u << 20, 1); x.at.reserve(4096); } }
    if (fr == hi + 20) for (auto& x : g_snap) {
        char n[600]; snprintf(n, sizeof n, "%s\\m%lld.bin", dir, x.fr); FILE* f = fopen(n, "wb"); if (!f) continue;
        for (size_t i = 0; i < x.at.size(); i++) { const uint32_t h[2] = { x.at[i], 0x10000 }; fwrite(h, 1, 8, f); fwrite(x.b.data() + (i << 16), 1, 0x10000, f); }
        fclose(f); fprintf(stderr, "[late-dump] frame %lld: %zu MB\n", x.fr, x.at.size() >> 4);
    }
    if (fr < lo || fr > hi || (fr - lo) % st) return;
    Snap& x = g_snap[(fr - lo) / st]; x.fr = fr;
    for (uint8_t* q = vm_base + 0x10000; q < vm_base + 0x40000000ull;) {
        MEMORY_BASIC_INFORMATION m; if (!VirtualQuery(q, &m, sizeof m)) break;
        uint8_t* e = (uint8_t*)m.BaseAddress + m.RegionSize; const DWORD pr = m.Protect & 0xFF;
        if (m.State == MEM_COMMIT && !(m.Protect & PAGE_GUARD) && pr != PAGE_NOACCESS) for (; q < e; q += 0x10000) {
            const uint64_t* w = (const uint64_t*)q; bool any = false; const size_t len = e - q < 0x10000 ? e - q : 0x10000; for (size_t i = 0; i < len / 8 && !any; i++) any = w[i] != 0;
            if (!any || ((x.at.size() + 1) << 16) > x.b.size()) continue;
            uint8_t* d = x.b.data() + (x.at.size() << 16); memcpy(d, q, len); if (len < 0x10000) memset(d + len, 0, 0x10000 - len); x.at.push_back((uint32_t)(q - vm_base));
        }
        q = e;
    }
}
extern "C" void hs_late_trace_frame(void)
{
    init();
    if (!g_trace) return;
    static int held = -1; static uint32_t seed;
    if (held < 0) { const char* e = getenv("HS_HALVES_SEED"); held = e != 0; seed = e ? (uint32_t)strtoul(e, 0, 0) : 0; }
    if (g_tn++ % 300 == 0 || held) scan();
    if (held && g_recs.size() >= g_min) { held = 0; fprintf(stderr, "[late-trace] the seed runs free from frame %lld, %zu records\n", g_tn, g_recs.size()); }
    { static long long bf = -1; if (g_recs.size() >= g_min) dump_(++bf); if (bf >= 0 && bf < 3) fprintf(stderr, "[late-trace] battle frame %lld: camera %08X %08X %08X %08X\n", bf, rd(0x103C9A8C), rd(0x103C9A90), rd(0x103CADE8), rd(0x103CADEC)); }
    // HS_HALVES_SEED_ALL=1: from the battle on the generators start every frame at a number made from the frame's (a draw by another thread is then forgotten at the frame's end)
    static const bool all = getenv("HS_HALVES_SEED_ALL") != nullptr; static uint32_t bn = 0;
    if (all && g_recs.size() >= g_min) { held = 0; const uint32_t v = (++bn * 0x9E3779B1u) ^ 0x5888E978u; for (int i = 0; i < 12; i++) vm_base[0x10237D50 + i] = (uint8_t)(v >> (24 - 8 * (i & 3))); }
    if (held) for (int i = 0; i < 12; i++) vm_base[0x10237D50 + i] = (uint8_t)(seed >> (24 - 8 * (i & 3)));
    { const uint32_t sd[12] = { 0x44454553u, (uint32_t)g_tn, rd(0x10237D50), rd(0x10237D54), rd(0x10237D58), (uint32_t)held }; fwrite(sd, 4, 12, g_trace); }
    const uint32_t c = g_clock, hd[9] = { 0x43525449u, (uint32_t)g_tn, (uint32_t)g_recs.size(), rd(0x10237D50), c ? rd(c + 0x18) : 0, c ? rd(c + 0x20) : 0, c ? rd(c + 0x24) : 0, c ? rd(c + 0x28) : 0, 0 };
    fwrite(hd, 4, 9, g_trace);
    for (const uint32_t r : g_recs) {
        const uint32_t m = rd(r + 8), p = rd(r + 4), k = rd(r + 0xC), n = rd(r + 0xB8); uint32_t o[4] = { 0, rd(r - 0x180 + 0x50), rd(r - 0x180 + 0x54), rd(r - 0x180 + 0x58) };
        auto in = [](uint32_t a) { return a >= 0x13400000u && a < REC_END - 0x10000u; };
        if (in(m) && in(p) && in(k) && n && n < 256) {
            const uint64_t h = mix(mix(mix(0xCBF29CE484222325ull, vm_base + m, n * 64), vm_base + p, n * 48), vm_base + k, n);
            o[0] = (uint32_t)(h ^ h >> 32) | 1u;
        }
        fwrite(o, 4, 4, g_trace);
    }
}
#endif
