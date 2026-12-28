// Geometry read in place (PS3RECOMP_ENG_GEO_INPLACE): the game may free a mesh only when the GPU has finished
// the frames that draw it. On the PS3 the RSX fetches vertices as it consumes the command, so "the reference of
// frame n has passed" means "frame n's vertices were read". Here the reference passes when the render thread has
// recorded the frame; the GPU reads later. The converted copies hid that; vertices read in place do not.
//
// scripts/geo_guard.py puts three calls into the lifted code:
//   hs_geo_gate       func_0072BF98, the free queue: "has the reference reached this object's stamp?"
//   hs_geo_immediate  func_0072C07C, an object destroyed at once instead of queued
//   hs_override       func_00B3A2D0 (wait for a reference) and func_00B3C388 (release of a graphics buffer)
//
// HS_GEO_GUARD: 0 (default with the switch off) nothing, the game's own comparison;
//   1 = form W (default with the switch on): the game's comparison stays; where a buffer in local memory is really
//       released (func_00B3C388), wait until the GPU has finished every frame the render thread has walked. The game's
//       state stays exactly what it is without the guard. (First version: the wait was at the queue's comparison. In the
//       2-2 fight that waited about once a second, up to 128 ms, for objects that own no graphics memory; and it missed
//       buffers released without the queue.)
//   2 = form D: the comparison itself uses the GPU's frame: the object stays queued a little longer, nobody waits.
// Waits for a reference outside the end of a frame (loading, shutdown) also wait for the GPU in both forms.
// HS_GEO_GUARD_LOG=1: one line a second with what was destroyed, released and waited for, also with guard 0.
#ifdef _WIN32
#include <windows.h>
#else
#include "win32_compat.h"
#endif
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "ppu_context.h"
#include "hs_points.h"
#ifdef HS_NO_GUARD_POINTS      /* CMakeLists.txt: the lifted code was never given to scripts/guard_points.py */
const int hs_geo_points = 0, hs_late_points = 0;
extern "C" const char hs_guard_counts[]; const char hs_guard_points_note[] = "the lifted code was not prepared by scripts/guard_points.py", hs_guard_counts[] = "guards REFUSED, the lifted code was not prepared by scripts/guard_points.py";
#endif

extern "C" uint8_t* vm_base;
extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
extern "C" uint32_t rsx_draw_engine_gpu_ref(void);      // the last reference whose draws the GPU has finished
extern "C" uint32_t rsx_draw_engine_seen_ref(void);     // the last reference the render thread has walked past
extern "C" void rsx_draw_engine_ask_gpu(void);          // ask the render thread to submit and wait now
extern "C" int rsx_draw_engine_inplace_live(void);       // 0: no draw that reads in place is on the GPU, nothing to wait for
extern "C" volatile unsigned long long g_rsx_guard_waits, g_rsx_guard_us;       // for the "[geo1]" lines
extern "C" void hs_geo_guard_wake(void);                // wake the walker's idle wait (cellGcmSys.c)

