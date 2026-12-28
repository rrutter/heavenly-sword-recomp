// hs_anim_late.cpp -- main waits later for the soldiers' animation lists (HS_ANIM_LATE=1, off by default).
//
// What the game does (PPU, read from the EBOOT 2026-12-25): once a frame func_006E00C0 fills five lists with the soldiers'
// records (func_0070FCD4, the lists lie on its stack), func_006AD66C submits them and waits for all five at once
// (func_00B47550 a list: the job wait, then func_00B45190 a record clears flag bits), and func_0070FCD4 takes the lists apart
// (func_00B47614: zeroes the two link words of each record). Counted on the PC (HS-halves docs/anim_wait_2026-12-25.md): in
// 5-1 nobody reads what the jobs wrote before the transform walk func_006CEFAC; in the prologue's battle the cloth start
// func_00A21A8C asks for some soldiers' bones first. Nobody but that clean-up writes what the jobs read.
//
// With the switch on the five waits return at once. The heads of the lists are kept here (the jobs know only the records, not
// the heads), the clean-up is left out too, and finish() does all of it, in the game's order and by the game's own code,
// just before func_00A21A8C. The main characters' lists (the same functions, called from the entity update) are not touched.
//
// The guard. While the waits are pending these functions look whether they are asked about a pending soldier, and if so the
// waits are done there and then, and counted: 6D21E0 (world matrix), 6D17E0, 6D26E8, 6D2828, 6D1508, 6D29E0 (pose, matrix,
// marks), 6D1CAC (marks an object and its children stale), 6AEFAC, 6AB8F4 (reads a clip's control), B45DD0 (gives one back), and the heap's free func_00A6686C for a block that
// holds something the jobs use (records, poses, matrices, marks, instances). 6AEFAC is called for every soldier right after the
// lists, but with flag 4 at +0x158 it only moves the clips on, so that does not end the wait. These are the readers the counting runs found (the main characters' in 2-2 included), not every one there
// could be: code that keeps a pointer to a matrix from an earlier frame passes them by.
// Not put off in the first 30 frames with soldiers (after half a second without them): today's order while a level starts.
// Last resorts, all counted: func_006CEFAC (the walk), the end of the update func_004EAE80, func_006E00C0 again, the job
// list's drain func_00CAE13C.
//
// HS_ANIM_LATE_AB=S       on and off in turns of S seconds ("[anim-late-ab] on|off"); a frame belongs to one turn
// HS_ANIM_LATE_STATS=1    only the counters, nothing put off
// WWSJOB_HELPERS_EARLY_ANIM=1 / _AB=S (ps3recomp runtime/spu/wwsjob_native.c): the helper threads may take soldier jobs while the
//                         waits are pending; published here, again after every other job wait of main in between
// HS_ANIM_LATE_CHECK=1    a test: every look goes the full way and the short form (hs_late_quick.h) is compared with it ("[anim-late-check]"); =2 also spoils the
//                         short form's memory now and then, which the comparison must find
// One line a second: "[anim-late] ...". One pair a turn (without turns: on the tens of the clock, where other 10 s turns change): "[late-parts]" job code main ran while it waited, the
// runners' share in jobs during the physics step, main's wait for the soldiers and the stretch from their lists to the cloth, and the guard: looks a
// frame that went the full way (not those the short form of hs_late_quick.h answered) and what one costs (every 64th timed where it happens, an empty pair of readings taken off); "[late-waits]" main's job waits by caller.
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include "win32_compat.h"   // the toolkit's POSIX Win32 shim
#endif
#if defined(_MSC_VER)
#  include <intrin.h>
#else
#  include <x86intrin.h>
#endif
#include "hs_anim_late.h"
#include "hs_late_quick.h"

extern "C" volatile unsigned g_stats_turn;      // spu_workload.c
extern "C" uint8_t* vm_base;
extern "C" void vm_swatch_note(uint32_t ea, uint32_t len);
extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
extern "C" void wwsjob_epoch_next(void);
extern "C" void wwsjob_range_open(uint32_t list_ea, uint32_t first);      // soldier jobs lie from here on ...
extern "C" void wwsjob_range_close(uint32_t end);                         // ... to here
extern "C" void wwsjob_range_off(void);
extern "C" void wwsjob_range_counts(long long out[3]);                    // so far: by workers, by main, by helper threads
extern "C" int  wwsjob_helpers_anim_on(void);
extern "C" int  wwsjob_helpers_early_anim(uint32_t list_ea, uint32_t limit);   // 1 = published
extern "C" void wwsjob_helpers_early_end(void);
extern "C" void wwsjob_in_job(long long out[2]);                          // TSC ticks in jobs so far: workers, helpers
extern "C" long long wwsjob_main_job_ticks(void);
extern "C" void hs_main_group_set(const ppu_context* ctx, uint32_t handle, uint32_t limit);


extern "C" { int hs_late_on = -1; int hs_late_pending = 0; }
extern "C" { uint32_t hs_late_inst[2048], hs_late_ctl[2048], hs_late_mem[1u << 21], hs_late_short = 0; }      // hs_late_quick.h
namespace {
inline uint32_t be32(uint32_t ea) { uint32_t v; std::memcpy(&v, vm_base + ea, 4); return __builtin_bswap32(v); }
inline uint32_t be16(uint32_t ea) { uint16_t v; std::memcpy(&v, vm_base + ea, 2); return __builtin_bswap16(v); }
inline void wr32(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v); std::memcpy(vm_base + ea, &v, 4); vm_swatch_note(ea, 4); }
long long now() { LARGE_INTEGER q; QueryPerformanceCounter(&q); return q.QuadPart; }
long long freq() { static const long long f = [] { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return q.QuadPart; }(); return f; }
int env_int(const char* n) { const char* e = std::getenv(n); return e && *e ? std::atoi(e) : 0; }

