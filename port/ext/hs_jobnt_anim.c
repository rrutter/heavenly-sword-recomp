/* Native call trees for the soldier animation job, module 42D88E02 (lift
 * jobmod_b2bca4270516_e0040): the same dispatcher and checker as the clipper's
 * (hs_jobnt.c), compiled once more under its own names.
 *
 * Why (flights 125 and 128, 2026-12-09): the prologue battle and the Roach fight are
 * paced by this job -- all five SPURS lanes busy, anim the largest share (3.6 ms a
 * job, ~1 s of worker time per second).
 *
 *   HS_ANIM_NATIVE=0|1|2   lifted / native tree / check (see hs_jobnt.c).
 *
 * scripts/anim_native_gen.sh renames the tree's dispatcher calls to hs_jobnt_anim_*,
 * and the build hooks the roots with scripts/spu_jobnt_hooks.py --fn hs_jobnt_anim_hook. */
#define JN_ENV  "HS_ANIM_NATIVE"
#define JN_TAG  "anim-native"
#define JN_WHAT "soldier animation job"
#define JN_XFER_CHECK 1   /* check mode: every transfer of the two runs compared, the bytes of every put included (0xD7E0 and its callees fetch and store) */
#define hs_jobnt_hook        hs_jobnt_anim_hook
#define hs_jobnt_fast        hs_jobnt_anim_fast
#define hs_jobnt_fast_miss   hs_jobnt_anim_fast_miss
#define hs_jobnt_callee_bail hs_jobnt_anim_callee_bail
#ifdef HS_ANIM_DEFAULT
#  define HS_JOBNT_DEFAULT HS_ANIM_DEFAULT
#endif
#ifdef HS_ANIM_LEAF_KERNELS
extern int hs_anim_leaf_root_lifted(unsigned addr);      /* below: a leaf function while HS_ANIM_LEAF is off */
#  define JN_NAN_SIGN(addr) ((addr) < 0x7000u && (addr) != 0x6940u && (addr) != 0x52C0u)      /* the leaf functions alone */
/* registers no caller reads after the leaf function (run/scratch/liveafter.py over every call site, 2026-12-25). 0x4E00 and 0x4C40 have one
 * caller it cannot follow to the end, so only what that caller surely overwrites is on their lists; 0x65C0 returns $3. */
static inline int hs_anim_leaf_left(unsigned addr, int r)
{
    if (r < 2 || r > 79) return 0;
    switch (addr) {
    case 0x6CC0u: case 0x4180u: case 0x5F40u: case 0x60C0u: return 1;
    case 0x65C0u: return r != 3;
    case 0x4C40u: return r <= 6 || r == 21;
    case 0x4E00u: return r <= 7 || (r >= 10 && r <= 15) || r == 21 || (r >= 33 && r <= 36) || r == 38 || r == 43 || (r >= 63 && r <= 66);
    }
    return 0;
}
#  define JN_LEFT(addr, r) hs_anim_leaf_left(addr, r)
#else
#  define hs_anim_leaf_root_lifted(addr) 0
#endif
#ifdef HS_ANIM_KSEARCH_ROOT
/* the key search root (port/ext/hs_anim_ksearch.c): native only while its switch is on */
extern int hs_anim_ksearch_live(void);
/* root 0x52C0 (the joint table loop, same file): native only while HS_ANIM_K52C0 is on */
extern int hs_anim_k52c0_live(void);
#  define JN_ROOT_LIFTED(addr) (((addr) == HS_ANIM_KSEARCH_ROOT && !hs_anim_ksearch_live()) || \
                                ((addr) == 0x52C0u && !hs_anim_k52c0_live()) || hs_anim_leaf_root_lifted(addr))
