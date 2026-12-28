#!/usr/bin/env python3
"""Carry the port from one game version (the base, US 1.00) to another edition of the same build.

    version_port.py map    BASE.elf BASE.functions.json NEW.elf NEW.functions.json OUT_map.json
    version_port.py mirror MAP.json OUT_DIR [--report FILE] [--check BASE.elf NEW.elf]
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
        self.segs, self.msegs = [], []
        for i in range(n):
            t, _fl, off, va, _pa, fs, ms, _al = struct.unpack_from(">IIQQQQQQ", self.d, ph + i * 56)
            if t == 1 and fs:
                self.segs.append((va, off, fs))
                self.msegs.append((va, fs, ms))       # file part [va, va+fs), uninitialised up to va+ms

    def in_data(self, a):
        """'file' / 'bss' for an address in a data segment (0xE80000 up), else None."""
        for v, f, m in self.msegs:
            if v >= 0xE80000 and v <= a < v + m:
                return "file" if a < v + f else "bss"
        return None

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
    return sorted((int(f["start"], 16), int(f["end"], 16)) for f in json.load(open(p, encoding="utf-8")))


def funcinfo(p):
    """start -> (toc, opd) from ppu_loader's function list (0 where absent)."""
    return {int(f["start"], 16): (int(f.get("toc", "0"), 16), int(f.get("opd", "0"), 16)) for f in json.load(open(p, encoding="utf-8"))}


def is_ptr(w):
    return 0x10000 <= w < 0xF60000 or 0x10000000 <= w < 0x10400000


def mblock(b):
    """A data block with its pointer-looking words masked (they move with the code and data)."""
    return tuple(0 if is_ptr(w) else w for w in words(b))


def distinct(mb):
    """A block that says where it is: two or more different non-zero words after masking."""
    nz = [w for w in mb if w]
    return len(nz) >= 2 and len(set(mb)) >= 2


D_BASE = {14, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 58, 62}


def code_anchors(A, B, U, pairs, fa, fb):
    """(base address, new address) of every data address two paired functions build the same way: lis/addis
    + D-form, or r2 (TOC) + D-form, word by word (paired bodies are equal once immediates are masked)."""
    out = []
    for s0, e0 in U:
        if s0 not in pairs:
            continue
        s1 = pairs[s0]
        ta, tb = fa.get(s0, (0, 0))[0], fb.get(s1, (0, 0))[0]
        wa, wb = words(A.read(s0, e0 - s0)), words(B.read(s1, e0 - s0))
        ha, hb = {}, {}
        for x, y in zip(wa, wb):
            op = x >> 26
            if op != y >> 26:
                ha.clear()
                hb.clear()
                continue
            if op == 15:                                  # addis rD, rA, imm
                d, ra = (x >> 21) & 31, (x >> 16) & 31
                ix, iy = (x & 0xFFFF) << 16, (y & 0xFFFF) << 16
                if ra == 0:
                    ha[d], hb[d] = ix, iy
                elif ra == 2 and ta and tb:
                    ha[d], hb[d] = (ta + ix) & 0xFFFFFFFF, (tb + iy) & 0xFFFFFFFF
                else:
                    ha.pop(d, None)
                    hb.pop(d, None)
                continue
            if op not in D_BASE and op != 24:
                continue
            if op == 24:                                   # ori rA, rS, uimm (lis + ori)
                ra = (x >> 21) & 31
                if ra not in ha:
                    continue
                va, vb = ha[ra] | (x & 0xFFFF), hb[ra] | (y & 0xFFFF)
            else:
                ra = (x >> 16) & 31
                ox, oy = x & 0xFFFF, y & 0xFFFF
                if op in (58, 62):
                    ox, oy = ox & ~3, oy & ~3
                ox, oy = ox - ((ox & 0x8000) << 1), oy - ((oy & 0x8000) << 1)
                if ra == 2 and ta and tb:
                    va, vb = (ta + ox) & 0xFFFFFFFF, (tb + oy) & 0xFFFFFFFF
                elif ra in ha and ra != 0:
                    va, vb = (ha[ra] + ox) & 0xFFFFFFFF, (hb[ra] + oy) & 0xFFFFFFFF
                else:
                    continue
            if A.in_data(va) and B.in_data(vb):
                out.append((va, vb))
    return out


