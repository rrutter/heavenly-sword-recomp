// hs_animsplit.cpp -- the soldiers' animation lists, cut into more and shorter jobs (HS_ANIM_SPLIT).
//
// What the game does (PPU, read from the EBOOT 2026-12-12): the animation manager keeps lists of
// animator records, linked through rec+0xE4 (next). func_00B4764C(list, 1, ...) prepares
// every record and then submits ONE job for the whole list, func_00B45E04(first record, ...): the job's
// descriptor is built in the record itself (rec+0x100), its parameter is the record's address, and its
// handle goes to rec+0x160 / +0x164. The SPU job (module 42D88E02) works one record, takes the next
// record from the record's link word, and goes on until the link is zero. func_00B47550(list) waits
// for the first record's handle and then finishes every record of the list on the PPU;
// func_00B47614(list) takes the list apart.
//
// On the PS5 a list of about a hundred soldiers is one job of about 6 ms, the main thread waits for
// it (4.7 ms a frame at Dawn Siege) and other workers have nothing to do meanwhile.
//
// HS_ANIM_SPLIT=N (0 / unset: the game's one job a list, untouched): a list of more than N records is
// handed out as several jobs of about N records each, by the game's own means:
//   - at func_00B45E04, called from func_00B4764C: the links after each piece's last record are set
//     to zero, and the game's own func_00B45E04 runs once for each piece's first record;
//   - at func_00B47550 (and func_00B47614, should it ever come first): every piece's job is waited
//     for with the game's own wait (func_00CAE0E8), then the links are put back, and so are the
//     bytes func_00B45E04 wrote into the later pieces' first records (rec+0x100..0x17F) wherever
//     nothing else wrote them since. Then the game's function runs as always.
// Every record is worked by the same job code with the same inputs; only which job and which worker
// does it changes. Proof on the PC: WWSJOB_SPLITCHK=1 (ps3recomp runtime/spu/wwsjob_native.c) runs
// each list whole and in pieces on a sandbox and compares every write.
//   HS_ANIM_SPLIT_MAXP=P   at most P pieces a list (default 16, most 64). A list of 112 needs 19 pieces for N=6.
//   HS_ANIM_SPLIT_AB=S     cutting and not cutting in turns of S seconds ("[anim-split-ab] on|off"); the job tables
//                          and wait counters start over at each change
//   HS_ANIM_SPLIT_B=M      with _AB: the off turns cut into pieces of M instead of not cutting
// The game's push never asks whether the job list is full, so this file does: the list object holds the list's
// capacity (+8, func_00CAEE84; 0 = not known, then nothing is held back), and a list is cut into fewer pieces, or not at all, when that would leave
// less than kRoomLeft commands for the rest of the frame.
// One report every 10 s: [anim-split] ...
//
// The wrappers come from scripts/hook_lifted.py --override 0x00B45E04 0x00B47550 0x00B47614
// (hs_override in hs_lua_longjmp.cpp hands the calls here).
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>
#include "ppu_context.h"
#include "hs_anim_late.h"

extern "C" uint8_t* vm_base;
extern "C" void vm_swatch_note(uint32_t ea, uint32_t len);       // software write watch: told of every store made here
void func_00CAE0E8(ppu_context* ctx);                             // the game's job wait (r3 = handle word, r4 = index); lifted code, C++ linkage
extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
extern "C" int hs_ft_on(void);                                   // HS_FRAME_TRACE (hs_hooks.cpp)
extern "C" void hs_ft_anim_push(ppu_context* ctx, uint32_t rec, uint32_t owner, int after);
extern "C" void wwsjob_epoch_next(void);                         // ps3recomp runtime/spu/wwsjob_native.c
extern "C" void hs_main_group_set(const ppu_context* ctx, uint32_t handle, uint32_t limit);   // hs_hooks.cpp: the job wait's side

