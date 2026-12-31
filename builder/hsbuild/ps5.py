"""The PS5 build: the same lifted code, compiled with the PS5 payload SDK's clang and linked into a
jailbroken-PS5 title (eboot.bin), on Windows or Linux, without WSL or bash.

Steps (each a function the build command calls under its own resumable stamp):
  port   the port's two static archives (CMake + Ninja, the PS5 cross toolchain in builder/ps5)
  title  the title's own objects (the PS5 Vulkan Template + ps5title/ from this repo)
  link   hsbuild/ps5link.py: the title link and signing (eboot.bin), shaders, param.json, libc.prx
The output is a title folder named by the disc id (BCUS98132/), to copy to a drive's homebrew/ folder with the game inside.

Tools (in the builder's tools folder, or HSBUILD_PS5_KIT / HSBUILD_PS5_CLANG):
  llvm-*-ps5/      LLVM 20.1.2 (the gold PS5 builds' compiler version)
  ps5-kit/sdk      the PS5 payload SDK (John Toernblom, GPL-3.0 tools / headers and stubs)
  ps5-kit/pv       PS5_Vulkan's link parts (Mihawk, GPL-3.0-or-later)
  ps5-kit/radv     the RADV (Mesa) Vulkan driver for the PS5, built as one archive
  ps5-kit/title    the PS5 Vulkan Template (Mihawk, MIT)
  ps5-kit/glslang  glslang built for the PS5
  ps5-kit/builtins libclang_rt.builtins-x86_64.a; ps5-kit/bin: ps5-native-tool
"""
import glob, os, shutil

from .pipeline import REPO
from . import compile as cc

EXE = ".exe" if os.name == "nt" else ""
TITLE_ID = "PPSA99202"            # ps5title/param.json's id: what the title is compiled and linked as, and every edition's id up to v0.1.x

# From 0.2.0 on each edition is its own title: title id = folder name = the disc id, so its own tile and its own save.
# ShadowMount+ takes such an id since 1.7beta8 (is_supported_game_title_id: four capitals and five digits).
MIN_LOADER = "ShadowMount+ 1.7beta8"

# The home screen tile's name and the concept id by edition; any other edition keeps what ps5title/param.json says.
NAME = "Heavenly Sword"
TILES = {
    "BCUS98132": (NAME + " (U.S.)", "99202"),
    "BCES00078": (NAME + " (EU)", "99278"),
    "BCJS30016": (NAME + " (JP)", "99230"),
    "BCAS20016": (NAME + " (KR)", "99220"),      # KR on purpose: the Asian software id, also on the disc in the Korean box, and known as the Korean version
}

# platform flags of every PS5 build (the game's own settings are the version data's "ps5" block)
PLATFORM = {
    "CMAKE_C_FLAGS": "-march=znver2 -fno-omit-frame-pointer",
    "CMAKE_CXX_FLAGS": "-march=znver2 -fno-omit-frame-pointer",
    "PS3RECOMP_RSX_VULKAN": "ON",
    "PS3RECOMP_NULL_HOST_IO": "ON",
    "PS3RECOMP_VK_DISPLAY": "ON",
    "PS3RECOMP_VK_STATIC_ICD": "ON",
    "PORT_STATIC_LIBRARY": "ON",
}


def kit_dir():
    k = os.environ.get("HSBUILD_PS5_KIT") or cc._tool("ps5-kit")
    return k if k and os.path.isdir(k) else None


def clang_dir():
    """LLVM 20 for the PS5: HSBUILD_PS5_CLANG, the tools folder's llvm-*-ps5, or on Linux the system's LLVM 20
    (Debian/Ubuntu: apt install clang-20 lld-20 llvm-20)."""
    c = os.environ.get("HSBUILD_PS5_CLANG")
    if not c:
        d = cc._tool("llvm-*-ps5")
        c = os.path.join(d, "bin") if d else None
    if not c and os.name != "nt":
        c = next((p for p in ("/usr/lib/llvm-20/bin", "/usr/lib64/llvm20/bin", "/usr/lib/llvm20/bin")
                  if os.path.isfile(os.path.join(p, "ld.lld"))), None)
    return c if c and os.path.isfile(os.path.join(c, "clang" + EXE)) else None


