# Performance leads

Ideas for making the port faster that are still open: not tried yet, or only started. The failures are in
[PERFORMANCE_DEAD_ENDS.md](PERFORMANCE_DEAD_ENDS.md). Read that one first, so a lead here does not turn
out to be a dead end you could have skipped.

How to read it:

- A **flight** is a numbered test build played on a jailbroken PS5. Only flights count for speed. The PC
  is a correctness test: in our army battle the PC waits about 2.2 ms a frame on animation jobs, the PS5
  about 7 in its test level.
- The yardstick is level 5-1, "Bohan's Army": one full fight with barrels and catapults, about five minutes.
  A real PS3 averages 19.3 FPS there. The port, on December 23, 2026: 29.1 average, 25.2 in its worst
  30 seconds (mean of three fights, flights 214, 214b and 215). On December 22: 28.0 and 26.5 (one fight, flight 207).
- **Gains marked "guess" are guesses.** Everything else is a measurement, or says what it is.
- Names in backticks are the port's own switches. Not all of them exist in this repository.

## Rules for speed work

- Every speed change must give exactly the same results as the code it replaces. It keeps the old path as a
  fallback and has a compare mode that runs both.
- No frame caps, no "every other frame" updates, nothing that changes what the game computes. That belongs
  to a possible remaster, not to this port: see [REMASTER_IDEAS.md](REMASTER_IDEAS.md).
- Rules of thumb in 5-1, from past flights: 1 ms off the main thread's own work is about +0.75 FPS, 1 ms of job
  worker time about +0.15 to +0.2, and 1 ms off the render thread about +0.35 (from one flight only).

## Where a frame goes

5-1 on the PS5, flight 207. A frame is 35.7 ms, so a 30 FPS average needs 2.4 ms less.

| | ms a frame |
|---|---|
| Main thread: its own work, plus smaller waits | 24.6 |
| Main thread: waiting for soldier animation jobs (the "list wait") | 7.1 |
| Main thread: waiting for the rest of the job list, mostly army jobs (the "drain") | 4.0 |
| Render thread, running beside the main thread | 29.3 (81% busy, about 4,900 draws) |

The game's heavy work runs as short **jobs**. On the PS3 the SPU processors ran them; here five worker threads do.
Worker time a frame: animation 28 ms, batch render 23, cloth 14, army 11, renderer 8, culling 7.

The main thread's own work is flat: the largest single game function is under 3% of it. So the leads are the
waits, the render thread and small runtime costs.

## Just landed

- Slow thread-local lookups taken out of the hot paths (flight 207, in builder 0.1.11): likely +0.8 to +1 FPS on the
  PS5. Animation and army jobs run 7 to 11% faster there.
- Two helper threads that run jobs while the main thread waits (builder 0.1.12, on by default on the PS5 only). Flight 208: +0.66 FPS,
  give or take 0.26. Flight 209: +0.14, give or take 0.36, so no clear gain. Both waits together fell by about 0.5 ms each time.
- Better use of those helpers (also 0.1.12), each piece flown on its own. Smaller animation jobs, 6 soldiers instead of 12
  (flight 210): both waits 0.28 ms shorter. Helpers and the main thread may take later animation jobs (flight 211): 0.23 and 0.45 ms
  shorter. Helpers run cloth four at a time, like the workers (flight 212): the drain 0.38 ms shorter. None of these shows a clear FPS
  gain by itself; one fight cannot resolve less than about 0.3 FPS.
- Cloth, hair and face jobs no longer wait for the army's jobs in front of them (flight 213, also 0.1.12): the drain 0.40 ms shorter, give or
  take 0.07, in 51 of 53 pairs of turns.
- Two accuracy fixes for one cause: 1/0 is a large number on an SPU and "infinite" on a PC. In the cloth it could turn a flag into garbage for
  good (rare), in the culling job it put objects of size zero into the shadow maps. Neither changes speed.
- Much shorter PS5 builds (flight 214): the generated files with code the PS5 never runs skip one slow compiler step. 46,000 seconds of
  processor time went down to 1,700, with no FPS difference that shows. Some jobs measured 1 to 4% slower, not explained.

## Planned next

Three pieces of work, in this order. Each goes into this port only in a form that gives exactly the same result.

1. **Cheaper cloth.** The main thread waits 1.0 to 1.6 ms a frame for the last flags and banners. We hoped it could stop waiting, but a trace
   shows it reads every flag's bounding box right after the wait, and culling needs them at once. So the work itself has to shrink. A banner of
   about 1,500 constraints has only about 250 steps that depend on each other, so eight constraints of one banner can be solved at a time
   with the same result to the last bit. On a PC a big banner costs a third of what it did. Next: measure it on the PS5.
2. **Geometry read by the GPU straight from the game's memory**, instead of checking and copying it every frame. That stage is 8.7 ms
   of the render thread. Guess: up to +1.5 FPS early in the fight, little later on. A test on the PS5 shows
   that the driver allows it and that the GPU sees what the CPU has just written. The CPU was 2 to 7% slower on that memory in one
   measurement. Open: how to stop the game from overwriting it before the GPU has read it.
