# Performance dead ends

The ideas that are still open are in [PERFORMANCE_LEADS.md](PERFORMANCE_LEADS.md).

Ideas we tried to make the port faster that failed, gave no measurable gain, or were dropped
after a look. Written so the next developer can skip them, or retry one knowing what was
different the first time.

How to read it:

- Measured on a jailbroken PS5 unless marked **PC** (a Zen 5 desktop, which is several times
  faster per core and has a much larger cache: a PC result is not a guide to the PS5).
- A **flight** is a numbered PS5 test build, flown by playing the game. Most flights compare an
  idea switched on and off in alternating turns of 5 to 20 seconds inside one session, so both
  halves see the same fight.
- FPS figures are gameplay (fights), not menus or movies. With 5 s turns, one flight's on-minus-off
  difference has a standard error of about 0.2 FPS, so anything under about 0.4 FPS is noise.
- Every idea here was **exact** (checked against the original code path, same results) unless
  the row says otherwise. Being exact and correct did not make it faster.
- Names in backticks are the port's own switches, kept so this record matches our logs. Not all
  of them exist in this repository.
- "Not kept" is not a ban: a retry under a different setup is fair, if it says what changed.

## Background in two lines

The PS3 game runs its heavy work as short SPU jobs (animation, army, cloth, culling, batch
render, physics) on five job workers while the main thread waits for them. On the PS5 the main
thread mostly waits on the *length* of a few long jobs, not on how many workers there are or how
fast a worker wakes up. Most of the dead ends below are some form of that lesson.

## The list

