"""Compile the lifted output with CMake + Ninja.

Toolchains:
  msvc       Visual Studio's clang-cl + Windows SDK (what the project has used so far; a developer
             setup, not redistributable)
  llvm-mingw the free, bundleable Windows toolchain the player builder ships (in progress)
  clang      Linux / WSL clang + system libraries

The march is the public baseline unless `march` is given (the project's own play build uses znver5).
"""
import glob, os, shutil, subprocess, time

from .pipeline import REPO


def _vswhere():
    p = os.path.join(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"),
                     "Microsoft Visual Studio", "Installer", "vswhere.exe")
    if os.path.isfile(p):
        r = subprocess.run([p, "-utf8", "-latest", "-products", "*", "-property", "installationPath"],
                           capture_output=True, text=True, encoding="utf-8", errors="replace")
        path = r.stdout.strip().splitlines()
        if path:
            return path[0]
    for c in glob.glob(r"C:\Program Files\Microsoft Visual Studio\*\*"):
        if os.path.isfile(os.path.join(c, "VC", "Auxiliary", "Build", "vcvars64.bat")):
            return c
    return None


def msvc_env():
    vs = _vswhere()
    if not vs:
        raise RuntimeError("Visual Studio with the C++ tools was not found")
    bat = os.path.join(vs, "VC", "Auxiliary", "Build", "vcvars64.bat")
    r = subprocess.run('cmd /s /c ""%s" -arch=x64 >nul && set"' % bat, capture_output=True, text=True, shell=False, encoding="oem", errors="replace")
    env = {}
    for ln in r.stdout.splitlines():
        if "=" in ln:
            k, v = ln.split("=", 1)
            env[k] = v
    extra = [os.path.join(vs, "VC", "Tools", "Llvm", "x64", "bin"),
             os.path.join(vs, "Common7", "IDE", "CommonExtensions", "Microsoft", "CMake", "Ninja"),
             os.path.join(vs, "Common7", "IDE", "CommonExtensions", "Microsoft", "CMake", "CMake", "bin")]
    key = next((k for k in env if k.upper() == "PATH"), "PATH")
    env[key] = ";".join(extra) + ";" + env.get(key, "")
    return env


def tools_dir():
    """The bundled tools: HSBUILD_TOOLS, else a tools folder next to the source folder (the builder zip)."""
    t = os.environ.get("HSBUILD_TOOLS") or os.path.join(os.path.dirname(REPO), "tools")
    return t if os.path.isdir(t) else None


def _tool(name):
    """A bundled tool folder (llvm-mingw-*, cmake-*, ninja, glslang-mingw, vulkan-headers) or None."""
    t = tools_dir()
    if not t:
        return None
    hits = sorted(glob.glob(os.path.join(t, name)))
    return hits[-1] if hits else None


def mingw_env():
    """PATH with llvm-mingw, CMake and Ninja: bundled ones first, then Visual Studio's CMake/Ninja, then PATH."""
    env = dict(os.environ)
    tc = _tool("llvm-mingw-*")
    if not tc:
        raise RuntimeError("llvm-mingw was not found (tools folder: %s)" % (tools_dir() or "none"))
    extra = [os.path.join(tc, "bin")]
    for name, sub in (("cmake-*", "bin"), ("ninja*", "")):
        d = _tool(name)
        if d:
            extra.append(os.path.join(d, sub) if sub else d)
    vs = _vswhere() if os.name == "nt" else None
    if vs:
        extra += [os.path.join(vs, "Common7", "IDE", "CommonExtensions", "Microsoft", "CMake", "CMake", "bin"),
                  os.path.join(vs, "Common7", "IDE", "CommonExtensions", "Microsoft", "CMake", "Ninja")]
    key = next((k for k in env if k.upper() == "PATH"), "PATH")
    env[key] = os.pathsep.join(extra) + os.pathsep + env.get(key, "")
    env.pop("VULKAN_SDK", None)     # its libraries are for the MSVC ABI
    return env


