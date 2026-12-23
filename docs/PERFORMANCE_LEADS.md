# Performance leads

Ideas for making the port faster that are still open: not tried yet, or only started. The failures are in
[PERFORMANCE_DEAD_ENDS.md](PERFORMANCE_DEAD_ENDS.md). Read that one first, so a lead here does not turn
out to be a dead end you could have skipped.

How to read it:

- A **flight** is a numbered test build played on a jailbroken PS5. Only flights count for speed. The PC
  is a correctness test: in our army battle the PC waits about 2.2 ms a frame on animation jobs, the PS5
  about 7 in its test level.
- The yardstick is level 5-1, "Bohan's Army": one full fight with barrels and catapults, about five minutes.
  A real PS3 averages 19.3 FPS there. The port, on December 22, 2026: 28.0 average, 26.5 in its worst 30 seconds.
- **Gains marked "guess" are guesses.** Everything else is a measurement, or says what it is.
- Names in backticks are the port's own switches. Not all of them exist in this repository.

## Rules for speed work

- Every speed change must give exactly the same results as the code it replaces. It keeps the old path as a
  fallback and has a compare mode that runs both.
- No frame caps, no "every other frame" updates, nothing that changes what the game computes. That belongs
  to a possible remaster, not to this port.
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

Not yet in the public tree.

- Slow thread-local lookups taken out of the hot paths (flight 207): likely +0.8 to +1 FPS. Animation and
  army jobs run 7 to 11% faster.
- Two helper threads that run jobs while the main thread waits (flight 208): +0.66 FPS, give or take 0.26.
  Both waits together fell by 0.6 ms, in 50 of 51 comparisons. Off by default until a second fight agrees.

## A. The job waits: 11 ms a frame

### A1. Shorter jobs at the end of each batch
- **Saw:** on the PC, 64 to 77% of the list wait passes with nothing left to hand out. The main thread is only
  waiting for jobs that are already running. There are about 8 such waits a frame, and an animation job takes
  about 0.6 ms on the PS5. More runners cannot shorten that; shorter jobs can.
- **First step:** the animation lists are already cut into pieces of 12 soldiers (`HS_ANIM_SPLIT=12`). No other size
  has been flown. Compare 12, 8 and 6.
- **Dead if:** the last jobs get shorter but the wait does not.
- **Guess:** up to +1 FPS.

### A2. What makes the drain last 5 ms?
- **Saw:** in flight 207 the main thread drained the list in about three of every four frames, for about 5 ms each time. It is
  just as long when four workers are free as it starts (5.1 ms) as when all five are busy (5.0).
- **Not known yet:** what happens inside those 5 ms. Our older counters look only once, as the wait starts. Flight 209
  carries a counter that splits the whole wait three ways: jobs free to take, jobs held behind a **barrier** (a marker that says
  "finish everything before this first"), or nothing left but running jobs.
- **First step:** read that split. If it is mostly the second or third, the lever is shorter army jobs. A shorter army job has
  paid before (flight 151, +0.5 FPS).
- **Dead if:** the army work cannot be cut any finer without changing its results.

### A3. Start job lists earlier in the frame
- **Saw:** the workers are asleep for more than a third of the frame, yet usually all busy when the main thread starts to wait.
- **First step:** trace a few frames: every job handed in, taken and finished, and every wait. Does the game hand in a
  batch, wait, then hand in the next?
- **Dead if:** the data a list reads is written right before the list is handed in.
- **Risk:** high. This reorders the game's own update, so it needs proof that the inputs are already final.
- **Guess:** the highest ceiling here, with low odds.

### A4. Let helper threads work ahead
- **Saw:** about 8 later animation jobs sit untaken behind each wait while the helper threads stand still.
- **State:** built (flight 210), not yet in the public tree and not flown. No gain on the PC.
- **Guess:** 0 to +0.8 FPS.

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
- **D1. The collision call chain in native code.** Guess: +0.5 to +1.5 FPS in that stretch.
- **D2. What the physics SPU threads do while awake.** Only about a third of their awake time is certainly physics code. The
  rest is waiting or our own runtime, and the profile cannot tell which. Split the two before building anything.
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

All of Havok (the physics engine) native, and geometry, animation or cloth on the GPU. These are big reworks, and each needs its own way to
prove the results are the same.

## How to bring a lead home

1. Measure first. Name the wait or function it shortens, and by how much at best.
2. Build it behind a switch, off by default, with a compare mode.
3. Play seven levels on the PC: 0 mismatches, 0 crashes.
4. Fly one fight on the PS5, with the switch going on and off every 5 seconds. One fight's on-minus-off has an error of about
   0.2 to 0.3 FPS, and two separate fights differ by about 1. The wait times are far steadier than FPS, so read those too.
5. Win or lose, write it down here or in the dead ends.
