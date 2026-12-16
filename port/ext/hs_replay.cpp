// Replay prefetch points for the game's list walks.
//
// Several main-thread routines walk a linked list (or an array of pointers) once a frame
// and do little per element; their time is the cache miss on each element, one queued
// behind the other, because the address of an element is only known when the one before
// it has arrived. The PS5 profile of flight 109 shows it as functions whose samples sit on
// two or three load instructions (run/scratch/ps5waits.py, ps5hot.py). The lists barely
// change from one frame to the next, so the order of the previous frame's walk says where
// this frame's walk is going.
//
// scripts/replay_points.py puts three kinds of calls into the lifted routines (hs_replay.h):
//   hs_rs(ctx, 0)                the frame starts (func_004EAE80, the game's update, once a
//                                frame): every site starts over, so a site's sequence is
//                                all its steps of one frame
//   hs_rp(ctx, site, key)        the walk is at element `key` (an address): it is noted, and
//                                the element that came D steps later in the previous frame
//                                is prefetched, with the addresses noted for it then
//   hs_rn(ctx, site, slot, a)    an address read out of the current element (the object a
//                                list node points to, ...), kept with it for the next frame
// They read registers and issue prefetch instructions. Nothing the lifted code reads or
// writes changes, so the guest state cannot differ; a wrong guess costs a useless prefetch.
// When the list has changed, the position in the old walk is looked for a few elements
// ahead; a new element simply has no prediction. When whole blocks of a walk change places
// (two characters' subtrees visited in the other order), the element is looked up in an
// index of the old walk (a small table: hash of the address -> position, checked against
// the old walk itself) and the walk goes on from there.
//
// HS_REPLAY_PF=D (1..16)  on, D elements ahead. 0 or unset: off (every point returns at its
//                         first compare).
// HS_REPLAY_SITES=mask    bit s set = site s on (default 0x03FFFFFE: sites 1..25; 0xFFFFFFFE adds 26..31, picked
//                         from the 5-1 profile of flight 180 and not flown yet). Sites 11..25 were
//                         picked from the Dawn Siege profile and flown in on/off turns in
//                         flight 171 (PS5 log 193: +0.6 FPS in the siege, on ahead in 13 of 16
//                         turn pairs); 0x7FE = sites 1..10 alone, the state before.
// HS_REPLAY_CAP=n         elements of one frame kept per site (default 32768, up to 65536).
// HS_REPLAY_CENSUS=1      one report every 10 s:
//   [replay] site S (name): frames W, steps a frame N, guesses right P%, prefetched within
//   the 32 steps before P% (of every eighth step: was this element among the last 32 guesses)
// HS_REPLAY_CENSUS=2      the light report (nothing is counted per step): steps a frame only.
// HS_PF_AB=secs           an A/B in one session: these points and the hierarchy prefetcher
//                         (hs_hier.cpp) on and off in turns of <secs> seconds, with a line
//                         "[pf] on" / "[pf] off" at each switch, so a flight's FPS splits by
//                         state (run/scratch/pfab.py). Both states run the same lifted code.
// HS_PF_AB_SITES=mask     with HS_PF_AB: only these sites take turns; the other sites and
//                         the hierarchy prefetcher stay on (to fly new sites against the
//                         kept ones).
//
// HS_REPLAY_LIGHT=1       (12-13, flight 180's 5-1 profile: hs_rp_resync is 1.5% of main and every step stores into
//                         a 128 KB position index per site, a random cache line each) the sites run without the
//                         position index: its table shrinks to two slots, so a step's store stays on one hot line
//                         and a lost position is looked for in the next 8 elements only. Prefetch bookkeeping
//                         only, like everything here: a walk whose blocks change places guesses less for a while.
// HS_REPLAY_LIGHT_AB=secs with it: light and full index in turns, "[replay-light] on" / "[replay-light] off".
//
// HS_REPLAY_DUMP=file     (test tool, PC) with HS_REPLAY_DUMP_SITE=mask and HS_REPLAY_DUMP_AT=frame:
//                         the keys of those sites for four frames in a row, one file a site and
//                         frame (<file>.<site>.<frame>.txt, one key a line with its noted addresses).
//
// The sites are the table in hs_replay.h, kept in step with scripts/replay_points.py.
// Only the thread that ticks the frame (the game's main thread) gets the prefetches.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "ppu_context.h"
#include "hs_replay.h"

hs_rsite hs_rsites[kHsReplaySites];
extern "C" { int hs_pf_off = 0; }           // 1 in an "off" turn of HS_PF_AB (hs_hier.cpp reads it)

