"""--old-memory and old-memory.txt: nothing is compiled here.  python -I builder/tests/test_old_memory.py"""
import os, sys, tempfile, types
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from hsbuild import __main__ as m, compile as comp, gui, install, __version__
from hsbuild.pipeline import DATA, version_data

OLD = ["-DHS_STORES_REPORT=OFF", "-DHS_LOADS_FRESH=OFF"]
NEW = ["-DHS_STORES_REPORT=ON", "-DHS_LOADS_FRESH=ON"]
PLAIN, NATIVE = "-DRECOMP_DIR=T/plain", ["-DRECOMP_DIR=T/native", "-DHS_PN_LAB=OFF"]      # native main goes with the new memory form only


def build_args(name, target, old, native=True):
    """cmd_build with every step replaced by nothing: the CMake arguments it would use, the note, the log."""
    seen, lines = {}, []
    tmp = tempfile.mkdtemp()
    vd = version_data(name)

    class S:
        def __init__(self, *a): pass
        def done(self, *a): return True
        def clear(self, *a): pass
        def run(self, step, fp, fn):
            if step == "compile": seen["fp"] = fp; fn()
    lf = types.SimpleNamespace(repo=tmp, sdk=tmp, rec=tmp + "/plain", nat=tmp + "/native", extra=tmp, elf=tmp, py="python", native_ok=lambda: native)
    def fake_build(lifter, v, bdir, tc, march, jobs, src, log):
        seen["args"] = comp.configure_args(lifter, v, bdir, tc, march, jobs); return "x.exe"
    keep = (m.Steps, m.scanmod.scan, m.scanmod.known, m.open_source, m.version_data, m.Lifter, m.build_ps5, comp.build, install.install_build)
    copy = {"id": "c", "status": "supported", "title_id": "T", "version_data": name, "eboot_elf": {"sha256": ""}}
    try:
        m.Steps = S
        m.scanmod.scan = lambda s: types.SimpleNamespace(ok=True, code="ok", info={"copy": "c"})
        m.scanmod.known = lambda: {"copies": [copy]}
        m.open_source = lambda s: None
        m.Lifter = lambda *a, **k: lf
        m.build_ps5 = lambda a, work, log, steps, v, *r: seen.update(ps5=v) or 0
        comp.build = fake_build
        install.install_build = lambda exe, elf, dest, bmp=None, note="": seen.update(note=note) or "t"
        a = types.SimpleNamespace(source="s", work=tmp, install=tmp, elf=None, toolchain="llvm-mingw", target=target, march="",
                                  jobs=1, no_install_files=True, old_memory=old)
        assert m.cmd_build(a) == 0
    finally:
        (m.Steps, m.scanmod.scan, m.scanmod.known, m.open_source, m.version_data, m.Lifter, m.build_ps5, comp.build,
         install.install_build) = keep
    seen["log"] = open(os.path.join(tmp, "build.log"), encoding="utf-8").read()
    seen["vd"], seen["tmp"] = vd, tmp
    return seen


for name in sorted(f for f in os.listdir(DATA) if f.startswith("BC") and f.endswith("-1.00.json")):
    n, o = build_args(name, "pc", False), build_args(name, "pc", True)
    hs = lambda s: [x for x in s["args"] if x.startswith(("-DHS_STORES_REPORT", "-DHS_LOADS_FRESH"))]
    assert hs(n) == NEW and hs(o) == OLD, (name, hs(n), hs(o))
    rest = lambda s: [x.replace(s["tmp"], "T").replace(s["tmp"].replace("\\", "/"), "T") for x in s["args"] if x not in OLD + NEW]
    assert [x for x in rest(n) if x not in NATIVE] == [x for x in rest(o) if x != PLAIN], name      # nothing else changes
    assert all(x in rest(n) for x in NATIVE) and PLAIN not in rest(n), name
    assert PLAIN in rest(o) and not any(x in rest(o) for x in NATIVE), name
    left = build_args(name, "pc", False, native=False)               # the lift left native main out: the plain code, the new memory form
    assert hs(left) == NEW and PLAIN in rest(left) and not any(x in rest(left) for x in NATIVE) and left["fp"] != n["fp"], name
    assert "off until HS_PN=1" in n["log"] and "not in this program" in o["log"] and "not in this program" in left["log"], name
    assert n["fp"] != o["fp"], name                                  # switching either way compiles again
    assert n["note"] == "" and o["note"] == "old memory form", name
    assert "Old memory form" in o["log"] and "Old memory form" not in n["log"]
    p, q = build_args(name, "ps5", False), build_args(name, "ps5", True)
    assert p["ps5"] == q["ps5"] == p["vd"] and "ignored for the PS5" in q["log"], name
    print("ok", name)

d = tempfile.mkdtemp(); exe = os.path.join(d, "a.exe"); elf = os.path.join(d, "a.elf"); lin = os.path.join(d, "a")
for f in (exe, elf, lin): open(f, "w").close()
for e, launcher in ((exe, "Play Heavenly Sword.cmd"), (lin, "play.sh")):
    for note in ("", "old memory form"):
        dest = os.path.join(d, "g" + launcher[0] + str(len(note))); install.install_build(e, elf, dest, None, note)
        want = "Heavenly Sword Builder " + __version__ + (", " + note if note else "")
        t = open(os.path.join(dest, launcher)).read()
        assert want in t and ("old memory" in t) == bool(note), (launcher, note)
print("ok the launchers' first line")

gui.START_DIR = tempfile.mkdtemp()
assert not gui.old_memory()
open(os.path.join(gui.START_DIR, "old-memory.txt"), "w").close()
assert gui.old_memory()
print("ok old-memory.txt")
