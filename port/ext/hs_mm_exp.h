/* hs_mm_exp.h -- MEASUREMENT ONLY (2026-12-07, docs/perf_assessment_2026-12-07.md item 1).
 *
 * Forced into the lifted PPU sources of a SIDE build only:
 *   -DPORT_RECOMP_OPT="/FI<repo>/port/ext/hs_mm_exp.h /DHS_MM_EXP=<n>"
 * It swaps the inline guest-memory accessors the lifted code uses, to learn how
 * much main-thread time the checks around each access cost. Upper bounds, not
 * shippable as they stand:
 *
 *   HS_MM_EXP=0  nothing changes (the baseline of the A/B, same build recipe)
 *   HS_MM_EXP=1  stores skip the diagnostic word (g_st_diag) and the SPU
 *                reserved-line bitmap. NOT exact: a plain PPU store to a line
 *                an SPU has reserved no longer takes the lock-line lock or
 *                raises the lost-reservation event.
 *   HS_MM_EXP=2  as 1, and neither loads nor stores test the address range.
 *                Only the gcm poll word (32-bit loads) and put word (32-bit
 *                stores) still go out of line. NOT exact: a null-page store
 *                lands instead of being dropped, and diagnostics never arm.
 *                (1 and 2 freeze 2-2 when the fight's physics starts: Havok's
 *                SPU tasks never see the PPU's semaphore stores. Measured
 *                2026-12-07, runs mmx1a/mmx2a. They prove the check is needed.)
 *   HS_MM_EXP=3  EXACT stores: the range test as today, then one byte of
 *                g_spu_coh_pages in place of g_st_diag + the bitmap pointer +
 *                the bitmap byte. Loads unchanged.
 *   HS_MM_EXP=4  stores by the table alone (it flags the null page and the raw
 *                SPU windows too, so still exact for stores), and loads without
 *                the range test (poll word kept). Loads are NOT exact for the
 *                null page / raw SPU windows / an armed read diagnostic; none
 *                of those occurred in 260 s of 2-2 (run mmx_slow).
 *   HS_MM_EXP=5  as 4, and a store the table flags runs today's inline check
 *                out of line (the original vm_write*_mm, kept as one cold
 *                function per size) instead of going straight to the runtime's
 *                heavy vm_write*. With 4 KiB pages ~240,000 stores a second land
 *                on a page that holds a reserved line without touching the line
 *                itself (run mmx4_slow); this keeps them cheap. THE FLIGHT LEVEL.
 *
 * The lifted sources and ppu_recomp.h are untouched: they define
 * vm_write32(a, v) as vm_write32_mm(&_mm, a, v), and the macros at the end of
 * this file point those names at the versions here. */
#pragma once
#include "ppu_recomp.h"

#ifndef HS_MM_EXP
#define HS_MM_EXP 0
#endif

#if HS_MM_EXP >= 3
/* The exact form (ps3recomp runtime/spu/spu_coh_pages.h): one byte per 4 KiB
 * page, nonzero when a store there must go out of line (a line reserved by an
 * SPU, a store diagnostic armed, the null page, the raw SPU windows). */
#ifdef __cplusplus
extern "C" {
#endif
extern unsigned char g_spu_coh_pages[];
#ifdef __cplusplus
}
#endif
#endif

#ifdef HS_PN_LAB            /* the lab's memory traps (cmake -DHS_PN_LAB=ON with native main): not in a player's program */
#include "hs_trap.h"
#else
#define HS_TRAP_ST(ea, n, v) ((void)0)
#endif
#if HS_MM_EXP >= 5
/* Flagged page: today's check and store, out of line. Defined before the renames
 * at the end of this file, so vm_write*_inl are the ppu_recomp.h originals. They
 * take their own snapshot of the memory map: passing the caller's (&_mm) would
 * force every lifted function that stores to build the whole snapshot in memory
 * (PS5 compiler, ppu_recomp_012.o: 23.4 KB of code at level 4 became 48.2 KB). */
__attribute__((noinline)) static void hs_x_w8_cold (uint64_t a, uint8_t  v) { HS_TRAP_ST(a, 1, v); vm_write8_inl (a, v); }
__attribute__((noinline)) static void hs_x_w16_cold(uint64_t a, uint16_t v) { HS_TRAP_ST(a, 2, v); vm_write16_inl(a, v); }
__attribute__((noinline)) static void hs_x_w32_cold(uint64_t a, uint32_t v) { HS_TRAP_ST(a, 4, v); vm_write32_inl(a, v); }
__attribute__((noinline)) static void hs_x_w64_cold(uint64_t a, uint64_t v) { HS_TRAP_ST(a, 8, v); vm_write64_inl(a, v); }
#define HS_X_SLOW8(m, a, v)  hs_x_w8_cold(a, v)
#define HS_X_SLOW16(m, a, v) hs_x_w16_cold(a, v)
#define HS_X_SLOW32(m, a, v) hs_x_w32_cold(a, v)
#define HS_X_SLOW64(m, a, v) hs_x_w64_cold(a, v)
#else
#define HS_X_SLOW8(m, a, v)  (vm_write8)(a, v)
#define HS_X_SLOW16(m, a, v) (vm_write16)(a, v)
#define HS_X_SLOW32(m, a, v) (vm_write32)(a, v)
#define HS_X_SLOW64(m, a, v) (vm_write64)(a, v)
#endif