namespace {
uint32_t be32(uint32_t ea) { uint32_t v; std::memcpy(&v, vm_base + ea, 4); return __builtin_bswap32(v); }
double now_ms() { static LARGE_INTEGER f; if (!f.QuadPart) QueryPerformanceFrequency(&f); LARGE_INTEGER t; QueryPerformanceCounter(&t); return 1000.0 * (double)t.QuadPart / (double)f.QuadPart; }
struct Count { std::atomic<uint64_t> queued{0}, early{0}, immediate{0}, waits{0}, wait_us{0}, max_us{0}, gaveup{0}, later{0}, buf_local{0}, buf_other{0}, idle{0}, idle_us{0}; } c;

int form()
{
    static int f = -1;
    if (f < 0) {
        const char* on = std::getenv("PS3RECOMP_ENG_GEO_INPLACE"); const char* e = std::getenv("HS_GEO_GUARD");
        f = e && *e ? std::atoi(e) : (on && std::atoi(on) > 0 ? 1 : 0);
        if (f) std::fprintf(stderr, "[geo-guard] form %s\n", f == 2 ? "D (freed when the GPU is done, no wait)" : "W (waits for the GPU before freeing)");
    }
    return f;
}
int logging() { static int l = -1; if (l < 0) { const char* e = std::getenv("HS_GEO_GUARD_LOG"); l = (e && *e == '1') || form(); } return l; }
bool reached(uint32_t ref, uint32_t want) { return (int32_t)(ref - want) >= 0; }

// Wait until the GPU has finished frame `want`. Never for ever: after 200 ms it says so and goes on.
void wait_gpu(uint32_t want, std::atomic<uint64_t>& n, std::atomic<uint64_t>& us)
{
    if (reached(rsx_draw_engine_gpu_ref(), want) || !rsx_draw_engine_inplace_live()) return;
    const double t0 = now_ms();
    double asked = -1.0;
    while (!reached(rsx_draw_engine_gpu_ref(), want)) {
        const double t = now_ms();
        if (t - t0 > 200.0) {
            if (c.gaveup.fetch_add(1) < 16)
                std::fprintf(stderr, "[geo-guard] GAVE UP waiting for the GPU to finish frame %u (finished %u, recorded %u)\n", want, rsx_draw_engine_gpu_ref(), rsx_draw_engine_seen_ref());
            break;
        }
        if (asked < 0.0 || t - asked > 2.0) { asked = t; rsx_draw_engine_ask_gpu(); hs_geo_guard_wake(); }
        if (t - t0 < 0.05) { for (int i = 0; i < 32; i++) YieldProcessor(); } else Sleep(0);
    }
    const uint64_t took = (uint64_t)((now_ms() - t0) * 1000.0);
    n++; us += took;
    __atomic_fetch_add(&g_rsx_guard_waits, 1ull, __ATOMIC_RELAXED); __atomic_fetch_add(&g_rsx_guard_us, (unsigned long long)took, __ATOMIC_RELAXED);
    uint64_t m = c.max_us; while (took > m && !c.max_us.compare_exchange_weak(m, took)) {}
}
void report()
{
    static std::atomic<double> last{0.0};
    const double t = now_ms(); double l = last;
    if (l == 0.0) { last = t; return; }
    if (t - l < 1000.0 || !last.compare_exchange_strong(l, t)) return;
    static uint64_t p[12];
    uint64_t v[12] = { c.queued, c.early, c.immediate, c.waits, c.wait_us, c.gaveup, c.later, c.buf_local, c.buf_other, c.idle, c.idle_us, 0 };
    uint64_t any = 0;
    for (int i = 0; i < 11; i++) any |= v[i] - p[i];
    if (!any) return;
    std::fprintf(stderr, "[geo-guard] destroyed from the queue %llu (%llu before the GPU was done), at once %llu; graphics buffers released: %llu in local memory, %llu elsewhere; "
                         "waits %llu, %llu us (longest ever %llu us), gave up %llu; kept longer %llu; loading waits %llu, %llu us\n",
                 (unsigned long long)(v[0] - p[0]), (unsigned long long)(v[1] - p[1]), (unsigned long long)(v[2] - p[2]), (unsigned long long)(v[7] - p[7]),
                 (unsigned long long)(v[8] - p[8]), (unsigned long long)(v[3] - p[3]), (unsigned long long)(v[4] - p[4]), (unsigned long long)c.max_us.load(),
                 (unsigned long long)(v[5] - p[5]), (unsigned long long)(v[6] - p[6]), (unsigned long long)(v[9] - p[9]), (unsigned long long)(v[10] - p[10]));
    std::memcpy(p, v, sizeof p);
}
}

// The free queue asks per object: the value it compares with the object's stamp.
extern "C" uint32_t hs_geo_gate(uint32_t ref, uint32_t stamp, uint32_t obj)
{
    const int f = form();
    if (logging()) report();
    if (!obj || !reached(ref, stamp)) return ref;
    const bool done = reached(rsx_draw_engine_gpu_ref(), stamp);
    if (!done && f == 2) { c.later++; return stamp - 1u; }
    c.queued++;
    if (!done) c.early++;
    return ref;
}
// Destroyed at once: counted; the wait is at the release of its buffers.
extern "C" void hs_geo_immediate(uint32_t obj, uint32_t counter)
{
    (void)obj; (void)counter;
    if (logging()) report();
    c.immediate++;
}
// func_00B3A2D0(name) returns when the reference has reached the last one the game wrote (its global +0x98; the
// argument is only a text for its time-out message). From func_00B3A5A8 (return address 0x00B3A648) that is the end of
// an ordinary frame and stays as it is; from elsewhere wait for the GPU to finish everything the render thread has walked.
static std::atomic<unsigned long long> s_frame_wait{0};      // for the "[turn]" lines: main's wait at the end of a frame
extern "C" void hs_geo_ref_wait(ppu_context* ctx, void (*body)(ppu_context*))
{
    const uint32_t lr = (uint32_t)ctx->lr;
    LARGE_INTEGER t0, t1; QueryPerformanceCounter(&t0);
    body(ctx);
    while (g_trampoline_fn) { void (*next)(void*) = g_trampoline_fn; g_trampoline_fn = nullptr; next(ctx); }   // finish its tail calls before looking
    if (lr == HS_PT(0x00B3A648u)) { QueryPerformanceCounter(&t1); s_frame_wait += (unsigned long long)(t1.QuadPart - t0.QuadPart); }
    if (lr != HS_PT(0x00B3A648u) && form()) wait_gpu(rsx_draw_engine_seen_ref(), c.idle, c.idle_us);
}
// func_00B3C388(buffer): +8 is its data's address
extern "C" void hs_geo_buffer_release(ppu_context* ctx, void (*body)(ppu_context*))
{
    const uint32_t b = (uint32_t)ctx->gpr[3], data = b ? be32(b + 8u) : 0u;
    if (form() && data >= 0xC0000000u && data < 0xCF900000u) wait_gpu(rsx_draw_engine_seen_ref(), c.waits, c.wait_us);
    if (logging()) {
        static std::atomic<int> said{0};
        if (data && said.fetch_add(1) < 24)
            std::fprintf(stderr, "[geo-guard] buffer %08X data %08X kind %02X%02X from %08X; finished %u recorded %u\n", b, data, vm_base[b + 6u], vm_base[b + 7u],
                         (uint32_t)ctx->lr, rsx_draw_engine_gpu_ref(), rsx_draw_engine_seen_ref());
        if (data) { if (data >= 0xC0000000u && data < 0xCF900000u) c.buf_local++; else c.buf_other++; }
        report();
    }
    body(ctx);
}