namespace {
constexpr uint32_t kLink = 0xE4, kDesc = 0x100, kHandle = 0x160, kKeep = 0x80;   // rec+0x100..0x17F
constexpr uint32_t kKickLr = 0x00B47718u;     // func_00B4764C's call of func_00B45E04 returns here
constexpr int kMaxP = 64, kMaxRec = 4096, kSlots = 32;
constexpr uint32_t kRoomLeft = 256;

int env_int(const char* name, int dflt) { const char* e = std::getenv(name); return e && *e ? std::atoi(e) : dflt; }
// read at the first call, not at load: the PS5 title sets its defaults (setenv) after static initialisation
int chunk() { static const int v = [] { int n = env_int("HS_ANIM_SPLIT", 0); if (n < 0) n = 0;
                  if (n) std::fprintf(stderr, "[anim-split] animation lists of more than %d records are handed out as several jobs\n", n); return n; }(); return v; }
int maxp() { static const int v = [] { int p = env_int("HS_ANIM_SPLIT_MAXP", 16); return p < 2 ? 2 : p > kMaxP ? kMaxP : p; }(); return v; }
int ab_secs() { static const int v = env_int("HS_ANIM_SPLIT_AB", 0); return v; }
int chunk_b() { static const int v = [] { int n = env_int("HS_ANIM_SPLIT_B", 0); if (n < 0) n = 0;
                  if (n && ab_secs() > 0) std::fprintf(stderr, "[anim-split] turns of %d s: on = %d records a piece, off = %d\n", ab_secs(), chunk(), n); return n; }(); return v; }

long long now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
std::atomic<int> g_ab_last{-1};
bool turn_on() {
    const int ab = ab_secs();
    if (ab <= 0) return true;
    const int w = (int)((now_ms() / 1000 / ab) & 1);                    // window 0 on, 1 off
    if (g_ab_last.exchange(w) != w) { wwsjob_epoch_next(); std::fprintf(stderr, "[anim-split-ab] %s\n", w ? "off" : "on"); }
    return !w;
}

uint32_t be32(uint32_t ea) { uint32_t v; std::memcpy(&v, vm_base + ea, 4); return __builtin_bswap32(v); }
uint16_t be16(uint32_t ea) { uint16_t v; std::memcpy(&v, vm_base + ea, 2); return __builtin_bswap16(v); }
void wr32(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v); std::memcpy(vm_base + ea, &v, 4); vm_swatch_note(ea, 4); }

struct Split {
    uint32_t head = 0;                   // 0: free
    int np = 0;
    uint32_t n = 0;
    uint32_t first[kMaxP], last[kMaxP];  // piece j: its first and last record
    uint16_t h16[kMaxP]; uint32_t h32[kMaxP];              // the handle func_00B45E04 left in first[j]
    uint8_t pre[kMaxP][kKeep], post[kMaxP][kKeep];         // first[j]+0x100..0x17F before / after its func_00B45E04 (j >= 1)
};
Split g_split[kSlots];
std::mutex g_mu;                         // kick and wait come from the game's main thread; the lock is for the table only

std::atomic<unsigned long long> g_cut, g_cut_recs, g_cut_pieces, g_whole, g_other_caller, g_at_wait, g_at_unlink, g_at_kick,
                                g_link_changed, g_handle_changed, g_bytes_left, g_no_slot, g_too_long, g_wait_us, g_room_less;
std::atomic<uint32_t> g_cap{0}, g_pushed_max{0};   // the job list: its capacity, the most commands it held as a list was cut
std::atomic<long long> g_next_ms{0};
std::atomic<unsigned long long> g_hist[7];      // records a list: 1 | 2-7 | 8-15 | 16-31 | 32-63 | 64-127 | 128+

