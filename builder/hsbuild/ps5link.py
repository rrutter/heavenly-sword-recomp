"""The PS5 title link on any host (Windows included): a Python port of the PS5 Vulkan Template's
ps5/tools/link-title.sh and PS5_Vulkan's tools/radv-link.sh (Mihawk, MIT / GPL-3.0-or-later), same
steps, same flags, same order. Its output on the gold title's inputs is checked byte for byte
against the Linux scripts' (eboot.elf and eboot.bin).

    python -I -m hsbuild.ps5link --work <title build dir> --kit <kit> --clang <llvm bin dir>
        --title <title source dir> --dist <dist dir> --objects <file: one object per line>
        [-- <extra link inputs, as hs.cmake's PS5_TITLE_LINK_INPUTS>]

<kit>: sdk/ (the payload SDK), radv/ (the RADV release: lib/libvulkan_radeon.ps5.a, PROVENANCE.txt),
pv/ (PS5_Vulkan parts: tooling/native, tooling/psbc, runtime/libc.prx(.sha256),
vendor/ps5/sdk/stubs), builtins/libclang_rt.builtins-x86_64.a, bin/ps5-native-tool[.exe].
"""
import argparse, hashlib, json, os, re, shutil, subprocess, sys

EXE = ".exe" if os.name == "nt" else ""

WRAP_MEM = ["malloc", "calloc", "realloc", "free", "posix_memalign", "aligned_alloc", "memalign",
            "malloc_usable_size", "reallocf", "reallocarray", "getline", "getdelim"]
DEFSYM_1 = """qsort_r mkstemps openlog popen pclose open_memstream __xuname __assert
    __memset_chk regcomp regexec regfree regerror localtime_r newlocale freelocale
    strtod_l strtof_l dladdr utimensat localeconv_l strtoll_l strtoull_l strtold_l
    snprintf_l sscanf_l asprintf_l strcoll_l strxfrm_l strftime_l wcscoll_l wcsxfrm_l
    btowc_l wctob_l iswctype_l mbrlen_l mbrtowc_l mbsrtowcs_l mbsnrtowcs_l wcrtomb_l
    wcsnrtombs_l mbtowc_l ___mb_cur_max_l ___runetype_l ___tolower_l ___toupper_l
    __runes_for_locale catopen catgets catclose backtrace backtrace_symbols_fd
    __cxa_thread_atexit_impl""".split()
DEFSYM_2 = """arc4random arc4random_buf arc4random_uniform gmtime_r statvfs fstatvfs
    futimens clock_nanosleep getaddrinfo freeaddrinfo if_nameindex if_freenameindex
    opendir fdopendir readdir rewinddir dirfd closedir nl_langinfo nl_langinfo_l getpwuid_r
    posix_fallocate access
    openat unlinkat fchmodat fstatat mkdirat renameat memfd_create""".split()
DEFSYM_OPT = ["strcasestr", "mkstemp", "readlink", "link", "symlink"]


def run(cmd, **kw):
    r = subprocess.run(cmd, **kw)
    if r.returncode:
        raise SystemExit("failed (%d): %s" % (r.returncode, " ".join(map(str, cmd))[:400]))
    return r


def nm(clang, args):
    return subprocess.run([os.path.join(clang, "llvm-nm" + EXE)] + args, capture_output=True, text=True, encoding="utf-8").stdout


def ps5_cc(clang, sdk, args):
    """PS5_Vulkan's tooling/prospero-clang18 (the title's own objects)."""
    env = dict(os.environ)
    run([os.path.join(clang, "clang" + EXE), "-target", "x86_64-sie-ps5", "-fvisibility-nodllstorageclass=default",
         "-isysroot", sdk, "-isystem", sdk + "/target/include/c++/v1", "-isystem", sdk + "/target/include",
         "-fno-stack-protector", "-fno-plt", "-femulated-tls", "-fdenormal-fp-math=ieee"] + args, env=env)


def lld(clang, args, sdk):
    """The payload SDK's prospero-lld wrapper, flag for flag."""
    pie = [] if any(x in args for x in ("--shared", "-r", "--static")) else ["-pie"]
    script = [] if any(x in args for x in ("--script", "-T")) else ["-T" + sdk + "/ldscripts/elf_x86_64.x"]
    run([os.path.join(clang, "ld.lld" + EXE), "-m", "elf_x86_64"] + pie + script +
        ["--eh-frame-hdr", "-z", "max-page-size=0x4000", "-mllvm", "-emulated-tls"] + args + ["--hash-style=gnu"])