// RSX_GEO_TURNS: the processor time main's thread has used, in the time-stamp counter's ticks, for the "[turn]" lines.
extern "C" volatile unsigned long g_hs_main_tid;
extern "C" unsigned long long (*g_rsx_turn_main_cycles)(void);
extern "C" unsigned long long (*g_rsx_turn_main_wait)(void);
#ifdef _WIN32
namespace {
unsigned long long main_cycles()
{
    static HANDLE h; static unsigned long tid;
    if (tid != g_hs_main_tid) { if (h) CloseHandle(h); tid = g_hs_main_tid; h = tid ? OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, tid) : nullptr; }
    ULONG64 v = 0;
    return h && QueryThreadCycleTime(h, &v) ? v : 0;
}
unsigned long long main_wait() { return s_frame_wait; }
const int s_turn_hook = [] { g_rsx_turn_main_cycles = main_cycles; g_rsx_turn_main_wait = main_wait; return 1; }();
}
#endif

/* HS_FRAME_COUNTS=1: once a second, on the main thread, what each candidate for "a frame" counted in that second.
 * hs_main_pass is called at the head of the main loop's step (func_004F0AD4, scripts/geo_guard.py). Counting only. */
extern "C" { extern volatile unsigned long g_present_site[3], g_present_repeat, g_rsx_draws_asked, g_rsx_presents_empty;
             unsigned ppu_boot_frames_presented(void); unsigned cellGcm_flip_request_count(void); unsigned long long cellGcm_flip_completions(void);
             uint32_t rsx_draw_engine_seen_ref(void); }
extern "C" void hs_main_pass(void)
{
    static const bool on = [] { const char* e = getenv("HS_FRAME_COUNTS"); return e && *e == '1'; }();
    if (!on) return;
    static unsigned long long passes = 0, v0[11]; static LARGE_INTEGER f, t0; static unsigned second = 0;
    LARGE_INTEGER t; QueryPerformanceCounter(&t);
    if (!f.QuadPart) { QueryPerformanceFrequency(&f); t0 = t; }
    passes++;
    if (t.QuadPart - t0.QuadPart < f.QuadPart) return;
    const unsigned long long v[11] = { passes, ppu_boot_frames_presented(), g_rsx_presents_empty, g_present_repeat, cellGcm_flip_request_count(),
        cellGcm_flip_completions(), rsx_draw_engine_seen_ref(), g_present_site[0], g_present_site[1], g_present_site[2], g_rsx_draws_asked };
    fprintf(stderr, "[counts] %u: %.4f s; main loop %llu, presents %llu, without a draw %llu, without a new flip %llu, flips asked %llu, completions %llu, references %llu; by place: tick %llu, mark %llu, count %llu; draws %llu\n",
            ++second, (double)(t.QuadPart - t0.QuadPart) / (double)f.QuadPart, v[0] - v0[0], v[1] - v0[1], v[2] - v0[2], v[3] - v0[3], v[4] - v0[4],
            v[5] - v0[5], v[6] - v0[6], v[7] - v0[7], v[8] - v0[8], v[9] - v0[9], v[10] - v0[10]);
    for (int i = 0; i < 11; i++) v0[i] = v[i];
    t0 = t;
}
