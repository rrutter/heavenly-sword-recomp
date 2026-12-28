"""ppu_solve.py <ir.pkl> <loc.pkl> <EBOOT.elf> <out.pkl>: the whole-program part of ppu_flow.py."""
import sys, pickle, collections, time
sys.path.insert(0, __file__.replace('\\', '/').rsplit('/', 1)[0])
from ppu_ir import *
from ppu_flow import *

def solve(fns, elf, log=print, dbg=None):
    t0 = time.time(); desc, taken, tocs = descriptors(elf, fns); loc, toc, badtoc = toc_all(fns, desc, log); log('descriptors %d, code addresses in data %d, table pointers %s' % (len(desc), len(taken), sorted(hex(t) for t in tocs)))
    P = Prog(fns, loc); RET = NV & ~bits(['G2'])
    # block summaries: a block is cut at every call, so its effect is (gen, kill) then the call
    S = {}; callers = collections.defaultdict(set); taken = {'func_%08X' % a for a in taken}
    for n, (eff, sv) in P.eff.items():
        f = fns[n]; bl = loc[n]['bl']; segs = []
        for b in bl:
            items = []; g = k = 0
            for i in b.ops:
                o = f.ops[i]; u, d = eff[i]; g |= u & ~k
                if o[0] in ('ret', 'tail', 'itail') and o[1]:   # conditional exit: a side path
                    items.append((g, k, o[0], o[4], i)); g = k = 0; continue
                if o[0] in ('call', 'icall', 'sys', 'hle', 'ret', 'tail', 'itail'):
                    tgt = o[4][0] if o[0] == 'call' else o[4]
                    items.append((g, k, o[0], tgt, i)); g = k = 0
                else: k |= d
            items.append((g, k, '', None, -1)); segs.append(items)
        S[n] = segs
        for o in f.ops:
            if o[0] == 'call': callers[o[4][0]].add(n)
            elif o[0] == 'tail': callers[o[4]].add(n)
    indirect_callers = {n for n, segs in S.items() if any(it[2] in ('icall', 'itail', 'sys', 'hle') for s in segs for it in s)}
    REF = {n: 0 for n in S}; MOD = {}; opq = [n for n in fns if n not in S]
    # what a function may leave changed (no order matters: a union)
    for n in S:
        m = 0
        for i, o in enumerate(fns[n].ops): m |= P.eff[n][0][i][1]
        MOD[n] = m
    for n in opq: REF[n] = ARGS | bits(['G1', 'CTR']); MOD[n] = VOL      # hooked or overridden: ordinary functions
    ch = True
    def clip(n, m): return m & (VOL | (loc[n]['changed'] if n in loc else 0)) & ~BIT['G2']
    for n in S:
        if n in indirect_callers: MOD[n] |= VOL
        MOD[n] = clip(n, MOD[n])
    work = collections.deque(S); inq = set(S)
    while work:
        n = work.popleft(); inq.discard(n); m = MOD[n]
        for o in fns[n].ops:
            if o[0] == 'call': m |= MOD.get(o[4][0], VOL)
            elif o[0] == 'tail': m |= MOD.get(o[4], VOL)
        m = clip(n, m)
        if m != MOD[n]:
            MOD[n] = m
            for c in callers[n]:
                if c not in inq: inq.add(c); work.append(c)
    # Backward liveness with two kinds of demand: R, a register some instruction really reads, and A, a register handed on
    # to a call through a pointer (or a library call) that might take it as an argument. A does not cross a call: a
    # volatile register left over from an earlier call is not an argument (the first result register is).
    HAND = ARGS | bits(['G11']); ODD = ALL & ~(ARGS | bits(['G1'])); NOA = bits(['C%d' % q for q in range(8)] + ['CTR', 'XER', 'LR', 'G2', 'G13']); IREF = [bits(['G1', 'CTR'])]; FIRST = bits(['G3', 'F1', 'V2']); AREF = {n: 0 for n in S}; LIVE = {n: 0 for n in S}
    for n in opq: AREF[n] = HAND; REF[n] = bits(['G1'])
    def live(n, out_live, need_sites=None, need_in=None):
        segs = S[n]; bl = loc[n]['bl']; inn = [(0, 0)] * len(bl); pred = collections.defaultdict(list)
        for b, x in enumerate(bl):
            for t in x.succ: pred[t].append(b)
        wk = list(range(len(bl))); iq = set(wk)
        while wk:
            b = wk.pop(); iq.discard(b); l = a = 0
            for t in bl[b].succ: l |= inn[t][0]; a |= inn[t][1]
            for g, k, kind, tgt, i in reversed(segs[b]):
                if kind:
                    cond = i >= 0 and fns[n].ops[i][1]
                    if kind in ('call', 'icall', 'sys', 'hle'):
                        if need_sites is not None: need_sites[i] = (need_sites.get(i, (0, 0))[0] | l, need_sites.get(i, (0, 0))[1] | (a & FIRST))
                        l |= a & FIRST; a &= ~VOL
                        if kind == 'call': q = REF.get(tgt, BIT['G1']); l = (l & ~MUST.get(tgt, 0)) | q & ~ODD; a |= AREF.get(tgt, HAND) | q & ODD & ~NOA
                        else: l = (l & ~VOL) | IREF[0]; a |= HAND
                    elif kind == 'ret':
                        if not cond: l = a = 0
                        l |= out_live
                    elif kind == 'tail':
                        if not cond: l = a = 0
                        q = REF.get(tgt, BIT['G1']); l |= q & ~ODD | (out_live & ~MUST.get(tgt, 0)); a |= AREF.get(tgt, HAND) | q & ODD & ~NOA
                    elif kind == 'itail':
                        if not cond: l = a = 0
                        l |= IREF[0] | (out_live & NV); a |= HAND
                l = (l & ~k) | g; a &= ~k
            if (l, a) != inn[b]:
                inn[b] = (l, a)
                for p in pred[b]:
                    if p not in iq: iq.add(p); wk.append(p)
        return inn[0] if inn else (0, 0)
    MUST = {}
    def KILL(kind, tgt):
        if kind != 'call': return VOL
        return MUST.get(tgt, 0)
    # certainly-written set: forward, meet = and; a library or indirect call may be taken to write every volatile register
    def must(n):
        segs = S[n]; bl = loc[n]['bl']; ins = [None] * len(bl); ins[0] = 0; wk = [0]; res = None
        while wk:
            b = wk.pop(); m = ins[b]
            for g, k, kind, tgt, i in segs[b]:
                m |= k
                if kind in ('call', 'icall', 'sys', 'hle'): m |= KILL(kind, tgt)
                elif kind == 'ret': res = m if res is None else res & m
                elif kind == 'tail': q = m | KILL('call', tgt); res = q if res is None else res & q
                elif kind == 'itail': q = m | VOL; res = q if res is None else res & q
            for t in bl[b].succ:
                nw = m if ins[t] is None else ins[t] & m
                if nw != ins[t]: ins[t] = nw; wk.append(t)
        return (ALL if res is None else res) & MOD[n]
    for n in S: MUST[n] = ALL & MOD[n]          # greatest fixpoint
    work = collections.deque(S); inq = set(S); it = 0
    while work:
        n = work.popleft(); inq.discard(n); m = must(n); it += 1
        if m != MUST[n]:
            MUST[n] = m & MUST[n]
            for c in callers[n]:
                if c not in inq: inq.add(c); work.append(c)
    log('must-write settled after %d visits, %.0f s' % (it, time.time() - t0))
    ILIVE = FIRST; sites = {}; left = {}
    for rnd in range(9):
        old = (dict(REF), dict(AREF), dict(LIVE), ILIVE)
        work = collections.deque(S); inq = set(S); it = 0
        while work:
            n = work.popleft(); inq.discard(n); it += 1
            l, a = live(n, LIVE[n] | (ILIVE if n in taken else 0) & MOD[n]); l &= ~BIT['LR']; a |= loc[n]['va']; a &= ~l
            if l | REF[n] != REF[n] or a & ~REF[n] | AREF[n] != AREF[n]:
                REF[n] |= l; AREF[n] = (AREF[n] | a) & ~REF[n]
                for c in callers[n]:
                    if c not in inq: inq.add(c); work.append(c)
        if rnd == 0 and dbg is not None: dbg.append(dict(REF))
        work = collections.deque(S); inq = set(S); it2 = 0
        while work:
            n = work.popleft(); inq.discard(n); it2 += 1; ns = {}
            out = LIVE[n] | (ILIVE if n in taken else 0); live(n, out & MOD[n], ns); sites[n] = ns
            for i, (l, a) in ns.items():
                o = fns[n].ops[i]; l |= a
                if o[0] == 'call' and o[4][0] in LIVE:
                    q = LIVE[o[4][0]] | l & MOD[o[4][0]]
                    if q != LIVE[o[4][0]]:
                        LIVE[o[4][0]] = q
                        if o[4][0] not in inq: inq.add(o[4][0]); work.append(o[4][0])
                elif o[0] in ('icall', 'sys', 'hle') and l & VOL & ~ILIVE & ~bits(['C7', 'G4', 'G5', 'G6'] if o[0] == 'sys' else []): left[n] = l & VOL & ~ILIVE
            for o in fns[n].ops:
                if o[0] == 'tail' and o[4] in LIVE and out & MOD[o[4]] & ~LIVE[o[4]]:
                    LIVE[o[4]] |= out & MOD[o[4]]
                    if o[4] not in inq: inq.add(o[4]); work.append(o[4])
        log('round %d: %d + %d visits, %.0f s' % (rnd, it, it2, time.time() - t0))
        if old == (REF, AREF, LIVE, ILIVE): break
    odd = {n: REF[n] & ODD for n in S if REF[n] & ODD}
    log('variable argument lists: %d' % sum(1 for n in S if loc[n]['va'])); log('functions that read a register that is not an argument: %d, or that is left over from an unknown call: %d' % (len(odd), len(left)))
    return dict(REF=REF, AREF=AREF, MOD=MOD, MUST=MUST, LIVE=LIVE, taken=taken, odd=odd, left=left, sites=sites), loc, toc, badtoc
    for n in taken:
        if n in S:
            for q in names(REF[n] & ~HAND & ~IREF[0]): odd.setdefault(q, []).append(n)
    log('address-taken functions that read more than arguments: ' + ', '.join('%s: %d (%s)' % (q, len(v), v[0]) for q, v in sorted(odd.items())))
    return dict(REF=REF, AREF=AREF, MOD=MOD, MUST=MUST, LIVE=LIVE, IREF=IREF[0], ILIVE=ILIVE, taken=taken, desc=desc, tocs=tocs, sites=sites)

if __name__ == '__main__':
    fns = pickle.load(open(sys.argv[1], 'rb'))
    r, loc, toc, bad = solve(fns, sys.argv[2]); pickle.dump((r, loc, toc, bad), open(sys.argv[3], 'wb'))
    for k, w in (('REF', 'registers read at entry'), ('AREF', 'handed on in the context'), ('LIVE', 'results read by callers')):
        c = collections.Counter(bin(r[k][n] & ~BIT['G1']).count('1') for n in r['LIVE']); print(w + ':', sorted(c.items()))
    print([(n, names(v)) for n, v in list(r['odd'].items())[:30]]); print([(n, names(v)) for n, v in list(r['left'].items())[:30]])
