#!/usr/bin/env python3
"""ppu_native.py: native call trees for the game's PPU code (branch main-native-1).

    ppu_native.py <ir.pkl> <EBOOT.elf> <samples.txt> <recompiled dir> <out recompiled dir> [--files N] [--max-ops N]

Re-emits a set of lifted functions as C++ in which guest registers are C variables, arguments and results travel in
machine registers and condition fields never leave the function. The arithmetic, every guest load and every guest store of
live data are the lifted text itself; what goes away is:
  - the copies of registers in ppu_context around every use, and the condition register written back at every exit
  - the saves and restores of the caller's registers in the guest stack frame (dead below the stack pointer after return)
  - trampolines and return-address bookkeeping between two native functions
The calling rules it relies on (PowerPC ABI: r14-r31, f14-f31, v20-v31, cr2-cr4 are the callee's to preserve, everything
else is dead after a call but r3, f1, v2) were checked over the whole program; a function that breaks them, has a system
call, a variable argument list, a moving stack or a line the parser does not know stays lifted and is called as before.

The output directory is a copy of the lifted sources with `PN_ENTRY(address, table pointer)` in front of the bodies that need a way in,
plus pn_*.cpp (the native functions) and pn_table.cpp (the switch: port/ext/hs_pn.cpp).
"""
import sys, os, re, pickle, collections, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ppu_ir import *
from ppu_flow import *

FIRST = bits(['G3', 'F1', 'V2']); G1 = BIT['G1']; CALLS = ('call', 'icall', 'sys', 'hle'); EXITS = ('ret', 'tail', 'itail')
VOLA = VOL & ~bits(['LR'])

