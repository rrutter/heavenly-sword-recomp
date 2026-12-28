# Remaster ideas

This project stays a faithful port: it takes only changes that give exactly the same result as the PS3 game, so it will not take these.
They are written down for anyone who forks it.

Ideas that are exact and still open are in [PERFORMANCE_LEADS.md](PERFORMANCE_LEADS.md). What failed is in
[PERFORMANCE_DEAD_ENDS.md](PERFORMANCE_DEAD_ENDS.md).

FPS figures measured before 25 December 2026 read a few percent high, except the average below.

## The fact to start from

**The PS5's GPU is almost idle.** In our test level it needs about 2 ms of a 33 ms frame (measured with GPU time stamps). The time goes to
the CPU: the main thread, a render thread that needs about 29 ms beside it, and the job workers. So a remaster for the PS5 has two
roads: give the CPU less to do, or spend the idle GPU on a better picture.

How to read the table:

- The test level is 5-1, "Bohan's Army", with cannons, catapults and hundreds of soldiers. The port runs it at about 29 FPS on average.
- **Gains are guesses** in that level, unless a measurement is named. None of these has been flown on a PS5.
- **How likely** means: how likely it is to give a gain you can feel. Likely, fair or poor.
- "Fight early" is its first 200 seconds, "late" is the rest.

## Less work for the CPU

| Idea | What we know | Guessed gain | How likely | What would differ from the PS3 | Effort |
|---|---|---|---|---|---|
| **Animate soldiers every other frame** | Soldier animation is the biggest job type together with army drawing: about 23 ms of CPU time a frame, spread over several threads, and the main thread waits for it. A trial version ran on the PC without crashing and skipped half the jobs | +1 to +2.5 FPS | Likely | Soldiers move at half the frame rate, also the ones next to you | Small |
| **The same, only for far soldiers** | Near and far soldiers share one job list, so the game's distance to the camera has to be worked out for each | Part of the above | Likely | Far soldiers move less smoothly; near ones do not change | Medium |
| **Cloth every other frame, or not when out of view** | Flags and banners cost about 11 ms of CPU time a frame over all threads. The main thread waits 1.0 to 1.6 ms for the last of them | +0.7 to +2 FPS | Likely | Flags move at half rate, or have not moved while you looked away | Small to medium |
| **Draw cloth one frame late** | Same cost, but the main thread never waits for it | +0.7 to +1.2 FPS | Fair: there is no exact form, the main thread needs every flag's position at once | Every flag lags the picture by one frame | Medium |
| **Fewer fully animated soldiers** | The game picks by distance which soldiers get full animation. A shorter distance means fewer jobs, and the main thread waits for them | Not measured | Likely | Soldiers in the middle distance move more simply than on the PS3 | Small to medium |
| **Army movement every other frame** | About 11 ms of CPU time a frame over all threads. Its largest job takes 1.2 to 3.0 ms and holds up the ones behind it | Up to about +1 FPS | Fair | Battalions move in coarser steps, so fights can turn out differently | Medium |
| **Freeze settled wreckage** | Wreckage piles up in long fights, and that is when physics climbs: one fight ran at 30.5 FPS early and 25.9 late. Pieces that have come to rest would become fixed scenery | Helps the late fight only, not sized | Fair: measure first how much of the climb comes from pieces that already sleep | Blasts and soldiers can no longer move that piece | Large |
| **Fade wreckage out after a while** | Same cause. Never remove a piece that a script or the player still uses | Same | Fair to likely, since the pile stays small | Wreckage disappears; on the PS3 it stays | Medium |
| **Collisions by helper threads with the game's other collision code** | The game carries two versions, for the PS3's main processor and for its SPUs. Using the first on helper threads made a physics step up to a quarter shorter on the PC | About 0.8 ms of the main thread's wait | Fair | The first version adds contact points that the second does not, so debris falls differently | Small: a trial exists |
| **Smaller physics jobs** | Long physics tasks leave threads waiting for each other late in a fight | Not sized | Poor to fair | Results arrive in another order, and the solver depends on that order | Large |
| **Trust a list of scenery that never changes** | The render thread spends about 3 ms a frame proving that geometry has not changed. A list for each level, made on an earlier run, would skip that | Up to +1 FPS early, little late | Fair | If the game does change such a piece, the old one stays on screen | Medium |
| **Reorder draws, or merge the wreckage** | About 4,900 draws a frame. Wreck pieces repeat 8 to 31 times, but two thirds are not drawn back to back, and each has its own constants | Render thread only. It is the limit in wide views, at the end of 5-1 too (flights 270, 273) | Poor for speed today | See-through and overlapping surfaces can come out in a different order | Large |
| **Far shadows every other frame** | Saves render thread time, not GPU time | Small | Poor today | Far shadows lag | Medium |
| **A frame lock that adapts (30, 40 or 60)** | Gives an even rhythm, not more speed. The game advances by the time that passed, once per frame | None | Poor for speed, fair for feel | Fewer frames than the console could show | Small |

