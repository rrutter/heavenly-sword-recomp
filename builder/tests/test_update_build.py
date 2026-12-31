"""An update never goes on with the last version's compiled code, and nothing but the compile folder is touched. Nothing is compiled here.
python -I builder/tests/test_update_build.py"""
import os, shutil, subprocess, sys, tempfile
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import hsbuild
from hsbuild import compile as comp, gui

comp.time.sleep = lambda s: None
t = tempfile.mkdtemp()


def put(*p, text="x"):
    p = os.path.join(*p); os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "w", encoding="utf-8") as f: f.write(text)
    return p


def link(target, at):
    if os.name == "nt": subprocess.run(["cmd", "/c", "mklink", "/J", at, target], check=True, capture_output=True)
    else: os.symlink(target, at)


def tree(d): return sorted((os.path.relpath(os.path.join(a, f), d), open(os.path.join(a, f), "rb").read()) for a, _, fs in os.walk(d) for f in fs)


def fresh(b, source, version=hsbuild.__version__):
    keep = hsbuild.__version__; hsbuild.__version__ = version
    try: comp.fresh_dir(b, source)
    finally: hsbuild.__version__ = keep


def refused(b, source, word):
    try: fresh(b, source)
    except RuntimeError as e:
        assert word in str(e) and "work folder yourself" in gui.explain(["RuntimeError: %s" % e]), e      # the window says it too
        return
    raise AssertionError("went on: " + word)


for name in ("plain", "Spiele \u00fc \u65e5\u672c\u8a9e \u041a\u0438\u0435\u0432 & co"):
    for sub in (("work", "build-llvm-mingw"), ("work", "ps5", "port")):      # the PC's and the PS5's compile folder
        g = os.path.join(t, name + sub[-1]); b = os.path.join(g, *sub); zipa, zipb = os.path.join(t, name, "Builder"), os.path.join(t, name, "Builder (1)")
        put(g, "play", "gamedata", "save"); put(g, "hs-env.txt"); put(g, "disc", "PS3_GAME", "a"); put(g, "work", "stamps", "s.json"); put(g, "work", "EBOOT.elf")
        others = lambda: [x for x in tree(g) if not x[0].startswith(os.path.join(*sub))]
        before = others()
        old = put(b, "x", "old.obj"); put(b, "CMakeCache.txt")
        fresh(b, zipa); assert not os.path.exists(old), "0.2.0 and older left no mark"
        old = put(b, "x", "old.obj"); put(b, "CMakeCache.txt")
        fresh(b, zipa); assert os.path.exists(old), "same version, same place: an interrupted build goes on"
        fresh(b, zipa, "9.9.9"); assert not os.path.exists(old), "unzipped over the old one"
        old = put(b, "x", "old.obj")
        fresh(b, zipb, "9.9.9"); assert not os.path.exists(old), "unzipped to a new folder"
        old = put(b, "x", "old.obj"); os.rename(b, os.path.join(os.path.dirname(b), "_" + sub[-1][1:]))
        fresh(b, zipb); assert os.listdir(b) == ["made-by.txt"] and len(os.listdir(os.path.dirname(b))) == (3 if sub[-1] != "port" else 1), "stopped while deleting"
        # a link inside goes, what it points to stays; a compile folder that is a link itself stops the build
        link(os.path.join(g, "play"), os.path.join(b, "way-out")); fresh(b, zipa); assert not os.path.lexists(os.path.join(b, "way-out"))
        shutil.rmtree(b); link(os.path.join(g, "play"), b); refused(b, zipa, "is a link"); (os.rmdir if os.name == "nt" else os.remove)(b)
        if os.name == "nt":                                                  # a file in use: stop, and everything still there
            old = put(b, "x", "old.obj"); put(b, "y.obj")
            with open(old): refused(b, zipa, "could not be removed"); assert os.path.exists(old) and os.path.exists(os.path.join(b, "y.obj"))
            fresh(b, zipa); assert not os.path.exists(old)
        assert others() == before, "something outside the compile folder changed"
shutil.rmtree(t)
print("ok update build")