// the records' places (func_00B461C4): poses +4 (0x30 a bone), matrices +8 (0x40), marks +0xC (1), commands +0xA0 / +0xA8, bones +0xB8,
// skeleton instance +0xBC, next +0xE4. An object of the scene: parent +0x14, sibling +0x18, child +0x1C, instance +0x20, bone +0x28.
constexpr uint32_t kSubmitLr = HS_PT(0x00B47718u), kStartLr = HS_PT(0x006AD21Cu), kPushLr = HS_PT(0x006AD720u), kLoopLr = HS_PT(0x006AD744u), kSoldierLr = HS_PT(0x0070FF6Cu);

// the pending soldiers' skeleton instances, and the controls of the clips their jobs play: a bit each for the short form (hs_late_quick.h), and the
// list itself, read only where the bit is set; the memory their jobs use, a bit for every 64 bytes
struct Known {
    uint32_t* bit; std::vector<uint32_t> list;
    void clear() { list.clear(); std::memset(bit, 0, sizeof hs_late_inst); }
    bool add(uint32_t k) { if (list.size() > 8192) return false; const uint32_t i = hs_late_h(k); bit[i >> 5] |= 1u << (i & 31); list.push_back(k); return true; }
    bool has(uint32_t k) const { if (!hs_late_bit(bit, hs_late_h(k))) return false; for (uint32_t x : list) if (x == k) return true; return false; }
};
Known g_ctl{ hs_late_ctl, {} }, g_inst{ hs_late_inst, {} };
std::vector<uint32_t> g_memw;                                               // the memory table's words in use
void mem_add(uint32_t a, uint32_t e)                                        // [a, e)
{
    const uint32_t q0 = a >> 6, q1 = (e - 1) >> 6;
    for (uint32_t w = q0 >> 5; w <= q1 >> 5; w++) {
        uint32_t m = 0xFFFFFFFFu; if (w == q0 >> 5) m &= 0xFFFFFFFFu << (q0 & 31); if (w == q1 >> 5) m &= 0xFFFFFFFFu >> (31 - (q1 & 31));
        if (!hs_late_mem[w]) g_memw.push_back(w); hs_late_mem[w] |= m;
    }
}
void mem_clear() { for (uint32_t w : g_memw) hs_late_mem[w] = 0; g_memw.clear(); }
struct Span { uint32_t a, e; }; std::vector<Span> g_span;                // the same to the byte

enum Why { W_CLOTH, W_WALK, W_UPDATE, W_AGAIN, W_DRAIN, W_KICK, W_FREE, W_READ, W_N = W_READ + 10 };
const unsigned kRead[10] = { HS_PT(0x006D21E0u), HS_PT(0x006D17E0u), HS_PT(0x006D26E8u), HS_PT(0x006D2828u), HS_PT(0x006D29E0u), HS_PT(0x006D1CACu), HS_PT(0x006D1508u), HS_PT(0x006AEFACu), HS_PT(0x006AB8F4u), HS_PT(0x00B45DD0u) };

struct {
    ppu_context* ctx = nullptr;
    bool turn = false, collect = false, full = false, defer = false, busy = false, pub_on = false;
    uint32_t cont = 0, head[5] = {}, list = 0, end = 0;
    int at = -1; uint64_t r2w = 0, r2u = 0; hs_late_body wait = nullptr, unlink = nullptr;
    long long t_wait = 0, t_free = 0, t_jw = 0, t_step = 0;
} g;
struct Sum { long long frames, put_off, why[W_N], recs, wait, rest, stretch, step, steps, setup, pub, jobs[3], looks, looks_n; } g_s;
std::atomic<long long> g_other{0};
long long g_jobs0[3], g_t0 = 0; bool g_last = false; int g_lastp = 0;

