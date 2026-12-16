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

#if defined(_WIN32)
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
                g_nt_calls, g_nt_bail1, g_nt_bail3, g_nt_halt);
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
static int g_nt_count;
static unsigned nt_hash(void (*fn)(spu_context*)) { return (unsigned)(((uintptr_t)fn >> 4) * 2654435761u) >> 20; }
void hs_nt_register(const hs_nt_entry* t, int n, const char* image)
{
    for (int i = 0; i < n; i++) {
        unsigned h = nt_hash(t[i].lifted);
        while (g_nt[h].lifted) h = (h + 1) & (NT_N - 1);
        g_nt[h].lifted = t[i].lifted; g_nt[h].native = t[i].native; g_nt[h].pure = t[i].pure; g_nt[h].addr = t[i].addr; g_nt_count++;
    }
    (void)image;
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
    if (rc == 0) { ctx->pc = ret; return; }
    if (rc == 1) {          /* left the tree in the root's own code: the lift goes on from pc */
        __atomic_fetch_add(&g_nt_bail1, 1, __ATOMIC_RELAXED);
        g_spu_trampoline_fn = spu_indirect_branch;
        spu_drain_call(ctx, ret);
        return;
    }
    if (rc == 3) {          /* left it inside a callee: interpret to the root's return */
        __atomic_fetch_add(&g_nt_bail3, 1, __ATOMIC_RELAXED);
        /* (Resuming the lift there instead hung the game, 12-06: a return point inside
         * a lifted function is not an entry the drain can resume at.) */
        if (t_nt_idx >= 0) {
            const int h = t_nt_idx;
            const unsigned long long b = __atomic_add_fetch(&g_nt[h].b3, 1, __ATOMIC_RELAXED);
            const unsigned long long c = __atomic_load_n(&g_nt[h].calls, __ATOMIC_RELAXED);
            /* HS_PHYS_DEMOTE_PCT (default 1): over that share of its calls after 256 */
            static int s_pct = -1;
            if (s_pct < 0) { const char* e = getenv("HS_PHYS_DEMOTE_PCT"); s_pct = e ? atoi(e) : 1; }
            if (s_pct > 0 && c >= 256 && b * 100 > c * (unsigned long long)s_pct && !g_nt[h].off) {
                g_nt[h].off = 1;
                fprintf(stderr, "[phys-native] root 0x%05X back to the lift: left inside a callee %llu of %llu calls\n",
                        g_nt[h].addr, b, c);
            }
        }
        spu_interp_finish(ctx, ret, sp);
        return;
    }
    __atomic_fetch_add(&g_nt_halt, 1, __ATOMIC_RELAXED);   /* 2: stopped / halted */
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

/* Roots that are not direct call targets (chunks no branch reaches) take the hook only when they
 * were entered as the target of an indirect call: the lift's indirect calls announce their target
 * (hs_pv_icall, put in by spu_verify_hooks.py / spu_native_tree.py). Entered any other way --
 * a jump-table case, a resume point -- they run as the lift does. */
static PV_TLS unsigned t_icall = ~0u;
void hs_pv_icall(unsigned tg) { t_icall = tg & 0x3FFFCu; }
int hs_pv_hook(spu_context* ctx, void (*fn)(spu_context*), unsigned addr);
int hs_pv_hook_ind(spu_context* ctx, void (*fn)(spu_context*), unsigned addr)
{
    if (t_icall != addr) return 0;
    t_icall = ~0u;
    return hs_pv_hook(ctx, fn, addr);
}
int hs_pv_hook(spu_context* ctx, void (*fn)(spu_context*), unsigned addr)
{
    if (__builtin_expect(g_pv_every == 0 && g_native == 0, 1)) return 0;
    if (g_pv_every < 0 || g_native < 0) {
        const char* e = getenv("HS_PHYS_VERIFY"); g_pv_every = e ? atoi(e) : 0; if (g_pv_every < 0) g_pv_every = 0;
        e = getenv("HS_PHYS_NATIVE"); g_native = e ? atoi(e) : (g_nt_count ? 1 : 0);   /* on by default where trees are built in */
        if (g_native) fprintf(stderr, "[phys-native] HS_PHYS_NATIVE=%d: %d native trees registered\n", g_native, g_nt_count);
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
    pv_slot* s = slot_of(fn, addr);
    if (!s) return 0;
    if (!s->img) s->img = ctx->image_id;
    const unsigned long long n = __atomic_fetch_add(&s->calls, 1, __ATOMIC_RELAXED);
    int sample = !(n >= 16 && n % (unsigned long long)g_pv_every) && !(s->impure > 64 && !s->checked);
    if (!sample) {
        if (!nt) return 0;
        run_native_r(ctx, nt, ret);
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
        run_native_r(ctx, nt, ret);
        return 1;
    }
    /* the real thing, to its return: the native tree if there is one, else the lift */
    t_in = 1; t_in_sp = (uintptr_t)__builtin_frame_address(0);
    if (nt) run_native(ctx, nt, ret);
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
