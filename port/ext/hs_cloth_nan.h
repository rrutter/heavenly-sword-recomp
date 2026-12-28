/* HS_FLAGS_NANLOG=1 in a program whose hs_flags_x4.c was compiled with HS_CLOTH_NANLOG (no normal build is; 2026-12-22): where a cloth's points turn into not-a-numbers.
 *
 * Looks at every call of the cloth solver 0x4138, whichever path runs it. The job's sets (SDK wwsjob_job_set): 1 = the cloth's
 * block, 2 = the points it writes, 3 and 4 = its points now and one frame ago, read from memory. A point is bad when one of its
 * words has exponent 255: on the SPU that is a big ordinary number (1/0 gives 7FF50000), for this build's floats it is a NaN.
 *   "in the solver"      points good as a solver call begins, bad as it ends (the constraint that did it is found by a replay)
 *   "before the solver"  the points read from memory good, the stepped points bad as the job's first solver call begins
 *   "between calls"      good as one solver call ended, bad as the job's next begins
 *   "from memory"        the points read from memory are bad already; says how the last solver call that wrote that array ended
 * Included by hs_flags_x4.c only. */
extern int wwsjob_job_set(spu_context* ctx, int s, uint32_t* lsa, uint32_t* ea, uint32_t* bytes);
typedef struct { spu_context* ctx; uint32_t ea2; int calls, bad_exit; float* p; float* q; } CnCtx;   /* p: the points as this solver call began, q: as the one before began */
typedef struct { uint32_t ea, block; int bad, spu; unsigned long long job; } CnHist;
static CnCtx g_cn_c[96]; static int g_cn_nc;
static CnHist g_cn_h[8192];
static struct { uint32_t block; unsigned long long n; } g_cn_cloth[32]; static int g_cn_ncloth;
static volatile int g_cn_lock;
static unsigned long long g_cn_calls, g_cn_jobs, g_cn_badjobs, g_cn_kind[4], g_cn_zero;
static int cn_on(void) { static int v = -1; if (v < 0) { const char* e = getenv("HS_FLAGS_NANLOG"); v = e && *e == '1'; if (v) fprintf(stderr, "[cloth-nan] every solver call is looked at\n"); } return v; }
#include "hs_init_wait.h"
static void cn_take(void) { while (__atomic_exchange_n(&g_cn_lock, 1, __ATOMIC_ACQUIRE)) HS_INIT_WAIT();   /* the holder prints */ }
static void cn_give(void) { __atomic_store_n(&g_cn_lock, 0, __ATOMIC_RELEASE); }
static int cn_scan(const uint8_t* ls, uint32_t a, uint32_t n)           /* first bad point, or -1 */
{
    for (uint32_t i = 0; i < n; i++) for (int k = 0; k < 4; k++) if ((rdw(ls, a + i * 16 + 4 * k) & 0x7F800000u) == 0x7F800000u) return (int)i;
    return -1;
}
static int cn_nbad(const uint8_t* ls, uint32_t a, uint32_t n) { int c = 0; for (uint32_t i = 0; i < n; i++) if (cn_scan(ls, a + i * 16, 1) == 0) c++; return c; }
static float cn_f(uint32_t w) { float f; memcpy(&f, &w, 4); return f; }
static CnHist* cn_hist(uint32_t ea) { uint32_t h = (ea >> 4) * 2654435761u >> 19; for (int i = 0; i < 64; i++, h = (h + 1) & 8191) if (g_cn_h[h].ea == ea || !g_cn_h[h].ea) return &g_cn_h[h]; return &g_cn_h[h]; }
static void cn_pt(const char* nm, const uint8_t* ls, uint32_t a) { fprintf(stderr, " %s (%08X %08X %08X %08X)", nm, rdw(ls, a), rdw(ls, a + 4), rdw(ls, a + 8), rdw(ls, a + 12)); }
/* the constraint that made the first bad number: the solver's steps again on the points as they were */
static void cn_replay(const uint8_t* ls, uint32_t S, float* p, uint32_t n)
{
    const uint32_t W = rdw(ls, S + 252u) + S + 252u, CN = rdw(ls, S + 260u) + S + 260u, cnt = count_of(ls, S);
    const float scale = cn_f(rdw_rot(ls, S + 24u, 24u));
    for (uint32_t i = 0; i < cnt; i++) {
        const uint32_t A = rdh(ls, CN + i * 8), B = rdh(ls, CN + i * 8 + 2); if (A >= n || B >= n) { fprintf(stderr, "; constraint %u points outside (%u, %u of %u)", i, A, B, n); return; }
        const float rest = cn_f(rdw(ls, CN + i * 8 + 4)), wa = cn_f(rdw(ls, W + A * 4)), wb = cn_f(rdw(ls, W + B * 4));
        float d[3]; for (int k = 0; k < 3; k++) d[k] = p[B * 4 + k] - p[A * 4 + k];
        const float l2 = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
        if (!(l2 > 1e-37f) || !(wa + wb > 1e-37f) || !(l2 < 1e37f)) {
            fprintf(stderr, "; constraint %u of %u, points %u and %u: length^2 %g, weights %g %g, rest %g x %g; A (%.9g %.9g %.9g) B (%.9g %.9g %.9g)", i, cnt, A, B, l2, wa, wb, rest, scale,
                    p[A * 4], p[A * 4 + 1], p[A * 4 + 2], p[B * 4], p[B * 4 + 1], p[B * 4 + 2]);
            return;
        }
        const float len = __builtin_sqrtf(l2), err = len - rest * scale;
        for (int k = 0; k < 3; k++) { const float t = d[k] / len; p[A * 4 + k] += t * (wa * err / (wa + wb)); p[B * 4 + k] -= t * (wb * err / (wa + wb)); }
    }
    int zb = 0; for (uint32_t i = 0; i < n * 4; i++) if (!(p[i] < 1e18f && p[i] > -1e18f)) zb++;
    fprintf(stderr, "; the replay found no zero length or weight (%d odd values after it)", zb);
}
static CnCtx* cn_begin(spu_context* ctx)
{
    uint32_t l1, e1, b1, l2, e2, b2, l3, e3, b3, l4, e4, b4;
    if (!wwsjob_job_set(ctx, 1, &l1, &e1, &b1) || !wwsjob_job_set(ctx, 2, &l2, &e2, &b2) || !wwsjob_job_set(ctx, 3, &l3, &e3, &b3) || !wwsjob_job_set(ctx, 4, &l4, &e4, &b4)) return NULL;
    const uint8_t* ls = ctx->ls; const uint32_t S = ctx->gpr[3]._u32[0], P = ctx->gpr[4]._u32[0], n = b2 / 16 < 1280 ? b2 / 16 : 1280;
    CnCtx* c = NULL;
    cn_take();
    for (int i = 0; i < g_cn_nc && !c; i++) if (g_cn_c[i].ctx == ctx) c = &g_cn_c[i];
    if (!c && g_cn_nc < 96) { c = &g_cn_c[g_cn_nc++]; c->ctx = ctx; c->p = (float*)malloc(1280 * 16); c->q = (float*)malloc(1280 * 16); }
    cn_give();
    if (!c) return NULL;
    const int first = c->ea2 != e2; if (first) { c->ea2 = e2; c->calls = 0; }
    c->calls++;
    const int bp = cn_scan(ls, P, n);
    { float* t = c->q; c->q = c->p; c->p = t; }
    for (uint32_t i = 0; i < n * 4; i++) c->p[i] = cn_f(rdw(ls, P + i * 4));
    __atomic_fetch_add(&g_cn_calls, 1, __ATOMIC_RELAXED);
    int kind = -1; const int b_3 = first ? cn_scan(ls, l3, n) : -1, b_4 = first ? cn_scan(ls, l4, n) : -1;
    if (first) {
        const unsigned long long j = __atomic_add_fetch(&g_cn_jobs, 1, __ATOMIC_RELAXED);
        if (b_3 >= 0 || b_4 >= 0) kind = 3; else if (bp >= 0) kind = 1;
        if (kind >= 0) {
            cn_take(); g_cn_badjobs++;
            int k = 0; while (k < g_cn_ncloth && g_cn_cloth[k].block != e1) k++;
            if (k < 32) { if (k == g_cn_ncloth) { g_cn_cloth[k].block = e1; g_cn_ncloth++; } g_cn_cloth[k].n++; }
            cn_give();
        }
        if (j % 20000 == 0) {
            cn_take();
            fprintf(stderr, "[cloth-nan] so far: %llu cloth jobs, %llu solver calls; jobs with bad points %llu on %d cloths; born in the solver %llu, before it %llu, between calls %llu, came from memory %llu; coincident points %llu\n",
                    j, g_cn_calls, g_cn_badjobs, g_cn_ncloth, g_cn_kind[0], g_cn_kind[1], g_cn_kind[2], g_cn_kind[3], g_cn_zero);
            for (int i = 0; i < g_cn_ncloth; i++) fprintf(stderr, "[cloth-nan]   cloth block 0x%08X: %llu jobs\n", g_cn_cloth[i].block, g_cn_cloth[i].n);
            cn_give();
        }
    } else if (bp >= 0 && !c->bad_exit) kind = 2;
    if (kind >= 0) {
        const unsigned long long k = __atomic_add_fetch(&g_cn_kind[kind], 1, __ATOMIC_RELAXED);
        if (k <= 12) {
            cn_take(); const CnHist h3 = *cn_hist(e3), h4 = *cn_hist(e4); cn_give();
            fprintf(stderr, "[cloth-nan] %s: cloth 0x%08X (%u points, %u constraints, %u pins), job %llu, spu %u; bad: now %d, before %d, stepped %d, first point %d",
                    kind == 3 ? "from memory" : kind == 1 ? "before the solver" : "between calls", e1, n, count_of(ls, S), pins_of(ls, S), g_cn_jobs, ctx->spu_id, cn_nbad(ls, l3, n), cn_nbad(ls, l4, n), cn_nbad(ls, P, n), bp);
            const uint32_t q = (uint32_t)(bp >= 0 ? bp : b_3 >= 0 ? b_3 : b_4 >= 0 ? b_4 : 0);
            cn_pt("; now", ls, l3 + q * 16); cn_pt("before", ls, l4 + q * 16); cn_pt("stepped", ls, P + q * 16);
            fprintf(stderr, "; now 0x%08X last written: %s (job %llu, spu %d); before 0x%08X: %s (job %llu)\n", e3, h3.ea != e3 ? "never seen" : h3.bad ? "bad" : "good", h3.job, h3.spu, e4, h4.ea != e4 ? "never seen" : h4.bad ? "bad" : "good", h4.job);
            if (kind == 2) { fprintf(stderr, "[cloth-nan]   call %d of the job; the call before it again", c->calls); cn_replay(ls, S, c->q, n); fprintf(stderr, "\n"); }
        }
    }
    c->bad_exit = bp >= 0;
    return c;
}
/* path: what ran the call */
static void cn_end(CnCtx* c, spu_context* ctx, uint32_t S, uint32_t P, const char* path)
{
    uint32_t l1, e1, b1, l2, e2, b2;
    if (!wwsjob_job_set(ctx, 1, &l1, &e1, &b1) || !wwsjob_job_set(ctx, 2, &l2, &e2, &b2)) return;
    const uint8_t* ls = ctx->ls; const uint32_t n = b2 / 16 < 1280 ? b2 / 16 : 1280; const int was = c->bad_exit, bp = cn_scan(ls, P, n);
    c->bad_exit = bp >= 0;
    if (!was && bp >= 0) {
        const unsigned long long k = __atomic_add_fetch(&g_cn_kind[0], 1, __ATOMIC_RELAXED);
        if (k <= 12) {
            cn_take();
            fprintf(stderr, "[cloth-nan] in the solver (%s): cloth 0x%08X (%u points, %u constraints, %u pins), job %llu, call %d of the job, spu %u; %d points bad after it, first %d", path, e1, n, count_of(ls, S), pins_of(ls, S), g_cn_jobs, c->calls, ctx->spu_id, cn_nbad(ls, P, n), bp);
            cn_replay(ls, S, c->p, n); fprintf(stderr, "\n"); cn_give();
        }
    }
    cn_take(); CnHist* h = cn_hist(e2); h->ea = e2; h->block = e1; h->bad = bp >= 0; h->spu = (int)ctx->spu_id; h->job = g_cn_jobs; cn_give();
}
/* the hand solver met a constraint whose two points are in one spot (distance squared 0 for the SPU) */
static void cn_coincide(spu_context* ctx, uint32_t S, uint32_t P, uint32_t i, uint32_t a, uint32_t b, uint32_t wa, uint32_t wb)
{
    uint32_t l1 = 0, e1 = 0, b1 = 0; wwsjob_job_set(ctx, 1, &l1, &e1, &b1);
    const unsigned long long k = __atomic_add_fetch(&g_cn_zero, 1, __ATOMIC_RELAXED);
    if (k > 16) return;
    cn_take();
    fprintf(stderr, "[cloth-nan] coincident points #%llu: cloth 0x%08X (%u constraints, %u pins), about job %llu, constraint %u, points %u and %u, weights %g %g;", k, e1, count_of(ctx->ls, S), pins_of(ctx->ls, S), g_cn_jobs, i, (a - P) >> 4, (b - P) >> 4, cn_f(wa), cn_f(wb));
    cn_pt("A", ctx->ls, a); cn_pt("B", ctx->ls, b); fprintf(stderr, "\n");
    cn_give();
}
