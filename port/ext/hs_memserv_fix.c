/* hs_memserv_fix.c -- run-time side of scripts/spu_memserv_fix.py.
 *
 * Called from the Havok collide SPU task (0x1A3AC) when a waiter wakes to an
 * empty, idle memserv slot after it has already asked for a refill. Returns 1
 * to ask again (the fix), 0 for the game's original behaviour
 * (HS_MEMSERV_FIX=0). Counts the re-asks and logs the first few and then every
 * 1000th, so a flight log shows whether (and how often) the race happened. */
#include <stdio.h>
#include <stdlib.h>

static int s_mode = -1;
/* Mode 2 of both halves (HS_MEMSERV_FIX=2, HS_MEMSERV_FULL_FIX=2): the rule of the developers' own rebuild for Asia (BCAS20016), where bit 30 of
 * the slot word says "a request is on its way": a task that sees the slot empty (or full), idle and with NO request for it on its way
 * asks again, whoever asked before. Here the runtime counts the requests on their way per slot (in: the helper's queue took one; out:
 * the helper has read it); the game's memory stays as it is. Net: after 1 ms it asks in any case. This is the default of both halves.
 * The developers changed both sides: their tasks set the bit with the request, their helper clears it when it is done with the slot or
 * when it found nothing to do. US and Europe: the same helper code, without the bit. */
static int sr_on_its_way(void);
static void sr_will_send(void);
static int sr_track(void);
static volatile long s_count;

static void sr_start(void);
/* first: the task has not asked yet in this wait (the game's own case); idle: the slot's busy bit is clear.
 * HS_MEMSERV_WAIT_US=<n> (default 0 = ask again at every look, as since 2026-12-04): ask again only n us after the last request,
 * so that the helper has had time to answer it. */
extern unsigned long long ps3_qpc_us(void);
int hs_memserv_empty_ask(int first, int idle)
{
    static unsigned s_wait;
#if defined(_WIN32) && !defined(__MINGW32__)
    static __declspec(thread) unsigned long long t_asked;
#else
    static __thread unsigned long long t_asked;
#endif
    if (s_mode < 0) {
        const char *e = getenv("HS_MEMSERV_FIX"), *w = getenv("HS_MEMSERV_WAIT_US");
        s_wait = w ? (unsigned)atoi(w) : 0;
        s_mode = e ? atoi(e) : 2; if (s_mode < 0 || s_mode > 2) s_mode = 2;
        sr_start(); if (s_mode == 2 && !sr_track()) s_mode = 1;
        fprintf(stderr, "[memserv-fix] %s (HS_MEMSERV_FIX), asks again %u us after the last request\n", s_mode == 2 ? "2: only when no request is on its way" : s_mode ? "on" : "OFF", s_wait);
    }
    if (first) { if (s_wait || s_mode == 2) t_asked = ps3_qpc_us(); sr_will_send(); return 1; }
    if (!idle || !s_mode)
        return 0;
    if (s_mode == 2) { if (sr_on_its_way()) { const unsigned long long us = ps3_qpc_us(); if (us - t_asked < 1000) return 0; } t_asked = ps3_qpc_us(); }
    else if (s_wait) { const unsigned long long us = ps3_qpc_us(); if (us - t_asked < s_wait) return 0; t_asked = us; }
    long n = __atomic_add_fetch(&s_count, 1, __ATOMIC_RELAXED);
    if (n <= 5 || n % 1000 == 0)
        fprintf(stderr, "[memserv-fix] re-asked for a refill (#%ld)\n", n);
    sr_will_send(); return 1;
}

/* ---- The slot recorder (HS_SLOT_REC=1; measures only). Havok's shared block slots, one 256-byte step per size class (their place is
 * learned from the first request, see sr_send).
 * Every change of a slot word goes into a ring; every 10 s a line says what became of the requests to the helper and how fast both sides were.
 * "stranded" = a task looks at a full, idle slot, its one request spent, and no request for that slot is left in the helper's queue: from
 * there on only luck (another task) gets it out. A stop is an episode that never ends. An episode over 200 us prints the slot's last events. */
