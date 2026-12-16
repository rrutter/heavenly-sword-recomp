// The transform hierarchy walk, guest func_006CEFAC(r3 = hierarchy): prefetch what it is
// about to read.
//
// Once a frame the game walks every transform hierarchy, a tree of linked lists (first
// child at +0x78, next sibling at +0x74), and reads each one's flag word at +0x7C: about
// 1,600 hierarchies in the 2-2 fight, about 100 of them dirty. Before that, in the root
// hierarchy, it goes down the root node's child list (next sibling at +0x18, about 1,750
// nodes) and asks func_006D1508 for each node's flag byte (node +0x28 = index, +0x20 = the
// node's array header, header +0x14 = flag bytes). In the 2-2 fight that is about 1.9% of
// the main thread's samples on the PC and 1.3% on the PS5 (flight 109), and nearly all of
// it sits on four loads: the first read of each hierarchy, the node, the node's array
// header and its flag byte. Each is a list element reached through the one before it, so
// the misses queue up one behind the other. The instructions are few; the thread waits on
// memory.
//
// The lists hardly change from one frame to the next (the guess below is right more than
// 99% of the time), so the previous walk tells where this one is going:
//
// HS_HIER_PF=D (1..16): the walk and the flag checks of the previous frame are kept as two
//   sequences. On entering a hierarchy, the one that came D calls later last frame is
//   prefetched (its header, and its node array if it was dirty); on a flag check, the node
//   that came D checks later (the node, its array header, its flag byte). A dirty
//   hierarchy's own node array is prefetched whole on entry. The misses then overlap
//   instead of queueing.
// Only prefetch instructions are added: the walk, every value it reads and every value it
// writes are the lifted code's own, so the guest state cannot differ. A wrong guess (the
// list changed since the last frame) costs a useless prefetch; the position in the old
// sequence is found again within a few elements. The guest memory read here before the
// lifted body runs is what the body reads anyway (hierarchy +0x7C always, +0x84 when a
// dirty bit is set, node +0x28) plus the count at +0x80, the word between two of those.
// HS_HIER_PF=0 or unset: the lifted walk untouched (the default until flown).
// HS_HIER_NODES=0: no prefetch on the flag checks (func_006D1508 only forwards).
// HS_PF_AB=secs (with HS_REPLAY_PF on, see hs_replay.cpp): on and off in turns, "[pf] on|off".
// HS_HIER_CENSUS=1: one report every 10 s:
//   [hier] distance D: walks W; a walk: hierarchies, all-dirty (nodes), some-dirty (nodes),
//          flag checks; guesses right: hierarchies P%, nodes P%
//
// The wrappers come from scripts/hook_lifted.py --override 0x006CEFAC 0x006D1508
// (hs_override in hs_lua_longjmp.cpp hands the calls here). Only the thread that starts
// the walks (the game's main thread) gets the prefetches; any other caller runs the body.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <xmmintrin.h>
#include "ppu_context.h"

extern "C" uint8_t* vm_base;
extern "C" int hs_pf_off;                   // hs_replay.cpp: 1 in an "off" turn of HS_PF_AB