def available():
    """None when the PS5 tools are all there, else what is missing (for the window's PS5 choice)."""
    k, c = kit_dir(), clang_dir()
    if not k:
        return "the PS5 tools (ps5-kit) are not in the tools folder"
    if not c:
        return ("the PS5 compiler (llvm-*-ps5) is not in the tools folder" if os.name == "nt" else
                "LLVM 20 is not installed (Debian/Ubuntu: apt install clang-20 lld-20 llvm-20)")
    for sub in ("sdk/target/lib", "pv/tooling/native", "radv/lib/libvulkan_radeon.ps5.a", "title/ps5/CMakeLists.txt",
                "glslang/lib/libglslang.a", "builtins/libclang_rt.builtins-x86_64.a", "bin/ps5-native-tool" + EXE):
        if not os.path.exists(os.path.join(k, sub)):
            return "the PS5 tools are incomplete: %s is missing" % sub
    return None


def _env():
    env = cc.mingw_env() if os.name == "nt" else cc.linux_env()      # CMake and Ninja from the tools folder first
    env["HS_PS5_SDK"] = os.path.join(kit_dir(), "sdk").replace("\\", "/")
    env["HS_PS5_CLANG"] = clang_dir().replace("\\", "/")
    return env


def _cmake(env):
    return shutil.which("cmake", path=next(v for k, v in env.items() if k.upper() == "PATH")) or "cmake"


def _toolchain():
    return os.path.join(REPO, "builder", "ps5", "hs-prospero.cmake").replace("\\", "/")


def _fwd(p):
    return p.replace("\\", "/")


def path_map(ps5dir, repo):
    """Fixed names for the three folders of a build, so that where the player unpacked it is not in the program: the
    same source gives the same eboot.bin in any folder. The innermost folder comes last (the compiler takes the last match)."""
    dirs = sorted({(ps5dir, "/hs/work"), (repo, "/hs/src"), (REPO, "/hs/src"), (kit_dir(), "/hs/kit")}, key=lambda x: len(_fwd(x[0])))
    return " ".join('"-ffile-prefix-map=%s=%s"' % (_fwd(os.path.abspath(d)), n) for d, n in dirs)


def port_args(lifter, vd, bdir):
    kit = kit_dir()
    args = ["-S", _fwd(os.path.join(lifter.repo, "port")), "-B", _fwd(bdir), "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_TOOLCHAIN_FILE=" + _toolchain(),
            "-DPS3RECOMP_DIR=" + _fwd(lifter.sdk), "-DRECOMP_DIR=" + _fwd(lifter.nat if lifter.native_ok() else lifter.rec),
            "-DHS_SPU_EXTRA_DIR=" + _fwd(lifter.extra), "-DPORT_SPU_INPUTS=" + _fwd(lifter.elf),
            "-DPORT_EXTENSIONS=" + _fwd(os.path.join(lifter.repo, "port", "cmake", "hs_spu_extra.cmake")),
            "-DPS3RECOMP_VULKAN_INCLUDE_DIR=" + _fwd(os.path.join(kit, "radv", "include")),
            "-DPS3RECOMP_GLSLANG_ROOT=" + _fwd(os.path.join(kit, "glslang")),
            "-DPython3_EXECUTABLE=" + _fwd(lifter.py)]           # the builder's own Python (none may be installed)
    for k, v in list(PLATFORM.items()) + list(vd["ps5"]["cmake"].items()):
        v = v.replace("${REPO}", _fwd(lifter.repo))
        if k == "PORT_RECOMP_OPT" and lifter.native_ok():      # native main: its way in, before the lifted code of every file
            v += ' -include "%s/port/ext/hs_pn.h"' % _fwd(lifter.repo)
        if k in ("CMAKE_C_FLAGS", "CMAKE_CXX_FLAGS"):
            v += " " + path_map(os.path.dirname(bdir), lifter.repo)
        args.append("-D%s=%s" % (k, v))
    args.append("-DHS_PN_LAB=OFF")                             # no lab tools in a player's program
    return args


def build_port(lifter, vd, ps5dir, jobs=None):
    env = _env()
    bdir = os.path.join(ps5dir, "port")
    cc.fresh_dir(bdir, os.path.join(lifter.sdk, ".."))
    lifter.run(_cmake(env), *port_args(lifter, vd, bdir), env=env, script=False)
    lifter.run(_cmake(env), "--build", bdir, "--", "-j", str(jobs or cc.default_jobs()), env=env, script=False)
    for a in ("libMyGameRecomp.a", "ps3recomp_sdk/libps3recomp_runtime.a"):
        if not os.path.isfile(os.path.join(bdir, a)):
            raise RuntimeError("the PS5 port build finished without " + a)


def title_id(edition):
    return edition if edition in TILES else TITLE_ID