| Idea | What we did | Result (numbers) | Why it didn't help |
|---|---|---|---|
| **SPU jobs and the job system** | | | |
| A sixth job worker / a sixth job lane | Tried three times: an extra lane, an extra SPURS worker on its own core (PC), and an extra SPURS worker in the prologue battle (flight 130) | -13% at first; PC main's wait 200 against 193 ms/s, FPS 69.3 against 68.3; PS5 prologue fight 25.4 against 26.5 FPS. Seven workers never reached gameplay | Main waits on the run time of the long jobs, not on worker count. The workers are about two thirds idle already. **Correction (December 2026): the PS5 result is void.** Its profile shows the sixth worker asleep for the whole flight, so six workers were never tested there. The game's job list has room for exactly six runners, and the helping main thread uses the sixth place, so an extra SPURS worker is still not the way. Helper threads that share that place are: +0.66 +- 0.26 FPS with two of them (flight 208). See [the leads](PERFORMANCE_LEADS.md) |
| Spinning job workers instead of sleeping | Workers busy-wait for new jobs | Neutral | Same reason: the wait is job run time, not wake-up time |
| Main thread runs queued jobs while it waits (`HS_MAIN_JOBS=1`, `=2` also through the final drain) | Main becomes a sixth runner during its job waits (flights 137, 143, Dawn Siege) | No gain, twice; main found only 2 animation jobs to take in a whole flight | The jobs main waits for are already running on a lane; a sixth runner takes a sixth of a queue. **Caveat:** later, with the animation lists cut into pieces, the same switch gained +0.7 FPS in another level (there were then queued pieces to take) |
| Run the waited-for job first | Looked at, not built | - | The game waits for every earlier job in the list, so jumping the queue ends nothing sooner |
| Main runs culling jobs during its culling spin (`HS_CLIP_SPIN=1`), and the same while lending its core (`=2`) | Flights 185, 191 | -0.17 FPS (10 of 32 turns better); -0.44 FPS with lending (a loss) | About 70 jobs a second moved to main; the spin was not what held the frame |
| Main's lent core follows the job main waits for (`HS_MAIN_LEND=2`) | On top of the kept fixed lend (flight 145) | -0.1, +1.0, -0.6, +0.1 FPS by stretch: no gain | Its counters showed the real cause: one long army job a frame, alone, while four lanes sit idle. The plain lend is kept; three variants on top of it all lost |
| Animation lists handed out as more, shorter jobs (`HS_ANIM_SPLIT=12`) | Lists cut at safe points (flight 170, Dawn Siege) | 29.27 FPS on, 29.31 off; main's wait 105 against 110 ms/s | The wait moved from "4 lanes busy, jobs queued" to "5 lanes busy": it is the animation work itself. **Caveat:** in a level with free lanes (5-1) the same switch gained +0.4 FPS and was kept. Since builder 0.1.12 the pieces are 6 soldiers, with helper threads. Test in the level that matters |
| Splitting one long animation job between two workers | Looked at, not built | - | All five lanes were already running equal long jobs side by side; no idle lane to take a half |
| Whole animation job as one native call tree | Flight 131 | Transfer time -5%, worse than the hand-written keyframe sampler alone (-10%) | The tree's control overhead ate the gain; only the sampler kernel was kept |
| More hand-tuning of the animation job (key cache look-ahead, sampler taking every track, the joint-table loop by hand, a 16x larger key cache) | Flights 166, 167, 169; key cache PC only | Long job 6.19 against 6.19 ms, 6.23 against 6.19, 6.26 against 6.23 (PC -3%); PC cache hits 76% to 96% with job time unchanged | The job is stuck near 6.1 to 6.2 ms on cache misses, not instructions: one hand-written loop fell to a sixth of its time, but the rest of the function (cold code, cold data) cost the same. Do not hand-write more of it |
| Army simulation job as a native call tree (`HS_ARMY2_NATIVE=1`) | Flight 139, two runs, 20 s turns | PS5 362 to 364 us a job on against 363 to 366 off; PC -28 to -37% | The PC is not a guide for a native tree's speed on the PS5 |
| Army job: remember a repeated divide (`HS_ARMY2_MEMO=1`) | Flight 150 | +0.2 FPS (noise); the job 2 to 5% *longer* on the PS5 (PC 9% shorter) | The profile had counted the whole stretch of code that begins at the divide, not the divide. Comparing and restoring the inputs cost as much as the divide |
| Army job: the same divide in one step (`HS_ARMY2_UDIV`) | Flight 173, 5-1 | 27.9 FPS on, 27.9 off; job time within 1% | Same: the divide was never the cost |
| Second army job as a native call tree (`HS_ARMY3_NATIVE=1`) | PC only, not flown | Slower on the PC (639 to 752 us a job) | 80% of it is a sort; a hand-written sort was what worked |
| Batch render job as a native call tree (`HS_BREN_NATIVE=1`) | Flight 197, 5-1 | -0.28 +- 0.24 FPS over 32 turns; PC job 14% shorter | Main is not waiting on these jobs enough for a shorter job to show |
| Cloth: four cloth jobs at a time on the helping main thread (`WWSJOB_HELP_BATCH`) | Flight 181 | +0.04 FPS (15 of 30 turns) | Main's wait ends when the workers' last job does; more cloth per visit does not shorten it. **Changed since:** with two helper threads doing the same (flight 212), the drain got 0.38 ms a frame shorter; kept, on since 0.1.12 |
| Cloth: a lone cloth job on the hand-written loop (`HS_FLAGS_NATIVE=1`) | Flight 183 | +0.14 FPS (15 of 27), noise | Only about 190 such jobs a second take this path; the rest already batch |
| SPU job start without the C library's setjmp (`SPU_JMP_LEAN`) | Flight 182 | -0.26 FPS (12 of 27); the shortest jobs 1 us shorter | Works, too small to show (a system call per job on the PS5, but only ~1 us) |
| Skip a job whose output did not change (exact memo) | Read-only output census of every job in 5-1, then an exact memo for the face job | 5-1's waited-on jobs repeat a whole answer 0.0% of the time; face job memo: 0 exact repeats in 737k jobs | The face job's inputs drift a hair every frame; its output only looks the same because the drift is below the vertex format's precision. An exact memo finds nothing; a "close enough" memo would change the game |
| `__restrict` on the SPU local-store pointer in lifted job code | PC, all job modules | Animation job 1.02 to 1.07 ms before and after, 54.8 FPS: neutral | The job code is not alias-bound; its time went to the dispatch machinery |
| Folding the SPU interrupt enable/disable "branch to next" sites in the lifter | PC | Dispatches per job 24k to 10k; CPU cycles per job unchanged | Dispatch was cheap; the cost is the arithmetic |
| **Main thread (PPU) code and placement** | | | |
| Thread and cluster placement beyond "main alone on core 0" (named threads pinned, main on the second cache cluster, workers on cluster A) | Flights 22, 44, 105, 106; PC pinning too | -4%, -0.6, -2.2 and -0.9 FPS; one early pinning froze the game; PC 50.6 against 53.4 | Cross-cluster hand-offs cost about 500 ns a cache line, more than a private L3 gains. Five placement flights lost; we would not fly a sixth |
| Three more logical CPUs for the title | Flight 108 | The system refuses them | Only reachable by patching the system, which can take the console down |
| Choosing the place in memory of the hottest animation function (`HS_ANIM_PLACE`) | Flight 214, 5-1: 16 identical copies, timed in turns | All within 2.4% of each other, no pattern | On a PC, unlucky memory pages made one copy of the same code up to 40% slower. The PS5 shows nothing of the kind |
| Hot-function link order | Two lists | Neutral (first list), then worse (flight 92) | Main is memory-latency bound, not instruction-fetch bound |
| Out-of-line guest loads and stores (`PPU_NO_INLINE_LOADS`) | Flight 39 | Half the code size, half the FPS | The extra calls cost far more than the smaller code saved; the code-size-versus-cache theory was not supported |
| More guest registers as C locals (CTR/XER, r14 to r31) | Flights 35, 37 | CTR/XER 12.95 against 14.5 FPS; r14 to r31 -3%; neutral on the PC | Not settled; reverted |
| `__restrict` on the PPU context | PC | 71.5 / 70.5 / 71.9 FPS against the same: neutral | The lifter's register snapshots already cover most of it |
| HLE inline accessors (lightweight mutex and others) | Flight 34 | No gain | - |
| Thread-local lookups from a per-thread table, main thread only (`HS_TLS_FAST=1`) | Flight 189 | -0.09 FPS (11 of 24) | Main does 7% of the lookups. (All threads, `=3`, read +0.26 +- 0.14 over three flights: open, too small for turns to prove) |
| Leaner reservation scan at guest atomic stores (`PPU_STWCX_LEAN`) | Flight 190 | -0.23 FPS (11 of 27) | The scan was already cheap |
| Six more prefetch points for main's list walks | Flight 188 | +0.22 FPS, standard error 0.30 | The 25 existing points are worth about +1 FPS; fix the weak guessers before adding points |
| Prefetch points without their position index (`HS_REPLAY_LIGHT=1`) | Flights 187, 193, 194 | +0.35, +0.07, +0.1 FPS: never a loss, never proven | Without the index the biggest walk's guesses are right 5% of the time instead of 95%; the prefetches are wasted and FPS does not move |
| Clock source, real-time scheduling, a kernel poke for job wake-ups | PS5 | Neutral | Wake-up latency is not the wait |
| Coherence bitmap exported as a plain array in the store guard | PC | 6% slower | Reverted |
| Main warming memory during its waits; main sleeping instead of spinning during a lend; a cheaper shared job lock | Looked at, not built | About 0.2 ms at most | The lent worker already shares main's cache; the rest is too small |
| **Havok physics** | | | |
| Havok helper threads (`HS_HK_HELPERS=1`) | Flight 199, 5-1, 87 on/off turns | +0.04 +- 0.17 FPS, better in 22 of 44 pairs | Main's physics wait is real physics work (a physics task is computing during almost all of it); extra threads did not shorten it |
| Native Havok call trees that use DMA, channels and lock lines (`HS_PHYS_NATIVE=2`) | Flights 102 to 104 | Correct (962 M operations checked, 0 mismatches) but Havok tasks slower three flights running | Cause not settled (one suspect: about three times as many calls into the runtime); parked as a speed item. **Tried again on the PC, December 23, 2026**, in turns within one 2-2 run, two builds: collide jobs 10 and 14% slower, the solver 10 and 13%, the main thread's physics step 11 and 13%. Not flown again |
| A native Havok semaphore | Not built | - | A timeline showed a Havok task computing during 99% of main's wait: no hand-off gaps to save |
| Blocking instead of spinning in SPU lock-line waits (`SPU_LR_BLOCK`); a slower spin (`SPU_EVSPIN_PAUSE=64`) | Flights 85, 87, 91 | Havok wait per hand-off 0.69 to 0.95 ms, and 0.50 to 0.74 ms: worse | A slower or sleeping waiter hands the semaphore over later |
| Register promotion and whole-function merging of the Havok and audio SPU images | PC and PS5 | No gain, or slower | - |
| **Render thread** | | | |
| Render thread alone on its own CPU (`HS_RSX_ALONE=12`) | Flights 140, 147 | -0.4 FPS, -0.9 with lending; the render thread itself only 1 to 3 ms quicker | The heavy levels were capped by main and its job waits, and the workers lost a CPU |
| Fewer render sync points (label writes no longer start a new epoch) | PC | No change: about 140k epochs a second remained | They come from walk starts, which are real sync points |
| Skip geometry hashing for memory nobody wrote, using a page write watch (memory protection) | Flights 132 to 134b | Saved render time, but the game froze in chapter 1-1 with it on | The page-protection form is not safe on the PS5. A software write watch replaced it and was kept |
| Merging the repeated wreckage draws (the 5-1 wreck field) | Draw census (flight 197), not built | Pieces repeat 8 to 31 times a mesh, but two thirds are not drawn back to back and every piece has its own vertex constants | A true merge needs per-instance constants (a second version of every vertex shader). The late 5-1 drop is physics on main, not draws |
| A second render stage on its own thread; the render thread next to the audio mixer's core | Looked at, not built | The mixer core is about 66% busy | No free core in the seconds that matter; sharing the mixer's core brings audio dropouts back |
| **Build flags and code generation** | | | |
| AVX2 build (whole build and SPU only) | PC and PS5 | Slower | Partly a bug: one AVX2 float block ignored the fast-float switch (fixed later for the PC). The PS5 stays on its own target |
| Profile-guided optimisation of the lifted code | PC | -8% | Not investigated further |
| `-Os` for the lifted sources; no inline range check; `-fomit-frame-pointer` | Flights 38, 40 | Neutral; -3% size only | Code size is not the limit |
| Turning the instruments off (sampler trigger, wait log, job census) | Flight 136, Dawn Siege | 24.9 / 23.0 FPS against 24.8 / 23.2 with them on | They cost nothing; turning logging off is not a speed-up |

## Lessons that cost us the most time

1. **The PC is not a guide to the PS5.** Several native trees that were 14 to 37% faster on the
   PC gained nothing on the PS5. Profile on the target first.
2. **A wait is not a queue.** Most of main's waits are the length of one or a few long jobs.
   More workers, more runners, faster wake-ups and smarter ordering all left them unchanged.
3. **A profile chunk is not a function.** Two army ideas chased a "hot divide" that was really a
   whole loop counted under the divide's label.
4. **Fly in the level that matters.** Two switches that did nothing in one level paid in another,
   where the lanes were not all busy.
5. **Use on/off turns in one session.** Run-to-run spread in a heavy level is about 1 FPS, larger
   than most of the effects here.