#elif defined(HS_ANIM_LEAF_KERNELS)
#  define JN_ROOT_LIFTED(addr) hs_anim_leaf_root_lifted(addr)
#endif
#ifdef HS_ANIM_FSPECIAL_DIAG
/* the test build that counts float specials (port/ext/hs_anim_fguard.h) */
#  if defined(_MSC_VER)
__declspec(thread) unsigned hs_anim_fspecial;
#  else
__thread unsigned hs_anim_fspecial;
#  endif
#  define JN_FSPECIAL hs_anim_fspecial
#endif
/* HS_ANIM_PLACE_COPIES builds: the generated list of further copies of 0x10EE8 (hs_anim_place.h) */
#if defined(__has_include)
#  if __has_include("hs_anim_place_list.h")
#    include "hs_anim_place_list.h"
#  endif
#endif
/* HS_ANIM_FULL=1 (off by default): the sampler 0x10EE8 and the key search 0x6940 whole in their hand-written kernels. Until now the
 * kernel left the last 3 (sampler) or 1 (key search) tracks of every call to the translated function, only so that its scratch
 * registers ended as the game's code leaves them: in flight 221 that rest was 14.7% + 3.2% of the job. By the calling convention
 * nobody may read them, and run/scratch/liveafter.py finds no reader in this module: 0x10EE8 returns nothing, 0x6940 returns $3.
 *   HS_ANIM_FULL_AB=S       on and off in turns of S seconds ("[animfull-ab] on|off")
 *   HS_ANIM_NATIVE=2        compares at the function's interface: $0-$1, $80-$127 (and $3 of 0x6940), all of local store but
 *                           0x10EE8's own dead frame ($sp-0x300 .. $sp)
 *   HS_ANIM_FULL_POISON=1   test: after each such call, garbage into every register and byte that is not compared
 *   HS_ANIM_FULL_BREAK=N    test of the checks: every 4096th call (or every HS_ANIM_FULL_BREAK_EVERY-th) spoiled by one bit, N=1 the key search's result $3, N=2 a register the
 *                           caller keeps ($80) after the sampler, N=3 one byte the sampler wrote: every check must then report MISMATCHES
 *   HS_ANIM_FULL_OUTER=1    test, with HS_ANIM_NATIVE=2: 0xD7E0, the function around both, run with them against the translated one */
#ifndef HS_ANIM_PLACE_LIST
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "spu_context.h"
extern int hs_anim_full10ee8(spu_context* ctx);
extern int hs_anim_full6940(spu_context* ctx);
extern void wwsjob_epoch_next(void);
static int g_full = -1, g_full_ab, g_full_last = -1, g_full_poison, g_full_outer, g_full_break; static unsigned g_full_break_every = 4096;
static unsigned long long g_full_n[2], g_full_not[2];
#if defined(_MSC_VER)   /* not _WIN32: MinGW ignores __declspec(thread) */
static __declspec(thread) unsigned t_full_n; static __declspec(thread) uint8_t* t_was;
#else
static __thread unsigned t_full_n; static __thread uint8_t* t_was;
#endif
static int full_init(void)
{
    const char* e = getenv("HS_ANIM_FULL_AB"); g_full_ab = e ? atoi(e) : 0;
    e = getenv("HS_ANIM_FULL_POISON"); g_full_poison = e && atoi(e) > 0;
    e = getenv("HS_ANIM_FULL_BREAK"); g_full_break = e ? atoi(e) : 0;
    e = getenv("HS_ANIM_FULL_BREAK_EVERY"); if (e && atoi(e) > 0) g_full_break_every = (unsigned)atoi(e);
    e = getenv("HS_ANIM_FULL_OUTER"); g_full_outer = e && atoi(e) > 0;
    e = getenv("HS_ANIM_FULL"); const int on = e && atoi(e) > 0;
    if (on && g_full < 0) fprintf(stderr, "[anim-full] sampler and key search whole in their kernels%s%s%s\n", g_full_ab > 0 ? ", in turns" : "",
                                  g_full_poison ? ", scratch registers poisoned" : "", g_full_outer ? ", checked one level up" : "");
    return g_full = on;
}
static int full_on(void)
{
    const int on = g_full < 0 ? full_init() : g_full;
    if (!on || g_full_ab <= 0) return on;
    if ((t_full_n++ & 255u) && g_full_last >= 0) return !__atomic_load_n(&g_full_last, __ATOMIC_RELAXED);
    struct timespec ts;
#if defined(_WIN32)
    timespec_get(&ts, TIME_UTC);
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
    const int w = (int)((ts.tv_sec / g_full_ab) & 1);
    if (__atomic_exchange_n(&g_full_last, w, __ATOMIC_RELAXED) != w) { wwsjob_epoch_next(); fprintf(stderr, "[animfull-ab] %s\n", w ? "off" : "on"); }
    return !w;
}
#ifdef HS_ANIM_LEAF_KERNELS
/* HS_ANIM_LEAF=1 (off by default): seven leaf functions of the job (blending, quaternions, matrices: 24% of it in flight 221) as
 * plain C kernels, generated from the lifted statements (scripts/anim_leaf_gen.py). Every register and all of local store end as
 * the translated function leaves them, so HS_ANIM_NATIVE=2 compares them with nothing left out.
 *   HS_ANIM_LEAF_AB=S       on and off in turns of S seconds ("[animleaf-ab] on|off")
 *   HS_ANIM_LEAF_POISON=1   test (in play, and in check mode with HS_ANIM_FULL_OUTER=1): garbage into every register that no caller is thought to read
 *   HS_ANIM_LEAF_BREAK=N    test of the check: every 4096th call spoiled by one bit, N=1 register $84, N=2 a byte the function stored */
