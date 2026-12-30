/*
 * ps3recomp game project -- entry point template.
 *
 * This is the runner. It boots a lifted title through the toolkit's PPU
 * scaffold: allocate the flat guest VM, load the PPU ELF named on the command
 * line, register the lifted function table and the HLE NID handlers, start a
 * frame clock, and dispatch the entry OPD.
 *
 * The scaffold does the work; nothing below reimplements it. ppu_load_elf,
 * ppu_recomp_register, ppu_hle_init, ppu_sysprx_register, ppu_fs_register,
 * lv2_init_syscalls and ppu_run all come from the toolkit, compiled into this
 * project from PS3RECOMP_DIR (see CMakeLists.txt). What is left here is the
 * part a port owns: which backend to present through, how the frame clock is
 * paced, and whatever diagnostics the title turns out to need.
 *
 * runtime/ppu/tests/boot_main.cpp in the toolkit is the same boot in its
 * fully-instrumented form -- crash filter, hang watchdog, guest-PC sampling
 * profiler. Read it when a boot goes wrong; copy from it what the title
 * needs. It is deliberately not what a fresh project starts with.
 *
 * The one part that IS duplicated from it is the frame clock below, because a
 * port is expected to change its pacing and a shared one would be the wrong
 * shape for that. It was copied faithfully, comments and all. If a pacing bug
 * is fixed in one of the two, look at the other.
 *
 * This builds on Windows, macOS and Linux. CI builds and runs it against the
 * boot smoke title on the last two, and compile-checks it against clang-cl on
 * the first (tools/check_ppu_scaffold.py).
 */

/* The lifter's generated header, which declares ppu_context and the function
 * table. It comes first: everything below is written against that struct. */
#include "../runtime/platform/freeze_watch.h"
#include "ps3emu/thread_name.h"
#include "ppu_recomp.h"

/* The Win32 names -- Sleep, GetTickCount64, CreateThread, InterlockedIncrement,
 * VirtualAlloc, the scalar typedefs -- from one place. On Windows this is a
 * passthrough to <windows.h>; off Windows the toolkit's shim supplies the same
 * names over pthreads and mmap, so the call sites below are written once. */
#include "win32_compat.h"

#include "port_extension.h"   /* optional build extensions (PORT_EXTENSIONS) */

#include <atomic>
#include <cstdlib>   /* std::atexit */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include "guest_arena.h"   /* the 4 GB aligned guest arena, see alloc_guest_vm */
#endif

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>   /* the main thread's run loop, see run_guest */
#include <pthread.h>
#endif

#ifdef _WIN32
/* timeBeginPeriod: <windows.h> arrives with WIN32_LEAN_AND_MEAN set, which
 * excludes the multimedia timer API, so it is asked for by name -- and after
 * windows.h, since timeapi.h uses UINT. No shim exists off Windows because
 * there is nothing to shim: the 15.6 ms default timer granularity this works
 * around is a Windows problem. */
#include <timeapi.h>
#endif

/* ---------------------------------------------------------------------------
 * What the scaffold gives this file
 * -----------------------------------------------------------------------*/
extern "C" {
uint32_t ppu_load_elf(const char* path);      /* ELF -> guest RAM, returns entry OPD */
void     ppu_recomp_register(void);           /* generated: lifted table -> address map */
void     ppu_hle_init(void);                  /* firmware import NID -> HLE handler */
void     ppu_sysprx_register(void);           /* boot-critical CRT (sys_initialize_tls, ...) */
void     ppu_fs_register(void);               /* cellFs over the real game directory */
void     lv2_init_syscalls(void);             /* the lv2 syscall table */
int      ppu_run(uint32_t entry_opd, uint32_t stack_top);

/* This project's own: load whatever real system PRX modules the title needs
 * into guest RAM and register their exports. stubs.cpp has the empty version
 * a game with no lifted PRX wants. */
void     ps3_load_prx_modules(void);

extern const char* ppu_vfs_root;              /* host dir the PS3 mount points map into */
void     ps3_host_quit(const char* why);      /* cellSysutil.c: REQUEST_EXITGAME, then exit 0 */

/* sys_ppu_thread.c: the main thread's stack, as sys_ppu_thread_get_stack_information
 * reports it. Left at 0 it names VM_STACK_BASE, the first created thread's stack. */
extern uint32_t g_ppu_main_stack_addr;
extern uint32_t g_ppu_main_stack_size;

/* The status the guest handed to sys_process_exit. A title that exits that way
 * never returns through ppu_run, so this is only read on the path where the
 * entry function unwound instead. */
extern int     g_sys_process_exit_called;
extern int32_t g_sys_process_exit_code;

/* Host-provided symbols the runtime and the HLE libraries link against. */
uint8_t* vm_base = nullptr;
extern uint32_t ppu_vm_size;                  /* ppu_loader.cpp: the OOB guard */

/* Guest-callback dispatch. g_ps3_guest_caller is the hook the HLE runtime
 * calls back into recompiled code through -- cellSysutil events and the GCM
 * vblank/flip handlers. ppu_guest_call does the OPD -> dispatch. */
typedef void (*ps3_guest_caller_fn)(uint32_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t);
extern ps3_guest_caller_fn g_ps3_guest_caller;
uint64_t ppu_guest_call(uint32_t, uint64_t, uint64_t, uint64_t, uint64_t,
                        uint64_t, uint64_t, uint64_t, uint64_t);

/* The GCM half of the frame clock. */
void     cellGcmTickVBlank(void);
void     cellGcmTickFlip(void);
int      cellGcm_take_flip_pending(void);
void     cellGcm_rsx_process_fifo(void);      /* drain get -> put */
void     cellGcm_fifo_kick_wait(unsigned ms); /* idle wait, woken by a kick */
unsigned cellGcm_flip_request_count(void);
}

/* ---------------------------------------------------------------------------
 * RSX present backend
 * -----------------------------------------------------------------------*/
/* Vulkan on Windows and Linux, Metal on Apple, and the null backend's headless software
 * path anywhere else -- the same selection runtime/host/host_posix.c and the
 * toolkit's boot harness make. All three expose the same three entry points,
 * so the frame clock below is backend-agnostic.
 * A build with PS3RECOMP_RSX_VULKAN (the runtime exports it) runs on Vulkan,
 * on Windows too: it is the path to the PS5. */
