#!/usr/bin/env python3
"""make_builder_zip.py -- the one-zip Windows builder for players.

    python -I scripts/make_builder_zip.py --src <a recursive clone of heavenly-sword-recomp>
                                          --dl <folder with the downloads> --out <fresh folder> [--zip]

Lays out <out>/HeavenlySwordBuilder:
    Heavenly Sword Builder.cmd     double-click: opens the builder's window
    python/                        Python (embeddable) + pycryptodome
    tools/                         llvm-mingw (x86_64 only), CMake, Ninja, glslang (built with that
                                   llvm-mingw), Vulkan-Headers
    tools/ps5-kit, llvm-20.1.2-ps5 (with --ps5-kit / --ps5-llvm) the PS5 output: payload SDK, RADV, link
                                   parts, title template, glslang for the PS5, LLVM 20.1.2 (see ps5-kit/SOURCES.txt)
    src/                           the public repos (no .git)
    LICENSES.txt                   what each part is and its licence
Nothing from the game is inside: run scripts/leakscan.py --tree on src/ before publishing.

Downloads expected in --dl (official sources, checked by SHA-256 where the source publishes one):
    python-3.14.2-embed-amd64.zip, wheels/pycryptodome-*-win_amd64.whl,
    llvm-mingw-20260407-ucrt-x86_64.zip (LLVM 22.1.3, the gold build's compiler version),
    cmake-4.5.1-windows-x86_64.zip, ninja-win.zip, vulkan-headers-1.4.363.0.zip,
    and the folder glslang-mingw (scripts in builder docs; built from glslang with the same llvm-mingw).
"""
import argparse, glob, os, shutil, sys, zipfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import pack_kit

SHA = {
    "llvm-mingw-20260407-ucrt-x86_64.zip": "3fc6e54b5f1102089d4d37095ba49f7b24e22290da78178b514a86b3126c6d9e",
    "cmake-4.5.1-windows-x86_64.zip": "bfe6eadb245dc8213e0d3feea316b520cb2aae92f5667ffd76059ba6b05c430c",
    "ninja-win.zip": "07fc8261b42b20e71d1720b39068c2e14ffcee6396b76fb7a795fb460b78dc65",
}
LLVM_DROP = ["aarch64-w64-mingw32", "arm64ec-w64-mingw32", "armv7-w64-mingw32", "i686-w64-mingw32", "python",
             "share/man"]

LAUNCH = r'''@echo off
rem Heavenly Sword Builder: opens a page in your browser. Leave this window open while it builds.
cd /d "%~dp0"
title Heavenly Sword Builder
"%~dp0python\python.exe" -I -B "%~dp0src\builder\hsbuild_cli.py" gui
if errorlevel 1 pause
'''

LICENSES = """Heavenly Sword Builder: what is inside and under which licence

src/                       heavenly-sword-recomp, hs-native, hs-decrypt (MIT); ps3recomp fork (MIT;
                           third_party/at3_standalone = ATRAC3 decoders from PPSSPP/ffmpeg, LGPL-2.1+;
                           third_party/smaa = SMAA, MIT)
python/                    Python 3.14 embeddable package (PSF License); pycryptodome (BSD 2-Clause and
                           public domain parts)
tools/llvm-mingw-*         llvm-mingw by Martin Storsjo: LLVM (Apache 2.0 with LLVM exception),
                           mingw-w64 (ZPL 2.1 and others, see its LICENSE.TXT)
tools/cmake-*              CMake (BSD 3-Clause)
tools/ninja                Ninja (Apache 2.0)
tools/glslang-mingw        glslang (BSD 3-Clause and others, see LICENSE.txt in it), built with llvm-mingw
tools/vulkan-headers       Vulkan-Headers (Apache 2.0 / MIT)
tools/ps5-kit              the PS5 output's parts: PS5 payload SDK and PS5_Vulkan link parts (GPL-3.0-or-later),
                           RADV/Mesa (MIT and others), PS5 title template (MIT), glslang; each part's source,
                           revision and licence in tools/ps5-kit/SOURCES.txt
tools/llvm-*-ps5           LLVM 20.1.2, official Windows release (Apache 2.0 with LLVM exception)

No game data, no translated game code. The builder makes the game from your own copy, on your PC,
and downloads nothing while it builds. The program it makes is for your own use: don't share it.
A fan project, not affiliated with Sony Interactive Entertainment or Ninja Theory.
"""


