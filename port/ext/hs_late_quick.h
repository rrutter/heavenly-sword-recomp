/* hs_late_quick.h -- the short form of the later wait's guard (hs_anim_late.cpp): one bit tested before the call.
 * hs_late_free(fn, a, b) = 1 means "certainly nothing of a pending soldier", the answer asks() there would give, for the function fn of the game
 * and its first two arguments. The pending soldiers' skeleton instances and clip controls stand as one bit each in two small tables (a hash: a clear
 * bit is certain, a set one sends the look the full way, which has the lists themselves); the memory their jobs use as one bit for
 * every 64 bytes (a 4 KB page was too coarse: some 250 frees a frame met one and were then compared with every range of every soldier).
 * hs_late_pending is 1 while the waits are put off, 3 in the check mode (HS_ANIM_LATE_CHECK), where every look also goes the full way. */
#pragma once
#include <stdint.h>
#include <string.h>
#include "hs_points.h"
extern "C" { extern int hs_late_pending; extern uint32_t hs_late_short; /* looks answered here */ extern uint32_t hs_late_inst[2048], hs_late_ctl[2048], hs_late_mem[1u << 21]; extern uint8_t* vm_base; }
static inline __attribute__((always_inline)) uint32_t hs_late_rd(const uint8_t* vb, uint32_t ea) { uint32_t v; memcpy(&v, vb + ea, 4); return __builtin_bswap32(v); }
static inline __attribute__((always_inline)) uint32_t hs_late_h(uint32_t k) { return (k * 0x9E3779B1u) >> 16; }
static inline __attribute__((always_inline)) int hs_late_bit(const uint32_t* t, uint32_t i) { return (t[i >> 5] >> (i & 31u)) & 1u; }
static inline __attribute__((always_inline)) int hs_late_memhit(uint32_t a, uint32_t e)      /* any 64 bytes of [a, e) in use; e > a */
{
    const uint32_t q0 = a >> 6, q1 = (e - 1u) >> 6; uint32_t w = q0 >> 5; const uint32_t w1 = q1 >> 5;
    uint32_t m = 0xFFFFFFFFu << (q0 & 31u);
    for (; w < w1; w++, m = 0xFFFFFFFFu) if (hs_late_mem[w] & m) return 1;
    return (hs_late_mem[w1] & m & (0xFFFFFFFFu >> (31u - (q1 & 31u)))) != 0;
}
static inline __attribute__((always_inline)) int hs_late_nobone(const uint8_t* vb, uint32_t o)      /* no bone of a pending soldier */
{
    return !o || hs_late_rd(vb, o + 0x28u) == 0xFFFFFFFFu || !hs_late_bit(hs_late_inst, hs_late_h(hs_late_rd(vb, o + 0x20u)));
}
static inline __attribute__((always_inline)) int hs_late_free(const unsigned fn, uint32_t a, uint32_t b)
{
    const uint8_t* const vb = vm_base;
    switch (fn) {
    case HS_PT(0x006D21E0u): {                                                     /* not stale: no parent is looked at */
        const uint32_t i = hs_late_rd(vb, a + 0x28u);
        if (i == 0xFFFFFFFFu) return !(hs_late_rd(vb, hs_late_rd(vb, a + 0x10u) + 0x70u) & 1u);
        const uint32_t in = hs_late_rd(vb, a + 0x20u);
        return !hs_late_bit(hs_late_inst, hs_late_h(in)) && !(vb[hs_late_rd(vb, in + 0x14u) + i] & 1u);
    }
    case HS_PT(0x006D17E0u): case HS_PT(0x006D26E8u): return hs_late_nobone(vb, b);
    case HS_PT(0x006D2828u): case HS_PT(0x006D1508u): return hs_late_nobone(vb, a);
    case HS_PT(0x006D1CACu): {
        if (!hs_late_nobone(vb, a)) return 0;
        int n = 0; for (uint32_t o = hs_late_rd(vb, a + 0x1Cu); o; o = hs_late_rd(vb, o + 0x18u)) if (!hs_late_nobone(vb, o) || ++n > 64) return 0;
        return 1;
    }
    case HS_PT(0x006AEFACu): return (hs_late_rd(vb, a + 0x158u) & 4u) || !vb[a + 0x169u] || !hs_late_bit(hs_late_inst, hs_late_h(hs_late_rd(vb, a + 0xA8u)));
    case HS_PT(0x006AB8F4u): return !hs_late_bit(hs_late_ctl, hs_late_h(hs_late_rd(vb, a + 0x40u)));
    case HS_PT(0x00B45DD0u): return !hs_late_bit(hs_late_ctl, hs_late_h(a));
    case HS_PT(0x00A6686Cu): {
        if (b < 0x10000u) return 1;
        const uint32_t end = b - 8u + (hs_late_rd(vb, b - 4u) & ~3u);
        if (end - b > 0x4000u || end == b) return 0;                                    /* long blocks, and a length that makes no sense: the full way */
        return !hs_late_memhit(b, end);
    }
    }
    return 0;
}
static inline __attribute__((always_inline)) int hs_late_quick(const unsigned fn, uint32_t a, uint32_t b) { if (hs_late_pending != 1 || !hs_late_free(fn, a, b)) return 0; hs_late_short++; return 1; }