static const unsigned k_leaf[7] = { 0x4E00u, 0x4180u, 0x4C40u, 0x6CC0u, 0x65C0u, 0x5F40u, 0x60C0u };
#define LEAF_L(a) extern void jobmod_b2bca4270516_e0040_spu_func_0000##a(spu_context*);
LEAF_L(4E00) LEAF_L(4180) LEAF_L(4C40) LEAF_L(6CC0) LEAF_L(65C0) LEAF_L(5F40) LEAF_L(60C0)
#define LEAF_F(a) jobmod_b2bca4270516_e0040_spu_func_0000##a
static void (*const k_leaf_fn[7])(spu_context*) = { LEAF_F(4E00), LEAF_F(4180), LEAF_F(4C40), LEAF_F(6CC0), LEAF_F(65C0), LEAF_F(5F40), LEAF_F(60C0) };
static int g_leaf = -1, g_leaf_ab, g_leaf_last = -1, g_leaf_break, g_leaf_poison;
static unsigned long long g_leaf_n[7], g_leaf_not[7];
#if defined(_MSC_VER)   /* not _WIN32: MinGW ignores __declspec(thread) */
static __declspec(thread) unsigned t_leaf_n; static __declspec(thread) int t_leaf_skip; static __declspec(thread) uint32_t t_spare_image; static __declspec(thread) uint8_t* t_leaf_was;
#else
static __thread unsigned t_leaf_n; static __thread int t_leaf_skip; static __thread uint32_t t_spare_image; static __thread uint8_t* t_leaf_was;
#endif
static inline int leaf_ix(unsigned addr) { for (int i = 0; i < 7; i++) if (k_leaf[i] == addr) return i; return -1; }
static int leaf_on(void)
{
    if (g_leaf < 0) {
        const char* e = getenv("HS_ANIM_LEAF_AB"); g_leaf_ab = e ? atoi(e) : 0;
        e = getenv("HS_ANIM_LEAF_BREAK"); g_leaf_break = e ? atoi(e) : 0;
        e = getenv("HS_ANIM_LEAF_POISON"); g_leaf_poison = e && atoi(e) > 0;
        e = getenv("HS_ANIM_LEAF"); const int on = e && atoi(e) > 0;
        if (on) fprintf(stderr, "[anim-leaf] blend and matrix functions in their kernels%s%s%s\n", g_leaf_ab > 0 ? ", in turns" : "", g_leaf_poison ? ", leftover registers poisoned" : "", g_leaf_break ? ", SPOILED for a test" : "");
        g_leaf = on;
    }
    if (!g_leaf || g_leaf_ab <= 0) return g_leaf;
    if ((t_leaf_n++ & 255u) && g_leaf_last >= 0) return !__atomic_load_n(&g_leaf_last, __ATOMIC_RELAXED);
    struct timespec ts;
#if defined(_WIN32)
    timespec_get(&ts, TIME_UTC);
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
    const int w = (int)((ts.tv_sec / g_leaf_ab) & 1);
    if (__atomic_exchange_n(&g_leaf_last, w, __ATOMIC_RELAXED) != w) { wwsjob_epoch_next(); fprintf(stderr, "[animleaf-ab] %s\n", w ? "off" : "on"); }
    return !w;
}
int hs_anim_leaf_root_lifted(unsigned addr) { return leaf_ix(addr) >= 0 && !leaf_on(); }
/* HS_ANIM_LEAF_SPARE=1   test, normal play (HS_ANIM_NATIVE=1): a marked not-a-number into the fill-up slots behind the last joint after each
 *                        call of 0x4E00, 0x6CC0 and 0x4180. The host's float math keeps the mark, so anything computed or copied from
 *                        such a slot carries it: looked for in every real joint these functions and 0x4C40 write, and in everything the job
 *                        sends to main memory. Not seen: a slot that only decides a compare.
 *                        With HS_ANIM_LEAF_POISON=1 the leftover registers of all seven functions carry the mark too.
 *                    =2  test of the test: also into a real joint of every 256th 0x4E00 call, which must be found in what is sent. */
