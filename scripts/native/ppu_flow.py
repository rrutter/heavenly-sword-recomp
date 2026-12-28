"""ppu_flow.py: which registers a lifted function really passes, returns and preserves.

Per function (local(f)):
  A forward pass follows three kinds of known values through registers and the function's own stack slots: the value a
  register had on entry (E), an address relative to the entry stack pointer (S) and a constant (K). It proves which
  registers are given back unchanged, and finds the saves: a store of an entry value into the function's own frame.
Whole program (solve()):
  REF[f]   registers whose entry value f (or what it calls) may read        REFC/REFP split is made by the generator
  MOD[f]   registers f may leave changed
  LIVE[f]  registers some caller of f may read afterwards
A function whose address is taken can be reached by any indirect call; the indirect call sites and those functions are
joined through two program-wide sets (IREF, ILIVE).
Assumed, as the lifted build's own check (HS_NV_CHECK, 0 violations) showed: a call made through a pointer, a system
call and a library call give back the registers the PowerPC ABI makes callee-saved.
"""
import re
from ppu_ir import BIT, NAMES, TOK, names, bits, ALL
NV = bits(['G1', 'G2', 'G13'] + ['G%d' % i for i in range(14, 32)] + ['F%d' % i for i in range(14, 32)] + ['V%d' % i for i in range(20, 32)] + ['C3', 'C4', 'C5'])
VOL = ALL & ~NV
SPS = BIT['G1']
R_ST = re.compile(r'^vm_write(8|16|32|64)\((G\d+) \+ (-?0x[0-9A-F]+|G\d+), (.*)\);$')
R_LD = re.compile(r'^(G\d+) = vm_read(8|16|32|64)\((G\d+) \+ (-?0x[0-9A-F]+|G\d+)\);$')
R_STDU = re.compile(r'^vm_write64\(G1 \+ (-?0x[0-9A-F]+), G1\); G1 \+= (-?0x[0-9A-F]+);$')
R_ADDI = re.compile(r'^(G\d+) = (G\d+) \+ \(int64_t\)\((-?(?:0x[0-9A-Fa-f]+|\d+))\);$')
R_ADDIS = re.compile(r'^(G\d+) = (G\d+) \+ \(int64_t\)\(int32_t\)\(\(uint32_t\)(0x[0-9A-F]+) << 16\);$')
R_LI = re.compile(r'^(G\d+) = \(int64_t\)\(int32_t\)\((-?(?:0x[0-9A-Fa-f]+|\d+))\);$')
R_MR = re.compile(r'^(G\d+) = (G\d+) \| (G\d+);$')
R_CLR = re.compile(r'^(G\d+) = ppc_rldicl\((G\d+), 0, 32\);$')
R_MVLR = re.compile(r'^(G\d+|LR) = (LR|G\d+);$')
R_STFD = re.compile(r'^\{ uint64_t tmp; memcpy\(&tmp, &(F\d+), 8\); vm_write64\((G\d+) \+ (-?0x[0-9A-F]+), tmp\); \}$')
R_LFD = re.compile(r'^\{ uint64_t tmp = vm_read64\((G\d+) \+ (-?0x[0-9A-F]+)\); memcpy\(&(F\d+), &tmp, 8\); \}$')
R_STV = re.compile(r"^\{ uint64_t ea = \(\(?(G\d+)(?: \+ (G\d+)\))?\) & ~0xFULL; vm_raw_st16\(ea, &(V\d+)\); \}$")
R_LDV = re.compile(r"^\{ uint64_t ea = \(\(?(G\d+)(?: \+ (G\d+)\))?\) & ~0xFULL; vm_raw_ld16\(&(V\d+), ea\); \}$")
R_MFCR = re.compile(r'^(G\d+) = \(uint32_t\)\((?:\(C\d << \d+\)(?: \| )?)+\);$')
R_RLW = re.compile(r'^G\d+ = ppc_rlw64\((G\d+), (\d+), (\d+), (\d+), 0, 0\);$')
R_MTCR = re.compile(r'^\{ uint32_t _t = \(uint32_t\)(G\d+); (.*) \}$')

