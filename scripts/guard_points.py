#!/usr/bin/env python3
"""The game's functions that two optional features lean on, checked in this edition, and then their calls put into the lifted code.

    guard_points.py <recompiled dir> <EBOOT.elf> [--native <n>]

  geometry read in place (HS_GEO):      port/ext/hs_geo_guard.cpp, scripts/geo_guard.py, hook_lifted.py --override
  the later wait for the soldiers (HS_ANIM_LATE):  port/ext/hs_anim_late.cpp, scripts/anim_late_points.py (native main: native/late_points_pn.py)

Every address below is a US address in the form scripts/version_port.py translates; in another edition's tree they are that edition's. A
point counts only if the code there is the same as in the US edition, word for word, with three things left out because they move between
editions: how far a branch jumps, offsets from the table pointer r2, and the two halves of a data address. Everything else must agree, the
offsets inside the game's objects too, because the port reads those objects by itself. The table holds check sums of our own making, no code.

One point missing or different: the whole feature is left out of the lifted code, the reason is printed, and hs_guard_points.cpp (written
beside the lifted code) tells the program to refuse its switch. The other feature and the build go on. Run last, on the finished lift;
running it again changes nothing. On a set with native main (pn_table.cpp there) it uses native/late_points_pn.py, which puts the calls into
both texts; --native: how many of the later wait's functions are native in this set (builder/data/<edition>-native.json), checked."""
import hashlib, json, os, re, struct, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)


def HS_PT(a):                    # as in port/ext/hs_points.h: version_port.py turns it into an odd number where the edition has no such place
    return a


# feature: (what, function, its words, check sum, a place inside it that the port compares with or 0, that place's distance from the start)
POINTS = {
    "geo": [
        ("the free queue", HS_PT(0x0072BF98), 57, "81ccd2d0e4d9e77c", 0, 0),
        ("destroyed at once", HS_PT(0x0072C07C), 77, "ea39dde412551149", 0, 0),
        ("the wait for a reference", HS_PT(0x00B3A2D0), 131, "ef2d715b7dcc1c52", 0, 0),
        ("the end of a frame", HS_PT(0x00B3A5A8), 145, "75a7d4cb039f9b98", HS_PT(0x00B3A648), 0xA0),
        ("the release of a graphics buffer", HS_PT(0x00B3C388), 67, "61fe43002cf97bbd", 0, 0),
    ],
    "late": [
        ("a bone's matrix", HS_PT(0x006D21E0), 259, "50d4d26912846b7e", 0, 0),
        ("an object's child", HS_PT(0x006D17E0), 56, "7f174f0ed7e75ea3", 0, 0),
        ("reader 006D26E8", HS_PT(0x006D26E8), 80, "c637e8d0ad54cf28", 0, 0),
        ("reader 006D2828", HS_PT(0x006D2828), 80, "dd0686c51af201ca", 0, 0),
        ("reader 006D29E0", HS_PT(0x006D29E0), 274, "00081e85d55bbff2", 0, 0),
        ("reader 006D1CAC", HS_PT(0x006D1CAC), 78, "4a5c7e8d2901cfb8", 0, 0),
        ("reader 006D1508", HS_PT(0x006D1508), 14, "d04a61366cb45870", 0, 0),
        ("a controller's step", HS_PT(0x006AEFAC), 559, "b74e4986e6f89fca", 0, 0),
        ("a clip's control", HS_PT(0x006AB8F4), 11, "88b32fe3de6e6df5", 0, 0),
        ("a clip's control given back", HS_PT(0x00B45DD0), 13, "0c3986edf942517a", 0, 0),
        ("the game's free", HS_PT(0x00A6686C), 189, "bfee152f09f2dfbe", 0, 0),
        ("the cloth start", HS_PT(0x00A21A8C), 70, "e5eb1072c70f4cc8", 0, 0),
        ("the hierarchy walk", HS_PT(0x006CEFAC), 91, "5e32d07bf2edc96a", 0, 0),
        ("the soldiers' update", HS_PT(0x006E00C0), 32, "e8d97b0465a7c2ad", 0, 0),
        ("the update half", HS_PT(0x004EAE80), 261, "f9a24244b0b2a587", 0, 0),
        ("the soldiers' submit", HS_PT(0x00B4764C), 118, "41dfc691d82a905b", HS_PT(0x00B47718), 0xCC),
        ("the start of the lists", HS_PT(0x006AD19C), 43, "ff852272b7cdde91", HS_PT(0x006AD21C), 0x80),
        ("the push of a list", HS_PT(0x006AD66C), 63, "11200591759e3636", HS_PT(0x006AD720), 0xB4),
        ("the loop over the lists", HS_PT(0x006AD66C), 63, "11200591759e3636", HS_PT(0x006AD744), 0xD8),
        ("a soldier", HS_PT(0x0070FCD4), 400, "a4c4de01ec177240", HS_PT(0x0070FF6C), 0x298),
        ("the soldier's record", HS_PT(0x00B461C4), 191, "e7e3c0adca2ed30a", 0, 0),
        ("the job's submit", HS_PT(0x00B45E04), 135, "bfb89bd4529aa1d3", 0, 0),
        ("the lists' wait", HS_PT(0x00B47550), 34, "3ee433ae46e70bca", 0, 0),
        ("the lists' unlink", HS_PT(0x00B47614), 14, "075a7eadab479396", 0, 0),
    ],
}
NAME = {"geo": "geometry in place (HS_GEO)", "late": "the later wait (HS_ANIM_LATE)"}
MEM = set(range(32, 56)) | {58, 62}


