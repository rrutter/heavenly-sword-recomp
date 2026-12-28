// Replay prefetch points for the game's list walks: the part the lifted code includes.
// See hs_replay.cpp for what this is and why it cannot change the guest state.
//
// scripts/replay_points.py puts calls to these into lifted loops:
//   hs_rs(ctx, 0)                the frame starts (top of func_004EAE80): every site starts over
//   hs_rp(ctx, site, key)        the walk of `site` is at element `key` (a guest address)
//   hs_rn(ctx, site, slot, a)    address `a` was read out of the current element
// hs_rp and hs_rn are inlined into the lifted loop: with the feature off (no owner) each is
// one load, one compare and a branch that is not taken.
#pragma once
#include <cstddef>
#include <cstdint>
#include <xmmintrin.h>

struct ppu_context;
extern "C" uint8_t* vm_base;

constexpr unsigned kHsReplaySites = 32;
constexpr unsigned kHsReplayExtra = 15;     // addresses noted with an element, at most
constexpr unsigned kHsReplayOffs = 4;       // lines prefetched at one address, at most
constexpr int kHsReplayEnd = -1;

// A site: its name, how many addresses are noted with an element, the offsets prefetched
// at the element, and the offsets prefetched at each noted address (kHsReplayEnd ends a
// list). dist: this site's distance when the walk does a lot per element (0 = HS_REPLAY_PF).
struct hs_rcfg {
    const char* name;
    unsigned nextra;
    unsigned dist;
    int key[kHsReplayOffs];
    int extra[kHsReplayExtra][kHsReplayOffs];
};