namespace {
int env_int(const char* name, int dflt) { const char* e = std::getenv(name); return e && *e ? std::atoi(e) : dflt; }
// read at the first call, not at load: the PS5 title sets its defaults (setenv) after static initialisation
int dist() { static const int d = [] { int v = env_int("HS_HIER_PF", 0); return v < 0 ? 0 : v > 16 ? 16 : v; }(); return d; }
int nodes_on() { static const int f = env_int("HS_HIER_NODES", 1); return f; }
int census() { static const int c = env_int("HS_HIER_CENSUS", 0); return c; }
int active() { static const int a = dist() || census(); return a; }

inline uint32_t rd32(uint32_t a) { uint32_t v; std::memcpy(&v, vm_base + a, 4); return __builtin_bswap32(v); }
inline void pf(uint32_t a) { _mm_prefetch((const char*)vm_base + a, _MM_HINT_T0); }
inline void pf_range(uint32_t a, uint32_t bytes) {
    const uint32_t end = a + bytes;
    for (uint32_t p = a & ~63u; p < end; p += 64) pf(p);
}

// One walk as a sequence of elements, and the walk before it.
constexpr uint32_t kCap = 8192;             // elements of one walk kept (the fight has about 1,750)
constexpr uint32_t kResync = 8;             // how far ahead a lost position is looked for
struct Rec { uint32_t key, a, b, pad; };
struct Seq {
    Rec buf[2][kCap];
    uint32_t cur = 0;                        // the buffer this walk writes
    uint32_t n = 0;                          // elements of this walk so far
    uint32_t prev_n = 0;                     // elements of the previous walk
    uint32_t q = 0;                          // the previous walk's element expected next
    void start() { prev_n = n < kCap ? n : kCap; cur ^= 1u; n = 0; q = 0; }
    // Note this walk's element; return the previous walk's record of the element expected
    // d calls from now (null when there is none). *mine = where this element is kept.
    inline const Rec* step(uint32_t key, uint32_t a, uint32_t b, uint32_t d, Rec** mine) {
        const uint32_t i = n;
        n = i + 1;
        Rec* w = buf[cur & 1u];
        if (i < kCap) { w[i].key = key; w[i].a = a; w[i].b = b; *mine = &w[i]; } else *mine = nullptr;
        const Rec* p = buf[(cur ^ 1u) & 1u];
        const uint32_t pn = prev_n <= kCap ? prev_n : kCap;
        uint32_t qq = q;
        if (qq < pn && p[qq].key == key) qq += 1;
        else {
            for (uint32_t k = 1; k <= kResync && qq + k < pn; ++k)
                if (p[qq + k].key == key) { qq += k + 1; break; }     // elements left the list
            // not found: a new element, the expected one is still to come
        }
        q = qq;
        const uint32_t t = qq + d - 1;
        return t < pn ? &p[t] : nullptr;
    }
};
Seq g_hier, g_node;
ppu_context* g_walker = nullptr;            // the thread (by its context) that starts the walks

constexpr uint32_t kMaxNodeBytes = 64 * 64; // at most 64 lines of one node array
constexpr auto R = std::memory_order_relaxed;
constexpr unsigned kRing = 32;              // > the largest distance
uint32_t g_guess_h[kRing], g_guess_n[kRing];
std::atomic<unsigned long long> c_walks, c_hier, c_all, c_all_nodes, c_some, c_some_nodes, c_checks,
    c_gh, c_gh_right, c_gn, c_gn_right;
std::atomic<long long> g_next_ms{0};

void report() {
    using namespace std::chrono;
    const long long now = duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    long long next = g_next_ms.load(R);
    if (now < next) return;
    if (!g_next_ms.compare_exchange_strong(next, now + 10000)) return;
    const unsigned long long w = c_walks.exchange(0), h = c_hier.exchange(0), a = c_all.exchange(0), an = c_all_nodes.exchange(0),
                             s = c_some.exchange(0), sn = c_some_nodes.exchange(0), k = c_checks.exchange(0),
                             gh = c_gh.exchange(0), ghr = c_gh_right.exchange(0), gn = c_gn.exchange(0), gnr = c_gn_right.exchange(0);
    if (!next) return;
    const double d = w ? (double)w : 1.0;
    std::fprintf(stderr, "[hier] distance %d: walks %llu; a walk: hierarchies %.1f, all-dirty %.1f (nodes %.1f), some-dirty %.1f (nodes %.1f), flag checks %.1f; guesses right: hierarchies %.2f%%, nodes %.2f%%\n",
                 dist(), w, h / d, a / d, an / d, s / d, sn / d, k / d, gh ? 100.0 * ghr / gh : 0.0, gn ? 100.0 * gnr / gn : 0.0);
    std::fflush(stderr);
}
}  // namespace

