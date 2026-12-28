"""Command line of the builder (the window app drives the same functions).

    python -m hsbuild gui                                        the window (a page on 127.0.0.1)
    python -m hsbuild scan  <disc folder | .iso>                 is this a copy we support?
    python -m hsbuild verify <disc folder | .iso>                + every file's hash (minutes)
    python -m hsbuild build <disc folder | .iso> --work DIR --install DIR [--elf EBOOT.elf]
                     [--target pc|ps5] [--toolchain msvc|llvm-mingw|clang] [--march CPU] [--jobs N]
                     [--no-install-files]
"""
import argparse, hashlib, json, os, sys, time

from . import scan as scanmod
from .decrypt import make_elf, open_encrypted_iso
from .pipeline import Lifter, make_mirror, map_name, native_data, source_tree, version_data
from .source import open_source
from .steps import Log, Steps, fingerprint


def progress(label):
    last = [0.0]

    def cb(done, total, path=""):
        now = time.time()
        if now - last[0] > 2 or done >= total:
            last[0] = now
            print("  %s %5.1f%%  %s" % (label, 100.0 * done / max(total, 1), path[-60:]), flush=True)
    return cb


def cmd_scan(a, verify=False):
    v = scanmod.scan(a.source)
    print(v)
    print(json.dumps(v.as_dict(), indent=1))
    if verify and v.ok and v.info.get("copy"):
        src = open_encrypted_iso(a.source) if v.info.get("kind") == "iso-encrypted" else open_source(a.source)
        bad, missing = scanmod.verify_files(src, v.info["copy"], progress("checking"))
        print("files: %d damaged, %d missing" % (len(bad), len(missing)))
        for p in (bad + missing)[:20]:
            print("  ", p)
        return 0 if not bad and not missing else 1
    return 0 if v.ok else 1


def cmd_build(a):
    if a.toolchain == "auto":
        from .gui import default_toolchain
        a.toolchain = default_toolchain()
    work = os.path.abspath(a.work)
    log = Log(os.path.join(work, "build.log"))
    from . import __version__
    log.info("Heavenly Sword Builder %s, target %s" % (__version__, a.target))
    if a.target != "ps5":                # before any work; a PS5 program can be built on an older PC
        from . import cpu
        if cpu.has_fma3() is False:
            log.info("STOP: this processor lacks FMA3, so the game cannot run on this PC. " + cpu.NEEDS)
            return 1
    steps = Steps(work, log)
    v = scanmod.scan(a.source)
    log.info(str(v))
    if not v.ok:
        return 1
    encrypted = v.code == "encrypted" or v.info.get("kind") == "iso-encrypted"
    src = open_encrypted_iso(a.source) if encrypted else open_source(a.source)
    # an encrypted image: the quick scan cannot fingerprint the EBOOT; the decrypt step checks the ELF's hash
    kc = scanmod.known()
    copy = next(c for c in kc["copies"] if c["id"] == v.info["copy"]) if v.info.get("copy") else \
        next(c for c in kc["copies"] if c["status"] == "supported" and c["title_id"] == v.info.get("title_id"))
    vd = version_data(copy["version_data"])
    elf = os.path.join(work, "EBOOT.elf")
    steps.run("decrypt", fingerprint(copy["id"], a.elf), lambda: make_elf(src, elf, copy["eboot_elf"]["sha256"], a.elf))

    lifter = Lifter(elf, work, log=log, repo=source_tree(vd, work))
    from .pipeline import REPO, DATA
    import subprocess
    from . import __version__

    def git_rev(d):          # no git on a player's PC: the builder's own version stands in
        try:
            return subprocess.run(["git", "-C", d, "rev-parse", "HEAD"], capture_output=True, text=True, encoding="utf-8").stdout.strip()
        except OSError:
            return ""
    rev = git_rev(REPO) or __version__
    srev = git_rev(lifter.sdk) or __version__
    if vd.get("base_version"):           # another edition: the port's tree with its addresses, in <work>/src
        with open(os.path.join(DATA, map_name(vd, copy["version_data"])), "rb") as f:
            map_fp = hashlib.sha256(f.read()).hexdigest()
        rev = fingerprint(rev, map_fp)   # every later step follows the mirror
        steps.run("mirror", fingerprint(map_fp, rev, srev), lambda: make_mirror(lifter, vd, copy["version_data"]))
    # native main is for the PS5 (the PC programs run the lifted code as before): its lift holds the plain one too, so a PC build after it uses that
    nd = native_data(copy["version_data"])
    edition = copy["id"]
    fp_plain, fp_nat = fingerprint(vd["ppu"], rev, srev), fingerprint(vd["ppu"], rev, srev, nd)
    if a.target == "ps5" and nd:
        steps.run("lift_ppu", fp_nat, lambda: lifter.ppu(vd, nd, edition))
        if not lifter.native_ok():
            steps.clear("lift_ppu")          # left out: a later build tries again
    elif not steps.done("lift_ppu", fp_nat):
        steps.run("lift_ppu", fp_plain, lambda: lifter.ppu(vd, None, edition))
    else:
        log.info("lift_ppu: already done")
    steps.run("lift_spu", fingerprint(vd["spu"], rev, srev), lambda: lifter.spu(vd))

    if a.target == "ps5":
        return build_ps5(a, work, log, steps, vd, copy, src, elf, lifter, rev, srev)

    from .compile import build
    bdir = os.path.join(work, "build-" + a.toolchain)
    result = {}
    steps.run("compile", fingerprint(vd.get("cmake"), a.toolchain, a.march, rev, srev),
              lambda: result.update(exe=build(lifter, vd, bdir, a.toolchain, a.march, a.jobs, src, log)))
    exe = result.get("exe") or os.path.join(bdir, "MyGameRecomp.exe" if os.name == "nt" else "MyGameRecomp")

    if a.install:
        from .install import install_build, install_game_files
        dest = os.path.abspath(a.install)
        if not a.no_install_files:
            files = src.files()
            steps.run("install_files", fingerprint(copy["id"], dest, len(files)),
                      lambda: install_game_files(src, files, dest, progress("installing")))
        target = install_build(exe, elf, dest, os.path.join(bdir, "appicon", "app.bmp"))
        log.info("installed: %s" % target)
    log.info("BUILD-DONE")
    return 0