namespace {
int env_int(const char* name, int dflt) { const char* e = std::getenv(name); return e && *e ? (int)std::strtol(e, nullptr, 0) : dflt; }

constexpr uint32_t kCapDefault = 32768;     // elements of one frame kept, per site (the largest walk seen has 18,000)
constexpr uint32_t kIdxBits = 16;           // slots of the position index (positions are 16-bit, so the cap is 65536)
constexpr uint32_t kMaskDefault = 0x03FFFFFEu;   // sites 1..25 (1..10 flown since flight 115; 11..25 kept after flight 171); 26..31 are from the 5-1 profile, not flown yet
uint32_t env_u32(const char* name, uint32_t dflt) { const char* e = std::getenv(name); return e && *e ? (uint32_t)std::strtoul(e, nullptr, 0) : dflt; }
constexpr uint32_t kResync = 8;             // how far ahead a lost position is looked for

int g_state = 0;                            // 0 = not read yet, 1 = on, 2 = off
int g_census = 0;
int g_ab = 0;                               // HS_PF_AB seconds
uint32_t g_ab_mask = 0xFFFFFFFFu;           // HS_PF_AB_SITES
bool g_ab_all = true;                       // no HS_PF_AB_SITES: the hierarchy prefetcher takes turns too
int g_ab_last = -1;
int g_light = 0, g_light_ab = 0, g_light_last = -1;   // HS_REPLAY_LIGHT, HS_REPLAY_LIGHT_AB
ppu_context* g_owner = nullptr;             // the thread that ticked first
long long g_next_ms = 0;

long long now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

// Read at the first tick, not at load: the PS5 title sets its defaults (setenv) after
// static initialisation.
const char* g_dump = nullptr; unsigned g_dump_site = 0; unsigned long long g_dump_at = 0, g_dump_frame = 0;

bool start(ppu_context* ctx) {
    int d = env_int("HS_REPLAY_PF", 0);
    if (d <= 0) return false;
    if (d > 16) d = 16;
    const uint32_t mask = env_u32("HS_REPLAY_SITES", kMaskDefault);
    uint32_t kCap = env_u32("HS_REPLAY_CAP", kCapDefault);
    if (kCap < 64) kCap = 64;
    if (kCap > 65536) kCap = 65536;
    g_census = env_int("HS_REPLAY_CENSUS", 0);
    g_ab = env_int("HS_PF_AB", 0);
    { const char* e = std::getenv("HS_PF_AB_SITES"); g_ab_all = !(e && *e); g_ab_mask = env_u32("HS_PF_AB_SITES", 0xFFFFFFFFu); }
    g_light = env_int("HS_REPLAY_LIGHT", 0) > 0 ? 1 : 0;
    g_light_ab = g_light ? env_int("HS_REPLAY_LIGHT_AB", 0) : 0;
    g_owner = ctx;
    g_dump = std::getenv("HS_REPLAY_DUMP");
    if (g_dump && !*g_dump) g_dump = nullptr;
    g_dump_site = env_u32("HS_REPLAY_DUMP_SITE", 0);
    g_dump_at = env_u32("HS_REPLAY_DUMP_AT", 3000);
    for (unsigned s = 1; s < kHsReplaySites; ++s) {
        const hs_rcfg& c = hs_rcfgs[s];
        if (!c.name || !c.name[0] || !((mask >> s) & 1u)) continue;
        hs_rsite& t = hs_rsites[s];
        const size_t stride = 1u + c.nextra;
        uint32_t* mem = (uint32_t*)std::calloc(2 * (size_t)kCap * stride + stride, sizeof(uint32_t));
        if (!mem) continue;
        t.cur = mem;
        t.prev = mem + (size_t)kCap * stride;
        t.spare = mem + 2 * (size_t)kCap * stride;
        t.mine = t.spare;
        t.cap = kCap;
        uint16_t* idx = (uint16_t*)std::calloc(2u << kIdxBits, sizeof(uint16_t));
        if (!idx) { std::free(mem); continue; }
        t.idx_cur = idx;
        t.idx_prev = idx + (1u << kIdxBits);
        t.idx_shift = g_light ? 31u : 32 - kIdxBits;
        t.d = c.dist ? c.dist : (uint32_t)d;
        t.census = g_census == 1 ? 1u : 0u;     // 2 = the light report: steps a frame only, nothing per step
        t.owner = ctx;                      // last: the points test only this
    }
    return true;
}

void dump(const hs_rsite& t, unsigned s) {
    const unsigned long long f = g_dump_frame;
    if (f < g_dump_at || f >= g_dump_at + 4) return;
    char name[512];
    std::snprintf(name, sizeof name, "%s.%u.%llu.txt", g_dump, s, f);
    std::FILE* o = std::fopen(name, "w");
    if (!o) return;
    const uint32_t stride = 1u + hs_rcfgs[s].nextra;
    for (uint32_t i = 0; i < t.prev_n; ++i) {
        for (uint32_t k = 0; k < stride; ++k) std::fprintf(o, k ? " %08X" : "%08X", t.cur[(size_t)i * stride + k]);
        std::fputc('\n', o);
    }
    std::fclose(o);
}

void report() {
    const long long now = now_ms();
    if (now < g_next_ms) return;
    const bool first = g_next_ms == 0;
    g_next_ms = now + 10000;
    for (unsigned s = 1; s < kHsReplaySites; ++s) {
        hs_rsite& t = hs_rsites[s];
        if (!first && t.c_frames && t.c_steps)
            std::fprintf(stderr, "[replay] site %u (%s): frames %llu, steps a frame %.1f, guesses right %.2f%%, prefetched within the 32 steps before %.2f%%\n",
                         s, hs_rcfgs[s].name, t.c_frames, (double)t.c_steps / (double)t.c_frames,
                         t.c_guess ? 100.0 * (double)t.c_right / (double)t.c_guess : 0.0,
                         t.c_cover_n ? 100.0 * (double)t.c_cover / (double)t.c_cover_n : 0.0);
        else if (!first && t.c_frames && t.c_light)
            std::fprintf(stderr, "[replay] site %u (%s): frames %llu, steps a frame %.1f\n", s, hs_rcfgs[s].name, t.c_frames, (double)t.c_light / (double)t.c_frames);
        t.c_frames = t.c_steps = t.c_guess = t.c_right = t.c_cover = t.c_cover_n = t.c_light = 0;
    }
    std::fflush(stderr);
}
}  // namespace