# x ^ x and x == x compares: the value does not depend on the register
R_XSELF = re.compile(r'^(?:(G\d+) = (G\d+) \^ \2;|\{ .*\ba ?= ?\((?:const )?uint\d+_t\*\)&(V\d+); .*\bb ?= ?\((?:const )?uint\d+_t\*\)&\3; .*(?:a\[\w\] ?\^ ?b\[\w\]|\(?a\[\w\] ?== ?b\[\w\]\)?).*\})$')
G2B = BIT['G2']
class Block:
    __slots__ = ('ops', 'succ', 'gen', 'kill')
def blocks(ops):
    lead = {0}; lab = {}
    for i, o in enumerate(ops):
        if o[0] == 'label': lab[o[1]] = i; lead.add(i)
        elif o[0] in ('br', 'ret', 'tail', 'itail', 'sw'): lead.add(i + 1)
    lead = sorted(x for x in lead if x < len(ops)); at = {s: k for k, s in enumerate(lead)}; out = []
    for k, s in enumerate(lead):
        e = lead[k + 1] if k + 1 < len(lead) else len(ops); b = Block(); b.ops = list(range(s, e)); b.succ = []; o = ops[e - 1]
        if o[0] == 'br':
            b.succ.append(at[lab[o[4]]])
            if o[1] and e in at: b.succ.append(at[e])
        elif o[0] == 'sw': b.succ += [at[lab[t]] for _, t in o[4]]
        elif o[0] in ('ret', 'tail', 'itail'):
            if o[1] and e in at: b.succ.append(at[e])
        elif e in at: b.succ.append(at[e])
        out.append(b)
    return out

def num(s): return int(s, 0)