#include <stdint.h>
extern void (*g_ps3_slotrec)(int kind, uint32_t ea, uint32_t oldw, uint32_t neww);
extern uint32_t g_ps3_slotrec_lo, g_ps3_slotrec_span;
extern unsigned long long ps3_qpc_us(void);
extern void (*g_ps3_slot_send)(uint32_t port, uint32_t value, uint32_t queue, uint32_t resv_ea);
#define SR_LO g_ps3_slotrec_lo
#define SR_N 48u
#define SR_RING 4096u
#if defined(_WIN32) && !defined(__MINGW32__)
#define SR_TLS static __declspec(thread)
#else
#define SR_TLS static __thread
#endif
#define SR_ADD(x, n) __atomic_add_fetch(&(x), (n), __ATOMIC_RELAXED)
#define SR_TAKE(x) __atomic_exchange_n(&(x), 0, __ATOMIC_RELAXED)
static struct { uint64_t t; uint32_t o, n; uint8_t kind, slot; uint16_t who; } s_sr[SR_RING];
static volatile unsigned s_sr_n; static volatile int s_sr_pend[SR_N]; static volatile int s_sr_who;
static uint64_t s_sr_t0, s_sr_fin[SR_N], s_sr_push[SR_N][64]; static unsigned long long s_sr_us0; static volatile unsigned s_sr_pi[SR_N], s_sr_po[SR_N]; static long s_sr_q[16];
static long s_sr_ref, s_sr_ref_room; static volatile long s_sr_strand_ref;
/* after the helper has made room at a full slot: how long until a task takes the first place, and until the helper reads its next request
 * (any slot); before: that next request was for the same slot and came before the first place was taken */