def vote(pairs_):
    """One target per base address: the one most of its anchors give, if more than half of them agree.
    Returns (sorted [(base, new)], {base: (votes for it, all votes)})."""
    from collections import Counter
    by = {}
    for a, b in pairs_:
        by.setdefault(a, Counter())[b] += 1
    out, votes = [], {}
    for a, c in by.items():
        b, n = c.most_common(1)[0]
        tot = sum(c.values())
        if n * 2 > tot:
            out.append((a, b))
            votes[a] = (n, tot)
    out.sort()
    return out, votes


def align_data(A, B, anchors, ptr=None):
    """[start, end, delta] ranges of the base edition's data that the new edition holds at start+delta.
    File-backed data: 16-byte blocks compared with pointer-looking words masked; a block is tried at the
    last good distance first, then at the distances of the nearest anchors. A block that says where it is
    (distinct) sets the distance; blank or repeating blocks only join a range when the good blocks on both
    sides agree. Uninitialised data (no bytes to compare): between two anchors that agree.
    ptr(p): where the new edition's copy of base pointer p must point (a code address in a paired function, a
    paired function descriptor), or None when unknown; a block whose pointers all land there says where it is.
    Returns (ranges, stats)."""
    import bisect

    def cmp(a, d):
        """None when the block at a does not match the new edition at a+d, else the number of pointers checked."""
        bb = B.read(a + d, 16)
        if len(bb) != 16:
            return None
        n = 0
        for x, y in zip(words(A.read(a, 16)), words(bb)):
            if is_ptr(x):
                t = ptr(x) if ptr else None
                if t is not None:
                    if y != t:
                        return None
                    n += 1
                elif not is_ptr(y):
                    return None
            elif x != y:
                return None
        return n
    anchors, votes = vote(anchors)
    keys = [a for a, _ in anchors]
    dl = [b - a for a, b in anchors]
    ranges, st = [], {"blocks": 0, "strong": 0, "joined": 0, "holes": 0}
    for va, fs, ms in A.msegs:
        if va < 0xE80000:
            continue
        res = []                                          # per block: (delta or None, strong)
        prev = None
        for off in range(0, fs - fs % 16, 16):
            a = va + off
            ma = mblock(A.read(a, 16))
            cands = [] if prev is None else [prev]
            i = bisect.bisect_left(keys, a)
            for j in sorted(range(max(0, i - 4), min(len(keys), i + 4)), key=lambda j: abs(keys[j] - a)):
                if dl[j] not in cands:
                    cands.append(dl[j])
            if 0 not in cands:
                cands.append(0)
            strong, hit = distinct(ma), None
            for d in cands:
                c = cmp(a, d)
                if c is not None:
                    hit = d
                    strong = strong or c > 0
                    break
            res.append((hit, strong and hit is not None))
            if strong and hit is not None:
                prev = hit
        st["blocks"] += len(res)
        n = len(res)
        nxt = [None] * n                                  # the next good block's distance
        last = None
        for k in range(n - 1, -1, -1):
            nxt[k] = last
            if res[k][1]:
                last = res[k][0]
        before, cur = None, None
        for k in range(n):
            hit, strong = res[k]
            a = va + k * 16
            if strong:
                d = before = hit
                st["strong"] += 1
            else:
                if before is not None and nxt[k] == before and cmp(a, before) is not None:
                    d = before
                    st["joined"] += 1
                else:
                    d = None
                    st["holes"] += 1
            if d is not None and cur and cur[1] == a and cur[2] == d:
                cur[1] = a + 16
            elif d is not None:
                cur = [a, a + 16, d]
                ranges.append(cur)
            else:
                cur = None
    # pointers held in the data that matched: a pointer into data on each side pairs up (globals reached only
    # through a pointer, e.g. in a TOC, get their anchors here)
    more = []
    for a0, a1, d in ranges:
        for k, (x, y) in enumerate(zip(words(A.read(a0, a1 - a0)), words(B.read(a0 + d, a1 - a0)))):
            if is_ptr(x) and is_ptr(y) and A.in_data(x) and B.in_data(y):
                more.append((x, y))
    st["pointer anchors"] = len(set(more))
    st["pointer pairs"] = more
    allanc, votes = vote(list(anchors) + more)
    for va, fs, ms in A.msegs:
        if va < 0xE80000:
            continue
        # uninitialised part: anchors that agree with their neighbour bound a range
        bss = [(a, b - a) for a, b in allanc if va + fs <= a < va + ms]
        bss_r = []
        for (a1, d1), (a2, d2) in zip(bss, bss[1:]):
            if d1 == d2:
                if bss_r and bss_r[-1][1] >= a1 and bss_r[-1][2] == d1:
                    bss_r[-1][1] = max(bss_r[-1][1], a2 + 4)
                else:
                    bss_r.append([a1, a2 + 4, d1])
        for a1, d1 in bss:                # an anchor alone: its own word, only on a clear vote (3 or more, 3/4 agree)
            n, tot = votes[a1]
            if n >= 3 and n * 4 >= tot * 3 and not any(r[0] <= a1 < r[1] for r in bss_r):
                bss_r.append([a1, a1 + 4, d1])
        ranges += bss_r
    ranges.sort()
    return ranges, st