#if HS_MM_LD_FRESH      /* CMake HS_LOADS_FRESH, the PC builds: reads and writes of 2, 4 and 8 bytes */
typedef uint16_t __attribute__((aligned(1), may_alias)) hs_x_u16;
typedef uint32_t __attribute__((aligned(1), may_alias)) hs_x_u32;
typedef uint64_t __attribute__((aligned(1), may_alias)) hs_x_u64;
/* Every short write really happens, once, and stays before or after the other
 * short accesses as the game has it. As a plain copy (the PS5) a compiler may drop
 * a write it can prove useless; seen with a planted case, LLVM 20 and 22: a value
 * written back unchanged to where it was just read. The two forms give nearly the
 * same machine code: 3,877,661 and 3,877,645 instructions in 1,274 functions. */
#define HS_X_ST(bits, p, v) (*(volatile hs_x_u##bits*)(p) = (v))
#else
#define HS_X_ST(bits, p, v) memcpy((p), &(v), (bits) / 8)
#endif

#if HS_MM_EXP >= 1
static inline int hs_x_st(const ppu_mm* m, uint32_t ea, uint32_t n)
{
#if HS_MM_EXP >= 4
    /* The table alone: it also flags everything outside the inline range. */
    (void)m; (void)n;
    return __builtin_expect(g_spu_coh_pages[ea >> 12] == 0, 1);
#elif HS_MM_EXP == 3
    /* Range test as today, then the table instead of g_st_diag + the bitmap. */
    return __builtin_expect(vm_mm_in(m->st_span, ea, n), 1) && __builtin_expect(g_spu_coh_pages[ea >> 12] == 0, 1);
#elif HS_MM_EXP == 2
    (void)m; (void)ea; (void)n;
    return 1;
#else
    return __builtin_expect(vm_mm_in(m->st_span, ea, n), 1);
#endif
}
static inline void vm_write8_x(const ppu_mm* m, uint64_t a, uint8_t v)
{
    const uint32_t ea = (uint32_t)a;
    if (hs_x_st(m, ea, 1)) { __atomic_store_n(m->vb + ea, v, __ATOMIC_RELAXED); return; }
    HS_X_SLOW8(m, a, v);
}
static inline void vm_write16_x(const ppu_mm* m, uint64_t a, uint16_t v)
{
    const uint32_t ea = (uint32_t)a;
    if (hs_x_st(m, ea, 2)) {
        const uint16_t be = __builtin_bswap16(v);
        HS_X_ST(16, m->vb + ea, be);
        return; }
    HS_X_SLOW16(m, a, v);
}
static inline void vm_write32_x(const ppu_mm* m, uint64_t a, uint32_t v)
{
    const uint32_t ea = (uint32_t)a;
    if (hs_x_st(m, ea, 4) && __builtin_expect(ea != m->put, 1)) {
        const uint32_t be = __builtin_bswap32(v);
        HS_X_ST(32, m->vb + ea, be);
        return; }
    HS_X_SLOW32(m, a, v);
}
static inline void vm_write64_x(const ppu_mm* m, uint64_t a, uint64_t v)
{
    const uint32_t ea = (uint32_t)a;
    if (hs_x_st(m, ea, 8)) {
        const uint64_t be = __builtin_bswap64(v);
        HS_X_ST(64, m->vb + ea, be);
        return; }
    HS_X_SLOW64(m, a, v);
}
#define vm_write8_mm  vm_write8_x
#define vm_write16_mm vm_write16_x
#define vm_write32_mm vm_write32_x
#define vm_write64_mm vm_write64_x
#endif /* HS_MM_EXP >= 1 */

#if HS_MM_EXP == 2 || HS_MM_EXP >= 4
/* HS_MM_LD_FRESH=1 (CMake HS_LOADS_FRESH, the PC builds): every 2, 4 and 8-byte
 * read really happens. As a plain copy (0, as the PS5 has it) the compiler may
 * assume that no other thread changes the value: it may take the read out of a
 * loop that waits for an SPU task or another PPU thread, or delete the loop.
 * Shown with planted loops, clang, -O3: waits on a 2 and an 8-byte mark were
 * gone. The ordinary accessors in ppu_recomp.h read aligned values atomically
 * and never had this. volatile with byte alignment: one plain mov at any
 * address, whole if the address is aligned, never folded or moved out. */