def reader(path):
    d = open(path, "rb").read(); ph, = struct.unpack_from(">Q", d, 0x20); n, = struct.unpack_from(">H", d, 0x38); seg = []
    for i in range(n):
        t, _f, off, va, _p, fs, _m, _a = struct.unpack_from(">IIQQQQQQ", d, ph + i * 56)
        if t == 1 and fs: seg.append((va, off, fs))

    def words(va, k):
        for v, o, f in seg:
            if v <= va and va + 4 * k <= v + f: return list(struct.unpack_from(">%dI" % k, d, o + va - v))
        return []
    return words


def left(ws):
    """The words with what moves between editions left out. A data address is `lis rX` (or addis rX,r2) and a use of rX."""
    hi, out = set(), []
    for w in ws:
        op, rt, ra, m = w >> 26, (w >> 21) & 31, (w >> 16) & 31, w
        if op == 18: m = w & 0xFC000003
        elif op == 16: m = w & 0xFFFF0003
        elif op == 15 and ra in (0, 2): m = w & 0xFFFF0000
        elif op == 24 and rt in hi: m = w & 0xFFFF0000
        elif (op == 14 or op in MEM) and (ra == 2 or ra in hi): m = w & 0xFFFF0000
        if op == 15 and ra in (0, 2): hi.add(rt)
        elif op in (14, 32, 34, 40, 42, 58): hi.discard(rt)
        elif op in (16, 18) and w & 1: hi.clear()
        out.append(m)
    return out


def total(ws):
    return hashlib.sha256(struct.pack(">%dI" % len(ws), *left(ws))).hexdigest()[:16]


def look(words, feature):
    """[why not], empty if every point is there and the same"""
    bad = []
    for what, fn, n, want, at, off in POINTS[feature]:
        if fn & 3 or at & 3: bad.append("%s: the edition map has no place for it" % what); continue
        ws = words(fn, n)
        if len(ws) != n: bad.append("%s: no code at %08X" % (what, fn))
        elif at and at != fn + off: bad.append("%s: %08X is not %X after %08X" % (what, at, off, fn))
        elif total(ws) != want: bad.append("%s: the code at %08X is not the US edition's (%s, not %s)" % (what, fn, total(ws), want))
    return bad


def main():
    a = sys.argv[1:]
    if len(a) < 2: sys.exit(__doc__)
    d, elf = a[0], a[1]; words = reader(elf)
    if "--sums" in a:            # making the table: the US edition's sums
        for f, l in POINTS.items():
            for what, fn, n, _w, _at, _o in l: print(f, "%08X" % fn, n, total(words(fn, n)), what)
        return
    why = {f: look(words, f) for f in POINTS}; said = []
    want = ["--native", a[a.index("--native") + 1]] if "--native" in a else []

    def run(script, *args):
        r = subprocess.run([sys.executable, "-I", "-X", "utf8", os.path.join(HERE, script), *args], capture_output=True, text=True, encoding="utf-8")
        sys.stdout.write(r.stdout)
        said.append(r.stdout)
        return "" if r.returncode == 0 else "%s: %s" % (script, (r.stderr or r.stdout).strip().splitlines()[-1])
    native = os.path.exists(os.path.join(d, "pn_table.cpp"))
    if not why["geo"]:
        g = {w: p for w, p, *_ in POINTS["geo"]}
        e = run("geo_guard.py", d, "--look") or run("hook_lifted.py", d, "--override", *("0x%08X" % g[w] for w in ("the wait for a reference", "the release of a graphics buffer"))) or run("geo_guard.py", d)
        if e: why["geo"] = [e]
    if not why["late"]:
        e = run("native/late_points_pn.py", d, *want) if native else run("anim_late_points.py", d, "--look") or run("anim_late_points.py", d)
        if e: why["late"] = [e]
    for f, w in why.items():
        print("guard points, %s: %s" % (NAME[f], "%d places found, every one the same code as in the US edition" % len(POINTS[f]) if not w else
              "REFUSED in this edition, its switch will do nothing: %s%s" % (w[0], " (and %d more)" % (len(w) - 1) if len(w) > 1 else "")))
    note = "; ".join("%s: %s" % (NAME[f], w[0]) for f, w in why.items() if w)
    back = re.findall(r"late wait, read back: ([^\n\r]+)", "".join(said))
    counts = "later wait: %s; geometry in place: %s" % (
        "REFUSED, " + why["late"][0] if why["late"] else back[-1] if back else "old code only",
        "REFUSED, " + why["geo"][0] if why["geo"] else "%d of %d places" % (len(POINTS["geo"]), len(POINTS["geo"])))
    print("guard points, counts: " + counts)
    s = ("// Made by scripts/guard_points.py. 1: every point of the feature was found in this edition and is the US edition's code.\n"
         "extern \"C\" {\nextern const int hs_geo_points, hs_late_points; extern const char hs_guard_points_note[], hs_guard_counts[];\n"
         "const int hs_geo_points = %d, hs_late_points = %d;\nconst char hs_guard_points_note[] = %s;\nconst char hs_guard_counts[] = %s;\n}\n" % (not why["geo"], not why["late"], json.dumps(note), json.dumps(counts)))
    p = os.path.join(d, "hs_guard_points.cpp")
    if not os.path.exists(p) or open(p, newline="", encoding="utf-8").read() != s: open(p, "w", newline="", encoding="utf-8").write(s)


if __name__ == "__main__":
    main()
