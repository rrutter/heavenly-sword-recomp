"""The PS5 folder is written in an order a running ShadowMount+ cannot trip over: sce_sys after everything else, param.json the very last file.
Every file opened for writing, renamed, linked or copied under the target is noted. Nothing is compiled here.
python -I builder/tests/test_ps5_copy_order.py"""
import io, os, shutil, sys, tempfile
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from hsbuild import ps5, ps5art

watch, wrote = None, []


def hook(event, a):
    if not watch:
        return
    if event == "open" and isinstance(a[0], str) and (isinstance(a[1], str) and set(a[1]) & set("wxa+") or a[2] & (os.O_WRONLY | os.O_RDWR)):
        p = a[0]
    elif event in ("os.rename", "os.link"):
        p = a[1]
    else:
        return
    p = os.path.abspath(p)
    if p.startswith(watch + os.sep):
        wrote.append(p[len(watch) + 1:].replace(os.sep, "/"))


sys.addaudithook(hook)
copy2 = shutil.copy2


def noted_copy(a, b, **k):                                       # on Windows copy2 opens nothing: it hands both names to the system
    r = copy2(a, b, **k)
    if watch and (not wrote or os.path.join(watch, *wrote[-1].split("/")) != os.path.abspath(b)):
        wrote.append(os.path.abspath(b)[len(watch) + 1:].replace(os.sep, "/"))
    return r


shutil.copy2 = noted_copy


def write(p, b):
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "wb") as f:
        f.write(b)


class Disc:
    kind = "iso"
    files = {"PS3_GAME/PIC1.PNG": b"picture", "PS3_GAME/PARAM.SFO": b"sfo", "PS3_GAME/USRDIR/a/big.bin": b"x" * 5000}
    size = lambda s, p: len(s.files[p])
    open = lambda s, p: io.BytesIO(s.files[p])


def make(pic1, sce_sys):
    for n in ("icon0.png", "pic0.dds", "pic1.dds"):
        write(os.path.join(sce_sys, n), b"from the disc")


ps5art.make = make
d = tempfile.mkdtemp()
app = os.path.join(d, "app")
for n in ("eboot.bin", "sce_module/libc.prx", "shaders/glsl/a.spv", "sce_sys/param.json", "sce_sys/icon0.png"):
    write(os.path.join(app, *n.split("/")), b"new " + n.encode())
elf = os.path.join(d, "in.elf")
write(elf, b"elf")
dest = os.path.join(d, "drive")
for turn in ("a new folder", "the same folder once more"):
    wrote.clear()
    watch = os.path.join(dest, "BCES00078")
    out = ps5.install(app, elf, Disc(), list(Disc.files), dest, edition="BCES00078")
    watch = None
    first = wrote.index(next(w for w in wrote if w.startswith("sce_sys/")))
    assert all(w.startswith("sce_sys/") for w in wrote[first:]), (turn, wrote)
    assert wrote[-1] == "sce_sys/param.json" and wrote.count("sce_sys/param.json") == 1, (turn, wrote)
    before = set(wrote[:first])
    assert {"eboot.bin", "sce_module/libc.prx", "shaders/glsl/a.spv", "hs-eboot.elf", "hs-builder.txt"} <= before, (turn, before)
    if turn == "a new folder":
        assert "hs-env.txt" in before and all("games/Heavenly Sword BCUS98132/" + p in before for p in Disc.files), before
    for n, b in (("sce_sys/param.json", b"new sce_sys/param.json"), ("sce_sys/icon0.png", b"from the disc"), ("eboot.bin", b"new eboot.bin")):
        with open(os.path.join(out, *n.split("/")), "rb") as f:
            assert f.read() == b, (turn, n)
    print("ok %s: %d writes, sce_sys last, param.json at the very end" % (turn, len(wrote)))
line = "If the tile appears but does not start after a network copy, load ShadowMount+ again."
for t in (ps5.readme("BCES00078"), open(os.path.join(ps5.REPO, "public", "README.md"), encoding="utf-8").read()):
    assert line in t.replace("\n", " ")
print("ok both READMEs say the order and the way out")
