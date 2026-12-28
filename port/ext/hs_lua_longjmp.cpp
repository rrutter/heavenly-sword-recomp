// Lua error recovery (setjmp/longjmp) for the lifted PPU code.
//
// Heavenly Sword's level scripts run on Lua 5.1, which recovers from a script
// error with setjmp/longjmp: luaD_rawrunprotected (0x003700E4) setjmps into a
// lua_longjmp on its stack frame and calls the protected function; luaD_throw
// (0x0037041C) longjmps back to it with the error code. The game's libc
// setjmp (0x00E54650) and longjmp (0x00E54774) save and restore the PPU
// registers -- but in lifted code a longjmp that restores r1 and LR still
// RETURNS to its host caller. luaD_throw then ran on past its longjmp with
// r3 = 1, read through it as a lua_State (NULL+0x11, NULL+0x58) and the game
// abort()ed: a Lua error the PS3 recovers from silently (a script error in an
// ordinary Chapter 1-1 fight, ~10 minutes in) closed the game.
//
// The fix gives luaD_rawrunprotected a host setjmp: its wrapper keeps a
// thread-local stack of host jmp_bufs, the guest setjmp tags the top one with
// its guest buffer, and the guest longjmp -- after its own body has restored
// the PPU registers exactly as on hardware -- host-longjmps to the frame
// holding that buffer. The frame then runs the function's tail for a nonzero
// setjmp return (0x0037011C onward): L->errorJmp = lj.previous, return
// lj.status. Host frames between the two are discarded, as the PPU frames
// they stand for are on hardware; their callee-saved registers come from the
// jmp_buf, not from them.
//
// The host longjmp also leaves every call through a pointer that was open inside
// the protected call (ps3_indirect_call, the SDK's ppu_loader.cpp). Each of those
// counts itself in on entry and out on return, and the count is capped at 4,000
// per thread: above that every pointer call of the thread is skipped. So the two
// counts are saved at the protected call and put back when an error unwinds to
// it; before that each recovered error left them too high for good.
//
// Installed by scripts/hook_lifted.py --override (scripts/lift.sh applies it
// to every lift). HS_LUA_LONGJMP=0 runs the plain bodies (the old crash).
#include <csetjmp>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "ppu_context.h"
#include "hs_points.h"

extern "C" uint8_t* vm_base;
extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
extern "C" int* ps3_ppu_dispatch_depth_slot(void);      // pointer calls open on this thread (SDK, ppu_loader.cpp)
extern "C" int* ps3_ppu_vcall_sp_slot(void);
extern "C" void ps3_indirect_call(ppu_context* ctx);
extern "C" int hs_lua_recovered(void);                  // script errors recovered so far (main.cpp, the [fps] line)
void func_00E54774(ppu_context* ctx);   // the guest longjmp (wrapped: guest_longjmp)