// The frame tick. `site` is 0 (the only start there is: every site starts over).
extern "C" void hs_rs(ppu_context* ctx, unsigned site) {
    (void)site;
    if (g_state != 1) {
        if (g_state == 2) return;
        g_state = start(ctx) ? 1 : 2;
        if (g_state == 2) return;
    }
    if (ctx != g_owner) return;             // the frame is ticked by another thread: not ours
    if (g_ab > 0) {
        const int w = (int)((now_ms() / 1000 / g_ab) & 1);      // turn 0 on, turn 1 off
        if (w != g_ab_last) {
            g_ab_last = w;
            if (g_ab_all) hs_pf_off = w;
            for (unsigned s = 1; s < kHsReplaySites; ++s)
                if (hs_rsites[s].cap && ((g_ab_mask >> s) & 1u)) hs_rsites[s].owner = w ? nullptr : g_owner;
            std::fprintf(stderr, "[pf] %s\n", w ? "off" : "on");
            std::fflush(stderr);
        }
    }
    if (g_light_ab > 0) {
        const int w = (int)((now_ms() / 1000 / g_light_ab) & 1);    // turn 0 light, turn 1 the full index
        if (w != g_light_last) {
            g_light_last = w;
            for (unsigned s = 1; s < kHsReplaySites; ++s)
                if (hs_rsites[s].cap) hs_rsites[s].idx_shift = w ? 32 - kIdxBits : 31u;
            std::fprintf(stderr, "[replay-light] %s\n", w ? "off" : "on");
            std::fflush(stderr);
        }
    } else if (g_light && g_light_last < 0) {
        g_light_last = 0;
        std::fprintf(stderr, "[replay-light] on (no position index)\n");
    }
    bool mine = false;
    g_dump_frame += 1;
    for (unsigned s = 1; s < kHsReplaySites; ++s) {
        hs_rsite& t = hs_rsites[s];
        if (t.owner != ctx) continue;       // off
        mine = true;
        t.prev_n = t.n < t.cap ? t.n : t.cap;
        if (g_census) { t.c_frames += 1; t.c_light += t.n; }
        if (g_dump && ((g_dump_site >> s) & 1u)) dump(t, s);
        uint32_t* was = t.cur;
        t.cur = const_cast<uint32_t*>(t.prev);
        t.prev = was;
        uint16_t* iwas = t.idx_cur;
        t.idx_cur = const_cast<uint16_t*>(t.idx_prev);
        t.idx_prev = iwas;
        t.n = 0;
        t.q = 0;
        t.alt = 0xFFFFFFFFu;
        t.mine = t.spare;
    }
    if (mine && g_census) report();
}

uint32_t hs_rp_resync(hs_rsite& t, uint32_t key, uint32_t stride) {
    const uint32_t* p = t.prev;
    const uint32_t pn = t.prev_n, q = t.q;
    // the element before this one was out of place too, and this one followed it in the old
    // walk: a block of the walk has moved, go on from there
    const uint32_t alt = t.alt;
    t.alt = 0xFFFFFFFFu;
    if (alt < pn && p[(size_t)alt * stride] == key) return alt + 1;
    for (uint32_t k = 1; k <= kResync && q + k < pn; ++k)
        if (p[(size_t)(q + k) * stride] == key) return q + k + 1;       // elements left the list
    // not near: note where the old walk went on behind this element (a single element that
    // changed places is not followed; a second one in a row is, above)
    const uint32_t at = t.idx_prev[(key * 0x9E3779B1u) >> t.idx_shift];
    if (at < pn && p[(size_t)at * stride] == key) t.alt = at + 1;
    return q;                               // a new or moved element: the expected one is still to come
}

void hs_rp_census(hs_rsite& t, uint32_t i, uint32_t key, uint32_t guess) {
    t.c_steps += 1;
    const uint32_t g = t.guess[(i - t.d) & 31u];
    if (i >= t.d && g) { t.c_guess += 1; if (g == key) t.c_right += 1; }
    if (!(i & 7u)) { t.c_cover_n += 1; for (unsigned k = 0; k < 32; ++k) if (t.guess[k] == key) { t.c_cover += 1; break; } }
    t.guess[i & 31u] = guess;
}
