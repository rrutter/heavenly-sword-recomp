"""Lift: the decrypted EBOOT -> the generated C/C++ the build compiles, with the project's own scripts.

Same steps, same order as scripts/lift.sh, scripts/lift_jobmods.sh, scripts/promote_hot_jobs.sh and
the *_native_gen.sh tree generators, driven from the version file (builder/data/<copy>.json) instead
of addresses typed into shell scripts. Output goes to <work>/recompiled and <work>/spu_extra; the
repo's own port/recompiled and port/spu_extra are never touched.

Another edition of the game (a version file with "base_version", e.g. Europe BCES00078) is built
from <work>/src: port/, scripts/, ps5title/ and the base edition's builder data with every game
address turned into that edition's (scripts/version_port.py mirror, with its address map
<version>.map.json). The SDK is always the repo's own.
"""
import glob, hashlib, json, os, re, shutil, subprocess, sys, time

from .steps import Log

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
_NINJA = re.compile(r"^\[(\d+)/(\d+)\] ")
DATA = os.path.join(REPO, "builder", "data")


def version_data(name):
    with open(os.path.join(DATA, name), encoding="utf-8") as f:
        return json.load(f)


def source_tree(vd, work):
    """Where the lift and the build take the port from: the repo itself for the base version,
    <work>/src (made by make_mirror) for another edition."""
    return os.path.join(os.path.abspath(work), "src") if vd.get("base_version") else REPO


def map_name(vd, name):
    """The address map of an edition's version file <name>: "map" in it, else <name minus .json>.map.json."""
    return vd.get("map") or name[:-len(".json")] + ".map.json"


def make_mirror(lifter, vd, name):
    """<work>/src for another edition: the repo's port/scripts/ps5title/builder translated with the
    edition's address map (0 unresolved addresses, or the step fails), the SDK tools beside them."""
    out = lifter.repo
    if os.path.isdir(out):
        shutil.rmtree(out)
    os.makedirs(out)
    lifter.run(os.path.join(REPO, "scripts", "version_port.py"), "mirror", os.path.join(DATA, map_name(vd, name)),
               out, "--report", os.path.join(lifter.work, "mirror_report.txt"), cwd=REPO)


def native_data(name):
    """The edition's lists for native main, builder/data/<version file minus .json>-native.json, or None: which functions get a native
    version (set, count), the call places and the functions our own code reads a result of (direct, outside), how many of the later
    wait's functions are among them (late), and the hash of every file the generator must write. Addresses, counts and hashes only."""
    p = os.path.join(DATA, name[:-len(".json")] + "-native.json")
    if not os.path.isfile(p):
        return None
    with open(p, encoding="utf-8") as f:
        return json.load(f)


def text_hash(path):
    """SHA-256 of a generated file with its line ends as LF: the same on Windows and Linux."""
    with open(path, "rb") as f:
        return hashlib.sha256(f.read().replace(b"\r\n", b"\n")).hexdigest()


NOTE = "hs_native_note.cpp"       # beside the lifted code: the log's line about native main (port/ext/hs_native_note.h)