def name_title(app, edition):
    """The finished title folder made this edition's own title: folder, title id, content id, concept id and the tile's name; nothing else in
    param.json changes. After the link, not in title-src: the title's CMakeLists.txt compiles that file's name into the program."""
    if edition not in TILES:
        return app
    name, concept = TILES[edition]
    path = os.path.join(app, "sce_sys", "param.json")
    with open(path, "rb") as f:
        b = f.read()
    for old, new in (('"titleName": "%s"' % NAME, '"titleName": "%s"' % name), ('"titleId": "%s"' % TITLE_ID, '"titleId": "%s"' % edition),
                     ('"contentId": "IV0000-%s_00-' % TITLE_ID, '"contentId": "IV0000-%s_00-' % edition),
                     ('"conceptId": "%s"' % TITLE_ID[4:], '"conceptId": "%s"' % concept)):
        if b.count(old.encode()) != 1:
            raise RuntimeError("the PS5 title's param.json is not as expected: " + old)
        b = b.replace(old.encode(), new.encode())
    with open(path, "wb") as f:
        f.write(b)
    out = os.path.join(os.path.dirname(app), edition)
    os.rename(app, out)
    return out


def build_title(lifter, vd, ps5dir, jobs=None):
    """The template copied fresh, this repo's ps5title/ laid over it (as scripts/ps5/title_setup.sh does)."""
    kit = kit_dir()
    title = os.path.join(ps5dir, "title-src")
    if os.path.isdir(title):
        shutil.rmtree(title)
    shutil.copytree(os.path.join(kit, "title"), title)
    ovl = os.path.join(lifter.repo, "ps5title")
    os.makedirs(os.path.join(title, "hs"), exist_ok=True)
    for f in ["hs.cmake", "title_main.cpp"] + [os.path.basename(p) for p in glob.glob(os.path.join(ovl, "hs_*.h"))]:
        shutil.copy(os.path.join(ovl, f), os.path.join(title, "hs", f))
    shutil.copy(os.path.join(ovl, "param.json"), os.path.join(title, "ps5", "sce_sys", "param.json"))
    order = os.path.join(lifter.repo, "builder", "data", vd["ps5"]["link_order"]) if vd["ps5"].get("link_order") else ""
    with open(os.path.join(title, "hs", "hs_paths.cmake"), "w", encoding="utf-8", newline="\n") as f:
        f.write('set(HS_REPO "%s")\nset(HS_PS5_BUILD "%s")\nset(HS_PORT_BUILD "%s")\nset(HS_GLSLANG_DIR "%s")\n'
                'set(HS_HOT_ORDER "%s")\n' % (_fwd(REPO), _fwd(ps5dir), _fwd(os.path.join(ps5dir, "port")),
                                              _fwd(os.path.join(kit, "glslang")), _fwd(order)))
    cml = open(os.path.join(title, "ps5", "CMakeLists.txt"), encoding="utf-8").read()
    if "hs/hs.cmake" not in cml:
        raise RuntimeError("the PS5 title template does not include hs/hs.cmake")
    env = _env()
    from . import __version__
    stamp = os.environ.get("HSBUILD_STAMP") or "builder " + __version__      # the log's first line (a lab build: its date)
    maps = path_map(ps5dir, lifter.repo)
    bdir = os.path.join(ps5dir, "title")
    if os.path.isdir(bdir):
        shutil.rmtree(bdir)
    lifter.run(_cmake(env), "-S", _fwd(os.path.join(title, "ps5")), "-B", _fwd(bdir), "-G", "Ninja",
               "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_TOOLCHAIN_FILE=" + _toolchain(),
               "-DCMAKE_C_FLAGS=" + maps, "-DCMAKE_CXX_FLAGS=" + maps, "-DHS_BUILD_STAMP=" + stamp,
               "-DCMAKE_PROJECT_INCLUDE=" + _fwd(os.path.join(REPO, "builder", "ps5", "hs-title-inputs.cmake")),
               "-DPS5_VULKAN_DIR=" + _fwd(os.path.join(kit, "pv")), env=env, script=False)
    lifter.run(_cmake(env), "--build", bdir, "--target", "samples", "--", "-j", str(jobs or cc.default_jobs()),
               env=env, script=False)