3. **Cloth on the GPU.** About 11 ms of CPU time a frame, spread over several threads. Guess: +1.5 to +2 FPS. It belongs in this port only
   if it is bit-identical, and it might be: in a test on the PS5 the GPU's add and multiply gave the CPU's
   result to the last bit in 262,144 cases. Its divide, square root and fused multiply-add did not, so a solver has to do without them.
   Not built yet. If it turns out not to be exact, it is one of the [remaster ideas](REMASTER_IDEAS.md).

## A. The job waits: 11 ms a frame

### A1. Cheaper animation jobs
- **Corrected after flight 210.** This lead used to say that the jobs at the end of each batch are too long, so shorter ones would help.
  We flew jobs of 6 soldiers against 12. The jobs got a third shorter, and the time spent waiting for the last running jobs fell from
  5.3 to 3.5 ms a frame. But the time with jobs still queued grew from 1.1 to 3.0 ms. The wait itself hardly moved.
- **Saw:** a full trace of single frames says why. The soldiers' jobs take 4.70 ms from first to last. The same work spread
  perfectly over all eight runners would take 4.05. So better scheduling can win 0.65 ms at most. The rest is work.
- **First step:** make the animation job itself cheaper. Its two hottest inner loops are already hand-written; profile what is left.
- **Dead if:** what is left is as flat as the main thread.