_SDL_DIRS = ["/usr/lib/x86_64-linux-gnu", "/usr/lib64", "/usr/lib", "/lib/x86_64-linux-gnu", "/usr/local/lib"]


def find_sdl2_runtime():
    """The system's SDL2 library (every desktop Linux and SteamOS has one); the build links against it."""
    for d in _SDL_DIRS:
        for n in ("libSDL2-2.0.so.0", "libSDL2.so"):
            p = os.path.join(d, n)
            if os.path.isfile(p):
                return p
    try:
        out = subprocess.run(["ldconfig", "-p"], capture_output=True, text=True, encoding="utf-8", errors="replace").stdout
        for ln in out.splitlines():
            if "libSDL2-2.0.so.0" in ln and "=>" in ln:
                return ln.split("=>")[1].strip()
    except OSError:
        pass
    return None


def sdl2_config(build_dir):
    """A small SDL2Config.cmake: the bundled SDL2 headers (tools/sdl2-headers) or the system's, and the system's
    SDL2 library -- so no SDL2 development package is needed. Returns the folder for SDL2_DIR."""
    inc = None                     # the folder holding SDL2/SDL.h (the sources say <SDL2/SDL.h>)
    t = _tool("sdl2-headers")
    if t and os.path.isfile(os.path.join(t, "include", "SDL2", "SDL.h")):
        inc = os.path.join(t, "include")
    elif os.path.isfile("/usr/include/SDL2/SDL.h"):
        inc = "/usr/include"
    lib = find_sdl2_runtime()
    if not inc or not lib:
        raise RuntimeError("SDL2 was not found (headers: %s, library: %s). Install your system's SDL2 "
                           "(it comes with Steam), e.g. apt install libsdl2-2.0-0" % (inc, lib))
    d = os.path.join(build_dir, "sdl2-cfg")
    os.makedirs(d, exist_ok=True)
    with open(os.path.join(d, "SDL2Config.cmake"), "w", newline="\n", encoding="utf-8") as f:
        f.write('set(SDL2_FOUND TRUE)\nset(SDL2_INCLUDE_DIRS "%s;%s/SDL2")\nset(SDL2_LIBRARIES "%s")\n' % (inc, inc, lib))
    return d


def with_native(lifter, vd):
    """Native main (scripts/native/ppu_native.py) goes into the PC program too if the lift made it. It needs the memory form of
    HS_STORES_REPORT and HS_LOADS_FRESH, so not with --old-memory. The program runs it only with HS_PN=1 in its settings."""
    c = vd.get("cmake", {})
    return c.get("HS_STORES_REPORT") == "ON" and c.get("HS_LOADS_FRESH") == "ON" and lifter.native_ok()


