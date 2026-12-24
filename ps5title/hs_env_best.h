#pragma once
/* The best proven settings for the job runners, for whatever hs-env.txt does not name (flights 208 to 226, level 5-1).
 *
 * The player builder writes hs-env.txt only where none exists, so that a player's own changes survive an update. A
 * setting that is new in a version therefore never reaches a player who updates, unless the program itself knows it.
 * A line in hs-env.txt always wins (WWSJOB_HELPERS=0 turns the helper threads off).
 *
 * One line of the older shipped files is out of date: HS_ANIM_SPLIT=12 was the best without helper threads, 6 is with
 * them. Such a file does not name WWSJOB_HELPERS at all; there, and only there, 12 is taken as "as shipped" and not as
 * the player's choice. The file itself is not changed.
 *
 * Call it after hs-env.txt is read and before anything reads a setting. `log` gets a line with what was filled in, if
 * anything, and one with the values in use. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline int hs_env_best(void (*log)(const char*))
{
    static const char* const best[][2] = {
        { "HS_ANIM_SPLIT", "6" },             /* the soldiers' animation lists in up to six jobs ... */
        { "HS_ANIM_SPLIT_MAXP", "64" },       /* ... each of this size at most */
        { "HS_MAIN_JOBS_GROUP", "1" },
        { "WWSJOB_HELPERS", "2" },            /* two more threads run jobs while the main thread waits */
        { "WWSJOB_HELPERS_LATER", "1" },
        { "WWSJOB_HELP_BATCH", "1" },
        { "WWSJOB_BARRIER_PASS", "1" },       /* cloth, hair and face jobs start early */
        { "HS_FLAGS_WAVE", "1" },             /* cloth: eight constraints of a banner at a time (flights 221 to 226; off on Windows and Linux) */
        { "PPU_STWCX_VALUE", "1" },           /* the game's atomics off SPU lines as one compare-exchange (flights 224 to 226; off on Windows and Linux) */
    };
    char line[480]; int o = 0, n = 0;
    const char* split = getenv("HS_ANIM_SPLIT");
    line[0] = 0;
    if (split && !strcmp(split, "12") && !getenv("WWSJOB_HELPERS")) {
        setenv("HS_ANIM_SPLIT", "6", 1);
        o += snprintf(line + o, sizeof line - (size_t)o, " HS_ANIM_SPLIT=6 (the file has an older version's 12)");
        n++;
    }
    for (size_t i = 0; i < sizeof best / sizeof best[0]; i++) {
        if (getenv(best[i][0])) continue;
        setenv(best[i][0], best[i][1], 1);
        if (o < (int)sizeof line - 48) o += snprintf(line + o, sizeof line - (size_t)o, " %s=%s", best[i][0], best[i][1]);
        n++;
    }
    if (log) {
        char out[560];
        if (n) { snprintf(out, sizeof out, "settings not in hs-env.txt, at their best values:%s", line); log(out); }
        o = snprintf(out, sizeof out, "job settings in use:");
        for (size_t i = 0; i < sizeof best / sizeof best[0]; i++) o += snprintf(out + o, sizeof out - (size_t)o, " %s=%.12s", best[i][0], getenv(best[i][0]));
        log(out);
    }
    return n;
}