void report() {
    const long long t = now_ms();
    long long next = g_next_ms.load();
    if (t < next || !g_next_ms.compare_exchange_strong(next, t + 10000) || !next) return;
    std::fprintf(stderr, "[anim-split] lists cut %llu (%llu records, %llu jobs), left whole %llu, other callers %llu; put back at the wait %llu, "
                 "at an unlink %llu, at a new kick %llu; waiting for the later pieces %.1f ms in all; links found changed %llu, "
                 "handles found changed %llu, record bytes left as the job wrote them %llu; no table slot %llu, chain too long %llu\n",
                 g_cut.load(), g_cut_recs.load(), g_cut_pieces.load(), g_whole.load(), g_other_caller.load(), g_at_wait.load(),
                 g_at_unlink.load(), g_at_kick.load(), (double)g_wait_us.load() / 1000.0, g_link_changed.load(),
                 g_handle_changed.load(), g_bytes_left.load(), g_no_slot.load(), g_too_long.load());
    std::fprintf(stderr, "[anim-split] records a list 1|2-7|8-15|16-31|32-63|64-127|128+: %llu %llu %llu %llu %llu %llu %llu\n",
                 g_hist[0].load(), g_hist[1].load(), g_hist[2].load(), g_hist[3].load(), g_hist[4].load(), g_hist[5].load(), g_hist[6].load());
    std::fprintf(stderr, "[anim-split] job list room: capacity %u commands, most pushed after a cut %u; lists cut less for want of room %llu\n",
                 g_cap.load(), g_pushed_max.load(), g_room_less.load());
}

// HS_ANIM_SHAPE=1 (a counter, off by default; reads only): how alike are the soldiers of one list? Asked before writing a
// version of the job that works several soldiers at once in vector lanes. A record's commands are 12-byte entries at
// [rec+0xA8], count [rec+0xA0]: byte 0 = operation (0 = play a clip), bytes 1..3 = slots, word 1 = a float (time or weight),
// word 2 = the clip player's address (operation 0; its +0x64 names the clip's keys). For each list:
//   steps  = the operations and slots of every command, in order
//   clips  = steps + the clip of every operation 0
//   exact  = clips + the float of every command
// and how many records find 1, 3 or 7 others with the same one: in their own piece of the cut list (neighbours, the order
// of today), and anywhere in the list (as if the list were sorted first). "same word" lists the record words 0x00..0xFF that
// equal the neighbour's in at least 99% of the pairs, which names the skeleton pointers.
struct Shape {
    std::mutex mu; unsigned long long lists = 0, recs = 0, cmds = 0, plays = 0, pairs = 0, same_word[64] = {}, ops[32] = {}, ncmd[17] = {};
    unsigned long long in_piece[3][3] = {}, in_list[3][3] = {}, kinds[3] = {}; long long next = 0;
} g_shape;
bool shape_on() { static const bool v = env_int("HS_ANIM_SHAPE", 0) > 0; return v; }
uint64_t mix(uint64_t h, uint64_t v) { h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2); return h * 0xFF51AFD7ED558CCDull; }
void shape_count(const uint32_t* recs, uint32_t n, uint32_t piece) {
    static std::vector<uint64_t> sig[3];
    std::lock_guard<std::mutex> lk(g_shape.mu);
    Shape& g = g_shape;
    for (auto& v : sig) v.assign(n, 0);
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t r = recs[i], c = be32(r + 0xA0), a = be32(r + 0xA8);
        uint64_t st = mix(1, c), cl = 2, ex = 3;
        g.ncmd[c < 16 ? c : 16]++;
        for (uint32_t k = 0; k < c && k < 256; k++) {
            const uint32_t e = a + 12 * k, w0 = be32(e), op = w0 >> 24;
            st = mix(st, w0); ex = mix(ex, be32(e + 4));
            g.ops[op < 31 ? op : 31]++; g.cmds++;
            if (op == 0) { const uint32_t o = be32(e + 8); cl = mix(cl, o ? be32(o + 0x64) : 0); g.plays++; }
        }
        sig[0][i] = st; sig[1][i] = mix(st, cl); sig[2][i] = mix(sig[1][i], ex);
        if (i) { g.pairs++; for (int w = 0; w < 64; w++) g.same_word[w] += be32(r + 4 * w) == be32(recs[i - 1] + 4 * w); }
    }
    g.lists++; g.recs += n;
    static const uint32_t lanes[3] = { 2, 4, 8 };
    for (int s = 0; s < 3; s++) {
        std::vector<uint64_t> v = sig[s];
        for (uint32_t at = 0; at < n; at += piece) {                       // full groups inside one piece, any order in it
            std::vector<uint64_t> q(v.begin() + at, v.begin() + (at + piece < n ? at + piece : n));
            std::sort(q.begin(), q.end());
            for (size_t i = 0; i < q.size();) { size_t j = i; while (j < q.size() && q[j] == q[i]) j++;
                for (int l = 0; l < 3; l++) g.in_piece[s][l] += (j - i) / lanes[l] * lanes[l]; i = j; }
        }
        std::sort(v.begin(), v.end());
        for (size_t i = 0; i < v.size();) { size_t j = i; while (j < v.size() && v[j] == v[i]) j++;
            for (int l = 0; l < 3; l++) g.in_list[s][l] += (j - i) / lanes[l] * lanes[l]; i = j; g.kinds[s]++; }
    }
    const long long t = now_ms();
    if (t < g.next) return;
    g.next = t + 10000;
    static const char* name[3] = { "steps", "clips", "exact" };
    const double R = g.recs ? (double)g.recs : 1.0;
    std::fprintf(stderr, "[anim-shape] lists %llu, soldiers %llu (%.1f a list), commands %.2f a soldier, clips played %.2f a soldier\n",
                 g.lists, g.recs, R / (double)g.lists, (double)g.cmds / R, (double)g.plays / R);
    for (int s = 0; s < 3; s++)
        std::fprintf(stderr, "[anim-shape] same %s: %.1f kinds a list; soldiers in full groups of 2 / 4 / 8 inside a piece of %u: %.1f / %.1f / %.1f %%, "
                     "anywhere in the list: %.1f / %.1f / %.1f %%\n", name[s], (double)g.kinds[s] / (double)g.lists, piece,
                     100.0 * g.in_piece[s][0] / R, 100.0 * g.in_piece[s][1] / R, 100.0 * g.in_piece[s][2] / R,
                     100.0 * g.in_list[s][0] / R, 100.0 * g.in_list[s][1] / R, 100.0 * g.in_list[s][2] / R);
    std::fprintf(stderr, "[anim-shape] commands a soldier 0..15|16+:"); for (auto v : g.ncmd) std::fprintf(stderr, " %llu", v);
    std::fprintf(stderr, "\n[anim-shape] by operation 0..30|31+:"); for (auto v : g.ops) std::fprintf(stderr, " %llu", v);
    std::fprintf(stderr, "\n[anim-shape] same word as the neighbour (99%% or more):");
    for (int w = 0; w < 64; w++) if (g.pairs && g.same_word[w] * 100 >= g.pairs * 99) std::fprintf(stderr, " +%02X", 4 * w);
    std::fprintf(stderr, "\n");
}

