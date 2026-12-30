#pragma once
/* The program's own settings: what the PS5 version runs with when hs-env.txt does not say otherwise.
 *
 * The player builder writes hs-env.txt only where none exists, so that a player's own changes survive an update. A
 * setting that is new in a version therefore never reaches a player who updates, unless the program itself knows it.
 * A line in hs-env.txt always wins (WWSJOB_HELPERS=0 turns the helper threads off).
 *
 * The list is flight 273's settings, the lab line of v0.1.14, without its logs, counters, tests and stages. Up to
 * v0.1.13 most of them came from the file alone; now the program needs no file. docs/rc_0.1.14_plan.md has every line of 273 with what became of it.
 *
 * One line of the older shipped files is out of date: HS_ANIM_SPLIT=12 was the best without helper threads, 6 is with
 * them. Such a file does not name WWSJOB_HELPERS at all; there, and only there, 12 is taken as "as shipped" and not as
 * the player's choice. The file itself is not changed.
 *
 * Called twice, each time after hs-env.txt was read: as the title starts (the threads' places, the clock and the
 * per-thread variables are set up from it there) and before the game does. `log` gets lines with what was filled in, if anything. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline int hs_env_best(void (*log)(const char*))
{
    static const char* const best[][2] = {
        /* threads, clock, memory */
        { "HS_AUDIO_CPU", "10" }, { "HS_AUDIO_EXCL", "1" }, { "HS_MAIN_EXCL", "1" }, { "HS_MAIN_EXCL_SECS", "15" },
        { "HS_PS5_PREMAP_MB", "512" }, { "HS_TSC_CLOCK", "1" }, { "HS_TLS_FAST", "3" },
        { "HS_TILT_GAIN_X", "1.0" }, { "HS_TILT_GAIN_P", "1.0" },
        /* the game's main thread as native code, on every thread that runs its functions: the two always together */
        { "HS_PN", "1" }, { "HS_PN_ALL", "1" },
        /* job runners */
        { "HS_ANIM_SPLIT", "6" },             /* the soldiers' animation lists in up to six jobs ... */
        { "HS_ANIM_SPLIT_MAXP", "64" },       /* ... each of this size at most */
        { "HS_MAIN_JOBS", "2" }, { "HS_MAIN_JOBS_GROUP", "1" }, { "HS_MAIN_LEND", "1" },
        { "WWSJOB_HELPERS", "2" },            /* two more threads run jobs while the main thread waits */
        { "WWSJOB_HELPERS_LATER", "1" },
        { "WWSJOB_HELP_BATCH", "1" },
        { "WWSJOB_BARRIER_PASS", "1" },       /* cloth, hair and face jobs start early */
        { "HS_ANIM_LATE", "1" },              /* main waits for the soldiers later, where it needs them ... */
        { "WWSJOB_HELPERS_EARLY_ANIM", "1" }, /* ... and the helpers may take their jobs before that */
        { "WWSJOB_MODULE_KEEP", "1" }, { "SPURS_READY_FAST", "1" }, { "WWSJOB_NATIVE_LOG", "0" },
        /* the game's jobs as native code */
        { "HS_SKIN_NATIVE", "1" }, { "HS_BS_NATIVE", "1" }, { "HS_BS_NATIVE_KERNEL", "1" },
        { "HS_ANIM_NATIVE", "1" }, { "HS_ANIM_NATIVE_KERNEL", "1" }, { "HS_ANIM_NATIVE_SKIP", "D7E0" },
        { "HS_ANIM_KSEARCH", "1" }, { "HS_ANIM_KEYCACHE", "1" }, { "HS_ANIM_KEYCACHE_BITS", "14" }, { "HS_ANIM_KEYCACHE_PF", "2" },
        { "HS_ANIM_LEAF", "1" }, { "HS_ANIM_FULL", "1" },
        { "HS_FLAGS_NATIVE", "2" }, { "HS_FLAGS_NATIVE_EVERY", "256" }, { "HS_FLAGS_NATIVE_KERNEL", "1" },
        { "HS_FLAGS_X4", "2" }, { "HS_FLAGS_X4TEST", "256" },
        { "HS_FLAGS_WAVE", "1" },             /* cloth: eight constraints of a banner at a time (flights 221 to 226) */
        { "HS_ARMY2_SKIP", "1" }, { "HS_ARMY2_FAST", "1" }, { "HS_ARMY2_UDIV", "0" },
        { "HS_ARMY3_NATIVE", "3" }, { "HS_ARMY3_NATIVE_SPOT", "1024" },
        /* SPU code, physics tasks, atomics */
        { "HS_SPU_LEAN", "2" }, { "HS_SPU_LEAN_EVERY", "262144" }, { "HS_SPU_CTL", "1" }, { "HS_SPU_FILL", "1" },
        { "SPU_EVSPIN_PAUSE", "0" }, { "HS_HK_NOTES", "1" },
        { "HS_PHYS_HOOK_LEAN", "1" }, { "SPU_IB_LEAN", "1" }, { "SPU_IMAGE_WATCH", "1" },
        { "SPU_JMP_LEAN", "1" }, { "SPU_SELF_FS", "1" }, { "HS_MEMCMP", "1" },
        { "PPU_STWCX_VALUE", "1" },           /* the game's atomics off SPU lines as one compare-exchange (flights 224 to 226) */
        /* drawing */
        { "HS_GEO", "5:nn" },                 /* the GPU reads the game's geometry in place, all the time */
        { "HS_PRESENT_ONCE", "1" }, { "PS3RECOMP_GCM_FLIP_CARRY", "1" },     /* the 60 cap: only the two together hold it */
        { "PS3RECOMP_ENG_VC_WAYS", "4" }, { "PS3RECOMP_VK_GEO_PACK", "1" },
        { "VK_CONST_ROWS", "1" }, { "VK_SAME_STATE", "1" }, { "RSX_PLAIN_RUN", "1" }, { "RSX_UPLOAD_ROWS", "1" },
        { "PS3RECOMP_ENG_RANGE_WATCH", "0" }, { "PS3RECOMP_ENG_RANGE_WATCH_SOFT", "3" }, { "PS3RECOMP_ENG_PROG_CONTENT", "1" },
        { "PS3RECOMP_ENG_PIPE_MEMO", "1" }, { "PS3RECOMP_ENG_TEX_ONCE", "1" }, { "PS3RECOMP_ENG_TEX_WATCH", "3" },
    };
    static int old_file;                      /* seen at the first call: at the second the helpers are filled in, and the file has put its 12 back */
    char line[400]; size_t o = 0; int n = 0;
    const char* split = getenv("HS_ANIM_SPLIT");
    if (split && !strcmp(split, "12") && !getenv("WWSJOB_HELPERS")) old_file = 1;
    if (split && !strcmp(split, "12") && old_file) {
        setenv("HS_ANIM_SPLIT", "6", 1);
        if (log) log("settings: HS_ANIM_SPLIT=6 (the file has an older version's 12)");
        n++;
    }
    /* HS_LOCK_30FPS=1: 30 frames a second at most, one every 33.333 ms (cellGcmSys.c). A period of the player's own wins. */
    const char* lock = getenv("HS_LOCK_30FPS");
    if (lock && *lock == '1' && !getenv("GCM_FLIP_PERIOD_US")) {
        setenv("GCM_FLIP_PERIOD_US", "33333", 1);
        if (log) log("30 FPS lock: on, from HS_LOCK_30FPS=1 in hs-env.txt");
    }
    line[0] = 0;
    for (size_t i = 0; i < sizeof best / sizeof best[0]; i++) {
        if (getenv(best[i][0])) continue;
        setenv(best[i][0], best[i][1], 1);
        n++;
        if (o + strlen(best[i][0]) + strlen(best[i][1]) + 40 > sizeof line) { if (log) log(line); o = 0; }
        o += (size_t)snprintf(line + o, sizeof line - o, "%s %s=%s", o ? "" : "settings not in hs-env.txt:", best[i][0], best[i][1]);
    }
    if (o && log) log(line);
    return n;
}
