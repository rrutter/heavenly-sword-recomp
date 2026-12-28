/* Verify lifted / native SPU functions against the SPU interpreter.
 *
 * Side builds put a hook at the top of every directly called function of the
 * chosen images (cmake -DHS_PHYS_VERIFY_HOOKS=spu_71a901c9,spu_00cf582e;
 * scripts/spu_verify_hooks.py). At run time:
 *
 *   HS_PHYS_VERIFY=N   check the first 16 calls of every function, then every
 *                      Nth. A check: copy the context and the whole local
 *                      store, interpret the function on the copy until it
 *                      returns (scripts nothing outside registers + LS: a
 *                      function that reaches a channel or stop instruction is
 *                      "impure" and not checked), then run the real function
 *                      (whatever the build made of it: the plain lift, merged
 *                      and register-promoted, or a native replacement) and
 *                      compare all 128 registers and all 256 KB of LS.
 *   unset / 0          the hook is one load and a branch.
 *
 * The interpreter decodes the SPU's own bytes and shares only the
 * per-instruction helpers with the lifter, so it is an independent check of
 * everything the code generator and any native rewrite do above that level.
 * Every 5 s: checked / mismatched / impure counts, and each mismatching
 * function once with the first differing register or LS line. */
#include "spu_context.h"
#include "spu_interp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(_MSC_VER)
#  include <intrin.h>
#else
#  include <x86intrin.h>
#endif

#if defined(_MSC_VER)
#  define PV_TLS __declspec(thread)
#else
#  define PV_TLS __thread
#endif

static int g_pv_every = -1;
static int g_native = -1;
static unsigned long long g_nt_calls, g_nt_bail1, g_nt_bail3, g_nt_halt;
static PV_TLS int t_in;
static PV_TLS unsigned long long t_nt_calls;   /* this thread's native calls not yet in g_nt_calls */
static PV_TLS uintptr_t t_in_sp;   /* host frame of the hook call that set t_in */
static PV_TLS spu_context* t_sh;
static PV_TLS uint8_t* t_ls;

#define PV_N 4096
typedef struct { void (*fn)(spu_context*); unsigned addr; unsigned long long calls, checked, bad, impure, steps, bn, bl, cn, cl; int reported, img; } pv_slot;
static pv_slot g_slot[PV_N];
static unsigned long long g_checked, g_bad, g_impure, g_steps;
static unsigned long long g_ev_checked, g_ev_events, g_ev_bad, g_ev_abandoned, g_ev_isteps, g_ev_icyc, g_ev_rcyc, g_ev_longjmp;