#if defined(PS3RECOMP_RSX_VULKAN)
extern "C" int  rsx_vulkan_backend_init(uint32_t w, uint32_t h, const char* title);
extern "C" void rsx_vulkan_backend_present(void);
extern "C" int  rsx_vulkan_backend_pump_messages(void);
#  define rsx_backend_init    rsx_vulkan_backend_init
#  define rsx_backend_present rsx_vulkan_backend_present
#  define rsx_backend_pump    rsx_vulkan_backend_pump_messages
#  define RSX_BACKEND_NAME    "Vulkan"
#elif defined(_WIN32)
#  error "Windows builds use the Vulkan renderer: configure with -DPS3RECOMP_RSX_VULKAN=ON (the D3D12 one is gone)"
#elif defined(__APPLE__)
extern "C" int  rsx_metal_backend_init(uint32_t w, uint32_t h, const char* title);
extern "C" void rsx_metal_backend_present(void);
extern "C" int  rsx_metal_backend_pump_messages(void);
#  define rsx_backend_init    rsx_metal_backend_init
#  define rsx_backend_present rsx_metal_backend_present
#  define rsx_backend_pump    rsx_metal_backend_pump_messages
#  define RSX_BACKEND_NAME    "Metal"
#elif defined(PS3RECOMP_RSX_VULKAN)
extern "C" int  rsx_vulkan_backend_init(uint32_t w, uint32_t h, const char* title);
extern "C" void rsx_vulkan_backend_present(void);
extern "C" int  rsx_vulkan_backend_pump_messages(void);
#  define rsx_backend_init    rsx_vulkan_backend_init
#  define rsx_backend_present rsx_vulkan_backend_present
#  define rsx_backend_pump    rsx_vulkan_backend_pump_messages
#  define RSX_BACKEND_NAME    "Vulkan"
#else
extern "C" int  rsx_null_backend_init(uint32_t w, uint32_t h, const char* title);
extern "C" void rsx_null_backend_present(void);
extern "C" int  rsx_null_backend_pump_messages(void);
#  define rsx_backend_init    rsx_null_backend_init
#  define rsx_backend_present rsx_null_backend_present
#  define rsx_backend_pump    rsx_null_backend_pump_messages
#  define RSX_BACKEND_NAME    "null (headless software)"
#endif
/* The on-screen frame-rate counter (HS_SHOW_FPS): Vulkan only, the PC build
 * and the PS5 both; the other backends draw none. */
#if defined(PS3RECOMP_RSX_VULKAN)
extern "C" void rsx_vulkan_backend_overlay_fps(int fps);
static void rsx_backend_overlay_fps(int fps) { rsx_vulkan_backend_overlay_fps(fps); }
#else
static void rsx_backend_overlay_fps(int) {}
#endif

/* ---------------------------------------------------------------------------
 * Configuration
 * -----------------------------------------------------------------------*/
/* The flat VM must span every region the PS3 memory map uses, not just the
 * game image: sys_ppu_thread_create puts thread stacks at 0xD0000000, so a
 * smaller arena makes every spawned thread's stack access out of bounds. */
#define VM_SIZE       0x100010000ull   /* the full 32-bit guest space + a 64K guard */
#define STACK_TOP     0x0FF00000u      /* main-thread stack, below the 0x10000000 segment */
#define STACK_SIZE    0x00100000u      /* what the main thread is told it has */
#define WINDOW_WIDTH  1280
#define WINDOW_HEIGHT 720

/* ---------------------------------------------------------------------------
 * Frame clock
 * -----------------------------------------------------------------------*/
/* On real hardware the RSX raises a vblank interrupt about 60 times a second
 * and that is what drives the game's frame loop. With no RSX it is synthesized
 * here: a host thread calls cellGcmTickVBlank/TickFlip, which invoke the
 * handlers the guest registered, and drains the GCM FIFO. Without this the
 * title initialises, registers its handlers and then waits forever.
 *
 * The ticks are driven off real elapsed time rather than off how long present()
 * took. A hidden or occluded window makes present block hard, and pacing the
 * ticks behind it paces the whole game behind it. */
static volatile LONG g_frames_presented = 0;

/* Frames handed to the backend at a guest FLIP boundary -- one per frame the
 * guest actually finished. The presents made before the guest's first flip, so
 * a fresh window is not left blank through a long boot, carry no guest frame
 * and are deliberately not counted. */
extern "C" unsigned ppu_boot_frames_presented(void)
{
    return (unsigned)g_frames_presented;
}

extern "C" int wwsjob_army_order(long long out[7]);   /* wwsjob_native.c, HS_ARMY_ORDER */
extern "C" int hs_lua_recovered(void);                 /* hs_lua_longjmp.cpp */
extern "C" void ps3_sample_trigger(void);              /* thread_place.c: a window of the POSIX sampler starts */
extern "C" void hs_memserv_counts(long* lost, long* rescues);   /* hs_memserv_fix.c */
extern "C" volatile unsigned long long g_rsx_walker_busy_qpc;
extern "C" { extern volatile unsigned long long g_main_usleep_us[2]; extern volatile unsigned g_main_usleep_n[2]; }   /* sys_timer.c: how long main slept */
extern "C" volatile unsigned long long g_rsx_spirv_translations, g_rsx_pipelines_created, g_rsx_pipelines_ns;   /* cellGcmSys.c */
extern "C" volatile unsigned g_hs_main_passes;          /* hs_replay.cpp: the game's update, once a pass of its main loop (0x4F0C68) */
/* What is a frame? A flip the game asked for (one a pass of its main loop, and what the logger on the real PS3 counts).
 * Until 2026-12-25 the [fps] line and the on-screen counter counted presents, and frame_clock can present one flip
 * twice: its last branch presents on the flip count and leaves the pending mark set, so the next round presents the
 * same finished picture again. The line read 2 to 9% high on the PS5.
 * HS_FRAME_COUNT=1: also on every [fps] line: passes of the main loop, presents, and presents with no new flip since
 * the one before ("again"), by the place in frame_clock that made them; first = the same for new flips. The totals
 * since the start are on every line, so the log's last one is the close-out.
 * It also has the time inside the presents (first and again apart; a present waits for the GPU and, when no display
 * image is free, for a refresh) and the time from a flip's first present to the next flip's, for flips with and
 * without a second present.
 * HS_PRESENT_ONCE=1 (off by default, not flown): that last branch takes the pending mark with it.
 * HS_PRESENT_ONCE_AB=<s>: on and off in turns of <s> seconds, a line a turn. PS3RECOMP_GCM_FLIP_CARRY=1 (the cap
 * counted from when a flip was due) then takes the same turns: the two only help together.
 * HS_PRESENT_PAIR=<n> (Vulkan, fix off): <n> times, reads back a flip's first and second present and compares them
 * byte by byte (files hs-pair-a.ppm / -b.ppm in the working folder, overwritten). A check: slow. */
static struct { unsigned last_flip, again[3], first[3], shown;
                long long t_first, in[2], in_max[2], gap[2]; unsigned gaps[2], n[2], cur_again; } s_fc;
