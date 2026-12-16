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
//   HS_ANIM_SPLIT_MAXP=P   at most P pieces a list (default and most: 16)
//   HS_ANIM_SPLIT_AB=S     cutting and not cutting in turns of S seconds ("[anim-split-ab] on|off")
// One report every 10 s: [anim-split] ...
//
// The wrappers come from scripts/hook_lifted.py --override 0x00B45E04 0x00B47550 0x00B47614
// (hs_override in hs_lua_longjmp.cpp hands the calls here).
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include "ppu_context.h"

extern "C" uint8_t* vm_base;
extern "C" void vm_swatch_note(uint32_t ea, uint32_t len);       // software write watch: told of every store made here
void func_00CAE0E8(ppu_context* ctx);                             // the game's job wait (r3 = handle word, r4 = index); lifted code, C++ linkage
extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);

namespace {
constexpr uint32_t kLink = 0xE4, kDesc = 0x100, kHandle = 0x160, kKeep = 0x80;   // rec+0x100..0x17F
constexpr uint32_t kKickLr = 0x00B47718u;     // func_00B4764C's call of func_00B45E04 returns here
constexpr int kMaxP = 16, kMaxRec = 4096, kSlots = 32;

int env_int(const char* name, int dflt) { const char* e = std::getenv(name); return e && *e ? std::atoi(e) : dflt; }
// read at the first call, not at load: the PS5 title sets its defaults (setenv) after static initialisation
int chunk() { static const int v = [] { int n = env_int("HS_ANIM_SPLIT", 0); if (n < 0) n = 0;
                  if (n) std::fprintf(stderr, "[anim-split] animation lists of more than %d records are handed out as several jobs\n", n); return n; }(); return v; }
int maxp() { static const int v = [] { int p = env_int("HS_ANIM_SPLIT_MAXP", kMaxP); return p < 2 ? 2 : p > kMaxP ? kMaxP : p; }(); return v; }
int ab_secs() { static const int v = env_int("HS_ANIM_SPLIT_AB", 0); return v; }

long long now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
std::atomic<int> g_ab_last{-1};
bool turn_on() {
    const int ab = ab_secs();
    if (ab <= 0) return true;
    const int w = (int)((now_ms() / 1000 / ab) & 1);                    // window 0 on, 1 off
    if (g_ab_last.exchange(w) != w) std::fprintf(stderr, "[anim-split-ab] %s\n", w ? "off" : "on");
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
                                g_link_changed, g_handle_changed, g_bytes_left, g_no_slot, g_too_long, g_wait_us;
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
extern "C" void hs_animsplit_kick(ppu_context* ctx, void (*body)(ppu_context*)) {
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
    const bool on = turn_on();
    g_hist[n < 2 ? 0 : n < 8 ? 1 : n < 16 ? 2 : n < 32 ? 3 : n < 64 ? 4 : n < 128 ? 5 : 6]++;
    if (n == kMaxRec) { g_too_long++; body(ctx); return; }
    int np = (int)((n + (uint32_t)N - 1) / (uint32_t)N);
    if (np > maxp()) np = maxp();
    if (!on || np < 2) { g_whole++; body(ctx); report(); return; }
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
    report();
}

// func_00B47550(r3 = list): wait for the list's job, then finish every record.
extern "C" void hs_animsplit_wait(ppu_context* ctx, void (*body)(ppu_context*)) {
    if (chunk()) {
        const uint32_t head = be32((uint32_t)ctx->gpr[3]);
        if (head) {
            std::lock_guard<std::mutex> lk(g_mu);
            if (Split* s = find(head)) { g_at_wait++; finish(ctx, *s, ctx->gpr[2] + 0x50000u - 0x504u); }
        }
    }
    body(ctx);
}

// func_00B47614(r3 = list): take the list apart. After the wait in the game's own order; if a cut list ever
// comes here first, it is waited for and put back before the game walks it.
extern "C" void hs_animsplit_unlink(ppu_context* ctx, void (*body)(ppu_context*)) {
    if (chunk()) {
        const uint32_t head = be32((uint32_t)ctx->gpr[3]);
        if (head) {
            std::lock_guard<std::mutex> lk(g_mu);
            if (Split* s = find(head)) { g_at_unlink++; finish(ctx, *s, ctx->gpr[2] + 0x50000u - 0x504u); }
        }
    }
    body(ctx);
}