### A2. A cheaper drain
- **Saw:** flight 209 split the whole wait three ways. Of about 4 ms a frame, 2.2 to 2.4 pass with jobs still to take and
  all five workers full. About 0.7 pass behind a **barrier** (a marker that says "finish everything before this
  first") with workers free. The last 0.9 to 1.0 go on the last cloth jobs.
- **State:** the cloth part is done (flight 212, above). For the barrier: cloth, hair and face jobs stand behind one that only protects
  the army's own jobs, so they now start early (flight 213, above).
- **Next step:** make the army jobs cheaper. A shorter army job has paid before (flight 151, +0.5 FPS).
- **Dead if:** the army and cloth jobs have no waste left to cut without changing their results.

### A3. Start job lists earlier in the frame
- **Saw:** the workers are asleep for more than a third of the frame, yet usually all busy when the main thread starts to wait.
- **First step:** trace a few frames: every job handed in, taken and finished, and every wait. Does the game hand in a
  batch, wait, then hand in the next?
- **Dead if:** the data a list reads is written right before the list is handed in.
- **Risk:** high. This reorders the game's own update, so it needs proof that the inputs are already final.
- **Guess:** the highest ceiling here, with low odds.

### A4. Let helper threads work ahead
- **Flown, flight 211.** Helpers may take animation jobs beyond the ones the main thread waits for, and the main thread may take any job of
  the group it is waiting through. The list wait got 0.30 and 0.42 ms shorter, give or take 0.14 each. No FPS gain that shows.
- What is left here is the 0.65 ms of A1.

### A5. Which jobs share a core?
- **Saw:** an animation job takes 562 microseconds alone and 689 to 720 when the other half of its core is also
  running a job. The mix of jobs may explain part of that.
- **First step:** time per soldier, alone against shared. Then try keeping the helper and render threads off the workers' cores.
- **Careful:** five thread-placement flights have lost already.
- **Guess:** 0 to +0.4 FPS.

### A6. The culling job
- **Saw:** the main thread spins 1.5 to 1.9 ms a frame waiting for culling (deciding what is on screen). The job is
  a native tree with one hand-written kernel. In a profile, two stretches of the remaining generated code held 38% of its time.
- **First step:** hand-write those two.
- **Guess:** +0.2 to +0.5 FPS.

## B. The render thread: 29 ms a frame

This limits the frame only in some seconds of barrel fights, and in a few other levels.

### B1. Leave early when a draw changes nothing
- **Saw:** looking up the shader program costs 1.6 ms a frame and the pipeline 2.0 ms. Both run for every draw, even
  when nothing changed since the last one.
- **First step:** add "changed" counters for the render-state registers, the fragment program, the target surface, the
  vertex layout and the shader control word. Count how many draws could skip both lookups.
- **Guess:** 1 to 2 ms of render time, +0.35 to +0.7 FPS where the render thread is the limit.

### B2. Vertex constants for the other 42% of draws
- **Saw:** 58% of draws already copy only the constants their shader reads. The other 42% copy the whole 8 KB table,
  because their shader picks rows at run time. That is nearly all of the 17 MB copied each frame.
- **First step:** find the range those shaders can really reach (skinned characters are the likely case).
- **Guess:** 0.5 to 1 ms of render time.

### B3. Reuse the last draw's fragment constants
- **Saw:** in a PC count of draws that repeat the state and mesh of the one before, the fragment constants were always
  equal. The vertex constants never were.
- **First step:** log how many bytes this copies on the PS5. That is the ceiling, and we do not have it.

### B4. Geometry that changes every frame
- **Saw:** 1.8 ms hashing geometry and 1.2 ms looking up its memory ranges. Most of what is still hashed really does
  change each frame, so the hash only confirms it.
- **First step:** count how much of it changed in every one of the last 60 frames, and upload that without a hash.

### B5. Compile hitches at the start of a fight
- **Saw:** the prologue battle built 127 pipelines in its first two seconds, with readings of 3 to 18 FPS. Translated
  shaders are kept between sessions, but the renderer gives the driver no pipeline cache.
- **First step:** log each build with its time, then try a cache saved between sessions.
- Helps the hitch, not the average.

## C. Small costs on the main thread

Worth +0.2 to +0.4 FPS each at best (guess). Bundle them.

- The index that steers the memory prefetches: 0.6 ms a frame, nearly all cache misses. A smaller or denser table
  could help. Removing the index was tried and is a dead end.
- Indirect calls: 1.3% of the main thread.
- A full memory fence in the "an SPU may be watching this address" path: that path is 0.7% of the main thread, and
  about 40% of it is the fence.
- Count, on the PC, which game functions keep writing values that are already in memory. Nobody has looked, and it
  could show work that need not be done at all.

## D. Physics, late in long fights

- **Saw:** near the end of 5-1 a siege engine pushes through the field of wreckage. The physics step on the main thread
  grows from 2.0 to 8.0 ms: collision work from 0.15 to 3.6 ms, and the job queue with its wait from 0.7 to 3.6.
- **How much it varies:** the main thread's physics wait after the first 200 seconds was 1.5 to 3.1 ms a frame over seven fights of
  flights 208 to 214b (flight 215 was inside that range). That decides most of the difference between two fights.
- **D1. The main thread's own collision work.** Mapped in flight 213: 2.3 ms a frame late in the fight, about 11 jobs a step against 2 early.
  It is flat: convex pairs 0.78 ms, the walk over child pairs 0.41, compound shapes 0.35, ground mesh 0.51. Our own helpers are only 0.15 of it.
  Guess: code 1.5 times as fast would save 0.4 ms a step. It needs a compare mode for main-thread code first.
- **D2. The same collision job takes 0.22 ms on the main thread and about 1 ms on an emulated SPU.** About a third of it is our
  runtime (calls between routines, transfers), a tenth is waiting, the rest is translated code. That code is flat: the largest real
  routine has 3%, so one hand-written kernel would gain little.
  1.5 times as fast there would save up to 0.8 ms a step (model, not a forecast). The generated native trees we have are not the way: they lost
  on the PS5 (see the dead ends) and were 10 to 14% slower on the PC on December 23.
- **D3. The solver's jobs run one after another.** Late in 5-1 five threads stand by while one works, 1.3 to 1.6 ms a step in flights 214 and
  214b (0.1 in flight 213, none early in a fight). It is Havok's own rule, so the PS3 does it too: a batch must end before the next is handed
  out. More threads cannot help, only faster solver code, and that is flat too. Our trace counts some working threads as idle, so take
  the milliseconds as rough.
- **D4. Collision tasks start late (new, flight 215).** Physics has five SPU places. When the collision phase begins, two to four of
  them are still held by solver tasks, which leave one after another, about 0.17 ms apart. 367 of 369 collision tasks started at the
  moment one left. Guess: 0.2 to 0.35 ms a step late in the fight. First step: find out if a leaving task still does real work in that
  time, or if it is our cost of ending one task and starting the next.
- In flight 212, the longest fight so far, the main thread's wait for physics grew from 4 to 67 ms a second between the start and the end.
- Extra physics helper threads are a dead end (flight 199). The time moved into the wait.

## E. The audio core

The audio mixer has a core to itself, and the other half of that core is kept empty so sound never drops out. The mixer
is about 66% busy (an older measurement). Putting work beside it brought dropouts back before. So this is only a lead if the
mixer first gets much cheaper. Measure its longest block against its deadline first.

## F. Other levels

- **Faces in "Shen's Escape" (2-10):** the main thread waits about 1.8 ms a frame on one face job while the other four
  workers have nothing to do. Cutting a face into smaller jobs would be exact in theory. The game's own option for it does
  nothing in the retail build, so it needs new code. Guess: +1 to +1.5 FPS there, nothing in 5-1.

## G. Long-term

All of Havok (the physics engine) native, and more work on the GPU. These are big reworks, and each needs its own way to
prove the results are the same.

**The GPU has plenty of room.** Measured in 5-1 on the PS5 (flight 218, GPU time stamps): 1.9 to 2.0 ms a frame, about 5% busy. The
render thread needs about 29 ms of CPU time for the same frame. So drawing less, or at a lower resolution, gains nothing here.

- **Not animation, culling or the army jobs:** the CPU needs their results in the same frame.
- Skinning of single vertices already runs on the GPU.

## How to bring a lead home

1. Measure first. Name the wait or function it shortens, and by how much at best.
2. Build it behind a switch, off by default, with a compare mode.
3. Play eight levels on the PC: 0 mismatches, 0 crashes.
4. Fly one fight on the PS5, with the switch going on and off every 5 seconds. One fight's on-minus-off has an error of about
   0.2 to 0.3 FPS, and two separate fights differ by about 1. The wait times are far steadier than FPS, so read those too.
5. Win or lose, write it down here or in the dead ends.