def configure_args(lifter, vd, build_dir, toolchain, march, jobs=None):
    native = with_native(lifter, vd)
    args = ["-S", os.path.join(lifter.repo, "port"), "-B", build_dir, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
            "-DPS3RECOMP_DIR=" + lifter.sdk.replace("\\", "/"),
            "-DRECOMP_DIR=" + (lifter.nat if native else lifter.rec).replace("\\", "/"),
            "-DHS_SPU_EXTRA_DIR=" + lifter.extra.replace("\\", "/"),
            "-DPORT_SPU_INPUTS=" + lifter.elf.replace("\\", "/"),
            "-DPORT_EXTENSIONS=" + os.path.join(lifter.repo, "port", "cmake", "hs_spu_extra.cmake").replace("\\", "/"),
            "-DPS3RECOMP_RSX_VULKAN=ON",
            "-DHS_PPU_MARCH=" + (march or ""), "-DHS_SPU_MARCH=" + (march or ""),
            "-DCMAKE_MAP_IMPORTED_CONFIG_RELEASE=RelWithDebInfo;Release",
            # the build runs a few of this repo's scripts: with the Python running the builder (the one-zip builder's
            # own), so a PC with no Python installed builds too
            "-DPython3_EXECUTABLE=" + lifter.py.replace("\\", "/")]
    for k, v in vd.get("cmake", {}).items():
        args.append("-D%s=%s" % (k, v))
    if native:
        args.append("-DHS_PN_LAB=OFF")               # no lab tools in a player's program
    if toolchain == "msvc":
        args += ["-DCMAKE_C_COMPILER=clang-cl", "-DCMAKE_CXX_COMPILER=clang-cl"]
        vk = os.environ.get("VULKAN_SDK")
        if vk:
            args += ["-DCMAKE_PREFIX_PATH=" + vk, "-Dglslang_DIR=" + os.path.join(vk, "Lib", "cmake", "glslang", "glslang")]
    elif toolchain == "llvm-mingw":
        args += ["-DCMAKE_C_COMPILER=x86_64-w64-mingw32-clang", "-DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-clang++"]
        gl = _tool("glslang-mingw")
        if gl:
            args.append("-DPS3RECOMP_GLSLANG_ROOT=" + gl.replace("\\", "/"))
        vh = _tool("vulkan-headers")
        vinc = os.path.join(vh, "include") if vh else (os.path.join(os.environ["VULKAN_SDK"], "Include")
                                                         if os.environ.get("VULKAN_SDK") else None)
        if vinc:
            args.append("-DPS3RECOMP_VULKAN_INCLUDE_DIR=" + vinc.replace("\\", "/"))
    elif toolchain == "clang":
        cc = os.environ.get("HSBUILD_CC")
        llvm = _tool("llvm-*-linux")
        if not cc and llvm:
            cc = os.path.join(llvm, "bin", "clang")
        cc = cc or shutil.which("clang") or "clang"
        head, base = os.path.split(cc)
        cxx = os.path.join(head, base.replace("clang", "clang++", 1))      # clang -> clang++, clang-20 -> clang++-20
        args += ["-DCMAKE_C_COMPILER=" + cc, "-DCMAKE_CXX_COMPILER=" + cxx,
                 "-DSDL2_DIR=" + sdl2_config(build_dir)]
        gl = _tool("glslang-linux")
        if gl:
            args.append("-DPS3RECOMP_GLSLANG_ROOT=" + gl)
        vh = _tool("vulkan-headers")
        if vh:
            args.append("-DPS3RECOMP_VULKAN_INCLUDE_DIR=" + os.path.join(vh, "include"))
    return args


def free_memory_gb():
    """Memory available now, in GB (None if unknown)."""
    try:
        if os.name == "nt":
            import ctypes

            class MS(ctypes.Structure):
                _fields_ = [("len", ctypes.c_ulong), ("load", ctypes.c_ulong), ("total", ctypes.c_ulonglong),
                            ("avail", ctypes.c_ulonglong), ("tpage", ctypes.c_ulonglong), ("apage", ctypes.c_ulonglong),
                            ("tvirt", ctypes.c_ulonglong), ("avirt", ctypes.c_ulonglong), ("ext", ctypes.c_ulonglong)]
            m = MS(); m.len = ctypes.sizeof(MS)
            ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(m))
            return m.avail / 2 ** 30
        with open("/proc/meminfo", encoding="utf-8") as f:
            for ln in f:
                if ln.startswith("MemAvailable:"):
                    return int(ln.split()[1]) / 2 ** 20
    except Exception:
        pass
    return None