void drain(ppu_context* ctx) {
    while (PPU_TRAMP(ctx)) { void (*f)(void*) = PPU_TRAMP(ctx); PPU_TRAMP(ctx) = 0; f((void*)ctx); }
}

Split* find(uint32_t head) {
    for (auto& s : g_split) if (s.head == head) return &s;
    return nullptr;
}

// Wait for every later piece and put the list back as the game left it. `ctx` is at the entry of
// func_00B47550 / func_00B47614 / func_00B45E04; its registers are the same afterwards.
// toc_wait: the TOC of func_00CAE0E8, worked out by the caller.
void finish(ppu_context* ctx, Split& s, uint64_t toc_wait) {
    const uint64_t r2 = ctx->gpr[2], r3 = ctx->gpr[3], r4 = ctx->gpr[4], r5 = ctx->gpr[5], r6 = ctx->gpr[6], r7 = ctx->gpr[7], lr = ctx->lr;
    const uint32_t cr = ctx->cr;
    const auto t0 = std::chrono::steady_clock::now();
    // the last piece first: its wait covers every job before it, so a waiting thread that helps
    // (HS_MAIN_JOBS) may take any piece still in the queue; the other waits then return at once
    for (int j = s.np - 1; j >= 1; j--) {
        const uint32_t f = s.first[j];
        if (be16(f + kHandle) != s.h16[j] || be32(f + kHandle + 4) != s.h32[j]) g_handle_changed++;
        ctx->gpr[2] = toc_wait;
        ctx->gpr[3] = s.h32[j];
        ctx->gpr[4] = s.h16[j];
        ctx->lr = lr;
        func_00CAE0E8(ctx);
        drain(ctx);
    }
    g_wait_us += (unsigned long long)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
    for (int j = 1; j < s.np; j++) {
        const uint32_t f = s.first[j], l = s.last[j - 1];
        if (be32(l + kLink) == 0) wr32(l + kLink, f); else g_link_changed++;
        // the bytes func_00B45E04 wrote into this record: back to what they were, unless something wrote them since
        uint8_t* m = vm_base + f + kDesc;
        unsigned left = 0;
        for (uint32_t i = 0; i < kKeep; i++) { if (m[i] == s.post[j][i]) m[i] = s.pre[j][i]; else left++; }
        vm_swatch_note(f + kDesc, kKeep);
        g_bytes_left += left;
    }
    ctx->gpr[2] = r2; ctx->gpr[3] = r3; ctx->gpr[4] = r4; ctx->gpr[5] = r5; ctx->gpr[6] = r6; ctx->gpr[7] = r7; ctx->lr = lr; ctx->cr = cr;
    s.head = 0;
}
}  // namespace