static const float s_sr_lim[7] = { 0.3f, 0.6f, 1.0f, 2.0f, 5.0f, 20.0f, 1e30f }; static long s_sr_ht[7], s_sr_hn[7], s_sr_before; static volatile int s_sr_same = -1;
static void sr_hist(long* h, uint64_t d, double k) { const double us = (double)d * k; int i = 0; while (us >= s_sr_lim[i] && i < 6) i++; SR_ADD(h[i], 1); }
static double s_sr_kk; static uint64_t s_sr_made;
static struct { long push, ask, full, refill, nothing, nothing_wait, ans_n, take_n, next_n, ep[6]; uint64_t ans, take, next, ep_max; } s_sc;
static volatile int s_sr_waiting[SR_N]; static uint64_t s_sr_lastfin;
SR_TLS struct { int who, slot, asked, asking, refused, told, btold, bslot; uint64_t trap, busy; } t_sr;
extern int spu_coh_tasks(const void* self, char* b, int cap, int* waiting);
/* at a lost request: how many other tasks still work (the last bin: 6 and more); and the busy state: who set it, how long it stood */
static long s_sr_wk[7], s_sr_mid[7], s_sr_asks[2], s_sr_loss[2]; extern uint32_t spu_coh_slot_caller(void); static uint64_t s_sr_bt[SR_N]; static volatile int s_sr_bw[SR_N]; static long s_sr_bh[2][7]; static uint64_t s_sr_bmax[2]; static long s_sr_bspin; static double s_sr_bspinmax;
static void sr_tasks(const char* why) { char b[2600]; int w = 0; b[0] = 0; const int k = spu_coh_tasks(0, b, sizeof b, &w); fprintf(stderr, "[slots] %s: %d tasks work or stand at a slot, %d wait:%s\n", why, k, w, b); }
static double sr_k(void) { const uint64_t c = __builtin_ia32_rdtsc() - s_sr_t0; return c ? (double)(ps3_qpc_us() - s_sr_us0) / (double)c : 0; }
static int sr_me(void) { if (!t_sr.who) t_sr.who = SR_ADD(s_sr_who, 1); return t_sr.who; }
static void sr_put(int kind, int slot, uint32_t o, uint32_t n)
{
    const unsigned i = (SR_ADD(s_sr_n, 1) - 1) % SR_RING;
    s_sr[i].t = __builtin_ia32_rdtsc(); s_sr[i].o = o; s_sr[i].n = n; s_sr[i].slot = (uint8_t)slot; s_sr[i].who = (uint16_t)sr_me(); s_sr[i].kind = (uint8_t)kind;
}
static void sr_dump(int slot, const char* why)
{
    static volatile long s_n; if (SR_ADD(s_n, 1) > 150) return;
    static const char* const nm[] = { "", "task", "helper", "request", "ASKED FOR ROOM", "request spent", "REFUSED, queue full", "RESCUE" };
    const double k = sr_k(); const uint64_t now = __builtin_ia32_rdtsc(); const unsigned e = s_sr_n; unsigned from = e; int have = 0;
    while (from && e - from < SR_RING - 64 && have < 40) if (s_sr[--from % SR_RING].slot == slot) have++;
    char b[6000]; int p = snprintf(b, sizeof b, "[slots] %s, slot %X, task %d; its last events (us ago, thread, what, word before > after):\n", why, slot, sr_me());
    for (unsigned i = from; i < e && p < (int)sizeof b - 120; i++) { const unsigned j = i % SR_RING; if (s_sr[j].slot != slot) continue;
        p += snprintf(b + p, sizeof b - p, "[slots]   %9.1f  t%u %s %X > %X\n", (double)(now - s_sr[j].t) * k, s_sr[j].who, nm[s_sr[j].kind & 7], s_sr[j].o, s_sr[j].n); }
    fputs(b, stderr);
}
static void sr_free(void)      /* this task got on: an episode ends */
{
    if (t_sr.trap) {
        const uint64_t d = __builtin_ia32_rdtsc() - t_sr.trap; const double us = (double)d * sr_k(); t_sr.trap = 0;
        SR_ADD(s_sc.ep[us < 2 ? 0 : us < 10 ? 1 : us < 50 ? 2 : us < 200 ? 3 : us < 1000 ? 4 : 5], 1); if (d > s_sc.ep_max) s_sc.ep_max = d;
        if (us >= 200) { char w[80]; snprintf(w, sizeof w, "a stranded task got out after %.0f us", us); if (t_sr.slot == 12 || us > 60000) sr_dump(t_sr.slot, w); else fprintf(stderr, "[slots] t%d, slot %X: %s\n", sr_me(), t_sr.slot, w); if (us >= 1000) sr_tasks("as it got out"); }
    }
}
static void sr_report(void)
{
    static volatile unsigned long long s_last; const unsigned long long us = ps3_qpc_us(); unsigned long long l = s_last;
    if (us - l < 10000000ull || !__atomic_compare_exchange_n(&s_last, &l, us, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED) || !l) return;
    const double k = sr_k(); const long an = SR_TAKE(s_sc.ans_n), tn = SR_TAKE(s_sc.take_n), nn = SR_TAKE(s_sc.next_n);
    const double a = (double)SR_TAKE(s_sc.ans) * k, t = (double)SR_TAKE(s_sc.take) * k, x = (double)SR_TAKE(s_sc.next) * k, m = (double)SR_TAKE(s_sc.ep_max) * k; long e[6]; for (int i = 0; i < 6; i++) e[i] = SR_TAKE(s_sc.ep[i]);
    fprintf(stderr, "[slots] %.0f s: %ld requests, %ld for room; emptied %ld, refilled %ld, came to nothing %ld (%ld with a task waiting for room); us: request to answer %.1f, helper from one answer to the next request %.1f, "
            "place taken after an emptying %.1f; stranded %ld <2us, %ld <10, %ld <50, %ld <200, %ld <1000, %ld longer, worst %.0f\n",
            (double)(us - l) / 1e6, SR_TAKE(s_sc.push), SR_TAKE(s_sc.ask), SR_TAKE(s_sc.full), SR_TAKE(s_sc.refill), SR_TAKE(s_sc.nothing), SR_TAKE(s_sc.nothing_wait),
            an ? a / an : 0, nn ? x / nn : 0, tn ? t / tn : 0, e[0], e[1], e[2], e[3], e[4], e[5], m);
    { char b[900]; int p = snprintf(b, sizeof b, "[slots] since the start: requests refused because the helper's queue was full: %ld, of those for room %ld; stranded after a refusal %ld; by queue:", s_sr_ref, s_sr_ref_room, s_sr_strand_ref); for (int i = 0; i < 16; i++) if (s_sr_q[i]) p += snprintf(b + p, sizeof b - p, " %d: %ld", i, s_sr_q[i]);
      p += snprintf(b + p, sizeof b - p, "; by slot, requests/answers:"); for (unsigned i = 0; i < SR_N && p < 820; i++) if (s_sr_pi[i] | s_sr_po[i]) p += snprintf(b + p, sizeof b - p, " %X: %u/%u", i, s_sr_pi[i], s_sr_po[i]);
      fprintf(stderr, "%s\n", b);
      const long* a = s_sr_ht; const long* h = s_sr_hn;
      fprintf(stderr, "[slots] after making room, since the start (us <0.3 <0.6 <1 <2 <5 <20 more): first place taken %ld %ld %ld %ld %ld %ld %ld; helper reads its next request %ld %ld %ld %ld %ld %ld %ld; that request was for the same slot and came first %ld times\n",
              a[0], a[1], a[2], a[3], a[4], a[5], a[6], h[0], h[1], h[2], h[3], h[4], h[5], h[6], s_sr_before); }
    { extern unsigned long g_spu_coh_notes, g_spu_lr_raise; static unsigned long n0, r0; const unsigned long n1 = g_spu_coh_notes, r1 = g_spu_lr_raise;
      fprintf(stderr, "[slots] writes to lines an SPU has reserved: %.0f a second, reservations ended %.0f a second\n", (double)(n1 - n0) * 1e6 / (double)(us - l), (double)(r1 - r0) * 1e6 / (double)(us - l)); n0 = n1; r0 = r1; }
    fprintf(stderr, "[slots] who met a full slot, since the start: tasks that end %ld (requests lost %ld), tasks in the middle of a job %ld (lost %ld; by how many OTHER tasks still worked, 0 to 6: %ld %ld %ld %ld %ld %ld %ld)\n",
            s_sr_asks[0], s_sr_loss[0], s_sr_asks[1], s_sr_loss[1], s_sr_mid[0], s_sr_mid[1], s_sr_mid[2], s_sr_mid[3], s_sr_mid[4], s_sr_mid[5], s_sr_mid[6]);
    { const long* w = s_sr_wk; const long* a = s_sr_bh[0]; const long* h = s_sr_bh[1];
      fprintf(stderr, "[slots] lost requests, since the start, by how many OTHER tasks still worked (0 1 2 3 4 5 more): %ld %ld %ld %ld %ld %ld %ld; slot busy (us <0.3 <0.6 <1 <2 <5 <20 more, longest): by tasks %ld %ld %ld %ld %ld %ld %ld, %.0f; by the helper %ld %ld %ld %ld %ld %ld %ld, %.0f; "
              "tasks that looked at a busy slot for over 1 ms: %ld, longest %.0f us\n", w[0], w[1], w[2], w[3], w[4], w[5], w[6], a[0], a[1], a[2], a[3], a[4], a[5], a[6], (double)s_sr_bmax[0] * k,
              h[0], h[1], h[2], h[3], h[4], h[5], h[6], (double)s_sr_bmax[1] * k, s_sr_bspin, s_sr_bspinmax); }
}
/* A task that looks at a busy slot (someone is refilling, emptying or taking a bundle): one line when it has done so for 1 ms, one when it is over. */
static void sr_busy_look(int s, uint32_t n)
{
    if ((n & 0x80000000u) && t_sr.busy && t_sr.bslot == s) {
        if (!t_sr.btold) { const double us = (double)(__builtin_ia32_rdtsc() - t_sr.busy) * s_sr_kk; if (us > 1000) { t_sr.btold = 1; SR_ADD(s_sr_bspin, 1); static volatile long c; if (SR_ADD(c, 1) <= 30) {
            char w[120]; snprintf(w, sizeof w, "BUSY SLOT looked at for %.0f us (word %X, made busy by t%d)", us, n, s_sr_bw[s]); sr_dump(s, w); sr_tasks("at that moment"); } } }
        return;
    }
    if (t_sr.busy && t_sr.btold) { const double us = (double)(__builtin_ia32_rdtsc() - t_sr.busy) * s_sr_kk; if (us > s_sr_bspinmax) s_sr_bspinmax = us; fprintf(stderr, "[slots] busy slot %X: over after %.0f us of looking\n", t_sr.bslot, us); }
    t_sr.btold = 0; t_sr.busy = 0;
    if (n & 0x80000000u) { t_sr.busy = __builtin_ia32_rdtsc(); t_sr.bslot = s; }
}
static void sr_busy_word(int kind, int s, uint32_t o, uint32_t n, uint64_t now)
{
    if (!(o & 0x80000000u) && (n & 0x80000000u)) { s_sr_bt[s] = now; s_sr_bw[s] = kind == 2 ? -sr_me() : sr_me(); return; }
    if ((o & 0x80000000u) && !(n & 0x80000000u) && s_sr_bt[s]) { const int h = s_sr_bw[s] < 0; const uint64_t d = now > s_sr_bt[s] ? now - s_sr_bt[s] : 0; s_sr_bt[s] = 0; sr_hist(s_sr_bh[h], d, s_sr_kk); if (d > s_sr_bmax[h]) s_sr_bmax[h] = d; }
}
static int s_sr_rec, s_sr_trk; static volatile uint32_t s_sr_queue;
SR_TLS int t_sr_send;
static void sr_will_send(void) { t_sr_send = 1; }
/* A task sends the request it has just been told to send: port 10, value = the slot's number, and the line it holds reserved is the slot.
 * That gives the slots' place and the helper's queue without a fixed address, the same in every edition. It runs before the push, on
 * every request, so no request reaches the queue before the place is known. */