extern "C" volatile int g_gcm_flip_carry_off;   /* cellGcmSys.c */
static int present_once(void)
{
    static int s_on = -1, s_ab, s_state; static long long s_next; static unsigned s_fl, s_pr, s_ag; static unsigned long long s_busy;
    if (s_on < 0) {
        const char* e = getenv("HS_PRESENT_ONCE"); s_on = s_state = e && *e == '1';
        e = getenv("HS_PRESENT_ONCE_AB"); s_ab = s_on && e ? atoi(e) : 0;
        if (s_on) fprintf(stderr, "[present-once] a flip is presented once%s\n", s_ab > 0 ? ", in turns with twice" : "");
    }
    if (s_ab <= 0) return s_on;
    LARGE_INTEGER t, f; QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f);
    if (t.QuadPart >= s_next) {
        const unsigned fl = cellGcm_flip_request_count(), ag = s_fc.again[0] + s_fc.again[1] + s_fc.again[2], pr = ag + s_fc.first[0] + s_fc.first[1] + s_fc.first[2];
        if (s_next) {
            const double dt = (double)(t.QuadPart - s_next) / (double)f.QuadPart + s_ab, n = fl > s_fl ? (double)(fl - s_fl) : 1.0;
            fprintf(stderr, "[present-once] turn %s: %u frames in %.3f s = %.2f FPS, %u presents, %u again, render thread %.3f ms a frame\n", s_state ? "on" : "off",
                    fl - s_fl, dt, (double)(fl - s_fl) / dt, pr - s_pr, ag - s_ag, (double)(g_rsx_walker_busy_qpc - s_busy) * 1000.0 / (double)f.QuadPart / n);
            s_state = !s_state; g_gcm_flip_carry_off = !s_state;
        }
        s_next = t.QuadPart + s_ab * f.QuadPart; s_fl = fl; s_pr = pr; s_ag = ag; s_busy = g_rsx_walker_busy_qpc;
    }
    return s_state;
}
#ifdef PS3RECOMP_RSX_VULKAN
extern "C" void rsx_vulkan_backend_request_shot(const char* path);
#endif
static void present_pair(int after, int again)
{
#ifdef PS3RECOMP_RSX_VULKAN
    static int s_left = -1, s_have, s_same, s_diff;
    if (s_left < 0) { const char* e = getenv("HS_PRESENT_PAIR"); s_left = e ? atoi(e) : 0; }
    if (s_left <= 0) return;
    if (!after) { if (!again || s_have) rsx_vulkan_backend_request_shot(again ? "hs-pair-b.ppm" : "hs-pair-a.ppm"); return; }
    if (!again) { s_have = 1; return; }
    if (!s_have) return;
    s_have = 0; s_left--;
    long n[2] = { 0, 0 }; unsigned char* b[2] = { NULL, NULL };
    for (int i = 0; i < 2; i++) if (FILE* f = fopen(i ? "hs-pair-b.ppm" : "hs-pair-a.ppm", "rb")) {
        fseek(f, 0, SEEK_END); n[i] = ftell(f); rewind(f); b[i] = (unsigned char*)malloc((size_t)n[i] + 1);
        if (!b[i] || fread(b[i], 1, (size_t)n[i], f) != (size_t)n[i]) n[i] = 0;
        fclose(f); }
    const int same = n[0] > 1000 && n[0] == n[1] && !memcmp(b[0], b[1], (size_t)n[0]);
    unsigned h = 2166136261u; for (long i = 0; i < n[0]; i++) h = (h ^ b[0][i]) * 16777619u;   /* so that a black or frozen picture shows */
    if (same) s_same++; else s_diff++;
    fprintf(stderr, "[present-pair] flip %u: %s (%ld bytes, hash %08X); same %d, different %d\n", s_fc.last_flip, same ? "same" : "DIFFERENT", n[0], h, s_same, s_diff);
    free(b[0]); free(b[1]);
#else
    (void)after; (void)again;
#endif
}
extern "C" { volatile unsigned long g_present_site[3], g_present_repeat; }
/* HS_HOLD30_AB=<s> (test builds, off by default): every other turn of <s> seconds, starting without, the display shows each picture for at
 * least two refreshes of 60 Hz, so a rate a little above 30 looks even instead of mixing one and two. HS_HOLD30=1: always. The game itself
 * does not change. PS5 only: the call is the graphics library's own (VideoOut's flip rate). An H stands behind the label while it is on.
 * Called once a second, by the thread that presents. */
