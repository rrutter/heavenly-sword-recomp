# Performance leads

Ideas for making the port faster that are still open: not tried yet, or only started. The failures are in
[PERFORMANCE_DEAD_ENDS.md](PERFORMANCE_DEAD_ENDS.md). Read that one first, so a lead here does not turn
out to be a dead end you could have skipped.

FPS figures from flights before 231 read a few percent high, and their "ms a frame" a few percent low, except the yardstick and the first table below.

How to read it:

- A **flight** is a numbered test build played on a jailbroken PS5. Only flights count for speed. The PC
  is a correctness test: in our army battle the PC waits about 2.2 ms a frame on animation jobs, the PS5
  about 7 in its test level.
- The yardstick is level 5-1, "Bohan's Army": one full fight with barrels and catapults, about five minutes.
  A real PS3 averages 19.3 FPS there. The port, builder 0.1.13 (December 24, 2026): 29.0 average, 26.9 in its worst 30 seconds. The test line
  behind 0.1.14, in two fights without test switches (flight 264, December 26 and 27): 31.4 and 32.2 average, 28.4 and 27.5 in the worst 30 seconds. Two fights
  of one and the same program can differ by 1 to 1.5 FPS.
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

5-1 on the PS5, flight 207, December 22. The frame is about 7 ms shorter today, and the render thread about 6, but the shape is the same.

| | ms a frame |
|---|---|
| Main thread: its own work, plus smaller waits | 26.7 |
| Main thread: waiting for soldier animation jobs (the "list wait") | 7.7 |
| Main thread: waiting for the rest of the job list, mostly army jobs (the "drain") | 4.3 |
| Render thread, running beside the main thread | 31.7 (81% busy, about 4,900 draws) |

The game's heavy work runs as short **jobs**. On the PS3 the SPU processors ran them; here five worker threads do.
Worker time a frame: animation 30 ms, batch render 25, cloth 15, army 12, renderer 9, culling 8.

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
- Cheaper cloth (builder 0.1.13, on by default on the PS5 only): eight constraints of one banner are solved at a time, with the same result
  to the last bit. Flight 221: a cloth job 297 to 224 us, the drain 0.75 ms shorter, +0.39 FPS, give or take 0.23.
- Cheaper shared counters (also 0.1.13, PS5 only): where the game adds to a counter that no SPU is watching, one compare-exchange does it, without
  a lock or a look at the other threads. Flights 224 to 226 together: +0.71 FPS, give or take 0.21. About half of what the main
  thread saves comes back as waiting for jobs.
- Two accuracy fixes for one cause: 1/0 is a large number on an SPU and "infinite" on a PC. In the cloth it could turn a flag into garbage for
  good (rare), in the culling job it put objects of size zero into the shadow maps. Neither changes speed.
- Much shorter PS5 builds (flight 214): the generated files with code the PS5 never runs skip one slow compiler step. 46,000 seconds of
  processor time went down to 1,700, with no FPS difference that shows. Some jobs measured 1 to 4% slower, not explained.

## New in 0.1.14

PS5 only. Each piece gives exactly the same result as the code it replaces.

- **The GPU reads most of the geometry straight from the game's memory**, so the render thread copies far less of it (21.8 million pieces read in place, 3.3 million still copied, flight 251). 5-1, flights 248 and 249: +1.35 FPS, give
  or take 0.27, and the render thread 5.6 ms a frame shorter. In a compare mode on the PS5, 631,610 draws in three levels: 0 different (not covered there: the prologue, 1-4, 2-4, 2-10 and the last part of the final fight). In 2-2 the frame did
  not change (flight 257), because the main thread is the limit there.
- **The main thread waits for the soldiers' animation later**, at the first place that needs it, and the helper threads start on it early. 5-1: the frame 1.2 ms
  shorter, give or take 0.3 (flights 256 and 272). Near the end of the fight no gain shows.
- **362 of the main thread's own functions rewritten** from the translated form into plain code. The main thread's own work falls by about 1.2 ms a frame, but half of that
  comes back as waiting. About +0.6 FPS in the first flight (236), +0.4 and +0.3 in later ones. These flights had all 1,904 rewritten functions; the 362 stand for about 86% of their time.
- **The 60 FPS cap is really reached** in levels with time to spare: each picture is shown once, and the next one is due by the clock and not by the last delay. Middle part of the
  final fight, flight 232: 53.6 to 59.95.