class Lifter:
    def __init__(self, elf, work, sdk=None, log=None, python=None, repo=None):
        self.elf = os.path.abspath(elf)
        self.work = os.path.abspath(work)
        self.repo = repo or REPO              # the port's tree: REPO, or an edition's mirror (source_tree)
        self.sdk = sdk or os.path.join(REPO, "ps3recomp")
        self.py = python or sys.executable
        self.log = log or Log(None)
        self.rec = os.path.join(self.work, "recompiled")
        self.nat = os.path.join(self.work, "recompiled_native")      # the same with native main (PS5)
        self.ana = os.path.join(self.work, "analysis")
        self.extra = os.path.join(self.work, "spu_extra")

    def run(self, *args, env=None, script=True, cwd=None):
        # -X utf8: the lifter writes its comments in the PC's own code page otherwise, and native main's hash list would fit on some PCs only
        cmd = [self.py, "-I", "-X", "utf8"] + [str(a) for a in args] if script else [str(a) for a in args]
        if env is not None and not script:
            e = dict(env)                             # a whole environment (a toolchain's)
        else:
            e = dict(os.environ)
            e.update(env or {})
        e["PYTHONUTF8"] = "1"                         # for a script's own children; one started with -I does not read it, so every start says -X utf8 too
        self.log.cmd(cmd)
        # streamed line by line: the log grows while a long step runs, and a build tool's
        # "[n/m]" lines become progress for the window
        p = subprocess.Popen(cmd, cwd=cwd or self.repo, env=e, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        lines, last = [], 0.0
        for raw in p.stdout:
            ln = raw.decode("utf-8", "replace").rstrip("\r\n")
            lines.append(ln)
            self.log.out(ln)
            m = _NINJA.match(ln)
            if m and time.time() - last > 2:
                last = time.time()
                print("  compiling %5.1f%%" % (100.0 * int(m.group(1)) / max(int(m.group(2)), 1)), flush=True)
        rc = p.wait()
        out = "\n".join(lines)
        if rc:
            raise RuntimeError("step failed (%d): %s\n%s" % (rc, " ".join(cmd[1:4]), out[-3000:]))
        return out

    def tool(self, name):
        return os.path.join(self.sdk, "tools", name)

    def script(self, name):
        return os.path.join(self.repo, "scripts", name)

    # ---------------------------------------------------------------- PPU
    def ppu(self, vd, native=None, edition=""):
        """native: the edition's lists (native_data): the PS5 program's main in native code, in <work>/recompiled_native. None: only the
        lifted code (Windows, Linux)."""
        if os.path.isdir(self.nat):
            shutil.rmtree(self.nat)
        for d in (self.rec, self.ana):
            if os.path.isdir(d):
                shutil.rmtree(d)
            os.makedirs(d)
        self.run(self.tool("ppu_loader.py"), self.elf, "-o", self.ana + os.sep)
        fj = os.path.join(self.ana, "EBOOT.functions.json")
        self.run(self.script("add_functions.py"), fj)
        self.run(self.tool("ppu_lifter.py"), self.elf, "--functions", fj,
                 "--hle-stubs", os.path.join(self.ana, "EBOOT.imports.json"), "-o", self.rec + os.sep)
        self.run(self.tool("gen_hle_nids.py"), "--all", "--out", os.path.join(self.rec, "ppu_hle_nids.cpp"))
        for g in vd["ppu"]["hook_groups"]:
            if g.get("override"):
                self.run(self.script("hook_lifted.py"), self.rec, "--override", *g["override"])
            if g.get("hook"):
                self.run(self.script("hook_lifted.py"), self.rec, *g["hook"])
        self.run(self.script("inline_toc_stubs.py"), self.rec)
        cpp = sorted(glob.glob(os.path.join(self.rec, "ppu_recomp_*.cpp")))
        for s in ("cr_locals.py", "spr_locals.py", "nv_check.py", "nv_locals.py"):
            self.run(self.script(s), *cpp)
        self.run(self.script("replay_points.py"), self.rec)
        for name in vd["ppu"].get("defines_on", []):     # switches the generated files carry, on by default
            for p in cpp:
                with open(p, "rb") as f:
                    s = f.read()
                old = b"#ifndef %s\r\n#define %s 0" % (name.encode(), name.encode())
                if old not in s:
                    old = b"#ifndef %s\n#define %s 0" % (name.encode(), name.encode())
                if old in s:
                    with open(p, "wb") as f:
                        f.write(s.replace(old, old[:-1] + b"1", 1))
        why = "this program is built without it" if native is None else self.native(native, vd)
        ok = native is not None and not why
        # geometry in place and the later wait: their calls into the port, or a refusal by name (never a guess). After native main:
        # its generator reads the game's code only
        for d in [self.rec] + ([self.nat] if ok else []):
            more = ["--native", native["late"]] if d == self.nat else []
            out = self.run(self.script("guard_points.py"), d, self.elf, *more)
            for ln in out.splitlines():
                if ln.startswith("guard points, "):
                    print("  " + ln, flush=True)
        self.note(self.rec, edition, 0, why)
        if ok:
            self.note(self.nat, edition, native["count"], "hash list matched")
        if native is not None:
            self.log.info("native main: %d of %d functions, every file as listed" % (native["count"], native["count"]) if ok else
                          "native main LEFT OUT, the PS5 program runs main as releases up to 0.1.13 did: " + why)

    def native_ok(self):
        """Did this lift end with native main? (Its last file is written only then.)"""
        return os.path.isfile(os.path.join(self.nat, NOTE))

    def note(self, d, edition, count, text):
        s = ("// Made by the builder: what the log says about native main (port/ext/hs_native_note.h).\n"
             "extern \"C\" {\nextern const char hs_native_edition[], hs_native_note[]; extern const unsigned hs_native_want;\n"
             "const char hs_native_edition[] = %s, hs_native_note[] = %s; const unsigned hs_native_want = %d;\n}\n" % (
                 json.dumps(edition), json.dumps(text), count))
        with open(os.path.join(d, NOTE), "w", newline="\n", encoding="utf-8") as f:
            f.write(s)

    def native(self, nd, vd):
        """Native main from this lift: scripts/native/ppu_native.py writes <work>/recompiled_native. Returns "" when all is as the edition's
        list says, else the reason, and then the folder is gone: the PS5 program is built from the lifted code, never from a mixture."""
        tmp = os.path.join(self.work, "native")
        why = ""
        try:
            if nd["eboot_elf_sha256"] != vd["eboot_elf_sha256"]:
                raise RuntimeError("the lists are another edition's")
            if len(nd["set"]) != nd["count"]:
                raise RuntimeError("the list names %d functions, not %d" % (len(nd["set"]), nd["count"]))
            if os.path.isdir(tmp):
                shutil.rmtree(tmp)
            os.makedirs(tmp)
            for name, lines in (("set", ["# native functions: %d" % nd["count"]] + nd["set"]), ("direct", nd["direct"]), ("outside", nd["outside"])):
                with open(os.path.join(tmp, name + ".txt"), "w", newline="\n", encoding="utf-8") as f:
                    f.write("\n".join(lines) + "\n")
            t = lambda n: os.path.join(tmp, n + ".txt")
            self.run(self.script(os.path.join("native", "ppu_ir.py")), self.rec, os.path.join(tmp, "ir.pkl"))
            out = self.run(self.script(os.path.join("native", "ppu_native.py")), os.path.join(tmp, "ir.pkl"), self.elf, t("set"), self.rec, self.nat,
                           "--mem", "--exact", "4", "--set", t("set"), "--direct", t("direct"), "--outside", t("outside"),
                           "--ext", os.path.join(self.repo, "port", "ext"))
            if "native functions: %d, as the list says" % nd["count"] not in out:
                raise RuntimeError("the generator did not confirm the number of functions")
            have = {n: text_hash(os.path.join(self.nat, n)) for n in sorted(os.listdir(self.nat))}
            bad = [n for n in sorted(set(have) | set(nd["files"])) if have.get(n) != nd["files"].get(n)]
            with open(os.path.join(self.work, "native_files.json"), "w", newline="\n", encoding="utf-8") as f:      # what this build made: for the lists (scripts/native/edition_native.py) and bug reports
                json.dump(have, f, indent=1)
            if bad:
                raise RuntimeError("%d files made, %d listed, %d differ or are missing, the first %s" % (len(have), len(nd["files"]), len(bad), bad[0]))
        except (RuntimeError, OSError, KeyError) as e:
            self.log.out(str(e))                      # the whole message in build.log, its last line in the program's own log
            why = " ".join((str(e).strip().splitlines() or ["unknown"])[-1].split())
            why = re.sub(r"[A-Za-z]:[\\/][^ ]*|/[^ ]*/[^ ]*", "<path>", why)[:200]
            if os.path.isdir(self.nat):
                shutil.rmtree(self.nat)
        if os.path.isdir(tmp):
            shutil.rmtree(tmp, ignore_errors=True)
        return why

    # ---------------------------------------------------------------- SPU
    def jobmods(self, out, vd):
        env = {"LBP_JOBMOD_EXTRA_FUNCS_" + k: v for k, v in vd["spu"]["jobmod_extra_funcs"].items()}
        self.run(self.tool("lift_jobmods.py"), "--engine-elf", self.elf, "--out", os.path.join(out, "jobmods"),
                 "--register", os.path.join(out, "jobmods_register.c"), "--symbol-prefix", "hs",
                 "--merge-chunks", "--const-bi", env=env)

    def spu(self, vd):
        plain = os.path.join(self.work, "spu_plain")
        for d in (self.extra, plain):
            if os.path.isdir(d):
                shutil.rmtree(d)
            os.makedirs(d)
        self.run(self.script("lift_pm.py"), self.elf, self.extra)
        self.jobmods(self.extra, vd)
        for d in sorted(glob.glob(os.path.join(self.extra, "jobmods", "jobmod_*"))):
            self.run(self.script("spu_promote_regs.py"), os.path.join(d, "spu_recomp.c"), "--all")
        self.jobmods(plain, vd)                     # the trees are made from a plain lift
        for t in vd["spu"]["trees"]:
            mod = os.path.join("jobmods", t["module"])
            tree = os.path.join(self.extra, mod, "nt_tree.c")
            self.run(self.script("spu_native_tree_jm.py"), os.path.join(plain, mod, "spu_recomp.c"), tree,
                     "--against", os.path.join(self.extra, mod, "spu_recomp.c"), *t.get("args", []), *t["roots"])
            if t.get("rename", True):
                self.run(self.script("jm_tree_patch.py"), "rename:" + t["name"], tree)
            if t.get("kernel_gen") == "anim":
                with open(tree, encoding="utf-8") as f:
                    has = "\n    L_10EE8:;\n" in f.read()
                if has:
                    self.run(self.script("anim_kernel_gen.py"), tree, os.path.join(self.extra, mod, "hs_anim_k10ee8.c"))
                    self.run(self.script("anim_leaf_bin.py"), self.elf, os.path.join(self.extra, mod))   # the leaf functions (HS_ANIM_LEAF_KERNELS)
            for p in t.get("patches", []):
                self.run(self.script("jm_tree_patch.py"), p, tree)
        shutil.rmtree(plain, ignore_errors=True)
        # the sound mixer's two generated functions (port/native's hs_fmod_native_dct*.c include them)
        self.run(self.script("fmod_dct_gen.py"), self.elf, self.extra)

    def lift(self, vd):
        self.ppu(vd)
        self.spu(vd)
