# hs-recomp

A native port of the PlayStation 3 game *Heavenly Sword* (disc BCUS98132, version 1.00) to
Windows, Linux and a jailbroken PS5, made by static recompilation.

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
renderer. The goal is the original game, unchanged, only smoother: speed changes are checked
bit for bit against the original code path before they are switched on.

Status: playable start to finish on the PS5 and on Windows.

## What you need

- **Your own copy of the game**: US disc BCUS98132, version 1.00, as a folder (PS3_GAME inside), a
  decrypted .iso, or an encrypted .iso with its `.dkey` file next to it (same name). The builder
  checks it against known copies (hashes only) and stops on any other version or a modified copy.
  **Version 1.10 (the update) is not supported and won't be.** A copy with the 1.10 update's
  EBOOT is refused: copy the disc again, without the update. Other regions will come later.
- **A 64-bit PC**: Windows 10 or 11, or Linux on x86-64, about 30 GB free, 8 GB of memory or
  more, and a graphics card with Vulkan and 2 GB of graphics memory (the game uses about 0.7 GB;
  an RTX 5090 runs it at about 13% load). The processor does most of the work.
- **No internet connection during the build.** Nothing is downloaded while building: every
  tool and library comes with the builder (or, for the source route below, you install it
  yourself first).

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
as `homebrew/PPSA99202` and start it from your homebrew launcher. The parts for it come with the
builder (`tools/ps5-kit`: the PS5 payload SDK, PS5 Vulkan/RADV and the title template, each with
its source and licence in `SOURCES.txt`). On Windows the PS5 compiler (LLVM 20) comes with it
too; on Linux install LLVM 20 (`sudo apt install clang-20 lld-20 llvm-20` on Debian and Ubuntu).
The PS5 build takes much longer than the PC one, about 1.5 hours on a recent 8-core PC.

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
| `scripts/` | Lift, generate and build scripts, `public_export.py` and `leakscan.py` |

## Licence

MIT, see [LICENSE](LICENSE). Third-party parts keep their own licences: ps3recomp (MIT),
the ATRAC3 decoders from PPSSPP/ffmpeg (LGPL-2.1+, in `ps3recomp/third_party/at3_standalone`),
SMAA (MIT). The program the builder makes is for your own use: it contains code translated from
your copy of the game and must not be shared.