def spu_objects(A, B):
    """SPU job modules and SPU ELF images in both EBOOTs: (names {base name: new name} for modules that
    changed but pair up, points [(base EA, new EA)] for every paired object)."""
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "ps3recomp", "tools"))
    import lift_jobmods as lj

    def mods(e):
        out = []
        for ea, raw in lj.find_engine_modules(e.d):
            eo = struct.unpack_from(">I", raw, 0x10)[0]
            out.append((ea, "%s_e%04X" % (hashlib.sha1(raw).hexdigest()[:12], eo), raw))
        return out

    def elfs(e):
        out = []
        for m in re.finditer(b"\x7fELF\x01\x02\x01", e.d):
            o = m.start()
            if e.d[o + 18:o + 20] != b"\x00\x17":
                continue
            phoff, shoff = struct.unpack_from(">II", e.d, o + 0x1C)
            phnum, shentsize, shnum = struct.unpack_from(">HHH", e.d, o + 0x2C)
            end = shoff + shnum * shentsize
            for i in range(phnum):
                _t, off, _v, _p, fsz = struct.unpack_from(">IIIII", e.d, o + phoff + i * 32)
                end = max(end, off + fsz)
            ea = next((v + o - fo for v, fo, f in e.segs if fo <= o < fo + f), None)
            out.append((ea, "spu_" + hashlib.sha256(e.d[o:o + end]).hexdigest()[:8], e.d[o:o + end]))
        return out
    names, points = {}, []
    for kind, la, lb in (("module", mods(A), mods(B)), ("SPU program", elfs(A), elfs(B))):
        bn = {n: ea for ea, n, _ in lb}
        an = {n for _, n, _ in la}
        left_b = [x for x in lb if x[1] not in an]
        for ea, n, raw in la:
            if n in bn:
                points.append((ea, bn[n]))
                continue
            c = [x for x in left_b if abs(len(x[2]) - len(raw)) < 1024]
            if len(c) != 1:
                print("  %s %s: no single twin in the new edition" % (kind, n))
                continue
            r = difflib.SequenceMatcher(None, words(raw), words(c[0][2]), autojunk=False).ratio()
            if r < 0.9:
                print("  %s %s: twin %s only %.3f the same: not paired" % (kind, n, c[0][1], r))
                continue
            points.append((ea, c[0][0]))
            if kind == "module":
                names[n] = c[0][1]
            print("  %s %s -> %s changed (%.3f of its words the same); %s" % (
                kind, n, c[0][1], r, "its name follows" if kind == "module" else
                "its name does NOT follow (its local-store addresses differ)"))
    return names, points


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
    # TOCs again, from the function list's own toc fields (paired functions): pairs TOCs that moved by kilobytes
    fa, fb = funcinfo(base_f), funcinfo(new_f)
    tv = {}
    for s0, e0 in U:
        if s0 in pairs and fa.get(s0, (0, 0))[0] and fb.get(pairs[s0], (0, 0))[0]:
            t1, t2 = fa[s0][0], fb[pairs[s0]][0]
            tv.setdefault(t1, {}).setdefault(t2, 0)
            tv[t1][t2] += 1
    tocs2 = {"%08X" % k: "%08X" % max(v, key=v.get) for k, v in tv.items() if sum(v.values()) > 50}
    for k, v in tocs.items():
        if tocs2.get(k) != v:
            print("TOC pairs disagree at %s: OPD vote %s, function list %s" % (k, v, tocs2.get(k)))
    tocs = tocs2
    # TOC-switch stub distances from the TOC pairs (every pair of TOCs), checked against the word pairing above
    tl = sorted((int(k, 16), int(v, 16)) for k, v in tocs.items())
    stub2 = {}
    for t1, n1 in tl:
        for t2, n2 in tl:
            if t1 != t2:
                stub2["%08X" % ((t2 - t1) & 0xFFFFFFFF)] = "%08X" % ((n2 - n1) & 0xFFFFFFFF)
    for k, v in stub_map.items():
        if k in stub2 and stub2[k] != v:
            print("TOC stub distance %s: word pairing says %s, the TOC pairs say %s (TOC pairs kept)" % (k, v, stub2[k]))
    stub_map = stub2
    # the TOC each base function runs with (runs of consecutive functions): TOC-relative offsets in lifted lines
    toc_ranges = []
    for s0, e0 in U:
        t = fa.get(s0, (0, 0))[0]
        if toc_ranges and toc_ranges[-1][2] == t and toc_ranges[-1][1] == s0:
            toc_ranges[-1][1] = e0
        else:
            toc_ranges.append([s0, e0, t])
    # data: anchors (paired OPDs, TOCs, paired SPU objects, data addresses paired code builds), then the aligner
    print("SPU objects:")
    names, points = spu_objects(A, B)
    anchors = [(fa[s0][1], fb[pairs[s0]][1]) for s0, _ in U
               if s0 in pairs and fa.get(s0, (0, 0))[1] and fb.get(pairs[s0], (0, 0))[1]]
    anchors += [(int(k, 16), int(v, 16)) for k, v in tocs.items()]
    anchors += points
    anchors += code_anchors(A, B, U, pairs, fa, fb)
    anchors = [(a, b) for a, b in anchors if A.in_data(a) and B.in_data(b)]
    import bisect
    ustarts = [s0 for s0, _ in U]
    opdmap = {fa[s0][1]: fb[pairs[s0]][1] for s0, _ in U
              if s0 in pairs and fa.get(s0, (0, 0))[1] and fb.get(pairs[s0], (0, 0))[1]}

    def ptr_tr(q):
        if TEXT[0] <= q < TEXT[1]:
            i = bisect.bisect_right(ustarts, q) - 1
            if i >= 0 and U[i][0] <= q < U[i][1] and U[i][0] in pairs:
                return pairs[U[i][0]] + q - U[i][0]
            return None
        return opdmap.get(q)
    ranges, ast = align_data(A, B, anchors, ptr_tr)
    # second pass: pointers found in the data that matched anchor the data they point to (vtables, tables)
    anchors = anchors + ast["pointer pairs"]
    ranges, ast = align_data(A, B, anchors, ptr_tr)
    import bisect
    rs = [r[0] for r in ranges]
    disagree = 0
    for a, b in set(anchors):
        i = bisect.bisect_right(rs, a) - 1
        if i >= 0 and ranges[i][0] <= a < ranges[i][1] and a + ranges[i][2] != b:
            disagree += 1
    print("data: %d anchors (+%d pointers), %d blocks (%d set the distance, %d joined, %d holes), %d ranges, "
          "%d anchors disagree" % (len(set(anchors)), ast["pointer anchors"], ast["blocks"], ast["strong"],
                                   ast["joined"], ast["holes"], len(ranges), disagree))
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
               "tocs": tocs, "toc_stubs": stub_map, "call_targets": stubs, "high_segments": same_hi,
               "data_ranges": [["%08X" % a, "%X" % (b - a), d] for a, b, d in ranges],
               "points": {"%08X" % a: "%08X" % b for a, b in sorted(set(points))},
               "names": names,
               "toc_ranges": [["%08X" % a, "%X" % (b - a), "%08X" % t] for a, b, t in toc_ranges]}, open(out, "w", encoding="utf-8"), indent=0)
    print("functions: base %d, new %d, paired %d, changed %d (%s)" % (
        len(U), len(E), len(pairs), len(changed), " ".join(changed[:12])))
    print("data shifts:", " ".join("%08X%+d" % (a, d) for a, d in shifts))
    print("TOCs:", tocs)
    print("TOC stub distances:", stub_map, "ambiguous:", [k for k, v in stub.items() if len(v) > 1])
    print("call targets mapped by their calls:", len(stubs),
          "ambiguous:", sum(1 for b in calls.values() if len(b) > 1))