#define HS_RE kHsReplayEnd
inline constexpr hs_rcfg hs_rcfgs[kHsReplaySites] = {
    /* 0 */ { "", 0, 0, { HS_RE }, {} },
    // list node (next at +0, entity at +8) -> entity: vtable at +0, flags at +0xB0, +0xF8 is
    // what the virtual getter func_000DD560 returns, a float at +0x108
    /* 1 */ { "entity lists 0xEEB90", 1, 0, { 0, 8, HS_RE }, { { 0, 0xB0, 0xF8, 0x108 } } },
    // list node -> object (+0, +0x24) -> its state block (first byte tested)
    /* 2 */ { "list 0x71DBE0", 2, 0, { 0, 8, HS_RE }, { { 0, 0x24, HS_RE }, { 0, HS_RE } } },
    /* 3 */ { "entity list 0xEF774", 1, 0, { 0, 8, HS_RE }, { { 0xB0, HS_RE } } },
    // func_000F02E4, the entity update: five walks over the entity lists, each reads the
    // entity's flag word at +0xB0 first (then, for some, the vtable and fields up to +0x10C)
    /* 4 */ { "entities 0xF03AC", 1, 0, { 0, 8, HS_RE }, { { 0xB0, 0x10C, HS_RE } } },
    /* 5 */ { "entities 0xF04F4", 1, 0, { 0, 8, HS_RE }, { { 0xB0, 0x108, HS_RE } } },
    /* 6 */ { "entities 0xF0664", 1, 0, { 0, 8, HS_RE }, { { 0, 0xB0, HS_RE } } },
    /* 7 */ { "entities 0xF0950", 1, 0, { 0, 8, HS_RE }, { { 0, 0xB0, HS_RE } } },
    /* 8 */ { "entities 0xF0A3C", 1, 0, { 0, 8, HS_RE }, { { 0, 0xB0, 0xF4, 0x10C } } },
    // func_007A21DC, the render loop over an array of renderables (r30): the renderable
    // (+0x30..+0x83), and what it points to:
    //   0  its transform node [+0x34]: +0x20 arrays header, +0x28 index (func_006D1640)
    //   1  [+0x54]: +0x40 flags, +0x4C, +0x50
    //   2  [+0x64]: +0x18, +0x40
    //   3  [+0x60]: +0x14 (func_00760D60)
    //   4  the node's world matrix (64 bytes copied)
    //   5  the node's arrays header: +0x88
    //   6..12  the seven objects whose reference count at +0x10 is taken and dropped
    //   13 one more such object, 14 what it points to at +0xC: +0x24
    /* 9 */ { "render loop 0x7A26C4", 15, 3, { 0x30, 0x70, 0x83, HS_RE },
              { { 0x20, 0x28, HS_RE }, { 0x40, 0x50, HS_RE }, { 0x18, 0x40, HS_RE }, { 0x14, HS_RE }, { 0, 0x3F, HS_RE },
                { 0x88, HS_RE }, { 0xC, 0x10, HS_RE }, { 0xC, 0x10, HS_RE }, { 0xC, 0x10, HS_RE }, { 0xC, 0x10, HS_RE },
                { 0xC, 0x10, HS_RE }, { 0xC, 0x10, HS_RE }, { 0xC, 0x10, HS_RE }, { 0xC, 0x10, HS_RE }, { 0x24, HS_RE } } },
    // func_0078DB78, render prep per renderable (r30): fields +0x34..+0x49, its transform
    // node (+0x10, +0x20, +0x28: func_006D1640) and the node's arrays header (+0x1C)
    /* 10 */ { "render prep 0x78DBD8", 2, 0, { 0x34, 0x49, HS_RE }, { { 0x10, 0x28, HS_RE }, { 0x1C, HS_RE } } },
    // ---- 11..25: picked from the Dawn Siege profile (PS5 flight 169, 2026-12-12). Each is a
    // place where main's samples sit on the first read of an object reached through a pointer.
    // func_006D1CAC marks a node's subtree as changed: its children (first child +0x1C, next
    // +0x18), each child's index +0x28, arrays header +0x20 (flag bytes at header +0x14)
    //   0  the child's flag byte, 1  its arrays header
    /* 11 */ { "subtree mark 0x6D1D48", 2, 0, { 0x18, 0x28, HS_RE }, { { 0, HS_RE }, { 0x14, HS_RE } } },
    // func_006D1640 (the address of a node's world matrix), every call: the node (+0x10..+0x28)
    //   0  its arrays header (+0x1C), 1  the matrix (64 bytes, the callers copy it)
    /* 12 */ { "matrix address 0x6D1640", 2, 0, { 0x10, 0x28, HS_RE }, { { 0x1C, HS_RE }, { 0, 0x3F, HS_RE } } },
    // func_006D21E0 (a node's world matrix, brought up to date first), every call: the node
    //   0  its arrays header (+0x14, +0x1C), 1  its flag byte
    /* 13 */ { "matrix update 0x6D21E0", 2, 0, { 0x14, 0x28, HS_RE }, { { 0x14, 0x1C, HS_RE }, { 0, HS_RE } } },
    // func_007A1218, the loop that copies each renderable's world matrix out: the renderable
    // (+0x30, +0x34);  0  its node's arrays header (+0x88)
    // (this one does not replay: the walk is over an array of pointers whose order changes from
    // frame to frame, so hs_ra14 below reads the array itself a few entries ahead)
    /* 14 */ { "matrix copy 0x7A1D4C", 0, 0, { HS_RE }, {} },
    // func_0078DD30, two walks over an array of render objects: +0x30..+0x3C of each
    /* 15 */ { "render objects 0x78DF74", 0, 0, { 0x30, 0x3C, HS_RE }, {} },
    /* 16 */ { "render objects 0x78E454", 0, 0, { 0x38, HS_RE }, {} },
    // the inner list of func_0071DBE0 and the list of func_0071BD18: node (next +0, object +8)
    //   0  the object (+0x30, +0x38)
    /* 17 */ { "inner list 0x71DCE8", 1, 0, { 0, 8, HS_RE }, { { 0x30, 0x38, HS_RE } } },
    /* 18 */ { "list 0x71BD40", 1, 0, { 0, 8, HS_RE }, { { 0x30, 0x38, HS_RE } } },
    // func_006AEFAC: the objects in an in-object pointer array, a byte at +0x56 of each
    /* 19 */ { "slots 0x6AF1C0", 0, 0, { 0x56, HS_RE }, {} },
    // func_0070FCD4, its loop over joints: the joint's node (+0x20)
    //   0  the node's arrays header (+0x84), 1  the joint's 32-byte entry
    /* 20 */ { "joints 0x70FDE4", 2, 0, { 0x20, 0x28, HS_RE }, { { 0x84, HS_RE }, { 0, HS_RE } } },
    // the animation records (one per character with animation this frame), walked before the
    // jobs are kicked (func_00B45948) and after they are done (func_00B45190): the record
    // (+0, +0x40..+0x50, +0x90..+0xBC, +0xE4)
    //   0  its item array (12-byte entries), 1  what +0xBC points to (+0, +0x18, +0x30),
    //   2  the two vectors at [that + 0x18]
    /* 21 */ { "anim prep 0xB45948", 3, 4, { 0, 0x40, 0x80, 0xC0 }, { { 0, 0x40, HS_RE }, { 0, 0x18, 0x30, HS_RE }, { 0, 0x10, HS_RE } } },
    // each item's object: its flag word at +0x6C
    /* 22 */ { "anim prep items 0xB45978", 0, 0, { 0x6C, HS_RE }, {} },
    //   0  the record's item array, 1  what +0xBC points to
    /* 23 */ { "anim finish 0xB45190", 2, 4, { 0, 0x80, 0xC0, HS_RE }, { { 0, 0x40, HS_RE }, { 0, HS_RE } } },
    /* 24 */ { "anim finish items 0xB451AC", 0, 0, { 0x6C, HS_RE }, {} },
    // func_006E3F9C, every call: the object (+0x24, +0x28);  0  [+0x28]: bytes +1, +2
    /* 25 */ { "flag lookup 0x6E3F9C", 1, 0, { 0x24, 0x28, HS_RE }, { { 1, HS_RE } } },
    // ---- 26..31: picked from the 5-1 "Bohan's Army" profile (PS5 flight 180, log 211, 2026-12-13; main's samples
    // by lifted line, run/scratch/ps5lines_ppu.py). Off by default (HS_REPLAY_SITES); never flown yet.
    // func_0079E814, a walk over an array of renderables: the renderable (+0x34, +0x50)
    //   0  its transform node (+0x20), 1  the node's arrays header (+0x7C, +0x98)
    /* 26 */ { "renderables 0x79E860", 2, 0, { 0x34, 0x50, HS_RE }, { { 0x20, HS_RE }, { 0x7C, 0x98, HS_RE } } },
    // func_006AEFAC, every call: the object's byte at +0x169
    /* 27 */ { "object flag 0x6AEFAC", 0, 0, { 0x169, HS_RE }, {} },
    // func_0071C3A8, every call: the object (+0);  0  the vector its call returns (func_00127A28 and on)
    /* 28 */ { "vector 0x71C3A8", 1, 0, { 0, HS_RE }, { { 0, HS_RE } } },
    // func_006E4DEC, every call: the object (+0x28);  0  [+0x28]: a byte at +2
    /* 29 */ { "flag byte 0x6E4DEC", 1, 0, { 0x28, HS_RE }, { { 2, HS_RE } } },
    // func_00127A28, every call: the object (+0x1C);  0  [+0x1C]: +0x84
    /* 30 */ { "getter 0x127A28", 1, 0, { 0x1C, HS_RE }, { { 0x84, HS_RE } } },
    // func_007A1218, the search loop at 0x7A1C78 over an array of pointers (a word at +0x54 of each):
    // no replay, hs_ra31 below reads the array itself a few entries ahead
    /* 31 */ { "search 0x7A1C78", 0, 0, { HS_RE }, {} },
};
#undef HS_RE