extern "C" { volatile int g_hs_hold30 = 0; }
#ifdef __PROSPERO__
extern "C" int wsi_videoout_set_flip_rate(int rate);
#endif
#ifdef PS3RECOMP_RSX_VULKAN
extern "C" volatile int g_rsx_overlay_mark;
#endif
static void hold30_second()
{
    static int s_ab = -1, s_all, s_sec;
    if (s_ab < 0) { const char* e = getenv("HS_HOLD30_AB"); s_ab = e ? atoi(e) : 0; if (s_ab < 0) s_ab = 0; e = getenv("HS_HOLD30"); s_all = e && *e == '1'; }
    if (!s_ab && !s_all) return;
    const int want = s_all ? 1 : (s_sec / s_ab) & 1; s_sec++;
    if (want == g_hs_hold30 && s_sec > 1) return;
    g_hs_hold30 = want;
#ifdef PS3RECOMP_RSX_VULKAN
    g_rsx_overlay_mark = want;
#endif
#ifdef __PROSPERO__
    fprintf(stderr, "[hold30] %s, answer %d\n", want ? "on" : "off", wsi_videoout_set_flip_rate(want));
#else
    fprintf(stderr, "[hold30] %s (this machine has no such call: only the mark changes)\n", want ? "on" : "off");
#endif
}
static void present_guest_frame(int where)   /* 0 the tick's pending flip, 1 the loop's pending flip, 2 the loop's flip count */
{
    { const unsigned fc = cellGcm_flip_request_count();
      const int again = s_fc.shown && fc == s_fc.last_flip;
      g_present_site[where] = g_present_site[where] + 1; if (again) g_present_repeat = g_present_repeat + 1;   /* HS_FRAME_COUNTS (hs_geo_guard.cpp) */
      LARGE_INTEGER a, b; QueryPerformanceCounter(&a);
      if (again) { s_fc.again[where]++; s_fc.cur_again = 1; }
      else {
          s_fc.first[where]++;
          if (s_fc.shown && fc == s_fc.last_flip + 1u) { s_fc.gap[s_fc.cur_again] += a.QuadPart - s_fc.t_first; s_fc.gaps[s_fc.cur_again]++; }
          s_fc.t_first = a.QuadPart; s_fc.cur_again = 0;
      }
      s_fc.last_flip = fc; s_fc.shown = 1;
      /* HS_PACE_LOG=1 (hs_replay.cpp has the game's side): the time from picture to picture as they are handed to the display, once a second */
      { static int s_on = -1, len[128], n; static long long last, t0; if (s_on < 0) { const char* e = getenv("HS_PACE_LOG"); s_on = e && *e == '1'; }
        if (s_on) { LARGE_INTEGER q; QueryPerformanceFrequency(&q);
            if (last && n < 128) len[n++] = (int)((a.QuadPart - last) * 10000 / q.QuadPart);
            if (!t0) t0 = a.QuadPart;
            last = a.QuadPart;
            if (a.QuadPart - t0 >= q.QuadPart && n) { char l[900]; int k = 0; for (int i = 0; i < n && k < 880; i++) k += snprintf(l + k, sizeof l - (size_t)k, " %d", len[i]);
                fprintf(stderr, "[pace-out] %d pictures in %.1f ms | from one to the next, tenths of a ms:%s\n", n, (double)(a.QuadPart - t0) * 1e3 / (double)q.QuadPart, l); t0 = a.QuadPart; n = 0; } } }
      present_pair(0, again);
      rsx_backend_present();
      QueryPerformanceCounter(&b); b.QuadPart -= a.QuadPart;
      s_fc.in[again] += b.QuadPart; s_fc.n[again]++; if (b.QuadPart > s_fc.in_max[again]) s_fc.in_max[again] = b.QuadPart;
      present_pair(1, again); }
    /* PORT_PRESENT_SLEEP_MS=<n>: a measurement aid -- hold the render thread
     * n ms after each present, so the game runs at a low frame rate on a fast
     * machine (does its per-frame work grow when frames are slow?). */
    { static int s_ms = -1;
      if (s_ms < 0) { const char* e = getenv("PORT_PRESENT_SLEEP_MS"); s_ms = e ? atoi(e) : 0; }
      if (s_ms > 0) Sleep((DWORD)s_ms); }
    /* This thread increments and guest threads read, so interlocked rather
     * than a volatile ++, which on arm64 is neither atomic nor a fence. */
    InterlockedIncrement(&g_frames_presented);
    /* Backend-neutral frame rate, once a second: "[fps] N". The D3D12 backend
     * also puts it in its title bar; Vulkan (and the PS5) only have this. */
    {
        static LARGE_INTEGER f, t0; static LONG n0;
        LARGE_INTEGER t; QueryPerformanceCounter(&t);
        if (!f.QuadPart) { QueryPerformanceFrequency(&f); t0 = t; n0 = g_frames_presented; }   /* the first line's flips include those before it */
        const double dt = (double)(t.QuadPart - t0.QuadPart) / (double)f.QuadPart;
        if (dt >= 1.0) {
            const LONG n = g_frames_presented;
            static unsigned f0;
            const unsigned f1 = cellGcm_flip_request_count();
            /* and the render thread's busy time per frame: the FIFO walker,
             * decode + draw (cellGcmSys g_rsx_walker_busy_qpc) */
            static unsigned long long busy0;
            const unsigned long long busy = g_rsx_walker_busy_qpc;
            const double frames = (double)(f1 - f0);   /* the game's flips, not our presents (above) */
            const double busy_ms = (double)(busy - busy0) * 1000.0 / (double)f.QuadPart;
            /* + the second's first-time shader work, when there was any */
            static unsigned long long sp0, pl0, pn0;
            const unsigned long long sp = g_rsx_spirv_translations, pl = g_rsx_pipelines_created;
            char extra[96] = "";
            if (sp != sp0 || pl != pl0)
                snprintf(extra, sizeof extra, " | new shaders %llu, pipelines %llu in %.1f ms", sp - sp0, pl - pl0, (double)(g_rsx_pipelines_ns - pn0) / 1e6);
            sp0 = sp; pl0 = pl; pn0 = g_rsx_pipelines_ns;
            /* HS_FLIGHT=<n>: the test flight's number and the seconds since the first line, on every line (the PS5 ends a
             * closed game at once, so the log's last [fps] line is its close-out) */
            static int s_flight = -1; static LARGE_INTEGER s_f0;
            if (s_flight < 0) { const char* e = getenv("HS_FLIGHT"); s_flight = e ? atoi(e) : 0; s_f0 = t; }
            char flight[48] = "";
            if (s_flight > 0) snprintf(flight, sizeof flight, " | flight %d second %d", s_flight, (int)((t.QuadPart - s_f0.QuadPart) / f.QuadPart));
            /* script errors the game recovered from since the start (hs_lua_longjmp.cpp), once there is one */
            char lua[40] = ""; if (hs_lua_recovered()) snprintf(lua, sizeof lua, " | script errors %d", hs_lua_recovered());
            /* the physics tasks' memory requests that were lost and asked again, and 1 ms rescues, in this second and so far (their own log lines stop at 20) */
            char lost[80] = ""; { static long l0, r0; long l1, r1; hs_memserv_counts(&l1, &r1); if (l1 != l0 || r1 != r0) snprintf(lost, sizeof lost, " | requests lost %ld (so far %ld), rescues %ld (%ld)", l1 - l0, l1, r1 - r0, r1); l0 = l1; r0 = r1; }
            char count[960] = "";
            { static int s_on = -1; if (s_on < 0) { const char* e = getenv("HS_FRAME_COUNT"); s_on = e && *e == '1'; }
              if (s_on) {
                  static unsigned p0, a0; static int pt0 = -1;
                  const unsigned p1 = g_hs_main_passes, a1 = s_fc.again[0] + s_fc.again[1] + s_fc.again[2];
                  if (pt0 >= 0) snprintf(count, sizeof count, " | game frames %.1f presents %.1f again %u | so far: game frames %u, flips %u, presents %ld, again %u (tick %u, loop %u, count %u), first %u/%u/%u",
                           (p1 - p0) / dt, (double)(n - n0) / dt, a1 - a0, p1, f1, (long)n, a1, s_fc.again[0], s_fc.again[1], s_fc.again[2], s_fc.first[0], s_fc.first[1], s_fc.first[2]);
                  pt0 = 0; p0 = p1; a0 = a1;
                  const double ms = 1000.0 / (double)f.QuadPart;   /* sums and counts of this second: they add up over any window */
                  const size_t u = strlen(count);
                  snprintf(count + u, sizeof count - u, " | in presents: first %.2f ms in %u, again %.2f ms in %u, longest %.2f and %.2f | to the next flip: after one present %.1f ms in %u, after two %.1f ms in %u",
                           s_fc.in[0] * ms, s_fc.n[0], s_fc.in[1] * ms, s_fc.n[1], s_fc.in_max[0] * ms, s_fc.in_max[1] * ms, s_fc.gap[0] * ms, s_fc.gaps[0], s_fc.gap[1] * ms, s_fc.gaps[1]);
                  /* the two walls, ms a flip: main's sleep in the render fence (guest 0x00B3A2D0, 30 us a turn), its other sleeps, and what the render
                   * thread had free (neither reading and drawing nor presenting) */
                  { static unsigned long long m0[2]; static unsigned c0; const unsigned long long m1[2] = { g_main_usleep_us[0], g_main_usleep_us[1] }; const unsigned c1 = g_main_usleep_n[1];
                    const size_t w = strlen(count);
                    if (frames > 0) snprintf(count + w, sizeof count - w, " | a flip: main sleeps for render %.2f ms (%.1f turns), other sleeps %.2f; render idle %.2f ms, busy %.2f",
                           (double)(m1[1] - m0[1]) / 1e3 / frames, (double)(c1 - c0) / frames, (double)((m1[0] - m0[0]) - (m1[1] - m0[1])) / 1e3 / frames,
                           (dt * 1e3 - busy_ms - (double)(s_fc.in[0] + s_fc.in[1]) * ms) / frames, busy_ms / frames);
                    m0[0] = m1[0]; m0[1] = m1[1]; c0 = c1; }
                  for (int i = 0; i < 2; i++) { s_fc.in[i] = s_fc.in_max[i] = s_fc.gap[i] = 0; s_fc.n[i] = s_fc.gaps[i] = 0; } } }
            fprintf(stderr, "[fps] %.1f rsx %.1f ms/frame (%.0f%% busy)%s%s%s%s%s\n", frames / dt,
                    frames > 0 ? busy_ms / frames : 0.0, busy_ms / (dt * 10.0), extra, lua, lost, count, flight);
            /* HS_ARMY_ORDER=1: frames in which a soldiers' job began before the last battalion job had ended. The totals are on
             * every line, so the log's last one is the close-out. Nothing in seconds without the army. */
            {   static long long a0[7]; long long a[7];
                if (wwsjob_army_order(a) && a[0] != a0[0]) {
                    /* HS_SAMPLE_ARMY=<s1>,<s2>,... (lab, needs HS_ARMY_ORDER=1): a window of the sampler starts by itself in the s-th second in which
                     * the army was on screen, so a profile flight needs no stick press (PS3_SAMPLE=trigger,<secs> and PS3_SAMPLE_WINDOWS) */
                    { static const char* s_at = getenv("HS_SAMPLE_ARMY"); static int s_army; s_army++;
                      if (s_at && *s_at && s_army >= atoi(s_at)) { fprintf(stderr, "[prof] army second %d: a window starts by itself (HS_SAMPLE_ARMY)\n", s_army); ps3_sample_trigger();
                          s_at = strchr(s_at, ','); if (s_at) s_at++; } }
                    char gap[64] = ""; if (a[6] >= 0) snprintf(gap, sizeof gap, " | smallest gap %lld us", a[6]);
                    char held[48] = ""; if (a[5]) snprintf(held, sizeof held, " | held by the test: %lld", a[5]);
                    fprintf(stderr, "[army-order] too early in %lld of %lld frames (%lld soldiers' jobs, %lld battalions late)%s | so far %lld of %lld (%lld, %lld), up to %lld battalions%s\n",
                            a[1] - a0[1], a[0] - a0[0], a[2] - a0[2], a[3] - a0[3], gap, a[1], a[0], a[2], a[3], a[4], held);
                    memcpy(a0, a, sizeof a0);
                }
            }
            /* HS_SHOW_FPS=1 (or true / on / yes; hs-env.txt on the PS5 and in
             * play\ on the PC): the same number on the screen, rounded, in the
             * top-left corner, for videos -- the [fps] line's own count, so
             * the screen and the log always agree. Off by default: then
             * nothing below runs and the backend never draws. */
            static int s_show = -1;
            if (s_show < 0) {
                const char* e = getenv("HS_SHOW_FPS");
                s_show = e && (*e == '1' || *e == 't' || *e == 'T' || *e == 'y' || *e == 'Y' ||
                               ((*e == 'o' || *e == 'O') && (e[1] == 'n' || e[1] == 'N')));
                if (s_show) fprintf(stderr, "[fps] on-screen counter on (HS_SHOW_FPS)\n");
            }
            hold30_second();
            if (s_show) rsx_backend_overlay_fps((int)(frames / dt + 0.5));
            busy0 = busy;
            t0 = t; n0 = n; f0 = f1;
        }
    }
}

