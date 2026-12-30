"""Each edition as its own PS5 title (tile, ids, folder) and the way over from v0.1.x: nothing is compiled here.
python -I builder/tests/test_ps5_tile_name.py"""
import json, os, re, shutil, struct, sys, tempfile, types
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from hsbuild import ps5, ps5link, scan, sfo
from hsbuild.pipeline import REPO

SRC = os.path.join(REPO, "ps5title", "param.json")
WANT = {"BCUS98132": ("Heavenly Sword (U.S.)", "99202"), "BCES00078": ("Heavenly Sword (EU)", "99278"),
        "BCJS30016": ("Heavenly Sword (JP)", "99230"), "BCAS20016": ("Heavenly Sword (KR)", "99220"),
        "BCXX00000": None, "": None}


def read(p):
    with open(p, "rb") as f:
        return f.read()


def write(p, b):
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "wb") as f:
        f.write(b)


def fake_link(argv):
    """ps5link.main without its tools: the program and, as it does, param.json copied from title-src."""
    arg = lambda n: argv[argv.index(n) + 1]
    app = os.path.join(arg("--dist"), ps5.TITLE_ID)
    write(os.path.join(app, "eboot.bin"), b"program")
    os.makedirs(os.path.join(app, "sce_sys"))
    shutil.copy(os.path.join(arg("--title"), "ps5", "sce_sys", "param.json"), os.path.join(app, "sce_sys", "param.json"))
    return 0


def make_sfo(tid):
    key, val = b"TITLE_ID\0", tid.encode() + b"\0"
    return (b"\0PSF" + struct.pack("<IIII", 0x101, 36, 36 + 12, 1) + struct.pack("<HHIII", 0, 0x0204, len(val), 16, 0)
            + key + b"\0" * (12 - len(key)) + val + b"\0" * (16 - len(val)))


plain, apps = read(SRC), {}
keep = ps5.kit_dir, ps5.clang_dir, ps5link.main
ps5.kit_dir, ps5.clang_dir, ps5link.main = lambda: "kit", lambda: "clang", fake_link
try:
    for ed, want in WANT.items():
        d = tempfile.mkdtemp()
        src = os.path.join(d, "title-src", "ps5", "sce_sys", "param.json")
        write(src, plain)
        write(os.path.join(d, "title", "link-extra.txt"), b"")
        app = apps[ed] = ps5.link(types.SimpleNamespace(log=types.SimpleNamespace(cmd=lambda a: None)), d, ed)
        assert os.listdir(os.path.join(d, "dist")) == [os.path.basename(app)] == [ed if want else "PPSA99202"], ed
        out = read(os.path.join(app, "sce_sys", "param.json"))
        assert read(src) == plain, ed                            # the title's compile reads this one: the program stays the same
        if not want:
            assert out == plain, ed
            continue
        p, q = json.loads(plain), json.loads(out)
        assert q["localizedParameters"]["en-US"]["titleName"] == want[0] and q["titleId"] == ed and q["conceptId"] == want[1], ed
        assert q["contentId"] == "IV0000-%s_00-HSRECOMP00000000" % ed and len(q["contentId"]) == 36, ed
        assert re.fullmatch("[A-Z]{4}[0-9]{5}", ed)              # what ShadowMount+ 1.7beta8 and newer take
        for x in (p, q):
            del x["localizedParameters"]["en-US"]["titleName"], x["titleId"], x["conceptId"], x["contentId"]
        assert p == q, ed                                        # versions, age level and the rest: as they were
finally:
    ps5.kit_dir, ps5.clang_dir, ps5link.main = keep
assert len({v[1] for v in WANT.values() if v}) == 4
print("ok four editions, four titles; an unknown one stays as it was; the compile's param.json untouched")

ids = {c["title_id"] for c in scan.known()["copies"] if c["status"] == "supported"}
assert ids == set(ps5.TILES), ids
print("ok every supported edition has a title")

SAVE, SFO = "gamedata/dev_hdd0/home/00000001/savedata/BCUS98132-GAMEAUTOSAVE/USERDATA.DAT", "games/Heavenly Sword BCUS98132/PS3_GAME/PARAM.SFO"
assert sfo.parse(make_sfo("BCUS98132"))["TITLE_ID"] == "BCUS98132"


def old_folder(tid):
    dest = tempfile.mkdtemp()
    for n, b in (("eboot.bin", b"old"), ("hs-env.txt", b"HS_SHOW_FPS=1\n"), (SAVE, b"my save"), (SFO, make_sfo(tid))):
        write(os.path.join(dest, "PPSA99202", *n.split("/")), b)
    elf = os.path.join(dest, "in.elf")
    write(elf, b"elf")
    return dest, elf