static void sr_send(uint32_t port, uint32_t value, uint32_t queue, uint32_t resv_ea)
{
    if (!t_sr_send || port != 10u) return;
    t_sr_send = 0;
    if (s_sr_queue || value >= SR_N || !resv_ea) return;
    static volatile int s_once; if (__atomic_exchange_n(&s_once, 1, __ATOMIC_ACQ_REL)) return;
    g_ps3_slotrec_lo = (resv_ea & ~127u) - (value << 8);
    __atomic_store_n(&g_ps3_slotrec_span, SR_N << 8, __ATOMIC_RELEASE); __atomic_store_n(&s_sr_queue, queue, __ATOMIC_RELEASE);
    fprintf(stderr, "[memserv-fix] the shared slots are at 0x%08X, the helper's queue is %u (learned from the first request, slot %X)\n", g_ps3_slotrec_lo, queue, value);
}
/* never below zero: a request sent in the moment before the count began must not hide a later one */
static void sr_out(unsigned s) { if (__atomic_add_fetch(&s_sr_pend[s], -1, __ATOMIC_SEQ_CST) < 0) __atomic_add_fetch(&s_sr_pend[s], 1, __ATOMIC_SEQ_CST); }
static void sr_event(int kind, uint32_t ea, uint32_t o, uint32_t n)
{
    if (!s_sr_rec) {                                        /* only the count of requests on their way */
        if (kind == 3 || kind == 5) { if (o >= SR_N || !s_sr_queue || ea != s_sr_queue) return;
            if (kind == 5) sr_out(o); else __atomic_add_fetch(&s_sr_pend[o], 1, __ATOMIC_SEQ_CST); return; }
        if ((ea - SR_LO) & 0xFFu) return;
        if (kind == 6) t_sr.slot = (int)((ea - SR_LO) >> 8);
        else if (kind == 2 && !(o & 0x80000000u)) sr_out((ea - SR_LO) >> 8);
        return;
    }
    if (kind == 3) { if (o >= SR_N) return;
        SR_ADD(s_sr_q[ea & 15], 1); if (!s_sr_queue || ea != s_sr_queue) return;
        s_sr_push[o][(SR_ADD(s_sr_pi[o], 1) - 1) & 63] = __builtin_ia32_rdtsc(); SR_ADD(s_sr_pend[o], 1); SR_ADD(s_sc.push, 1); sr_put(3, (int)o, 0, 0); return; }
    if (kind == 5) {                                       /* the queue was full: the request is gone, and the game does not look at the answer (0x19F48) */
        if (o >= SR_N || !s_sr_queue || ea != s_sr_queue) return;
        SR_ADD(s_sr_ref, 1); sr_out(o); SR_ADD(s_sr_pi[o], -1); sr_put(6, (int)o, 0, 0);
        if (t_sr.asking) { t_sr.asking = 0; t_sr.refused = 1; SR_ADD(s_sr_ref_room, 1); }
        return; }
    if ((ea - SR_LO) & 0xFFu) return;                     /* only the slot's first word */
    const int s = (int)((ea - SR_LO) >> 8);
    if (kind == 6) { t_sr.slot = s; if (t_sr.trap && n != 0x7FFFu) sr_free(); if (t_sr.busy || (n & 0x80000000u)) sr_busy_look(s, n); return; }
    const uint64_t now = __builtin_ia32_rdtsc();
    sr_put(kind, s, o, n); if (s_sr_kk == 0) s_sr_kk = sr_k(); sr_busy_word(kind, s, o, n, now);
    if (kind == 1) {
        if (s_sr_fin[s] && (n & 0x7FFFu) > (o & 0x7FFFu)) { SR_ADD(s_sc.take, now - s_sr_fin[s]); SR_ADD(s_sc.take_n, 1); }
        if (s_sr_fin[s] && (n & 0x80000000u)) { sr_hist(s_sr_ht, now - s_sr_fin[s], s_sr_kk); }
        if (n & 0x80000000u) s_sr_fin[s] = 0;
        t_sr.asking = 0; if (t_sr.asked) { t_sr.asked = 0; SR_ADD(s_sr_waiting[s], -1); }
        return;
    }
    if (o & 0x80000000u) { if ((o & 0x7FFFu) == 0x7FFFu) { s_sr_kk = sr_k(); s_sr_fin[s] = s_sr_made = now; s_sr_same = s; } s_sr_lastfin = now; return; }      /* the helper is done with it */
    sr_out((unsigned)s);                                                                               /* the helper has read a request */
    if (s_sr_made) { sr_hist(s_sr_hn, now - s_sr_made, s_sr_kk); s_sr_made = 0; if (s == s_sr_same && s_sr_fin[s]) SR_ADD(s_sr_before, 1); }
    { const uint64_t t = s_sr_push[s][(SR_ADD(s_sr_po[s], 1) - 1) & 63]; if (t && now > t) { SR_ADD(s_sc.ans, now - t); SR_ADD(s_sc.ans_n, 1); }
      if (s_sr_lastfin && t < s_sr_lastfin && now > s_sr_lastfin) { SR_ADD(s_sc.next, now - s_sr_lastfin); SR_ADD(s_sc.next_n, 1); } }
    if (o == n) { s_sr_lastfin = now; SR_ADD(s_sc.nothing, 1); if (s_sr_waiting[s] > 0) SR_ADD(s_sc.nothing_wait, 1); }
    else if (o & 0x7FFFu) SR_ADD(s_sc.full, 1); else SR_ADD(s_sc.refill, 1);
}
static void sr_go(void)
{
    static volatile int s_once; if (__atomic_exchange_n(&s_once, 1, __ATOMIC_ACQ_REL)) return;
    s_sr_t0 = __builtin_ia32_rdtsc(); s_sr_us0 = ps3_qpc_us(); __atomic_store_n(&g_ps3_slotrec, sr_event, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ps3_slot_send, sr_send, __ATOMIC_RELEASE);
}
/* From the first request on (this is called before it is sent), so the count starts at a true zero. */
static int sr_track(void) { s_sr_trk = 1; sr_go(); return 1; }
static int sr_on_its_way(void) { return __atomic_load_n(&s_sr_pend[t_sr.slot], __ATOMIC_SEQ_CST) > 0; }
static void sr_start(void)
{
    const char* e = getenv("HS_SLOT_REC"); if (!e || e[0] != '1' || s_sr_rec) return;
    s_sr_rec = 1; sr_go();
    fprintf(stderr, "[slots] HS_SLOT_REC on: Havok's block slots recorded\n");
}
static void sr_ask(int first, int idle)
{
    if (!s_sr_rec) return;
    const int s = t_sr.slot;
    /* 1A13C (US program): the task ends and gives back all it still holds, its work done; any other caller frees a block in the middle of a job */
    if (first) { SR_ADD(s_sr_asks[spu_coh_slot_caller() != 0x1A13Cu], 1); t_sr.asking = 1; t_sr.refused = 0; sr_put(4, s, 0x7FFF, 0x7FFF); SR_ADD(s_sc.ask, 1); if (!t_sr.asked) { t_sr.asked = 1; SR_ADD(s_sr_waiting[s], 1); } sr_report(); return; }
    if (!t_sr.asked) { t_sr.asked = 1; SR_ADD(s_sr_waiting[s], 1); sr_put(5, s, 0x7FFF, 0x7FFF); }                 /* its second bundle, the request already used */
    if (idle && !t_sr.trap && s_sr_pend[s] <= 0) { t_sr.trap = __builtin_ia32_rdtsc(); t_sr.told = 0; if (t_sr.refused) SR_ADD(s_sr_strand_ref, 1); const int w = spu_coh_tasks(0, 0, 0, 0); const int mid = spu_coh_slot_caller() != 0x1A13Cu; SR_ADD(s_sr_loss[mid], 1); if (mid) SR_ADD(s_sr_mid[w > 6 ? 6 : w], 1); SR_ADD(s_sr_wk[w > 6 ? 6 : w], 1); static volatile long s_l; if (SR_ADD(s_l, 1) <= 120 || mid) { char h[60]; snprintf(h, sizeof h, "LOST at slot %X by t%d", s, sr_me()); sr_tasks(h); } }
    if (idle && t_sr.trap && !t_sr.told && (double)(__builtin_ia32_rdtsc() - t_sr.trap) * s_sr_kk > 1000) { t_sr.told = 1; sr_tasks("a task has been stranded for 1 ms"); }
}

