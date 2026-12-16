/* hs_tls_fast.h: a thread finds its emulated thread-local variables in a small table of its own
 * (HS_TLS_FAST, 2026-12-13).
 *
 * Why (PS5 flight 180, log 211, level 5-1): the PS5 SDK builds with -femulated-tls, so every
 * thread-local access is a call: the title's wrapper, compiler-rt's __emutls_get_address (a once
 * check, pthread_getspecific, a bounds check, two loads); 10.1 ns measured at start-up
 * ("[ps5] prim: one emulated-TLS access"). On the main thread that chain is 1.4% of its samples
 * (the guest's atomic stores: up to seven lookups a call; indirect calls; the job helper), on the
 * five job workers 1.9% (counters and per-thread state of the SPU runtime, the animation kernels).
 *
 * What: the address __emutls_get_address returns for one variable on one thread never changes
 * while that thread lives (compiler-rt allocates the object once per thread and frees it when the
 * thread ends). So a thread keeps the answers in a table:
 *   - a thread is recognised by its thread pointer (%fs:16 == pthread_self(), checked when the
 *     thread registers; a thread for which that does not hold gets no table);
 *   - a directory entry and a table belong to ONE thread from the moment it registers (when the
 *     runtime names it) until it ends; its table is taken away right before compiler-rt frees its
 *     thread-local objects (the destructor of compiler-rt's pthread key is routed through here;
 *     a pthread key destructor of our own as a second net), and a thread that registers always
 *     starts from an empty table;
 *   - one table entry is ONE 64-bit word (the variable's key in the upper 26 bits; in the lower 38
 *     the address as a signed distance from one of the thread's own thread-local objects), read
 *     and written whole: a signal handler on the same thread (the sampler) that looks a variable
 *     up in the middle of an update sees the old word or the new one;
 *     (the reference is fixed from the first kept address on; only the owner writes its entry, and
 *     a "busy" mark keeps a signal handler on the same thread from storing inside the owner's store);
 *   - a variable or an address that does not fit that packing is never kept (the plain lookup).
 * A thread without a table takes the plain lookup after two loads and a compare.
 * Same pointers as before by construction; the check mode proves it call by call.
 *
 *   HS_TLS_FAST=1         the game's main thread only
 *   HS_TLS_FAST=3         every thread the runtime names (the job workers, Havok's, the render
 *                         thread ...) and the main thread
 *   HS_TLS_FAST_CHECK=1   every answer from a table is also looked up the plain way and compared
 *   HS_TLS_FAST_AB=secs   on and off in turns ("[tls-fast] on" / "[tls-fast] off")
 * Without the check mode every 4096th answer of a thread is checked the same way (the running
 * proof of a flight). "[tls-fast] 10 s: ..." counts answers from the tables, plain lookups,
 * checks and MISMATCHES.
 *
 * The including file provides, before the include:
 *   void* hs_tls_real(void* control);        the plain lookup
 *   uintptr_t hs_tls_image_base(void);       the address the image is loaded at (keys are offsets from it)
 *   uintptr_t hs_tls_emutls_code(void);      the address of compiler-rt's __emutls_get_address
 * and passes every pthread_key_create destructor through hs_tls_fast_key_hook.
 * Tested as a Linux program built with -femulated-tls (run/scratch/tlsfast_test.sh). */
#ifndef HS_TLS_FAST_H
#define HS_TLS_FAST_H
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pthread.h>
#include <unistd.h>

static constexpr unsigned kTlsfSlots = 2048;                 /* 16 KB a thread */
static constexpr unsigned kTlsfDirN = 256;                   /* threads that can have a table at one time */
static constexpr unsigned kTlsfWhoN = 4096;                  /* the directory: thread pointer -> its entry */
static constexpr unsigned kTlsfPtrBits = 38;
struct alignas(64) TlsfThread {
    volatile uintptr_t tp;       /* the owner's thread pointer while its table is in use, else 0 */
    uintptr_t near;              /* addresses are kept as distances from this one (an object of the owner's) */
    volatile int claim;          /* 1 while a thread owns the entry */
    int is_main;
    volatile int busy;           /* the owner is inside a store (a signal handler on the same thread keeps out) */
    volatile int kept;           /* an address has been kept: the reference no longer moves */
    unsigned long long hits, plain, checked, bad, unfit;
};
static TlsfThread g_tlsf_dir[kTlsfDirN];
static uint64_t g_tlsf_who[kTlsfWhoN] __attribute__((aligned(64)));  /* one word: (thread pointer << 8) | its entry's number; 0 free */
static uint64_t g_tlsf_tab[kTlsfDirN][kTlsfSlots] __attribute__((aligned(64)));
static volatile int g_tlsf_on;                               /* the tables are in use (the on turn) */
static int g_tlsf_mode;                                      /* 0 off, 1 the main thread, 3 every thread */
static int g_tlsf_check, g_tlsf_ab;
static uintptr_t g_tlsf_base;
static pthread_key_t g_tlsf_key;
static volatile unsigned g_tlsf_no_room, g_tlsf_no_tp, g_tlsf_threads_seen;
static __thread int t_tlsf_probe, t_tlsf_probe2;