extern void wwsjob_mfc_watch(void (*fn)(spu_context*, uint32_t));
static int g_spare = -1;
static unsigned long long g_sp_marked[7], g_sp_real[7], g_sp_reals[7], g_sp_puts, g_sp_bytes, g_sp_hits, g_sp_hit_puts, g_sp_planted, g_sp_nan;
static inline int is_mark(uint32_t w) { return (w & 0x7FFFFF00u) == 0x7FE5C300u; }
static void spare_put(spu_context* ctx, uint32_t cmd)
{
    if (ctx->image_id != t_spare_image) return;
    if ((cmd & 0xF0u) != 0x20u || (cmd & 4u)) { if ((cmd & 0xF4u) == 0x24u) { static unsigned s_l; if (__atomic_fetch_add(&s_l, 1, __ATOMIC_RELAXED) < 3) fprintf(stderr, "[anim-spare] a put list: not scanned\n"); } return; }
    const uint32_t a = ctx->mfc_lsa & 0x3FFFCu, n = ctx->mfc_size; uint32_t hit = 0, first = 0, nan = 0;
    for (uint32_t o = 0; o + 4 <= n; o += 4) { uint32_t w; memcpy(&w, ctx->ls + ((a + o) & 0x3FFFCu), 4); w = __builtin_bswap32(w);
        if (is_mark(w)) { if (!hit++) first = o; } else if ((w & 0x7F800000u) == 0x7F800000u) nan++; }
    __atomic_fetch_add(&g_sp_bytes, n, __ATOMIC_RELAXED); __atomic_fetch_add(&g_sp_nan, nan, __ATOMIC_RELAXED);
    if (hit) { __atomic_fetch_add(&g_sp_hits, hit, __ATOMIC_RELAXED);
        if (__atomic_fetch_add(&g_sp_hit_puts, 1, __ATOMIC_RELAXED) < 12) fprintf(stderr, "[anim-spare] SENT: %u marked words of a put of 0x%X bytes from 0x%05X, first at +0x%X\n", hit, n, a, first); }
    const unsigned long long k = __atomic_add_fetch(&g_sp_puts, 1, __ATOMIC_RELAXED);
    if (k == 1000 || (k & 0xFFFFu) == 0)
        fprintf(stderr, "[anim-spare] so far: slots marked 4E00 %llu, 4180 %llu, 6CC0 %llu | real joints looked at 4E00 %llu, 4180 %llu, 4C40 %llu, 6CC0 %llu, with the mark %llu / %llu / %llu / %llu | puts %llu, %llu bytes, MARKED WORDS SENT %llu in %llu puts, other words of that pattern %llu | planted in real joints %llu\n",
                g_sp_marked[0], g_sp_marked[1], g_sp_marked[3], g_sp_reals[0], g_sp_reals[1], g_sp_reals[2], g_sp_reals[3], g_sp_real[0], g_sp_real[1], g_sp_real[2], g_sp_real[3],
                k, g_sp_bytes, g_sp_hits, g_sp_hit_puts, g_sp_nan, g_sp_planted);
}
static int spare_on(void)
{
    if (__builtin_expect(g_spare < 0, 0)) { const char* e = getenv("HS_ANIM_LEAF_SPARE"); g_spare = e ? atoi(e) : 0; if (g_spare) fprintf(stderr, "[anim-spare] marked not-a-numbers in the fill-up slots (%d)\n", g_spare); }
    return g_spare;
}
static void spare_mark(spu_context* ctx, unsigned addr, const uint32_t a3, const uint32_t a4, const uint32_t a6, const uint32_t a7, const uint32_t a11)
{
    const int k = leaf_ix(addr); uint32_t n, step = 64;
    if (addr == 0x4E00u) n = a6; else if (addr == 0x4C40u) n = a7; else if (addr == 0x6CC0u) n = a4, step = 48; else if (addr == 0x4180u) n = a11, step = 48; else return;
    if (!n || n > 256u) return;
    t_spare_image = ctx->image_id; wwsjob_mfc_watch(spare_put);
    unsigned bad = 0;
    for (uint32_t j = 0; j < n; j++) for (uint32_t w = 0; w < step; w += 4) { uint32_t v; memcpy(&v, ctx->ls + ((a3 + j * step + w) & 0x3FFFCu), 4); if (is_mark(__builtin_bswap32(v))) { bad++; break; } }
    __atomic_fetch_add(&g_sp_reals[k], n, __ATOMIC_RELAXED);
    if (bad && __atomic_fetch_add(&g_sp_real[k], bad, __ATOMIC_RELAXED) < 6) fprintf(stderr, "[anim-spare] REAL JOINT with the mark after %04X: %u of %u\n", addr, bad, n);
    if (addr == 0x4C40u) return;
    for (uint32_t j = n; j < ((n + 3u) & ~3u); j++) {
        for (uint32_t w = 0; w < step; w += 4) { const uint32_t v = __builtin_bswap32(0x7FE5C300u | (uint32_t)k); memcpy(ctx->ls + ((a3 + j * step + w) & 0x3FFFCu), &v, 4); }
        __atomic_fetch_add(&g_sp_marked[k], 1, __ATOMIC_RELAXED);
    }
    static unsigned s_p;
    if (g_spare == 2 && addr == 0x4E00u && (__atomic_add_fetch(&s_p, 1, __ATOMIC_RELAXED) & 255u) == 0) {
        const uint32_t v = __builtin_bswap32(0x7FE5C3FFu); memcpy(ctx->ls + ((a3 + (n / 2) * step + 0x30u) & 0x3FFFCu), &v, 4); __atomic_fetch_add(&g_sp_planted, 1, __ATOMIC_RELAXED);
    }
}
static int leaf_in_outer(void);        /* below the dispatcher: inside a check one level up */
static void leaf_spoil(spu_context* ctx, unsigned addr)
{
    for (int r = 2; r < 80; r++) if (hs_anim_leaf_left(addr, r)) for (int w = 0; w < 4; w++) ctx->gpr[r]._u32[w] = g_spare > 0 ? 0x7FE5C380u + (uint32_t)leaf_ix(addr) : 0x41BADBADu + (uint32_t)(r * 4 + w);   /* with the slot test on: its mark */
}
/* the check's way in (and the way in under the check one level up): counted, and with the translated function as its fallback */
static int leaf_call(spu_context* ctx, int (*nat)(spu_context*), int k)
{
    if (leaf_on()) {
        static unsigned s_brk;
        const int brk = g_leaf_break && (__atomic_add_fetch(&s_brk, 1, __ATOMIC_RELAXED) & 4095u) == 0;
        if (brk && g_leaf_break == 2) { if (!t_leaf_was) t_leaf_was = (uint8_t*)malloc(SPU_LS_SIZE); if (t_leaf_was) memcpy(t_leaf_was, ctx->ls, SPU_LS_SIZE); }
        if (nat(ctx) == 0) {
            if (__builtin_expect(g_leaf_poison, 0) && leaf_in_outer()) leaf_spoil(ctx, k_leaf[k]);
            if (brk && g_leaf_break == 1) ctx->gpr[84]._u32[0] ^= 1u;
            if (brk && g_leaf_break == 2 && t_leaf_was) for (uint32_t a = 0; a < SPU_LS_SIZE; a++) if (ctx->ls[a] != t_leaf_was[a]) { ctx->ls[a] ^= 1u; break; }
            __atomic_fetch_add(&g_leaf_n[k], 1, __ATOMIC_RELAXED);
            static unsigned long long s_all; const unsigned long long n = __atomic_add_fetch(&s_all, 1, __ATOMIC_RELAXED);
            if (n == 1000 || (n & 0xFFFFFu) == 0)
                fprintf(stderr, "[anim-leaf] calls by function (not taken): 4E00 %llu (%llu), 4180 %llu (%llu), 4C40 %llu (%llu), 6CC0 %llu (%llu), 65C0 %llu (%llu), 5F40 %llu (%llu), 60C0 %llu (%llu)\n",
                        g_leaf_n[0], g_leaf_not[0], g_leaf_n[1], g_leaf_not[1], g_leaf_n[2], g_leaf_not[2], g_leaf_n[3], g_leaf_not[3], g_leaf_n[4], g_leaf_not[4], g_leaf_n[5], g_leaf_not[5], g_leaf_n[6], g_leaf_not[6]);
            return 0;
        }
        __atomic_fetch_add(&g_leaf_not[k], 1, __ATOMIC_RELAXED);
    }
    const uint32_t ret = ctx->gpr[0]._u32[0] & 0x3FFFCu;
    t_leaf_skip++; k_leaf_fn[k](ctx); spu_drain_call(ctx, ret); t_leaf_skip--;
    return 0;
}
/* normal play: straight in, nothing counted. 1 = done, 0 = the translated function is to run */
static int leaf_fast(spu_context* ctx, int (*nat)(spu_context*), unsigned addr)
{
    const uint32_t ret = ctx->gpr[0]._u32[0] & 0x3FFFCu;
    const int sp = spare_on(); const uint32_t a3 = ctx->gpr[3]._u32[0], a4 = ctx->gpr[4]._u32[0], a6 = ctx->gpr[6]._u32[0], a7 = ctx->gpr[7]._u32[0], a11 = ctx->gpr[11]._u32[0];
    if (!ctx->host_depth || (ctx->drain_ret_pc & 0x3FFFCu) != ret || nat(ctx) != 0) return 0;
    if (__builtin_expect(sp, 0)) spare_mark(ctx, addr, a3, a4, a6, a7, a11);
    if (__builtin_expect(g_leaf_poison, 0)) leaf_spoil(ctx, addr);
    ctx->pc = ret; return 1;
}
/* HS_ANIM_LEAF_WHERE=1 (with HS_ANIM_NATIVE=2): where the invalid numbers (exponent 255: not-a-number or infinity to the host, a
 * plain large number to the SPU) are after each call, in the TRANSLATED function's result, which is what players run: inside the
 * joint range or in the fill-up slots behind it, how many of them differ from the kernel's, and what the input slot held.
 * 0x4E00, 0x4C40, 0x6CC0 and 0x4180's pose by joint; the others by word written (their lists are not all floats), with the arguments. */