## Work for the idle GPU

| Idea | What we know | Guessed gain | How likely | What would differ from the PS3 | Effort |
|---|---|---|---|---|---|
| **Cloth on the GPU** | A big banner has about 1,500 constraints in about 250 steps that depend on each other, and dozens of flags can go side by side. Nearly all of its result is only drawn; one box around each flag goes back to the CPU | +1.5 to +2 FPS | Fair | Only the last bit of each rounding, if the GPU rounds unlike the CPU; flags would then drift apart over time. **Tested on the PS5:** add and multiply give the CPU's result to the last bit; divide, square root and fused multiply-add do not. So an exact version looks possible without those three, and until that is tried this is an idea for the faithful port first | Large |
| **Soldier animation on the GPU** | The skinning of single vertices already runs there. The joints do not: the CPU needs them in the same frame, for weapons and hits | Large if it works | Poor for soldiers near you, fair for the far ones | Rounding, and the CPU would have to work with older joints | Very large |
| **Culling on the GPU** | Deciding what is on screen is a job the main thread waits about 1.5 to 1.9 ms a frame for. The test uses a fused multiply-add and a reciprocal, which the GPU rounds differently. One trip to the GPU and back took 0.03 to 0.08 ms in a test | 0 to 0.5 ms of the frame | Poor to fair | An object right at the edge of the view may appear or vanish a frame earlier or later | Medium |
| **4K output** | The game makes a 1280x720 picture. 4K has nine times the pixels, and the GPU has room: about 2 ms of a 33 ms frame in our test level. The CPU sets the frame rate, and its work stays the same. **Not tested** | Little loss expected at 30 FPS (a guess) | Likely | A sharper picture than the PS3 ever showed. Every screen buffer has to grow, and the blur, glow and shadow effects assume today's sizes. Text and menus are made for 720p and stay soft unless redrawn. The films stay as they are. Needs more memory. 1440p would be a smaller first step | Medium to large |
| **Sharper shadows, better hair and materials** | The GPU has room | No loss expected | Likely | Looks different, by design | Medium to large |

## Small things a remaster could smooth over

| Idea | What we know | What a player notices | What would differ from the PS3 | Effort |
|---|---|---|---|---|
| **Voice lines held back in the first minute** | The game keeps a battle line from repeating for 60 seconds, and it counts a line that was never spoken as spoken at launch. A line that is refused is not saved for later. Every PS3 session we logged took longer than a minute to reach a level; this port can be quicker | Start 5-1 within a minute of launching the game and Shen's first warning is missing. Other battle lines follow the same rule. Waiting about a minute in the menu brings them back | Count a line that was never spoken as spoken 60 seconds before launch. After the first minute nothing changes. Tried on the PC in 5-1: he speaks | Small |

The port keeps the game's own rule.

## If you try one

1. Make it a switch, off by default, and keep the faithful path beside it.
2. Switch it on and off every few seconds in one fight on the console. Two separate fights differ by about 1 FPS even with nothing changed.
3. Judge it by eye as well. Most of these trade smoothness somewhere for frames elsewhere.
