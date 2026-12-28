/* HS_PACE_LOG=1 (measures only, off by default): how long each picture really stays on the PS5's screen. Every flip the graphics library
 * hands to VideoOut passes __wrap_sceVideoOutSubmitFlip (hs.cmake --wrap), whose first call gives the output's handle and starts one
 * thread that sleeps from refresh to refresh and asks which flip is on the screen. Once a second "[pace-held]": pictures up for 1, 2, 3 and
 * 4 or more refreshes, how often that changed from one picture to the next, and the time from the start of the game's frame (main reads
 * the pad in it) to the refresh that shows it. A flip's argument is its number (1, 2, ...), as the library counts its presents. */
#pragma once
#include <cstdint>
extern "C" {
int __real_sceVideoOutSubmitFlip(int32_t handle, int32_t buffer, uint32_t mode, int64_t argument);
int sceVideoOutGetFlipStatus(int32_t handle, uint64_t status[16]);
int sceVideoOutWaitVblank(int32_t handle);
extern volatile long long g_rsx_present_stamp[64];     /* rsx_vulkan_backend.c: present n's frame start, ns of CLOCK_MONOTONIC, 0 = unknown */
extern volatile int g_hs_hold30;                       /* main.cpp */
}
static int32_t g_vo_handle = -1;
static long long vo_now() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000ll + t.tv_nsec; }
static void* vo_watch(void*)
{
    const double period = 1e9 / 59.94;
    long long last = 0, t0 = 0, idx = 0, cur_idx = 0, slept = 0; int64_t cur = 0; int h[5] = {}, n = 0, changes = 0, prev = 0, jumped = 0, ln = 0, k = 0; double sum = 0, worst = 0; char seq[400] = "";
    for (;;) {
        if (sceVideoOutWaitVblank(g_vo_handle) != 0) { usleep(8000); continue; }
        const long long now = vo_now();
        if (last) { const int step = (int)((double)(now - last) / period + 0.5); if (step > 1) slept += step - 1; idx += step < 1 ? 1 : step; }
        else t0 = now;
        last = now;
        usleep(700);                                   /* the flip of this refresh is entered by then */
        uint64_t st[16] = {};
        if (sceVideoOutGetFlipStatus(g_vo_handle, st) != 0) continue;
        const int64_t shown = (int64_t)st[3];
        if (shown != cur) {
            if (cur) {
                const int up = (int)(idx - cur_idx); h[up > 4 ? 4 : up < 0 ? 0 : up]++; n++;
                if (prev && up != prev) changes++;
                prev = up; if (shown != cur + 1) jumped++;
                if (k < 380) k += snprintf(seq + k, sizeof seq - (size_t)k, " %d", up);
            }
            const long long s = shown > 0 ? g_rsx_present_stamp[shown & 63] : 0;
            if (s && now > s) { const double ms = (double)(now - s) / 1e6; sum += ms; if (ms > worst) worst = ms; ln++; }
            cur = shown; cur_idx = idx;
        }
        if (now - t0 >= 1000000000ll) {
            char fs[80] = ""; if (ln) snprintf(fs, sizeof fs, "; frame start to picture %.1f ms, longest %.1f, in %d", sum / ln, worst, ln);   /* flight 254: no stamp ever came on the PS5, cause open; so nothing is said without one */
            fprintf(stderr, "[pace-held] %d pictures in %.1f ms: up for one refresh %d, two %d, three %d, more %d; changes %d; hold %d%s; jumps %d, refreshes slept through %lld | refreshes:%s\n",
                    n, (double)(now - t0) / 1e6, h[1], h[2], h[3], h[4] + h[0], changes, g_hs_hold30, fs, jumped, slept, seq);
            t0 = now; n = changes = jumped = ln = k = 0; slept = 0; sum = worst = 0; seq[0] = 0; for (int& x : h) x = 0;
        }
    }
    return nullptr;
}
extern "C" int __wrap_sceVideoOutSubmitFlip(int32_t handle, int32_t buffer, uint32_t mode, int64_t argument)
{
    static int s_on = -1;                              /* one thread flips: the library's own */
    if (__builtin_expect(s_on < 0, 0)) {
        const char* e = getenv("HS_PACE_LOG"); s_on = e && *e == '1'; g_vo_handle = handle;
        if (s_on) { pthread_t t; const int r = pthread_create(&t, nullptr, vo_watch, nullptr);
            fprintf(stderr, "[pace-held] watching the screen's refreshes: %s\n", r ? "NO THREAD" : "on"); if (!r) pthread_detach(t); }
    }
    return __real_sceVideoOutSubmitFlip(handle, buffer, mode, argument);
}
