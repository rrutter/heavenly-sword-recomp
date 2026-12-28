#!/usr/bin/env python3
"""make_builder_linux.py -- the Linux builder bundle for players (run it on Linux).

    python3 -I scripts/make_builder_linux.py --src <a recursive clone of heavenly-sword-recomp>
                                             --tools <folder> --wheels <folder> --out <fresh folder> [--tar]

Lays out <out>/HeavenlySwordBuilder:
    heavenly-sword-builder.sh      run it: checks what is installed, then opens the builder's window
    wheels/                        pycryptodome (installed into a private Python environment on first start)
    tools/sdl2-headers             SDL2 2.32.10 headers (the game uses the system's SDL2 library)
    tools/vulkan-headers           Vulkan-Headers
    tools/glslang-linux            glslang, built for Linux
    tools/ps5-kit                  the PS5 output's parts (see ps5-kit/SOURCES.txt), Linux packaging tool
    src/                           the public repos (no .git)
    LICENSES.txt
The system provides Python 3.9+, CMake 3.20+, Ninja, clang (and clang-20 + lld-20 for the PS5): the launcher
names the packages when one is missing. Nothing from the game is inside: run scripts/leakscan.py --tree on src/.
"""
import argparse, glob, os, shutil, stat, sys, tarfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import pack_kit

LAUNCH = r'''#!/bin/sh
# Heavenly Sword Builder (Linux): checks the tools, then opens the builder's page in your browser.
# Leave this terminal open while it builds.
HERE="$(cd "$(dirname "$0")" && pwd)"
cd "$HERE" || exit 1
missing=""
need() { command -v "$1" >/dev/null 2>&1 || missing="$missing $2"; }
need python3 python3
need cmake cmake
need ninja ninja-build
command -v clang >/dev/null 2>&1 || command -v clang-20 >/dev/null 2>&1 || missing="$missing clang"
if [ -n "$missing" ]; then
  echo "Please install first:$missing (and python3-venv)"
  echo "  Debian/Ubuntu/Mint: sudo apt install python3-venv cmake ninja-build clang libsdl2-2.0-0"
  echo "  Fedora:             sudo dnf install python3 cmake ninja-build clang SDL2"
  echo "  Arch:               sudo pacman -S python cmake ninja clang sdl2"
  echo "For the PS5 version also LLVM 20 (Debian/Ubuntu: sudo apt install clang-20 lld-20 llvm-20)."
  exit 1
fi
if [ ! -x "$HERE/.venv/bin/python" ]; then
  python3 -m venv "$HERE/.venv" || { echo "python3 -m venv failed: install python3-venv"; exit 1; }
  "$HERE/.venv/bin/python" -m pip install -q --no-index "$HERE"/wheels/*.whl || exit 1
fi
export HSBUILD_TOOLS="$HERE/tools"
command -v clang >/dev/null 2>&1 || export HSBUILD_CC="$(command -v clang-20)"
exec "$HERE/.venv/bin/python" -I -B "$HERE/src/builder/hsbuild_cli.py" gui "$@"
'''

LICENSES = """Heavenly Sword Builder (Linux): what is inside and under which licence

src/                       heavenly-sword-recomp, hs-native, hs-decrypt (MIT); ps3recomp fork (MIT;
                           third_party/at3_standalone = ATRAC3 decoders from PPSSPP/ffmpeg, LGPL-2.1+;
                           third_party/smaa = SMAA, MIT)
wheels/                    pycryptodome (BSD 2-Clause and public domain parts)
tools/sdl2-headers         SDL2 2.32.10 headers (zlib licence, LICENSE.txt in it)
tools/vulkan-headers       Vulkan-Headers (Apache 2.0 / MIT)
tools/glslang-linux        glslang (BSD 3-Clause and others), built for Linux
tools/ps5-kit              the PS5 output's parts: PS5 payload SDK and PS5_Vulkan link parts (GPL-3.0-or-later),
                           RADV/Mesa (MIT and others), PS5 title template (MIT), glslang; each part's source,
                           revision and licence in tools/ps5-kit/SOURCES.txt

No game data, no translated game code. The builder makes the game from your own copy, on your PC,
and downloads nothing while it builds. The program it makes is for your own use: don't share it.
A fan project, not affiliated with Sony Interactive Entertainment or Ninja Theory.
"""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", required=True)
    ap.add_argument("--tools", required=True, help="sdl2-headers, vulkan-headers, glslang-linux, ps5-kit")
    ap.add_argument("--wheels", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--llvm", default="/usr/lib/llvm-20/bin", help="LLVM 20's programs (llvm-objcopy)")
    ap.add_argument("--tar", action="store_true")
    a = ap.parse_args()
    root = os.path.join(os.path.abspath(a.out), "HeavenlySwordBuilder")
    if os.path.exists(root):
        sys.exit(root + " exists: pick a fresh --out")
    os.makedirs(root)
    for t in ("sdl2-headers", "vulkan-headers", "glslang-linux", "ps5-kit"):
        src = os.path.join(a.tools, t)
        if not os.path.isdir(src):
            sys.exit("missing " + src)
        shutil.copytree(src, os.path.join(root, "tools", t), symlinks=False,
                        ignore=shutil.ignore_patterns("__pycache__", "win", "configure.log", "LABLOG.md", "QUEST.md"))
    shutil.rmtree(os.path.join(root, "tools", "ps5-kit", "title", "hs"), ignore_errors=True)
    pack_kit.strip_debug(os.path.join(root, "tools", "ps5-kit"), a.llvm)
    os.makedirs(os.path.join(root, "wheels"))
    for w in glob.glob(os.path.join(a.wheels, "*.whl")):
        shutil.copy2(w, os.path.join(root, "wheels"))
    shutil.copytree(a.src, os.path.join(root, "src"), ignore=shutil.ignore_patterns(".git", "__pycache__", "*.pyc"))
    for p in glob.glob(os.path.join(root, "src", "builder", "ps5", "*.sh")) + \
            [os.path.join(root, "tools", "ps5-kit", "bin", "ps5-native-tool")]:
        os.chmod(p, os.stat(p).st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
    launcher = os.path.join(root, "heavenly-sword-builder.sh")
    with open(launcher, "w", newline="\n") as f:
        f.write(LAUNCH)
    os.chmod(launcher, 0o755)
    with open(os.path.join(root, "LICENSES.txt"), "w", newline="\n") as f:
        f.write(LICENSES)
    total = sum(os.path.getsize(os.path.join(d, f)) for d, _, fs in os.walk(root) for f in fs)
    print("folder: %s (%.0f MB)" % (root, total / 2 ** 20))
    if a.tar:
        t = root + "-linux.tar.gz"
        with tarfile.open(t, "w:gz") as tf:
            tf.add(root, arcname="HeavenlySwordBuilder",
                   filter=lambda ti: None if "__pycache__" in ti.name else ti)
        print("tar: %s (%.0f MB)" % (t, os.path.getsize(t) / 2 ** 20))


if __name__ == "__main__":
    main()