#if defined(PS3RECOMP_RSX_VULKAN) && !defined(__PROSPERO__)
/* No graphics, or no window where one was asked for: say what was missing where a player sees it and end, exit code 4,
 * instead of running on without a picture. The same form as no_memory_message. PS3RECOMP_VK_WINDOW=0 (tests without a
 * screen) asks for no window and is not stopped. */
extern "C" const char* rsx_vulkan_backend_why(int init_ok);
static void no_graphics_message(const char* why)
{
    char msg[768];
    snprintf(msg, sizeof msg, "Heavenly Sword could not start its graphics.\n\nThe reason: %s.\n\n"
             "Install the latest driver for your graphics card, then start the game again. The card must support Vulkan.\n", why);
    fputs(msg, stderr); fflush(stderr);
#ifdef _WIN32
    MessageBoxA(NULL, msg, "Heavenly Sword", MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
#else
    { FILE* t = fopen("/dev/tty", "w"); if (t) { fputs(msg, t); fclose(t); } }
#endif
    _Exit(4);
}
#endif

static DWORD WINAPI frame_clock(LPVOID)
{
    ps3_thread_name("rsx frame");   /* profiles; PS3_THREAD_PIN places it by this name */
    const char* title = getenv("PS3_TITLE");
    if (!title || !*title) title = "ps3recomp";

    int rsx_ok = (rsx_backend_init(WINDOW_WIDTH, WINDOW_HEIGHT, title) == 0);
    fprintf(stderr, "[rsx] %s backend init %s\n", RSX_BACKEND_NAME,
            rsx_ok ? "OK -- window open" : "FAILED");
#if defined(PS3RECOMP_RSX_VULKAN) && !defined(__PROSPERO__)
    if (const char* why = rsx_vulkan_backend_why(rsx_ok)) no_graphics_message(why);      /* does not return */
#endif

    unsigned  last_flip = 0;
    /* PORT_VBLANK_US: the synthesized vblank period (default 16667 us, 60 Hz).
     * Kept on a microsecond clock so a non-integral period (16667) is exact. */
    long long vblank_us = 16667;   /* 60 Hz: Heavenly Sword steps its simulation by vblanks */
    if (const char* e = getenv("PORT_VBLANK_US")) { long long v = atoll(e); if (v >= 1000 && v <= 100000) vblank_us = v; }
    LARGE_INTEGER qf; QueryPerformanceFrequency(&qf);
    auto now_us = [&]() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return (long long)(t.QuadPart * 1000000 / qf.QuadPart); };
    long long next_tick = now_us();

    for (;;) {
        /* Wait on the FIFO kick event, not a flat Sleep(4): the runtime
         * signals it when the guest needs the walker now (a dry fence queue,
         * a ring recycle, and, opted in, an SPU write of put). Nothing kicks:
         * the same 4 ms. GCM_FIFO_KICK=0 restores the plain sleep. */
        cellGcm_fifo_kick_wait(vblank_us < 8000 ? 1 : 4);
        long long now = now_us();

        int fired = 0;
        while (now - next_tick >= 0 && fired < 240) {
            cellGcmTickVBlank();
            cellGcmTickFlip();
            /* Present a pending flip BEFORE draining any further. The flip
             * fires at a get==put frame boundary on the guest thread, so the
             * batch held right now is exactly the completed frame; presenting
             * after the drain races the guest's next-frame writes and shows a
             * mixed one. */
            if (rsx_ok && cellGcm_take_flip_pending()) {
                present_guest_frame(0);
                last_flip = cellGcm_flip_request_count();
            }
            /* Drain the FIFO every tick. This is what writes the RSX sync-fence
             * labels the game's per-frame logic blocks on, so it has to keep
             * advancing at 60 Hz even while present() throttles. */
            if (rsx_ok) cellGcm_rsx_process_fifo();
            next_tick += vblank_us;      /* ~60 Hz by default */
            fired++;
        }
        if (fired >= 240) next_tick = now;   /* fell too far behind -- resync */
        if (auto poll = port_extension()->frame_poll) poll();

        /* Drain at the outer cadence too, not only on the 16 ms tick: titles
         * fence every render pass on a label the drain writes, and one wave of
         * those at 16 ms apiece paces the guest into single-figure frame rates.
         * The real RSX writes them in microseconds. */
        if (rsx_ok) {
            if (cellGcm_take_flip_pending()) {
                present_guest_frame(1);
                last_flip = cellGcm_flip_request_count();
            }
            cellGcm_rsx_process_fifo();

            if (rsx_backend_pump() != 0) {
                rsx_ok = 0;              /* window closed */
                /* ...so quit, as the console's Quit Game does, instead of
                 * leaving the game running with no window. */
                ps3_host_quit("window closed");
                continue;
            }
            /* Present on a guest flip. A present on a fixed clock can catch the
             * drain mid-frame and flash a partial one. Before the first flip
             * present freely, so the window is not blank during boot. */
            unsigned fc = cellGcm_flip_request_count();
            if (fc != last_flip) {
                present_guest_frame(2);
                last_flip = fc;
                if (present_once()) cellGcm_take_flip_pending();   /* the mark of the flip just shown; a flip asked for meanwhile still moves the count */
            } else if (fc == 0) {
                rsx_backend_present();
            }
        }
    }
    return 0;
}