// what the turn's time went into. Main's thread only; RDTSC, because a clock call is a system call on the PS5
struct Part { long long t0, b0[2], n, t, b[2];
    void begin() { long long b1[2]; wwsjob_in_job(b1); b0[0] = b1[0]; b0[1] = b1[1]; t0 = (long long)__rdtsc(); }
    void end() { if (!t0) return; const long long t1 = (long long)__rdtsc(); long long b1[2]; wwsjob_in_job(b1); n++; t += t1 - t0; b[0] += b1[0] - b0[0]; b[1] += b1[1] - b0[1]; t0 = 0; }
} g_part[3];                                                                // the physics step, the soldiers' wait, their lists to the cloth
struct Wk { uint32_t k[5]; long long n, t, j; } g_wk[48]; int g_wk_n = 0;    // k: which wait, then four callers up
uint32_t g_wk_now[5]; long long g_wk_t0 = 0, g_wk_j0 = 0;
long long g_pt0 = 0, g_pc0 = 0, g_pj0 = 0, g_pf = 0, g_looks = 0, g_look_c = 0, g_look_n = 0, g_look_far = 0, g_pair = -1; uint32_t g_look_i = 0;
void parts_report(long long t, bool on)
{
    const long long c = (long long)__rdtsc(), j = wwsjob_main_job_ticks();
    if (g_pt0 && g_pf && t > g_pt0) {
        const double tick = (double)(c - g_pc0) / ((double)(t - g_pt0) * 1e3 / (double)freq()), f = (double)g_pf, q = 1e3 / (double)freq();       // TSC ticks a ms
        char l[1500]; int k = std::snprintf(l, sizeof l, "[late-parts] turn %s, %.2f s, %lld frames | a frame: job code main ran while waiting %.3f ms", on ? "on" : "off", (double)(t - g_pt0) / (double)freq(), g_pf, (double)(j - g_pj0) * q / f);
        static const char* const name[3] = { "physics step", "wait for the soldiers", "their lists to the cloth" };
        for (int i = 0; i < 3; i++) { const Part& p = g_part[i]; const double w = p.t ? (double)p.t : 1.0;
            k += std::snprintf(l + k, sizeof l - (size_t)k, " | %s %.3f ms, in a job: workers %.2f of 5, helpers %.2f of 2", name[i], (double)p.t / tick / f, (double)p.b[0] / w, (double)p.b[1] / w); }
        const double one = g_look_n ? (double)g_look_c / (double)g_look_n - (double)g_pair : 0.0;
        k += std::snprintf(l + k, sizeof l - (size_t)k, " | guard: %.0f looks, %.1f ns each (%lld timed, %lld left out), %.3f ms\n", (double)g_looks / f, one * 1e6 / tick, g_look_n, g_look_far, one * (double)g_looks / tick / f);
        k = k < 1200 ? k : 1200;
        k += std::snprintf(l + k, sizeof l - (size_t)k, "[late-waits] turn %s, ms a frame (times; job code run in it):", on ? "on" : "off");
        std::fputs(l, stderr); k = 0; l[0] = 0;
        for (int m = 0; m < 9; m++) { int at = -1; for (int i = 0; i < g_wk_n; i++) if (g_wk[i].t && (at < 0 || g_wk[i].t > g_wk[at].t)) at = i;
            if (at < 0) break;
            Wk& w = g_wk[at]; k += std::snprintf(l + k, sizeof l - (size_t)k, " %s %X<%X<%X<%X %.3f (%.1f; %.3f) |", w.k[0] ? "drain" : "wait", w.k[1], w.k[2], w.k[3], w.k[4], (double)w.t / tick / f, (double)w.n / f, (double)w.j * q / f);
            w.t = 0; }
        std::fprintf(stderr, "%s callers %d\n", l, g_wk_n);
    }
    g_wk_n = 0; for (Part& p : g_part) { const long long t0 = p.t0, a = p.b0[0], b = p.b0[1]; p = Part(); p.t0 = t0; p.b0[0] = a; p.b0[1] = b; }
    g_pt0 = t; g_pc0 = c; g_pj0 = j; g_pf = g_looks = g_look_c = g_look_n = g_look_far = 0;
}
// one look of the guard in 64 is timed
struct Look { long long t; Look() : t((++g_look_i & 63u) ? 0 : (long long)__rdtsc()) { g_looks++; } ~Look() { if (t) { const long long d = (long long)__rdtsc() - t; if (d < 20000) { g_look_c += d; g_look_n++; } else g_look_far++; } } };