namespace {
uint32_t rd32(uint64_t ea) { uint32_t v; std::memcpy(&v, vm_base + (uint32_t)ea, 4); return __builtin_bswap32(v); }
uint64_t rd64(uint64_t ea) { uint64_t v; std::memcpy(&v, vm_base + (uint32_t)ea, 8); return __builtin_bswap64(v); }
void wr32(uint64_t ea, uint32_t v) { v = __builtin_bswap32(v); std::memcpy(vm_base + (uint32_t)ea, &v, 4); }

constexpr unsigned kRawRunProtected = 0x003700E4u;
constexpr unsigned kSetjmp = 0x00E54650u;
constexpr unsigned kLongjmp = 0x00E54774u;

struct Frame {
    std::jmp_buf host;
    int depth, vsp;       // the thread's pointer-call counts at the protected call
    uint32_t guest_buf;   // the guest jmp_buf (16-byte aligned) the guest setjmp filled
};
constexpr int kMaxFrames = 256;          // nested protected calls (pcall inside pcall)
thread_local Frame t_frames[kMaxFrames];
thread_local int t_depth;
int g_recovered;                         // on all threads (atomic)

int enabled() {
    static int on = -1;
    if (on < 0) { const char* e = std::getenv("HS_LUA_LONGJMP"); on = !(e && *e == '0'); }
    return on;
}
int log_on() {
    static int on = -1;
    if (on < 0) { const char* e = std::getenv("HS_LUA_LONGJMP_LOG"); on = e && *e == '1'; }
    return on;
}

/* HS_LUA_LONGJMP_KEEP=1 (test only): the counts stay as the error left them, the old behaviour. */
int keep_leak() {
    static int on = -1;
    if (on < 0) { const char* e = std::getenv("HS_LUA_LONGJMP_KEEP"); on = e && *e == '1'; }
    return on;
}

void raw_run_protected(ppu_context* ctx, void (*body)(ppu_context*)) {
    const int d = t_depth;               // not modified after setjmp: valid after a longjmp
    if (d >= kMaxFrames) {
        static int said;
        if (!said++) std::fprintf(stderr, "[lua longjmp] more than %d nested protected calls;"
                                          " running unprotected\n", kMaxFrames);
        body(ctx);
        return;
    }
    t_frames[d].guest_buf = 0;
    t_frames[d].depth = *ps3_ppu_dispatch_depth_slot();
    t_frames[d].vsp = *ps3_ppu_vcall_sp_slot();
    t_depth = d + 1;
    if (setjmp(t_frames[d].host) == 0) {
        body(ctx);                       // setjmp returned 0: the protected call, normal return
        t_depth = d;
        return;
    }
    t_depth = d;
    int* const depth = ps3_ppu_dispatch_depth_slot(), * const vsp = ps3_ppu_vcall_sp_slot();
    const int left = *depth;             // with the calls the error left open
    if (!keep_leak()) { *depth = t_frames[d].depth; *vsp = t_frames[d].vsp; }
    // The guest longjmp restored r1/r2/r13-r31/LR/CR/FPRs/VRs to the guest
    // setjmp's; r3 = its nonzero value. Continue at 0x0037011C as the lifted
    // body does on that path.
    const uint64_t sp = ctx->gpr[1];
    ctx->gpr[2] = rd64(sp + 0x28);
    ctx->cr = (ctx->cr & 0x0FFFFFFFu) | (4u << 28);     // cmpdi r3,0 -> GT
    ctx->gpr[4] = rd64(sp + 0x2E0);
    const uint64_t L = rd64(sp + 0x2D0);
    ctx->gpr[0] = rd32(sp + 0x70);                      // lj.previous
    ctx->gpr[11] = L;
    wr32(L + 0x70, (uint32_t)ctx->gpr[0]);              // L->errorJmp = lj.previous
    ctx->gpr[3] = (uint64_t)(int64_t)(int32_t)rd32(sp + 0x294);   // lj.status
    ctx->gpr[0] = rd64(sp + 0x2B0);
    ctx->gpr[1] = sp + 0x2A0;
    ctx->lr = ctx->gpr[0];
    const int n = __atomic_add_fetch(&g_recovered, 1, __ATOMIC_RELAXED);
    if (n <= 8 || (n & (n - 1)) == 0 || log_on())      // always on: the first 8, then every doubling
        std::fprintf(stderr, "[lua longjmp] recovered: L=0x%08llX status %d (depth %d) | script error %d, pointer calls open:"
                     " %d at the protected call, %d at the error, %d now\n",
                     (unsigned long long)L, (int)(int32_t)ctx->gpr[3], d, n, t_frames[d].depth, left, *depth);
}

/* HS_LUA_LONGJMP_TEST=<n> (test only): the n-th protected call raises a Lua
 * runtime error (LUA_ERRRUN) the moment its setjmp returns, through the
 * game's own longjmp -- the path a script error takes. The game must carry on
 * and the log say "recovered". HS_LUA_LONGJMP_TEST_PTR=1: raised inside a call
 * through a pointer, as a real script error is, so that one such call is open. */
int test_at() {
    static int n = -1;
    if (n < 0) { const char* e = std::getenv("HS_LUA_LONGJMP_TEST"); n = e ? std::atoi(e) : 0; }
    return n;
}

void guest_setjmp(ppu_context* ctx, void (*body)(ppu_context*)) {
    const uint64_t arg = ctx->gpr[3];
    const uint32_t buf = (uint32_t)((arg + 0xF) & ~0xFull);
    if (t_depth > 0) t_frames[t_depth - 1].guest_buf = buf;
    body(ctx);
    static long calls;
    if (test_at() > 0 && ++calls == test_at() && t_depth > 0) {
        // The caller is luaD_rawrunprotected; r1 is still its frame. luaD_throw:
        // L->errorJmp->status = LUA_ERRRUN (2); longjmp(lj.b, 1).
        const uint64_t sp = ctx->gpr[1];
        wr32(sp + 0x294, 2u);
        std::fprintf(stderr, "[lua longjmp] TEST: raising LUA_ERRRUN in protected call %ld\n", calls);
        ctx->gpr[3] = arg;
        ctx->gpr[4] = 1;
        const char* e = std::getenv("HS_LUA_LONGJMP_TEST_PTR");
        if (e && *e == '1') { ctx->ctr = kLongjmp; ps3_indirect_call(ctx); }
        func_00E54774(ctx);              // does not return
    }
}

void guest_longjmp(ppu_context* ctx, void (*body)(ppu_context*)) {
    const uint32_t buf = (uint32_t)((ctx->gpr[3] + 0xF) & ~0xFull);
    int i = t_depth - 1;
    while (i >= 0 && t_frames[i].guest_buf != buf) i--;
    body(ctx);                           // restores the PPU registers, r3 = value
    if (i < 0) {
        std::fprintf(stderr, "[lua longjmp] longjmp to 0x%08X with no matching protected call;"
                             " continuing as before\n", buf);
        return;
    }
    /* the pending transfer this context holds: the thread-local, or the
     * context's own slot where PS3RECOMP_PPU_CTX_TRAMP moved it (the PS5).
     * Clearing the thread-local alone there left a stale continuation for the
     * next drain after a recovered Lua error. */
    PPU_TRAMP(ctx) = 0;
    t_depth = i + 1;                     // frames above i are abandoned
    std::longjmp(t_frames[i].host, 1);
}
}  // namespace

