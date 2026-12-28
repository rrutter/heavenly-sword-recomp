/* hs_pn_mem.h -- shorter loads in the native call trees (sources written with ppu_native.py --mem; docs/main_native_memory_access.md)
 *
 * Every access keeps every test it has today. Two things change:
 *  1. The GCM poll and put words are numbers here instead of two values each function carries along. For this title they are
 *     constants (cellGcmSys.c: ppu_hle_inject_base = 0x20000000, never assigned); hs_pn.cpp compares before the first native
 *     call and leaves native code off if the base is another one.
 *  2. Only with /DHS_PN_MEM_A (not built by default, see the doc): a load at base + constant, constant >= 0: the base is cut to 32 bits once and the constant goes into the host address.
 *     The same address unless base + constant passes 4 GB (a base of 0xFFFF8000 and up, unmapped on the PS3); the load then
 *     reads the 64 KB of zeroed guard above the guest space where it read the null page. base - constant, base + register and
 *     all stores compute their address as before.
 * /DHS_PN_MEMCHECK: beside every access the old address and the old test; [pnmem] counts disagreements.
 * HS_PN_MEM_OFF (from the generator, control): the new address of loads is off by that much in one file, the check must tell. */
#pragma once
#ifndef PN_POLL      /* a control sets a wrong one */
#define PN_POLL 0x20002008u
#endif
#define PN_PUT  0x20002000u
#ifndef HS_PN_MEM_OFF
#define HS_PN_MEM_OFF 0u
#endif
#if defined(HS_PN_MEMCHECK) || defined(HS_PN_CHECK)
extern "C" void hs_pn_memck(uint32_t ea, uint64_t at, int special, int special_now, int store);
#define PN_MEMCK(m, a, at, sp, sn, st) hs_pn_memck((uint32_t)(a), (at), (sp), (sn) ^ ((m)->poll != PN_POLL || (m)->put != PN_PUT), (st))      /* the numbers themselves, at every access: no run ever met the two words */
#else
#define PN_MEMCK(m, a, at, sp, sn, st) ((void)0)
#endif
#ifdef HS_PN_MEM_A
#define PN_AT(b, g, d) ((uint64_t)(b) + (d) + HS_PN_MEM_OFF)
#else
#define PN_AT(b, g, d) ((uint64_t)(uint32_t)((g) + (d)) + HS_PN_MEM_OFF)
#endif
/* THE RULE (2026-12-25, flight 234): native code makes every access to game memory that the old code's source makes, each once, in the same
 * order and at the same width. volatile is the language's own promise of that: such an access may not be dropped, repeated, joined with another or
 * moved past another one. With plain accesses the compiler did what C++ allows: a loop that only reads "must end", so main's waits for a physics
 * task's done byte (00BF05C4, 00C4E3D0) were gone from the program, main gave the job's memory back while the task still used it, and the task wrote
 * into freed memory. All forms a native body uses are here: loads and stores of 1, 2, 4, 8 bytes, the vector pair (two halves of 8 bytes, as the old
 * code does it) and dcbz. The atomics and the cold store functions are calls. may_alias: a store may have changed the page table's bytes, as before. */
template <class T> struct pn_un { typedef T type __attribute__((aligned(1), may_alias)); };
template <class T> static inline T pn_ld(const uint8_t* p) { return *(const volatile typename pn_un<T>::type*)p; }
template <class T> static inline void pn_st(uint8_t* p, T v) { *(volatile typename pn_un<T>::type*)p = v; }
#ifdef HS_PN_CHECK      /* the recorder sees every access under its old address */
#define PN_RB(T, w, bs) static inline T pn_rb##w(const ppu_mm* m, uint64_t g, uint32_t d) { \
    const uint32_t b = (uint32_t)g; PN_MEMCK(m, g + d, PN_AT(b, g, d), w == 32 && (uint32_t)(g + d) == m->poll, w == 32 && b == PN_POLL - d, 0); \
    return vm_read##w##_mm(m, g + d); }
#else
#define PN_RB(T, w, bs) static inline T pn_rb##w(const ppu_mm* m, uint64_t g, uint32_t d) { \
    const uint32_t b = (uint32_t)g; PN_MEMCK(m, g + d, PN_AT(b, g, d), w == 32 && (uint32_t)(g + d) == m->poll, w == 32 && b == PN_POLL - d, 0); \
    if (w == 32 && __builtin_expect(b == PN_POLL - d, 0)) return (T)(vm_read32)(g + d); \
    return bs(pn_ld<T>(m->vb + PN_AT(b, g, d))); }