void report(long long t)
{
    const double s = (double)(t - g_t0) / (double)freq(), ms = 1e3 / (double)freq(); const Sum& a = g_s; const double f = a.frames ? (double)a.frames : 1.0;
    long long j[3]; wwsjob_range_counts(j);
    long long rd = 0; for (int i = 0; i < 10; i++) rd += a.why[W_READ + i];
    if (a.frames) {
        std::fprintf(stderr, "[anim-late] %.2f s (%s, helpers early %s): %lld frames with soldiers (%.0f each), put off in %lld; waited for before the cloth %lld, asked for early %lld",
                     s, g_last ? "on" : "off", g_last && g_lastp ? "on" : "off", a.frames, (double)a.recs / f, a.put_off, a.why[W_CLOTH], rd);
        if (rd) { std::fprintf(stderr, " ("); for (int i = 0; i < 10; i++) if (a.why[W_READ + i]) std::fprintf(stderr, " %X %lld", kRead[i], a.why[W_READ + i]); std::fprintf(stderr, " )"); }
        std::fprintf(stderr, ", block freed %lld, walk %lld, update end %lld, lists again %lld, drain %lld; other threads asked %lld | a frame: main waits for the soldiers %.3f ms, for other jobs before the cloth %.3f, "
                     "from the soldiers' lists to the cloth %.3f; soldier jobs by workers %.1f, main %.1f, helpers %.1f; Havok's step %.3f ms, %.2f steps; allowed to helpers %.2f times; bookkeeping %.3f ms; guard looked %.1f times, %.1f of them the full way, %.1f of these from native main\n",
                     a.why[W_FREE], a.why[W_WALK], a.why[W_UPDATE], a.why[W_AGAIN] + a.why[W_KICK], a.why[W_DRAIN], g_other.exchange(0), (double)a.wait * ms / f, (double)a.rest * ms / f, (double)a.stretch * ms / f,
                     (double)(j[0] - g_jobs0[0]) / f, (double)(j[1] - g_jobs0[1]) / f, (double)(j[2] - g_jobs0[2]) / f, (double)a.step * ms / f, (double)a.steps / f, (double)a.pub / f, (double)a.setup * ms / f, ((double)a.looks + (double)hs_late_short) / f, (double)a.looks / f, (double)a.looks_n / f);
    }
    std::memcpy(g_jobs0, j, sizeof j); g_s = Sum(); hs_late_short = 0; g_t0 = t;
}
// a frame begins: which turn, and the line of the second that is over
void turn_look(long long t)
{
    static const int on = env_int("HS_ANIM_LATE"), ab = env_int("HS_ANIM_LATE_AB");
    const bool v = ab > 0 ? !((t / freq() / ab) & 1) : on > 0; const int p = wwsjob_helpers_anim_on();
    static bool first = true;
    if (g_pair < 0) { g_pair = 1 << 20; for (int i = 0; i < 2000; i++) { const long long a = (long long)__rdtsc(), d = (long long)__rdtsc() - a; if (d < g_pair) g_pair = d; } }
    // the drawing stage's states (RSX_STAGE_STATES) turn on their own clock: with them in use, one report a turn of theirs
    static unsigned st_turn; const unsigned tn = g_stats_turn; const bool closed = tn && tn != st_turn;
    if (closed) std::fprintf(stderr, "[late-parts] turn %u closed\n", st_turn);
    if (first || (ab > 0 ? v != g_last : tn ? closed : t / freq() / 10 != g_pt0 / freq() / 10)) parts_report(t, g_last);
    st_turn = tn;
    g_pf++;
    if (!g_t0) g_t0 = t;
    if (first || v != g_last || p != g_lastp || t - g_t0 >= freq()) report(t);
    if (ab > 0 && (first || v != g_last)) { wwsjob_epoch_next(); std::fprintf(stderr, "[anim-late-ab] %s\n", v ? "on" : "off"); }
    first = false; g_last = g.turn = v; g_lastp = p;
}
void drain(ppu_context* ctx) { while (PPU_TRAMP(ctx)) { void (*f)(void*) = PPU_TRAMP(ctx); PPU_TRAMP(ctx) = 0; f((void*)ctx); } }

// guest code run from here: its own frame below the live one, every register as it was afterwards
struct Regs {
    ppu_context* c; ppu_context s; uint32_t sp;
    explicit Regs(ppu_context* ctx) : c(ctx) {
        std::memcpy((void*)&s, (const void*)ctx, sizeof s);
        const uint32_t was = (uint32_t)ctx->gpr[1]; sp = (was - 0x300u) & ~15u;
        wr32(sp, 0); wr32(sp + 4, was); c->gpr[1] = sp;
    }
    ~Regs() {
        std::memcpy(c->gpr, s.gpr, sizeof s.gpr); std::memcpy(c->fpr, s.fpr, sizeof s.fpr); std::memcpy((void*)c->vr, (const void*)s.vr, sizeof s.vr);
        c->cr = s.cr; c->lr = s.lr; c->ctr = s.ctr; c->xer = s.xer; c->fpscr = s.fpscr; c->vscr = s.vscr; c->vrsave = s.vrsave; c->cia = s.cia;
        c->reserve_valid = 0; c->reserve_addr = 0;
    }
};
void finish(ppu_context* ctx, int why)
{
    if (!hs_late_pending || ctx != g.ctx || g.busy) return;
    g.busy = true; hs_late_pending = 0;
    const long long t0 = now();
    if (g.t_free) { g_s.stretch += t0 - g.t_free; g.t_free = 0; g_part[2].end(); }
    g_part[1].begin();
    {
        Regs keep(ctx);
        const uint32_t at = keep.sp + 0x100;
        uint32_t handle = 0, top = 0;                                       // main may run any soldier job in all five waits (HS_MAIN_JOBS_GROUP)
        for (int i = 0; i < 5; i++) {
            wr32(at + 12 * i, g.head[i]); wr32(at + 12 * i + 4, 0); wr32(at + 12 * i + 8, 1);
            uint32_t h, x; if (g.head[i] && hs_animsplit_last(g.head[i], &h, &x)) { if (!handle) handle = h; if (h == handle && x > top) top = x; }
        }
        for (int i = 0; i < 5; i++) if (g.head[i]) {
            if (handle) hs_main_group_set(ctx, handle, top);
            ctx->gpr[2] = g.r2w; ctx->gpr[3] = at + 12 * i; ctx->lr = kSoldierLr;
            hs_animsplit_wait_game(ctx, g.wait); drain(ctx);
        }
        hs_main_group_set(nullptr, 0, 0);
        if (g.unlink) for (int i = 4; i >= 0; i--) {
            ctx->gpr[2] = g.r2u; ctx->gpr[3] = at + 12 * i; ctx->lr = kSoldierLr;
            hs_animsplit_unlink_game(ctx, g.unlink); drain(ctx);
        }
    }
    if (g.pub_on) { wwsjob_helpers_early_end(); g.pub_on = false; }
    wwsjob_range_off();
    g_part[1].end();
    g_s.why[why]++; g_s.wait += now() - t0;
    g.busy = false;
}
void publish() { if (wwsjob_helpers_anim_on() && wwsjob_helpers_early_anim(g.list, g.end)) { g.pub_on = true; g_s.pub++; } }