// func_00B45E04(r3 = record, r4 = job list, r5 = queue, r6 = priority): submit the record's job.
static void animsplit_kick(ppu_context* ctx, void (*body)(ppu_context*));
static void (*g_ft_body)(ppu_context*);
static void ft_body(ppu_context* ctx) {
    const uint32_t rec = (uint32_t)ctx->gpr[3], owner = (uint32_t)(ctx->gpr[4] ? ctx->gpr[4] : ctx->gpr[5]);
    hs_ft_anim_push(ctx, rec, owner, 0);
    g_ft_body(ctx);
    drain(ctx);
    hs_ft_anim_push(ctx, rec, owner, 1);
}
extern "C" void hs_animsplit_kick(ppu_context* ctx, void (*body)(ppu_context*)) {
    static const bool ft = hs_ft_on() != 0;
    if (hs_late_on) hs_late_kick(ctx);                       // HS_ANIM_LATE, before the list is cut
    if (ft) { g_ft_body = body; animsplit_kick(ctx, ft_body); } else animsplit_kick(ctx, body);
}
static void animsplit_kick(ppu_context* ctx, void (*body)(ppu_context*)) {
    const int N = chunk();
    if (!N) { body(ctx); return; }
    if ((uint32_t)ctx->lr != kKickLr) { g_other_caller++; body(ctx); return; }     // the single-record path: not a list
    const uint32_t head = (uint32_t)ctx->gpr[3];
    // func_00B45E04 calls the job functions (0xCAE640, 0xCAED18) directly: its TOC, r2 here, is func_00CAE0E8's.
    // func_00B4764C, func_00B47550 and func_00B47614 share another one and reach it through stubs that add 0x50000 - 0x504.
    const uint64_t toc_wait = ctx->gpr[2];
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (Split* old = find(head)) { g_at_kick++; finish(ctx, *old, toc_wait); }   // kicked again without a wait
    }
    static thread_local uint32_t recs[kMaxRec];
    uint32_t n = 0;
    for (uint32_t r = head; r && n < kMaxRec; r = be32(r + kLink)) recs[n++] = r;
    if (shape_on() && n > 7 && n < kMaxRec) shape_count(recs, n, (uint32_t)N);
    const bool on = turn_on();
    g_hist[n < 2 ? 0 : n < 8 ? 1 : n < 16 ? 2 : n < 32 ? 3 : n < 64 ? 4 : n < 128 ? 5 : 6]++;
    if (n == kMaxRec) { g_too_long++; body(ctx); return; }
    const uint32_t M = on ? (uint32_t)N : (uint32_t)chunk_b();          // records a piece this turn; 0 = whole
    int np = M ? (int)((n + M - 1) / M) : 1;
    if (np > maxp()) np = maxp();
    // func_00B45E04: r4 = a batch being filled (pushed by func_00CAE640, its own count; 0 for the soldiers' lists),
    // r5 = the job list object, used when r4 is 0
    const uint32_t owner = ctx->gpr[4] ? 0 : (uint32_t)ctx->gpr[5], jl = owner ? be32(owner + 4) : 0;
    const uint32_t cap = jl ? be32(owner + 8) : 0, pushed = jl ? be16(jl + 0x10) : 0;
    if (np > 1) {
        g_cap = cap;
        const uint32_t used = pushed + kRoomLeft, room = !cap ? 0xFFFFu : cap > used ? cap - used : 0;
        if ((uint32_t)np > room) { np = room > 1 ? (int)room : 1; g_room_less++; }
    }
    if (np < 2) { g_whole++; body(ctx); report(); return; }
    Split* s = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        for (auto& e : g_split) if (!e.head) { s = &e; break; }
        if (s) s->head = head;
    }
    if (!s) { g_no_slot++; body(ctx); return; }
    s->np = np; s->n = n;
    const uint32_t base = n / (uint32_t)np, extra = n % (uint32_t)np;
    uint32_t at = 0;
    for (int j = 0; j < np; j++) {
        const uint32_t len = base + ((uint32_t)j < extra ? 1 : 0);
        s->first[j] = recs[at]; s->last[j] = recs[at + len - 1];
        at += len;
    }
    for (int j = 1; j < np; j++) {
        std::memcpy(s->pre[j], vm_base + s->first[j] + kDesc, kKeep);
    }
    for (int j = 0; j + 1 < np; j++) wr32(s->last[j] + kLink, 0);
    const uint64_t r2 = ctx->gpr[2], r4 = ctx->gpr[4], r5 = ctx->gpr[5], r6 = ctx->gpr[6], lr = ctx->lr;
    for (int j = 0; j < np; j++) {
        ctx->gpr[2] = r2; ctx->gpr[3] = s->first[j]; ctx->gpr[4] = r4; ctx->gpr[5] = r5; ctx->gpr[6] = r6; ctx->lr = lr;
        body(ctx);
        if (j + 1 < np) drain(ctx);          // the last call's tail, if any, is the caller's to drain, as always
        s->h16[j] = be16(s->first[j] + kHandle); s->h32[j] = be32(s->first[j] + kHandle + 4);
        if (j) std::memcpy(s->post[j], vm_base + s->first[j] + kDesc, kKeep);
    }
    g_cut++; g_cut_recs += n; g_cut_pieces += (unsigned)np;
    if (jl) { const uint32_t p = be16(jl + 0x10); if (p > g_pushed_max.load()) g_pushed_max = p; }
    report();
}

