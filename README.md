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

## Building

You need your own disc (or a dump of it) of the US version 1.00, BCUS98132.

```
git clone --recursive https://github.com/rrutter/heavenly-sword-recomp
cd heavenly-sword-recomp
python -I builder/hsbuild_cli.py gui
```

The builder opens a page in your browser (served on 127.0.0.1 only) and walks through it:

1. It checks your copy (a game folder, a plain or encrypted .iso) against a list of known copies (hashes only).
2. It decrypts the game's program from your copy (`decryption/`, removable: without it, decrypt with RPCS3 and pass `--elf`).
3. It translates the program's code to C with the scripts in this repository.
4. It compiles it for this PC (Windows: llvm-mingw or Visual Studio's clang-cl; Linux: clang).
5. It installs the game with a "Play Heavenly Sword" launcher.

The same steps without the window: `python -I builder/hsbuild_cli.py build <your copy> --work <dir> --install <dir>`.
A one-zip download with the compiler and Python inside is on the way.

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
the ATRAC3 decoders from PPSSPP/ffmpeg (LGPL-2.1+), SMAA (MIT).