static inline __attribute__((always_inline)) uintptr_t hs_tls_tp(void)
{
    uintptr_t v;
    __asm__("movq %%fs:16, %0" : "=r"(v));
    return v;
}
static inline __attribute__((always_inline)) unsigned hs_tls_who_index(uintptr_t tp)
{
    return (uint32_t)((uint32_t)(tp >> 4) * 0x9E3779B1u) >> 20;
}

/* the answer, or null when the caller must do the plain lookup itself (a thread without a table, or off) */
static inline __attribute__((always_inline)) void* hs_tls_fast(void* control)
{
    if (!g_tlsf_on) return nullptr;
    const uintptr_t tp = hs_tls_tp();
    const uint64_t who = __atomic_load_n(&g_tlsf_who[hs_tls_who_index(tp)], __ATOMIC_RELAXED);
    if ((who >> 8) != tp) return nullptr;
    const unsigned di = (unsigned)(who & 255u);
    TlsfThread* const d = &g_tlsf_dir[di];
    const uintptr_t off = (uintptr_t)control - g_tlsf_base;
    if (__builtin_expect((off & 7u) != 0 || (off >> 29) != 0 || off == 0, 0)) {      /* not a control object of this image */
        d->unfit = d->unfit + 1;
        return nullptr;
    }
    const uint64_t key = off >> 3;                                       /* 26 bits, never 0 */
    uint64_t* const tab = g_tlsf_tab[di];
    const unsigned h = (uint32_t)((uint32_t)key * 0x9E3779B1u) >> 21;    /* two neighbouring slots a variable */
    uint64_t e = __atomic_load_n(&tab[h], __ATOMIC_RELAXED);
    if (__builtin_expect((e >> kTlsfPtrBits) != key, 0)) {
        const uint64_t e0 = e;
        e = __atomic_load_n(&tab[h ^ 1u], __ATOMIC_RELAXED);
        if (__builtin_expect((e >> kTlsfPtrBits) != key, 0)) {
            void* const p = hs_tls_real(control);
            const unsigned long long n = d->plain + 1;
            d->plain = n;
            if (d->busy || !p) return p;                     /* a signal handler inside the owner's own store: nothing kept */
            d->busy = 1;
            int64_t dist = (int64_t)((uintptr_t)p - d->near);
            if (!d->kept && !(dist >= -(1ll << (kTlsfPtrBits - 1)) && dist < (1ll << (kTlsfPtrBits - 1)))) {
                d->near = (uintptr_t)p;                      /* nothing kept yet: this object becomes the reference */
                dist = 0;
            }
            if (dist >= -(1ll << (kTlsfPtrBits - 1)) && dist < (1ll << (kTlsfPtrBits - 1))) {
                const uint64_t w = (key << kTlsfPtrBits) | ((uint64_t)dist & ((1ull << kTlsfPtrBits) - 1));
                const unsigned at = e0 == 0 ? h : e == 0 ? (h ^ 1u) : (h ^ (unsigned)(n & 1u));
                __atomic_store_n(&tab[at], w, __ATOMIC_RELAXED);
                d->kept = 1;
                d->busy = 0;
            } else {
                d->busy = 0;
                /* no message from here: this can run inside a signal handler (the 10 s line counts "not kept") */
                d->unfit = d->unfit + 1;
            }
            return p;
        }
    }
    void* const p = (void*)(d->near + (uintptr_t)((int64_t)(e << (64 - kTlsfPtrBits)) >> (64 - kTlsfPtrBits)));
    const unsigned long long n = d->hits + 1;
    d->hits = n;
    if (__builtin_expect(g_tlsf_check || !(n & 4095u), 0)) {
        d->checked = d->checked + 1;
        if (hs_tls_real(control) != p) d->bad = d->bad + 1;
    }
    return p;
}

