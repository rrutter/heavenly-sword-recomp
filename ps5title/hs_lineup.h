/* hs_lineup.h: a row of test flights that advances by itself from launch to launch (2026-12-13).
 *
 * One idea is flown per flight, and the drive is not edited by hand. With one eboot that holds every
 * switch (all off), a flight is only a few settings; this lets the title step through them:
 *
 *   <dir>/hs-lineup.txt    one flight a line:  <flight name> <settings file>
 *                          ('#' lines and empty lines are skipped; at most 64 flights)
 *   <dir>/hs-lineup-pos    two numbers: the flights done, and how often the next one was started
 *                          (missing or unreadable: 0 0)
 *   <dir>/<settings file>  NAME=value lines, applied OVER hs-env.txt (which stays the proven set)
 *
 * At a launch the first flight that is not done is taken: its settings are applied and the log says
 * which flight this launch is. A flight is DONE once the title has run HS_LINEUP_FLOWN_SECS seconds
 * with it (default 180): a launch that is closed or dies earlier (the wrong menu, a slip) does not
 * use the flight up, the next launch takes it again. A flight started twice without getting that far
 * is left out at the third launch, so a flight that cannot start does not block the row.
 * The start is written to hs-lineup-pos BEFORE the game starts.
 * When every flight is done, nothing is applied: the drive is back on hs-env.txt alone, the proven
 * set, with no file to swap. No hs-lineup.txt: nothing happens (the title behaves as before).
 *
 * The title reads hs-env.txt twice (before and after its own defaults), so hs_lineup_apply is called
 * after each read: the first call picks the flight, a later call only puts its settings on again.
 *
 * C library calls, setenv and one pthread, so the same file is tested on the PC
 * (run/scratch/lineup_test.sh, Linux build in WSL) before it flies.
 * Returns the 1-based position of the flight taken, 0 for none. */
#ifndef HS_LINEUP_H
#define HS_LINEUP_H
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pthread.h>
#include <unistd.h>

struct hs_lineup_st {
    int picked;                 /* the first call has been made */
    int pos, n, secs;           /* 1-based flight taken (0 none), flights in the row, seconds until it is done */
    char name[64], next[64], file[128], dir[256];
    void (*sayf)(const char*);
};
static hs_lineup_st g_hs_lineup;

/* the flight's settings over what is set now; returns how many, -1 when its file is missing */
static inline int hs_lineup_overlay(bool each)
{
    hs_lineup_st& g = g_hs_lineup;
    char path[512], line[512], msg[768];
    std::snprintf(path, sizeof path, "%s/%s", g.dir, g.file);
    FILE* s = std::fopen(path, "r");
    if (!s) return -1;
    int applied = 0;
    while (std::fgets(line, sizeof line, s)) {
        line[std::strcspn(line, "\r\n")] = 0;
        char* eq = std::strchr(line, '=');
        if (!eq || line[0] == '#') continue;
        *eq = 0;
        setenv(line, eq + 1, 1);
        if (each) { std::snprintf(msg, sizeof msg, "[lineup] flight %s: %s=%s", g.name, line, eq + 1); g.sayf(msg); }
        applied++;
    }
    std::fclose(s);
    return applied;
}

/* after the flight has run long enough: it is done, the next launch takes the next one */
static inline void* hs_lineup_flown_thread(void*)
{
    hs_lineup_st& g = g_hs_lineup;
    for (int left = g.secs; left > 0; ) left = (int)sleep((unsigned)left);
    char path[512], msg[768];
    std::snprintf(path, sizeof path, "%s/hs-lineup-pos", g.dir);
    if (FILE* p = std::fopen(path, "w")) {
        std::fprintf(p, "%d 0\n", g.pos);
        std::fclose(p);
        std::snprintf(msg, sizeof msg, "[lineup] flight %s has run %d s: done. The next launch takes %s", g.name, g.secs, g.next);
    } else
        std::snprintf(msg, sizeof msg, "[lineup] flight %s has run %d s, but hs-lineup-pos cannot be written: the next launch takes it again", g.name, g.secs);
    g.sayf(msg);
    return nullptr;
}