def default_jobs():
    """Parallel compiles from free memory, not core count: one of the big translated files can take
    a few GB, so an 8 GB PC builds slowly instead of running out of memory."""
    cpus = os.cpu_count() or 2
    mem = free_memory_gb()
    if mem is None:
        return max(1, cpus // 2)
    return max(1, min(cpus, int(mem // 3)))


def linux_env():
    """PATH with the bundled CMake and Ninja first (tools folder), then the system's."""
    env = dict(os.environ)
    extra = []
    for name, sub in (("cmake-*", "bin"), ("ninja*", "")):
        d = _tool(name)
        if d:
            extra.append(os.path.join(d, sub) if sub else d)
    env["PATH"] = os.pathsep.join(extra + [env.get("PATH", "")])
    return env


def _is_link(p):
    return os.path.islink(p) or getattr(os.path, "isjunction", lambda q: False)(p)


def fresh_dir(build_dir, source):
    """The compile folder, emptied if another builder version, or a builder in another folder, made it. CMake stops when the source folder has
    moved. And Ninja goes by dates: a file unzipped from a newer builder can be older than the player's last build, and the old code would stay.
    The same builder in the same place keeps the folder, so an interrupted build goes on where it stopped.

    It is moved aside in one step before anything is deleted: a file in use stops the move, and no half-deleted folder is ever built on.
    Only build_dir and that one name beside it go. Links inside are removed as links (shutil.rmtree), never followed."""
    from . import __version__
    build_dir = os.path.abspath(build_dir)
    head, base = os.path.split(build_dir)
    aside = os.path.join(head, "_" + base[1:])                         # as long as the first name: no path grows past Windows' limit
    mark = os.path.join(build_dir, "made-by.txt")
    want = "\n".join([__version__, os.path.normcase(os.path.abspath(source)), os.path.normcase(build_dir)]).encode("utf-8", "surrogateescape")
    for p in (build_dir, aside):
        if _is_link(p):
            raise RuntimeError("%s is a link to another folder. Remove the link, then start the build again." % p)
    have = None
    if os.path.isfile(mark):
        with open(mark, "rb") as f:
            have = f.read()
    for tries in range(5):                                             # a virus scanner lets go after a moment
        try:
            if os.path.isdir(aside):
                shutil.rmtree(aside)
            if have != want and os.path.isdir(build_dir):
                os.rename(build_dir, aside)
                shutil.rmtree(aside)
            break
        except OSError as e:
            if tries == 4:
                raise RuntimeError("The last version's compile folder could not be removed: %s (%s). Close the programs that use it, or "
                                   "delete it yourself, then start the build again. Your saves and settings are not in it."
                                   % (aside if os.path.isdir(aside) else build_dir, e.strerror or e))
            time.sleep(1)
    if not os.path.isdir(build_dir):
        os.makedirs(build_dir)
        with open(mark, "wb") as f:
            f.write(want)


def build(lifter, vd, build_dir, toolchain="msvc", march="", jobs=None, src=None, log=None):
    env = dict(os.environ)
    if toolchain == "msvc":
        env = msvc_env()
    elif toolchain == "llvm-mingw":
        env = mingw_env()
    elif toolchain == "clang":
        env = linux_env()
    cmake = shutil.which("cmake", path=next(v for k, v in env.items() if k.upper() == "PATH")) or "cmake"
    fresh_dir(build_dir, os.path.join(lifter.sdk, ".."))
    args = configure_args(lifter, vd, build_dir, toolchain, march)
    if src is not None:                              # the program's name and icon, from the player's own disc
        from . import __version__, appicon
        res = appicon.make(src, os.path.join(build_dir, "appicon"), toolchain, env, __version__, log)
        args.append("-DHS_APP_RES=" + (res.replace("\\", "/") if res and toolchain != "clang" else ""))
    lifter.run(cmake, *args, env=env, script=False)
    b = [cmake, "--build", build_dir, "--", "-j", str(jobs or default_jobs())]
    lifter.run(*b, env=env, script=False)
    exe = os.path.join(build_dir, "MyGameRecomp.exe" if os.name == "nt" else "MyGameRecomp")
    if not os.path.isfile(exe):
        raise RuntimeError("the build finished without " + exe)
    return exe