def radv_link_recipe(kit, clang, sdk, archive, work):
    lib = sdk + "/target/lib"
    builtins = os.path.join(kit, "builtins", "libclang_rt.builtins-x86_64.a")
    platform = lib + "/libps5platform.a"
    script = ["-T", kit + "/pv/tooling/psbc/ps5-pie-unwind.ld", "-L", kit + "/pv/tooling/native"]
    inputs = ["-L", lib, "--whole-archive", archive, "--no-whole-archive",
              "--start-group", lib + "/libc++.a", lib + "/libc++abi.a", lib + "/libunwind.a", builtins, platform,
              "--end-group"]
    flags = ["--wrap=pthread_create", "--wrap=pthread_join", "--wrap=pthread_detach", "--wrap=fclose", "--wrap=fflush"]
    flags += ["--wrap=" + n for n in WRAP_MEM]
    flags += ["--defsym=%s=ps5_%s" % (n, n) for n in DEFSYM_1]
    psyms = nm(clang, ["--defined-only", platform])
    if re.search(r" T ps5_localeconv$", psyms, re.M):
        flags.append("--defsym=localeconv=ps5_localeconv")
    flags += ["--defsym=%s=ps5_%s" % (n, n) for n in DEFSYM_2]
    for n in DEFSYM_OPT:
        if re.search(r" T ps5_%s$" % re.escape(n), psyms, re.M):
            flags.append("--defsym=%s=ps5_%s" % (n, n))
    m = os.path.join(work, "radv-platform-local.map")
    with open(m, "w", newline="\n", encoding="utf-8") as f:
        f.write("{\n    local:\n")
        for fl in flags:
            if fl.startswith("--defsym="):
                f.write("        %s;\n" % fl[len("--defsym="):].split("=", 1)[0])
        f.write("};\n")
    flags += ["--version-script", m]
    for p in (archive, platform, lib + "/libc++.a", lib + "/libc++abi.a", lib + "/libunwind.a", builtins):
        if not os.path.isfile(p):
            raise SystemExit("missing " + p)
    return script, inputs, flags, psyms