// One site's state. Touched only by the thread that ticks the frame (`owner`).
struct hs_rsite {
    ppu_context* owner;         // null: off. Other threads' calls return at the compare.
    uint32_t* cur;              // this frame's records: [key, noted addresses...] each
    const uint32_t* prev;       // the previous frame's
    uint32_t* mine;             // the current element's record (a spare one beyond the capacity)
    uint32_t n;                 // elements of this frame so far
    uint32_t prev_n;            // elements of the previous frame
    uint32_t q;                 // the previous frame's element expected next
    uint32_t pend, has_pend;    // HS_REPLAY_LAZY: the element whose old position is still to be looked up
    uint32_t alt;               // after an element that was not the expected one: where the old walk went on behind it
    uint32_t d;                 // distance
    uint32_t cap;               // records per buffer
    uint32_t census;
    uint32_t* spare;
    uint16_t* idx_cur;          // where each element of this frame's walk is (by a hash of its address)
    const uint16_t* idx_prev;   // the same for the previous frame's walk: finds the place again after a jump
    uint32_t idx_shift;         // 32 - log2(slots)
    uint32_t guess[32];
    unsigned long long c_frames, c_steps, c_guess, c_right, c_cover, c_cover_n, c_light;
};
extern hs_rsite hs_rsites[kHsReplaySites];

extern "C" void hs_rs(ppu_context* ctx, unsigned site);
// the expected element did not come: look a few ahead; returns the new position
uint32_t hs_rp_resync(hs_rsite& t, uint32_t key, uint32_t stride);
void hs_rp_census(hs_rsite& t, uint32_t i, uint32_t key, uint32_t guess);

static inline __attribute__((always_inline)) void hs_rpf(uint32_t a) { _mm_prefetch((const char*)vm_base + a, _MM_HINT_T0); }