static pv_slot* slot_of(void (*fn)(spu_context*), unsigned addr)
{
    unsigned h = ((unsigned)(addr >> 2) * 2654435761u) >> 20;   /* 12 bits */
    for (int p = 0; p < 64; p++, h = (h + 1) & (PV_N - 1)) {
        pv_slot* s = &g_slot[h];
        if (s->fn == fn) return s;
        if (!s->fn) {
            void (*none)(spu_context*) = 0;
            if (__atomic_compare_exchange_n(&s->fn, &none, fn, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) { s->addr = addr; return s; }
            if (s->fn == fn) return s;
        }
    }
    return 0;
}

static unsigned long long pl_sum(int what);   /* the lean hook's per-thread counts, added up: 0 calls, 1 left in the root */
static void pl_report(void);
static unsigned long long g_nt_fine; unsigned long long hs_phys_native_calls(void) { return __atomic_load_n(&g_nt_fine, __ATOMIC_RELAXED) + pl_sum(0); }   /* in steps of 256 a thread (hs_longwait.cpp) */
static int g_baillog = -1;
static void bail_report(void);
static void report(void)
{
    static time_t last_t;
    const time_t now = time(NULL);
    if (now - last_t < 5) return;
    last_t = now;
    unsigned long long fns = 0, fns_ok = 0;
    for (int i = 0; i < PV_N; i++) if (g_slot[i].fn) { fns++; if (g_slot[i].checked) fns_ok++; }
    fprintf(stderr, "[phys-verify] checked %llu calls (%llu SPU instructions) in %llu of %llu functions: %llu MISMATCH, %llu impure skipped\n",
            g_checked, g_steps, fns_ok, fns, g_bad, g_impure);
    if (g_native)
        fprintf(stderr, "[phys-native] %llu native calls: %llu left the tree in the root, %llu inside a callee (interpreted), %llu stopped\n",
                g_nt_calls + pl_sum(0), g_nt_bail1 + pl_sum(1), g_nt_bail3, g_nt_halt);
    pl_report();
    if (g_baillog > 0) bail_report();
    if (g_pv_every && g_native >= 2)
        fprintf(stderr, "[phys-verify] channel-using trees: %llu calls checked op by op (%llu ops), %llu MISMATCH, %llu left the tree (not checked)\n",
                g_ev_checked, g_ev_events, g_ev_bad, g_ev_abandoned);
        fprintf(stderr, "[phys-verify]   between ops: interpreter %llu insns in %.0f Mcycles, compare+copy %.0f Mcycles; %llu checks ended by a task's longjmp\n",
                g_ev_isteps, g_ev_icyc / 1e6, g_ev_rcyc / 1e6, g_ev_longjmp);
    if (g_native == 3) {
        double tn = 0, tl = 0; unsigned long long nn = 0, nl = 0;
        for (int i = 0; i < PV_N; i++) { const pv_slot* b = &g_slot[i];
            if (!b->fn || !b->bn || !b->bl) continue;
            /* each root's lifted mean x its native calls: the lifted time of the same calls */
            tn += (double)b->cn; tl += (double)b->cl / b->bl * b->bn; nn += b->bn; nl += b->bl; }
        fprintf(stderr, "[phys-bench] roots: native %.0f Mcycles vs lifted %.0f Mcycles for the same calls (%.2fx), %llu / %llu calls\n",
                tn / 1e6, tl / 1e6, tn > 0 ? tl / tn : 0, nn, nl);
        static int kb;
        if (++kb % 6 == 0) {
            static int ix[PV_N]; double w[PV_N]; int m = 0;
            for (int i = 0; i < PV_N; i++) if (g_slot[i].fn && g_slot[i].bn && g_slot[i].bl) { ix[m] = i; w[m] = (double)g_slot[i].cl / g_slot[i].bl * g_slot[i].bn; m++; }
            for (int i = 0; i < m; i++) for (int j = i + 1; j < m; j++) if (w[j] > w[i]) { double t = w[i]; w[i] = w[j]; w[j] = t; int u = ix[i]; ix[i] = ix[j]; ix[j] = u; }
            for (int i = 0; i < m && i < 25; i++) { const pv_slot* b = &g_slot[ix[i]];
                fprintf(stderr, "[phys-bench]   img %d fn 0x%05X calls %llu native %.0f lifted %.0f cycles/call (%.2fx)\n", b->img, b->addr, b->bn + b->bl,
                        (double)b->cn / b->bn, (double)b->cl / b->bl, ((double)b->cl / b->bl) / ((double)b->cn / b->bn)); }
        }
    }
    /* every 30 s: the functions by estimated SPU instructions (mean per checked
     * call, inclusive of callees, x all calls); impure = calls refused */
    static int k;
    if (++k % 6) return;
    static int idx[PV_N]; int m = 0;
    for (int i = 0; i < PV_N; i++) if (g_slot[i].fn) idx[m++] = i;
    double est[PV_N];
    for (int i = 0; i < m; i++) { const pv_slot* s = &g_slot[idx[i]];
        est[i] = s->checked ? (double)s->steps / (double)s->checked * (double)s->calls : 0; }
    for (int i = 0; i < m; i++) for (int j = i + 1; j < m; j++) if (est[j] > est[i]) {
        double t = est[i]; est[i] = est[j]; est[j] = t; int u = idx[i]; idx[i] = idx[j]; idx[j] = u; }
    for (int i = 0; i < m && i < 40; i++) { const pv_slot* s = &g_slot[idx[i]];
        fprintf(stderr, "[phys-verify]   img %d fn 0x%05X calls %llu checked %llu impure %llu mean %.0f insns est %.0fM bad %llu\n",
                s->img, s->addr, s->calls, s->checked, s->impure, s->checked ? (double)s->steps / s->checked : 0, est[i] / 1e6, s->bad); }
}

/* ---- native trees (scripts/spu_native_tree.py), HS_PHYS_NATIVE=1 ---- */
typedef struct { void (*lifted)(spu_context*); int (*native)(spu_context*); unsigned addr; int pure; } hs_nt_entry;
#define NT_N 4096
/* calls / b3 / off: a root whose tree keeps leaving inside a callee (rc 3) is demoted to
 * the lift. That exit is exact (the interpreter finishes the call) but slow, and the
 * lift computes the same result: the choice changes the speed only. */
static struct { void (*lifted)(spu_context*); int (*native)(spu_context*); int pure; unsigned addr;
                unsigned long long calls, b3; int off; } g_nt[NT_N];
static PV_TLS int t_nt_idx = -1;
/* ---- HS_PHYS_HOOK_LEAN=1 (2026-12-25, docs/perf_backlog.md row 8, candidate 1) ----
 * The hook runs in front of every call of a Havok function. For each native call it used to bump g_nt[].calls, a line
 * every task thread writes, and to look up about a dozen thread-locals (each a function call on the PS5). The lean way does
 * the same pick from a table nobody writes in play (g_pl: the lift and its pure tree, same place as in g_nt), counts in a
 * block of the thread's own (added up when a line is printed, or when a tree leaves inside a callee and the demotion rule
 * needs the total) and finds that block through the context (SPU_TS). It only applies with HS_PHYS_NATIVE=1 and no
 * checking; then nothing else the old way keeps (t_in, the op-by-op state, the last root) is ever read.
 * HS_PHYS_VERIFY=N with it: every pick is made both ways and compared, and every native call, the checked ones too, goes
 * through the lean runner. HS_PHYS_HOOK_AB=S: S seconds each way ("[phys-hook] lean on|off"). HS_PHYS_HOOK_COUNT=1: the
 * twelve most called trees at every report. The game sees nothing of any of it. */
typedef struct { unsigned long long calls, left; uint32_t n[NT_N]; } pl_cnt;
typedef struct { unsigned icall; pl_cnt* c; } pl_tls;
static PV_TLS pl_tls t_pl = { ~0u, 0 };
#define PV_TS_PL 18   /* SPU_TS slot: 0 to 16 spu_context.h, 17 spu_tprobe.h, 20 exist */
static struct { void (*lifted)(spu_context*); int (*native)(spu_context*); } g_pl[NT_N];   /* native 0: no tree, not a pure one, or demoted */
static int g_pl_set = -1;     /* the setting */
static int g_pl_on;           /* 1: the lean way answers now */
static int g_pl_check;        /* HS_PHYS_VERIFY and lean together */
static unsigned long long g_pl_picks, g_pl_bad;
#define PL_THREADS 256
static pl_cnt* g_pl_thr[PL_THREADS]; static int g_pl_nthr;
static pl_cnt* pl_new(void)
{
    const int i = __atomic_fetch_add(&g_pl_nthr, 1, __ATOMIC_ACQ_REL);
    if (i >= PL_THREADS) return __atomic_load_n(&g_pl_thr[PL_THREADS - 1], __ATOMIC_ACQUIRE);   /* shared by the rest: their counts blur, nothing else */
    pl_cnt* c = (pl_cnt*)calloc(1, sizeof *c + 128);
    if (c) c = (pl_cnt*)(((uintptr_t)c + 63) & ~(uintptr_t)63);
    __atomic_store_n(&g_pl_thr[i], c, __ATOMIC_RELEASE);
    return c;
}
static unsigned long long pl_sum(int what)
{
    unsigned long long s = 0;
    for (int i = 0; i < PL_THREADS; i++) { const pl_cnt* c = __atomic_load_n(&g_pl_thr[i], __ATOMIC_ACQUIRE); if (c) s += what ? c->left : c->calls; }
    return s;
}
static unsigned long long pl_sum_root(int h)
{
    unsigned long long s = 0;
    for (int i = 0; i < PL_THREADS; i++) { const pl_cnt* c = __atomic_load_n(&g_pl_thr[i], __ATOMIC_ACQUIRE); if (c) s += c->n[h]; }
    return s;
}
static int g_nt_count;
static unsigned nt_hash(void (*fn)(spu_context*)) { return (unsigned)(((uintptr_t)fn >> 4) * 2654435761u) >> 20; }
void hs_nt_register(const hs_nt_entry* t, int n, const char* image)
{
    for (int i = 0; i < n; i++) {
        unsigned h = nt_hash(t[i].lifted);
        while (g_nt[h].lifted) h = (h + 1) & (NT_N - 1);
        g_nt[h].lifted = t[i].lifted; g_nt[h].native = t[i].native; g_nt[h].pure = t[i].pure; g_nt[h].addr = t[i].addr; g_nt_count++;
        g_pl[h].lifted = t[i].lifted; g_pl[h].native = t[i].pure ? t[i].native : 0;
    }
    (void)image;
}
static void pl_report(void)
{
    if (g_pl_set <= 0) return;
    if (g_pl_check) fprintf(stderr, "[phys-hook] %llu picks made both ways, %llu DIFFERENT\n", g_pl_picks, g_pl_bad);
    static int cnt = -1; if (cnt < 0) { const char* e = getenv("HS_PHYS_HOOK_COUNT"); cnt = e && *e == '1'; }
    if (!cnt) return;
    int ix[12], k = 0; unsigned long long w[12];
    for (int h = 0; h < NT_N; h++) {
        if (!g_nt[h].lifted) continue;
        const unsigned long long v = g_nt[h].calls + pl_sum_root(h);
        if (!v || (k == 12 && v <= w[11])) continue;
        int j = k < 12 ? k++ : 11;
        for (; j > 0 && w[j - 1] < v; j--) { w[j] = w[j - 1]; ix[j] = ix[j - 1]; }
        w[j] = v; ix[j] = h;
    }
    fprintf(stderr, "[phys-hook] most called:");
    for (int j = 0; j < k; j++) fprintf(stderr, " %05X %llu%s", g_nt[ix[j]].addr, w[j], g_nt[ix[j]].off ? " (lift)" : "");
    fprintf(stderr, "\n");
}
static inline int pl_pick(void (*fn)(spu_context*))   /* the place of fn's native tree, or -1 */
{
    for (unsigned h = nt_hash(fn), p = 0; p < NT_N; p++, h = (h + 1) & (NT_N - 1)) {
        if (g_pl[h].lifted == fn) return g_pl[h].native ? (int)h : -1;
        if (!g_pl[h].lifted) return -1;
    }
    return -1;
}
static PV_TLS int nt_pure_last;
static int (*nt_of(void (*fn)(spu_context*)))(spu_context*)
{
    for (unsigned h = nt_hash(fn), p = 0; p < NT_N; p++, h = (h + 1) & (NT_N - 1)) {
        if (g_nt[h].lifted == fn) {
            nt_pure_last = g_nt[h].pure;
            /* 1 (the default): only the pure trees, the ones the interpreter check covers */
            if ((g_native == 1 && !g_nt[h].pure) || g_nt[h].off) return 0;
            t_nt_idx = (int)h;
            __atomic_fetch_add(&g_nt[h].calls, 1, __ATOMIC_RELAXED);
            return g_nt[h].native;
        }
        if (!g_nt[h].lifted) return 0;
    }
    return 0;
}

/* run a native tree for a call whose return address is ret: on return the
 * context is exactly as the lifted function leaves it, pc = ret */
/* ---- event-stepped check of channel-using trees (HS_PHYS_VERIFY with HS_PHYS_NATIVE=2) ----
 * The tree runs for real; a copy of the context, taken at the call, is interpreted in lockstep:
 * at each channel op or host call of the tree (hs_nt_ev_pre) the interpreter runs to the same
 * op, and all 128 registers and the whole local store must be equal there. Then the real op
 * runs, and its effects -- the value read, a DMA into local store, a lifted callee's work -- are
 * copied into the interpreted copy (hs_nt_ev_post). At the return, the final state is compared
 * as for a pure call. What is checked is everything the tree computes between the ops. */
PV_TLS int hs_nt_ev;
static PV_TLS int t_ev_kind, t_ev_rt, t_ev_fail;
static PV_TLS unsigned t_ev_ch, t_ev_gen;
/* HS_PHYS_EV_LS=<n> (default 256): compare the whole local store at every n-th op (and at the
 * return); the registers at every op. Only an MFC command (channel 21: the DMA, the lock-line
 * get/put) or a host call can change local store behind the tree's back, so only those copy it
 * into the interpreted copy. A whole Havok task is one call that may never return (its loop
 * takes the next workload), so the cost per op decides how much of it gets checked. */
static int ev_ls_every(void)
{
    static int v = -1;
    if (v < 0) { const char* e = getenv("HS_PHYS_EV_LS"); v = e ? atoi(e) : 256; if (v < 1) v = 1; }
    return v;
}
static int pv_cmp_regs(const spu_context* a, const spu_context* b, int* bad_reg)
{
    *bad_reg = -1;
    for (int r = 0; r < 128; r++)
        if (memcmp(&a->gpr[r], &b->gpr[r], 16)) { *bad_reg = r; return 1; }
    return 0;
}
static PV_TLS unsigned t_ev_ret, t_ev_addr, t_ev_n;
static PV_TLS uint64_t t_ev_steps;
static int pv_cmp(const spu_context* a, const uint8_t* als, const spu_context* b, const uint8_t* bls, int* bad_reg, uint32_t* bad_ls)
{
    *bad_reg = -1; *bad_ls = 0xFFFFFFFFu;
    for (int r = 0; r < 128; r++)
        if (memcmp(&a->gpr[r], &b->gpr[r], 16)) { *bad_reg = r; break; }
    if (memcmp(als, bls, SPU_LS_SIZE))
        for (uint32_t x = 0; x < SPU_LS_SIZE; x += 16)
            if (memcmp(als + x, bls + x, 16)) { *bad_ls = x; break; }
    return *bad_reg >= 0 || *bad_ls != 0xFFFFFFFFu;
}
static void ev_fail(const spu_context* ctx, const char* why, int bad_reg, uint32_t bad_ls)
{
    t_ev_fail = 1;
    hs_nt_ev = 0;
    const unsigned long long k = __atomic_add_fetch(&g_ev_bad, 1, __ATOMIC_RELAXED);
    if (k > 20) return;
    fprintf(stderr, "[phys-verify] MISMATCH (events) fn 0x%05X img %d at event %u (%s, kind %d) after %llu insns:",
            t_ev_addr, ctx->image_id, t_ev_n, why, t_ev_kind, (unsigned long long)t_ev_steps);
    if (bad_reg >= 0)
        fprintf(stderr, " r%d real %08X %08X %08X %08X interp %08X %08X %08X %08X;", bad_reg,
                ctx->gpr[bad_reg]._u32[0], ctx->gpr[bad_reg]._u32[1], ctx->gpr[bad_reg]._u32[2], ctx->gpr[bad_reg]._u32[3],
                t_sh->gpr[bad_reg]._u32[0], t_sh->gpr[bad_reg]._u32[1], t_sh->gpr[bad_reg]._u32[2], t_sh->gpr[bad_reg]._u32[3]);
    if (bad_ls != 0xFFFFFFFFu) {
        fprintf(stderr, " LS 0x%05X real", bad_ls);
        for (int i = 0; i < 16; i++) fprintf(stderr, "%s%02X", i % 4 ? "" : " ", ctx->ls[bad_ls + i]);
        fprintf(stderr, " interp");
        for (int i = 0; i < 16; i++) fprintf(stderr, "%s%02X", i % 4 ? "" : " ", t_ls[bad_ls + i]);
    }
    fprintf(stderr, " interp pc 0x%05X\n", t_sh->pc);
}
/* kind 1 wrch / 2 rdch / 3 rchcnt: a = channel; kind 4 host call: a = target, b = return address */
void hs_nt_ev_pre(spu_context* ctx, int kind, unsigned a, unsigned b)
{
    if (!hs_nt_ev) return;
    int ch = -1, rt = -1; uint64_t st = 0;
    t_ev_kind = kind; t_ev_n++;
    const unsigned long long c0 = __rdtsc();
    const int r = spu_interp_to_event(t_sh, kind, kind == 4 ? b : 0, 0, 50000000ull, &st, &ch, &rt);
    const unsigned long long c1 = __rdtsc();
    __atomic_fetch_add(&g_ev_isteps, st, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_ev_icyc, c1 - c0, __ATOMIC_RELAXED);
    t_ev_steps += st;
    if (r != 1) { ev_fail(ctx, r < 0 ? "interpreter reached another event" : "interpreter refused / ran out", -1, 0xFFFFFFFFu); return; }
    if (kind < 4 && (unsigned)ch != a) { ev_fail(ctx, "other channel", -1, 0xFFFFFFFFu); return; }
    if (kind == 4 && (t_sh->pc & 0x3FFFCu) != (a & 0x3FFFCu)) { ev_fail(ctx, "other call target", -1, 0xFFFFFFFFu); return; }
    int bad_reg; uint32_t bad_ls = 0xFFFFFFFFu;
    if ((t_ev_n % (unsigned)ev_ls_every()) == 0) {
        if (pv_cmp(ctx, ctx->ls, t_sh, t_ls, &bad_reg, &bad_ls)) { ev_fail(ctx, "state before the op", bad_reg, bad_ls); return; }
    } else if (pv_cmp_regs(ctx, t_sh, &bad_reg)) { ev_fail(ctx, "registers before the op", bad_reg, bad_ls); return; }
    t_ev_rt = rt; t_ev_ret = b & 0x3FFFCu; t_ev_ch = a;
    __atomic_fetch_add(&g_ev_rcyc, __rdtsc() - c1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_ev_events, 1, __ATOMIC_RELAXED);
}
void hs_nt_ev_post(spu_context* ctx, const u128* v)
{
    if (!hs_nt_ev) return;
    switch (t_ev_kind) {
    case 1: t_sh->pc += 4; if (t_ev_ch == 21u) memcpy(t_ls, ctx->ls, SPU_LS_SIZE); break;
    case 2: t_sh->gpr[t_ev_rt] = *v; t_sh->pc += 4; if (t_ev_ch == 24u || t_ev_ch == 27u) memcpy(t_ls, ctx->ls, SPU_LS_SIZE); break;   /* tag / atomic status: a DMA may complete there */
    case 3: t_sh->gpr[t_ev_rt] = *v; t_sh->pc += 4; break;
    case 4: memcpy(t_sh->gpr, ctx->gpr, sizeof t_sh->gpr); t_sh->pc = t_ev_ret; memcpy(t_ls, ctx->ls, SPU_LS_SIZE); break;
    }
}
static PV_TLS int t_last_rc;

/* HS_PHYS_BAILLOG=1: count the bail-outs by (root, where it left, how), listed every 5 s */
static PV_TLS unsigned t_root;
#define BL_N 4096
static struct { unsigned key_root, key_pc; int rc; unsigned long long n; } g_bl[BL_N];
static void bail_note(unsigned root, unsigned pc, int rc)
{
    unsigned h = ((root * 2654435761u) ^ (pc * 40503u) ^ (unsigned)rc) & (BL_N - 1);
    for (int p = 0; p < 64; p++, h = (h + 1) & (BL_N - 1)) {
        if (g_bl[h].n && g_bl[h].key_root == root && g_bl[h].key_pc == pc && g_bl[h].rc == rc) { __atomic_fetch_add(&g_bl[h].n, 1, __ATOMIC_RELAXED); return; }
        if (!g_bl[h].n) { g_bl[h].key_root = root; g_bl[h].key_pc = pc; g_bl[h].rc = rc; __atomic_store_n(&g_bl[h].n, 1, __ATOMIC_RELEASE); return; }
    }
}
static void bail_report(void)
{
    int idx[40], k = 0;
    for (int i = 0; i < BL_N; i++) {
        if (!g_bl[i].n) continue;
        int j = k < 40 ? k++ : 39;
        if (j == 39 && k == 40 && g_bl[idx[39]].n >= g_bl[i].n) continue;
        idx[j] = i;
        while (j > 0 && g_bl[idx[j - 1]].n < g_bl[idx[j]].n) { int t = idx[j]; idx[j] = idx[j - 1]; idx[j - 1] = t; j--; }
    }
    for (int j = 0; j < k; j++)
        fprintf(stderr, "[phys-bail] root 0x%05X left at 0x%05X rc %d: %llu\n", g_bl[idx[j]].key_root, g_bl[idx[j]].key_pc, g_bl[idx[j]].rc, g_bl[idx[j]].n);
}
/* a native tree did not run to its return (rc 1, 2, 3): the exact way on. left: the caller's own count of rc 1, or 0 */
static void __attribute__((noinline)) nt_left(spu_context* ctx, int rc, uint32_t ret, uint32_t sp, int idx, unsigned long long* left)
{
    if (rc == 1) {          /* left the tree in the root's own code: the lift goes on from pc */
        if (!left) __atomic_fetch_add(&g_nt_bail1, 1, __ATOMIC_RELAXED); else (*left)++;
        g_spu_trampoline_fn = spu_indirect_branch;
        spu_drain_call(ctx, ret);
        return;
    }
    if (rc == 3) {          /* left it inside a callee: interpret to the root's return */
        __atomic_fetch_add(&g_nt_bail3, 1, __ATOMIC_RELAXED);
        /* (Resuming the lift there instead hung the game, 12-06: a return point inside
         * a lifted function is not an entry the drain can resume at.) */
        if (idx >= 0) {
            const int h = idx;
            const unsigned long long b = __atomic_add_fetch(&g_nt[h].b3, 1, __ATOMIC_RELAXED);
            const unsigned long long c = __atomic_load_n(&g_nt[h].calls, __ATOMIC_RELAXED) + pl_sum_root(h);
            /* HS_PHYS_DEMOTE_PCT (default 1): over that share of its calls after 256 */
            static int s_pct = -1;
            if (s_pct < 0) { const char* e = getenv("HS_PHYS_DEMOTE_PCT"); s_pct = e ? atoi(e) : 1; }
            if (s_pct > 0 && c >= 256 && b * 100 > c * (unsigned long long)s_pct && !g_nt[h].off) {
                g_nt[h].off = 1; __atomic_store_n(&g_pl[h].native, (int (*)(spu_context*))0, __ATOMIC_RELEASE);
                fprintf(stderr, "[phys-native] root 0x%05X back to the lift: left inside a callee %llu of %llu calls\n",
                        g_nt[h].addr, b, c);
            }
        }
        spu_interp_finish(ctx, ret, sp);
        return;
    }
    __atomic_fetch_add(&g_nt_halt, 1, __ATOMIC_RELAXED);   /* 2: stopped / halted */
}
static void run_native(spu_context* ctx, int (*nt)(spu_context*), uint32_t ret)
{
    const uint32_t sp = ctx->gpr[1]._u32[0];
    const int rc = nt(ctx);
    t_last_rc = rc;
    if (rc && hs_nt_ev) {
        /* the lift / the interpreter goes on: nothing more to step. An op-by-op check is over
         * here, so let the roots the lift calls from now on take the hook again (t_in): a Havok
         * task's root is its whole work loop, and after a bail it never returns, which left
         * every later call of that thread unhooked -- unchecked and not native (pitev1/2, 12-06) */
        hs_nt_ev = 0;
        t_in = 0;
        t_ev_gen++;
    }
    if (__builtin_expect(g_baillog != 0, 0) && rc) {
        if (g_baillog < 0) { const char* e = getenv("HS_PHYS_BAILLOG"); g_baillog = e && *e == '1'; }
        if (g_baillog) bail_note(t_root, ctx->pc & 0x3FFFCu, rc);
    }
    t_nt_calls++;   /* per thread, added to g_nt_calls by run_native_r every 64 K calls */
    if (!(t_nt_calls & 0xFFu)) __atomic_fetch_add(&g_nt_fine, 256, __ATOMIC_RELAXED);
    if (rc == 0) { ctx->pc = ret; return; }
    nt_left(ctx, rc, ret, sp, t_nt_idx, 0);
}
/* Flight 111 (docs/ps3_expert_plan.md section 6, S1): report() read the clock (time(NULL), a
 * system call on the PS5) after every native call -- ~9,300 a frame, about 45% of the Havok
 * task threads' busy time in flight 109 -- and every call bumped g_nt_calls, one cache line
 * shared by all task threads. Now each thread counts on its own and looks at the clock (and
 * folds its count in) once every 65,536 calls. Not game state: the game sees nothing.
 * HS_PHYS_REPORT_EACH=1 restores the per-call report. */
static int g_report_each = -1;
static void run_native_r(spu_context* ctx, int (*nt)(spu_context*), uint32_t ret)
{
    run_native(ctx, nt, ret);
    if (__builtin_expect(g_report_each < 0, 0)) { const char* e = getenv("HS_PHYS_REPORT_EACH"); g_report_each = e && *e == '1'; }
    if (g_report_each || (t_nt_calls & 0xFFFFu) == 0) {
        __atomic_fetch_add(&g_nt_calls, t_nt_calls, __ATOMIC_RELAXED);
        t_nt_calls = 0;
        report();
    }
}

/* the lean hook's run: what run_native_r does for a pure tree, without its thread-locals */
static inline void pl_run(spu_context* ctx, int h, int (*nt)(spu_context*), uint32_t ret, pl_tls* t)
{
    const uint32_t sp = ctx->gpr[1]._u32[0];
    pl_cnt* c = t->c;
    unsigned long long k = 1;
    if (__builtin_expect(!c, 0)) c = t->c = pl_new();
    if (__builtin_expect(c != 0, 1)) { c->n[h]++; k = ++c->calls; }
    const int rc = nt(ctx);
    if (__builtin_expect(rc == 0, 1)) ctx->pc = ret;
    else {
        if (__builtin_expect(g_baillog != 0, 0)) {
            if (g_baillog < 0) { const char* e = getenv("HS_PHYS_BAILLOG"); g_baillog = e && *e == '1'; }
            if (g_baillog) bail_note(g_nt[h].addr, ctx->pc & 0x3FFFCu, rc);
        }
        nt_left(ctx, rc, ret, sp, h, c ? &c->left : 0);
    }
    if (__builtin_expect((k & 0xFFFFu) == 0, 0)) report();
}
/* one way or the other to this thread's announced target and counts: the same memory */
#define PL_OF(ctx) (__builtin_expect(__atomic_load_n(&g_pl_on, __ATOMIC_RELAXED), 1) ? SPU_TS(ctx, PV_TS_PL, t_pl) : &t_pl)

/* Roots that are not direct call targets (chunks no branch reaches) take the hook only when they
 * were entered as the target of an indirect call: the lift's indirect calls announce their target
 * (hs_pv_icall, put in by spu_verify_hooks.py / spu_native_tree.py). Entered any other way --
 * a jump-table case, a resume point -- they run as the lift does. */
void hs_pv_icall(unsigned tg) { t_pl.icall = tg & 0x3FFFCu; }
void hs_pv_icall_c(spu_context* ctx, unsigned tg) { PL_OF(ctx)->icall = tg & 0x3FFFCu; }
/* HS_PHYS_HOOK_AB: the turns. A thread of its own, so nothing in the hook looks at a clock */
#if defined(_WIN32)
#  include <process.h>
__declspec(dllimport) void __stdcall Sleep(unsigned long);
#else
#  include <pthread.h>
#  include <unistd.h>
#endif
static int g_pl_ab;
static void pl_turns(void)
{
    /* HS_PHYS_HOOK_TURNS=<digits>, each a turn: 1 the lean hook, +2 the short way through an indirect branch (SPU_IB_LEAN=1). "10" by default */
    extern int g_spu_ib_lean; const char* w = getenv("HS_PHYS_HOOK_TURNS"); if (!w || !*w) w = "10";
    const char* const ib = getenv("SPU_IB_LEAN"); const int ib_ok = ib && atoi(ib) == 1;
    for (const char* q = w;; q = q[1] ? q + 1 : w) {
        const int on = *q & 1, sh = *q >> 1 & 1;
        __atomic_store_n(&g_pl_on, on, __ATOMIC_RELAXED);
        if (ib_ok && __atomic_load_n(&g_spu_ib_lean, __ATOMIC_RELAXED) >= 0) __atomic_store_n(&g_spu_ib_lean, sh, __ATOMIC_RELAXED);
        { extern void spu_tp_turn(const char*); static char was[8]; spu_tp_turn(was[0] ? was : 0); was[0] = *q; was[1] = 0; }      /* SPU_TASK_PROBE=1: the ended turn's task work */
        fprintf(stderr, "[phys-hook] turn %c: lean %s, short branch %s\n", *q, on ? "on" : "off", ib_ok && sh ? "on" : "off");
#if defined(_WIN32)
        Sleep((unsigned long)g_pl_ab * 1000ul);
#else
        sleep((unsigned)g_pl_ab);
#endif
    }
}
#if defined(_WIN32)
static void __cdecl pl_turns_thread(void* a) { (void)a; pl_turns(); }
#else
static void* pl_turns_thread(void* a) { (void)a; pl_turns(); return 0; }
#endif
static void pl_init(void)   /* by whichever threads come first: one does it */
{
    static int once; int none = 0;
    if (!__atomic_compare_exchange_n(&once, &none, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    const char* e = getenv("HS_PHYS_HOOK_LEAN"); int v = e ? atoi(e) : 0;
    if (v && g_native != 1) { fprintf(stderr, "[phys-hook] HS_PHYS_HOOK_LEAN needs HS_PHYS_NATIVE=1: off\n"); v = 0; }
    g_pl_set = v > 0; g_pl_check = v > 0 && g_pv_every > 0;
    e = getenv("HS_PHYS_HOOK_AB"); g_pl_ab = v > 0 && !g_pl_check && e ? atoi(e) : 0;
    if (!v) return;
    fprintf(stderr, "[phys-hook] HS_PHYS_HOOK_LEAN=1: %s\n", g_pl_check ? "with HS_PHYS_VERIFY, every pick made both ways" : g_pl_ab > 0 ? "in turns" : "on");
    if (g_pl_ab > 0) {
#if defined(_WIN32)
        _beginthread(pl_turns_thread, 0, 0);
#else
        pthread_t t; if (!pthread_create(&t, 0, pl_turns_thread, 0)) pthread_detach(t);
#endif
    } else if (!g_pl_check) __atomic_store_n(&g_pl_on, 1, __ATOMIC_RELAXED);
}
int hs_pv_hook(spu_context* ctx, void (*fn)(spu_context*), unsigned addr);
int hs_pv_hook_ind(spu_context* ctx, void (*fn)(spu_context*), unsigned addr)
{
    pl_tls* const t = PL_OF(ctx);
    if (t->icall != addr) return 0;
    t->icall = ~0u;
    return hs_pv_hook(ctx, fn, addr);
}
int hs_pv_hook(spu_context* ctx, void (*fn)(spu_context*), unsigned addr)
{
    if (__atomic_load_n(&g_pl_on, __ATOMIC_RELAXED)) {
        const uint32_t ret = ctx->gpr[0]._u32[0] & 0x3FFFCu;
        if (!ctx->host_depth || (ctx->drain_ret_pc & 0x3FFFCu) != ret) return 0;
        const int h = pl_pick(fn);
        if (h < 0) return 0;
        int (*nt)(spu_context*) = __atomic_load_n(&g_pl[h].native, __ATOMIC_RELAXED);
        if (!nt) return 0;
        pl_run(ctx, h, nt, ret, SPU_TS(ctx, PV_TS_PL, t_pl));
        return 1;
    }
    if (__builtin_expect(g_pv_every == 0 && g_native == 0, 1)) return 0;
    if (g_pv_every < 0 || g_native < 0) {
        const char* e = getenv("HS_PHYS_VERIFY"); g_pv_every = e ? atoi(e) : 0; if (g_pv_every < 0) g_pv_every = 0;
        e = getenv("HS_PHYS_NATIVE"); g_native = e ? atoi(e) : (g_nt_count ? 1 : 0);   /* on by default where trees are built in */
        if (g_native) fprintf(stderr, "[phys-native] HS_PHYS_NATIVE=%d: %d native trees registered\n", g_native, g_nt_count);
        pl_init();
        if (!g_pv_every && !g_native) return 0;
    }
    if (t_in) {
        /* A Havok task ends with a longjmp back to its runner, straight out of whatever the
         * hook was checking: t_in was never cleared, and every later call on that thread ran
         * unhooked (pitev3, 12-06: 33 calls hooked in 140k tasks). A hook call whose host
         * frame is not below the one that set t_in runs after that frame is gone: drop the stale
         * check. (ctx->host_depth was the first test: a tail branch keeps the depth, so it
         * dropped live checks and froze the game, pitv1n1.) */
        if ((uintptr_t)__builtin_frame_address(0) < t_in_sp) return 0;
        t_in = 0;
        if (hs_nt_ev) { hs_nt_ev = 0; __atomic_fetch_add(&g_ev_longjmp, 1, __ATOMIC_RELAXED); }
        t_ev_gen++;
    }
    t_root = addr;
    const uint32_t ret = ctx->gpr[0]._u32[0] & 0x3FFFCu;
    if (!ctx->host_depth || (ctx->drain_ret_pc & 0x3FFFCu) != ret) return 0;
    int (*nt)(spu_context*) = g_native ? nt_of(fn) : 0;
    if (g_native == 3 && nt && !nt_pure_last) { run_native_r(ctx, nt, ret); return 1; }   /* bench times pure trees only */
    if (g_native == 3 && nt) {
        /* bench: alternate native / lifted per call of each root, cycles each way */
        pv_slot* b = slot_of(fn, addr);
        if (!b) return 0;
        if (!b->img) b->img = ctx->image_id;
        const unsigned long long k = __atomic_fetch_add(&b->calls, 1, __ATOMIC_RELAXED);
        t_in = 1; t_in_sp = (uintptr_t)__builtin_frame_address(0);
        const unsigned long long t0 = __rdtsc();
        if (k & 1) { fn(ctx); spu_drain_call(ctx, ret); }
        else run_native(ctx, nt, ret);
        const unsigned long long dt = __rdtsc() - t0;
        t_in = 0;
        if (k & 1) { __atomic_fetch_add(&b->bl, 1, __ATOMIC_RELAXED); __atomic_fetch_add(&b->cl, dt, __ATOMIC_RELAXED); }
        else { __atomic_fetch_add(&b->bn, 1, __ATOMIC_RELAXED); __atomic_fetch_add(&b->cn, dt, __ATOMIC_RELAXED); }
        report();
        return 1;
    }
    if (!g_pv_every) {
        if (!nt) return 0;
        run_native_r(ctx, nt, ret);
        return 1;
    }
    int lean = -1;
    if (g_pl_check) {
        lean = pl_pick(fn);
        const unsigned long long pk = __atomic_add_fetch(&g_pl_picks, 1, __ATOMIC_RELAXED);
        { static int st = -1; if (st < 0) { const char* e = getenv("HS_PHYS_HOOK_SELFTEST"); st = e && *e == '1'; }
          if (st && pk % 100000 == 0) lean = lean >= 0 ? -1 : lean; }   /* must be reported as DIFFERENT where there is a tree */
        /* the old pick answers 0 for a demoted root too; a demotion on another thread between the two is no difference */
        if ((lean >= 0 ? g_pl[lean].native : 0) != nt && !(lean < 0 ? g_nt[t_nt_idx >= 0 ? t_nt_idx : 0].off : g_nt[lean].off)) {
            if (__atomic_fetch_add(&g_pl_bad, 1, __ATOMIC_RELAXED) < 20) fprintf(stderr, "[phys-hook] DIFFERENT pick for 0x%05X (img %d)\n", addr, ctx->image_id);
            lean = -1;
        }
        if (lean >= 0 && nt) __atomic_fetch_sub(&g_nt[lean].calls, 1, __ATOMIC_RELAXED);   /* the lean runner counts it */
    }
#define PV_RUN_R() do { if (lean >= 0) pl_run(ctx, lean, nt, ret, SPU_TS(ctx, PV_TS_PL, t_pl)); else run_native_r(ctx, nt, ret); } while (0)
    pv_slot* s = slot_of(fn, addr);
    if (!s) return 0;
    if (!s->img) s->img = ctx->image_id;
    const unsigned long long n = __atomic_fetch_add(&s->calls, 1, __ATOMIC_RELAXED);
    int sample = !(n >= 16 && n % (unsigned long long)g_pv_every) && !(s->impure > 64 && !s->checked);
    if (!sample) {
        if (!nt) return 0;
        PV_RUN_R();
        return 1;
    }
    if (!t_sh) { t_sh = (spu_context*)malloc(sizeof *t_sh); t_ls = (uint8_t*)malloc(SPU_LS_SIZE); if (!t_sh || !t_ls) return 0; }
    memcpy(t_sh, ctx, sizeof *t_sh);
    memcpy(t_ls, ctx->ls, SPU_LS_SIZE);
    t_sh->ls = t_ls;
    t_sh->pc = addr;
    uint64_t steps = 0;
    if (nt && !nt_pure_last) {
        /* a channel-using tree (HS_PHYS_NATIVE=2): checked op by op */
        const uint32_t sp0 = ctx->gpr[1]._u32[0];
        t_ev_addr = addr; t_ev_n = 0; t_ev_steps = 0; t_ev_fail = 0;
        const unsigned gen = t_ev_gen;
        hs_nt_ev = 1; t_in = 1; t_in_sp = (uintptr_t)__builtin_frame_address(0);
        run_native(ctx, nt, ret);
        t_in = 0;
        if (t_ev_gen != gen) {
            /* left the tree: counted as abandoned below unless it failed first */
            if (!t_ev_fail) __atomic_fetch_add(&g_ev_abandoned, 1, __ATOMIC_RELAXED);
        } else if (hs_nt_ev) {
            hs_nt_ev = 0;
            uint64_t st = 0;
            t_ev_kind = 0;
            const int r = spu_interp_to_event(t_sh, 0, ret, sp0, 50000000ull, &st, 0, 0);
            t_ev_steps += st;
            int bad_reg; uint32_t bad_ls;
            if (r != 1) ev_fail(ctx, r < 0 ? "interpreter reached an op the tree did not" : "interpreter refused / ran out at the end", -1, 0xFFFFFFFFu);
            else if (pv_cmp(ctx, ctx->ls, t_sh, t_ls, &bad_reg, &bad_ls)) ev_fail(ctx, "state at the return", bad_reg, bad_ls);
            if (!t_ev_fail) {
                __atomic_fetch_add(&g_ev_checked, 1, __ATOMIC_RELAXED);
                __atomic_fetch_add(&s->checked, 1, __ATOMIC_RELAXED);
                __atomic_fetch_add(&g_steps, t_ev_steps, __ATOMIC_RELAXED);
            } else __atomic_fetch_add(&s->bad, 1, __ATOMIC_RELAXED);
        } else if (!t_ev_fail) __atomic_fetch_add(&g_ev_abandoned, 1, __ATOMIC_RELAXED);   /* left the tree */
        report();
        return 1;
    }
    if (!spu_interp_shadow(t_sh, ret, 50000000ull, &steps)) {
        __atomic_fetch_add(&s->impure, 1, __ATOMIC_RELAXED);
        __atomic_fetch_add(&g_impure, 1, __ATOMIC_RELAXED);
        if (!nt) return 0;
        PV_RUN_R();
        return 1;
    }
    /* the real thing, to its return: the native tree if there is one, else the lift */
    t_in = 1; t_in_sp = (uintptr_t)__builtin_frame_address(0);
    if (nt && lean >= 0) pl_run(ctx, lean, nt, ret, SPU_TS(ctx, PV_TS_PL, t_pl));
    else if (nt) run_native(ctx, nt, ret);
    else { fn(ctx); spu_drain_call(ctx, ret); }
    t_in = 0;
    __atomic_fetch_add(&s->checked, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_checked, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_steps, steps, __ATOMIC_RELAXED);
    __atomic_fetch_add(&s->steps, steps, __ATOMIC_RELAXED);
    { static int st = -1; if (st < 0) { const char* e = getenv("HS_PHYS_VERIFY_SELFTEST"); st = e && *e == '1'; }
      if (st && g_checked == 100) t_sh->gpr[3]._u32[3] ^= 1u; }   /* must be reported as a MISMATCH */
    int bad_reg = -1; uint32_t bad_ls = 0xFFFFFFFFu;
    for (int r = 0; r < 128; r++)
        if (memcmp(&ctx->gpr[r], &t_sh->gpr[r], 16)) { bad_reg = r; break; }
    if (memcmp(ctx->ls, t_ls, SPU_LS_SIZE))
        for (uint32_t a = 0; a < SPU_LS_SIZE; a += 16)
            if (memcmp(ctx->ls + a, t_ls + a, 16)) { bad_ls = a; break; }
    if (bad_reg >= 0 || bad_ls != 0xFFFFFFFFu) {
        __atomic_fetch_add(&s->bad, 1, __ATOMIC_RELAXED);
        __atomic_fetch_add(&g_bad, 1, __ATOMIC_RELAXED);
        if (s->reported < 3) {
            s->reported++;
            fprintf(stderr, "[phys-verify] MISMATCH fn 0x%05X (img %d, call %llu, %llu insns):", addr, ctx->image_id, n, (unsigned long long)steps);
            if (bad_reg >= 0)
                fprintf(stderr, " r%d real %08X %08X %08X %08X interp %08X %08X %08X %08X;", bad_reg,
                        ctx->gpr[bad_reg]._u32[0], ctx->gpr[bad_reg]._u32[1], ctx->gpr[bad_reg]._u32[2], ctx->gpr[bad_reg]._u32[3],
                        t_sh->gpr[bad_reg]._u32[0], t_sh->gpr[bad_reg]._u32[1], t_sh->gpr[bad_reg]._u32[2], t_sh->gpr[bad_reg]._u32[3]);
            if (bad_ls != 0xFFFFFFFFu) {
                fprintf(stderr, " LS 0x%05X real", bad_ls);
                for (int i = 0; i < 16; i++) fprintf(stderr, "%s%02X", i % 4 ? "" : " ", ctx->ls[bad_ls + i]);
                fprintf(stderr, " interp");
                for (int i = 0; i < 16; i++) fprintf(stderr, "%s%02X", i % 4 ? "" : " ", t_ls[bad_ls + i]);
            }
            fprintf(stderr, "\n");
        }
    }
    report();
    return 1;
}