def main(argv=None):
    ap = argparse.ArgumentParser()
    for k in ("work", "kit", "clang", "title", "dist", "objects"):
        ap.add_argument("--" + k, required=True)
    ap.add_argument("extra", nargs="*")
    a = ap.parse_args(argv)
    kit, clang, work = os.path.abspath(a.kit), a.clang, os.path.abspath(a.work)
    sdk = kit + "/sdk"
    archive = kit + "/radv/lib/libvulkan_radeon.ps5.a"
    tool = os.path.join(kit, "bin", "ps5-native-tool" + EXE)
    native = kit + "/pv/tooling/native"
    param = os.path.join(a.title, "ps5", "sce_sys", "param.json")
    objects = [l.strip() for l in open(a.objects, encoding="utf-8") if l.strip()]
    for p in (archive, tool, param, kit + "/pv/runtime/libc.prx"):
        if not os.path.exists(p):
            raise SystemExit("missing: " + p)
    for d in ("link/obj", "link/stubs"):
        os.makedirs(os.path.join(work, d), exist_ok=True)
    obj, stubs = os.path.join(work, "link", "obj"), os.path.join(work, "link", "stubs")

    ps5_cc(clang, sdk, ["-std=c++20", "-O2", "-fno-exceptions", "-fno-rtti", "-c", native + "/app_crt.cpp",
                        "-o", obj + "/app_crt.o"])
    for library, source in (("libSceAgc", "vendor/ps5/sdk/stubs/agc_canary_link_stub.c"),
                            ("libSceAgcDriver", "vendor/ps5/sdk/stubs/agc_driver_canary_link_stub.c")):
        ps5_cc(clang, sdk, ["-std=c11", "-O2", "-fPIC", "-c", kit + "/pv/" + source, "-o", "%s/%s_stub.o" % (obj, library)])
        lld(clang, ["--shared", "-soname", library + ".prx", "-o", "%s/%s.so" % (stubs, library), "%s/%s_stub.o" % (obj, library)], sdk)

    script, inputs, flags, psyms = radv_link_recipe(kit, clang, sdk, archive, work)
    has_lc = bool(re.search(r" T ps5_localeconv$", psyms, re.M))
    if has_lc and "--defsym=localeconv=ps5_localeconv" not in flags:
        lm = os.path.join(work, "link", "localeconv-local.map")
        open(lm, "w", newline="\n", encoding="utf-8").write("{\n    local:\n        localeconv;\n};\n")
        flags += ["--defsym=localeconv=ps5_localeconv", "--version-script", lm]

    sos = sorted(os.path.join(sdk, "target", "lib", f) for f in os.listdir(sdk + "/target/lib") if f.endswith(".so"))
    pie = os.path.join(work, "link", "llvm-pie.elf")
    lld(clang, ["--Map=" + os.path.join(work, "eboot.map")] + script + ["--eh-frame-hdr"] + flags +
        ["--version-script", native + "/app-symbols.map", "--exclude-libs=ALL", "-e", "_start", "-o", pie,
         obj + "/app_crt.o"] + objects + a.extra +
        [stubs + "/libSceAgc.so", stubs + "/libSceAgcDriver.so"] + inputs + ["--as-needed"] + sos, sdk)

    if has_lc and re.search(r" U localeconv$", nm(clang, [pie]), re.M):
        raise SystemExit("localeconv is not bound to the platform layer's ps5_localeconv")
    undef = set()
    for ln in nm(clang, ["-D", "--undefined-only", pie]).splitlines():
        p = ln.split()
        if len(p) >= 2 and p[0] == "U":
            undef.add(p[1].split("@", 1)[0])
    have = set()
    for so in sos + [stubs + "/libSceAgc.so", stubs + "/libSceAgcDriver.so"]:
        if os.path.basename(so) in ("libkernel_sys.so", "libScePosixForWebKit.so"):
            continue
        for ln in nm(clang, ["-D", "--defined-only", so]).splitlines():
            if ln.split():
                have.add(ln.split()[-1])
    null = sorted(undef - have)
    if null:
        raise SystemExit("imports no module exports (null at run time): " + " ".join(null))

    new = os.path.join(work, "eboot.elf.new")
    run([tool, "link", "--in", pie, "--out", new, "--stub-dir", sdk + "/target/lib", "--stub", stubs + "/libSceAgc.so",
         "--stub", stubs + "/libSceAgcDriver.so", "--module-sdk", "0x02000009", "--companion-sdk", "0x08050001",
         "--file-name", "eboot.elf"])
    title_id = json.load(open(param, encoding="utf-8"))["titleId"]
    app = os.path.join(a.dist, title_id)
    for d in ("sce_sys", "sce_module"):
        os.makedirs(os.path.join(app, d), exist_ok=True)
    run([tool, "self", "--sign", "--in", new, "--out", os.path.join(app, "eboot.bin"), "--magic", "0x1D3D154F"])
    run([tool, "self", "--inspect", "--file", os.path.join(app, "eboot.bin")], stdout=subprocess.DEVNULL)
    shutil.copy(param, os.path.join(app, "sce_sys", "param.json"))
    for asset in ("icon0.png", "pic0.dds", "pic1.dds", "snd0.at9"):
        s = os.path.join(a.title, "ps5", "sce_sys", asset)
        if os.path.isfile(s):
            shutil.copy(s, os.path.join(app, "sce_sys", asset))
    prx = kit + "/pv/runtime/libc.prx"
    want = open(prx + ".sha256", encoding="utf-8").read().split()[0]
    if hashlib.sha256(open(prx, "rb").read()).hexdigest() != want:
        raise SystemExit("libc.prx does not match libc.prx.sha256")
    shutil.copy(prx, os.path.join(app, "sce_module", "libc.prx"))
    samples = [s for s in open(os.path.join(work, "samples.txt"), encoding="utf-8").read().strip().split(";") if s]
    shd = os.path.join(app, "shaders", "glsl")
    shutil.rmtree(shd, ignore_errors=True)
    os.makedirs(shd)
    for d in ["base"] + samples:
        src = os.path.join(a.title, "shaders", "glsl", d)
        spv = [f for f in os.listdir(src) if f.endswith(".spv")] if os.path.isdir(src) else []
        if spv:
            os.makedirs(os.path.join(shd, d), exist_ok=True)
            for f in spv:
                shutil.copy(os.path.join(src, f), os.path.join(shd, d, f))
    os.replace(new, os.path.join(work, "eboot.elf"))
    print("==> %s: %s (eboot.bin %d bytes; %d samples)" % (title_id, app, os.path.getsize(os.path.join(app, "eboot.bin")),
                                                          len(samples)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
