// Heavenly Sword port defaults, applied before the runtime reads its settings.
// Each is only a default: an explicit environment variable wins.
//
//   SPU_FAST_FLOAT=0  exact SPU float semantics for the SPURS task images.
//                     Native x86 floats (=1) once looked free (13-15 -> 15-19
//                     FPS, "renders the same") but broke Havok's physics in
//                     combat -- see below. The WWS job modules are compiled
//                     native-float-only (HS_SPU_FAST_FLOAT_ONLY) and unaffected.
//   PS3RECOMP_GCM_FLIP_PACING=adaptive  see on_prepare.
//   SPU_MFC_LOOKUP_CACHE=1  each SPU thread remembers its MFC engine instead of
//                     taking the shared registry lock on every MFC channel access
//                     (five workers contended on it). PPU job-list waits
//                     290 -> 206 ms/s. =0 restores the locked lookup.
//   WWSJOB_NATIVE=1   the native WWS job manager (ps3recomp wwsjob_native.c)
//                     runs the SPURS job list instead of the lifted policy
//                     module: the army battle 23-25 -> ~30 FPS. =0 restores the
//                     lifted manager. Notes: docs/wws_job_manager.md.
//   GCM_VBLANK_CATCHUP=1  one guest vblank-handler call per vblank (deliveries
//                     coalesced to ~44/s); the game paces frames and counts its
//                     time step there.
//   HS_FPS60=1        the game's own 60 Hz pacing instead of its 30 Hz lock
//                     (ext/hs_fps.cpp). =0 restores the lock.
#include "port_extension.h"
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <atomic>
#if defined(_MSC_VER)
#include <intrin.h>
#endif

#if defined(HS_PGO_GEN)
#include <chrono>
extern "C" int __llvm_profile_write_file(void);
#endif
/* Job modules built for the native round-toward-zero float path (hs_spu_extra.cmake,
 * HS_HAIR_FLOATS_RZ: the hair and chain job, module word 43069402) must run in that mode
 * whatever the settings say: built that way, their float code is only right there. This adds
 * them to WWSJOB_RZ_MODS (ps3recomp wwsjob_native.c). Called by on_prepare below (PC) and by
 * the PS5 title once it has read hs-env.txt.
 * Why the hair job: with the host's plain floats it worked with not-a-number values in
 * "To Kill a Fox" (PS5 logs 178 and 191; PC from run/saves-aside/ps5-ch4-20261211), which
 * the SPU cannot produce. On this path: 0, and every float result equals the SPU's
 * (SPU_FLOAT_RZ_VERIFY=1, 21.6 billion results in that fight, 0 different; 2026-12-12). */
