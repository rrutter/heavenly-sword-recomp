# hs-recomp

A native port of the PlayStation 3 game *Heavenly Sword* to Windows, Linux and a jailbroken PS5, made by static
recompilation. It works with your own disc, version 1.00, from [the US, Europe, Asia, Korea or Japan](#discs).

> **This repository contains no game code, game data, firmware or keys.** You need your own
> copy of the game. The build turns your copy into a native program on your own machine, and
> nothing made from the game ever leaves it.
>
> A fan project. Not affiliated with, endorsed by or connected to Sony Interactive
> Entertainment or Ninja Theory. *Heavenly Sword* is a trademark of its owner.

## What it is

The game's PowerPC (PPU) and SPU programs are translated to C ahead of time and compiled for
the target machine. The PS3 system libraries, the SPU job system and the RSX graphics chip are
re-created on top of [ps3recomp](https://github.com/sp00nznet/ps3recomp) (MIT), with a Vulkan
renderer on every system. The goal is the original game, unchanged, only smoother: speed changes are checked
bit for bit against the original code path before they are switched on.

Status: finished start to finish on the PS5. The Windows version is the same game code and is
tested level by level, but nobody has played it through to the end yet.

## Performance

Frames per second in play, against the game on a real PS3. Every figure counts the game's own frames.

| Level | Average | Worst 30 s | Real PS3 average | Real PS3 worst 30 s |
| --- | --- | --- | --- | --- |
| **PS5** | | | | |
| Prologue, army battle | 34.8 | 34.4 | 21.0 | 21.0 |
| 1-3 Dawn Siege | 37.1 | 35.9 | 20.7 | 19.9 |
| 1-4 The Escape | 49.9 | 47.3 | 27.7 | 24.2 |
| 2-2, the big fight | 43.1 | 39.3 | 26.2 | 24.2 |
| 2-4 Flying Fox | 43.0 | 34.3 | 28.5 | 24.4 |
| 2-10 Shen's escape | 43.8 | 39.5 | 26.8 | 24.2 |
| 5-1 Bohan's Army, cannon battle | 32.2 | 28.5 | 19.3 | 16.8 |
| Final boss, middle part | 59.9 | 59.8 | 24.2 | 20.3 |
| Final boss, last part | 38.0 | 33.4 | 24.9 | 21.5 |
| **Average laptop**, Windows | | | | |
| Prologue, army battle | 33.5 | 33.2 | 21.0 | 21.0 |
| 2-2, the big fight | 37.7 | 33.4 | 26.2 | 24.2 |
| 5-1 Bohan's Army, cannon battle | 27.0 | 25.0 | 19.3 | 16.8 |
| **Old laptop**, Windows, rough figures | | | | |
| Prologue, army battle | 17.0 | 16.3 | 21.0 | 21.0 |
| 2-2, the big fight | 24.7 | 21.9 | 26.2 | 24.2 |
| 5-1 Bohan's Army, cannon battle | 16.4 | 15.1 | 19.3 | 16.8 |
| **Old desktop**, Windows | | | | |
| Prologue, army battle | 25.6 | 25.2 | 21.0 | 21.0 |
| 2-2, the big fight | 36.8 | 30.5 | 26.2 | 24.2 |
| 5-1 Bohan's Army, cannon battle | 22.7 | 20.8 | 19.3 | 16.8 |

The PS5 figures are 0.1.14 with the US disc, one play of each level by hand on 28 December 2026. The PS5 version of 0.2.0 has the same game code, so we did not measure it again.
The European, Asian and Japanese editions were each started on the PS5 and played through the prologue battle; the full set of levels was measured on the US disc only.
The 1-4 figures, on both consoles, are the first 158 seconds of play.
The laptop and desktop figures are 0.2.0.
The average laptop is a 2019 MacBook Pro running Windows (Intel Core i7-9750H, Radeon Pro 5500M).
The old laptop is a 2014 MacBook Pro running Windows (Intel Core i7-4980HQ, GeForce GT 750M). It ran hot the whole time, so
take its figures as rough.
The old desktop has an Intel Core i7-4790 from 2014, the oldest kind of processor the game runs on, with a
much newer graphics card (GeForce RTX 3090).
On the PCs, recorded button presses are replayed in 2-2 and 5-1, so the fights are alike but not identical; in the prologue
nobody is at the controller.
The game on the PS3 limits itself to 30 in play; this port goes up to 60, the most the game is made to show.
The PS3 is a real console with the disc version 1.00 and a small frame logger.

Loading from the title screen to the menu takes 3.7 seconds on the PS5 and about 14 to 16 on the PS3.

Want to help make it faster? [Performance leads](docs/PERFORMANCE_LEADS.md) lists the ideas that are
still open, and [performance dead ends](docs/PERFORMANCE_DEAD_ENDS.md) the ones that did not work.
Thinking about a fork? [Remaster ideas](docs/REMASTER_IDEAS.md) lists the ones this port will not take, because they change
the game.

## Testing

- **Finished once, on the PS5**: the final boss fell on 13 December 2026, in a game played from
  the start on this version.
- **Nine levels on the PC before a release**: the prologue battle, 1-1, 1-3, 1-4, a fight in 2-2, the
  Roach level, the Flying Fox boss fight in chapter 4, the cannon battle of 5-1 and the last part of
  the Raven King battle. In 1-3, 1-4, 2-2, the Roach level and 5-1 recorded play is replayed; in the
  others nobody is at the controller. The release goes out only if none of them crashes or shows a
  difference.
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

Known: the heaviest fights on the PS5 still drop below 30.

## What you need

- **Your own copy of the game**, one of the discs below, as a folder (PS3_GAME inside), a decrypted .iso, or an
  encrypted .iso with its `.dkey` file next to it (same name). The builder checks it against known copies (hashes
  only) and stops on any other version or a modified copy.
- **Windows 10 or 11, or Linux, 64-bit**, with about 30 GB free and 8 GB of memory or more.
- **A processor with FMA3**: Intel Core 4th generation (Haswell, 2013) or newer, or any AMD Ryzen. Intel's 3rd
  generation and older cannot run it, nor can many Pentium and Celeron models, even newer ones. The processor does
  most of the work.
- **A graphics card with a Vulkan driver** and 2 GB of graphics memory (the game uses about 0.7 GB). Any NVIDIA, AMD
  or Intel card with a current driver should do.
- **No internet connection during the build.** Nothing is downloaded while building: every
  tool and library comes with the builder. On Linux you install a few tools from your distribution
  first, and for the source route below all of them.

### Discs

| Disc | Number |
| --- | --- |
| US | BCUS98132 |
| Europe | BCES00078 |
| Asia, and Korea | BCAS20016 |
| Japan | BCJS30016 |

All of them in **version 1.00**, the game as it is on the disc.

- **The Korean disc is the Asian one.** Its box and disc say BCKS10010, but the game on it calls itself BCAS20016,
  and the builder treats it as that.
- **The 1.10 update is not supported and won't be.** A copy with the update's program is refused: copy the disc
  again, without the update.

## The SPU programs

The PS3's Cell processor gives a game six SPUs, small vector processors that do much of its heavy
lifting. Heavenly Sword runs 16 programs on them. All 16 are translated to C like the rest of the
game. Many also run partly or wholly as **native code**, rewritten for the host CPU by hand or as call trees
generated from the SPU code and checked against it: 11 of them on the PS5, 7 on Windows and Linux.

| SPU program | What it does | On the PS5 | On Windows and Linux |
| --- | --- | --- | --- |
| Job manager | hands the jobs below to the SPUs | native | native |
| Skinning | the bone matrices every skinned model is drawn with | native, by hand | native, by hand |
| Visibility culling | which objects the camera and the shadow maps can see | native, with a hand-written kernel | native, with a hand-written kernel |
| Cloth | flags and banners in the wind | native, eight links at a time | native, eight links at a time |
| Blend shapes | facial animation | native | native |
| Character animation | animation trees into joint positions | mostly native | mostly native |
| Sound mixer (FMOD) | mixes every sound, decodes MPEG and ADPCM audio | the busiest parts native | the busiest parts native |
| Havok collision detection | which bodies touch | partly native (582 call trees between the two) | translated |
| Havok solver | constraints, velocities, motion | partly native | translated |
| Army, second job | moves each battalion's soldiers | translated, hottest loops by hand | translated |
| Army, third job | the frame's soldier list | translated, its sort by hand | translated |
| Army, first job | hands out the other army jobs | translated | translated |
| Batch renderer | draw commands for the army | translated | translated |
| SPU renderer | draw commands for the scene | translated | translated |
| Hair and chains | Nariko's hair, sleeves, tassels | translated | translated |
| Water | waves and buoys | translated | translated |

Every native part keeps the translated code beside it: a switch runs the original instead,
and a check mode runs both and compares the results bit for bit (memory, registers and
transfers). That is how each one was proven before it was switched on.

On the PS5, 362 of the busiest functions of the game's main program run as native code too, made from the translated ones
and compared with them. Since 0.2.0 the Windows and Linux programs hold that code as well, switched off.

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

## Playing

- On Windows and Linux the game starts in fullscreen. **F11** or **Alt+Enter** switches to a window and back. To start in
  a window every time, put `PS3RECOMP_FULLSCREEN=0` in `hs-env.txt`, in the folder the game was installed to.
- `HS_SHOW_FPS=1` in the same file shows the frame rate.
- `HS_LOCK_30FPS=1` in the same file holds the game at 30 frames a second; leave it out for 60. The game's speed stays the same.
  On the PS5 the file is `hs-env.txt` in the title's folder.
- Start the game with the launcher the builder makes. Third-party launcher support won't be added here; forks are welcome to add it.

### Keyboard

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

## Building for a jailbroken PS5

The builder runs on a Windows or Linux PC; the next two sections say how to start it. To make the PS5 version,
choose **A jailbroken PS5** on its first page. It makes a homebrew title folder with the game inside, named after your disc; copy it to an
exFAT USB drive as `homebrew/` plus that name and start it from the home screen. Leave at least 4 GB free on the
drive besides it: at the first start the game installs about 2 GB of its own data, as on the PS3. The parts for it come with the
builder (`tools/ps5-kit`: the PS5 payload SDK, PS5 Vulkan/RADV and the title template, each with
its source and licence in `SOURCES.txt`). On Windows the PS5 compiler (LLVM 20) comes with it
too; on Linux install LLVM 20 (`sudo apt install clang-20 lld-20 llvm-20` on Debian and Ubuntu).
The PS5 build took 15 to 26 minutes on our 16-core desktop, the PC build 15 to 17, compiling two to four files at a time.
A PC with less memory or a slower processor takes longer.

**It needs ShadowMount+ 1.7beta8 or newer.** Older versions do not show the game, because they only list titles whose ID starts
with PPSA, CUSA or FAKE (1.7beta7 also LAPY). If you stay on an older ShadowMount+, keep using the v0.1.x releases (v0.1.14 is the last), which use
the title ID PPSA99202. Other launchers have not been checked.

Each edition is its own title, with its own tile and its own saves, so a drive can hold all four:

| Edition | Folder and title ID | Tile |
|---|---|---|
| US | `BCUS98132` | Heavenly Sword (U.S.) |
| Europe | `BCES00078` | Heavenly Sword (EU) |
| Japan | `BCJS30016` | Heavenly Sword (JP) |
| Korea (Asian software id) | `BCAS20016` | Heavenly Sword (KR) |

**Copying it over.** Best is with the drive plugged into your PC. Over the network (FTP), with ShadowMount+ running, copy everything else first and
the `sce_sys` folder last: ShadowMount+ shows the game as soon as it finds `sce_sys`, and gives up after two tries while the program is not there yet.
If the tile appears but does not start after a network copy, load ShadowMount+ again.

**Coming from v0.1.x?** Its folder is `homebrew/PPSA99202`, with your saves inside.

1. Close the game.
2. If that folder holds the same edition, rename it on the drive to the new name, for example `BCUS98132`.
3. Copy the new folder over it; ShadowMount+ then adds the new tile. Over FTP, do this right after the rename, because it looks every 15 seconds, and
   here copy `sce_sys` first: the program is already in the folder. Start the game when everything is copied.
4. Delete the old tile (Options button, Delete). Do this last, after the rename.

If it holds another edition, copy the new folder beside it.

**Your saves come along by themselves.** They are inside the old folder, so a rename keeps them; the builder does that rename for you when it
puts the game where the old folder is. If you copy the new folder beside an old one instead, the game looks at its first start for an
older save of the same edition on your drives and copies the newest. It never moves, changes or deletes the old one. To copy one by hand,
the save folder is `gamedata/dev_hdd0/home/00000001/savedata/<title ID>-GAMEAUTOSAVE` inside each title folder.

If the PS5 says **CE-105773-3** when you start the game, the jailbreak was most likely lost when
the PS5 went into rest mode: restart the PS5 fully and run the jailbreak again.

## Building (one-zip builder, Windows)

Unzip **HeavenlySwordBuilder.zip** anywhere, double-click **Heavenly Sword Builder.cmd**, and
follow the page it opens in your browser (served on 127.0.0.1 only, never on the network):

1. It checks your copy.
2. It decrypts the game's program from your copy (`decryption/`: removable; without it,
   decrypt with RPCS3 first and pass the EBOOT.elf it makes).
3. It translates the program's code to C with the scripts in this repository.
4. It compiles it for your PC.
5. It installs the game with a **Play Heavenly Sword** launcher.

It took 15 to 17 minutes on our 16-core desktop, compiling two files at a time; a slower processor takes longer.
The game only ever exists on your machine.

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
(WSL) and with software graphics. One player has built and started it on their own Linux PC; more reports are welcome.
A Steam Deck has no compiler; building on a PC and copying the install folder over may work, but nobody
has tried it yet.

## Something wrong?

Open an [issue](https://github.com/rrutter/heavenly-sword-recomp/issues). Say which disc you have, your processor and
graphics card, and where in the game it happened. If the game misbehaves, attach `play/play.log` from the folder it was
installed to; if the build stopped, use the builder's **Copy details**. A log can show folder names from your PC, so look it over first.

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
| `docs/` | Performance: open leads and dead ends; remaster ideas |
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
XP jars or a chapter's end screen (we met it in an emulator and in early PS5 builds). We found it while porting
and fixed it in the recompilation: the worker asks again every time it wakes to an empty slot.

The same mistake sits at a second spot: a worker that wants to give memory back and finds the slot full also asks only
once. We met that one in December 2026, twice on the PS5 and once on a PC, in test builds. Since builder 0.1.13 the
worker asks again there too, as long as no request of its own is still on the way.

Later, while carrying the port to the Asian edition (BCAS20016), we found that its physics program, a later
build of the game, already does exactly that at both spots: the original team found and fixed the same
bug themselves. The Japanese edition (BCJS30016) is that same later build. The Asian and Japanese editions are
supported from builder 0.1.9 and 0.1.10 on.

We had reported the freeze to an emulator project in December 2026. It was closed as not planned, because the fix we
offered changed the game's code rather than the emulator. The Asian edition settles where the bug lives: in the
game's own code, which its developers changed in a later build. How often it shows depends on timing, which is
why some setups hit it far more than others.

## A footnote on scope

All the talk of remastering this game takes me back to the early 2000s and the jDoom days, when I remastered
texture and model packs as "the_envid". I know where remasters go to die, and they never end. So this project
stays scoped to the original game, unchanged, only smoother. If you want to take it further, please fork it;
[Remaster ideas](docs/REMASTER_IDEAS.md) is a place to start.

*Russ*