// HS_MAIN_JOBS_GROUP=1 (needs HS_MAIN_JOBS and HS_JOBWAIT_PAUSE; off by default): func_006AD66C pushes five soldier lists and
// then waits for all five, one after the other, with nothing between the waits but each list's own finish (func_00B45190 a
// record; read from the EBOOT 2026-12-22: no way out of the loop, an empty list is skipped). Main may only run jobs below the
// list it is waiting for, and stands still about half of that time. With this on it may run any job below the highest index the
// loop is still going to wait for: read from the lists' own handles, not from what is pushed. Five workers run those jobs at
// that moment anyway, so no new order arises; main only sees an earlier list done up to one job later.
// HS_MAIN_JOBS_GROUP_AB=S: on and off in turns of S seconds ("[main-group] on|off"); a loop belongs to one turn.
static bool group_on(bool first) {
    static const int ab = env_int("HS_MAIN_JOBS_GROUP_AB", 0), v = env_int("HS_MAIN_JOBS_GROUP", 0) > 0 || ab > 0;
    if (!v || ab <= 0) return v != 0;
    static std::atomic<int> last{-1};
    if (!first) return last.load() == 1;
    const int on = !((now_ms() / 1000 / ab) & 1);
    if (last.exchange(on) != on) { wwsjob_epoch_next(); std::fprintf(stderr, "[main-group] %s\n", on ? "on" : "off"); }
    return on != 0;
}
// at the entry of func_00B47550 from func_006AD66C's loop: r30 = its object, r31 = 1..5 (the list about to be waited for)
static void group_look(const ppu_context* ctx) {
    constexpr uint32_t kLoopLr = 0x006AD744u;
    if ((uint32_t)ctx->lr != kLoopLr) return;
    const uint32_t obj = (uint32_t)ctx->gpr[30], i = (uint32_t)ctx->gpr[31];
    if (i < 1 || i > 5 || !group_on(i == 1)) return;
    const uint32_t base = be32(obj + 0x80);
    if (base > 5 || (uint32_t)ctx->gpr[3] != obj + 12u * (base + i - 1)) return;       // not the loop as read
    uint32_t handle = 0, top = 0;
    for (uint32_t k = i; k <= 5; k++) {
        const uint32_t head = be32(obj + 12u * (base + k - 1));
        if (!head) continue;
        uint32_t h = be32(head + kHandle + 4), x = be16(head + kHandle);
        if (const Split* s = find(head)) { h = s->h32[s->np - 1]; x = s->h16[s->np - 1]; }   // its last piece
        if (!h) continue;
        if (!handle) handle = h;
        if (h == handle && x > top) top = x;
    }
    if (handle) hs_main_group_set(ctx, handle, top);
}