class Map:
    def __init__(self, path, base_elf=None, new_elf=None):
        m = json.load(open(path, encoding="utf-8"))
        self.m = m
        self.pairs = {int(k, 16): int(v, 16) for k, v in m["pairs"].items()}
        self.similar = {int(k, 16): int(v, 16) for k, v in m.get("similar", {}).items()}
        self.loose = False   # True: a function edited in place still maps by its slot (link order only)
        self.fb = [(int(s, 16), int(s, 16) + int(n, 16)) for s, n in m["funcs_base"]]
        self.starts = [s for s, _ in self.fb]
        self.shifts = [(int(a, 16), d) for a, d in m["data_shifts"]]
        self.calls = {int(k, 16): int(v, 16) for k, v in m.get("call_targets", {}).items()}
        self.points = {int(k, 16): int(v, 16) for k, v in m.get("points", {}).items()}
        self.names = m.get("names", {})
        self.ranges = sorted((int(a, 16), int(a, 16) + int(n, 16), d) for a, n, d in m.get("data_ranges", []))
        self.rstarts = [r[0] for r in self.ranges]
        self.toc_ranges = sorted((int(a, 16), int(a, 16) + int(n, 16), int(t, 16)) for a, n, t in m.get("toc_ranges", []))
        self.tocs = {int(k, 16): int(v, 16) for k, v in m.get("tocs", {}).items()}
        self.A = Elf(base_elf) if base_elf else None
        self.B = Elf(new_elf) if new_elf else None

    def toc_of(self, f):
        """The TOC base function f runs with, or None."""
        import bisect
        i = bisect.bisect_right([r[0] for r in self.toc_ranges], f) - 1
        if i >= 0 and self.toc_ranges[i][0] <= f < self.toc_ranges[i][1] and self.toc_ranges[i][2]:
            return self.toc_ranges[i][2]
        return None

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
        if v in self.points:
            return self.points[v], "object"
        if TEXT[0] <= v < TEXT[1]:
            f = self.func_of(v)
            if not f:
                raise ValueError("%08X is in no function" % v)
            if f[0] not in self.pairs and self.loose and f[0] in self.similar:
                return self.similar[f[0]] + (v - f[0]), "code, edited function (order only)"
            if f[0] not in self.pairs:
                raise ValueError("%08X is in func_%08X, which changed in this edition" % (v, f[0]))
            return self.pairs[f[0]] + (v - f[0]), "code"
        if self.ranges and v >= 0xE80000:
            import bisect
            i = bisect.bisect_right(self.rstarts, v) - 1
            if i < 0 or not self.ranges[i][0] <= v < self.ranges[i][1]:
                raise ValueError("%08X: data the map could not place in this edition" % v)
            d = self.ranges[i][2]
            if self.A and self.B and self.A.in_data(v) == "file":      # the bytes there must agree
                a0 = v & ~3
                wa, wb = self.A.read(a0 - 8, 24), self.B.read(a0 - 8 + d, 24)
                if len(wa) != 24 or mblock(wa) != mblock(wb):
                    raise ValueError("%08X -> %08X: the bytes around it differ" % (v, v + d))
            return v + d, "data%+d" % d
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
NOT_ADDRESSES = {0x00010000, 0x00010203, 0x00800000, 0x007FFFFF, 0x00100000,
                 0x10000000, 0x10010000, 0x10111213, 0x103D0000,
                 0x00FFF000, 0x00010001}                       # a CR mask (hs_pn.cpp), a multiplier (hs_pn_junk.cpp)