def sha256(p):
    import hashlib
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def unzip(z, dest, strip=False):
    with zipfile.ZipFile(z) as zf:
        if not strip:
            zf.extractall(dest)
            return
        top = os.path.commonprefix([n for n in zf.namelist()]).split("/")[0] + "/"
        for m in zf.infolist():
            if m.filename.startswith(top) and m.filename != top:
                m.filename = m.filename[len(top):]
                zf.extract(m, dest)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", required=True)
    ap.add_argument("--dl", required=True)
    ap.add_argument("--glslang", required=True, help="glslang-mingw install folder (include/, lib/)")
    ap.add_argument("--out", required=True)
    ap.add_argument("--ps5-kit", help="the PS5 kit folder (sdk, pv, radv, title, glslang, builtins, bin, src)")
    ap.add_argument("--ps5-llvm", help="LLVM 20.1.2 for Windows, unpacked (the PS5 compiler)")
    ap.add_argument("--zip", action="store_true")
    a = ap.parse_args()
    root = os.path.join(os.path.abspath(a.out), "HeavenlySwordBuilder")
    if os.path.exists(root):
        sys.exit(root + " exists: pick a fresh --out")
    for name, want in SHA.items():
        got = sha256(os.path.join(a.dl, name))
        if got != want:
            sys.exit("%s: sha256 %s, expected %s" % (name, got, want))
    os.makedirs(root)
    tools = os.path.join(root, "tools")

    print("python")
    py = os.path.join(root, "python")
    unzip(os.path.join(a.dl, "python-3.14.2-embed-amd64.zip"), py)
    site = os.path.join(py, "Lib", "site-packages")
    os.makedirs(site)
    for whl in glob.glob(os.path.join(a.dl, "wheels", "*.whl")):
        unzip(whl, site)
    pth = glob.glob(os.path.join(py, "python*._pth"))[0]
    with open(pth, "a", encoding="utf-8") as f:
        f.write("Lib\\site-packages\n")
        # the embeddable Python does not put a script's own folder on sys.path, and the build's scripts import their
        # neighbours: these two folders are where they live
        f.write("..\\src\\ps3recomp\\tools\n..\\src\\scripts\n")

    print("llvm-mingw")
    unzip(os.path.join(a.dl, "llvm-mingw-20260407-ucrt-x86_64.zip"), tools)
    llvm = glob.glob(os.path.join(tools, "llvm-mingw-*"))[0]
    for d in LLVM_DROP:
        shutil.rmtree(os.path.join(llvm, d), ignore_errors=True)
    print("cmake, ninja, vulkan-headers, glslang")
    unzip(os.path.join(a.dl, "cmake-4.5.1-windows-x86_64.zip"), tools)
    for d in ("doc", "man"):
        shutil.rmtree(os.path.join(tools, "cmake-4.5.1-windows-x86_64", d), ignore_errors=True)
    unzip(os.path.join(a.dl, "ninja-win.zip"), os.path.join(tools, "ninja"))
    unzip(os.path.join(a.dl, "vulkan-headers-1.4.363.0.zip"), os.path.join(tools, "vulkan-headers"), strip=True)
    shutil.copytree(a.glslang, os.path.join(tools, "glslang-mingw"))

    if a.ps5_kit:
        print("ps5-kit, llvm for the PS5")
        shutil.copytree(a.ps5_kit, os.path.join(tools, "ps5-kit"),
                        ignore=shutil.ignore_patterns("win", "__pycache__", "configure.log", "LABLOG.md", "QUEST.md"))
        shutil.rmtree(os.path.join(tools, "ps5-kit", "title", "hs"), ignore_errors=True)   # the builder lays ps5title/ over it
        pack_kit.strip_debug(os.path.join(tools, "ps5-kit"), os.path.join(a.ps5_llvm, "bin"))
        dst = os.path.join(tools, "llvm-20.1.2-ps5")
        os.makedirs(os.path.join(dst, "bin"))
        for exe in ("clang.exe", "clang++.exe", "ld.lld.exe", "llvm-ar.exe", "llvm-ranlib.exe", "llvm-nm.exe"):
            shutil.copy2(os.path.join(a.ps5_llvm, "bin", exe), os.path.join(dst, "bin", exe))
        for dll in glob.glob(os.path.join(a.ps5_llvm, "bin", "*.dll")):
            shutil.copy2(dll, os.path.join(dst, "bin"))
        shutil.copytree(os.path.join(a.ps5_llvm, "lib", "clang"), os.path.join(dst, "lib", "clang"))
        for f in ("LICENSE.TXT", "README.md"):
            if os.path.isfile(os.path.join(a.ps5_llvm, f)):
                shutil.copy2(os.path.join(a.ps5_llvm, f), dst)

    print("src")
    shutil.copytree(a.src, os.path.join(root, "src"),
                    ignore=shutil.ignore_patterns(".git", "__pycache__", "*.pyc"))
    with open(os.path.join(root, "Heavenly Sword Builder.cmd"), "w", newline="\r\n") as f:
        f.write(LAUNCH)
    with open(os.path.join(root, "LICENSES.txt"), "w", newline="\r\n") as f:
        f.write(LICENSES)

    total = sum(os.path.getsize(os.path.join(d, f)) for d, _, fs in os.walk(root) for f in fs)
    print("folder: %s (%.0f MB)" % (root, total / 2 ** 20))
    if a.zip:
        z = root + ".zip"
        with zipfile.ZipFile(z, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
            for d, dirs, fs in os.walk(root):
                dirs[:] = [x for x in dirs if x != "__pycache__"]   # never ship caches made by a test run
                for f in fs:
                    p = os.path.join(d, f)
                    zf.write(p, os.path.relpath(p, os.path.dirname(root)))
        print("zip: %s (%.0f MB)" % (z, os.path.getsize(z) / 2 ** 20))


if __name__ == "__main__":
    main()
