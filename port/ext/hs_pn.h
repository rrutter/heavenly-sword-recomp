/* hs_pn.h -- native call trees for the game's PPU code (scripts/native/ppu_native.py; HS_PN).
 *
 * Forced into the lifted sources through hs_mm_exp.h. PN_ENTRY(address) stands in front of the body of every lifted
 * function that has a native version pn_<address>; pw_<address> is its way in from the context.
 *   HS_PN=0  (default) lifted code, as released: one test of a global per call of such a function
 *   HS_PN=1  the native version, and from there on native calls native directly
 *   HS_PN=2  check: HS_PN_CHECK builds only, see hs_pn.cpp
 *   HS_PN=3  timing: single functions, old and new in turns (HS_PN_TIME) */
#pragma once
#ifdef __cplusplus
#include "ppu_recomp.h"
#include <emmintrin.h>
#if defined(_WIN32)
#define PN_FN extern "C" __attribute__((sysv_abi))
#else
#define PN_FN extern "C" __attribute__((visibility("hidden")))
#endif
struct pn_gf { uint64_t g; double f; };        /* r3 and f1: rax and xmm0 */
static inline __m128i pn_mv(const ppu_vr& v) { return _mm_loadu_si128((const __m128i*)&v); }
static inline void pn_vm(ppu_vr& v, __m128i x) { _mm_storeu_si128((__m128i*)&v, x); }
extern "C" int hs_pn_on;                       /* -1 = settings not read yet */
extern "C" int hs_pn_enter(uint32_t addr, ppu_context* ctx, void (*native)(ppu_context*), void (*lifted)(ppu_context*));
extern "C" void hs_pn_other(uint32_t addr, uint32_t table);
/* Native code is for the game's main thread (number 1). Another thread's call is counted and runs the lifted body, unless HS_PN_ALL=1 (tests; flight 234 flew that way). */
extern "C" int hs_pn_thr(uint32_t addr, ppu_context* ctx);
/* T: the table pointer (r2) the native text has built in, 0 = needs none. Entered with another one: the lifted body runs. */
#define PN_ENTRY(X, T) { extern void pw_##X(ppu_context*); if (__builtin_expect(hs_pn_on != 0, 0)) { \
    if (__builtin_expect(ctx->thread_id != 1, 0) && hs_pn_on > 0 && !hs_pn_thr(0x##X##u, ctx)) {} \
    else if (T && __builtin_expect((uint32_t)ctx->gpr[2] != T, 0)) hs_pn_other(0x##X##u, (uint32_t)ctx->gpr[2]); \
    else { const int _r = hs_pn_on == 1 ? 1 : hs_pn_enter(0x##X##u, ctx, pw_##X, func_##X); if (_r) { if (_r == 1) pw_##X(ctx); return; } } } }

/* HS_PN_DIRECT=1: a call through a pointer whose target is the expected one and native too is made directly (sources written
 * with ppu_native.py --direct). The target and its table pointer are the values the game's code has just read, at every call;
 * nothing is remembered. Anything else goes through ps3_indirect_call as before. Check builds: =2 compares, see hs_pn.cpp. */
extern "C" int hs_pn_direct;
#if defined(HS_PN_CHECK) || defined(HS_PN_MEMCHECK)
extern "C" int hs_pn_dcheck(ppu_context* ctx, uint32_t ctr, uint32_t r2, uint32_t want, uint32_t toc);
extern "C" void hs_pn_dmiss(ppu_context* ctx);
#define PN_DIRECT(ctx, ctr, r2, want, toc) hs_pn_dcheck(ctx, (uint32_t)(ctr), (uint32_t)(r2), want, toc)
#define PN_DMISS(ctx) hs_pn_dmiss(ctx);
#else
#define PN_DIRECT(ctx, ctr, r2, want, toc) ((uint32_t)(ctr) == (want) && ((toc) == 0 || (uint32_t)(r2) == (toc)) && hs_pn_direct)
#define PN_DMISS(ctx)
#endif

#ifndef HS_PN_CHECK
#define HS_PN_SV(ea, n) ((void)0)
#define HS_PN_FR(ea, end) ((void)0)
#else
extern "C" void hs_pn_sv(uint32_t ea, uint32_t n);     /* the lifted code has just saved a register of its caller's there; the native text does not */
extern "C" void hs_pn_fr(uint32_t ea, uint32_t end);   /* a stack frame has just been opened, by either text */
#define HS_PN_FR(ea, end) do { if (hs_pn_busy) hs_pn_fr((uint32_t)(ea), (uint32_t)(end)); } while (0)
#define HS_PN_SV(ea, n) do { if (hs_pn_busy) hs_pn_sv((uint32_t)(ea), n); } while (0)
#endif

#ifdef HS_PN_CHECK
/* Every guest memory access of the lifted and of the native code goes by here in a check build. Off a check: one test. */
extern "C" int hs_pn_busy;                     /* threads inside a check right now */
extern "C" int hs_pn_mode(void);               /* this thread: 0 none, 1 the lifted run is recorded, 2 the native run in the shadow */
extern "C" void hs_pn_rd(uint32_t ea, void* v, uint32_t n);          /* raw guest bytes; the recorded run has read them itself and passes them in */
extern "C" int  hs_pn_wr(uint32_t ea, const void* v, uint32_t n);    /* 1 = the store must not reach memory (shadow) */
extern "C" int  hs_pn_stwcx32(uint64_t addr, uint32_t expected, uint32_t val);
extern "C" int  hs_pn_stdcx64(uint64_t addr, uint64_t expected, uint64_t val);
extern "C" void hs_pn_hle(unsigned int nid, ppu_context* ctx);
extern "C" void hs_pn_sys(ppu_context* ctx);
extern "C" uint64_t hs_pn_timebase(void);
extern "C" void hs_pn_icall(ppu_context* ctx);
extern "C" void hs_pn_hook(unsigned addr, ppu_context* ctx, int after);
extern "C" void hs_pn_override(unsigned addr, ppu_context* ctx, void (*body)(ppu_context*));
#define HS_PN_M (__builtin_expect(hs_pn_busy != 0, 0) && hs_pn_mode())
#define HS_PN_R(T, w, bs) static inline T vm_read##w##_c(const ppu_mm* m, uint64_t a) { if (HS_PN_M) { T v = 0; if (hs_pn_mode() == 1) v = bs(vm_read##w##_x(m, a)); hs_pn_rd((uint32_t)a, &v, sizeof v); return bs(v); } return vm_read##w##_x(m, a); }
#define HS_PN_W(T, w, bs) static inline void vm_write##w##_c(const ppu_mm* m, uint64_t a, T v) { if (HS_PN_M) { const T b = bs(v); if (hs_pn_wr((uint32_t)a, &b, sizeof b)) return; } vm_write##w##_x(m, a, v); }
#define HS_PN_ID(x) (x)
HS_PN_R(uint8_t, 8, HS_PN_ID) HS_PN_R(uint16_t, 16, __builtin_bswap16) HS_PN_R(uint32_t, 32, __builtin_bswap32) HS_PN_R(uint64_t, 64, __builtin_bswap64)
HS_PN_W(uint8_t, 8, HS_PN_ID) HS_PN_W(uint16_t, 16, __builtin_bswap16) HS_PN_W(uint32_t, 32, __builtin_bswap32) HS_PN_W(uint64_t, 64, __builtin_bswap64)
#undef vm_read8_mm
#undef vm_read16_mm
#undef vm_read32_mm
#undef vm_read64_mm
#undef vm_write8_mm
#undef vm_write16_mm
#undef vm_write32_mm
#undef vm_write64_mm
#define vm_read8_mm vm_read8_c
#define vm_read16_mm vm_read16_c
#define vm_read32_mm vm_read32_c
#define vm_read64_mm vm_read64_c
#define vm_write8_mm vm_write8_c
#define vm_write16_mm vm_write16_c
#define vm_write32_mm vm_write32_c
#define vm_write64_mm vm_write64_c
static inline void vm_raw_ld16_c(void* d, uint64_t ea) { const int m = HS_PN_M ? hs_pn_mode() : 0; if (m != 2) vm_raw_ld16(d, ea); if (m) hs_pn_rd((uint32_t)ea, d, 16); }
static inline void vm_raw_st16_c(uint64_t ea, const void* s) { if (HS_PN_M && hs_pn_wr((uint32_t)ea, s, 16)) return; vm_raw_st16_x(ea, s); }
#define vm_raw_ld16 vm_raw_ld16_c
#undef vm_raw_st16
#define vm_raw_st16 vm_raw_st16_c
#undef VM_RAW_LD
#define VM_RAW_LD(T, ea) ({ T _v; memcpy(&_v, vm_base + (uint32_t)(ea), sizeof(T)); if (HS_PN_M) hs_pn_rd((uint32_t)(ea), &_v, sizeof(T)); _v; })
#undef VM_RAW_ST
#define VM_RAW_ST(T, ea, val) do { T _v = (val); if (!(HS_PN_M && hs_pn_wr((uint32_t)(ea), &_v, sizeof(T)))) { memcpy(vm_base + (uint32_t)(ea), &_v, sizeof(T)); hs_x_noted((ea), (uint32_t)sizeof(T)); } } while (0)
static inline void* hs_pn_memset(void* d, int v, size_t n) {
    const uintptr_t off = (uintptr_t)((const uint8_t*)d - vm_base);
    if (HS_PN_M && (uint64_t)off < 0x100000000ull) { uint8_t b[16]; for (int i = 0; i < 16; i++) b[i] = (uint8_t)v; int sh = 0; for (size_t i = 0; i < n; i += 16) sh = hs_pn_wr((uint32_t)(off + i), b, 16); if (sh) return d; }
    return hs_x_memset(d, v, n);
}
#undef memset
#define memset(d, v, n) hs_pn_memset((d), (v), (n))
#define ppu_stwcx32(a, e, v) hs_pn_stwcx32(a, e, v)
#define ppu_stdcx64(a, e, v) hs_pn_stdcx64(a, e, v)
#define ps3_hle_call(nid, c) hs_pn_hle(nid, c)
#define lv2_syscall(c) hs_pn_sys(c)
#define ppu_timebase_now(x) hs_pn_timebase(x)
#define ps3_indirect_call(c) hs_pn_icall(c)
#define hs_hook(a, c, k) hs_pn_hook(a, c, k)
#define hs_override(a, c, b) hs_pn_override(a, c, b)
#endif /* HS_PN_CHECK */
#endif