/* ---------------------------------------------------------------------------
 * VFS root
 * -----------------------------------------------------------------------*/
/* Derive the directory holding PS3_GAME from the EBOOT path
 * <root>/PS3_GAME/USRDIR/EBOOT.elf -> <root>. $PS3_VFS_ROOT overrides. */
static char s_vfs_root[1024];

static void derive_vfs_root(const char* eboot)
{
    const char* env = getenv("PS3_VFS_ROOT");
    if (env && *env) { ppu_vfs_root = env; return; }

    strncpy(s_vfs_root, eboot, sizeof s_vfs_root - 1);
    for (char* p = s_vfs_root; *p; p++) if (*p == '\\') *p = '/';
    /* strip EBOOT.elf, USRDIR and PS3_GAME */
    for (int i = 0; i < 3; i++) { char* s = strrchr(s_vfs_root, '/'); if (s) *s = 0; }
    if (!s_vfs_root[0]) strcpy(s_vfs_root, ".");
    ppu_vfs_root = s_vfs_root;
}

/* ---------------------------------------------------------------------------
 * Guest VM
 * -----------------------------------------------------------------------*/
#ifdef _WIN32
/* Demand-paging for the flat VM: reserve the whole 4 GB guest space, which
 * costs no commit, and commit each 64 KB page on first access. Every 32-bit
 * guest offset is then valid, so a garbage guest pointer reads zero instead of
 * killing the process. Faults outside the arena fall through untouched. */