// func_00B47550(r3 = list): wait for the list's job, then finish every record.
extern "C" void hs_animsplit_wait(ppu_context* ctx, void (*body)(ppu_context*)) {
    if (hs_late_on > 0) {                                                 // HS_ANIM_LATE: the soldiers' wait is put off to the cloth start
        if (hs_late_wait(ctx, body)) return;
        hs_animsplit_wait_game(ctx, body); drain(ctx);
        hs_late_waited(ctx);
    } else hs_animsplit_wait_game(ctx, body);
}
// the job a list ends with: its last piece while the list is cut
extern "C" int hs_animsplit_last(uint32_t head, uint32_t* handle, uint32_t* index) {
    *handle = be32(head + kHandle + 4); *index = be16(head + kHandle);
    if (const Split* s = find(head)) { *handle = s->h32[s->np - 1]; *index = s->h16[s->np - 1]; }
    return *handle != 0;
}
extern "C" void hs_animsplit_wait_game(ppu_context* ctx, void (*body)(ppu_context*)) {
    static const bool group = env_int("HS_MAIN_JOBS_GROUP", 0) > 0 || env_int("HS_MAIN_JOBS_GROUP_AB", 0) > 0;
    if (group) group_look(ctx);
    if (chunk()) {
        const uint32_t head = be32((uint32_t)ctx->gpr[3]);
        if (head) {
            std::lock_guard<std::mutex> lk(g_mu);
            if (Split* s = find(head)) { g_at_wait++; finish(ctx, *s, ctx->gpr[2] + 0x50000u - 0x504u); }
        }
    }
    body(ctx);
    if (group) { drain(ctx); hs_main_group_set(nullptr, 0, 0); }          // the list's waits are over
}

// func_00B47614(r3 = list): take the list apart. After the wait in the game's own order; if a cut list ever
// comes here first, it is waited for and put back before the game walks it.
extern "C" void hs_animsplit_unlink(ppu_context* ctx, void (*body)(ppu_context*)) {
    if (hs_late_pending && hs_late_unlink(ctx, body)) return;
    hs_animsplit_unlink_game(ctx, body);
}
extern "C" void hs_animsplit_unlink_game(ppu_context* ctx, void (*body)(ppu_context*)) {
    if (chunk()) {
        const uint32_t head = be32((uint32_t)ctx->gpr[3]);
        if (head) {
            std::lock_guard<std::mutex> lk(g_mu);
            if (Split* s = find(head)) { g_at_unlink++; finish(ctx, *s, ctx->gpr[2] + 0x50000u - 0x504u); }
        }
    }
    body(ctx);
}