def build_ps5(a, work, log, steps, vd, copy, src, elf, lifter, rev, srev):
    from . import ps5
    missing = ps5.available()
    if missing:
        log.info("PS5: " + missing)
        return 1
    ps5dir = os.path.join(work, "ps5")
    kit = ps5.kit_dir()
    kfp = [os.path.getsize(os.path.join(kit, f)) for f in ("radv/lib/libvulkan_radeon.ps5.a", "glslang/lib/libglslang.a",
                                                          "bin/ps5-native-tool" + ps5.EXE)]
    port_fp = fingerprint(vd["ps5"], rev, srev, kfp, ps5.PLATFORM, lifter.native_ok(), native_data(copy["version_data"]))
    steps.run("ps5_port", port_fp, lambda: ps5.build_port(lifter, vd, ps5dir, a.jobs))
    steps.run("ps5_title", fingerprint(port_fp, "title"), lambda: ps5.build_title(lifter, vd, ps5dir, a.jobs))
    result = {}
    steps.run("ps5_link", fingerprint(port_fp, "link"), lambda: result.update(app=ps5.link(lifter, ps5dir)))
    app = result.get("app") or os.path.join(ps5dir, "dist", ps5.TITLE_ID)
    if a.install:
        dest = os.path.abspath(a.install)
        files = [] if a.no_install_files else src.files()
        out = os.path.join(dest, ps5.TITLE_ID)
        steps.run("ps5_install", fingerprint(copy["id"], dest, len(files), port_fp, time.time()),
                  lambda: ps5.install(app, elf, None if a.no_install_files else src, files, dest, progress("installing"),
                                      ps5.env_text(vd, lifter.repo)))
        log.info("installed: %s" % out)
    log.info("BUILD-DONE")
    return 0


def main():
    # A name the PC's code page cannot write (a Japanese folder on a Western Windows) must not stop the builder, and its
    # window reads UTF-8. Only what the builder writes: what it reads from other programs keeps the PC's code page.
    for f in (sys.stdout, sys.stderr):
        if f is not None and hasattr(f, "reconfigure"):
            f.reconfigure(errors="backslashreplace", **({} if f.isatty() else {"encoding": "utf-8"}))
    if len(sys.argv) > 1 and sys.argv[1] == "gui":
        from .gui import main as gui_main
        return gui_main(sys.argv[2:])
    ap = argparse.ArgumentParser(prog="hsbuild")
    sp = ap.add_subparsers(dest="cmd", required=True)
    for name in ("scan", "verify"):
        p = sp.add_parser(name)
        p.add_argument("source")
    p = sp.add_parser("build")
    p.add_argument("source")
    p.add_argument("--work", required=True)
    p.add_argument("--install")
    p.add_argument("--elf", help="an EBOOT.elf you decrypted yourself (when the decryption module is absent)")
    p.add_argument("--toolchain", default="auto", choices=["auto", "msvc", "llvm-mingw", "clang"],
                   help="auto: the bundled llvm-mingw when there is a tools folder, else Visual Studio (Linux: clang)")
    p.add_argument("--target", default="pc", choices=["pc", "ps5"],
                   help="pc: this computer (Windows or Linux); ps5: a jailbroken PS5 title folder")
    p.add_argument("--march", default="")
    p.add_argument("--jobs", type=int)
    p.add_argument("--no-install-files", action="store_true")
    a = ap.parse_args()
    if a.cmd == "scan":
        return cmd_scan(a)
    if a.cmd == "verify":
        return cmd_scan(a, verify=True)
    return cmd_build(a)


if __name__ == "__main__":
    sys.exit(main())