# HS_PT(0x00XXXXXX) (port/ext/hs_points.h, scripts/guard_points.py): a point an optional feature needs. Where the map cannot place it, it
# becomes a number no address can be (odd, a different one each time) and the mirror goes on: the feature is then refused, by name, when
# the points are checked (guard_points.py) and in the program. Everything else that cannot be placed stops the mirror, as before.
POINT = "HS_PT("
TOKEN = re.compile(r"\b0x00([0-9A-Fa-f]{6})([uU]?)\b|(func|loc)_00([0-9A-F]{6})|\b0x(10[0-3][0-9A-Fa-f]{5})([uU]?)\b")
MIRROR_DIRS = {"port": {"ext", "cmake", "tests"}, "scripts": None, "ps5title": None}
MIRROR_SKIP_PORT = re.compile(r"^(build|ab_|pf_|recompiled$|analysis$|spu_extra$)")
# not for another edition's tree: lab tools whose points only the US game has, and the native lists by address (each edition has its own)
MIRROR_SKIP_FILE = re.compile(r"^scripts/(fight_points\.py|native/[^/]*\.txt)$")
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


def translate_names(s, mp, where, log):
    """SPU job modules that changed but pair up: their names (hash_eNNNN, and the bare hash)."""
    for old, new in mp.names.items():
        for o, n in ((old, new), (old.split("_")[0], new.split("_")[0])):
            pat = re.compile(r"(?<![0-9A-Fa-f])%s(?![0-9A-Fa-f])" % re.escape(o))
            for m in pat.finditer(s):
                log.append("%s: %s -> %s (SPU module)" % (where(m.start()), o, n))
            s = pat.sub(n, s)
    return s


