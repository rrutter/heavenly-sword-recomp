#!/usr/bin/env python3
"""Carry the port from one game version (the base, US 1.00) to another edition of the same build.

    version_port.py map    BASE.elf BASE.functions.json NEW.elf NEW.functions.json OUT_map.json
    version_port.py mirror MAP.json OUT_DIR [--report FILE]
    version_port.py json   MAP.json BASE_version.json NEW_version_name.json
    version_port.py pack   MAP.json OUT_map.json      the same answers in a small file (the builder's copy)

The port names game code by the base EBOOT's addresses: hook lists, func_00XXXXXX overrides,
lr/case values, TOC-relative globals, the replay points' lifted lines and the PS5 link order.
Another edition of the same build (Europe BCES00078 = US rebuilt with a few region edits) has the
same functions in the same order, shifted by small inserts. `map` pairs every base function with
its twin (body equal once branch displacements and immediates are masked; moved functions are
paired by that key) and works out the data segment's shift and the new TOCs. Addresses and sizes
only: nothing of the game's bytes is written.

`mirror` writes a copy of port/, scripts/, ps5title/ and the version's builder data with every
base address token turned into the new edition's (0x00XXXXXX literals, func_/loc_ names), each
one checked: code sites must sit in a paired function, data sites in a shifted stretch whose bytes
agree. A site that cannot be checked stops the run. The report lists every change, file:line.
"""
import difflib, hashlib, json, os, re, shutil, struct, sys

TEXT = (0x10000, 0xE70000)
BASE_ID = "BCUS98132-1.00"          # the base version: its builder/data files are the ones translated


class Elf:
    def __init__(self, path):
        self.d = open(path, "rb").read()
        self.sha = hashlib.sha256(self.d).hexdigest()
        ph = struct.unpack_from(">Q", self.d, 0x20)[0]
        n = struct.unpack_from(">H", self.d, 0x38)[0]
        self.segs = []
        for i in range(n):
            t, _fl, off, va, _pa, fs, _ms, _al = struct.unpack_from(">IIQQQQQQ", self.d, ph + i * 56)
            if t == 1 and fs:
                self.segs.append((va, off, fs))

    def read(self, va, n):
        for v, o, f in self.segs:
            if v <= va < v + f:
                return self.d[o + va - v:o + va - v + min(n, v + f - va)]
        return b""

    def seg(self, va):
        return next(((v, f) for v, o, f in self.segs if v <= va < v + f), None)


IMM_OPS = {14, 15, 24, 25, 32, 34, 36, 38, 40, 42, 44, 48, 50, 52, 54, 58, 62}