static LONG WINAPI vm_commit_veh(EXCEPTION_POINTERS* ep)
{
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
        ULONG_PTR fault = ep->ExceptionRecord->ExceptionInformation[1];
        uintptr_t base  = (uintptr_t)vm_base;
        if (vm_base && fault >= base && fault < base + VM_SIZE) {
            void* page = (void*)(fault & ~(uintptr_t)0xFFFF);
            if (VirtualAlloc(page, 0x10000, MEM_COMMIT, PAGE_READWRITE))
                return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
#else
/* The same demand commit off Windows, through the toolkit's vectored-handler
 * shim (SIGSEGV/SIGBUS -> the handlers, win32_compat.c): a first touch of a
 * reserved page makes its 64 KB read/write and the access re-runs. Used where
 * a writable 4 GB mapping cannot be had up front (a PS5 title's budget). */
#if defined(__PROSPERO__)
extern uint32_t g_vm_premap_gfx_lo, g_vm_premap_gfx_hi;     /* runtime/memory/vm.h (weak) */
#endif
static LONG WINAPI vm_commit_veh_posix(EXCEPTION_POINTERS* ep)
{
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
        ULONG_PTR fault = ep->ExceptionRecord->ExceptionInformation[1];
        uintptr_t base  = (uintptr_t)vm_base;
        if (vm_base && fault >= base && fault < base + VM_SIZE) {
            void* page = (void*)(fault & ~(uintptr_t)0xFFFF);
#if defined(__PROSPERO__)
            /* The one piece the GPU reads as well is backed already: a commit would map a new, empty 64 KB over it. */
            const uint32_t ea = (uint32_t)(fault - base);
            if (fault - base < 0x100000000ull && ea >= g_vm_premap_gfx_lo && ea < g_vm_premap_gfx_hi) {
                static volatile int s_n;
                if (__sync_fetch_and_add(&s_n, 1) < 8) fprintf(stderr, "[geo-rights] a FAULT inside the GPU's range at %08X (fault handler, number %d): rights given again\n", ea, s_n), fflush(stderr);
                return s_n < 1000 && sceKernelMprotect(page, 0x10000, 0x33) == 0 ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
            }
#endif
            if (guest_arena_commit(page, 0x10000) == 0)
                return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

/* HS_GEO: geometry read in place, one switch (off if unset or 0).
 *   1                      the game's vertices are read where they lie, all the time
 *   <seconds>:<letters>    in turns, a letter a turn, over and over: c today's way, n in place, k today's way while a part
 *                          of the draws is also read in place and compared bit by bit. While native main takes turns
 *                          (HS_PN_AB) one letter is one of its turns: HS_PN_AB=5 with HS_GEO=5:kkccnn gives each kind
 *                          with and without native main.
 * What it sets, unless set already: PS3RECOMP_ENG_GEO_INPLACE, _RAW, _CHECK, _CHECK_EVERY and RSX_GEO_TURNS
 * (rsx_draw_engine.c). The freeing guard (hs_geo_guard.cpp) goes on with it. Before the arena is made. */
extern "C" { void ps3_gpu_range_set(uint32_t lo, uint32_t hi, int fix); void ps3_gpu_range_test(void); unsigned ps3_gpu_range_check(const char* when); }   /* spu_vm_pagemap.c */
/* HS_GEO_RIGHTS_FIX=0 (a test): SPU transfers change the range's pages as in flights 243 and 244. */
static void geo_range(uint32_t lo, uint32_t bytes) { const char* f = getenv("HS_GEO_RIGHTS_FIX"); ps3_gpu_range_set(lo, lo + bytes, !(f && *f == '0')); }
static void geo_env(const char* k, const char* v)
{
    if (getenv(k)) return;
#ifdef _WIN32
    _putenv_s(k, v);
#else
    setenv(k, v, 1);
#endif
}
#include "ext/hs_points.h"
static void geo_switch(void)
{
    const char* e = getenv("HS_GEO");
    if (!hs_geo_points) {                /* the freeing guard's places are not all there in this edition: never without the guard */
        const char* p = getenv("PS3RECOMP_ENG_GEO_INPLACE");
        if ((e && *e && strcmp(e, "0")) || (p && atoi(p) > 0)) {
            fprintf(stderr, "[geo] REFUSED: a place the freeing guard needs was not found or is not the same in this edition (%s); geometry goes today's way\n", hs_guard_points_note);
#ifdef _WIN32
            _putenv_s("PS3RECOMP_ENG_GEO_INPLACE", "0"); _putenv_s("RSX_GEO_TURNS", "");
#else
            setenv("PS3RECOMP_ENG_GEO_INPLACE", "0", 1); unsetenv("RSX_GEO_TURNS");
#endif
        }
        return;
    }
    if (!e || !*e || !strcmp(e, "0")) return;
    geo_env("PS3RECOMP_ENG_GEO_INPLACE", "1"); geo_env("PS3RECOMP_ENG_GEO_RAW", "1");
    const char* w = strchr(e, ':');
    if (w) geo_env("RSX_GEO_TURNS", e);
    if (w && strchr(w, 'k')) { geo_env("PS3RECOMP_ENG_GEO_CHECK", "2"); geo_env("PS3RECOMP_ENG_GEO_CHECK_EVERY", "7"); }
    fprintf(stderr, "[geo] HS_GEO=%s\n", e);
}
#if defined(__PROSPERO__)
/* The RSX's local memory in one piece that the GPU may read, before anything touches it. If the console refuses, the
 * geometry goes today's way and the log says so. */
static void geo_memory(void)
{
    extern uint32_t g_vm_premap_gfx_lo, g_vm_premap_gfx_hi;     /* runtime/memory/vm.h (weak) */
    const char* e = getenv("PS3RECOMP_ENG_GEO_INPLACE");
    if (!e || atoi(e) <= 0) return;
    const uint32_t lo = 0xC0000000u, bytes = 0x0FA00000u;       /* 249 MB, up to the next 2 MB; the stacks begin at 0xD0000000 */
    const int r = guest_arena_premap_gpu(vm_base + lo, bytes);
    if (r == 0) { g_vm_premap_gfx_lo = lo; g_vm_premap_gfx_hi = lo + bytes; geo_range(lo, bytes); ps3_gpu_range_test(); ps3_gpu_range_check("at the start"); }
    else { setenv("PS3RECOMP_ENG_GEO_INPLACE", "0", 1); unsetenv("RSX_GEO_TURNS"); }
    fprintf(stderr, "[geo] %u MB of local memory in one piece for the GPU: %s (code 0x%X)\n", bytes >> 20,
            r == 0 ? "ok" : "REFUSED, geometry goes today's way", (unsigned)r);
}
#endif
#if !defined(__PROSPERO__)
/* The PC would not set the game's 4 GB of address space aside: say so where a player sees it, not only in play.log.
 * The same form as hs_cpu_check.c: a box on Windows, the terminal on Linux (play.sh sends stderr to the log), exit 3. */
static void no_memory_message(void)
{
    static const char msg[] = "Heavenly Sword could not start: this PC did not give it the memory it needs.\n\n"
#ifdef _WIN32
        "Close other programs or restart the PC, then start the game again.\n";
    fputs(msg, stderr); fflush(stderr);
    MessageBoxA(NULL, msg, "Heavenly Sword", MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
#else
        "Close other programs and start the game again. If a memory limit is set (ulimit -v), remove it first.\n";
    fputs(msg, stderr); fflush(stderr);
    { FILE* t = fopen("/dev/tty", "w"); if (t) { fputs(msg, t); fclose(t); } }
#endif
    _Exit(3);
}
#endif

static bool alloc_guest_vm(void)
{
    geo_switch();
#if !defined(__PROSPERO__)
    if (const char* e = getenv("PS3RECOMP_ENG_GEO_INPLACE")) if (atoi(e) > 0) { geo_range(0xC0000000u, 0x0FA00000u); ps3_gpu_range_check("at the start"); }
#endif
#ifdef _WIN32
    AddVectoredExceptionHandler(1, vm_commit_veh);
    vm_base = (uint8_t*)VirtualAlloc(NULL, VM_SIZE, MEM_RESERVE, PAGE_READWRITE);
    ppu_vm_size = 0;              /* the whole space is backed; no OOB guard needed */
#else
    /* No vectored exception handlers off Windows, so the arena is mapped up
     * front and lazily backed by the OS: only pages the title touches cost
     * anything. It spans the whole 32-bit space plus the guard, as on Windows.
     * It used to stop below 0xE0000000, but the raw SPU windows (local store
     * and problem-state registers, runtime/spu/spu_raw.c) live from there up.
     * Every load and store a title made into one was reported as an
     * out-of-bounds access and dropped, so a raw SPU was never loaded or
     * started, and sys_raw_spu_create, which clears the registers through
     * vm_base directly, wrote past the end of the mapping. With the whole
     * space backed, ppu_vm_size 0 also gives the loader's bounds check the
     * one-compare fast path Windows already has.
     *
     * mmap, not calloc: vm_commit() hands vm_base + addr to mprotect, which
     * takes page-aligned addresses only. glibc serves an allocation this big
     * from its own mmap chunk and returns a pointer 16 bytes past the page
     * start, so every commit failed with EINVAL and sys_memory_allocate
     * answered ENOMEM to every call. And 4 GB aligned, not merely page
     * aligned: the HLE recovers guest addresses by truncating host pointers
     * to 32 bits, as vm_init() guarantees for the toolkit's own arena (see
     * guest_arena.h). */
    /* PS3RECOMP_VM_DEMAND=1: reserve only, commit 64 KB on first touch
     * (vm_commit_veh_posix). The default on the PS5, where a writable 4 GB
     * mapping counts against the title's memory at once; =0 there maps it. */
    {
        const char* dm = getenv("PS3RECOMP_VM_DEMAND");
#if defined(__PROSPERO__)
        const bool demand = !(dm && *dm == '0');
#else
        const bool demand = dm && *dm == '1';
#endif
        if (demand) {
            vm_base = guest_arena_reserve(VM_SIZE);
            if (vm_base) {
                AddVectoredExceptionHandler(1, vm_commit_veh_posix);
                fprintf(stderr, "[vm] guest arena reserved at %p, committed on demand\n", (void*)vm_base);
#if defined(__PROSPERO__)
                /* HS_PS5_PREMAP_MB=<n>: the first n MiB of guest memory (PS3
                 * main memory is the first 256) as one 2 MiB-aligned
                 * direct-memory mapping instead of 64 KiB units committed on
                 * first touch -- for large pages (flight 27, an A/B). */
                geo_memory();
                extern uint32_t g_vm_premap_end;   /* runtime/memory/vm.h (weak) */
                if (const char* pm = getenv("HS_PS5_PREMAP_MB")) {
                    const uint32_t mb = (uint32_t)atoi(pm);
                    if (mb >= 2 && mb <= 1024) {
                        const size_t bytes = (size_t)(mb & ~1u) << 20;
                        const int r = guest_arena_premap(vm_base, bytes);
                        if (r == 0) g_vm_premap_end = (uint32_t)bytes;
                        fprintf(stderr, "[vm] premap %zu MiB as one 2 MiB-aligned mapping: %s (%d)\n",
                                bytes >> 20, r == 0 ? "ok" : "FAILED, units on demand", r);
                    }
                }
#endif
            }
        } else {
            vm_base = guest_arena_map(VM_SIZE);
        }
    }
    ppu_vm_size = 0;              /* the whole space is backed; no OOB guard needed */
    if (vm_base && ((uintptr_t)vm_base & 0xFFFFFFFFu)) {
        fprintf(stderr, "guest arena at %p is not 4 GB aligned\n", (void*)vm_base);
        guest_arena_unmap(vm_base, VM_SIZE);
        vm_base = nullptr;
    }
#endif
    return vm_base != nullptr;
}

/* ---------------------------------------------------------------------------
 * Main
 * -----------------------------------------------------------------------*/
static void harness_guest_caller(uint32_t opd, uint64_t a0, uint64_t a1,
                                 uint64_t a2, uint64_t a3, uint64_t a4,
                                 uint64_t a5, uint64_t a6, uint64_t a7)
{
    ppu_guest_call(opd, a0, a1, a2, a3, a4, a5, a6, a7);
}

/* ---------------------------------------------------------------------------
 * Running the guest
 * -----------------------------------------------------------------------*/
#if defined(__APPLE__)
/* AppKit only runs on the process's main thread. The Metal backend creates
 * its window and pumps its events with dispatch_sync onto the main queue
 * when it is called from any other thread, as it is from the frame clock.
 * With the guest on the main thread nothing ever serviced that queue: the
 * frame clock blocked in its first rsx_backend_init, no vblank or flip was
 * ever delivered and the FIFO never drained. A title that waits for a flip
 * hangs there. So the guest runs on a thread of its own, with the same
 * 256 MB host stack every guest thread gets (sys_ppu_thread.c), and the
 * main thread turns the run loop until ppu_run returns. Headless runs never
 * touch the main queue, which is why CI does not see the difference. */
struct guest_run { uint32_t entry, stack_top; int rc; volatile int done; };

static void* guest_thread(void* arg)
{
    guest_run* g = (guest_run*)arg;
    g->rc = ppu_run(g->entry, g->stack_top);
    __atomic_store_n(&g->done, 1, __ATOMIC_RELEASE);
    CFRunLoopStop(CFRunLoopGetMain());
    return nullptr;
}

static int run_guest(uint32_t entry, uint32_t stack_top)
{
    static guest_run g;
    g.entry = entry; g.stack_top = stack_top; g.rc = 0; g.done = 0;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256u * 1024u * 1024u);
    pthread_t th;
    int err = pthread_create(&th, &attr, guest_thread, &g);
    pthread_attr_destroy(&attr);
    if (err != 0) {
        fprintf(stderr, "[boot] could not start the guest thread (%d)\n", err);
        return -1;
    }
    /* Short slices: CFRunLoopStop only ends a run that is already going. */
    while (!__atomic_load_n(&g.done, __ATOMIC_ACQUIRE))
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
    pthread_join(th, nullptr);
    return g.rc;
}
#else
static int run_guest(uint32_t entry, uint32_t stack_top) { return ppu_run(entry, stack_top); }
#endif

/* Registered with atexit when an extension has a stop callback; the flag keeps
 * it to one call even if exit is reached twice. */
static void port_extension_stop_once(void)
{
    static std::atomic<bool> stopped{false};
    if (stopped.exchange(true)) return;
    if (auto stop = port_extension()->stop) stop();
}

extern "C" void hs_trap_init(void);   /* test flights: ext/hs_trap.cpp */
extern "C" void ps3_memcmp_init(void);
int main(int argc, char** argv)
{
    hs_trap_init();
    if (argc < 2) {
        printf("usage: %s <PPU ELF>\n", argv[0]);
        return 2;
    }

#ifdef _WIN32
#pragma comment(lib, "winmm.lib")
    /* 1 ms timer resolution. The default granularity is about 15.6 ms, which
     * inflates every shorter wait the title makes and throttles the whole
     * thing. POSIX timers are already fine-grained. */
    timeBeginPeriod(1);
    setvbuf(stdout, NULL, _IONBF, 0);   /* unbuffered: do not lose prints on a kill */
#endif

    printf("=== ps3recomp game runner ===\n");

    /* Build extensions (port_extension.h): null unless one is registered. */
    if (auto prepare = port_extension()->prepare) prepare(argv[1]);
    ps3_memcmp_init();      /* HS_MEMCMP, runtime/platform/fast_memcmp.c */

    if (!alloc_guest_vm()) {
        fprintf(stderr, "ERROR: could not allocate the guest address space\n");
#if !defined(__PROSPERO__)
        no_memory_message();          /* does not return */
#endif
        return 1;
    }

    uint32_t entry = ppu_load_elf(argv[1]);
    if (!entry) {
        fprintf(stderr, "ERROR: could not load %s\n", argv[1]);
        return 1;
    }

#ifndef _WIN32
    /* PS3_FREEZE_WATCH=<seconds without a flip> (test tool; the PS5 title starts it itself): where every thread is, written to
     * PS3_FREEZE_FILE (hs-freeze.txt) past the log. PS3_FREEZE_PRIO: its SCHED_FIFO priority (0 = leave it). */
    if (const char* e = getenv("PS3_FREEZE_WATCH")) if (atoi(e) > 0) {
        const char* f = getenv("PS3_FREEZE_FILE"); const char* q = getenv("PS3_FREEZE_PRIO");
        const int rc = ps3_freeze_watch_start(f && *f ? f : "hs-freeze.txt", atoi(e), q ? atoi(q) : 0, cellGcm_flip_request_count, nullptr);
        fprintf(stderr, "[freeze] watch %s\n", rc ? "FAILED to start" : "on");
    }
#endif

    derive_vfs_root(argv[1]);
    printf("[boot] VFS root: %s\n", ppu_vfs_root);

    ppu_recomp_register();   /* lifted function table -> address map */
    ps3_load_prx_modules();  /* this game's lifted system PRX, if it has any */
    ppu_hle_init();          /* firmware import NID -> HLE handlers */
    ppu_sysprx_register();   /* boot-critical CRT */
    ppu_fs_register();       /* cellFs over the game directory */
    lv2_init_syscalls();     /* the lv2 syscall table */

    /* Install the guest-callback hook, then start the frame clock. It no-ops
     * until the title registers its vblank and flip handlers during init. */
    g_ps3_guest_caller = harness_guest_caller;
    if (auto start = port_extension()->start) start(argv[1]);
    /* stop runs once at process exit, whichever path ends the run. */
    if (port_extension()->stop) std::atexit(port_extension_stop_once);
    CreateThread(NULL, 4u * 1024 * 1024, frame_clock, NULL, 0, NULL);

    printf("\n[boot] dispatching entry OPD 0x%08X (stack top 0x%08X)\n\n",
           entry, STACK_TOP);

    /* A title that reads its own stack bounds (to find data its parent left
     * below the top, say) gets the stack it really runs on. */
    g_ppu_main_stack_addr = STACK_TOP - STACK_SIZE;
    g_ppu_main_stack_size = STACK_SIZE;

    int rc = run_guest(entry, STACK_TOP);
    printf("\n[boot] ppu_run returned %d (entry function unwound)\n", rc);

    /* A title that called sys_process_exit never reaches this line: that path
     * ends in the host exit(). Getting here means the entry function returned
     * instead, so hand back the status the guest published if it published
     * one. Returning a hardcoded 0 would report success for a run that never
     * got anywhere. */
    return g_sys_process_exit_called ? (int)g_sys_process_exit_code : 0;
}