class Prg:
    def __init__(s, fns, elf, outside=(), log=print, slots=False):
        """outside: functions called by code the parser does not know (the port's own, hooked bodies). slots: a function that only puts the table pointer into
        its slot (r1 + 0x28) needs the right one as well, --exact 3: called by code with another table it saves that one"""
        s.f = fns; s.log = log; t0 = time.time(); s.outside = set(outside)
        desc, taken, tocs = descriptors(elf, fns); s.loc, s.toc, badtoc = toc_all(fns, desc, log); s.taken = pointed(elf, fns); log('functions some pointer in the data leads to: %d' % len(s.taken))
        s.notes(); s.eff = Prog(fns, s.loc).eff; s.why = {}
        for n, f in fns.items():
            if f.opaque: s.why[n] = 'text'; continue
            l = s.loc[n]
            if not f.ops: s.why[n] = 'empty'
            elif l['badsp']: s.why[n] = 'stack'
            elif l['va']: s.why[n] = 'varargs'
            elif any(o[0] in ('sys', 'hle', 'todo') for o in f.ops): s.why[n] = 'system call'
            elif any(o[3] & BIT['G13'] for o in f.ops): s.why[n] = 'writes r13'
            elif any(s.eff[n][0][i][0] & BIT['LR'] for i in range(len(f.ops))): s.why[n] = 'return address'
            elif l['changed'] & ~(BIT['G1'] | BIT['G2']): s.why[n] = 'keeps not what it must'
            elif f.name.endswith('_body'): s.why[n] = 'hooked'
        # which functions need the right table pointer: those that read through it, and those that hand it on to one that does
        s.dep = {n for n, f in fns.items() if f.opaque or any(o[0] == 'stmt' and o[2] & G2B and (not s.is_toc_plumbing(o[1]) or slots and o[1] == 'vm_write64(G1 + 0x28, G2);') for o in f.ops)}
        callee = lambda o: o[4][0] if o[0] == 'call' else o[4] if o[0] == 'tail' else None
        while True:
            new = {n for n, f in fns.items() if n not in s.dep and any((c := callee(o)) and (c not in fns or c in s.dep) for o in f.ops)}
            if not new: break
            s.dep |= new
        # descriptor and direct callers name different tables: either may be true, for the function and for all it hands its own table on to
        badtoc = set(badtoc); todo = [n for n in badtoc if n in s.dep]
        while todo:
            n = todo.pop()
            if n not in s.loc: continue
            for i, t in s.loc[n]['tocat'].items():
                c = callee(fns[n].ops[i])
                if c and c in s.dep and c not in badtoc and t == s.toc.get(n): badtoc.add(c); todo.append(c)
        for n in badtoc:
            if n in s.dep: s.why.setdefault(n, 'table pointer')
        # a direct call where the caller's table is not known, to a function that needs one
        for n, l in s.loc.items():
            if n not in s.why and any((c := callee(o)) and c in s.dep and l['tocat'].get(i) is None for i, o in enumerate(fns[n].ops)): s.why[n] = 'table pointer'
        s.solve_entry(); s.solve_must(); s.solve_live()
        own = 0
        for n in s.eff:
            if s.EN[n] & ~(ARGS | G1):
                c = 0
                for o in fns[n].ops:
                    if o[0] in ('call', 'tail'): c |= s.EN.get(o[4][0] if o[0] == 'call' else o[4], 0)
                if s.EN[n] & ~(ARGS | G1) & ~c: s.why.setdefault(n, 'reads a register nobody passes'); own += 1
        s.clean_entry()
        for n in list(s.left):
            s.why.setdefault(n, 'reads what a call left behind')
            for o in fns[n].ops:
                if o[0] == 'call' and s.left[n] & ~s.EN.get(o[4][0], 0): s.why.setdefault(o[4][0], 'called by one that does')
        log('analysis %.0f s; stay lifted: %s' % (time.time() - t0, dict(collections.Counter(s.why.values()))))
    def notes(s):
        """the list prefetcher's own notes (hs_rn) may name a register a call left behind: pass it on in the context"""
        s.EXPORT = collections.defaultdict(int); k = 0
        for n, f in s.f.items():
            if f.opaque: continue
            for i, o in enumerate(f.ops):
                if o[0] != 'stmt' or '/*hs_replay*/' not in o[1]: continue
                for q in names(o[2] & VOL & ~bits(['G3'])):
                    j = i - 1
                    while j >= 0 and f.ops[j][0] == 'stmt' and not f.ops[j][3] & BIT[q]: j -= 1
                    if j >= 0 and f.ops[j][0] == 'call':
                        o = f.ops[i] = (o[0], re.sub(r'\b%s\b' % q, 'ctx->gpr[%s]' % q[1:], o[1]), o[2] & ~BIT[q], o[3], o[4]); s.EXPORT[f.ops[j][4][0]] |= BIT[q]; k += 1
        s.log('prefetcher notes that read a left-over register: %d' % k)
    @staticmethod
    def is_toc_plumbing(t): return t == 'vm_write64(G1 + 0x28, G2);' or t == 'G2 = vm_read64(G1 + 0x28);' or t.startswith('G2 = G2 + ')
    def back(s, n, call, tail, out, rec=None):
        """backward liveness over n; call(op index, op, live after) -> live before; tail(op) -> demand"""
        eff = s.eff[n][0]; ops = s.f[n].ops; bl = s.loc[n]['bl']; inn = [None] * len(bl); pred = collections.defaultdict(list)
        for b, x in enumerate(bl):
            for t in x.succ: pred[t].append(b)
        wk = list(range(len(bl)))
        def run(b, rec):
            l = 0
            for t in bl[b].succ: l |= inn[t] or 0
            for i in reversed(bl[b].ops):
                o = ops[i]; k = o[0]
                if rec is not None: rec[i] = l
                if k in CALLS: l = call(i, o, l)
                elif k == 'ret': l = (l if o[1] else 0) | out | eff[i][0]
                elif k in ('tail', 'itail'): l = (l if o[1] else 0) | tail(o, i) | eff[i][0]
                elif k == 'sw': l |= tail(o, i) | eff[i][0]
                else: l = (l & ~eff[i][1]) | eff[i][0]
            return l
        while wk:
            b = wk.pop(); l = run(b, None)
            if l != inn[b]: inn[b] = l; wk.extend(pred[b])
        if rec is not None:
            for b in range(len(bl)): run(b, rec)
        return inn[0] if inn else 0
    def fix(s, step):
        cal = s.callers = getattr(s, 'callers', None) or s.mk_callers(); wk = collections.deque(s.eff); inq = set(s.eff)
        while wk:
            n = wk.popleft(); inq.discard(n)
            if step(n):
                for c in cal[n]:
                    if c not in inq: inq.add(c); wk.append(c)
    def mk_callers(s):
        c = collections.defaultdict(set)
        for n in s.eff:
            for o in s.f[n].ops:
                if o[0] == 'call': c[o[4][0]].add(n)
                elif o[0] == 'tail': c[o[4]].add(n)
        return c
    def solve_entry(s):
        s.EN = {n: 0 for n in s.eff}; C = BIT['CTR']
        def step(n):
            v = s.back(n, lambda i, o, l: (l & ~VOLA) | (s.EN.get(o[4][0], G1) if o[0] == 'call' else C | G1 if o[0] == 'icall' else 0), lambda o, i=0: s.EN.get(o[4], G1) if o[0] == 'tail' else C | G1, 0)
            v &= ~BIT['LR']
            if v != s.EN[n]: s.EN[n] = v; return True
        s.fix(step)
    def clean_entry(s):
        """an odd register read at entry is garbage inside the one function that reads it: its callers do not pass it"""
        s.ODD = {n: v & ~(ARGS | G1 | G2B | BIT['LR'] | BIT['G13']) for n, v in s.EN.items()}      # (--exact 4 starts these from the context: the old code hands the garbage on)
        for n in s.EN:
            s.EN[n] &= ARGS | G1
            if n in s.why: s.EN[n] |= G1
    def solve_must(s):
        """what r3 f1 v2 hold at the ways out of a function, three bits each: E still the entry value, D set, X clobbered by a
        call that returns nothing. MUST[n]: those that are its results for a caller nobody sees (a call through a pointer)"""
        Q = [BIT['G3'], BIT['F1'], BIT['V2']]; E, D, X = 1, 2, 4; ALLD = (D, D, D); s.OUT = {n: (0, 0, 0) for n in s.eff}
        def after(m, c):
            r = []
            for a, b in zip(m, c): r.append((b & ~E) | (a if b & E else 0))
            return tuple(r)
        def step(n):
            eff = s.eff[n][0]; ops = s.f[n].ops; bl = s.loc[n]['bl']
            if not ops: return False
            ins = [None] * len(bl); ins[0] = (E, E, E); wk = [0]; res = (0, 0, 0); done = set()
            while wk:
                b = wk.pop(); m = ins[b]
                for i in bl[b].ops:
                    o = ops[i]; k = o[0]
                    if k == 'call': m = after(m, s.OUT.get(o[4][0], ALLD))
                    elif k in CALLS: m = ALLD
                    elif k in EXITS or k == 'sw':
                        q = m if k == 'ret' else after(m, s.OUT.get(o[4], ALLD)) if k == 'tail' else ALLD
                        res = tuple(a | b for a, b in zip(res, q))
                    elif eff[i][1] & FIRST: m = tuple(D if eff[i][1] & r else a for a, r in zip(m, Q))
                for t in bl[b].succ:
                    q = m if ins[t] is None else tuple(a | b for a, b in zip(ins[t], m))
                    if q != ins[t]: ins[t] = q; wk.append(t)
            if res != s.OUT[n]: s.OUT[n] = res; return True
        s.fix(step)
        s.MUST = {n: sum(r for a, r in zip(o, Q) if a & D and not a & X) for n, o in s.OUT.items()}
        s.KEEPS = {n: sum(r for a, r in zip(o, Q) if a & E) for n, o in s.OUT.items()}
    def solve_live(s):
        """HARD[n]: which of r3 f1 v2 a direct caller really reads after calling n. left[n]: other registers n reads after a call"""
        s.HARD = {n: 0 for n in s.eff}; s.left = {}; wk = collections.deque(s.eff); inq = set(s.eff); C = BIT['CTR']
        while wk:
            n = wk.popleft(); inq.discard(n); after = {}
            def call(i, o, l):
                after[i] = l
                return (l & ~VOLA) | (s.EN.get(o[4][0], G1) if o[0] == 'call' else C | G1 if o[0] == 'icall' else 0)
            s.back(n, call, lambda o, i=0: s.EN.get(o[4], G1) if o[0] == 'tail' else C | G1, s.HARD[n])
            for i, l in after.items():
                l &= VOLA
                if l & ~FIRST: s.left[n] = s.left.get(n, 0) | l & ~FIRST
                o = s.f[n].ops[i]
                if o[0] == 'call' and o[4][0] in s.HARD and l & FIRST & ~s.HARD[o[4][0]]:
                    s.HARD[o[4][0]] |= l & FIRST
                    if o[4][0] not in inq: inq.add(o[4][0]); wk.append(o[4][0])
            for o in s.f[n].ops:
                if o[0] == 'tail' and o[4] in s.HARD and s.HARD[n] & ~s.HARD[o[4]]:
                    s.HARD[o[4]] |= s.HARD[n]
                    if o[4] not in inq: inq.add(o[4]); wk.append(o[4])
        # a result some path does not set is the entry value on that path
        def step(n):
            v = s.back(n, lambda i, o, l: (l & ~VOLA) | (s.EN.get(o[4][0], G1) if o[0] == 'call' else C | G1 if o[0] == 'icall' else 0), lambda o, i=0: (s.EN.get(o[4], G1) if o[0] == 'tail' else C | G1), s.HARD[n])
            v &= ~BIT['LR']; v |= s.EN[n]
            if v != s.EN[n]: s.EN[n] = v; return True
        s.fix(step)
        # RESV[n]: results somebody may read. A function whose address is taken, or that unknown code calls, returns what it sets on
        # every way out (MUST); one with direct callers only, what they read. What n returns, the call it got it from returns too.
        # s.PTR: which of the three any of the game's calls through a pointer reads afterwards (r3 always counts: the port's own
        # code calls game functions too); the rest no function reached by a pointer has to return
        s.PTR = BIT['G3']
        s.RESV = {n: s.HARD[n] | (s.MUST[n] if n in s.outside else s.MUST[n] & s.PTR if n in s.taken else 0) for n in s.eff}; wk = collections.deque(s.eff); inq = set(s.eff)
        def more(t, v):
            if t in s.RESV and v & FIRST & ~s.RESV[t]:
                s.RESV[t] |= v & FIRST
                if t not in inq: inq.add(t); wk.append(t)
        def through_pointer(v):
            if v & FIRST & ~s.PTR:
                s.PTR |= v & FIRST
                for t in s.taken: more(t, s.MUST.get(t, 0) & s.PTR)
        while wk:
            n = wk.popleft(); inq.discard(n); after = {}
            def call(i, o, l):
                after[i] = l
                return (l & ~VOLA) | (s.EN.get(o[4][0], G1) if o[0] == 'call' else C | G1 if o[0] == 'icall' else 0)
            s.back(n, call, lambda o, i=0: s.EN.get(o[4], G1) if o[0] == 'tail' else C | G1, s.RESV[n])
            for i, l in after.items():
                if s.f[n].ops[i][0] == 'call': more(s.f[n].ops[i][4][0], l)
                elif s.f[n].ops[i][0] == 'icall': through_pointer(l)
            for o in s.f[n].ops:
                if o[0] == 'tail': more(o[4], s.RESV[n])
                elif o[0] in ('itail', 'sw'): through_pointer(s.RESV[n])
        s.log('read after a call through a pointer somewhere: %s' % names(s.PTR))
        # EW[n]: entry values of r3 f1 v2 that only reach the result on some way out; asked of a caller only where the result is read
        s.EW = {n: 0 for n in s.eff}
        def step(n):
            v = s.back(n, lambda i, o, l: (l & ~VOLA) | ((s.EN.get(o[4][0], G1) | s.EW.get(o[4][0], 0) & l) if o[0] == 'call' else C | G1 if o[0] == 'icall' else 0),
                       lambda o, i=0: (s.EN.get(o[4], G1) | s.EW.get(o[4], 0)) if o[0] == 'tail' else C | G1, s.RES(n)) & FIRST & ~s.EN[n]
            if v != s.EW[n]: s.EW[n] = v; return True
        s.fix(step)
    # ---------------------------------------------------------------------------------------- what must be in the context
    def handed(s, native):
        """AN[n]: argument registers that must be in the context when n is entered, because n hands its own entry value on to
        a call through a pointer or to a lifted function"""
        s.native = native; s.AN = {n: 0 for n in s.eff}
        def step(n):
            if n not in native:
                v = s.EN[n] | s.KEEPS[n] | s.loc[n].get('va', 0) if n in s.EN else ARGS
                v |= s.pass_through(n)
            else: v = s.plan(n)['an']
            v &= ARGS
            if v != s.AN[n]: s.AN[n] = v; return True
        s.fix(step)
    def pass_through(s, n):
        """a lifted function's own entry values that reach a call unknown: the context holds them already"""
        return s.back(n, lambda i, o, l: (l & ~VOLA) | (s.AN.get(o[4][0], ARGS) if o[0] == 'call' else ARGS), lambda o, i=0: s.AN.get(o[4], ARGS) if o[0] == 'tail' else ARGS if o[0] == 'itail' else 0, 0) & ARGS
    def need(s, o):
        """argument registers op o wants in the context"""
        if o[0] in ('icall', 'itail', 'sys', 'hle', 'sw'): return ARGS
        t = o[4][0] if o[0] == 'call' else o[4]
        if t in s.native: return s.AN[t]
        return (s.EN[t] | s.AN[t] | s.KEEPS[t]) & ARGS if t in s.EN else ARGS
    # ---------------------------------------------------------------------------------------- --exact: the old code's bytes in dead stack frames
    exact = 0; ALLC = bits(['C%d' % i for i in range(8)]); A410 = bits(['G%d' % i for i in range(4, 11)])
    @property
    def SYN(s): return 0 if s.exact < 3 else FIRST if s.exact < 4 else FIRST | s.A410      # 4: r4 to r10 as well: a printf-like function writes them all to its frame, set by its caller or left over
    def xn(s, n):
        """--exact: the registers n's own saves cover (and, with 2, the condition fields it sets): they must be in the context at calls"""
        if not s.exact: return 0
        q = bits([reg for slot, w, reg in s.eff[n][1].values() if reg in BIT and BIT[reg] & NV & ~s.ALLC])
        if s.exact > 1:
            for i, o in enumerate(s.f[n].ops):
                if o[0] == 'stmt': q |= o[3] & (s.ALLC | s.SYN)      # 3: r3, f1 and v2 too, so that what a call leaves in them is the old code's as well, result or not
        return q
    def restores(s, n):
        """--exact: op -> register it brings back from the slot it was saved in"""
        sl = {(slot, reg) for slot, w, reg in s.eff[n][1].values()}; X = s.xn(n); r = {i: o[4] for i, o in enumerate(s.f[n].ops) if o[0] == 'csr' and BIT[o[4]] & X}
        for i, (slot, w) in s.loc[n]['loads'].items():
            o = s.f[n].ops[i]
            if o[0] == 'stmt':
                d = names(o[3])
                if len(d) == 1 and (slot, d[0]) in sl: r[i] = d[0]
        return r
    def sync(s, n):
        """--exact: (what to put into the context before op i, before the end of block b). A register is dirty from its definition to the next
        call or its restore; where ways meet that disagree, the way in puts it there first"""
        X = s.xn(n); ops = s.f[n].ops; bl = s.loc[n]['bl']; sv = s.eff[n][1]; rs = s.restores(n); eff = s.eff[n][0]; end = [0] * len(bl); C = s.ALLC
        def run(b, m, y, rec):
            x = bl[b].ops
            for k, i in enumerate(x):
                o = ops[i]
                if k == len(x) - 1 and end[b] and o[0] in ('br', 'sw'):
                    if rec is not None: rec[i] = rec.get(i, 0) | y & end[b]
                    m &= ~end[b]; y &= ~end[b]
                if i in sv: continue
                if i in rs: m &= ~BIT[rs[i]]; y &= ~BIT[rs[i]]; continue
                if o[0] in CALLS:
                    if rec is not None: rec[i] = rec.get(i, 0) | y
                    m = y = 0
                elif o[0] in EXITS or o[0] == 'sw':
                    if rec is not None: rec[i] = rec.get(i, 0) | (y if o[0] != 'ret' else y & (C | FIRST | s.SYN))
                else: d = o[3] & X; m |= d; y |= d
            if not (x and ops[x[-1]][0] in ('br', 'sw')) and end[b]:      # falls through: put it behind the last op
                if rec is not None and x: rec[('after', x[-1])] = y & end[b]
                m &= ~end[b]; y &= ~end[b]
            return m, y
        while True:
            ins = [None] * len(bl); ins[0] = (0, 0); wk = [0]
            while wk:
                b = wk.pop(); q = run(b, ins[b][0], ins[b][1], None)
                for t in bl[b].succ:
                    z = q if ins[t] is None else (ins[t][0] & q[0], ins[t][1] | q[1])
                    if z != ins[t]: ins[t] = z; wk.append(t)
            more = False
            for b in range(len(bl)):
                if ins[b] is None: continue
                q = run(b, ins[b][0], ins[b][1], None)
                for t in bl[b].succ:
                    d = q[1] & ins[t][1] & ~ins[t][0]
                    if d: end[b] |= d; more = True
            if not more: break
        rec = {}
        for b in range(len(bl)):
            if ins[b] is not None: run(b, ins[b][0], ins[b][1], rec)
        return rec, rs
    def plan(s, n):
        """per op of a native function: live registers after it, which arguments to store at a call and which at a definition"""
        ops = s.f[n].ops; eff = s.eff[n][0]; bl = s.loc[n]['bl']; C = BIT['CTR']; res = s.RES(n); live = {}
        nat = s.native; at = None; XN = s.xn(n); XC = XN & s.ALLC
        def ctxd(i, o): return s.need(o) & at.get(i, (0, 0))[0] if at is not None else 0
        def call(i, o, l):
            if o[0] == 'call' and o[4][0] in nat: t = o[4][0]; v = s.EN[t] & (ARGS | G1) | s.EW[t] & l
            else: v = G1 if o[0] == 'call' else C | G1
            return (l & ~VOLA) | v | ctxd(i, o) | XN
        def tail(o, i=None):
            if o[0] in ('itail', 'sw'): v = C | G1
            elif o[4] in nat: t = o[4]; v = s.EN[t] | s.EW[t] & res | res & ~s.RES(t)
            else: v = G1
            return v | ctxd(i, o) | XC
        s.back(n, call, tail, res | XC, live)
        # local variables that certainly / possibly hold a volatile register's value at each op
        ins = [None] * len(bl); q = (s.EN[n] | s.EW[n]) & ARGS; ins[0] = (q, q); wk = [0]; at_ = {}
        def run(b, rec):
            m, y = ins[b]
            for i in bl[b].ops:
                o = ops[i]; k = o[0]
                if rec: at_[i] = (m, y)
                if k in CALLS: m = y = s.back_in(o) if k == 'call' and o[4][0] in s.native else 0
                if k in CALLS: q = live.get(i, 0) & FIRST; m |= q; y |= q
                elif k not in EXITS: m |= eff[i][1] & ARGS; y |= eff[i][1] & ARGS
            return m, y
        while wk:
            b = wk.pop(); r = run(b, 0)
            for t in bl[b].succ:
                q = r if ins[t] is None else (ins[t][0] & r[0], ins[t][1] | r[1])
                if q != ins[t]: ins[t] = q; wk.append(t)
        for b in range(len(bl)):
            if ins[b]: run(b, 1)
        at = at_; live = {}; s.back(n, call, tail, res | XC, live)      # again, now with what the context wants
        # demand for the context that a store at the call itself cannot meet, carried back to the definitions
        w = {}; inn = [None] * len(bl); pred = collections.defaultdict(list)
        for b, x in enumerate(bl):
            for t in x.succ: pred[t].append(b)
        def wrun(b, rec):
            l = 0
            for t in bl[b].succ: l |= inn[t] or 0
            for i in reversed(bl[b].ops):
                o = ops[i]; k = o[0]
                if rec: w[i] = l
                if k in CALLS: l = s.need(o) & ~at.get(i, (0, 0))[0]
                elif k in ('tail', 'itail', 'sw'): l = (l if o[1] or k == 'sw' else 0) | s.need(o) & ~at.get(i, (0, 0))[0]
                elif k == 'ret': l = l if o[1] else 0
                # a definition leaves the demand standing on the paths around it only; here it is met
                else: l &= ~eff[i][1]
            return l
        wk = list(range(len(bl)))
        while wk:
            b = wk.pop(); l = wrun(b, 0)
            if l != inn[b]: inn[b] = l; wk.extend(pred[b])
        for b in range(len(bl)): wrun(b, 1)
        return dict(live=live, at=at, w=w, an=(inn[0] or 0) & ARGS)
    def RES(s, n): return s.RESV[n]
    def back_in(s, o): return s.ret_in_regs(o[4][0])
    def ret_kind(s, n):
        r = s.RES(n); h = s.HARD[n]
        if not r: return 'void'
        if r & BIT['V2'] and (h & BIT['V2'] or r == BIT['V2']): return 'V'
        return {BIT['G3']: 'G', BIT['F1']: 'F'}.get(r & ~BIT['V2'], 'GF')
    def ret_in_regs(s, n): return {'void': 0, 'V': BIT['V2'], 'G': BIT['G3'], 'F': BIT['F1'], 'GF': BIT['G3'] | BIT['F1']}[s.ret_kind(n)]