def words(b):
    return list(struct.unpack(">%dI" % (len(b) // 4), b[:len(b) // 4 * 4]))


def masked(w):
    op = w >> 26
    if op == 18:
        return w & 0xFC000003
    if op == 16:
        return w & 0xFFFF0003
    if op in IMM_OPS:
        return w & 0xFFFF0000
    return w


def body_key(elf, s, e):
    m = [masked(w) for w in words(elf.read(s, e - s))]
    return (e - s, hashlib.sha1(struct.pack(">%dI" % len(m), *m)).hexdigest()[:20])


def diff_kinds(a, b):
    """What differs between two paired bodies: branch displacements, r2 (TOC) offsets, lis/addi
    address halves, anything else (struct offsets, constants: worth a look in hooked code)."""
    k = {"branch": 0, "toc": 0, "addr": 0, "other": 0}
    for x, y in zip(words(a), words(b)):
        if x == y:
            continue
        op = x >> 26
        if op in (16, 18):
            k["branch"] += 1
        elif op in IMM_OPS and ((x >> 16) & 31) == 2:
            k["toc"] += 1
        elif op in (14, 15, 24, 25):
            k["addr"] += 1
        else:
            k["other"] += 1
    return k


def funcs(p):
    return sorted((int(f["start"], 16), int(f["end"], 16)) for f in json.load(open(p)))


def cmd_map(base_elf, base_f, new_elf, new_f, out):
    A, B = Elf(base_elf), Elf(new_elf)
    U, E = funcs(base_f), funcs(new_f)
    KU = [body_key(A, s, e) for s, e in U]
    KE = [body_key(B, s, e) for s, e in E]
    pairs, similar, left_u, left_e = {}, {}, [], []
    for tag, i1, i2, j1, j2 in difflib.SequenceMatcher(None, KU, KE, autojunk=False).get_opcodes():
        if tag == "equal":
            for k in range(i2 - i1):
                pairs[U[i1 + k][0]] = E[j1 + k][0]
        else:
            if tag == "replace" and i2 - i1 == j2 - j1:      # edited in place: same slot, body differs
                for k in range(i2 - i1):
                    similar[U[i1 + k][0]] = E[j1 + k][0]
            left_u += range(i1, i2)
            left_e += range(j1, j2)
    byk = {}
    for j in left_e:
        byk.setdefault(KE[j], []).append(j)
    changed = []
    for i in left_u:                         # moved functions: the same body elsewhere, once
        c = byk.get(KU[i], [])
        if c:                                # same body twice: pair them in order
            pairs[U[i][0]] = E[c.pop(0)][0]
        else:
            changed.append("%08X" % U[i][0])
    # data segment after the code (OPDs, TOCs, globals): the stretches that moved, by 64-byte blocks
    # compared with pointer-looking words masked
    (va1, f1), (_v, f1b) = A.seg(0xE80000), B.seg(0xE80000)
    SA, SB = A.read(va1, f1), B.read(va1, f1b)

    def mblk(b):
        return tuple(0 if 0x10000 <= w < 0xF50000 else w for w in words(b))
    shifts, prev = [], None
    for off in range(0, len(SA) - 64, 64):
        m = mblk(SA[off:off + 64])
        for d in ([prev] if prev is not None else []) + [0, 8, -8, 16, -16, 24, 32]:
            if 0 <= off + d and off + d + 64 <= len(SB) and mblk(SB[off + d:off + d + 64]) == m:
                if d != prev:
                    shifts.append([va1 + off, d])
                    prev = d
                break
    # TOCs: from paired OPDs (code pointer + TOC) in that segment
    def opds(S):
        o = {}
        for i in range(0, len(S) - 8, 4):
            c, t = struct.unpack_from(">II", S, i)
            if TEXT[0] <= c < TEXT[1] and va1 <= t < va1 + len(S):
                o[va1 + i] = (c, t)
        return o
    oa, ob = opds(SA), opds(SB)
    byc = {}
    for a, (c, t) in ob.items():
        byc.setdefault(c, []).append((a, t))
    tocs = {}
    for a, (c, t) in oa.items():
        for a2, t2 in byc.get(pairs.get(c, -1), []):
            if abs(a2 - a) < 0x100:
                tocs.setdefault("%08X" % t, {}).setdefault("%08X" % t2, 0)
                tocs["%08X" % t]["%08X" % t2] += 1
    tocs = {k: max(v, key=v.get) for k, v in tocs.items() if sum(v.values()) > 50}
    # TOC-switch stubs (addis r2,r2,H; addi r2,r2,L): the TOC distances the port writes as
    # "0xH0000u - 0xXu" (hs_animsplit.cpp) move with the TOCs; paired word by word in paired functions
    stub = {}
    for s0, e0 in U:
        if s0 not in pairs:
            continue
        wa, wb = words(A.read(s0, e0 - s0)), words(B.read(pairs[s0], e0 - s0))
        for k in range(len(wa) - 1):
            if wa[k] >> 16 == 0x3C42 and wa[k + 1] >> 16 == 0x3842 and wb[k] >> 16 == 0x3C42 and wb[k + 1] >> 16 == 0x3842:
                def full(h, l):
                    return ((h & 0xFFFF) << 16) + (l & 0xFFFF) - ((l & 0x8000) << 1)
                a2, b2 = full(wa[k], wa[k + 1]) & 0xFFFFFFFF, full(wb[k], wb[k + 1]) & 0xFFFFFFFF
                stub.setdefault("%08X" % a2, {}).setdefault("%08X" % b2, 0)
                stub["%08X" % a2]["%08X" % b2] += 1
    stub_map = {k: max(v, key=v.get) for k, v in stub.items() if len(v) == 1}
    # call targets: the linker's TOC-switch stubs (/*tocstub:func_X*/) sit between functions and
    # are reordered between editions, so pair them (and any target the function list misplaces)
    # by the bl instructions that reach them, word by word in paired functions
    def bl_target(w, at):
        li = w & 0x03FFFFFC
        if li & 0x02000000:
            li -= 0x04000000
        return (at + li) & 0xFFFFFFFF
    calls = {}
    for s0, e0 in U:
        if s0 not in pairs:
            continue
        wa, wb = words(A.read(s0, e0 - s0)), words(B.read(pairs[s0], e0 - s0))
        for k in range(min(len(wa), len(wb))):
            x, y = wa[k], wb[k]
            if x >> 26 == 18 and x & 3 == 1 and y >> 26 == 18 and y & 3 == 1:
                ta, tb = bl_target(x, s0 + 4 * k), bl_target(y, pairs[s0] + 4 * k)
                calls.setdefault(ta, set()).add(tb)
    starts_u = {s for s, _ in U}
    stubs = {"%08X" % a: "%08X" % t for a, b in sorted(calls.items()) if len(b) == 1
             for t in b if a not in starts_u or pairs.get(a) != t}
    same_hi = []
    for v, o, f in A.segs:
        if v >= 0x10000000:
            b = B.read(v, f)
            same_hi.append(["%08X" % v, "%X" % f, len(b) == f])
    json.dump({"_about": "Address map from the base game version to another edition. Addresses only.",
               "base_sha256": A.sha, "new_sha256": B.sha,
               "funcs_base": [["%08X" % s, "%X" % (e - s)] for s, e in U],
               "pairs": {"%08X" % k: "%08X" % v for k, v in sorted(pairs.items())},
               "changed": changed,
               "similar": {"%08X" % k: "%08X" % v for k, v in sorted(similar.items()) if "%08X" % k in changed}, "data_shifts": [["%08X" % a, d] for a, d in shifts],
               "tocs": tocs, "toc_stubs": stub_map, "call_targets": stubs, "high_segments": same_hi}, open(out, "w"), indent=0)
    print("functions: base %d, new %d, paired %d, changed %d (%s)" % (
        len(U), len(E), len(pairs), len(changed), " ".join(changed[:12])))
    print("data shifts:", " ".join("%08X%+d" % (a, d) for a, d in shifts))
    print("TOCs:", tocs)
    print("TOC stub distances:", stub_map, "ambiguous:", [k for k, v in stub.items() if len(v) > 1])
    print("call targets mapped by their calls:", len(stubs),
          "ambiguous:", sum(1 for b in calls.values() if len(b) > 1))


class Map:
    def __init__(self, path, base_elf=None, new_elf=None):
        m = json.load(open(path))
        self.m = m
        self.pairs = {int(k, 16): int(v, 16) for k, v in m["pairs"].items()}
        self.similar = {int(k, 16): int(v, 16) for k, v in m.get("similar", {}).items()}
        self.loose = False   # True: a function edited in place still maps by its slot (link order only)
        self.fb = [(int(s, 16), int(s, 16) + int(n, 16)) for s, n in m["funcs_base"]]
        self.starts = [s for s, _ in self.fb]
        self.shifts = [(int(a, 16), d) for a, d in m["data_shifts"]]
        self.calls = {int(k, 16): int(v, 16) for k, v in m.get("call_targets", {}).items()}
        self.A = Elf(base_elf) if base_elf else None
        self.B = Elf(new_elf) if new_elf else None

    def func_of(self, v):
        import bisect
        i = bisect.bisect_right(self.starts, v) - 1
        if i >= 0 and self.fb[i][0] <= v < self.fb[i][1]:
            return self.fb[i]
        return None

    def tr(self, v):
        """(new value, note) or raises ValueError."""
        if v in self.calls:
            return self.calls[v], "code (call target)"
        if TEXT[0] <= v < TEXT[1]:
            f = self.func_of(v)
            if not f:
                raise ValueError("%08X is in no function" % v)
            if f[0] not in self.pairs and self.loose and f[0] in self.similar:
                return self.similar[f[0]] + (v - f[0]), "code, edited function (order only)"
            if f[0] not in self.pairs:
                raise ValueError("%08X is in func_%08X, which changed in this edition" % (v, f[0]))
            return self.pairs[f[0]] + (v - f[0]), "code"
        if 0xE80000 <= v < 0x10000000:
            d = None
            for a, dd in self.shifts:
                if a <= v:
                    d = dd
            if d is None:
                raise ValueError("%08X: no data shift known" % v)
            return v + d, "data%+d" % d
        return v, "same"


# Tokens that look like base addresses but are not (constants kept as they are).
NOT_ADDRESSES = {0x00010000, 0x00010203, 0x00800000, 0x007FFFFF}
TOKEN = re.compile(r"\b0x00([0-9A-Fa-f]{6})([uU]?)\b|(func|loc)_00([0-9A-F]{6})")
MIRROR_DIRS = {"port": {"ext", "cmake", "tests"}, "scripts": None, "ps5title": None}
MIRROR_SKIP_PORT = re.compile(r"^(build|ab_|pf_|recompiled$|analysis$|spu_extra$)")
TEXT_EXT = (".c", ".cpp", ".h", ".hpp", ".py", ".sh", ".cmake", ".txt", ".json", ".toml", ".cmd", ".ps1", ".md", ".inc")


STUBEXPR = re.compile(r"\b0x([0-9A-Fa-f]{1,4})0000u? - 0x([0-9A-Fa-f]{1,4})u?\b")


def translate_stubs(s, mp, where, log):
    def sub(m):
        v = ((int(m.group(1), 16) << 16) - int(m.group(2), 16)) & 0xFFFFFFFF
        nv = mp.m.get("toc_stubs", {}).get("%08X" % v)
        if not nv or int(nv, 16) == v:
            return m.group(0)
        nv = int(nv, 16)
        hi = (nv + 0x8000) >> 16 if nv & 0x8000 else nv >> 16
        lo = (hi << 16) - nv
        out = "0x%X0000u - 0x%Xu" % (hi, lo) if lo >= 0 else "0x%X0000u + 0x%Xu" % (hi, -lo)
        log.append("%s: TOC distance %s -> %s" % (where(m.start()), m.group(0), out))
        return out
    return STUBEXPR.sub(sub, s)


def translate_text(s, mp, where, log, bad):
    s = translate_stubs(s, mp, where, log)
    def sub(m):
        if m.group(1) is not None:
            v = int(m.group(1), 16)
            if v in NOT_ADDRESSES or not (TEXT[0] <= v < 0x10000000):
                return m.group(0)
            try:
                nv, note = mp.tr(v)
            except ValueError as e:
                bad.append("%s: %s" % (where(m.start()), e))
                return m.group(0)
            if nv == v:
                return m.group(0)
            h = m.group(1)
            nh = ("%06X" if h.upper() == h else "%06x") % nv
            log.append("%s: 0x00%s -> 0x00%s (%s)" % (where(m.start()), h, nh, note))
            return "0x00" + nh + m.group(2)
        v = int(m.group(4), 16)
        try:
            nv, note = mp.tr(v)
        except ValueError as e:
            bad.append("%s: %s" % (where(m.start()), e))
            return m.group(0)
        if nv == v:
            return m.group(0)
        log.append("%s: %s_00%s -> %s_00%06X" % (where(m.start()), m.group(3), m.group(4), m.group(3), nv))
        return "%s_00%06X" % (m.group(3), nv)
    return TOKEN.sub(sub, s)


def cmd_mirror(map_path, out, report=None, repo=None):
    repo = repo or os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    mp = Map(map_path)
    log, bad, n = [], [], 0
    for top in ("port", "scripts", "ps5title", "builder"):
        src_top = os.path.join(repo, top)
        for d, dn, fn in os.walk(src_top):
            rel_d = os.path.relpath(d, repo)
            if top == "port" and d == src_top:
                dn[:] = [x for x in dn if not MIRROR_SKIP_PORT.match(x)]
            dn[:] = [x for x in dn if x != "__pycache__"]
            os.makedirs(os.path.join(out, rel_d), exist_ok=True)
            if rel_d.replace("\\", "/") == "builder/data":   # the base edition's data only: another
                fn = [f for f in fn if f.startswith(BASE_ID)]  # edition's files already hold its addresses
            for f in fn:
                sp, dp = os.path.join(d, f), os.path.join(out, rel_d, f)
                if not f.lower().endswith(TEXT_EXT):
                    shutil.copy2(sp, dp)
                    continue
                raw = open(sp, "rb").read()
                s = raw.decode("utf-8", "surrogateescape")
                rel = os.path.join(rel_d, f).replace("\\", "/")

                def where(pos, s=s, rel=rel):
                    return "%s:%d" % (rel, s.count("\n", 0, pos) + 1)
                mp.loose = rel.endswith("-ps5-order.txt")
                t = translate_text(s, mp, where, log, bad)
                mp.loose = False
                with open(dp, "wb") as fo:
                    fo.write(t.encode("utf-8", "surrogateescape"))
                n += 1
    # the SDK's tools beside the mirrored scripts, as in the builder layout (src\ps3recomp\tools):
    # lift_pm.py, fmod_dct_gen.py and spu_dis_ls.py find them there. Game-independent: a plain
    # copy, not translated
    shutil.copytree(os.path.join(repo, "ps3recomp", "tools"), os.path.join(out, "ps3recomp", "tools"),
                    ignore=shutil.ignore_patterns("__pycache__"), dirs_exist_ok=True)
    txt = "\n".join(log) + "\n"
    if report:
        open(report, "w").write(txt + ("\nUNCHECKED:\n" + "\n".join(bad) + "\n" if bad else ""))
    print("mirror: %d text files, %d tokens changed, %d unresolved" % (n, len(log), len(bad)))
    for b in bad[:40]:
        print("  UNRESOLVED", b)
    return 1 if bad else 0


def cmd_json(map_path, base_json, out_json):
    mp = Map(map_path)
    s = open(base_json, encoding="utf-8").read()
    log, bad = [], []
    t = translate_text(s, mp, lambda p: "json:%d" % (s.count("\n", 0, p) + 1), log, bad)
    d = json.loads(t)
    d["eboot_elf_sha256"] = mp.m["new_sha256"]
    d["_about"] = d["_about"].replace("US disc 1.00", "another edition, carried from US 1.00 by scripts/version_port.py")
    d["base_version"] = os.path.basename(base_json)
    json.dump(d, open(out_json, "w", encoding="utf-8"), indent=1, ensure_ascii=False)
    print("json: %d tokens changed, %d unresolved" % (len(log), len(bad)))
    for b in bad:
        print("  UNRESOLVED", b)
    return 1 if bad else 0


def cmd_pack(map_path, out):
    """The same map, small: the base functions tile the code, so every stretch of consecutive paired
    functions that moved by one distance becomes one "function" in funcs_base/pairs (an address inside
    it moves by that distance, exactly as before); functions changed in this edition stay as they are
    (similar pairs them by slot), and call_targets keeps only the targets that stretch would not give.
    Map reads both forms alike; tr() answers every address the same."""
    m = json.load(open(map_path))
    full = Map(map_path)
    fb, pairs, changed = full.fb, full.pairs, set(full.similar) | {int(c, 16) for c in m["changed"]}
    blocks, cur = [], None
    for s, e in fb:
        if s in pairs and cur and cur[2] == pairs[s] - s and cur[1] == s:
            cur[1] = e
        elif s in pairs:
            cur = [s, e, pairs[s] - s]
            blocks.append(cur)
        else:
            cur = None
            blocks.append([s, e, None])
    out_m = dict(m)
    out_m["_about"] = m["_about"] + " Packed (version_port.py pack): stretches that moved together are one entry."
    out_m["funcs_base"] = [["%08X" % s, "%X" % (e - s)] for s, e, _ in blocks]
    out_m["pairs"] = {"%08X" % s: "%08X" % (s + d) for s, e, d in blocks if d is not None}
    packed = {}
    json.dump(out_m, open(out + ".tmp", "w"), indent=0)
    pm = Map(out + ".tmp")
    pm.calls = {}
    for k, v in m.get("call_targets", {}).items():
        try:
            same = pm.tr(int(k, 16))[0] == int(v, 16)
        except ValueError:
            same = False
        if not same:
            packed[k] = v
    out_m["call_targets"] = packed
    json.dump(out_m, open(out, "w"), indent=0)
    os.remove(out + ".tmp")
    # proof: every function start and end-4, every call target, the same answer from both
    pm = Map(out)
    probe = [a for s, e in fb for a in (s, e - 4)] + [int(k, 16) for k in m.get("call_targets", {})]
    diff = 0
    for a in probe:
        try:
            x = full.tr(a)[0]
        except ValueError:
            x = None
        try:
            y = pm.tr(a)[0]
        except ValueError:
            y = None
        diff += x != y
    print("pack: %d entries -> %d, call targets %d -> %d, %d bytes; %d probes, %d differ" % (
        len(fb), len(blocks), len(m.get("call_targets", {})), len(packed), os.path.getsize(out), len(probe), diff))
    return 1 if diff else 0


def main(a):
    if a[:1] == ["map"] and len(a) == 6:
        return cmd_map(*a[1:])
    if a[:1] == ["mirror"] and len(a) >= 3:
        rep = a[a.index("--report") + 1] if "--report" in a else None
        return cmd_mirror(a[1], a[2], rep)
    if a[:1] == ["json"] and len(a) == 4:
        return cmd_json(*a[1:])
    if a[:1] == ["pack"] and len(a) == 3:
        return cmd_pack(*a[1:])
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]) or 0)