#if HS_MM_LD_FRESH
#define HS_X_LD(bits, v, p) (v) = *(const volatile hs_x_u##bits*)(p)
#else
#define HS_X_LD(bits, v, p) memcpy(&(v), (p), (bits) / 8)
#endif
static inline uint8_t vm_read8_x(const ppu_mm* m, uint64_t a)
{
    return __atomic_load_n(m->vb + (uint32_t)a, __ATOMIC_RELAXED);
}
static inline uint16_t vm_read16_x(const ppu_mm* m, uint64_t a)
{
    uint16_t v; HS_X_LD(16, v, m->vb + (uint32_t)a);
    return __builtin_bswap16(v);
}
static inline uint32_t vm_read32_x(const ppu_mm* m, uint64_t a)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect(ea != m->poll, 1)) {
        uint32_t v; HS_X_LD(32, v, m->vb + ea);
        return __builtin_bswap32(v); }
    return (vm_read32)(a);
}
static inline uint64_t vm_read64_x(const ppu_mm* m, uint64_t a)
{
    uint64_t v; HS_X_LD(64, v, m->vb + (uint32_t)a);
    return __builtin_bswap64(v);
}
#define vm_read8_mm  vm_read8_x
#define vm_read16_mm vm_read16_x
#define vm_read32_mm vm_read32_x
#define vm_read64_mm vm_read64_x
#endif /* lean loads */

#if HS_MM_EXP >= 3
/* The stores that ask no table at all, noted for the software write watch
 * (ps3recomp runtime/memory/vm_swatch.h, 2026-12-11).
 *
 * Three forms in the lifted code write guest memory without asking the page
 * table above or the reserved-line bitmap: vector stores (stvx is lifted as
 * vm_raw_st16, 20,950 sites), the raw element and byte-reversed stores
 * (VM_RAW_ST, 5 sites) and dcbz (a 128-byte memset on vm_base, 4 sites). The
 * watch marks the lines of the geometry the render thread has hashed in that
 * same table and learns of a write from the store's out-of-line path, so these
 * three would write watched memory unseen. Here each is followed by one byte
 * test of the page table, and a store to a flagged page tells the watch.
 *
 * The store itself is untouched, and nothing else changes: in particular a
 * vector store to a line an SPU reserved still raises no lost-reservation
 * event, exactly as before (that is a separate accuracy question).
 *
 * ps3_ppu_vst_noted tells the SDK that this build's lifted code does it;
 * without it vm_swatch_enable refuses. */
#include <stdlib.h>
#include <string.h>
#include <xmmintrin.h>
#ifdef __cplusplus
#include <cstddef>
#include <cstdint>
#include <cstring>
extern "C" {
#endif
void vm_swatch_note(uint32_t ea, uint32_t len);
#if defined(_MSC_VER) || defined(__MINGW32__)
__declspec(selectany) int ps3_ppu_vst_noted = 1;
#else
__attribute__((weak)) int ps3_ppu_vst_noted = 1;
#endif
#ifdef __cplusplus
}
#endif
static inline void hs_x_noted(uint64_t a, uint32_t n)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect((g_spu_coh_pages[ea >> 12] | g_spu_coh_pages[(uint32_t)(ea + (n - 1u)) >> 12]) != 0, 0))
    {   HS_TRAP_ST(ea, n, 0); vm_swatch_note(ea, n); }
}
static inline void vm_raw_st16_x(uint64_t ea, const void* src)
{
    vm_raw_st16(ea, src);           /* ppu_recomp.h's: the rename comes after this function */
    hs_x_noted(ea, 16);
}
#define vm_raw_st16 vm_raw_st16_x
/* as ppu_recomp.h has it, and the note (its uses pass a plain local as ea) */
#undef VM_RAW_ST
#define VM_RAW_ST(T, ea, val) do { uint8_t* _p = vm_base + (uint32_t)(ea); T _v = (val); \
    if (!((uintptr_t)_p & (sizeof(T) - 1))) __atomic_store_n((T*)_p, _v, __ATOMIC_RELAXED); \
    else memcpy(_p, &_v, sizeof(T)); \
    hs_x_noted((ea), (uint32_t)sizeof(T)); } while (0)
/* dcbz: the lifter writes memset(vm_base + (uint32_t)ea, 0, 128). The only
 * other memset in the lifted code clears a register in the context, which is
 * not guest memory and falls out at the range test. */
static inline void* hs_x_memset(void* d, int v, size_t n)
{
    void* const r = memset(d, v, n);
    const uintptr_t off = (uintptr_t)((const uint8_t*)d - vm_base);
    if (n && (uint64_t)off < 0x100000000ull && (uint64_t)off + n <= 0x100000000ull) hs_x_noted(off, (uint32_t)n);
    return r;
}
#define memset(d, v, n) hs_x_memset((d), (v), (n))
#endif /* HS_MM_EXP >= 3: stores that ask no table */