static int g_where = -1;
static inline int bad_word(uint32_t w) { return (w & 0x7F800000u) == 0x7F800000u; }
static inline uint32_t be32(const uint8_t* p) { uint32_t w; memcpy(&w, p, 4); return __builtin_bswap32(w); }
static void leaf_where(unsigned addr, const uint8_t* g0, const uint8_t* ls0, const uint8_t* lsn, const uint8_t* lsl)
{
    if (g_where < 0) { const char* e = getenv("HS_ANIM_LEAF_WHERE"); g_where = e && atoi(e) > 0; }
    const int k = leaf_ix(addr); if (!g_where || k < 0) return;
    static unsigned long long s_calls[7], s_in[7], s_in_diff[7], s_out[7], s_out_diff[7], s_src[7][4], s_all; static unsigned s_print[7][2];
    #define ARG(r) (*(const uint32_t*)(g0 + 16 * (r)))
    uint32_t out = 0, n = 0, step = 0, in = 0, istep = 0;
    if (addr == 0x4E00u)      { out = ARG(3); n = ARG(6); step = 64; in = ARG(4); istep = 48; }
    else if (addr == 0x4C40u) { out = ARG(3); n = ARG(7); step = 64; }
    else if (addr == 0x6CC0u) { out = ARG(3); n = ARG(4); step = 48; in = out; istep = 48; }
    else if (addr == 0x4180u) { out = ARG(3); n = ARG(11); step = 48; in = ARG(5); istep = 48; }      /* the pose; its second list ($4) is whole numbers */
    __atomic_fetch_add(&s_calls[k], 1, __ATOMIC_RELAXED);
    int first[2] = { -1, -1 };
    if (step) {
        if (n > 256u) n = 256u;
        const uint32_t end = (n + 3u) & ~3u;
        for (uint32_t j = 0; j < end; j++) for (uint32_t w = 0; w < step; w += 4) {
            const uint32_t at = (out + j * step + w) & 0x3FFFCu, v = be32(lsl + at);
            if (!bad_word(v) || (addr == 0x4C40u && j >= n)) continue;
            const int d = v != be32(lsn + at), past = j >= n;
            __atomic_fetch_add(past ? &s_out[k] : &s_in[k], 1, __ATOMIC_RELAXED);
            if (d) __atomic_fetch_add(past ? &s_out_diff[k] : &s_in_diff[k], 1, __ATOMIC_RELAXED);
            if (first[past] < 0) {
                first[past] = (int)at;
                if (istep) {        /* what the input slot held: 0 invalid already, 1 a zero rotation, 2 a number whose square overflows, 3 ordinary */
                    const uint32_t ia = (in + j * istep) & 0x3FFF0u; int inv = 0, big = 0, zero = 1;
                    for (uint32_t i = 0; i < istep; i += 4) { const uint32_t x = be32(ls0 + ia + i) & 0x7FFFFFFFu; inv |= bad_word(x); big |= x >= 0x5F800000u; if (i < 16 && x) zero = 0; }
                    __atomic_fetch_add(&s_src[k][inv ? 0 : zero ? 1 : big ? 2 : 3], 1, __ATOMIC_RELAXED);
                }
                if (__atomic_fetch_add(&s_print[k][past], 1, __ATOMIC_RELAXED) < 12u) {
                    const uint32_t ia = istep ? (in + j * istep) & 0x3FFF0u : 0;
                    fprintf(stderr, "[anim-where] %04X joint %u of %u (%s): word +0x%02X %08X%s", addr, j, n, past ? "past the end" : "IN RANGE", w, v, d ? " differs" : "");
                    if (istep) { fprintf(stderr, " | input slot"); for (uint32_t i = 0; i < istep; i += 4) fprintf(stderr, " %08X", be32(ls0 + ia + i)); }
                    fprintf(stderr, "\n");
                }
            }
        }
    } else {
        for (uint32_t at = 0; at < SPU_LS_SIZE; at += 4) {
            const uint32_t v = be32(lsl + at); if (!bad_word(v) || v == be32(ls0 + at)) continue;
            const int d = v != be32(lsn + at);
            __atomic_fetch_add(&s_in[k], 1, __ATOMIC_RELAXED); if (d) __atomic_fetch_add(&s_in_diff[k], 1, __ATOMIC_RELAXED);
            if (first[d] < 0) {
                first[d] = (int)at;
                if (__atomic_fetch_add(&s_print[k][d], 1, __ATOMIC_RELAXED) < 12u)
                    fprintf(stderr, "[anim-where] %04X wrote %08X at 0x%05X%s | $3-$11 %05X %05X %05X %05X %05X %05X %05X %05X %05X\n", addr, v, at, d ? " differs" : "",
                            ARG(3), ARG(4), ARG(5), ARG(6), ARG(7), ARG(8), ARG(9), ARG(10), ARG(11));
            }
        }
    }
    #undef ARG
    if ((__atomic_add_fetch(&s_all, 1, __ATOMIC_RELAXED) & 0x3FFFFu) == 0)
        for (int i = 0; i < 7; i++)
            fprintf(stderr, "[anim-where] so far %04X: calls %llu | invalid words in the joint range%s %llu (differ %llu) | in fill-up slots %llu (differ %llu) | input slot: invalid %llu, zero rotation %llu, overflow %llu, ordinary %llu\n",
                    k_leaf[i], s_calls[i], i <= 3 ? "" : " or anywhere", s_in[i], s_in_diff[i], s_out[i], s_out_diff[i], s_src[i][0], s_src[i][1], s_src[i][2], s_src[i][3]);
}
#define JN_WHERE(addr, g0, ls0, lsn, lsl) leaf_where(addr, g0, ls0, lsn, lsl)
#define JN_SKIP(addr) (__builtin_expect(t_leaf_skip, 0) && leaf_ix(addr) >= 0)
#define JN_FAST(ctx, nat, addr, done) (leaf_ix(addr) >= 0 && ((done) = leaf_on() && leaf_fast(ctx, nat, addr), 1))
#endif
static int full_call(spu_context* ctx, int (*nat)(spu_context*), unsigned addr)
{
#ifdef HS_ANIM_LEAF_KERNELS
    { const int k = leaf_ix(addr); if (k >= 0) return leaf_call(ctx, nat, k); }
#endif
    if ((addr == 0x10EE8u || addr == 0x6940u) && full_on()) {
        const int k = addr == 0x6940u;
        static unsigned s_brk;
        const int brk = __builtin_expect(g_full_break != 0, 0) && k == (g_full_break == 1) && (__atomic_add_fetch(&s_brk, 1, __ATOMIC_RELAXED) % g_full_break_every) == 0;
        if (brk && g_full_break == 3) { if (!t_was) t_was = (uint8_t*)malloc(SPU_LS_SIZE); if (t_was) memcpy(t_was, ctx->ls, SPU_LS_SIZE); }
        if (k ? hs_anim_full6940(ctx) : hs_anim_full10ee8(ctx)) {
            if (__builtin_expect(g_full_poison, 0)) {
                __atomic_fetch_add(&g_full_n[k], 1, __ATOMIC_RELAXED);
                for (int r = 2; r < 80; r++) if (!(k && r == 3)) for (int w = 0; w < 4; w++) ctx->gpr[r]._u32[w] = 0x7BAD0000u + (uint32_t)(r * 4 + w);
                if (!k) { const uint32_t sp = ctx->gpr[1]._u32[0] & 0x3FFF0u; if (sp >= 0x300u) memset(ctx->ls + sp - 0x300u, 0xBD, 0x300); }
            }
            if (brk) {
                if (g_full_break == 1) ctx->gpr[3]._u32[0] ^= 1u;
                else if (g_full_break == 2) ctx->gpr[80]._u32[0] ^= 1u;
                else if (t_was) {      /* the first byte this call changed below its own frame */
                    const uint32_t top = (ctx->gpr[1]._u32[0] & 0x3FFF0u) - 0x300u;
                    for (uint32_t a = 0; a < top; a++) if (ctx->ls[a] != t_was[a]) { ctx->ls[a] ^= 1u; break; }
                }
            }
            return 0;
        }
        if (__builtin_expect(g_full_poison, 0)) __atomic_fetch_add(&g_full_not[k], 1, __ATOMIC_RELAXED);
    }
    return nat(ctx);
}
#define JN_CALL(ctx, nat, addr) full_call(ctx, nat, addr)
/* what a check may leave out: 0 nothing, 1 a function without a result, 3 one that returns $3; and its dead frame */
static int full_iface(unsigned addr, unsigned* frame)
{
    *frame = 0;
    if (g_full <= 0) return 0;
    if (addr == 0x6940u) return 3;
    if (addr == 0x10EE8u) { *frame = 0x300u; return 1; }
    if (addr == 0xD7E0u && g_full_outer) { *frame = 0x2000u; return 1; }
    return 0;
}
#define JN_IFACE(addr, frame) full_iface(addr, frame)
#define JN_OUTER(addr) ((addr) == 0xD7E0u && g_full_outer && g_full > 0)
#endif
#include "hs_jobnt.c"
#ifdef HS_ANIM_LEAF_KERNELS
static int leaf_in_outer(void) { return t_outer; }
#endif