static inline uint32_t pn_rd32(const ppu_mm* m, uint64_t a)
{
    const uint32_t ea = (uint32_t)a; PN_MEMCK(m, a, ea, ea == m->poll, ea == PN_POLL, 0);
    if (__builtin_expect(ea == PN_POLL, 0)) return (vm_read32)(a);
    return __builtin_bswap32(pn_ld<uint32_t>(m->vb + ea));
}
static inline void pn_wr32(const ppu_mm* m, uint64_t a, uint32_t v)
{
    const uint32_t ea = (uint32_t)a; PN_MEMCK(m, a, ea, ea == m->put, ea == PN_PUT, 1);
    if (hs_x_st(m, ea, 4) && __builtin_expect(ea != PN_PUT, 1)) { pn_st<uint32_t>(m->vb + ea, __builtin_bswap32(v)); return; }
    HS_X_SLOW32(m, a, v);
}
#endif
/* Timing only (cmake -DHS_PN_TWO=ON): a second set of native code, qn_ / qw_, written without the cuts of 2026-12-25 (scripts/native/two_sets.py),
 * so that both can take turns inside one fight. Both sides pay the test. */
#ifdef HS_PN_TWO
extern "C" int hs_pn_two;
#define PN_TWO(X) { extern void qw_##X(ppu_context*); if (hs_pn_two) { qw_##X(ctx); return; } }
#else
#define PN_TWO(X)
#endif
#define PN_ID8(x) (x)
PN_RB(uint8_t, 8, PN_ID8) PN_RB(uint16_t, 16, __builtin_bswap16) PN_RB(uint32_t, 32, __builtin_bswap32) PN_RB(uint64_t, 64, __builtin_bswap64)
#ifndef HS_PN_CHECK
#define PN_WR(T, w, bs) static inline void pn_wr##w(const ppu_mm* m, uint64_t a, T v) { \
    const uint32_t ea = (uint32_t)a; if (hs_x_st(m, ea, sizeof(T))) { pn_st<T>(m->vb + ea, bs(v)); return; } HS_X_SLOW##w(m, a, v); }
PN_WR(uint8_t, 8, PN_ID8) PN_WR(uint16_t, 16, __builtin_bswap16) PN_WR(uint64_t, 64, __builtin_bswap64)
static inline void pn_ldv(const ppu_mm* m, void* d, uint64_t a)
{
    const uint8_t* p = m->vb + (uint32_t)a; const uint64_t lo = pn_ld<uint64_t>(p), hi = pn_ld<uint64_t>(p + 8);
    memcpy(d, &lo, 8); memcpy((uint8_t*)d + 8, &hi, 8);
}
static inline void pn_stv(const ppu_mm* m, uint64_t a, const void* s)
{
    uint64_t lo, hi; memcpy(&lo, s, 8); memcpy(&hi, (const uint8_t*)s + 8, 8);
    uint8_t* p = m->vb + (uint32_t)a; pn_st<uint64_t>(p, lo); pn_st<uint64_t>(p + 8, hi); hs_x_noted(a, 16);
}
static inline void pn_dcbz(uint8_t* p, uint64_t ea) { for (int i = 0; i < 128; i += 8) pn_st<uint64_t>(p + i, 0); hs_x_noted(ea, 128); }
#undef vm_read32
#undef vm_write32
#undef vm_read8
#undef vm_read16
#undef vm_read64
#undef vm_write8
#undef vm_write16
#undef vm_write64
#undef vm_raw_ld16
#undef vm_raw_st16
#undef memset
#define vm_read8(a)  pn_ld<uint8_t>(_mm.vb + (uint32_t)(a))
#define vm_read16(a) __builtin_bswap16(pn_ld<uint16_t>(_mm.vb + (uint32_t)(a)))
#define vm_read64(a) __builtin_bswap64(pn_ld<uint64_t>(_mm.vb + (uint32_t)(a)))
#define vm_write8(a, v)  pn_wr8(&_mm, a, v)
#define vm_write16(a, v) pn_wr16(&_mm, a, v)
#define vm_write64(a, v) pn_wr64(&_mm, a, v)
#define vm_raw_ld16(d, a) pn_ldv(&_mm, d, a)
#define vm_raw_st16(a, s) pn_stv(&_mm, a, s)
#define memset(d, v, n) static_assert_dcbz_only(d, v, n)
#define static_assert_dcbz_only(d, v, n) do { static_assert((v) == 0 && (n) == 128, "a native body clears memory only by dcbz"); uint8_t* const _z = (d); pn_dcbz(_z, (uint64_t)(_z - vm_base)); } while (0)
#define vm_read32(a) pn_rd32(&_mm, a)
#define vm_write32(a, v) pn_wr32(&_mm, a, v)
#endif