extern "C" void hs_hier_walk(ppu_context* ctx, void (*body)(ppu_context*)) {
    if (!active() || hs_pf_off) { body(ctx); return; }
    const bool root = (uint32_t)ctx->lr != 0x006CEFFCu;      // not the routine calling itself
    if (root) { g_walker = ctx; g_hier.start(); g_node.start(); }
    else if (ctx != g_walker) { body(ctx); return; }
    const uint32_t H = (uint32_t)ctx->gpr[3];
    const uint32_t d = (uint32_t)dist();
    const uint32_t fl = rd32(H + 0x7C);                      // the body's first read
    uint32_t nodes = 0, bytes = 0;
    int32_t n = 0;
    if (fl & 6) {                                            // +0x80 lies between two words the body reads
        nodes = rd32(H + 0x84);
        n = (int32_t)rd32(H + 0x80);
        bytes = n > 0 ? (uint32_t)n * 0x30u : (fl & 2) ? 0x30u : 0u;   // the all-dirty path starts at the root node
        if (bytes > kMaxNodeBytes) bytes = kMaxNodeBytes;
    }
    if (d) {
        if (bytes) pf_range(nodes, bytes);
        Rec* mine;
        const uint32_t pos = g_hier.n;
        const Rec* r = g_hier.step(H, bytes ? nodes : 0, bytes, d, &mine);
        if (r) {
            pf(r->key + 0x70); pf(r->key + 0x80);
            if (r->a) pf_range(r->a, r->b <= kMaxNodeBytes ? r->b : kMaxNodeBytes);
        }
        if (census()) {
            const uint32_t g = g_guess_h[(pos - d) % kRing];
            if (pos >= d && g) { c_gh.fetch_add(1, R); if (g == H) c_gh_right.fetch_add(1, R); }
            g_guess_h[pos % kRing] = r ? r->key : 0;
        }
    }
    if (census()) {
        if (root) c_walks.fetch_add(1, R);
        c_hier.fetch_add(1, R);
        if (fl & 2) { c_all.fetch_add(1, R); c_all_nodes.fetch_add(n > 0 ? (unsigned)n : 0u, R); }
        else if (fl & 4) { c_some.fetch_add(1, R); c_some_nodes.fetch_add(n > 0 ? (unsigned)n : 0u, R); }
        report();
    }
    body(ctx);
}

// func_006D1508(r3 = node): the node's flags. On the indexed path it leaves r11 = the
// node's array header and r9 = the address of the flag byte: kept with the node, so the
// next frame can prefetch both ahead of the check.
extern "C" void hs_hier_flag(ppu_context* ctx, void (*body)(ppu_context*)) {
    if (!active() || hs_pf_off) { body(ctx); return; }
    if (census()) c_checks.fetch_add(1, R);
    const uint32_t d = (uint32_t)dist();
    if (!d || !nodes_on() || ctx != g_walker) { body(ctx); return; }
    const uint32_t t = (uint32_t)ctx->gpr[3];
    const int32_t idx = (int32_t)rd32(t + 0x28);             // the body's first read
    Rec* mine;
    const uint32_t pos = g_node.n;
    const Rec* r = g_node.step(t, 0, 0, d, &mine);
    if (r) {
        pf(r->key + 0x10); pf(r->key + 0x28);
        if (r->a) pf(r->a + 0x14);
        if (r->b) pf(r->b);
    }
    if (census()) {
        const uint32_t g = g_guess_n[(pos - d) % kRing];
        if (pos >= d && g) { c_gn.fetch_add(1, R); if (g == t) c_gn_right.fetch_add(1, R); }
        g_guess_n[pos % kRing] = r ? r->key : 0;
    }
    body(ctx);
    if (idx != -1 && mine) { mine->a = (uint32_t)ctx->gpr[11]; mine->b = (uint32_t)ctx->gpr[9]; }
}