TOCOFF = re.compile(r"ctx->gpr\[2\] \+ (-?)0x([0-9A-Fa-f]+)\b")
ENTRY = re.compile(r"\(0x00([0-9A-Fa-f]{6}), \[")


def translate_tocoff(s, mp, where, log, bad):
    """A lifted line's TOC-relative offset (ctx->gpr[2] + 0xN) inside an entry (0x00XXXXXX, [ ...: the
    entry's function's TOC + N is a data address; placed in the new edition, less the paired TOC."""
    if "gpr[2] + " not in s or not mp.toc_ranges:      # a map made before TOC offsets were followed: as before
        return s
    entries = [(m.start(), int(m.group(1), 16)) for m in ENTRY.finditer(s)]

    def sub(m):
        f = next((fn for at, fn in reversed(entries) if at < m.start()), None)
        off = int(m.group(2), 16) * (-1 if m.group(1) else 1)
        t = mp.toc_of(f) if f is not None else None
        if t is None or t not in mp.tocs:
            bad.append("%s: TOC offset %s with no function TOC known" % (where(m.start()), m.group(0)))
            return m.group(0)
        try:
            na, note = mp.tr((t + off) & 0xFFFFFFFF)
        except ValueError as e:
            bad.append("%s: TOC offset %s: %s" % (where(m.start()), m.group(0), e))
            return m.group(0)
        no = na - mp.tocs[t]
        if no == off:
            return m.group(0)
        if not -0x8000 <= no < 0x8000:
            bad.append("%s: TOC offset %s -> %d does not fit" % (where(m.start()), m.group(0), no))
            return m.group(0)
        new = "ctx->gpr[2] + %s0x%X" % ("-" if no < 0 else "", abs(no))
        log.append("%s: TOC offset %s -> %s (func_%08X)" % (where(m.start()), m.group(0), new, f))
        return new
    return TOCOFF.sub(sub, s)


