#!/usr/bin/env python3
"""The builder's lists for native main, builder/data/<edition>-native.json: which functions, at which addresses, and the hash of every file.

    edition_native.py lists                      the three other editions' lists from the US one, through the editions' address maps
    edition_native.py files <work> <edition id>  the hashes, taken from a finished lift of the builder (<work>/native_files.json)
    edition_native.py check                      counts and form of all four

Run "files" again whenever something the lift or the generator starts from has changed: ps3recomp/tools/ppu_loader.py, ppu_lifter.py, the lift scripts
named in builder/hsbuild/pipeline.py ppu(), scripts/native/ppu_*.py, "ppu" in the edition's version file. port/ext does not count; but a file there
that names a game function the "outside" list does not have stops the step.
To take new hashes the builder has to reach the end once: it then says "not as listed", leaves native main out and still writes native_files.json.
Lists hold addresses, counts and hashes, nothing of the game."""
import json, os, re, sys
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, os.path.dirname(HERE))
DATA = os.path.join(os.path.dirname(os.path.dirname(HERE)), "builder", "data")
US = "BCUS98132-1.00"; OTHERS = ("BCES00078-1.00", "BCAS20016-1.00", "BCJS30016-1.00")
ABOUT = ("Native main (scripts/native): the functions of the game's main thread that get a native version on the PS5, the call places it knows, and the "
         "hash of every file made from the player's own copy. Addresses, counts and hashes only.")
path = lambda e: os.path.join(DATA, e + "-native.json")
load = lambda p: json.load(open(p, encoding="utf-8"))
def save(e, d): open(path(e), "w", encoding="utf-8", newline="\n").write(json.dumps(d, indent=1) + "\n")

def lists():
    import version_port as V
    us = load(path(US)); L = POINTS_LATE()
    for e in OTHERS:
        m = V.Map(os.path.join(DATA, e + ".map.json")); own = []
        def tr(x, start):
            """a function whose code this edition changed is placed by its start: its native text is made from that code"""
            sign = "-" if x[0] == "-" else ""; a = int(x.lstrip("-"), 16)
            try: b = m.tr(a)[0]
            except ValueError:
                if not (start and a in m.similar): raise SystemExit("%s: no place for %08X" % (e, a))
                b = m.similar[a]; own.append("%08X" % b)
            return "%s0x%08X" % (sign, b)
        d = {"_about": ABOUT, "eboot_elf_sha256": load(os.path.join(DATA, e + ".json"))["eboot_elf_sha256"], "count": us["count"], "late": 0,
             "set": [tr(x, True) for x in us["set"]], "direct": [" ".join(tr(x, k > 0) for k, x in enumerate(l.split())) for l in us["direct"]],
             "outside": [tr(x, True) for x in us["outside"]], "files": load(path(e))["files"] if os.path.isfile(path(e)) else {}}
        d["late"] = sum(tr("0x%08X" % a, True) in d["set"] for a in L)
        save(e, d); print("%s: %d functions, %d of the later wait's; placed by their start: %s" % (e, len(set(d["set"])), d["late"], " ".join(sorted(set(own))) or "none"))

def POINTS_LATE():
    s = open(os.path.join(HERE, "late_points_pn.py"), encoding="utf-8").read(); r = []
    for n in ("GUARD", "PLACE", "END"): r += [int(x, 16) for x in re.findall(r"0x00[0-9A-F]{6}", re.search(r"(?m)^%s = (.*)$" % n, s)[1])]
    assert len(set(r)) == 15; return r

def check():
    bad = 0
    for e in (US,) + OTHERS:
        d = load(path(e)); f = re.compile(r"-?0x00[0-9A-F]{6}$"); h = re.compile(r"[0-9a-f]{64}$")
        ok = (len(set(d["set"])) == len(d["set"]) == d["count"] and all(f.match(x) for x in d["set"] + d["outside"] + " ".join(d["direct"]).split())
              and all(h.match(x) for x in d["files"].values()) and set(d) == {"_about", "eboot_elf_sha256", "count", "late", "set", "direct", "outside", "files"}
              and d["eboot_elf_sha256"] == load(os.path.join(DATA, e + ".json"))["eboot_elf_sha256"])
        print("%s: %d functions, %d call places, %d read outside, %d late, %d files: %s" % (e, d["count"], len(d["direct"]), len(d["outside"]), d["late"], len(d["files"]), "ok" if ok else "BAD")); bad |= not ok
    return bad

if __name__ == "__main__":
    a = sys.argv[1:]
    if a == ["lists"]: lists()
    elif len(a) == 3 and a[0] == "files": d = load(path(a[2])); d["files"] = load(os.path.join(a[1], "native_files.json")); save(a[2], d); print("%s: %d files" % (a[2], len(d["files"])))
    elif a == ["check"]: sys.exit(check())
    else: sys.exit(__doc__)