def link(lifter, ps5dir, edition=""):
    from . import ps5link
    bdir = os.path.join(ps5dir, "title")
    dist = os.path.join(ps5dir, "dist")
    if os.path.isdir(dist):
        shutil.rmtree(dist)
    extra = [l.strip() for l in open(os.path.join(bdir, "link-extra.txt"), encoding="utf-8") if l.strip()]
    argv = ["--work", bdir, "--kit", kit_dir(), "--clang", clang_dir(), "--title", os.path.join(ps5dir, "title-src"),
            "--dist", dist, "--objects", os.path.join(bdir, "link-objects.txt"), "--"] + extra
    lifter.log.cmd(["ps5link"] + argv)
    rc = ps5link.main(argv)
    app = os.path.join(dist, TITLE_ID)
    if rc or not os.path.isfile(os.path.join(app, "eboot.bin")):
        raise RuntimeError("the PS5 title link did not make eboot.bin")
    return name_title(app, edition)


ENV_TEMPLATE = """# Heavenly Sword settings: NAME=value, one per line. Lines starting with # are ignored.
# HS_SHOW_FPS=1
"""

README = """Heavenly Sword for the PS5 (built on your PC from your own copy -- do not share this folder)

Needs ShadowMount+ 1.7beta8 or newer. Older versions do not show the game, because they only list titles whose
ID starts with PPSA, CUSA or FAKE (1.7beta7 also LAPY). If you stay on an older ShadowMount+, keep using the v0.1.x releases
(v0.1.14 is the last), which use the title ID PPSA99202. Other launchers have not been checked.

Copy this whole folder, %(id)s, to a USB drive (exFAT) as homebrew/%(id)s, plug the drive into a
jailbroken PS5 and start %(name)s from the home screen. Everything the game writes (saves, the
log hs-log-<n>.txt) stays inside this folder on the drive.

Best is to copy it with the drive plugged into your PC. Over the network (FTP), with ShadowMount+ running, copy everything
else first and the sce_sys folder last: ShadowMount+ shows the game as soon as it finds sce_sys, and gives up after two tries
while the program is not there yet. If the tile appears but does not start after a network copy, load ShadowMount+ again.

Leave at least 4 GB free on the drive besides this folder: at the first start the game installs about
2 GB of its own data there, as it does on the PS3, and keeps a cache.

COMING FROM v0.1.x (its folder is homebrew/PPSA99202)?
  1. Close the game.
  2. If that folder holds this same edition, rename it on the drive to %(id)s. Your saves and settings
     are inside it and come along.
  3. Copy this folder over it at once: ShadowMount+ looks every 15 seconds. It then adds the new tile. (No hurry
     when the drive is on your PC.) Over FTP this is the one case where sce_sys goes first, right after the rename,
     because the program is already there. Start the game when everything is copied.
  4. Delete the old tile (Options button, Delete). Do this last, after the rename.
  If it holds another edition, leave it as it is and copy this folder beside it.

YOUR SAVES come along by themselves. They are inside the old folder, so a rename keeps them; the builder does that rename
for you when it puts the game where the old folder is. If you copy this folder beside an old one instead, the game looks at
its first start for an older save of the same edition on your drives and copies the newest. It never moves, changes or deletes
the old one. By hand: copy gamedata/dev_hdd0/home/00000001/savedata/%(id)s-GAMEAUTOSAVE from the old folder to
the same place in this one. HS_SAVE_OVER=0 in hs-env.txt turns the copy at the first start off.
"""


def readme(edition):
    return README % {"id": title_id(edition), "name": TILES.get(edition, (NAME,))[0]}


def env_text(vd, repo=REPO):
    """The proven settings the PS5 version ships with (hs-env.txt), from the port's tree (an edition's mirror
    holds the base edition's file with its addresses translated)."""
    name = vd["ps5"].get("env")
    if not name:
        return ENV_TEMPLATE
    with open(os.path.join(repo, "builder", "data", name), encoding="utf-8") as f:
        return f.read()


def adopt_old(dest, edition):
    """A v0.1.x folder (PPSA99202) of the same edition in the same place becomes this title's folder: game files, saves and settings
    stay in it. Any other old folder is left alone. True when it was renamed."""
    from . import sfo
    old, new = os.path.join(dest, TITLE_ID), os.path.join(dest, title_id(edition))
    param = os.path.join(old, "games", "Heavenly Sword BCUS98132", "PS3_GAME", "PARAM.SFO")
    if edition not in TILES or os.path.exists(new) or not os.path.isfile(param):
        return False
    try:
        with open(param, "rb") as f:
            if sfo.parse(f.read()).get("TITLE_ID") != edition:
                return False
    except ValueError:
        return False
    os.rename(old, new)
    return True