IMPURE = re.compile(r'vm_write|_st16|\bhs_r|stwcx|stdcx|PPU_FENCE|\bctx->|ctx,|VM_RAW_ST|memset\(vm_base|vm_base')
ST = lambda n: 'ctx->%s[%s] = %s;' % ({'G': 'gpr', 'F': 'fpr', 'V': 'vr'}[n[0]], n[1:], n)
LD = lambda n: '%s = ctx->%s[%s];' % (n, {'G': 'gpr', 'F': 'fpr', 'V': 'vr'}[n[0]], n[1:])
CT = {'void': 'void', 'G': 'uint64_t', 'F': 'double', 'V': '__m128i', 'GF': 'pn_gf'}

class Emit:
    def __init__(s, p, direct=None): s.p = p; s.direct = direct or {}; s.mem = False; s.made = set(); s.wr = {}
    def writes(s, n, seen=None):
        """of r3, f1, v2: those n or anything it calls may write (every statement of the text counts, dropped or not)"""
        if n in s.wr: return s.wr[n]
        seen = seen or set()
        if n in seen: return 0
        seen.add(n); f = s.p.f.get(n)
        if f is None or f.opaque: return FIRST
        w = 0
        for o in f.ops:
            if o[0] in ('icall', 'itail', 'sys', 'hle', 'sw'): return FIRST
            if o[0] in ('call', 'tail'): w |= s.writes(o[4][0] if o[0] == 'call' else o[4], seen)
            else: w |= (o[3] or 0) & FIRST
        if len(seen) == 1 or w == FIRST: s.wr[n] = w
        return w
    def params(s, n): return names((s.p.EN[n] | s.p.EW[n]) & ARGS)
    def proto(s, n):
        a = ['ppu_context* ctx', 'uint64_t G1'] + ['%s %s' % ({'G': 'uint64_t', 'F': 'double', 'V': '__m128i'}[q[0]], q if q[0] != 'V' else 'a_' + q) for q in s.params(n)]
        return 'PN_FN %s pn_%s(%s)' % (CT[s.p.ret_kind(n)], n[5:], ', '.join(a))
    def callx(s, n, want):
        """want: results the caller reads; an entry value that only flows into an unread result is passed as zero"""
        k = s.p.EN[n] | s.p.EW[n] & want
        return 'pn_%s(%s)' % (n[5:], ', '.join(['ctx', 'G1'] + [(q if q[0] != 'V' else 'pn_mv(%s)' % q) if BIT[q] & k else {'G': '0', 'F': '0.0', 'V': '_mm_setzero_si128()'}[q[0]] for q in s.params(n)]))
    def subst(s, t, tocv):
        t = re.sub(r'\bG13\b', 'ctx->gpr[13]', t)
        if re.search(r'\bG2\b', t):
            if tocv is None: raise Bad('table pointer in ' + t)
            t = re.sub(r'\bG2\b', '0x%Xull' % tocv, t)
        return t
    def func(s, n):
        p = s.p; f = p.f[n]; l = p.loc[n]; pl = p.plan(n); ops = f.ops; eff = p.eff[n][0]; sv = p.eff[n][1]; out = []; used = 0; res = p.RES(n); rk = p.ret_kind(n); inr = p.ret_in_regs(n)
        live, at, w = pl['live'], pl['at'], pl['w']
        # restores of the caller's registers are dead now; anything else without an effect whose result nobody reads goes too
        dead = set(); L = dict(live)
        for rnd in range(6):
            new = {i for i, o in enumerate(ops) if o[0] == 'stmt' and i not in dead and i not in sv and eff[i][1] and not eff[i][1] & ~BIT['LR'] & (L.get(i, 0) | w.get(i, 0)) and not (o[3] & G2B) and not o[3] & p.SYN and not IMPURE.search(o[1])}
            if not new: break
            dead |= new; e2 = list(eff)
            for i in dead: e2[i] = (0, 0)
            keep = p.eff[n]; p.eff[n] = (e2, sv); L = p.plan(n)['live']; p.eff[n] = keep; eff = e2
        g2 = any(o[0] == 'stmt' and o[3] & G2B and not p.is_toc_plumbing(o[1]) for o in ops)
        # a slot that held a saved register must have no reader left
        slots = {}
        for i, (slot, wd, reg) in sv.items(): slots.setdefault(slot, []).append(i)
        for i, (slot, wd) in l['loads'].items():      # (--exact 2 writes every one of these slots, the condition register's too: reading it back is right there)
            if p.exact < 2 and i not in dead and ops[i][0] == 'stmt' and any(slot < q + sv[slots[q][0]][1] and q < slot + wd for q in slots): raise Bad('a saved register is read back into use: ' + ops[i][1])
        def store(mask, own=False):      # --exact 3: r3, f1 and v2 get into the context by syn alone; a local copy may be out of date where nobody reads it
            if not own: mask &= ~p.SYN
            return ''.join(' ' + ST(q) for q in names(mask))
        X = p.exact; sy, rs = p.sync(n) if X else ({}, {}); keepS = set()
        def syn(i):
            """--exact: what has to be in the context before op i"""
            nonlocal used
            m = sy.get(i, 0); used |= m; c = m & p.ALLC; e = store(m & ~c, True)
            if c: q = [int(z[1]) for z in names(c)]; e += ' ctx->cr = (ctx->cr & 0x%08Xu) | %s;' % (0xFFFFFFFF & ~sum(15 << 4 * z for z in q), ' | '.join('C%d << %d' % (z, 4 * z) for z in q))
            return e
        def retx(i=None):
            nonlocal used
            used |= res | p.EXPORT.get(n, 0); e = store(res & ~inr | p.EXPORT.get(n, 0))
            return e + {'void': ' return;', 'G': ' return G3;', 'F': ' return F1;', 'V': ' return pn_mv(V2);', 'GF': ' return pn_gf{G3, F1};'}[rk]
        def site(i, o):
            nonlocal used
            m = p.need(o) & at.get(i, (0, 0))[0]; used |= m; return store(m)
        def enter(i, o, lr=None):
            nonlocal used
            t = l['tocat'].get(i); used |= G1; e = site(i, o) + ' ctx->gpr[1] = G1;'
            if t is not None: e += ' ctx->gpr[2] = 0x%Xull;' % t
            elif g2: e += ' ctx->gpr[2] = G2;'
            elif o[0] not in ('icall', 'itail', 'sw'): raise Bad('table pointer at a call')
            if lr: e += ' ctx->lr = 0x%X;' % lr
            return e
        def unpack(i, t, aft):
            """after native t: its results into locals (and into the context where a later call wants them there)"""
            nonlocal used
            r = p.ret_in_regs(t); k = p.ret_kind(t); c = s.callx(t, aft); used |= (p.EN[t] | p.EW[t] & aft) & (ARGS | G1); e = ''
            if k == 'void': e = ' %s;' % c
            elif not r & (aft | w.get(i, 0)): e = ' (void)%s;' % c
            elif k == 'G': e = ' G3 = %s;' % c; used |= r
            elif k == 'F': e = ' F1 = %s;' % c; used |= r
            elif k == 'V': e = ' pn_vm(V2, %s);' % c; used |= r
            else: e = ' { const pn_gf _r = %s; G3 = _r.g; F1 = _r.f; }' % c; used |= r
            q = aft & FIRST & ~r
            if q: e += ''.join(' ' + LD(x) for x in names(q)); used |= q
            return e
        def direct(i, t, aft, lr):
            """a call through a pointer that finds native t: its result registers go to locals and, as after any call through a
            pointer, to the context. None: t does not set what the code after the call may read, or takes a vector it has not got"""
            nonlocal used
            kept = aft & FIRST & ~(p.RES(t) if t in p.native else 0)      # read afterwards, not a result: only if t cannot have written it
            if t not in p.native or kept & s.writes(t): return None
            toc = p.toc.get(t, 0) if t in p.dep else 0; r2 = 'G2' if g2 else '0x%Xu' % l['tocat'][i] if l['tocat'].get(i) is not None else None
            if toc and r2 is None: return None
            sure = at.get(i, (0, 0))[0]; want = p.EN[t] | p.EW[t] & aft; a = []
            for q in s.params(t):
                if not BIT[q] & want: a.append({'G': '0', 'F': '0.0', 'V': '_mm_setzero_si128()'}[q[0]])
                elif BIT[q] & sure: a.append(q if q[0] != 'V' else 'pn_mv(%s)' % q); used |= BIT[q]
                elif q[0] == 'V': return None
                else: a.append('ctx->%s[%s]' % ({'G': 'gpr', 'F': 'fpr'}[q[0]], q[1:]))
            c = 'pn_%s(%s)' % (t[5:], ', '.join(['ctx', 'G1'] + a)); m = p.AN[t] & sure; used |= m | G1; r = p.ret_in_regs(t); used |= r; k = p.ret_kind(t)
            e = {'void': '%s;', 'G': 'G3 = %s;', 'F': 'F1 = %s;', 'V': 'pn_vm(V2, %s);', 'GF': '{ const pn_gf _r = %s; G3 = _r.g; F1 = _r.f; }'}[k] % c
            q = aft & FIRST & ~r; used |= q; s.made.add((lr, t)); q &= ~(kept & sure)      # (a kept one stays in its local, or in the context)
            return 'if (PN_DIRECT(ctx, CTR, %s, 0x%su, 0x%Xu)) {%s %s%s%s }' % (r2 or '0u', t[5:], toc, store(m), e, store(r), ''.join(' ' + LD(z) for z in names(q)))
        body = []
        for i, o in enumerate(ops):
            if i and ('after', i - 1) in sy: body.append('    ' + syn(('after', i - 1)).strip())
            k, t, u, d, x = o
            if X and i in sv:
                reg = sv[i][2]; src = names(u & ~G1)
                if reg == 'CR':
                    if X < 2: continue
                    z = [j for j in range(i) if ops[j][0] == 'stmt' and R_MFCR.match(ops[j][1])]      # S_CR is the register at entry: nothing may have set a field before it was read
                    if not z or any(ops[j][0] == 'stmt' and ops[j][3] & p.ALLC or ops[j][0] in CALLS for j in range(z[-1])): raise Bad('condition register saved after it was set')
                if reg[0] == 'V' and reg[1:].isdigit():      # the index register of a vector save is not kept: the slot is known
                    keepS |= {reg, 'SP'}; body.append('    S_%s = ctx->vr[%s]; vm_raw_st16((S_SP + (int64_t)(%d)) & ~0xFULL, &S_%s);' % (reg, reg[1:], sv[i][0], reg)); continue
                tok = [z for z in TOK.findall(t) if z not in ('G1',)]
                if len(set(tok)) != 1: raise Bad('a save not understood: ' + t)
                keepS.add(reg); t = re.sub(r'\b%s\b' % tok[0], 'S_' + reg, t); used |= G1
                body.append('    ' + ('' if reg in ('LR', 'CR') else 'S_%s = ctx->%s[%s]; ' % (reg, {'G': 'gpr', 'F': 'fpr', 'V': 'vr'}[reg[0]], reg[1:])) + t); continue
            if X and i in rs: q = rs[i]; body.append('    ctx->%s[%s] = S_%s;' % ({'G': 'gpr', 'F': 'fpr', 'V': 'vr'}[q[0]], q[1:], q)); continue
            if X and k == 'stmt' and t == 'vm_write64(G1 + 0x28, G2);' and p.toc.get(n): used |= G1; body.append('    vm_write64(G1 + 0x28, 0x%Xull);' % p.toc[n]); continue
            if i in dead or i in sv or k in ('cs', 'csr'): continue
            if k == 'label': body.append(' %s:;' % t); continue
            if k == 'stmt':
                if x == 'fence': body.append('    ' + t); continue
                if p.is_toc_plumbing(t):
                    if g2 and t.startswith('G2 = vm_read64') : pass
                    if t.startswith('G2 = G2 +') and l['tocat'].get(i) is None: raise Bad('table pointer arithmetic')
                    continue
                if t in ('G0 = LR;', 'LR = G0;') or re.match(r'^LR = G\d+;$', t): 
                    if d & ~BIT['LR'] & L.get(i, 0): raise Bad('return address used')
                    continue
                if 'LR' in TOK.findall(t): raise Bad('return address in ' + t)
                used |= (u | d) & ~(G2B | BIT['G13'])
                if d & G2B: t = t.replace('G2 = ', 'G2_ = ', 1); t = s.subst(t, l['tocat'].get(i)).replace('G2_', 'G2')
                else: t = s.subst(t, l['tocat'].get(i))
                m = eff[i][1] & w.get(i, 0) & ARGS; used |= m
                t = re.sub(r'vm_write64\((G1 \+ -0x[0-9A-F]+), G1\);', r'\g<0> HS_PN_FR(\1, G1);', t)
                body.append('    ' + t + store(m)); continue
            used |= u | d
            pre = 'if (%s) ' % t if t else ''
            if X and k in ('br', 'sw', 'call', 'icall') and sy.get(i): body.append('    ' + syn(i).strip())
            if X and k == 'call': body.append('    ctx->lr = 0x%Xu;' % x[1])
            if X and k == 'icall': body.append('    ctx->lr = 0x%Xu;' % x)
            if X and k in ('ret', 'tail', 'itail'):
                pe = syn(i) + (' ctx->lr = S_LR;' if k != 'ret' and any(z[0] in CALLS for z in ops) else '')
                if 'S_LR' in pe: keepS.add('LR')
                if pe and pre: pre += '{' + pe
                elif pe: body.append('    ' + pe.strip()); pe = ''
            else: pe = ''
            nb = len(body)
            if k == 'br': body.append('    %sgoto %s;' % (pre, x)); continue
            if k == 'sw':
                a = ' '.join('case 0x%Xu: goto %s;' % c for c in x); used |= BIT['CTR']
                body.append('    switch ((uint32_t)CTR) { %s default:%s }' % (a, s.itail(i, o, enter, res, store, rk, inr))); used |= res; continue
            if k == 'ret': body.append('    %s{%s }%s' % (pre, retx(), ' }' if pe else '')); continue
            if k == 'itail': used |= res | BIT['CTR']; body.append('    %s{%s }%s' % (pre, s.itail(i, o, enter, res, store, rk, inr), ' }' if pe else '')); continue
            if k == 'tail':
                used |= res
                if x in p.native:
                    r2 = p.RES(x); same = p.ret_kind(x) == rk and r2 & ~p.ret_in_regs(x) == res & ~inr
                    e = site(i, o)
                    if same or not res: used |= (p.EN[x] | p.EW[x] & res) & (ARGS | G1); e += ' %s%s;%s' % ('return ' if same and rk != 'void' else '', s.callx(x, res), '' if same and rk != 'void' else ' return;')
                    else: e += unpack(-1, x, res & r2) if res & r2 else ' (void)%s;' % s.callx(x, 0); used |= p.EN[x] & (ARGS | G1); e += retx()
                else:
                    e = enter(i, o) + ' %s(ctx); DRAIN_TRAMPOLINE(ctx);' % x + ''.join(' ' + LD(q) for q in names(res)) + retx()
                body.append('    %s{%s }%s' % (pre, e, ' }' if pe else '')); continue
            if k in ('call', 'icall'):
                aft = L.get(i, 0) & FIRST
                if k == 'call' and x[0] in p.native:
                    e = site(i, o) + unpack(i, x[0], aft)
                    r = p.ret_in_regs(x[0]) & w.get(i, 0); e += store(r); used |= r
                elif k == 'call':
                    e = enter(i, o, x[1]) + ' %s(ctx); DRAIN_TRAMPOLINE(ctx);' % x[0] + ''.join(' ' + LD(q) for q in names(aft)); used |= aft
                else:
                    used |= BIT['CTR']; e = enter(i, o, x) + ' ctx->ctr = CTR; ps3_indirect_call(ctx); DRAIN_TRAMPOLINE(ctx);' + ''.join(' ' + LD(q) for q in names(aft)); used |= aft
                    way = [direct(i, y, aft, x) for y in s.direct.get(x, ())]; way = [y for y in way if y]
                    if way: e = ' ' + ' else '.join(way) + ' else { PN_DMISS(ctx)%s }' % e
                body.append('    ' + e.strip()); continue
            raise Bad(k)
        pr = set(s.params(n)); used |= bits([q for q in pr if q[0] == 'V']); de = [q for q in names(used & ~(G2B | BIT['LR'] | BIT['G13'] | G1)) if q not in pr or q[0] == 'V']
        dl = []
        for ty, c in (('uint64_t', 'G'), ('double', 'F'), ('ppu_vr', 'V'), ('uint32_t', 'C')):
            v = [q for q in de if q[0] == c and q not in ('CTR',)]
            odd = p.ODD.get(n, 0) if X > 3 else 0
            if v: dl.append('    %s %s;' % (ty, ', '.join(q + (' = ctx->%s[%s]' % ({'G': 'gpr', 'F': 'fpr', 'V': 'vr'}[c], q[1:]) if c in 'GFV' and odd & BIT[q] else ' = 0' if c != 'V' else ' = {}') for q in v)))
        if 'CTR' in de: dl.append('    uint64_t CTR = 0;')
        if used & BIT['XER']: dl.append('    uint32_t XER = 0;')
        if g2: dl.append('    uint64_t G2 = 0x%Xull;' % (p.toc.get(n, 0) if X > 3 else 0))
        dl += ['    pn_vm(%s, a_%s);' % (q, q) for q in s.params(n) if q[0] == 'V']
        for q in sorted(keepS): dl.append({'L': '    const uint64_t S_LR = ctx->lr;', 'C': '    const uint64_t S_CR = ctx->cr;', 'S': '    const uint64_t S_SP = G1;', 'G': '    uint64_t S_%s = 0;' % q, 'F': '    double S_%s = 0;' % q, 'V': '    ppu_vr S_%s = {};' % q}[q[0]])
        if body and not re.search(r'(return[^;]*;|goto \w+;)\s*\}?$', body[-1]): body.append('    {%s }' % retx())
        return [s.proto(n) + ' {', '    PPU_MM_SNAP'] + dl + body + ['}', '']
    def itail(s, i, o, enter, res, store, rk, inr):
        return enter(i, o) + ' ctx->ctr = CTR; ps3_indirect_call(ctx); DRAIN_TRAMPOLINE(ctx);' + ''.join(' ' + LD(q) for q in names(res)) + store(0) + {'void': ' return;', 'G': ' return G3;', 'F': ' return F1;', 'V': ' return pn_mv(V2);', 'GF': ' return pn_gf{G3, F1};'}[rk]
    def wrapper(s, n):
        """the way in from lifted code: arguments from the context, results back, r1 and r2 as they were"""
        k = s.p.ret_kind(n); a = ', '.join(['ctx', '_1'] + ['ctx->%s[%s]' % ({'G': 'gpr', 'F': 'fpr'}[q[0]], q[1:]) if q[0] != 'V' else 'pn_mv(ctx->vr[%s])' % q[1:] for q in s.params(n)])
        c = 'pn_%s(%s)' % (n[5:], a)
        b = {'void': '%s;', 'G': 'ctx->gpr[3] = %s;', 'F': 'ctx->fpr[1] = %s;', 'V': 'pn_vm(ctx->vr[2], %s);', 'GF': '{ const pn_gf _r = %s; ctx->gpr[3] = _r.g; ctx->fpr[1] = _r.f; }'}[k] % c
        if s.p.exact > 2: b = '(void)%s;' % c      # they are there already
        return 'void pw_%s(ppu_context* ctx) {%s const uint64_t _1 = ctx->gpr[1], _2 = ctx->gpr[2]; %s ctx->gpr[1] = _1; ctx->gpr[2] = _2; }' % (n[5:], ' PN_TWO(%s)' % n[5:] if s.mem else '', b)