dest, elf = old_folder("BCUS98132")                              # the same edition: the old folder becomes the new title
out = ps5.install(apps["BCUS98132"], elf, None, [], dest, edition="BCUS98132")
assert out == os.path.join(dest, "BCUS98132") and not os.path.exists(os.path.join(dest, "PPSA99202"))
assert read(os.path.join(out, *SAVE.split("/"))) == b"my save" and read(os.path.join(out, "hs-env.txt")) == b"HS_SHOW_FPS=1\n"
assert read(os.path.join(out, "eboot.bin")) == b"program" and json.loads(read(os.path.join(out, "sce_sys", "param.json")))["titleId"] == "BCUS98132"
ps5.install(apps["BCUS98132"], elf, None, [], dest, edition="BCUS98132")          # and once more over itself
assert read(os.path.join(out, *SAVE.split("/"))) == b"my save"

dest, elf = old_folder("BCES00078")                              # another edition's old folder: left alone, the new one beside it
out = ps5.install(apps["BCUS98132"], elf, None, [], dest, edition="BCUS98132")
assert read(os.path.join(dest, "PPSA99202", "eboot.bin")) == b"old" and not os.path.exists(os.path.join(out, *SAVE.split("/")))
assert not os.path.exists(os.path.join(out, *ps5.SAVES.split("/"))), "another edition's old folder without a save for this one: nothing carried"

US, EU = "BCUS98132", "BCES00078"
sv = lambda dest, folder, ed: os.path.join(dest, folder, *ps5.SAVES.split("/"), ed + "-GAMEAUTOSAVE")


def save(dest, folder, ed, text, when):
    write(os.path.join(sv(dest, folder, ed), "USERDATA.DAT"), text)
    write(os.path.join(sv(dest, folder, ed), "PARAM.SFO"), b"sfo")
    os.utime(os.path.join(sv(dest, folder, ed), "USERDATA.DAT"), (when, when))


got = lambda dest: read(os.path.join(sv(dest, EU, EU), "USERDATA.DAT")) if os.path.exists(sv(dest, EU, EU)) else None
for title, saves, own, started, want in (("the shared folder of v0.1.x", [("PPSA99202", 1, b"a")], None, 0, b"a"),
                                         ("two: the newest", [("PPSA99202", 1, b"a"), (US, 2, b"b")], None, 0, b"b"),
                                         ("two, the other way round", [("PPSA99202", 2, b"a"), (US, 1, b"b")], None, 0, b"a"),
                                         ("an own save stays", [("PPSA99202", 2, b"a")], b"mine", 0, b"mine"),
                                         ("a folder that was played stays without", [("PPSA99202", 2, b"a")], None, 1, None)):
    dest, elf = old_folder(US)
    for folder, when, text in saves:
        save(dest, folder, EU, text, when * 10**6)
    if own:
        save(dest, EU, EU, own, 5)
    if started:
        write(os.path.join(dest, EU, "hs-launch-count"), b"3")
    said = []
    ps5.install(apps[EU], elf, None, [], dest, edition=EU, say=said.append)
    assert got(dest) == want and len(said) == (want not in (None, b"mine")), (title, got(dest), said)
    assert all(read(os.path.join(sv(dest, f, EU), "USERDATA.DAT")) == t for f, _w, t in saves), title      # the old ones are as they were
    assert not os.path.exists(os.path.join(dest, EU, *ps5.SAVES.split("/"), "HS-COPY-" + EU)), title
print("ok this edition's save comes along from an older folder: the newest, copied, never over another, never into a folder that was played")
print("ok a v0.1.x folder of the same edition is taken over with its save and settings, another edition's is left alone")

for ed, want in WANT.items():
    t = ps5.readme(ed)
    assert "%" not in t and "ShadowMount+ 1.7beta8 or newer" in t and "homebrew/" + ps5.title_id(ed) in t
    assert not want or want[0] in t
assert "1.7beta8" in ps5.MIN_LOADER
t = read(os.path.join(dest, "README-PS5-BCES00078.txt")).decode()
assert t.replace("\r\n", "\n") == ps5.readme("BCES00078")
for f in ("public/README.md", "builder/hsbuild/ui.html"):
    assert "1.7beta8 or newer" in read(os.path.join(REPO, *f.split("/"))).decode("utf-8"), f
readme = read(os.path.join(REPO, "public", "README.md")).decode("utf-8")
assert all("`%s` | %s |" % (e, w[0]) in readme for e, w in WANT.items() if w)
print("ok the texts name the loader's version, the folder and the tile")
