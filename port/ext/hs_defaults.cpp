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
#if defined(_MSC_VER)
#include <intrin.h>
#endif

#if defined(HS_PGO_GEN)
#include <thread>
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
void on_prepare(const char*) {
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
     * battle at the same FPS. Piloted by Russ 2026-11-30 (prologue -> 1-3, 60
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
#ifdef _WIN32
    /* The FMOD mixer faster, both parts as on the PS5 since flight 56 and both checked bit-exact on PC: its hottest
     * loops as native code (hs_fmod_native.cpp) and its floats on the CPU's own round-toward-zero mode (image
     * 322471146 = fmodex_spu.elf, the same file on all four discs and the only one the PC build compiles for it,
     * HS_SPU_RZ_IMAGES). One block of sound lasts 5.33 ms; on a slower CPU the lifted mixer needs longer and the
     * sound crackles. Intel i7-4790, 2-2 jar fight: 8.1 ms a block and 70 dropouts per 5 s -> 3.1 ms and none.
     * HS_FMOD_NATIVE=0 and SPU_FLOAT_RZ_IMAGES=off (a word, not 0: that names image 0) restore the lifted code;
     * HS_FMOD_NATIVE=2 and SPU_FLOAT_RZ_VERIFY=1 check them in place. */
    set_default("HS_FMOD_NATIVE", "1");
    set_default("SPU_FLOAT_RZ_IMAGES", "322471146");
    /* The threads the frame waits on (ppu main, rsx frame, the SPURS kernel
     * and workers) get a physical core each on the first L3 die, everything
     * else goes to the other die (runtime/platform/thread_place.c). Russ's
     * Ryzen 9950X has two dies, and the scheduler scattered the job hand-offs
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
    /* Piloted by Russ 2026-11-30 (prologue, FMVs, menus, 1-1): prologue army
     * battle ~19 -> ~38 FPS headless together.
     *  - converted-vertex cache: verify mode (=2) byte-exact over ~20 M hits
     *  - the FIFO walker woken by the game's put store
     *  - fences published every 20 us instead of 200 (FMV cellGcmFinish
     *    waits still pass: intro movie played through, no hang)
     * =0 / =200 restore the old behaviour individually. */
    set_default("PS3RECOMP_ENG_VCACHE", "1");
    set_default("PS3RECOMP_GCM_PPU_PUT_KICK", "1");
    set_default("GCM_REF_PACE_US", "20");
#endif
}
const int g_registered = [] {
    PortExtensionCallbacks c{};
    c.prepare = on_prepare;
    return port_extension_register(&c);
}();
}  // namespace