- **A geometry cache with four places a slot**: fewer vertices converted twice. Less work, no FPS that shows.
- **Small runtime costs**: shorter job starts, a faster memory compare, no repeated check of a physics program nobody wrote to, one lookup of a debug
  setting where there were hundreds a frame. Together too small to prove in one fight.

## Planned next: the main thread's work on two threads

The biggest open lead.

- **Saw:** for every picture the main thread first moves the world, then writes the drawing commands. What comes after the culling step in that second part is 10.5 ms a frame early in 5-1 and 7.6 ms
  late (flight 240). Every other lead below is smaller.
- **Idea:** a second thread finishes the picture while the main thread already starts the next update. Whatever the update changes while the picture still needs the old value is kept in notes, and
  guards end the split for the rest of the session if something unforeseen is touched.
- **State:** built, in **no release until it is proven exact**. On a PC, one recorded whole fight of 5-1 was played through to the win with every guard on, and again with a search in every picture
  (21,542 pictures; no wrong value was found in what the notes cover). Each of the 34 faults planted on purpose was caught; the 23 that switch the split off were repeated on the program that would fly,
  and the game played on after each. With the PC held to 13 processors the main thread went from about 11 ms to about 7.3 ms a picture, while the physics step grew by 1.4 ms, give or take 0.3.
  With all processors the frame rate did not change.
- **Not proven:** it runs two halves side by side that the original always runs one after the other. 2,047 places where the update uses a shared count have no proof yet. Reads that come too late are
  only searched for in what was played, and that is 5-1. Other levels are not through, and it has **never run on a PS5**. A flight that only measures it is ready.
- **Room for it on the PS5:** flight 253 ran a dummy second thread. There is a place for it, if it is not tied to one processor and never beside the main thread. Tested with plain arithmetic only; a loss of up to about 1 FPS could not be excluded.
- **Guess**, not measured on the PS5: 2 to 4 ms off the main thread late in the fight. The ceiling is the 7.6 ms above.
- **Dead if:** the physics step grows beside it by as much as it saves. A second render stage that never sleeps did exactly that (flights 265 and 266).

## The 30 FPS floor in 5-1

The average is above 30. About a quarter of the seconds are not. What holds them, from the slow seconds of flights 259 and 264:

| What the second looks like | Share of the slow seconds, flight 259 / 264 | What holds it |
|---|---|---|
| Wide view, more than about 6,500 draws | 54% / 22% | the render thread |
| Wide view and heavy physics | 13% / 25% | both |
| Narrower view, heavy physics | 22% / 42% | the main thread |
| The rest | 10% / 12% | mixed |