def local(f, toc=None):
    """-> dict(bl=blocks, drop=set of op indexes that only save or restore, keepnv=registers proved given back,
              spdelta={op index of a tail/ret: G1's offset}, badsp=bool)"""
    ops = f.ops; bl = blocks(ops); ins = [None] * len(bl)
    if not ops: return dict(bl=bl, drop=set(), changed=0, saves={}, spd={}, tocat={}, badsp=False)
    init = {('r', n): ('E', n) for n in NAMES}; init[('r', 'G1')] = ('S', 0); init[('r', 'G2')] = ('K', toc) if toc else ('E', 'G2'); tocat = {}
    ins[0] = init; work = [0]; restores = {}; saves = {}; loads = {}; ends = []
    def run(b, st, rec):
        for i in bl[b].ops:
            k, t, u, d, x = ops[i]
            if rec is not None and (k not in ('stmt', 'label', 'cs', 'csr', 'br', 'sw') or u & G2B):
                a = st.get(('r', 'G2')); tocat[i] = a[1] if a and a[0] == 'K' else None
            if k == 'stmt':
                new = None; m = R_STDU.match(t)
                if m:
                    a = st.get(('r', 'G1'))
                    if a and a[0] == 'S': new = {'G1': ('S', a[1] + num(m.group(1)))}
                    st.pop(('r', 'G1'), None)
                    if new: st[('r', 'G1')] = new['G1']; st[('m', new['G1'][1])] = (a, 8)
                    continue
                m = R_ADDI.match(t)
                if m:
                    a = st.get(('r', m.group(2)))
                    if a and a[0] in 'SK': new = (m.group(1), (a[0], a[1] + num(m.group(3))))
                elif R_ADDIS.match(t):
                    m = R_ADDIS.match(t); a = st.get(('r', m.group(2))); v = num(m.group(3)) & 0xFFFF
                    if a and a[0] == 'K': new = (m.group(1), ('K', a[1] + ((v - 65536 if v & 0x8000 else v) << 16)))
                elif R_LI.match(t): m = R_LI.match(t); new = (m.group(1), ('K', num(m.group(2))))
                elif R_MR.match(t):
                    m = R_MR.match(t); a = st.get(('r', m.group(2)))
                    if m.group(2) == m.group(3) and a: new = (m.group(1), a)
                elif R_CLR.match(t):
                    m = R_CLR.match(t); a = st.get(('r', m.group(2)))
                    if a and a[0] == 'S': new = (m.group(1), a)
                elif R_MVLR.match(t):
                    m = R_MVLR.match(t); a = st.get(('r', m.group(2)))
                    if a: new = (m.group(1), a)
                elif R_MFCR.match(t):
                    if all(st.get(('r', n)) == ('E', n) for n in names(u) if BIT[n] & NV): new = (R_MFCR.match(t).group(1), ('E', 'CR'))
                elif R_MTCR.match(t) and st.get(('r', R_MTCR.match(t).group(1))) == ('E', 'CR'):
                    for n in names(d): st[('r', n)] = ('E', n)
                    if rec is not None: rec.setdefault(i, 1)
                    continue
                else:
                    slot = val = None; w = 8
                    m = R_ST.match(t)
                    if m:
                        a = st.get(('r', m.group(2))); o = m.group(3); w = int(m.group(1)) // 8
                        o = num(o) if o[0] != 'G' else (st[('r', o)][1] if st.get(('r', o), 'x')[0] == 'K' else None)
                        if a and a[0] == 'S' and o is not None:
                            slot = a[1] + o; vv = m.group(4); val = st.get(('r', vv)) if vv in BIT else None
                    else:
                        m = R_STFD.match(t)
                        if m:
                            a = st.get(('r', m.group(2)))
                            if a and a[0] == 'S': slot = a[1] + num(m.group(3)); val = st.get(('r', m.group(1)))
                        else:
                            m = R_STV.match(t)
                            if m:
                                a = st.get(('r', m.group(1))); b2 = st.get(('r', m.group(2))) if m.group(2) else ('K', 0); w = 16
                                if a and b2 and b2[0] == 'S': a, b2 = b2, a
                                if a and b2 and a[0] == 'S' and b2[0] == 'K': slot = a[1] + b2[1]; val = st.get(('r', m.group(3)))
                    if slot is not None:
                        for q in [q for q in st if q[0] == 'm' and q[1] < slot + w and q[1] + st[q][1] > slot]: del st[q]
                        if val: st[('m', slot)] = (val, w)
                        if rec is not None and val and val[0] == 'E': saves[i] = (slot, w, val[1])
                        continue
                    m = R_LD.match(t); src = None
                    if m:
                        a = st.get(('r', m.group(3))); o = m.group(4); w = int(m.group(2)) // 8; dst = m.group(1)
                        o = num(o) if o[0] != 'G' else (st[('r', o)][1] if st.get(('r', o), 'x')[0] == 'K' else None)
                        if a and a[0] == 'S' and o is not None: src = a[1] + o
                    else:
                        m = R_LFD.match(t)
                        if m:
                            a = st.get(('r', m.group(1))); dst = m.group(3)
                            if a and a[0] == 'S': src = a[1] + num(m.group(2))
                        else:
                            m = R_LDV.match(t)
                            if m:
                                a = st.get(('r', m.group(1))); b2 = st.get(('r', m.group(2))) if m.group(2) else ('K', 0); w = 16; dst = m.group(3)
                                if a and b2 and b2[0] == 'S': a, b2 = b2, a
                                if a and b2 and a[0] == 'S' and b2[0] == 'K': src = a[1] + b2[1]
                    if src is not None:
                        v = st.get(('m', src))
                        if rec is not None: loads[i] = (src, w)
                        if v and v[1] == w: new = (dst, v[0])
                for n in names(d): st.pop(('r', n), None)
                if new: st[('r', new[0])] = new[1]
            elif k == 'csr': st[('r', x)] = ('E', x)
            elif k in ('call', 'icall', 'sys', 'hle'):
                for n in NAMES:
                    if not BIT[n] & NV: st.pop(('r', n), None)
            elif k in ('ret', 'tail', 'itail'):
                if rec is not None: ends.append((i, {n: st.get(('r', n)) for n in names(NV)}))
        return st
    while work:
        b = work.pop(); st = run(b, dict(ins[b]), None)
        for s in bl[b].succ:
            if ins[s] is None: ins[s] = dict(st); work.append(s)
            else:
                o = ins[s]; bad = [q for q in o if st.get(q) != o[q]]
                if bad:
                    for q in bad: del o[q]
                    work.append(s)
    rec = {}
    for b in range(len(bl)):
        if ins[b] is not None: run(b, dict(ins[b]), rec)
    changed = 0; spd = {}
    for i, st in ends:
        for n, v in st.items():
            if n == 'G1':
                spd[i] = v[1] if v and v[0] == 'S' else None
                if v != ('S', 0): changed |= BIT['G1']
            elif v != ('E', n): changed |= BIT[n]
    return dict(bl=bl, changed=changed, saves=saves, loads=loads, spd=spd, crrest=set(rec), tocat=tocat, badsp=any(v != 0 for v in spd.values()))