/* The same question on the way back: a task that gives a block back and wakes to a slot still full (all 15 places taken) and idle, after
 * it has already asked once (0x19D1C; the state PS5 flight 220 stood in when it froze). first: it has not asked yet in this call, the
 * game's own case; idle: the busy bit is clear.
 * HS_MEMSERV_FULL_FIX=2 (default) = the Asian rule, above; 0 = the game's own behaviour, counted only. =1 asks again, but only 1 ms after the last request (HS_MEMSERV_FULL_WAIT_US):
 * the helper answers within some 30 us, so every "[memserv-full] RESCUE" line is a task that the game would have left waiting. One line
 * each. "near miss": full and idle for more than 100 us after the request, then cleared without a second one. Off, it only counts: how often a slot is met full, and how
 * often a task looks at a full, idle slot with its one request spent (it then sleeps until somebody changes the slot).
 * HS_MEMSERV_FULL_STALL_US=<n> (test only, default 0): such a task stands still for n us once after asking, so that it looks again late:
 * the helper may have emptied the slot and others filled it again. Shows whether the trap is real, not how often it happens by itself. */
/* so far: requests lost and asked again, rescues after 1 ms (the [fps] line, HS_LONGWAIT) */
static volatile long s_n_lost, s_n_resc;
void hs_memserv_counts(long* lost, long* rescues) { *lost = __atomic_load_n(&s_n_lost, __ATOMIC_RELAXED); *rescues = __atomic_load_n(&s_n_resc, __ATOMIC_RELAXED); }
int hs_memserv_full_ask(int first, int idle)
{
    static int s_on = -1, s_stall; static volatile long s_first, s_spent; static volatile unsigned s_max; static unsigned s_wait = 1000; static volatile long s_near;
#if defined(_WIN32) && !defined(__MINGW32__)
    static __declspec(thread) unsigned long long t_first; static __declspec(thread) int t_stalled, t_again; static __declspec(thread) unsigned t_us;
#else
    static __thread unsigned long long t_first; static __thread int t_stalled, t_again; static __thread unsigned t_us;
#endif
    extern unsigned long long ps3_qpc_us(void);
    if (s_on < 0) {
        const char *e = getenv("HS_MEMSERV_FULL_FIX");
        { const char *s = getenv("HS_MEMSERV_FULL_STALL_US"); s_stall = s ? atoi(s) : 0; }
        { const char *w = getenv("HS_MEMSERV_FULL_WAIT_US"); if (w) s_wait = (unsigned)atoi(w); }
        sr_start(); s_on = e ? atoi(e) : 2; if (s_on < 0 || s_on > 2) s_on = 2; if (s_on == 2 && !sr_track()) s_on = 1;
        fprintf(stderr, "[memserv-full] ask again at a full slot: %s (HS_MEMSERV_FULL_FIX)\n", s_on == 2 ? "2: when no request is on its way" : s_on ? "on, after 1 ms" : "OFF, only counting");
    }
    sr_ask(first, idle);
    if (first) {
        if (t_us > 100 && !t_again) fprintf(stderr, "[memserv-full] near miss #%ld: a slot stayed full and idle for %u us, then cleared by itself (told late, at the next full slot)\n", __atomic_add_fetch(&s_near, 1, __ATOMIC_RELAXED), t_us);
        t_first = ps3_qpc_us(); t_stalled = 0; t_again = 0; t_us = 0;
        const long n = __atomic_add_fetch(&s_first, 1, __ATOMIC_RELAXED);
        if (n <= 3 || n % 500 == 0) fprintf(stderr, "[memserv-full] slot met full, asked: %ld times; seen full and idle with the request spent: %ld times (longest %u us after asking)\n", n, s_spent, s_max);
        sr_will_send(); return 1;
    }
    if (!idle)
        return 0;
    const unsigned us = (unsigned)(ps3_qpc_us() - t_first);
    const long n = __atomic_add_fetch(&s_spent, 1, __ATOMIC_RELAXED);
    if (us > s_max) s_max = us;
    t_us = us;
    if (s_stall > 0 && !t_stalled) { t_stalled = 1; const unsigned long long e = ps3_qpc_us() + (unsigned)s_stall; while (ps3_qpc_us() < e) { } }
    if (s_on == 2 && !sr_on_its_way()) {      /* the last request for this slot came to nothing: the trap, closed at once */
        const long k = __atomic_add_fetch(&s_n_lost, 1, __ATOMIC_RELAXED); t_first = ps3_qpc_us(); t_us = 0;
        if (k <= 20 || k % 100 == 0) fprintf(stderr, "[memserv-full] LOST request #%ld: %u us after it was sent; asked again at once; slots met full so far %ld\n", k, us, s_first);
        if (s_sr_rec) sr_put(7, t_sr.slot, 0x7FFF, 0x7FFF);
        sr_will_send(); return 1;
    }
    if (s_on) {
        if (us < s_wait) return 0;
        t_again++; t_first = ps3_qpc_us();          /* the next one another s_wait later */
        /* its request read by the helper = lost for good (the trap); still on its way = the helper is only late */
        const int pend = s_sr_rec || s_sr_trk ? s_sr_pend[t_sr.slot] : -1; static volatile long s_lost; const long lost = pend == 0 ? __atomic_add_fetch(&s_lost, 1, __ATOMIC_RELAXED) : s_lost;
        fprintf(stderr, "[memserv-full] RESCUE #%ld: full and idle %u us after request %d of this task; asked again; slots met full so far %ld; requests for this slot still on their way: %d (-1 = not recorded); LOST so far %ld\n",
                __atomic_add_fetch(&s_n_resc, 1, __ATOMIC_RELAXED), us, t_again, s_first, pend, lost);
        if (s_sr_rec) { sr_put(7, t_sr.slot, 0x7FFF, 0x7FFF); sr_dump(t_sr.slot, "RESCUE"); }
        sr_will_send(); return 1;
    }
    if (us > 1000 && s_sr_rec) { static volatile long s_d; if (__atomic_add_fetch(&s_d, 1, __ATOMIC_RELAXED) == 1) sr_dump(t_sr.slot, "a task is STUCK (no second request: HS_MEMSERV_FULL_FIX is off)"); }
    if (n <= 5 || n % 1000000 == 0)
        fprintf(stderr, "[memserv-full] full, idle, request spent (#%ld), %u us after asking; met full %ld times\n", n, us, s_first);
    return 0;
}