# -------------------------------------------------------------------------------------------------------------- the sources
def listed(path):
    """addresses of a list, one a line, written 0x00XXXXXX: the form the edition tool (version_port.py) translates. A bare address is refused: in another
    edition's copy it would stay the US one and name nothing, or another function, without a word"""
    r = []; want = None
    for k, l in enumerate(open(path, encoding='utf-8'), 1):
        m = re.match(r'#\s*native functions: (\d+)', l)
        if m: want = int(m[1])
        l = l.split('#')[0].split()
        if not l: continue
        if not re.match(r'0x00[0-9A-Fa-f]{6}$', l[0]): raise SystemExit('%s line %d: "%s" is not written 0x00XXXXXX' % (path, k, l[0]))
        r.append('func_' + l[0][2:].upper())
    if len(set(r)) != len(r): raise SystemExit('%s: an address stands there twice' % path)
    return r, want

def exactly(p, path):
    """--set: these functions and no others; one that is no function here, or that can't have a native version, stops the build"""
    r, want = listed(path); no = [n for n in r if n not in p.f]; why = [(n, p.why.get(n, "text")) for n in r if n in p.f and (n in p.why or n not in p.eff)]
    p.log('set %s: %d listed, %d are functions of this program, %d of them can be native' % (os.path.basename(path), len(r), len(r) - len(no), len(r) - len(no) - len(why)))
    if no or why: raise SystemExit('set %s: not usable here: %s' % (path, ' '.join([n[5:] for n in no] + ['%s (%s)' % (n[5:], w) for n, w in why][:40])))
    return set(r), want