# ---------------------------------------------------------------------------------------------- whole program
import struct, collections
def descriptors(elf, fns):
    """function descriptors {code address: table pointer} found in the data of the game's program (address, r2)"""
    d = open(elf, 'rb').read(); ph, = struct.unpack_from('>Q', d, 0x20); n, = struct.unpack_from('>H', d, 0x38); segs = []
    for i in range(n):
        t, fl, off, va, _, fs, ms, _ = struct.unpack_from('>IIQQQQQQ', d, ph + 56 * i)
        if t == 1: segs.append((va, d[off:off + fs]))
    addr = {int(x[5:13], 16) for x in fns}; c = collections.Counter(); cand = []
    for va, b in segs:
        w = struct.unpack('>%dI' % (len(b) // 4), b[:len(b) // 4 * 4])
        for i in range(len(w) - 1):
            if w[i] in addr: cand.append((w[i], w[i + 1])); c[w[i + 1]] += 1
    toc = {t for t, k in c.items() if k >= 8 and t % 4 == 0 and t > 0x10000}
    # any code address found in data counts as "address taken", with or without a table pointer after it
    return {a: t for a, t in cand if t in toc}, {a for a, _ in cand}, toc

def read_after(ops, bl, out, i, reg):
    """the ops that read reg as op i has set it, the saves already taken out of `out` not counted (a call or a return may read an argument or result register)"""
    r = BIT[reg]; n = int(reg[1:]); seen = set(); at = {j: b for b, x in enumerate(bl) for j in x.ops}; got = []
    todo = [(at[i], bl[at[i]].ops.index(i) + 1)]
    while todo:
        b, k = todo.pop(); dead = False
        for j in bl[b].ops[k:]:
            o = ops[j]
            if o[0] == 'cs': continue
            if out[j][0] & r or o[0] in ('call', 'icall', 'tail', 'itail', 'sw') and 3 <= n <= 10 or o[0] == 'ret' and n == 3: got.append(j)
            if out[j][1] & r or o[0] in ('call', 'icall') or (o[0] in ('ret', 'tail', 'itail') and not o[1]): dead = True; break
        if not dead:
            for t in bl[b].succ:
                if t not in seen: seen.add(t); todo.append((t, 0))
    return got

ARGS = bits(['G%d' % i for i in range(3, 11)] + ['F%d' % i for i in range(1, 14)] + ['V%d' % i for i in range(2, 14)])
class Prog:
    def __init__(s, fns, loc):
        s.f = fns; s.loc = loc; s.eff = {}
        for n, f in fns.items():
            if not f.opaque and n in loc: s.eff[n] = s.effective(f, loc[n])
    @staticmethod
    def effective(f, l):
        """[(uses, defs)] with the saves and restores of kept registers taken out; f's op list keeps its indexes"""
        out = [(o[2], o[3]) for o in f.ops]; sv = {}
        # a function with a variable argument list stores every argument register in the caller's save area: not real reads
        va = {i: reg for i, (slot, w, reg) in l['saves'].items() if reg[0] == 'G' and reg[1:].isdigit() and 3 <= int(reg[1:]) <= 10 and slot == 48 + 8 * (int(reg[1:]) - 3) and w == 8}
        l['va'] = bits(va.values()) if {'G8', 'G9', 'G10'} <= set(va.values()) else 0
        if l['va']:
            for i in va: out[i] = (0, 0)
        for i, (slot, w, reg) in l['saves'].items():
            # only a register the caller wants back: an argument stored in the frame is data (a struct built there)
            if reg in ('LR', 'CR') or (slot < 0 and reg in BIT and BIT[reg] & NV): sv[i] = (slot, w, reg)
        out = [(u & ~(BIT['G13'] | G2B), d) for u, d in out]
        for i, o in enumerate(f.ops):
            if o[0] == 'cs': out[i] = (0, 0)
        for i, (slot, w, reg) in sv.items(): out[i] = (0, 0)
        for i, o in enumerate(f.ops):
            if o[0] == 'stmt':
                t = o[1]
                # mfcr / mflr of a prologue: only when the copy goes nowhere but into the caller's save area. A full mfcr is
                # also how the game turns compare results into numbers (00B7E2F0 packs the signs of a direction with one)
                if R_MFCR.match(t) and bin(o[2]).count('1') == 8:
                    rd = read_after(f.ops, l['bl'], out, i, R_MFCR.match(t).group(1)); u = 0
                    for j in rd:            # which fields: the bits a rotate-and-mask takes out of it; all of them when anything else reads it
                        m = R_RLW.match(f.ops[j][1] or '') if f.ops[j][0] == 'stmt' else None
                        if not m or m.group(1) != R_MFCR.match(t).group(1): u = o[2]; break
                        sh, mb, me = (int(x) for x in m.groups()[1:]); k = sum(1 << 31 - b for b in range(32) if (mb <= b <= me if mb <= me else b >= mb or b <= me)); k = (k >> sh | k << 32 - sh) & 0xFFFFFFFF
                        u |= bits(['C%d' % c for c in range(8) if k >> 4 * c & 15])
                    out[i] = (u, o[3])
                    if rd: l.setdefault('cruse', []).append((i, u))
                elif t == 'G0 = LR;':
                    if read_after(f.ops, l['bl'], out, i, 'G0'): l.setdefault('lruse', []).append(i)
                    out[i] = (0, o[3])
                elif t == 'LR = G0;': out[i] = (0, o[3])
                else:
                    m = R_XSELF.match(t)
                    if m: out[i] = (0, o[3])
        return out, sv

def toc_all(fns, desc, log=print):
    """the save analysis of every function with its table pointer (r2) known: from its descriptor, else from its callers"""
    loc = {}; toc = {'func_%08X' % a: t for a, t in desc.items()}; bad = set(); work = [n for n, f in fns.items() if not f.opaque]; todo = [n for n in work if n in toc]; rounds = 0
    while todo:
        nxt = set(); rounds += 1
        for n in todo:
            loc[n] = v = local(fns[n], toc[n])
            for i, t in v['tocat'].items():
                o = fns[n].ops[i]; c = o[4][0] if o[0] == 'call' else o[4] if o[0] == 'tail' else None
                if c and c in fns and t:
                    if c not in toc: toc[c] = t; nxt.add(c)
                    elif toc[c] != t: bad.add(c)
        todo = [n for n in nxt if not fns[n].opaque and n not in loc]
    for n in work:
        if n not in loc: loc[n] = local(fns[n])
    log('table pointer known for %d of %d functions (%d rounds), disagreements %d' % (sum(1 for n in work if n in toc), len(work), rounds, len(bad)))
    return loc, toc, bad