static inline __attribute__((always_inline)) void hs_rp(ppu_context* ctx, unsigned site, uint32_t key) {
    hs_rsite& t = hs_rsites[site];
    if (__builtin_expect(t.owner != ctx, 0)) return;
    const hs_rcfg& c = hs_rcfgs[site];
    const uint32_t stride = 1u + c.nextra;
    const uint32_t i = t.n;
    t.n = i + 1;
    uint32_t* w = i < t.cap ? t.cur + (size_t)i * stride : t.spare;
    w[0] = key;
    t.idx_cur[(key * 0x9E3779B1u) >> t.idx_shift] = (uint16_t)i;
    for (uint32_t k = 1; k < stride; ++k) w[k] = 0;
    t.mine = w;
    const uint32_t* p = t.prev;
    const uint32_t pn = t.prev_n;
    uint32_t q = t.q;
    if (__builtin_expect(q < pn && p[(size_t)q * stride] == key, 1)) q += 1;
    else q = hs_rp_resync(t, key, stride);
    t.q = q;
    const uint32_t a = q + t.d - 1;
    uint32_t guess = 0;
    if (a < pn) {
        const uint32_t* r = p + (size_t)a * stride;
        guess = r[0];
        for (unsigned o = 0; o < kHsReplayOffs && c.key[o] != kHsReplayEnd; ++o) hs_rpf(guess + (uint32_t)c.key[o]);
        for (unsigned x = 0; x < c.nextra; ++x) {
            const uint32_t e = r[1 + x];
            if (e) for (unsigned o = 0; o < kHsReplayOffs && c.extra[x][o] != kHsReplayEnd; ++o) hs_rpf(e + (uint32_t)c.extra[x][o]);
        }
    }
    if (__builtin_expect(t.census != 0, 0)) hs_rp_census(t, i, key, guess);
}

// Site 14, the loop at 0x7A1D4C of func_007A1218: for each entry of an array of renderables it
// copies the world matrix of the renderable's transform node. ent = the address of this
// iteration's array entry, left = the entries from this one to the end. The array is in
// front of the loop, so the entries ahead are read from it: the renderable 8 ahead is
// prefetched, the node of the one 4 ahead (renderable + 0x34), and for the one 2 ahead the
// node's arrays header and its matrix. Every address read here is one the loop itself reads a
// few iterations later, by the same path (func_00727750: [renderable + 0x34]; func_006D1640:
// [node + 0x28], [node + 0x20], [header + 0x1C]; the loop: [node + 0x20] + 0x88). Reads and
// prefetches only.
static inline __attribute__((always_inline)) uint32_t hs_rbe32(uint32_t a) {
    uint32_t v; __builtin_memcpy(&v, vm_base + a, 4); return __builtin_bswap32(v);
}
static inline __attribute__((always_inline)) void hs_ra14(ppu_context* ctx, uint32_t ent, uint32_t left) {
    if (__builtin_expect(hs_rsites[14].owner != ctx, 0)) return;
    if (left > 8) hs_rpf(hs_rbe32(ent + 32) + 0x30);
    if (left > 4) { const uint32_t n = hs_rbe32(hs_rbe32(ent + 16) + 0x34); hs_rpf(n + 0x10); hs_rpf(n + 0x28); }
    if (left > 2) {
        const uint32_t n = hs_rbe32(hs_rbe32(ent + 8) + 0x34);
        const uint32_t idx = hs_rbe32(n + 0x28), h = hs_rbe32(n + 0x20);
        hs_rpf(h + 0x1C); hs_rpf(h + 0x88);
        if (idx != 0xFFFFFFFFu) { const uint32_t m = hs_rbe32(h + 0x1C) + (idx << 6); hs_rpf(m); hs_rpf(m + 0x3F); }
        else hs_rpf(hs_rbe32(n + 0x10) + 0x30);
    }
}

// Site 31, the search loop at 0x7A1C78 of func_007A1218: it reads one array entry after the other and tests the
// word at +0x54 of what the entry points to. ent = the address of the entry just read, left = the loop's counter:
// the entries ent[0 .. left-1] are the ones the loop itself goes on to read unless it finds its element first, so
// ent[8] is inside the array when left > 8. Reads and prefetches only.
static inline __attribute__((always_inline)) void hs_ra31(ppu_context* ctx, uint32_t ent, uint32_t left) {
    if (__builtin_expect(hs_rsites[31].owner != ctx, 0)) return;
    if (left > 8) hs_rpf(hs_rbe32(ent + 32) + 0x54);
}

// Sites 21 and 23, the animation records: a linked list (next record at +0xE4) whose order is
// shuffled from frame to frame, so besides the replay the record after this one is prefetched
// from the link itself. rec + 0xE4 is read by the list walk right after this call returns.
static inline __attribute__((always_inline)) void hs_rj(ppu_context* ctx, unsigned site, uint32_t rec) {
    if (__builtin_expect(hs_rsites[site].owner != ctx, 0)) return;
    const uint32_t n = hs_rbe32(rec + 0xE4);
    hs_rpf(n); hs_rpf(n + 0x40); hs_rpf(n + 0x80); hs_rpf(n + 0xC0);
}

static inline __attribute__((always_inline)) void hs_rn(ppu_context* ctx, unsigned site, unsigned slot, uint32_t addr) {
    hs_rsite& t = hs_rsites[site];
    if (__builtin_expect(t.owner != ctx, 0)) return;
    if (slot < hs_rcfgs[site].nextra) t.mine[1 + slot] = addr;
}