/* the calling thread gives its table up (before its thread-local objects are freed) */
static inline void hs_tls_fast_unregister(void)
{
    if (!g_tlsf_mode) return;
    const uintptr_t tp = hs_tls_tp();
    uint64_t* const slot = &g_tlsf_who[hs_tls_who_index(tp)];
    const uint64_t who = __atomic_load_n(slot, __ATOMIC_RELAXED);
    if (tp && (who >> 8) == tp) {
        TlsfThread* const d = &g_tlsf_dir[who & 255u];
        __atomic_store_n(slot, (uint64_t)0, __ATOMIC_RELEASE);          /* from here on: the plain lookup */
        __atomic_store_n(&d->tp, (uintptr_t)0, __ATOMIC_RELEASE);
        __atomic_store_n(&d->claim, 0, __ATOMIC_RELEASE);
    }
}
static inline void hs_tls_fast_key_gone(void*) { hs_tls_fast_unregister(); }

/* the calling thread takes a table (empty) */
static inline void hs_tls_fast_register(int is_main)
{
    if (!g_tlsf_mode) return;
    const uintptr_t tp = hs_tls_tp();
    if (tp == 0 || (tp >> 56) != 0 || tp != (uintptr_t)pthread_self()) {
        if (__atomic_fetch_add(&g_tlsf_no_tp, 1u, __ATOMIC_RELAXED) == 0)
            std::fprintf(stderr, "[tls-fast] %%fs:16 (%llx) is not this thread's pthread_self (%llx): no table for it\n",
                         (unsigned long long)tp, (unsigned long long)(uintptr_t)pthread_self());
        return;
    }
    uint64_t* const slot = &g_tlsf_who[hs_tls_who_index(tp)];
    uint64_t who = __atomic_load_n(slot, __ATOMIC_RELAXED);
    unsigned di;
    if ((who >> 8) == tp) {
        /* this thread pointer already has an entry: this thread registered twice, or a thread that ended
         * without giving it up had the same pointer. Either way: keep the entry, start from an empty table. */
        di = (unsigned)(who & 255u);
        __atomic_store_n(slot, (uint64_t)0, __ATOMIC_RELEASE);
    } else {
        if (who != 0) {                                      /* another live thread's place in the directory */
            __atomic_fetch_add(&g_tlsf_no_room, 1u, __ATOMIC_RELAXED);
            return;
        }
        di = kTlsfDirN;
        const unsigned start = (uint32_t)((uint32_t)(tp >> 4) * 0x85EBCA6Bu) >> 24;
        for (unsigned k = 0; k < kTlsfDirN; k++) {
            const unsigned c = (start + k) & (kTlsfDirN - 1);
            int expect = 0;
            if (__atomic_compare_exchange_n(&g_tlsf_dir[c].claim, &expect, 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) { di = c; break; }
        }
        if (di == kTlsfDirN) { __atomic_fetch_add(&g_tlsf_no_room, 1u, __ATOMIC_RELAXED); return; }
    }
    TlsfThread* const d = &g_tlsf_dir[di];
    /* the reference the kept addresses are distances from: an object of this thread's own, by the plain
     * lookup (this thread has no table yet). The second of two: where an allocator hands a new thread's
     * very first block out of another pool than the rest, the second is among the rest. */
    t_tlsf_probe = 1;
    const uintptr_t near = (uintptr_t)&t_tlsf_probe2;
    std::memset(g_tlsf_tab[di], 0, sizeof g_tlsf_tab[di]);
    d->near = near;
    d->is_main = is_main;
    d->busy = 0;
    d->kept = 0;
    __atomic_store_n(&d->tp, tp, __ATOMIC_RELEASE);
    pthread_setspecific(g_tlsf_key, d);                      /* the third net: hs_tls_fast_key_gone when the thread ends */
    __atomic_fetch_add(&g_tlsf_threads_seen, 1u, __ATOMIC_RELAXED);
    uint64_t expect = 0;
    if (!__atomic_compare_exchange_n(slot, &expect, ((uint64_t)tp << 8) | di, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
        /* another thread took the directory place meanwhile: give the entry back, keep the plain lookup */
        __atomic_store_n(&d->tp, (uintptr_t)0, __ATOMIC_RELEASE);
        __atomic_store_n(&d->claim, 0, __ATOMIC_RELEASE);
        __atomic_fetch_add(&g_tlsf_no_room, 1u, __ATOMIC_RELAXED);
    }
}

/* The end of a thread. compiler-rt frees a thread's thread-local objects in the destructor of its own
 * pthread key. The title's pthread_key_create wrapper passes every destructor through here; the one that
 * lies in compiler-rt's emutls code (next to the plain lookup) is replaced by a function that first takes
 * the thread's table away and then calls the real one: a table is gone before the objects it points to. */
static void (*g_tlsf_emutls_dtor)(void*);
static inline void hs_tls_fast_emutls_gone(void* v)
{
    hs_tls_fast_unregister();
    g_tlsf_emutls_dtor(v);
}
static inline void (*hs_tls_fast_key_hook(void (*dtor)(void*)))(void*)
{
    const uintptr_t a = (uintptr_t)dtor, b = hs_tls_emutls_code();
    if (dtor && !g_tlsf_emutls_dtor && (a - b < 0x400u || b - a < 0x400u)) {
        g_tlsf_emutls_dtor = dtor;
        return hs_tls_fast_emutls_gone;
    }
    return dtor;
}

static inline void* hs_tls_fast_thread(void*)
{
    unsigned long long last_h = 0, last_p = 0;
    int was = -1;
    for (unsigned s = 0;; s++) {
        const int on = g_tlsf_ab > 0 ? !((s / (unsigned)g_tlsf_ab) & 1u) : 1;
        if (on != was) {
            __atomic_store_n(&g_tlsf_on, on, __ATOMIC_RELEASE);
            if (g_tlsf_ab > 0 || was < 0) std::fprintf(stderr, "[tls-fast] %s\n", on ? "on" : "off");
            was = on;
        }
        if (s % 10 == 9) {
            unsigned long long h = 0, p = 0, c = 0, b = 0, u = 0, mh = 0;
            unsigned live = 0;
            for (unsigned i = 0; i < kTlsfDirN; i++) {
                const TlsfThread* const d = &g_tlsf_dir[i];
                h += d->hits; p += d->plain; c += d->checked; b += d->bad; u += d->unfit;
                if (d->tp) { live++; if (d->is_main) mh = d->hits; }
            }
            std::fprintf(stderr, "[tls-fast] 10 s: %llu lookups answered from a thread's own table, %llu the plain way "
                                 "(since the start %llu / %llu, %llu not kept; the main thread's table %llu); %u threads have a table now "
                                 "(%u took one since the start, %u found no room, %u had no usable thread pointer); "
                                 "%llu checked against the plain lookup, MISMATCHES %llu\n",
                         h - last_h, p - last_p, h, p, u, mh, live, (unsigned)g_tlsf_threads_seen, (unsigned)g_tlsf_no_room,
                         (unsigned)g_tlsf_no_tp, c, b);
            last_h = h; last_p = p;
        }
        sleep(1);
    }
    return nullptr;
}

/* once, at start-up, after the settings are read */
static inline void hs_tls_fast_init(void)
{
    const char* e = std::getenv("HS_TLS_FAST");
    int mode = e ? std::atoi(e) : 0;
    e = std::getenv("HS_TLS_FAST_AB");
    g_tlsf_ab = e && std::atoi(e) > 0 ? std::atoi(e) : 0;
    if (g_tlsf_ab && !mode) mode = 1;
    if (mode != 1 && mode != 3) mode = 0;
    if (!mode) return;
    if (mode == 3 && !g_tlsf_emutls_dtor) {
        std::fprintf(stderr, "[tls-fast] the end-of-thread hook of the thread-local library was not found: the main thread only\n");
        mode = 1;
    }
    e = std::getenv("HS_TLS_FAST_CHECK");
    g_tlsf_check = e && *e == '1';
    g_tlsf_base = hs_tls_image_base();
    if (pthread_key_create(&g_tlsf_key, hs_tls_fast_key_gone) != 0) {
        std::fprintf(stderr, "[tls-fast] no pthread key: off\n");
        return;
    }
    std::fprintf(stderr, "[tls-fast] thread-local lookups from a table of the thread's own: %s%s%s\n",
                 mode == 3 ? "every thread the runtime names from here on, and the main thread" : "the main thread only",
                 g_tlsf_check ? " (check: every answer compared with the plain lookup)" : "", g_tlsf_ab ? ", on and off in turns" : "");
    g_tlsf_mode = mode;
    pthread_t th;
    if (pthread_create(&th, nullptr, hs_tls_fast_thread, nullptr) == 0) pthread_detach(th);
    else { g_tlsf_mode = 0; std::fprintf(stderr, "[tls-fast] its thread did not start: off\n"); }
}

/* called BY a thread of the game when it gets its name (the main thread: is_main) */
static inline void hs_tls_fast_named_thread(int is_main)
{
    if (is_main || g_tlsf_mode == 3) hs_tls_fast_register(is_main);
}
#endif