SAVES = "gamedata/dev_hdd0/home/00000001/savedata"


def carry_save(dest, edition):
    """This edition's save from another title folder in the same place (v0.1.x kept all editions' saves in one folder), when the new
    folder has none and was never started: the newest, copied, never moved. The folder it came from, else None.
    On the PS5 the game does the same at its first start (ps5title/hs_save_over.h)."""
    if edition not in TILES:
        return None
    out = os.path.join(dest, title_id(edition))
    name = edition + "-GAMEAUTOSAVE"
    mine = os.path.join(out, *SAVES.split("/"), name)
    if os.path.exists(mine) or os.path.exists(os.path.join(out, "hs-launch-count")):
        return None
    found = []
    for t in [TITLE_ID] + [t for t in TILES if t != edition]:
        d = os.path.join(dest, t, *SAVES.split("/"), name)
        u = os.path.join(d, "USERDATA.DAT")
        if os.path.isfile(os.path.join(d, "PARAM.SFO")) and os.path.isfile(u) and os.path.getsize(u):
            found.append((os.path.getmtime(u), d, t))
    if not found:
        return None
    _when, src, folder = max(found)
    part = os.path.join(os.path.dirname(mine), "HS-COPY-" + edition)
    shutil.rmtree(part, ignore_errors=True)
    try:
        shutil.copytree(src, part)
        os.rename(part, mine)
    except OSError:
        shutil.rmtree(part, ignore_errors=True)
        raise
    return os.path.join(dest, folder)


def install(app, elf, src, files, dest, progress=None, env_text=None, edition="", say=lambda s: None):
    """<dest>/<title id>/: the title, the decrypted EBOOT (hs-eboot.elf) and the game files under
    games/Heavenly Sword BCUS98132/ (title_main.cpp's layout, the same for every edition). Returns the title folder.
    sce_sys is written last and its param.json is the very last file: ShadowMount+ takes a folder by that file, and one without its
    program yet fails, twice, after which the loader leaves the title alone until it is loaded again (seen on the PS5, 2026-12-29)."""
    from .install import install_game_files
    if adopt_old(dest, edition):
        say("the folder %s of v0.1.x is this title's now: %s, with its saves and settings" % (TITLE_ID, title_id(edition)))
    try:
        old = carry_save(dest, edition)
        if old:
            say("your save was copied from %s (it is still there too)" % old)
    except OSError as e:
        say("the save of an older folder could not be copied (%s): the README beside the folder says how to do it by hand" % e)
    out = os.path.join(dest, title_id(edition))
    for root, dirs, names in os.walk(app):
        rel = os.path.relpath(root, app)
        if rel == ".":
            dirs[:] = [d for d in dirs if d != "sce_sys"]
        os.makedirs(os.path.join(out, rel), exist_ok=True)
        for n in names:
            shutil.copy2(os.path.join(root, n), os.path.join(out, rel, n))
    shutil.copy2(elf, os.path.join(out, "hs-eboot.elf"))
    if src is not None:
        install_game_files(src, files, os.path.join(out, "games", "Heavenly Sword BCUS98132"), progress, sub="")
    if not os.path.isfile(os.path.join(out, "hs-env.txt")):
        with open(os.path.join(out, "hs-env.txt"), "w", newline="\n", encoding="utf-8") as f:
            f.write(env_text or ENV_TEMPLATE)
    from . import __version__
    with open(os.path.join(out, "hs-builder.txt"), "w", newline="\n", encoding="utf-8") as f:      # for bug reports: what made this folder
        f.write("Heavenly Sword Builder %s\n" % __version__)
    with open(os.path.join(dest, "README-PS5-%s.txt" % title_id(edition)), "w", newline="\r\n" if os.name == "nt" else "\n", encoding="utf-8") as f:
        f.write(readme(edition))
    tile, mine = os.path.join(app, "sce_sys"), os.path.join(out, "sce_sys")
    os.makedirs(mine, exist_ok=True)
    for n in sorted(os.listdir(tile)):
        if n != "param.json":
            shutil.copy2(os.path.join(tile, n), os.path.join(mine, n))
    pic1 = os.path.join(out, "games", "Heavenly Sword BCUS98132", "PS3_GAME", "PIC1.PNG")
    if os.path.isfile(pic1):                     # the home screen's icon and background, from the player's own disc
        from . import ps5art
        ps5art.make(pic1, mine)
    shutil.copy2(os.path.join(tile, "param.json"), os.path.join(mine, "param.json"))
    return out