def translate_text(s, mp, where, log, bad):
    def no_place(m, e):
        if s[max(0, m.start() - len(POINT)):m.start()] != POINT:
            bad.append("%s: %s" % (where(m.start()), e))
            return m.group(0)
        mp.refused = getattr(mp, "refused", 0) + 1
        log.append("%s: POINT NOT IN THIS EDITION: %s" % (where(m.start()), e))
        return "0x%08X%s" % (2 * mp.refused + 1, m.group(2))
    s = translate_names(s, mp, where, log)
    s = translate_tocoff(s, mp, where, log, bad)
    s = translate_stubs(s, mp, where, log)
    def sub(m):
        if m.group(5) is not None:                         # 0x10xxxxxx: the high data segments
            v = int(m.group(5), 16)
            if v in NOT_ADDRESSES or not mp.ranges:
                return m.group(0)
            try:
                nv, note = mp.tr(v)
            except ValueError as e:
                bad.append("%s: %s" % (where(m.start()), e))
                return m.group(0)
            if nv == v:
                return m.group(0)
            h = m.group(5)
            nh = ("%08X" if h.upper() == h else "%08x") % nv
            log.append("%s: 0x%s -> 0x%s (%s)" % (where(m.start()), h, nh, note))
            return "0x" + nh + m.group(6)
        if m.group(1) is not None:
            v = int(m.group(1), 16)
            if v in NOT_ADDRESSES or not (TEXT[0] <= v < 0x10000000):
                return m.group(0)
            try:
                nv, note = mp.tr(v)
            except ValueError as e:
                return no_place(m, e)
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


def cmd_mirror(map_path, out, report=None, repo=None, check=None):
    repo = repo or os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    mp = Map(map_path, *(check or (None, None)))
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
                fn = [f for f in fn if f.startswith(BASE_ID) and not f.endswith("-native.json")]  # edition's files already hold its addresses
            for f in fn:
                if MIRROR_SKIP_FILE.match(rel_d.replace("\\", "/") + "/" + f):
                    continue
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
                if mp.loose:                                # a speed hint: a line that cannot be placed is dropped
                    keep = []
                    for i, ln in enumerate(s.split("\n")):
                        b2 = []
                        t2 = translate_text(ln, mp, lambda p, i=i, rel=rel: "%s:%d" % (rel, i + 1), log, b2)
                        if b2:
                            log.append("%s:%d: order hint dropped (%s)" % (rel, i + 1, b2[0].split(": ", 1)[1]))
                        else:
                            keep.append(t2)
                    t = "\n".join(keep)
                else:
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
        open(report, "w", encoding="utf-8").write(txt + ("\nUNCHECKED:\n" + "\n".join(bad) + "\n" if bad else ""))
    print("mirror: %d text files, %d tokens changed, %d unresolved" % (n, len(log), len(bad)))
    for x in log:
        if "POINT NOT IN THIS EDITION" in x:
            print("  " + x)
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
    m = json.load(open(map_path, encoding="utf-8"))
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
    json.dump(out_m, open(out + ".tmp", "w", encoding="utf-8"), indent=0)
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
    json.dump(out_m, open(out, "w", encoding="utf-8"), indent=0)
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
        chk = a[a.index("--check") + 1:a.index("--check") + 3] if "--check" in a else None
        return cmd_mirror(a[1], a[2], rep, check=chk)
    if a[:1] == ["json"] and len(a) == 4:
        return cmd_json(*a[1:])
    if a[:1] == ["pack"] and len(a) == 3:
        return cmd_pack(*a[1:])
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]) or 0)