// is this wait or submit the soldiers'? The frames on the guest stack say who called.
bool soldier_submit(const ppu_context* ctx)
{
    if ((uint32_t)ctx->lr != kSubmitLr) return false;
    const uint32_t a = (uint32_t)ctx->gpr[1];                               // func_00B4764C's frame (0xB0), then func_006AD19C's (0x90), func_006AD66C's (0x80)
    return be32(a + 0xC4) == kStartLr && be32(a + 0xB0 + 0xA4) == kPushLr && be32(a + 0x140 + 0x94) == kSoldierLr;
}
bool bone(uint32_t o) { return o && be32(o + 0x28) != 0xFFFFFFFFu && g_inst.has(be32(o + 0x20)); }      // a bone of a pending soldier
bool stale(uint32_t o)
{
    const uint32_t i = be32(o + 0x28);
    return i == 0xFFFFFFFFu ? be32(be32(o + 0x10) + 0x70) & 1u : vm_base[be32(be32(o + 0x20) + 0x14) + i] & 1u;
}
// the check: looks by function, those of them the short form answers, answered wrongly (g_ck[2]), frames (g_ck[3]); g_own: the pending soldiers' own bones asked about on purpose, caught by the full look, missed by the short form
long long g_long[2];                      // frees compared with every range: by the first form's 4 KB pages (counted in the check mode only), now
int g_check = 0; long long g_ck[4], g_by[11], g_ckq[11], g_ckn = 0, g_own[3];
bool asks(const ppu_context* ctx, unsigned fn)
{
    const uint32_t a = (uint32_t)ctx->gpr[3], b = (uint32_t)ctx->gpr[4];
    switch (fn) {
    case HS_PT(0x006D21E0u):                                                          // a stale object is worked out from all its parents, up to the root
        if (bone(a)) return true;
        if (stale(a)) { for (uint32_t o = be32(a + 0x14), n = 0; o; o = be32(o + 0x14)) if (bone(o) || ++n > 4096) return true; }
        return false;
    case HS_PT(0x006D17E0u): case HS_PT(0x006D26E8u): return bone(b);
    case HS_PT(0x006D2828u): case HS_PT(0x006D1508u): return bone(a);
    case HS_PT(0x006D29E0u): return true;                                             // goes down through children by itself
    case HS_PT(0x006D1CACu):
        if (bone(a)) return true;
        for (uint32_t o = be32(a + 0x1C), n = 0; o; o = be32(o + 0x18)) if (bone(o) || ++n > 65536) return true;
        return false;
    case HS_PT(0x006AEFACu): {                                                       // a controller's step, called for every soldier right after the lists
        const uint32_t in = be32(a + 0xA8);
        if (!g_inst.has(in) || !vm_base[a + 0x169] || (be32(a + 0x158) & 4u)) return false;     // (4, every soldier's: it only moves its clips on)
        return be32(a + 0xA4) != 0 || bone(be32(in + 0x84));                    // else it works on the first object's bone and on the list at +0xA4
    }
    case HS_PT(0x006AB8F4u): return g_ctl.has(be32(a + 0x40));
    case HS_PT(0x00B45DD0u): return g_ctl.has(a);                                    // a clip's control is given back: a job may still read it, and the clean-up clears a word in it
    case HS_PT(0x00A6686Cu): {                                                       // the game's free(heap, block): the block's length stands before it
        if (b < 0x10000u) return false;
        const uint32_t end = b - 8 + (be32(b - 4) & ~3u); const bool hit = end - b > 0x100000u || (end != b && hs_late_memhit(b, end));
        if (g_check && end - b <= 0x100000u) { bool page = false; for (uint32_t w = b >> 12 << 1; !page && w <= ((end - 1) >> 12 << 1) + 1; w++) page = hs_late_mem[w] != 0; g_long[0] += page; }
        g_long[1] += hit;
        if (hit) for (const Span& x : g_span) if (x.a < end && b < x.e) {
            static int said = 0;
            if (said < 4) { said++; std::fprintf(stderr, "[anim-late] a block of the pending soldiers is freed: %08X, %u bytes, theirs from %08X, by %08X\n", b, end - b, x.a, (unsigned)ctx->lr); }
            return true;
        }
        return false;
    }
    }
    return true;
}
}  // namespace