extern "C" int hs_lua_recovered(void) { return __atomic_load_n(&g_recovered, __ATOMIC_RELAXED); }

extern "C" void hs_vcopy_b37824(ppu_context* ctx, void (*body)(ppu_context*));   // hs_vcopy.cpp
extern "C" void hs_hier_walk(ppu_context* ctx, void (*body)(ppu_context*));      // hs_hier.cpp
extern "C" void hs_hier_flag(ppu_context* ctx, void (*body)(ppu_context*));
extern "C" void hs_hkw_thread(ppu_context* ctx, void (*body)(ppu_context*));     // hs_hkhelp.cpp
extern "C" void hs_hk_fire(unsigned addr, ppu_context* ctx, void (*body)(ppu_context*));   // hs_hooks.cpp
extern "C" void hs_hk_filter(ppu_context* ctx, void (*body)(ppu_context*));                // hs_hooks.cpp
extern "C" void hs_animsplit_kick(ppu_context* ctx, void (*body)(ppu_context*));   // hs_animsplit.cpp
extern "C" void hs_animsplit_wait(ppu_context* ctx, void (*body)(ppu_context*));
extern "C" void hs_animsplit_unlink(ppu_context* ctx, void (*body)(ppu_context*));

extern "C" void hs_geo_ref_wait(ppu_context* ctx, void (*body)(ppu_context*));
extern "C" void hs_geo_buffer_release(ppu_context* ctx, void (*body)(ppu_context*));
extern "C" void hs_override(unsigned addr, ppu_context* ctx, void (*body)(ppu_context*)) {
    if (addr == HS_PT(0x00B3A2D0u)) { hs_geo_ref_wait(ctx, body); return; }         // geometry read in place: the GPU's frame (hs_geo_guard.cpp)
    if (addr == HS_PT(0x00B3C388u)) { hs_geo_buffer_release(ctx, body); return; }
    if (addr == 0x00B37824u) { hs_vcopy_b37824(ctx, body); return; }   // the vector memcpy (HS_VCOPY)
    if (addr == 0x006D1508u) { hs_hier_flag(ctx, body); return; }      // transform hierarchy walk (HS_HIER_PF)
    if (addr == 0x006CEFACu) { hs_hier_walk(ctx, body); return; }
    if (addr == 0x009B603Cu) { hs_hkw_thread(ctx, body); return; }     // Havok worker thread entry (HS_HK_HELPERS)
    if (addr == 0x009AFCCCu) { hs_hk_filter(ctx, body); return; }      // the game's collision filter: one PPU thread at a time while the helper is in a step
    if (addr == 0x00B45E04u) { hs_animsplit_kick(ctx, body); return; }     // animation list job submit / wait / unlink (HS_ANIM_SPLIT)
    if (addr == 0x00B47550u) { hs_animsplit_wait(ctx, body); return; }
    if (addr == 0x00B47614u) { hs_animsplit_unlink(ctx, body); return; }
    switch (addr) {                                                    // Havok's contact callback fires (HS_HK_QUIET)
    case 0x00BF6ED4u: case 0x00BF7070u: case 0x00BF720Cu: case 0x00BF73A8u:
    case 0x00BCDCC0u: case 0x00BCDE64u: case 0x00BCE008u: case 0x00BCD63Cu:
        hs_hk_fire(addr, ctx, body); return;
    default: break;
    }
    if (!enabled()) { body(ctx); return; }
    switch (addr) {
    case kRawRunProtected: raw_run_protected(ctx, body); return;
    case kSetjmp:          guest_setjmp(ctx, body); return;
    case kLongjmp:         guest_longjmp(ctx, body); return;
    default:               body(ctx); return;
    }
}