static inline int hs_lineup_apply(const char* dir, void (*sayf)(const char*))
{
    hs_lineup_st& g = g_hs_lineup;
    char path[512], msg[768];
    if (g.picked) {             /* a later call: the same flight's settings once more (hs-env.txt was read again) */
        if (g.pos > 0) {
            const int k = hs_lineup_overlay(false);
            if (k >= 0) { std::snprintf(msg, sizeof msg, "[lineup] flight %s: its %d settings put on again over hs-env.txt", g.name, k); sayf(msg); }
        }
        return g.pos;
    }
    g.picked = 1;
    g.sayf = sayf;
    std::snprintf(g.dir, sizeof g.dir, "%s", dir);
    std::snprintf(path, sizeof path, "%s/hs-lineup.txt", dir);
    FILE* f = std::fopen(path, "r");
    if (!f) return 0;
    static char names[64][64], files[64][128];
    int n = 0;
    char line[512];
    while (n < 64 && std::fgets(line, sizeof line, f)) {
        line[std::strcspn(line, "\r\n")] = 0;
        if (line[0] == '#' || !line[0]) continue;
        char nm[64], fl[128];
        if (std::sscanf(line, "%63s %127s", nm, fl) != 2) continue;
        if (std::strchr(fl, '/') || std::strchr(fl, '\\') || std::strstr(fl, "..")) continue;   /* a file of this folder only */
        std::strcpy(names[n], nm); std::strcpy(files[n], fl); n++;
    }
    std::fclose(f);
    if (n == 0) { sayf("[lineup] hs-lineup.txt holds no flight: the settings of hs-env.txt alone"); return 0; }
    int done = 0, tries = 0;
    std::snprintf(path, sizeof path, "%s/hs-lineup-pos", dir);
    if (FILE* p = std::fopen(path, "r")) {
        const int k = std::fscanf(p, "%d %d", &done, &tries);
        if (k < 1) done = 0;
        if (k < 2) tries = 0;
        std::fclose(p);
    }
    if (done < 0) done = 0;
    if (tries < 0) tries = 0;
    if (done < n && tries >= 2) {
        std::snprintf(msg, sizeof msg, "[lineup] flight %s (%d of %d) was started twice and never ran long enough to count: left out", names[done], done + 1, n);
        sayf(msg);
        done += 1; tries = 0;
    }
    if (done >= n) {
        if (FILE* p = std::fopen(path, "w")) { std::fprintf(p, "%d 0\n", n); std::fclose(p); }
        std::snprintf(msg, sizeof msg, "[lineup] all %d flights are done: the proven settings of hs-env.txt alone", n);
        sayf(msg);
        return 0;
    }
    /* the start first: a launch that dies later is still counted as a start */
    if (FILE* p = std::fopen(path, "w")) { std::fprintf(p, "%d %d\n", done, tries + 1); std::fclose(p); }
    else { sayf("[lineup] hs-lineup-pos cannot be written: no flight taken, the settings of hs-env.txt alone"); return 0; }
    g.pos = done + 1; g.n = n;
    std::strcpy(g.name, names[done]); std::strcpy(g.file, files[done]);
    std::snprintf(g.next, sizeof g.next, "%s", done + 1 < n ? names[done + 1] : "the proven settings alone");
    { const char* e = std::getenv("HS_LINEUP_FLOWN_SECS"); g.secs = e && std::atoi(e) > 0 ? std::atoi(e) : 180; }
    const int applied = hs_lineup_overlay(true);
    if (applied < 0)
        std::snprintf(msg, sizeof msg, "[lineup] THIS LAUNCH IS FLIGHT %s (%d of %d, start %d of 2): %s is missing, the settings of hs-env.txt alone",
                      g.name, g.pos, n, tries + 1, g.file);
    else
        std::snprintf(msg, sizeof msg, "[lineup] THIS LAUNCH IS FLIGHT %s (%d of %d, start %d of 2): %d settings from %s over hs-env.txt; "
                      "done after %d s of running, the launch after that takes %s",
                      g.name, g.pos, n, tries + 1, applied, g.file, g.secs, g.next);
    sayf(msg);
    pthread_t th;
    if (pthread_create(&th, nullptr, hs_lineup_flown_thread, nullptr) == 0) pthread_detach(th);
    else sayf("[lineup] the timer thread did not start: this flight stays not done");
    return g.pos;
}
#endif
