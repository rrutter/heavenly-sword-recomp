"""The PS5 build: the same lifted code, compiled with the PS5 payload SDK's clang and linked into a
jailbroken-PS5 title (eboot.bin), on Windows or Linux, without WSL or bash.

Steps (each a function the build command calls under its own resumable stamp):
  port   the port's two static archives (CMake + Ninja, the PS5 cross toolchain in builder/ps5)
  title  the title's own objects (the PS5 Vulkan Template + ps5title/ from this repo)
  link   hsbuild/ps5link.py: the title link and signing (eboot.bin), shaders, param.json, libc.prx
The output is a title folder, PPSA99202/, to copy to a drive's homebrew/ folder with the game inside.

Tools (in the builder's tools folder, or HSBUILD_PS5_KIT / HSBUILD_PS5_CLANG):
  llvm-*-ps5/      LLVM 20.1.2 (the gold PS5 builds' compiler version)
  ps5-kit/sdk      the PS5 payload SDK (John Toernblom, GPL-3.0 tools / headers and stubs)
  ps5-kit/pv       PS5_Vulkan's link parts (Mihawk, GPL-3.0-or-later)
  ps5-kit/radv     the RADV (Mesa) Vulkan driver for the PS5, built as one archive
  ps5-kit/title    the PS5 Vulkan Template (Mihawk, MIT)
  ps5-kit/glslang  glslang built for the PS5
  ps5-kit/builtins libclang_rt.builtins-x86_64.a; ps5-kit/bin: ps5-native-tool
"""
import glob, json, os, shutil

from .pipeline import REPO
from . import compile as cc

EXE = ".exe" if os.name == "nt" else ""
TITLE_ID = "PPSA99202"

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
    os.makedirs(bdir, exist_ok=True)
    lifter.run(_cmake(env), *port_args(lifter, vd, bdir), env=env, script=False)
    lifter.run(_cmake(env), "--build", bdir, "--", "-j", str(jobs or cc.default_jobs()), env=env, script=False)
    for a in ("libMyGameRecomp.a", "ps3recomp_sdk/libps3recomp_runtime.a"):
        if not os.path.isfile(os.path.join(bdir, a)):
            raise RuntimeError("the PS5 port build finished without " + a)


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


def link(lifter, ps5dir):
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
    return app


ENV_TEMPLATE = """# Heavenly Sword settings: NAME=value, one per line. Lines starting with # are ignored.
# HS_SHOW_FPS=1
"""

README = """Heavenly Sword for the PS5 (built on your PC from your own copy -- do not share this folder)

Copy this whole folder, %s, to a USB drive (exFAT) as homebrew/%s, plug the drive into a
jailbroken PS5 and start it from your homebrew launcher. Everything the game writes (saves, the
log hs-log-<n>.txt) stays inside this folder on the drive.

Leave at least 4 GB free on the drive besides this folder: at the first start the game installs about
2 GB of its own data there, as it does on the PS3, and keeps a cache.
""" % (TITLE_ID, TITLE_ID)


def env_text(vd, repo=REPO):
    """The proven settings the PS5 version ships with (hs-env.txt), from the port's tree (an edition's mirror
    holds the base edition's file with its addresses translated)."""
    name = vd["ps5"].get("env")
    if not name:
        return ENV_TEMPLATE
    with open(os.path.join(repo, "builder", "data", name), encoding="utf-8") as f:
        return f.read()


def install(app, elf, src, files, dest, progress=None, env_text=None):
    """<dest>/PPSA99202/: the title, the decrypted EBOOT (hs-eboot.elf) and the game files under
    games/Heavenly Sword BCUS98132/ (title_main.cpp's layout). Returns the title folder."""
    from .install import install_game_files
    out = os.path.join(dest, TITLE_ID)
    for root, _dirs, names in os.walk(app):
        rel = os.path.relpath(root, app)
        os.makedirs(os.path.join(out, rel), exist_ok=True)
        for n in names:
            shutil.copy2(os.path.join(root, n), os.path.join(out, rel, n))
    shutil.copy2(elf, os.path.join(out, "hs-eboot.elf"))
    if src is not None:
        install_game_files(src, files, os.path.join(out, "games", "Heavenly Sword BCUS98132"), progress, sub="")
    pic1 = os.path.join(out, "games", "Heavenly Sword BCUS98132", "PS3_GAME", "PIC1.PNG")
    if os.path.isfile(pic1):                     # the home screen's icon and background, from the player's own disc
        from . import ps5art
        ps5art.make(pic1, os.path.join(out, "sce_sys"))
    if not os.path.isfile(os.path.join(out, "hs-env.txt")):
        with open(os.path.join(out, "hs-env.txt"), "w", newline="\n", encoding="utf-8") as f:
            f.write(env_text or ENV_TEMPLATE)
    from . import __version__
    with open(os.path.join(out, "hs-builder.txt"), "w", newline="\n", encoding="utf-8") as f:      # for bug reports: what made this folder
        f.write("Heavenly Sword Builder %s\n" % __version__)
    with open(os.path.join(dest, "README-PS5.txt"), "w", newline="\r\n" if os.name == "nt" else "\n", encoding="utf-8") as f:
        f.write(README)
    return out