def choose(p, samples, skip=(), small=60, depth=3):
    """functions of samples.txt (one address a line), and the small ones they call directly"""
    r, want = listed(samples); seen = set(r); no = [n for n in r if n not in p.f]
    p.log('list %s: %d listed, %d are functions of this program' % (os.path.basename(samples), len(r), len(r) - len(no)))
    if no: raise SystemExit('list %s: no such function here: %s' % (samples, ' '.join(n[5:] for n in no[:40])))
    nat = {n for n in seen if n in p.eff and n not in p.why and n not in skip}; add = set(nat)
    p.log('asked for %d, native %d, not: %s' % (len(seen), len(nat), dict(collections.Counter(p.why.get(n, 'unknown') for n in seen if n not in nat))))
    for k in range(depth):
        more = {o[4][0] if o[0] == 'call' else o[4] for n in add for o in p.f[n].ops if o[0] in ('call', 'tail')}
        more = {n for n in more if n in p.eff and n not in p.why and n not in nat and n not in skip and len(p.f[n].ops) <= small}; nat |= more; add = more
    return nat, want

def pointed(elf, fns):
    """functions whose descriptor's address stands somewhere in the program's data (a table of methods, the table r2 points
    at): what a call through a pointer can reach. The check build reports a pointer call to any other (hs_pn.cpp)"""
    import struct
    d = open(elf, 'rb').read(); ph, = struct.unpack_from('>Q', d, 0x20); n, = struct.unpack_from('>H', d, 0x38); desc = {}; words = set(); addr = {int(x[5:13], 16): x for x in fns}
    for i in range(n):
        t, fl, off, va, _, fs, ms, _ = struct.unpack_from('>IIQQQQQQ', d, ph + 56 * i)
        if t != 1: continue
        w = struct.unpack('>%dI' % (fs // 4), d[off:off + fs // 4 * 4]); words.update(w)
        for k in range(len(w) - 1):
            if w[k] in addr: desc[va + 4 * k] = addr[w[k]]
    return {f for a, f in desc.items() if a in words}

def outside(path, ext):
    """--outside: the list says which functions the port's code calls and reads a result of, instead of every name found there (a comment that names one more would change the native text).
    A line "-0x00XXXXXX" = named there, no result read. The port's code is still looked through, comments left out: a name the list doesn't have stops the build"""
    yes, no = set(), set()
    for l in open(path, encoding='utf-8'):
        l = l.split('#')[0].strip()
        if not l: continue
        m = re.match(r'(-?)0x(00[0-9A-F]{6})$', l)
        if not m: raise SystemExit('%s: "%s"' % (path, l))
        (no if m[1] else yes).add('func_' + m[2])
    import glob
    for f in sorted(glob.glob(os.path.join(ext, '*.c*')) + glob.glob(os.path.join(ext, '*.h'))):
        t = re.sub(r'/\*.*?\*/', ' ', open(f, encoding='utf-8', errors='replace').read(), flags=re.S); t = re.sub(r'//[^\n]*', '', t)
        new = set(re.findall(r'\bfunc_[0-9A-F]{8}\b', t)) - yes - no
        if new: raise SystemExit('%s names %s, which %s does not have: does it read a result of it?' % (f, ' '.join(sorted(new)), path))
    return yes

def called_outside(src, fns, ext, listed=None):
    """functions named in the port's own code, and those the bodies the parser did not take call"""
    import glob
    r = set(); R = re.compile(r'\bfunc_[0-9A-F]{8}\b')
    if listed is not None: r |= listed
    else:
        for f in sorted(glob.glob(os.path.join(ext, '*.c*')) + glob.glob(os.path.join(ext, '*.h'))): r |= set(R.findall(open(f, encoding='utf-8', errors='replace').read()))
    odd = {n for n, f in fns.items() if f.opaque}; H = re.compile(r'^(?:static )?void (func_[0-9A-F]{8}(?:_body)?)\(ppu_context\* ctx\) \{')
    for f in sorted(glob.glob(os.path.join(src, 'ppu_recomp_*.cpp'))):
        on = False
        for l in open(f, encoding='utf-8', errors='replace'):
            m = H.match(l)
            if m: on = m.group(1) in odd or m.group(1).endswith('_body') or m.group(1) + '_body' in fns or m.group(1) not in fns
            elif on: r |= set(R.findall(l))
    return r

def main():
    import argparse, shutil, glob
    a = argparse.ArgumentParser(); a.add_argument('ir'); a.add_argument('elf'); a.add_argument('samples'); a.add_argument('src'); a.add_argument('out')
    a.add_argument('--files', type=int, default=16); a.add_argument('--break', dest='brk', default='', help='control: this function gets one wrong constant, the check must report it')
    a.add_argument('--skip', default='', help='file of guest addresses (one a line, # comments): no native version, every call goes to the lifted function')
    a.add_argument('--set', default='', help='file of guest addresses (0x00XXXXXX a line): exactly these get a native version, nothing is added; samples.txt is not used then')
    a.add_argument('--deaf', action='store_true', help='control: vector stores of native code on watched lines are counted and, with HS_PN_DEAF=1, not told to the write watch; its check mode must report it')
    a.add_argument('--direct', default='', help='file "return address, expected targets": calls through a pointer that try these directly (HS_PN_DIRECT)')
    a.add_argument('--exact', type=int, default=0, help='native functions leave the bytes of the old code in their dead stack frames: 1 kept registers, return address, table pointer; 2 the condition register too; 3 r3 f1 v2 at every call and return, result or not; 4 r4 to r10 too')
    a.add_argument('--mem', action='store_true', help='shorter loads (port/ext/hs_pn_mem.h): poll and put word as numbers, base + constant in the host address')
    a.add_argument('--mem-break', dest='mbrk', default='', help='control: with --mem, the new address is 4 off in the file (number) given; its check must tell')
    a.add_argument('--ext', default='', help='the port code (port/ext) that is built with it: a function it names must leave every result behind. Another edition needs its own copy, whose names are translated')
    a.add_argument('--outside', default='', help='list of the functions the port code calls and reads results of (docs/main_native_outside.txt), instead of all names in --ext')
    a.add_argument('--why', default='', help='write here, for every function without a native version, the reason')
    a.add_argument('--list', default='', help='write the addresses that have a native version here'); a = a.parse_args()
    fns = pickle.load(open(a.ir, 'rb')); ext = a.ext or os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'port', 'ext'); out = called_outside(a.src, fns, ext, outside(a.outside, ext) if a.outside else None)
    p = Prg(fns, a.elf, out, slots=a.exact > 2); print('named by code outside the analysis: %d, address taken: %d' % (len(out), len(p.taken))); skip = {'func_%08X' % int(l.split()[0], 16) for l in open(a.skip, encoding='utf-8') if l.strip() and l[0] != '#'} if a.skip else set()
    if a.set and skip: raise SystemExit('--set and --skip do not go together')
    nat, want = exactly(p, a.set) if a.set else choose(p, a.samples, skip); asked = len(nat)
    if skip: print('skip list: %d functions, %d of them could have been native' % (len(skip), len([n for n in skip if n in p.eff and n not in p.why])))
    dirs = {}
    for w in (l.split() for l in open(a.direct, encoding='utf-8') if l.strip() and l[0] != '#') if a.direct else (): dirs[int(w[0], 16)] = ['func_' + y[2:].upper() for y in w[1:]]
    if a.direct:
        z = [y for w in (l.split() for l in open(a.direct, encoding='utf-8') if l.strip() and l[0] != '#') for y in w if not re.match(r'0x00[0-9A-F]{6}$', y)]; t = {y for q in dirs.values() for y in q}
        if z or t - set(p.f): raise SystemExit('%s: not written 0x00XXXXXX, or no function here: %s' % (a.direct, ' '.join(z + sorted(t - set(p.f)))))
    for rnd in range(20):
        p.handed(nat); p.exact = a.exact; e = Emit(p, dirs); e.mem = a.mem; bad = {}; txt = {}
        for n in sorted(nat):
            try: txt[n] = e.func(n)
            except Bad as x: bad[n] = str(x)
        if not bad: break
        for n in bad: p.why[n] = bad[n]; print('stays lifted: %s %s' % (n, bad[n][:120]))
        nat -= set(bad)
    if a.set and len(nat) != asked: raise SystemExit('set: %d of %d could be written' % (len(nat), asked))
    if want is not None and want != len(nat) and not skip: raise SystemExit('native functions: %d, the list says %d' % (len(nat), want))
    print('native functions: %d%s' % (len(nat), ', as the list says' if want is not None and not skip else ' (the list names no number)'))
    if a.brk:
        t = txt['func_' + a.brk]
        for i, l in enumerate(t):
            m = re.search(r'(vm_(?:read|write)(?:8|16|32|64)\(G(?!1 )\d+ \+ 0x)([0-9A-F]+)', l)
            if m: t[i] = l[:m.start(2)] + '%X' % (int(m.group(2), 16) + 4) + l[m.end(2):]; print('CONTROL, broken on purpose: %s:%s ->%s' % (a.brk, l, t[i])); break
        else: raise SystemExit('nothing to break in ' + a.brk)
    if a.mem:
        RB = re.compile(r'(?<!\()\bvm_read(8|16|32|64)\((G\d+) \+ 0x([0-9A-F]+)\)'); k = 0
        for n in txt:
            for i, l in enumerate(txt[n]):
                txt[n][i], q = RB.subn(r'pn_rb\1(&_mm, \2, 0x\3u)', l); k += q
        print('loads at base + constant, written short: %d' % k)
    if a.why: open(a.why, 'w', encoding='utf-8', newline='\n').write(''.join('%s %s\n' % (n[5:13], p.why.get(n, 'not asked for')) for n in sorted(p.f) if n not in nat))
    # the port's own way into a function (hook_lifted.py: hs_hook, hs_override) stays in front of it: none of those may be native
    own = set()
    for f in sorted(glob.glob(os.path.join(a.src, 'ppu_recomp_[0-9]*.cpp'))): own |= set(re.findall(r'\bhs_(?:hook|override)\(0x([0-9A-Fa-f]{8})', open(f, encoding='utf-8', errors='replace').read()))
    own = {'func_' + x.upper() for x in own}
    if not own or own & nat: raise SystemExit('hooked or overridden, yet native: %s (%d hooked)' % (sorted(own & nat), len(own)))
    print('hooked or overridden in this tree: %d functions, none native' % len(own))
    os.makedirs(a.out, exist_ok=True)
    def put(name, t):
        q = os.path.join(a.out, name)
        if not os.path.exists(q) or open(q, encoding='utf-8', errors='surrogateescape', newline='').read() != t: open(q, 'w', encoding='utf-8', errors='surrogateescape', newline='').write(t)
    marked = [0, 0]; R_OPEN = re.compile(r'vm_write64\((ctx->gpr\[1\] \+ -0x[0-9A-F]+), ctx->gpr\[1\]\);'); pre = None; way = 0; R = re.compile(r'^void (func_[0-9A-F]{8})\(ppu_context\* ctx\) \{', re.M)
    for f in sorted(glob.glob(os.path.join(a.src, '*'))):
        t = open(f, encoding='utf-8', errors='surrogateescape', newline='').read(); b = os.path.basename(f)
        if b.startswith('ppu_recomp_'):
            if pre is None: pre = t[:R.search(t).start()]
            def ins(m):
                nonlocal way
                if m.group(1) not in nat: return m.group(0)
                way += 1; return m.group(0) + ' PN_ENTRY(%s, 0x%Xu)' % (m.group(1)[5:], p.toc.get(m.group(1), 0) if m.group(1) in p.dep else 0)
            t = R.sub(ins, t)
            # the lifted code's saves of the caller's registers, which the native text leaves out: marked for the check (nothing in a normal build)
            out = []; cur = None
            for ln in t.split('\n'):
                m = R.match(ln)
                if m: cur = {re.sub(r'\s+', '', p.f[m.group(1)].ops[i][1]): v for i, v in p.eff[m.group(1)][1].items()} if m.group(1) in nat else None
                if 'vm_write64(ctx->gpr[1] + -0x' in ln:      # every frame that is opened, in every function
                    ln, k = R_OPEN.subn(r'\g<0> HS_PN_FR(\1, ctx->gpr[1]);', ln); marked[1] += k
                if cur and 'vm_write64(ctx->gpr[1] + 0x28, ctx->gpr[2]);' in ln:
                    ln = ln.replace('vm_write64(ctx->gpr[1] + 0x28, ctx->gpr[2]);', 'vm_write64(ctx->gpr[1] + 0x28, ctx->gpr[2]); HS_PN_SV(ctx->gpr[1] + 0x28, 8);'); marked[0] += 1
                elif cur and 'vm_write' in ln:
                    z = re.sub(r'\s+', '', R_V.sub(r'V\1', R_F.sub(r'F\1', R_G.sub(lambda q: 'G' + (q.group(1) or q.group(2)), ln)))); v = cur.get(z); q = re.search(r'vm_write\w+\((ctx->gpr\[1\] \+ -?0x[0-9A-F]+)', ln)
                    if v and q: ln = ln.rstrip('\r') + ' HS_PN_SV(%s, %d);' % (q.group(1), v[1]) + ('\r' if ln.endswith('\r') else ''); marked[0] += 1
                out.append(ln)
            t = '\n'.join(out)
        put(b, t)
    print('marked for the check: %d register saves, %d frames opened' % tuple(marked))
    if way != len(nat): raise SystemExit('ways in %d, functions %d' % (way, len(nat)))
    put('pn_protos.h', '#pragma once\n' + '\n'.join(e.proto(n) + ';' for n in sorted(nat)) + '\n')
    # neighbours by address go together: the game's linker put what works together side by side
    order = sorted(nat); tot = sum(len(txt[n]) for n in order); cut = tot / a.files + 1; k = 0; acc = 0; cur = []; made = set(); groups = []
    def flush():
        nonlocal cur, k
        if cur: groups.append(list(cur)); put('pn_%02d.cpp' % k, pre + '#include "ext/hs_replay.h"\n#include "pn_protos.h"\n' + ('#define HS_PN_MEM_OFF 4u\n' if a.mbrk == str(k) else '') + ('#include "ext/hs_pn_mem.h"\n' if a.mem else '') + '\n' + ('#undef vm_raw_st16   /* CONTROL: hs_pn_watch_st16 counts the stores on watched lines and, with HS_PN_DEAF=1, tells the watch of none */\nextern "C" int hs_pn_watch_st16(uint32_t ea, const void* s);\nstatic inline void pn_st16_w(uint64_t ea, const void* s) { const int deaf = hs_pn_watch_st16((uint32_t)ea, s); vm_raw_st16(ea, s); if (!deaf) hs_x_noted(ea, 16); }\n#define vm_raw_st16 pn_st16_w\nextern "C" void hs_pn_watch_st(uint32_t ea, uint64_t v, uint32_t n);\n' + ''.join('#undef vm_write%d\n#define vm_write%d(a, v) do { const uint64_t _wa = (a); const uint%d_t _wv = (uint%d_t)(v); hs_pn_watch_st((uint32_t)_wa, _wv, %d); vm_write%d_mm(&_mm, _wa, _wv); } while (0)\n' % (b, b, b, b, b // 8, b) for b in (8, 16, 32, 64)) if a.deaf else '') + '\n'.join('\n'.join(txt[n]) + e.wrapper(n) + '\n' for n in cur)); made.add('pn_%02d.cpp' % k); k += 1; cur = []
    for n in order:
        cur.append(n); acc += len(txt[n])
        if acc >= cut * (k + 1): flush()
    flush()
    if a.list:
        at = {n: 'pn_%02d' % i for i, ns in enumerate(groups) for n in ns}
        open(a.list, 'w', encoding='utf-8', newline='\n').write('# guest functions with a native version (scripts/native/ppu_native.py) and the file each is in; %d\n' % len(nat) + ''.join('0x%s %s\n' % (n[5:], at[n]) for n in order))
    dt = sorted({t for lr, t in e.made}); print('direct calls: %d sites asked for, %d made (%d site and target pairs, %d targets)' % (len(dirs), len({x for x, t in e.made}), len(e.made), len(dt)))
    b3 = lambda m: (1 if m & BIT['G3'] else 0) | (2 if m & BIT['F1'] else 0) | (4 if m & BIT['V2'] else 0)
    put('pn_table.cpp', '#include <cstdint>\nstruct pn_entry { uint32_t addr; uint8_t hard, must; uint16_t more; };\nextern "C" extern const pn_entry pn_table[];\nextern "C" extern const unsigned pn_table_n;\nconst pn_entry pn_table[] = {\n'
        + ''.join('  {0x%s, %d, %d, %d},\n' % (n[5:], b3(p.HARD[n]), b3(p.RES(n)), b3(p.MUST[n] & ~p.RES(n))) for n in order) + '};\nconst unsigned pn_table_n = %d;\n' % len(order)
        + 'struct ppu_context; struct pn_dtarget { uint32_t addr; void (*lifted)(ppu_context*); };\nextern "C" { extern const pn_dtarget pn_dtable[]; extern const unsigned pn_dtable_n; }\n'
        + ''.join('void %s(ppu_context*);\n' % t for t in dt) + 'const pn_dtarget pn_dtable[] = {\n' + ''.join('  {0x%s, %s},\n' % (t[5:], t) for t in dt) + '  {0, nullptr}};\nconst unsigned pn_dtable_n = %d;\n' % len(dt))
    for f in sorted(glob.glob(os.path.join(a.out, 'pn_[0-9]*.cpp'))):
        if os.path.basename(f) not in made: put(os.path.basename(f), '/* empty */\n')
    print('%d native functions, %d lines, %d files -> %s' % (len(nat), tot, k, a.out)); print('returns', dict(collections.Counter(p.ret_kind(n) for n in nat)))

if __name__ == '__main__': main()
