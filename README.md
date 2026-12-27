# hs-recomp

A native port of the PlayStation 3 game *Heavenly Sword* (US disc BCUS98132, European disc BCES00078,
Asia/Korea disc BCAS20016 or Japanese disc BCJS30016, version 1.00) to Windows, Linux and a jailbroken PS5, made by
static recompilation.

> **This repository contains no game code, game data, firmware or keys.** You need your own
> copy of the game. The build turns your copy into a native program on your own machine, and
> nothing made from the game ever leaves it.
>
> A fan project. Not affiliated with, endorsed by or connected to Sony Interactive
> Entertainment or Ninja Theory. *Heavenly Sword* is a trademark of its owner.

**Graphics: Vulkan, not DirectX.** On Windows and Linux the game draws through Vulkan (any
recent NVIDIA, AMD or Intel driver), and on the PS5 through Vulkan too, using RADV, Mesa's
open-source Vulkan driver built for the console. (An early Direct3D 12 renderer from the
project's first days was removed in builder 0.1.7; the game never used it.)

## What it is

The game's PowerPC (PPU) and SPU programs are translated to C ahead of time and compiled for
the target machine. The PS3 system libraries, the SPU job system and the RSX graphics chip are
re-created on top of [ps3recomp](https://github.com/sp00nznet/ps3recomp) (MIT), with a Vulkan
renderer. The goal is the original game, unchanged, only smoother: speed changes are checked
bit for bit against the original code path before they are switched on.

Status: finished start to finish on the PS5. The Windows version is the same game code and is
tested level by level, but nobody has played it through to the end yet.

## Performance

Frames per second in play, the PS5 and Windows versions against the game on a real PS3:

| Level | Average | Worst 30 s | Real PS3 average | Real PS3 worst 30 s |
| --- | --- | --- | --- | --- |
| **PS5** | | | | |
| Prologue, army battle | 34.0 | 33.8 | 21.0 | 21.0 |
| 1-3 Dawn Siege | 33.1 | 32.1 | 20.7 | 19.9 |
| 1-4 The Escape | 47.8 | 44.8 | 28.8 | 24.3 |
| 2-2, the big fight | 42.8 | 36.8 | 26.2 | 24.2 |
| 2-4 Flying Fox | 43.0 | 32.2 | 28.5 | 24.4 |
| 2-10 Shen's escape | 40.1 | 35.2 | 26.8 | 24.2 |
| 5-1 Bohan's Army, cannon battle | 31.2 | 28.3 | 19.3 | 16.8 |
| Final boss, first part | 34.5 | 32.1 | 25.8 | 21.8 |
| Final boss, middle part | 60 | 59.8 | 24.2 | 20.3 |
| Final boss, last part | 33.0 | 28.9 | 24.9 | 21.5 |
| **Windows PC** (Ryzen 9 9950X, RTX 5090) | | | | |
| Prologue, army battle | 59.8 | 59.8 | 21.0 | 21.0 |

The PS5 figures are played by hand on the 0.1.13 program (24 December 2026). Expect a
frame or so of difference from run to run. The Windows row is a scripted run. The game on the PS3 limits itself to 30 in play; the PS5 and Windows
versions go up to 60, the most the game is made to show. The PS3 is a real console with the disc
version 1.00 and a small frame logger.

Loading from the title screen to the menu takes 3.7 seconds on the PS5 and about 14 to 16 on the PS3.

On Windows (Ryzen 9 9950X, RTX 5090) the game holds a steady 60, the most it is made to show.
With that limit lifted for a test, and **without frame generation**, the same PC averaged about
120 FPS in the 1-1 and 2-2 fights (Russ's recorded play, replayed), with stretches of 130 to 145.

Chasing a bigger number? Add `moarframes=true` (see [Meme mode](#meme-mode)): the counter reads
about 3,150 FPS on that PC in chapter 2-2. The game itself still runs at 60 to 70; the rest are
blended frames, for fun.

Want to help make it faster? [Performance leads](docs/PERFORMANCE_LEADS.md) lists the ideas that are
still open, and [performance dead ends](docs/PERFORMANCE_DEAD_ENDS.md) the ones that did not work.
Thinking about a fork? [Remaster ideas](docs/REMASTER_IDEAS.md) lists the ones this port will not take, because they change
the game.

## Testing

- **Finished once, on the PS5**: the final boss fell on 13 December 2026, in a game played from
  the start on this version.
- **Eight levels on the PC for each speed change**: 1-1, the prologue battle, 1-3, 1-4, the 2-2
  map, the Roach fight, Flying Fox and the first Raven King battle run unattended, most of them replaying recorded play. A
  change is kept only if they run their full length with no crash and no difference.
- **Checked against the original code**: the fast hand-written parts have a mode that runs the
  game's own code beside them and compares the results bit for bit. Before they were switched on,
  the checks ran over millions of calls without a difference (for example 2.5 million cloth flags
  and 1.5 million drawing jobs).
- **Checked against a real PS3, side by side with the PS5**: a PS3 on Evilnat custom firmware ran
  the disc's version 1.00 next to the jailbroken PS5, with a small frame logger added. It gave the
  PS3 figures in the performance section (the time of every frame, and load times), and screenshots to
  compare scenes with. Anything odd in the PS5 version is checked on the PS3 first. Some of it is
  in the original game (a soldier running in place on a cliff in 1-4, a scenery jump while walking
  there, wreckage and fires staying on the battlefield in 5-1), and stays as it is.

Known: the heaviest fights on the PS5 still drop below 30, and short sound dropouts can happen there.

## What you need

- **Your own copy of the game**: the US disc BCUS98132, the European disc BCES00078, the Asia/Korea disc
  BCAS20016 or the Japanese disc BCJS30016, version 1.00 (the European game has a choice of 11 languages, the
  Asia/Korea one English, Korean and Traditional or Simplified Chinese, the Japanese one English or Japanese, with
  Japanese voices and Japanese cutscenes), as a folder (PS3_GAME inside), a
  decrypted .iso, or an encrypted .iso with its `.dkey` file next to it (same name). The builder
  checks it against known copies (hashes only) and stops on any other version or a modified copy.
  **Version 1.10 (the update) is not supported and won't be.** A copy with the 1.10 update's
  EBOOT is refused: copy the disc again, without the update. The Korean disc is the Asian
  game: its box and disc say BCKS10010, but the game on it identifies itself as BCAS20016, so the builder treats
  it as the Asian edition.
- **A 64-bit PC**: Windows 10 or 11, or Linux on x86-64, about 30 GB free, 8 GB of memory or
  more, and a graphics card with Vulkan and 2 GB of graphics memory (the game uses about 0.7 GB;
  an RTX 5090 runs it at about 13% load). The processor does most of the work. The processor
  needs FMA3: Intel Core 4th gen (Haswell) or newer, or any AMD Ryzen.
- **No internet connection during the build.** Nothing is downloaded while building: every
  tool and library comes with the builder (or, for the source route below, you install it
  yourself first).

## The SPU programs

The PS3's Cell processor gives a game six SPUs, small vector processors that do much of its heavy
lifting. Heavenly Sword runs 16 programs on them. All 16 are translated to C like the rest of the
game; on the PS5, 11 of them also run partly or wholly as **native code**, rewritten for the
host CPU by hand or as call trees generated from the SPU code and checked against it.

| SPU program | What it does | On the PS5 |
| --- | --- | --- |
| Job manager | hands the jobs below to the SPUs | native (on every system) |
| Skinning | the bone matrices every skinned model is drawn with | native, by hand |
| Visibility culling | which objects the camera and the shadow maps can see | native, with a hand-written kernel |
| Cloth | flags and banners in the wind | native, eight links at a time |
| Blend shapes | facial animation | native |
| Character animation | animation trees into joint positions | mostly native |
| Sound mixer (FMOD) | mixes every sound, decodes MPEG and ADPCM audio | the busiest parts native |
| Havok collision detection | which bodies touch | partly native (582 call trees between the two) |
| Havok solver | constraints, velocities, motion | partly native |
| Army, second job | moves each battalion's soldiers | translated, hottest loops by hand |
| Army, third job | the frame's soldier list | translated, its sort by hand |
| Army, first job | hands out the other army jobs | translated |
| Batch renderer | draw commands for the army | translated |
| SPU renderer | draw commands for the scene | translated |
| Hair and chains | Nariko's hair, sleeves, tassels | translated |
| Water | waves and buoys | translated |

Every native part keeps the translated code beside it: a switch runs the original instead,
and a check mode runs both and compares the results bit for bit (memory, registers and
transfers). That is how each one was proven before it was switched on. On Windows and Linux
the translated code alone holds 60 FPS, so there only the job manager runs natively.

## Controllers

**DualSense support is built in**, and all play testing, on the PS5 and on Windows, was done with a
PS5 DualSense.

| Version | Controllers |
| --- | --- |
| PS5 | The console's own DualSense, with motion aiming. |
| Windows | DualSense, DualSense Edge or DualShock 4, by USB or Bluetooth, with nothing else to install and with motion aiming as on the PS3's SIXAXIS. Xbox and other XInput controllers work too. They have no motion sensor, so on them the **left stick** stands in for tilting the controller in the game's motion aiming (aftertouch): it steers Kai's arrows, cannonballs, catapult shots and rockets in flight (push up and the shot climbs, left or right to turn). While you aim, the character stands still, so the left stick is free for it. If both kinds are connected, the XInput one is used. Other controllers (DirectInput) are not read; Steam Input can present them as an Xbox controller. |
| Linux | Through SDL2, which knows the DualSense, DualShock 4, Xbox and many others, without motion for now: the left stick steers aftertouch shots, as on an Xbox controller. Not tested with a real controller yet. |

A controller with a motion sensor (DualSense, DualShock 4, the PS5) keeps the real motion aiming, and its left stick is never used for it.

There is no rumble: the disc's version 1.00 has none (the PS3's update 1.10 added it).

With no controller found, the keyboard works as a stand-in on the PC (it is also the quick test when the game
seems to wait at the title screen: press Enter for Start): arrow keys to move, Z / X / A / S for
cross / circle / square / triangle, Q / W for L1 / R1, 1 / 2 for L2 / R2, Enter for Start, Tab for
Select. The game was made for a controller, so use one if you can.

## Meme mode

For fun, and off unless you turn it on. Open `hs-env.txt` in the folder the game was installed to
and add this line (a new install already has it with a `#` in front: just remove the `#`):

    moarframes=true

Start the game: a counter in the top-left corner now counts every frame the PC puts on screen,
thousands a second on a fast machine. The extra frames are blends of the two latest real frames,
so expect ghosting; the game itself still runs at its own speed. PC only (the PS5 version doesn't
have it). The Linux version shares the code but it is untested there. To go back, delete the
line (or put the `#` back).

## Building (one-zip builder, Windows)

Unzip **HeavenlySwordBuilder.zip** anywhere, double-click **Heavenly Sword Builder.cmd**, and
follow the page it opens in your browser (served on 127.0.0.1 only, never on the network):

1. It checks your copy.
2. It decrypts the game's program from your copy (`decryption/`: removable; without it,
   decrypt with RPCS3 first and pass the EBOOT.elf it makes).
3. It translates the program's code to C with the scripts in this repository.
4. It compiles it for your PC.
5. It installs the game with a **Play Heavenly Sword** launcher.

About 10 to 15 minutes on a recent 8-core PC. The game only ever exists on your machine.

What the zip contains (no game files):

| Part | What for | Licence |
| --- | --- | --- |
| This repository and its three submodules | The port, the builder | MIT (third-party parts below keep theirs) |
| Python 3.14 (embeddable) + pycryptodome | Runs the builder and the decryption | PSF / BSD and public domain |
| llvm-mingw (LLVM 22.1.3, x86-64 only) | The C/C++ compiler | Apache 2.0 with LLVM exception; mingw-w64: ZPL and others |
| CMake 4.5, Ninja 1.13 | Build system | BSD 3-Clause / Apache 2.0 |
| glslang (static libraries) | Translates the game's shaders for Vulkan | BSD 3-Clause and others |
| Vulkan-Headers 1.4.363 | Vulkan API headers | Apache 2.0 / MIT |
| PS5 parts (`tools/ps5-kit`) | PS5 payload SDK, PS5 Vulkan/RADV, title template; only for the PS5 version. Sources and revisions in its `SOURCES.txt` | GPL-3.0-or-later, MIT and others |
| LLVM 20.1.2 | The PS5 version's compiler | Apache 2.0 with LLVM exception |

## Building on Linux

Unpack **HeavenlySwordBuilder-linux.tar.gz** anywhere and run `./heavenly-sword-builder.sh` in a
terminal. It needs a few tools from your distribution first and names any that are missing:

| Distribution | Install |
| --- | --- |
| Debian, Ubuntu, Mint, Pop!_OS | `sudo apt install python3-venv cmake ninja-build clang libsdl2-2.0-0` |
| Fedora | `sudo dnf install python3 cmake ninja-build clang SDL2` |
| Arch, Manjaro | `sudo pacman -S python cmake ninja clang sdl2` |

The rest comes in the bundle: the SDL2 and Vulkan headers, glslang built for Linux, pycryptodome
(installed into a private Python environment beside the builder on first start). The game uses
your system's SDL2 library and Vulkan driver (Mesa's RADV for AMD, NVIDIA's own, Intel's ANV).
Then the same page opens in your browser as on Windows, and **play.sh** in the install folder
starts the game. So far it has only been tested on Ubuntu 24.04 with clang 20, inside Windows
(WSL) and with software graphics, not yet on a real Linux PC: bug reports are welcome. A Steam
Deck has no compiler; building on a PC and copying the install folder over may work, but nobody
has tried it yet.

## Building for a jailbroken PS5

The builder can make the PS5 version instead: choose **A jailbroken PS5** on its first page. It
makes a homebrew title folder, `PPSA99202`, with the game inside; copy it to an exFAT USB drive
as `homebrew/PPSA99202` and start it from your homebrew launcher. Leave at least 4 GB free on the
drive besides it: at the first start the game installs about 2 GB of its own data, as on the PS3. The parts for it come with the
builder (`tools/ps5-kit`: the PS5 payload SDK, PS5 Vulkan/RADV and the title template, each with
its source and licence in `SOURCES.txt`). On Windows the PS5 compiler (LLVM 20) comes with it
too; on Linux install LLVM 20 (`sudo apt install clang-20 lld-20 llvm-20` on Debian and Ubuntu).
The PS5 build takes much longer than the PC one, about 1.5 hours on a recent 8-core PC.
All four editions use the same title folder, so a drive holds one of them at a time.

If the PS5 says **CE-105773-3** when you start the game, the jailbreak was most likely lost when
the PS5 went into rest mode: restart the PS5 fully and run the jailbreak again.

## Building from source

Install yourself: git, Python 3.11 or newer with `pycryptodome` (`pip install pycryptodome`),
CMake 3.24+, Ninja, and either Visual Studio 2022 with its clang-cl and the Vulkan SDK
(Windows) or llvm-mingw 22.1.3 plus glslang (Windows), or clang plus the Vulkan headers and
glslang (Linux). Then:

```
git clone --recursive https://github.com/rrutter/heavenly-sword-recomp
cd heavenly-sword-recomp
python -I builder/hsbuild_cli.py gui
```

The same steps without the window: `python -I builder/hsbuild_cli.py build <your copy> --work <dir> --install <dir>`.

## Repository layout

| Folder | What it is |
| --- | --- |
| `builder/` | The player builder: copy check, decryption driver, lift, compile, install, the window |
| `port/` | The port: start-up, hooks, settings defaults, performance tools |
| `port/native/` | Submodule [hs-native](https://github.com/rrutter/hs-native): hand-written fast versions of hot game functions, each checked against the code it replaces |
| `decryption/` | Submodule [hs-decrypt](https://github.com/rrutter/hs-decrypt): reads the game's encrypted program and disc images |
| `ps3recomp/` | Submodule: our fork of [ps3recomp](https://github.com/sp00nznet/ps3recomp) (runtime, HLE libraries, Vulkan renderer) |
| `ps5title/` | The PS5 program and its build files |
| `docs/` | Performance: open leads and dead ends |
| `scripts/` | Lift, generate and build scripts, `public_export.py` and `leakscan.py` |

## Licence

MIT, see [LICENSE](LICENSE). Third-party parts keep their own licences: ps3recomp (MIT),
the ATRAC3 decoders from PPSSPP/ffmpeg (LGPL-2.1+, in `ps3recomp/third_party/at3_standalone`),
SMAA (MIT). The program the builder makes is for your own use: it contains code translated from
your copy of the game and must not be shared.

## A footnote from history

On the US and European discs (version 1.00), one of the game's Havok physics workers on the PS3's SPUs can go
to sleep for good. When its memory runs out it asks for more only once, and if another worker takes the
refill first, it never asks again; the game then waits for it forever. That is a freeze after thrown props,
XP jars or a chapter's end screen (we met it in RPCS3 and in early PS5 builds). We found it while porting
and fixed it in the recompilation: the worker asks again every time it wakes to an empty slot.

The same mistake sits at a second spot: a worker that wants to give memory back and finds the slot full also asks only
once. We met that one in December 2026, twice on the PS5 and once on a PC, in test builds. Since builder 0.1.13 the
worker asks again there too, as long as no request of its own is still on the way.

Later, while carrying the port to the Asian edition (BCAS20016), we found that its physics program, a later
build of the game, already does exactly that at both spots: the original team found and fixed the same
bug themselves. The Japanese edition (BCJS30016) is that same later build. The Asian and Japanese editions are
supported from builder 0.1.9 and 0.1.10 on.

We had reported the freeze to the RPCS3 emulator project in December 2026
([issue 20194](https://github.com/RPCS3/rpcs3/issues/20194)). It was closed as not planned, because the fix we
offered changed the game's code rather than the emulator. The Asian edition settles where the bug lives: in the
game's own code, which its developers changed in a later build. How often it shows depends on timing, which is
why some setups hit it far more than others.

## A footnote on scope

All the talk of remastering this game takes me back to the early 2000s and the jDoom days, when I remastered
texture and model packs as "the_envid". I know where remasters go to die, and they never end. So this project
stays scoped to the original game, unchanged, only smoother. If you want to take it further, please fork it;
[Remaster ideas](docs/REMASTER_IDEAS.md) is a place to start.

*Russ*