extern "C" void hs_defaults_rz_mods(void) {
#ifdef HS_HAIR_RZ
    const char* e = std::getenv("WWSJOB_RZ_MODS");
    std::string v = e ? e : "";
    if (v.find("43069402") == std::string::npos) {
        if (!v.empty()) v += ",";
        v += "43069402";
#ifdef _WIN32
        _putenv_s("WWSJOB_RZ_MODS", v.c_str());
#else
        setenv("WWSJOB_RZ_MODS", v.c_str(), 1);
#endif
    }
#endif
}
namespace {
void set_default(const char* name, const char* value) {
#ifdef _WIN32
    if (!std::getenv(name)) _putenv_s(name, value);
#else
    if (!std::getenv(name)) setenv(name, value, 0);
#endif
}
#if defined(_WIN32) || defined(__linux__)
/* The native job code keeps its scratch buffers in per-thread variables. MinGW, the player
 * builder's Windows compiler, ignores __declspec(thread) with a warning, and the five job threads
 * then write over each other's buffers (found 2026-12-27: every level crashed). The build now stops
 * on that warning (CMakeLists.txt); this asks the program itself, once at start-up: two threads
 * each write their own number and read it back after the other has written. */
#if defined(_MSC_VER)
__declspec(thread) volatile int t_tls_probe;
#else
__thread volatile int t_tls_probe;
#endif
bool tls_works() {
    std::atomic<int> wrote{0};
    std::atomic<bool> ok{true};
    auto side = [&](int v) {
        t_tls_probe = v;
        wrote.fetch_add(1);
        while (wrote.load() < 2) std::this_thread::yield();
        if (t_tls_probe != v) ok.store(false);
    };
    std::thread a(side, 1), b(side, 2);
    a.join(); b.join();
    return ok.load();
}
void tls_check() {
    if (tls_works()) { std::fprintf(stderr, "[tls-check] ok\n"); return; }
    std::fprintf(stderr, "[tls-check] FAILED: this build shares per-thread variables between threads (a compiler "
                         "problem). The native job code stays off; please report this line.\n");
    static const char* const off[] = { "HS_FMOD_NATIVE", "HS_SKIN_NATIVE", "HS_BS_NATIVE", "HS_BS_NATIVE_KERNEL",
                                       "HS_FLAGS_NATIVE", "HS_FLAGS_NATIVE_KERNEL", "HS_FLAGS_X4", "HS_FLAGS_X4TEST",
                                       "HS_FLAGS_WAVE", "HS_CLIP_NATIVE", "HS_ANIM_NATIVE", "HS_ANIM_KSEARCH" };
    for (const char* n : off) {
#ifdef _WIN32
        _putenv_s(n, "0");
#else
        setenv(n, "0", 1);
#endif
    }
}
#endif
void on_prepare(const char*) {
#if defined(_WIN32) || defined(__linux__)
    tls_check();
#endif
#if defined(HS_PGO_GEN)
    /* The instrumented build (HS_PGO=gen): the counters go to LLVM_PROFILE_FILE
     * every 10 s; run.ps1 ends the game without an exit. */
    std::thread([] {
        for (;;) { std::this_thread::sleep_for(std::chrono::seconds(10)); __llvm_profile_write_file(); }
    }).detach();
#endif
#if defined(HS_SPU_NEEDS_AVX512) && defined(_MSC_VER)
    /* The lifted SPU job code is built for Zen 5 (AVX-512, hs_spu_extra.cmake
     * HS_SPU_MARCH). On a CPU without it the first job would die on an illegal
     * instruction; say so instead. */
    int r[4];
    __cpuidex(r, 7, 0);                 /* EBX: F 16, DQ 17, BW 30, VL 31 */
    const unsigned need = (1u << 16) | (1u << 17) | (1u << 30) | (1u << 31);
    if (((unsigned)r[1] & need) != need) {
        std::fprintf(stderr, "This build's SPU job code needs an AVX-512 CPU (Zen 4/5). "
                             "Rebuild with -DHS_SPU_MARCH= for any x86-64.\n");
        std::exit(1);
    }
#endif
    /* Exact SPU float semantics for the SPURS task images (the WWS job modules
     * are compiled fast-only and are not affected). With native x86 floats the
     * Havok task (spu_71a901c9...) computed bogus forces: in Chapter 1-1 props
     * exploded and fell through the world with no one near them (RPCS3: they
     * stay), and the debris snowballed Havok's work -- 2k -> 50-95k ops a task,
     * the fight sliding to 16-22 FPS. Exact: props stay, the fight holds 49-57.
     * SPU_FAST_FLOAT=1 for the old native path. */
    set_default("SPU_FAST_FLOAT", "0");
    set_default("SPU_MFC_LOOKUP_CACHE", "1");
    set_default("WWSJOB_NATIVE", "1");
    hs_defaults_rz_mods();
    /* An idle SPURS worker watches its job list this long before returning
     * to the kernel. 2000 us kept five host threads spinning (~20% of each in
     * the army battle) -- cores the PPU and RSX threads share through SMT, and
     * on the PS5 cores we do not have. Prologue battle, three runs each:
     * 2000 us 53.3 FPS avg, 200 us 54.6 (steadiest), 0 us 52.6 (noisiest). */
    set_default("WWSJOB_NATIVE_LINGER_US", "200");
    /* Idle workers sleep (after a 20 us spin) until the game publishes a job,
     * instead of spinning out their linger: ~1.1 cores freed in the prologue
     * battle at the same FPS. Played through 2026-11-30 (prologue -> 1-3, 60
     * FPS, shadows fine). =0 restores the spin. */
    set_default("WWSJOB_NATIVE_SLEEP", "1");
    /* Havok's SPURS tasks (~550 a second in a fight) run on reused host
     * threads instead of a brand-new 256 MB-reserved thread each. 2-2 jar
     * replay (Mimic 2-2-jars-d, SPU_TASK_STATS=1, run/hkpool0 vs hkpool1):
     * collide task start delay 224 -> 18 us, run 1514 -> 574 us; main-thread
     * physics wait 7.4 -> 5.1 s, FPS 58.0 -> 59.7. Default on the PS5 since
     * flight 60. =0 restores a thread per task. */
    set_default("PS3RECOMP_SPU_TASK_POOL", "1");
    /* Per-event logging (SPU task starts, event-queue waits, ...) is on
     * whenever stderr is redirected; hundreds of lines a second through one
     * FILE lock slowed the game. PS3_VERBOSE=1 for debugging. */
    set_default("PS3_VERBOSE", "0");
    set_default("GCM_VBLANK_CATCHUP", "1");
    /* cellGcmSetWaitFlip lets the game build the next frame while the last
     * one is still on its way to the screen, one frame ahead at most (on a
     * PS3 the wait is a command for the RSX, not a stop for the PPU). The
     * display still retires one flip per 60 Hz period, so menus stay at 60.
     * Blocking, the main thread slept ~17% of the battle there. Prologue
     * battle, three runs each: 56.2 -> 59.9 FPS (at the 60 Hz cap). =0
     * restores the wait for the newest flip. */
    set_default("GCM_WAITFLIP_AHEAD", "1");
    /* The FMOD mixer thread keeps FMOD's two DSP locks for the whole SPU mix
     * (it locks them at 0xD21664 / 0xD21674, kicks the mix and waits for it):
     * ~1 ms of every 5.33 ms block on a PS3, 4-7 ms on the PS5. FMOD queues
     * sound connections for the mixer, but the main thread flushes that queue
     * itself on every sound start and stop (the loop check in addInputQueued,
     * DSP release, setFinished, lockDSP): several locked sections in a row,
     * and a late mixer takes the lock back between them, so each section
     * waits out a whole mix (PS5 flight 80: 5-8% of the main thread in 2-2
     * fights, stalls up to 15 ms). With MUTEX_POLITE (ps3recomp sys_mutex.c)
     * the mixer starts its next mix only once the other thread is out of the
     * audio code (the game's audio layer 0xAE0000.. through FMOD ..0xD90000),
     * bounded per mix. Only who gets the lock first changes: any order is one
     * the game allows, and what the mixer computes is the same. The waits that
     * remain are FMOD's own barriers (a stop or release must not return while
     * the mix still uses the sound): one per burst instead of one per section.
     * PC, 2-2 jar replay, mixer held at 4 ms (MUTEX_POLITE_STRETCH_US):
     * main-thread lock waits 1370-1630 -> 530-670 ms a run, audio holes the
     * same (run/aud_*). MUTEX_POLITE=0 turns it off. */
    set_default("MUTEX_POLITE", "D21664,D21674");
    set_default("MUTEX_POLITE_CODE", "AE0000-D90000");
    /* FMOD's mixer thread (FMOD::Thread loop 0xD293D8, pass 0xD206A0) reads
     * the audio port's read index, mixes every block consumed since its last
     * look, then sleeps 3 ms and looks again. A PS3 mixes a block in ~1 ms. The
     * PS5 needs 5-6 ms of the 5.33 in a fight, and with 3 ms of sleep after
     * every pass the mixer cannot keep up above 4.9 ms a block: it drops a
     * whole ring behind (8 blocks) several times a second, each a 37 ms
     * dropout: the sputter (flight 80: 283-303 of 375 mixes per 2 s, 16-23%
     * silence in the 2-2 jar fight). With AUDIO_POLL_THREAD (ps3recomp
     * cellAudio.c / sys_timer.c) that thread's sleep ends with the next audio
     * block and is skipped when a block went by while it mixed. It mixes the
     * same blocks from the same state, only sooner. PC, 2-2 jar replay, mixer
     * held at 5 ms a block (MUTEX_POLITE_STRETCH_US=5000): 11-15% silence and
     * 13-42 dropouts per 5 s -> none but the peak (run/aud_pl0, aud_pl1).
     * AUDIO_POLL_THREAD=0 restores the 3 ms sleep. */
    set_default("AUDIO_POLL_THREAD", "FMOD mixer thread");
#if defined(_WIN32) || defined(__linux__)
    /* The FMOD mixer faster, both parts as on the PS5 since flight 56 and both checked bit-exact on PC: its hottest
     * loops as native code (hs_fmod_native.cpp) and its floats on the CPU's own round-toward-zero mode (image
     * 322471146 = fmodex_spu.elf, the same file on all four discs, compiled for it by HS_SPU_RZ_IMAGES). One block of sound lasts 5.33 ms; on a slower CPU the lifted mixer needs longer and the
     * sound crackles. Intel i7-4790, 2-2 jar fight: 8.1 ms a block and 70 dropouts per 5 s -> 3.1 ms and none.
     * HS_FMOD_NATIVE=0 and SPU_FLOAT_RZ_IMAGES=off (a word, not 0: that names image 0) restore the lifted code;
     * HS_FMOD_NATIVE=2 and SPU_FLOAT_RZ_VERIFY=1 check them in place. */
    set_default("HS_FMOD_NATIVE", "1");
    /* Havok's two programs too (387616796 collide, 269284738 integrate), on for PS5 players since the first release:
     * the CPU's own arithmetic in the SPU's rounding mode instead of the emulation. Proven against other float code:
     * 9.9 billion results with the integer reference, 6.8 million calls with the SPU interpreter, 0 different. */
    set_default("SPU_FLOAT_RZ_IMAGES", "322471146,387616796,269284738");
#endif
#ifdef _WIN32
    /* The threads the frame waits on (ppu main, rsx frame, the SPURS kernel
     * and workers) get a physical core each on the first L3 die, everything
     * else goes to the other die (runtime/platform/thread_place.c). A
     * two-die Ryzen has two such groups, and the scheduler scattered the job hand-offs
     * across them. Prologue battle, three runs each: 52.8 -> 56.1 FPS (+6%),
     * audio clean (no holes, run/pcpinaud). "auto": only where that die has a
     * core for each of them, eight; on fewer it costs speed (2-2 jar fight held
     * to part of a 9950X, two runs each: 4 cores 36-42 FPS placed, 57-58 not;
     * 6 cores 50-53 against 58). =1 places from four cores up, =0 leaves it to
     * the scheduler. (The PS5 title places its threads its own way, HS_PIN.) */
    set_default("PS3_THREAD_PIN", "auto");
    /* Eight logical CPUs or fewer: a physics task waiting on Havok's semaphore gives its CPU away instead of reading
     * the count again and again. On 2 cores / 4 threads the waiting tasks took all of it and the 2-2 jar fight fell to
     * 5-8 FPS, ten runs of ten; with this 50. Same game results. SPU_LLYIELD=0: never, =2: on any PC. */
    set_default("SPU_LLYIELD", "auto");
#elif defined(__linux__)
    set_default("SPU_LLYIELD", "auto");               /* as on Windows, above: on up to eight logical CPUs */
#endif
#if !defined(PS3RECOMP_VK_STATIC_ICD)          /* a desktop window: its name; the frame rate in it only when asked for */
    set_default("PS3_TITLE", "Heavenly Sword");
    { const char* e = std::getenv("HS_SHOW_FPS"); set_default("PS3_TITLE_FPS", e && (std::strchr("1tTyY", *e ? *e : '0') || !std::strcmp(e, "on")) ? "1" : "0"); }
#endif
    set_default("HS_FPS60", "1");
    // Adaptive flip pacing: a flip completes one 60 Hz period after the last
    // one, checked wherever the guest polls, instead of on the next 16 ms
    // tick of the present thread. Gameplay 15-18 -> 21-25 FPS.
    // PS3RECOMP_GCM_FLIP_PACING=tick restores the tick.
    set_default("PS3RECOMP_GCM_FLIP_PACING", "adaptive");
#if defined(PS3RECOMP_RSX_VULKAN)
    /* The Vulkan build (scripts/build_vk.cmd): a window, the register-file
     * draw engine, the guest's own shaders (HLSL -> SPIR-V), and batched draws
     * (one submission per up to 512 draws instead of a GPU wait per draw:
     * army battle 3.5 -> 11 FPS). Khronos validation clean with all four. */
    set_default("PS3RECOMP_VK_WINDOW", "1");
    set_default("PS3RECOMP_RSX_ENGINE", "dispatch");
    set_default("PS3RECOMP_VK_GUEST_PROGRAMS", "1");
    set_default("VK_DRAW_BATCH", "1");
    /* Played through 2026-11-30 (prologue, FMVs, menus, 1-1): prologue army
     * battle ~19 -> ~38 FPS headless together.
     *  - converted-vertex cache: verify mode (=2) byte-exact over ~20 M hits
     *  - the FIFO walker woken by the game's put store
     *  - fences published every 20 us instead of 200 (FMV cellGcmFinish
     *    waits still pass: intro movie played through, no hang)
     * =0 / =200 restore the old behaviour individually. */
    set_default("PS3RECOMP_ENG_VCACHE", "1");
    set_default("PS3RECOMP_GCM_PPU_PUT_KICK", "1");
    set_default("GCM_REF_PACE_US", "20");
#if defined(_WIN32) || defined(__linux__)
    /* The render thread's bookkeeping, done once per change instead of once a draw. Same picture by construction, and the
     * PS5's settings since flights 135, 157, 159 and 199. On a 4-core i7-4790 the render thread is the limit: 2-2 jar
     * fight 29 -> 34 FPS (30.4 -> 25.1 ms a frame, two runs each, 2026-12-24). =0 turns one off. =2 works the answer out
     * the long way too and compares; PROG_CONTENT has no =2 (it would mean off): PS3RECOMP_ENG_PROG_MEMO=2 checks it. */
    set_default("PS3RECOMP_ENG_PIPE_MEMO", "1");      /* pipeline lookup: what did not change since the last draw */
    set_default("PS3RECOMP_ENG_PROG_CONTENT", "1");   /* a pixel program at a new address is recognised by its text */
    set_default("RSX_PLAIN_RUN", "1");                /* register commands that are only stored: one call for a run */
    set_default("RSX_UPLOAD_ROWS", "1");              /* shader constants and programs stored four words at a step */
    set_default("VK_SAME_STATE", "1");                /* a draw with the state of the draw before skips set, pass test, binds */
    set_default("PS3RECOMP_ENG_TEX_ONCE", "1");       /* texture units looked up once per change */
    /* A draw copies only the rows of the 8 KB constant table its vertex shader reads. No =2 compare: it is
     * checked by reading the compiled shaders (SPIR-V), none of which may load a row outside the list. About 1 FPS more on
     * the i7-4790. =2 fills the rows left out with NaN. */
    set_default("VK_CONST_ROWS", "1");
#endif
#endif
#if defined(_WIN32) || defined(__linux__)
    /* The game's store-conditionals off SPU lines as one compare-exchange, no slot lock and no scan of the other
     * threads. PS5 players have it since 0.1.13. Exact: 84 million stores checked. =0 the old way, =2 counts. */
    set_default("PPU_STWCX_VALUE", "1");
    /* The main thread's memory work, on for PS5 players since the first release: the game's vector copy as a native one
     * (58 million copies compared), and its long list walks prefetched in last frame's order (prefetches only). */
    set_default("HS_VCOPY", "1");
    set_default("HS_HIER_PF", "8");
    set_default("HS_REPLAY_PF", "8");
    /* The skinning and face jobs as native code, on for PS5 players since the first release. =2 compares a job with the
     * translated code. */
    set_default("HS_SKIN_NATIVE", "1");
    set_default("HS_BS_NATIVE", "1");
    set_default("HS_BS_NATIVE_KERNEL", "1");
    /* The translated jobs with shorter exits, insertion masks in a register and the start-up clear in one go; on for
     * PS5 players since the first release. LEAN=2: on, and one call in 262,144 is run both ways and compared. */
    set_default("HS_SPU_LEAN", "2");
    set_default("HS_SPU_LEAN_EVERY", "262144");
    set_default("HS_SPU_CTL", "1");
    set_default("HS_SPU_FILL", "1");
    /* Handing a job to the workers, cheaper: the same requests, sooner; on for PS5 players since the first release.
     * JOBWAIT_PAUSE: main's wait for a job list pauses between two looks, which leaves the other half of its core to
     * a worker. Only timing changes. */
    set_default("SPURS_KICK_FAST", "1");
    set_default("SPURS_READY_FAST", "1");
    set_default("WWSJOB_MODULE_KEEP", "1");
    set_default("HS_JOBWAIT_PAUSE", "1");
    /* Cloth: the solver as a native call tree, up to four flags side by side (PS5 players since the first release) and
     * eight constraints of a banner at a time (since 0.1.13; needs AVX2, checked at start). One group in 256 is also
     * run through the native tree, one call in 256 of that through the translated code, and compared. */
    set_default("HS_FLAGS_NATIVE", "2");
    set_default("HS_FLAGS_NATIVE_EVERY", "256");
    set_default("HS_FLAGS_NATIVE_KERNEL", "1");
    set_default("HS_FLAGS_X4", "2");
    set_default("HS_FLAGS_X4TEST", "256");
    set_default("HS_FLAGS_WAVE", "1");
    /* The visibility-culling job as a native call tree with its box test by hand; on for PS5 players since the first
     * release. =0 the translated job, =4 both, compared. */
    set_default("HS_CLIP_NATIVE", "3");
    /* The soldiers' animation lists as several jobs of up to six soldiers instead of one long job a list, so that all
     * workers can take part. The game's list is put back and checked at the wait. PS5 players since 0.1.12. =0: one job. */
    set_default("HS_ANIM_SPLIT", "6");
    set_default("HS_ANIM_SPLIT_MAXP", "64");
    /* The main thread runs waiting jobs itself while it waits for a job list (=2: also through the last wait of a frame;
     * GROUP: also for the loop over the five soldier lists), and jobs behind a barrier that do not depend on it start
     * early (BARRIER_PASS; WWSJOB_BARRIER_CHECK=1 compares). PS5 players since 0.1.12. =0: main only waits. */
    set_default("HS_MAIN_JOBS", "2");
    set_default("HS_MAIN_JOBS_GROUP", "1");
    set_default("WWSJOB_BARRIER_PASS", "1");
    /* The soldiers' animation job as a native call tree with its track sampler by hand and that one's key cache; on for
     * PS5 players since the first release, which also leave root D7E0 to the translated code. =0: the translated job, =2: both, compared. */
    set_default("HS_ANIM_NATIVE", "1");
    set_default("HS_ANIM_NATIVE_KERNEL", "1");
    set_default("HS_ANIM_KEYCACHE", "1");
    set_default("HS_ANIM_NATIVE_SKIP", "D7E0");
    /* More of the same job: the key search by hand (KSEARCH), sampler and key search whole in their kernels (FULL), the
     * blending, quaternion and matrix functions as plain C (LEAF). As PS5 players have it; needs HS_ANIM_LEAF_KERNELS and the
     * roots 6940 and 52C0 (builder/data). Compared call by call with HS_ANIM_NATIVE=2. =0 each: as before. */
    set_default("HS_ANIM_KSEARCH", "1");
    set_default("HS_ANIM_FULL", "1");
    set_default("HS_ANIM_LEAF", "1");
    /* The 60 FPS cap reached instead of 55 to 57: one present a flip, and the next frame's time counted from when the
     * last was due. Prologue battle on a 9950X, by flips: 54.6 -> 59.1 to 59.3 (2026-12-25). Both or neither. On the PS5
     * in every lab flight since 232. */
    set_default("HS_PRESENT_ONCE", "1");
    set_default("PS3RECOMP_GCM_FLIP_CARRY", "1");
    /* Geometry and textures the game has not written since are not read again to see whether they changed; every 16th still
     * is, and compared. PS5 players' settings. Needs the build option HS_STORES_REPORT (port/cmake/hs_spu_extra.cmake, on
     * in builder/data); a program built without it says so in the log and reads everything, as before. =0 each: off. */
    set_default("PS3RECOMP_ENG_RANGE_WATCH_SOFT", "3");
    set_default("PS3RECOMP_ENG_TEX_WATCH", "3");
    /* The cache of converted geometry: a draw's entry may take four places instead of one, so two meshes no longer throw
     * each other out every frame, and its memory is handed out in exact sizes. An entry is used only when key and content
     * match, as before. PS5 players' settings. =1 and =0: as before. PS3RECOMP_ENG_VC_CHECK=1 compares every hit. */
    set_default("PS3RECOMP_ENG_VC_WAYS", "4");
    set_default("PS3RECOMP_VK_GEO_PACK", "1");
#endif
}
const int g_registered = [] {
    PortExtensionCallbacks c{};
    c.prepare = on_prepare;
    return port_extension_register(&c);
}();
}  // namespace
