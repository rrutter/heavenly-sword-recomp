/* Copy loops inside a native call tree, fast-forwarded (scripts/spu_native_tree_jm.py --loops).
 *
 * A job's code copies memory sixteen bytes a turn: load, store, three pointer and counter updates, a compare
 * and a branch, and at the head of every turn the lift's pending-interrupt test. The batch render job does
 * about 5,000 such turns a job (counting run 12-13: a third of its instructions). The helpers here are put at
 * the head of such a loop. They do all the turns but the LAST in one go and leave the loop's registers as
 * they stand before that last turn; the loop's own code then makes the last turn, which sets every scratch
 * register and the flags exactly as before, and leaves. Nothing after the loop can tell the difference.
 *
 * A helper does nothing (the loop then runs as written) unless all of this holds:
 *   - interrupts are off (the head's test cannot fire inside the loop: nothing in it switches them on);
 *   - the counter says there are at least two turns and the loop would end by its own rule;
 *   - neither run of blocks crosses the end of local store;
 *   - the destination does not start inside the source run after its start (a forward block copy then
 *     repeats a pattern; memmove would not). Below or at the source, or clear of it, a forward block copy
 *     and memmove give the same bytes.
 * The unaligned form (two loads and a shuffle a turn) goes turn by turn with the same loads, shuffle and
 * store in the same order unless the shuffle is a plain byte window and the runs allow memmove.
 *
 * Proof: the tree's check mode (hs_jobnt.c, mode 2) compares every register, the whole local store and
 * every transfer with the lifted job's. */
#ifndef HS_NT_LOOPS_H
#define HS_NT_LOOPS_H
#include <stdint.h>
#include <string.h>

static inline __attribute__((always_inline)) void nt_ff_add(u128* r, uint32_t d) { for (int i = 0; i < 4; i++) r->_u32[i] += d; }

/* loop:  n -= 16; t = RD(s); s += 16; [f = n >u 15;] WR(d, t); d += 16;   again while f  (to_zero: while n != 0) */
static inline __attribute__((always_inline)) void nt_ff_copy16(uint8_t* ls, const spu_context* ctx, u128* n, u128* s, u128* d, int to_zero)
{
    const uint32_t cnt = n->_u32[0];
    if (cnt < 32u || cnt > 0x40000u || ctx->int_enable) return;
    if (to_zero && (cnt & 15u)) return;                       /* would run past zero: leave it to the loop */
    const uint32_t len = ((cnt >> 4) - 1u) << 4;              /* all turns but the last */
    const uint32_t sa = s->_u32[0] & 0x3FFF0u, da = d->_u32[0] & 0x3FFF0u;
    if (sa + len > 0x40000u || da + len > 0x40000u) return;
    if (da > sa && da < sa + len) return;
    memmove(ls + da, ls + sa, len);
    nt_ff_add(n, 0u - len); nt_ff_add(s, len); nt_ff_add(d, len);
}

/* loop:  n -= 16; t = RD(s); s += 16; f = n >u 15; u = RD(s); t = shufb(t, u, m); WR(d, t); d += 16;   again while f */
static inline __attribute__((always_inline)) void nt_ff_copy16u(uint8_t* ls, const spu_context* ctx, u128* n, u128* s, u128* d, u128 m)
{
    const uint32_t cnt = n->_u32[0];
    if (cnt < 32u || cnt > 0x40000u || ctx->int_enable) return;
    const uint32_t turns = (cnt >> 4) - 1u, len = turns << 4;
    const uint32_t s0 = s->_u32[0], d0 = d->_u32[0];
    const uint32_t sa = s0 & 0x3FFF0u, da = d0 & 0x3FFF0u;
    /* is the shuffle a plain window of 16 bytes starting k bytes into the first block? */
    const uint32_t k = m._u32[0] >> 24;
    int window = k < 16u;
    for (uint32_t i = 0; window && i < 16; i++)
        if (((m._u32[i >> 2] >> (24 - 8 * (i & 3))) & 0xFFu) != k + i) window = 0;
    if (window && sa + len + 16u <= 0x40000u && da + len <= 0x40000u &&
        (da <= sa + k || da >= sa + len + 16u)) {
        memmove(ls + da, ls + sa + k, len);
    } else {
        for (uint32_t j = 0; j < turns; j++) {
            const u128 t = nt_rd(ls, s0 + 16u * j), u = nt_rd(ls, s0 + 16u * j + 16u);
            nt_wr(ls, d0 + 16u * j, spu_shufb(t, u, m));
        }
    }
    nt_ff_add(n, 0u - len); nt_ff_add(s, len); nt_ff_add(d, len);
}
#endif