extern "C" void hs_late_kick(ppu_context* ctx)
{
    if (hs_late_on < 0) {
        hs_late_on = env_int("HS_ANIM_LATE") > 0 || env_int("HS_ANIM_LATE_AB") > 0 || env_int("HS_ANIM_LATE_STATS") > 0;
        if (hs_late_on && !hs_late_points) { hs_late_on = 0; std::fprintf(stderr, "[anim-late] REFUSED: a place it needs was not found or is not the same in this edition (%s); main waits as always\n", hs_guard_points_note); }
        if (hs_late_on) std::fprintf(stderr, "[anim-late] main's wait for the soldiers' animation, just before the cloth start: %s; helper threads meanwhile: %s\n",
                                     env_int("HS_ANIM_LATE_AB") > 0 ? "on and off in turns" : env_int("HS_ANIM_LATE") > 0 ? "ON" : "off, counters only", wwsjob_helpers_anim_on() ? "allowed" : "not (now)");
    }
    if (!hs_late_on || !soldier_submit(ctx) || (g.ctx && g.ctx != ctx)) return;
    g.ctx = ctx;
    if (hs_late_pending) finish(ctx, W_KICK);
    const long long t0 = now();
    if (!g.collect) {                                                       // the frame's first list
        g.collect = true; g.full = false; g_inst.clear(); g_ctl.clear(); mem_clear(); g_span.clear();
        turn_look(t0);
        // a level's first soldiers: today's order for 30 frames. Loading threads are at work then, and the battle's opening began a frame late more often
        // a gap well over half a second and over four times the one before it is a new level; a slow machine's long frames are not
        static const int first = [] { const char* e = getenv("HS_ANIM_LATE_WARM"); return e && *e ? atoi(e) : 30; }();
        static long long last = 0, gap = 0; static int warm = 0;
        const long long d = t0 - last;
        if (!last || (d > freq() / 2 && d > 4 * gap)) warm = 0;
        gap = d; last = t0;
        if (warm < first) { warm++; g.turn = false; }
        g_s.frames++;
        const uint32_t obj = (uint32_t)(ctx->gpr[4] ? 0 : ctx->gpr[5]), list = obj ? be32(obj + 4) : 0;
        if (list) wwsjob_range_open(list, be16(list + 0x10)); else wwsjob_range_off();
    }
    uint32_t n = 0;
    for (uint32_t r = (uint32_t)ctx->gpr[3]; r; r = be32(r + 0xE4)) {       // before HS_ANIM_SPLIT cuts the chain
        if (++n > 4096) { g.full = true; break; }
        if (!g.turn) continue;
        const uint32_t bones = be32(r + 0xB8), p = be32(r + 4), m = be32(r + 8), k = be32(r + 0xC);
        bool ok = g_inst.add(be32(r + 0xBC)) && bones < 1024;
        auto range = [&](uint32_t a, uint32_t len) { g_span.push_back({ a, a + len }); if (len && a + len > a) mem_add(a, a + len); };
        if (ok) { range(r - 0x180, 0x180 + 0x480); range(p, bones * 0x30 + 1); range(m, bones * 0x40 + 1); range(k, bones + 1); range(be32(r + 0xBC), 0x90);
            const uint32_t c = be32(r + 0xA0), l = be32(r + 0xA8);             // the commands, 12 bytes each; type 0 plays a clip: its control is at +8
            if (c > 256) ok = false;
            for (uint32_t i = 0; ok && i < c; i++) if (!vm_base[l + 12 * i]) { const uint32_t k = be32(l + 12 * i + 8); if (k) ok = g_ctl.add(k); }
        }
        if (!ok) g.full = true;
    }
    g_s.recs += n; g_s.setup += now() - t0;
}
static void check_own(ppu_context* ctx);
extern "C" int hs_late_wait(ppu_context* ctx, hs_late_body body)
{
    g.at = -1;
    if (hs_late_on <= 0 || g.busy || ctx != g.ctx || (uint32_t)ctx->lr != kLoopLr) return 0;
    const uint32_t a = (uint32_t)ctx->gpr[1], r3 = (uint32_t)ctx->gpr[3];
    if (be32(a + 0x94) != kSoldierLr) return 0;
    const uint32_t cont = a + 0x80 + 0xB0;                                  // func_0070FCD4's lists
    if (r3 < cont || r3 >= cont + 12 * 10) return 0;
    const int i = (int)((r3 - cont) / 12) % 5;
    g.at = i;
    if (i == 0) {
        g.t_wait = now(); g_part[1].begin();
        g.cont = cont; g.list = 0; g.end = 0;
        uint32_t handle = 0; bool one = true;
        for (int k = 0; k < 5; k++) {
            g.head[k] = be32(r3 + 12 * k); uint32_t h, x;
            if (!g.head[k] || !hs_animsplit_last(g.head[k], &h, &x)) { if (g.head[k]) one = false; continue; }
            if (!handle) handle = h;
            if (h != handle) one = false; else if (x > g.end) g.end = x;
        }
        if (handle) { g.list = be32(handle + 4); wwsjob_range_close(g.end); }
        // only as read: the first five lists, never swapped to the second five, every job in one job list
        g.defer = g.turn && g.collect && !g.full && one && handle && r3 == cont && !be32(cont + 0x80) && !be32(cont + 0x88);
        g.collect = false; g.unlink = nullptr;
    }
    if (!g.defer) return 0;
    wr32(r3 + 8, be32(r3 + 8) & ~1u);                                       // as the wait leaves the list's word
    g.r2w = ctx->gpr[2]; g.wait = body;
    if (i == 4) {
        static const int check = env_int("HS_ANIM_LATE_CHECK"); g_check = check;
        hs_late_pending = check ? 3 : 1; g_s.put_off++; g_ck[3]++; if (check) check_own(ctx); g_part[1].t0 = 0;
        publish();
        g.t_free = now(); g_s.wait += g.t_free - g.t_wait; g_part[2].begin();
    }
    return 1;
}
extern "C" void hs_late_waited(ppu_context* ctx)
{
    (void)ctx;
    if (hs_late_on <= 0 || g.at != 4 || g.busy) return;
    g.at = -1; wwsjob_range_off(); g_part[1].end();
    g.t_free = now(); g_s.wait += g.t_free - g.t_wait; g_part[2].begin();
}
extern "C" int hs_late_unlink(ppu_context* ctx, hs_late_body body)
{
    if (!hs_late_pending || g.busy || ctx != g.ctx) return 0;
    const uint32_t r3 = (uint32_t)ctx->gpr[3];
    if (r3 < g.cont || r3 >= g.cont + 12 * 5) return 0;
    const uint32_t i = (r3 - g.cont) / 12, h = be32(r3);
    if (!h || h != g.head[i]) return 0;
    wr32(r3 + 4, 0); wr32(r3, 0);
    g.r2u = ctx->gpr[2]; g.unlink = body;
    return 1;
}
static void check_look(const ppu_context* ctx, unsigned fn)
{
    int k = 10; for (int i = 0; i < 10; i++) if (kRead[i] == fn) k = i;
    g_by[k]++;
    if (hs_late_free(fn, (uint32_t)ctx->gpr[3], (uint32_t)ctx->gpr[4])) { g_ckq[k]++; if (asks(ctx, fn)) g_ck[2]++; }
    if (++g_ckn % 1000000 == 0) {
        long long q = 0; for (long long x : g_ckq) q += x;
        std::fprintf(stderr, "[anim-late-check] looks %lld in %lld frames put off so far, answered by the short form %lld, MISMATCHES %lld; the pending soldiers' own bones asked about on purpose %lld, caught by the full look %lld, MISSED BY THE SHORT FORM %lld; frees compared with all %zu ranges: by 4 KB pages %lld, by 64 bytes %lld | by function, short of all:",
                     g_ckn, g_ck[3], q, g_ck[2], g_own[0], g_own[1], g_own[2], g_span.size(), g_long[0], g_long[1]);
        for (int i = 0; i < 11; i++) if (g_by[i]) std::fprintf(stderr, " %X %lld of %lld", i < 10 ? kRead[i] : HS_PT(0x00A6686Cu), g_ckq[i], g_by[i]);
        std::fprintf(stderr, "\n");
    }
}
// every pending soldier's first bone, clips and memory, asked about as each function would: both forms must say yes. HS_ANIM_LATE_CHECK=2 clears some bits first: it must say so
static void check_own(ppu_context* ctx)
{
    static const unsigned f[] = { HS_PT(0x006D21E0u), HS_PT(0x006D17E0u), HS_PT(0x006D26E8u), HS_PT(0x006D2828u), HS_PT(0x006D1508u), HS_PT(0x006D1CACu) };
    const uint64_t r3 = ctx->gpr[3], r4 = ctx->gpr[4]; static long long n = 0;
    for (uint32_t in : g_inst.list) {
        const uint32_t o = be32(in + 0x84), h = hs_late_h(in); if (!o || be32(o + 0x20) != in) continue;
        const uint32_t was = hs_late_inst[h >> 5]; const bool spoil = g_check == 2 && ++n % 97 == 0;
        for (unsigned fn : f) {
            ctx->gpr[3] = ctx->gpr[4] = o; g_own[0]++; const bool full = asks(ctx, fn); g_own[1] += full;
            if (spoil) hs_late_inst[h >> 5] = 0;
            if (full && hs_late_free(fn, o, o)) g_own[2]++;
            hs_late_inst[h >> 5] = was;
        }
    }
    ctx->gpr[3] = r3; ctx->gpr[4] = r4;
    for (uint32_t c : g_ctl.list) { g_own[0]++; g_own[1]++; if (hs_late_free(HS_PT(0x00B45DD0u), c, 0)) g_own[2]++; }
    for (const Span& x : g_span) for (uint32_t q = x.a; q < x.e; q += 16) { g_own[0]++; g_own[1]++; if (!hs_late_memhit(q, q + 16)) g_own[2]++; }
}
extern "C" void hs_late_guard_n(ppu_context* ctx, unsigned fn, unsigned long long r1, unsigned long long r3, unsigned long long r4);
// HS_ANIM_LATE_PLANT=-n, a test: at every n-th full look main really asks for a bone (or a clip's control) of a soldier still being worked on, by the way every
// guard point goes: the short form first, then the full look. All must end the wait. In turn: six functions and the clip controls, the soldiers one after the other
static void plant_own(ppu_context* ctx)
{
    static const unsigned f[] = { HS_PT(0x006D21E0u), HS_PT(0x006D17E0u), HS_PT(0x006D26E8u), HS_PT(0x006D2828u), HS_PT(0x006D1508u), HS_PT(0x006D1CACu), HS_PT(0x00B45DD0u) };
    static long long n = 0, by_short = 0, open = 0; static uint32_t k = 0; const unsigned fn = f[k++ % 7u]; uint32_t o = 0;
    if (fn == HS_PT(0x00B45DD0u)) { if (!g_ctl.list.empty()) o = g_ctl.list[k % g_ctl.list.size()]; }
    else for (size_t i = 0; i < g_inst.list.size() && !o; i++) { const uint32_t in = g_inst.list[(k + i) % g_inst.list.size()], q = be32(in + 0x84); if (q && be32(q + 0x20) == in && be32(q + 0x28) != 0xFFFFFFFFu) o = q; }
    if (!o) return;
    n++;
    if (hs_late_quick(fn, o, o)) by_short++; else hs_late_guard_n(ctx, fn, ctx->gpr[1], o, o);
    open += hs_late_pending != 0;
    if (n % 200 == 0) std::fprintf(stderr, "[anim-late] PLANTED reads of pending soldiers %lld, let through by the short form %lld, wait still open after it %lld\n", n, by_short, open);
}
extern "C" void hs_late_guard(ppu_context* ctx, unsigned fn)
{
    if (g.busy) return;
    if (ctx != g.ctx) { if (fn != HS_PT(0x00A6686Cu) && asks(ctx, fn)) g_other++; return; }      // (another thread never waited for these jobs)
    g_s.looks++;
    static const int plant = env_int("HS_ANIM_LATE_PLANT");                    // test: every n-th look counts as an early read, wherever main is just then
    static long long seen; const bool turn = plant && ++seen % std::abs(plant) == 0, planted = plant > 0 && turn;
    static bool in_plant = false; if (turn && plant < 0 && !in_plant && hs_late_pending) { in_plant = true; plant_own(ctx); in_plant = false; if (!hs_late_pending) return; }
    if (g_check) check_look(ctx, fn);
    if (!planted && !asks(ctx, fn)) return;
    int w = W_FREE; for (int i = 0; i < 10; i++) if (kRead[i] == fn) w = W_READ + i;
    finish(ctx, w);
}
extern "C" void hs_late_place(ppu_context* ctx, unsigned fn)
{
    if (ctx != g.ctx) return;
    if (hs_late_pending) finish(ctx, fn == HS_PT(0x00A21A8Cu) ? W_CLOTH : fn == HS_PT(0x006CEFACu) ? W_WALK : fn == HS_PT(0x006E00C0u) ? W_AGAIN : W_UPDATE);
    else if (g.t_free) { g_s.stretch += now() - g.t_free; g.t_free = 0; g_part[2].end(); }
}
// the same from native main (scripts/native/late_points_pn.py): its stack pointer and arguments are not in the context yet
struct NativeArgs {
    ppu_context* c; uint64_t r1, r3, r4;
    NativeArgs(ppu_context* ctx, uint64_t a, uint64_t b, uint64_t d) : c(ctx), r1(ctx->gpr[1]), r3(ctx->gpr[3]), r4(ctx->gpr[4]) { c->gpr[1] = a; c->gpr[3] = b; c->gpr[4] = d; }
    ~NativeArgs() { c->gpr[1] = r1; c->gpr[3] = r3; c->gpr[4] = r4; }
};
extern "C" void hs_late_guard_n(ppu_context* ctx, unsigned fn, unsigned long long r1, unsigned long long r3, unsigned long long r4)
{
    if (ctx != g.ctx || g.busy) { NativeArgs k(ctx, r1, r3, r4); hs_late_guard(ctx, fn); return; }
    Look timed; NativeArgs k(ctx, r1, r3, r4); g_s.looks_n++; hs_late_guard(ctx, fn);
}
extern "C" void hs_late_place_n(ppu_context* ctx, unsigned fn, unsigned long long r1) { NativeArgs k(ctx, r1, ctx->gpr[3], ctx->gpr[4]); hs_late_place(ctx, fn); }
extern "C" void hs_late_drain(ppu_context* ctx) { if (hs_late_pending) finish(ctx, W_DRAIN); }
extern "C" void hs_late_jobwait(ppu_context* ctx, int after)
{
    if (ctx != g.ctx || g.busy || !g.t_free) return;
    if (!after) { g.t_jw = now(); return; }
    if (g.t_jw) { g_s.rest += now() - g.t_jw; g.t_jw = 0; }
    if (hs_late_pending) publish();                                         // a real wait took the permission's place and ended it
}
extern "C" void hs_late_step(int after)
{
    if (!after) { g.t_step = now(); g_part[0].begin(); return; }
    g_part[0].end();
    if (g.t_step) { g_s.step += now() - g.t_step; g_s.steps++; g.t_step = 0; }
}
// every job wait of main (0 func_00CAE0E8, 1 the drain func_00CAE13C), from before its first look to its return, by who asked
extern "C" void hs_late_wk(ppu_context* ctx, int which, int after)
{
    if (ctx != g.ctx) return;
    if (!after) {
        g_wk_now[0] = (uint32_t)which; g_wk_now[1] = (uint32_t)ctx->lr;
        uint32_t sp = (uint32_t)ctx->gpr[1];
        for (int i = 2; i < 5; i++) {                                       // the caller's frame keeps its return address in the frame above
            const uint32_t up = sp >= 0x10000u && sp < 0xE0000000u && !(sp & 7u) ? be32(sp + 4) : 0;
            if (up <= sp || up - sp > 0x100000u) { for (; i < 5; i++) g_wk_now[i] = 0; break; }
            g_wk_now[i] = be32(up + 0x14); sp = up;
        }
        g_wk_j0 = wwsjob_main_job_ticks(); g_wk_t0 = (long long)__rdtsc();
        return;
    }
    if (!g_wk_t0) return;
    const long long d = (long long)__rdtsc() - g_wk_t0; g_wk_t0 = 0;
    int i = 0; for (; i < g_wk_n; i++) if (!std::memcmp(g_wk[i].k, g_wk_now, sizeof g_wk_now)) break;
    if (i == g_wk_n) { if (g_wk_n == 48) i = 47; else { g_wk_n++; g_wk[i] = Wk(); std::memcpy(g_wk[i].k, g_wk_now, sizeof g_wk_now); } }
    g_wk[i].n++; g_wk[i].t += d; g_wk[i].j += wwsjob_main_job_ticks() - g_wk_j0;
}