- The render thread needs about 5.2 ms for 1,000 draws, so 6,500 draws are a whole 33 ms frame.
- So one thread alone cannot bring the floor: the main thread and the render thread both have to get below 33 ms.
- **The render thread in two stages** (one reads the game's commands, one hands them to the driver) is the partner for the split above. With the second stage asleep between batches, wide views with light physics
  went from 28.0 to 30.9 FPS (flight 273: 3.4 ms a frame shorter, give or take 0.9), but the whole fight came out about even (0.5 FPS up, give or take 0.45, in flight 269; no difference shown in 273),
  because the main thread is the limit elsewhere. Undecided, off. Our estimate: it pays once the main thread is 4 to 6 ms shorter. With the second stage always awake it is a dead end.

## A. The job waits: 11 ms a frame

### A1. Cheaper animation jobs
- **Saw:** a full trace of single frames (flight 210): the soldiers' jobs take 4.70 ms from first to last. The same work spread
  perfectly over all eight runners would take 4.05. So better scheduling can win 0.65 ms at most. The rest is work.
- **State:** the sampler and the blend, quaternion and matrix functions are hand-written now and exact (in 0.1.14). A job got shorter, no FPS that shows: +0.6, give or take 0.3, for the blend part over two flights.
- **What is left:** cold code and cold data, with no hot loop to rewrite (see the dead ends).

### A2. A cheaper drain
- **Saw:** flight 209 split the whole wait three ways. Of about 4 ms a frame, 2.2 to 2.4 pass with jobs still to take and
  all five workers full. About 0.7 pass behind a **barrier** (a marker that says "finish everything before this
  first") with workers free. The last 0.9 to 1.0 go on the last cloth jobs.
- **State:** the cloth part is done (flight 212, above). For the barrier: cloth, hair and face jobs stand behind one that only protects
  the army's own jobs, so they now start early (flight 213, above).
- **Next step:** make the army jobs cheaper. A shorter army job has paid before (flight 151, +0.5 FPS).
- **Dead if:** the army and cloth jobs have no waste left to cut without changing their results.

### A3. Start job lists earlier in the frame
- **Partly done in 0.1.14:** the wait for the soldiers moved later and the helpers start early. What is left is handing the lists in earlier.
- **Saw:** the workers are asleep for more than a third of the frame, yet usually all busy when the main thread starts to wait.
- **First step:** trace a few frames: every job handed in, taken and finished, and every wait. Does the game hand in a
  batch, wait, then hand in the next?
- **Dead if:** the data a list reads is written right before the list is handed in.
- **Risk:** high. This reorders the game's own update, so it needs proof that the inputs are already final.
- **Guess:** the highest ceiling here, with low odds.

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

### B4. Equal draws as one
Tried on the PC, slower: moved to [the dead ends](PERFORMANCE_DEAD_ENDS.md). The PS5 is untested.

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
  grows from 1.5 to 7.6 ms (flight 240). How much it grows differs from fight to fight and decides most of the difference between two of them.
- **What the late step is** (flight 224): first the solver, 4.3 ms, then collisions, 3.0 ms. In the solver part the wreckage pile goes from task to task in about 16 pieces,
  and **one task is computing for 2.65 ms while the others wait**. That is Havok's own order, so the PS3 does it too. More threads or processors cannot shorten it.
- **D1. The routines in that relay, written by hand.** The only lead that touches the 2.65 ms. About half of it is Havok's own code, the rest is our runtime. Guess: 0.6 ms if that code ran twice
  as fast. First step: count which routines are in the relay. They are many and none is hot, so this is large work with low odds.
- **D2. Our own runtime around it:** the hook in front of each call, the call dispatch, thread-local lookups. Measured at 1.4 to 1.7 ms of thread time a frame, spread over the tasks. Guess:
  0.2 to 0.4 ms of the step, exact and small to build.
- **D3. The main thread's own collision work:** 2.3 ms a frame late in the fight, flat. Part of it is among the 362 rewritten functions; the rest is worth under 0.1 ms.
- Waiting asleep, waiting jobs pushed aside, more helper threads and machine-made native code are all dead ends: see there.

## E. The audio core

The audio mixer has a core to itself, and the other half of that core is kept empty so sound never drops out. The mixer
is about 66% busy (an older measurement). Putting work beside it brought dropouts back before. So this is only a lead if the
mixer first gets much cheaper. Measure its longest block against its deadline first.

## F. Other levels

- **Faces in "Shen's Escape" (2-10):** the main thread waits about 1.8 ms a frame on one face job while the other four
  workers have nothing to do. Cutting a face into smaller jobs would be exact in theory. The game's own option for it does
  nothing in the retail build, so it needs new code. Guess: +1 to +1.5 FPS there, nothing in 5-1.

## G. Long-term

More work on the GPU, and Havok's hot routines by hand. These are big reworks, and each needs its own way to prove the results are the same.

- **Cloth on the GPU.** About 11 ms of CPU time a frame, spread over several threads. Guess: 1 to 2 ms of the frame. It belongs in this port only if it is bit-identical, and it might be:
  in a test on the PS5 the GPU's add and multiply gave the CPU's result to the last bit in 262,144 cases. Divide, square root and fused multiply-add did not, so a solver has to do
  without them. The main thread needs one box around each flag back in the same frame. Not built.

**The GPU has plenty of room.** Measured in 5-1 on the PS5 (flight 218, GPU time stamps): 1.9 to 2.0 ms a frame, about 5% busy. The
render thread needs about 29 ms of CPU time for the same frame. So drawing less, or at a lower resolution, gains nothing here.

- **Not animation, culling or the army jobs:** the CPU needs their results in the same frame. Inexact forms are in the [remaster ideas](REMASTER_IDEAS.md).
- Skinning of single vertices already runs on the GPU.

## How to bring a lead home

1. Measure first. Name the wait or function it shortens, and by how much at best.
2. Build it behind a switch, off by default, with a compare mode.
3. Play eight levels on the PC: 0 mismatches, 0 crashes.
4. Fly one fight on the PS5, with the switch going on and off every 5 seconds. One fight's on-minus-off has an error of about
   0.2 to 0.3 FPS, and two separate fights differ by about 1. The wait times are far steadier than FPS, so read those too.
5. Win or lose, write it down here or in the dead ends.
