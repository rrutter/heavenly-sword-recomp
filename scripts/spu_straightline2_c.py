#!/usr/bin/env python3
"""Straight-line SPU float function -> C, with a memory model (second generator).

    spu_straightline2_c.py file.s lo hi name r3=in r4=o1 ... r1=sp  > out.inc

Like spu_straightline_c.py (symbolic execution of a scalar float function in
the preferred slot, independent ops batched four to an SPU float helper call),
for functions that read back what they stored (in-place updates) and whose
pointer arguments have no fixed alignment:

  * memory is tracked word by word: a load after a store to the same word gets
    the stored value, so every leaf of the generated code is the memory as it
    was on entry, all of it read before the first store;
  * a quadword load is a snapshot (the store counter at the load), and a word
    taken from it or inserted into it is accepted only where the result is the
    same for every alignment of the base: load, rotate count and insert mask
    congruent mod 16, and no store within 16 bytes on the same base between a
    quad's load and its store;
  * only the last store to each word is emitted.

What the caller of the generated function must guarantee (the generator prints
the regions): every base is a multiple of 4, and no written region overlaps
another base's region. Stack frame stores and the final r3 are printed as
comments for the wrapper to reproduce.
"""
import re, sys

lines = open(sys.argv[1]).read().split('\n')
lo, hi, name = int(sys.argv[2], 16), int(sys.argv[3], 16), sys.argv[4]
init = dict(a.split('=') for a in sys.argv[5:])
SYMS = list(dict.fromkeys(init.values()))

def const(v): return ('aff', (), v & 0xffffffff)
def add(x, y):
    if x[0] == 'aff' and y[0] == 'aff':
        d = dict(x[1])
        for k, v in y[1]: d[k] = d.get(k, 0) + v
        d = {k: v for k, v in d.items() if v}
        return ('aff', tuple(sorted(d.items())), (x[2] + y[2]) & 0xffffffff)
    raise SystemExit(f'non-affine add {x} {y}')
def sgn(c): return c - (1 << 32) if c >= (1 << 31) else c

env = {r: ('aff', ((s, 1),), 0) for r, s in init.items()}
def get(r):
    if r not in env: env[r] = ('unk', r)
    return env[r]

stores = []        # (addr_aff, float node, pc) in program order
stack = {}; stack_order = []
loads = []         # (addr_aff) word reads of entry memory, for the region report

def mem_word(ad, ver):
    """The word at ad as of store counter ver: the last store to it, or entry memory."""
    for a2, v, _ in reversed(stores[:ver]):
        if a2 == ad: return v
    return ('w', ad)

def word_of(q, rot, pc):
    """Preferred-slot word of quad q rotated left by rot (an aff value or an int)."""
    _, ad, ver = q
    if not ad[1]:                                  # absolute address: alignment known
        r = rot if isinstance(rot, int) else (rot[2] if not rot[1] else None)
        if r is None: raise SystemExit(f'{pc:05X}: rotate of an absolute quad by a pointer')
        if r & 3: raise SystemExit(f'{pc:05X}: rotate not a multiple of 4')
        w = ('aff', (), (ad[2] & ~15) + (r & 15))
    else:
        if isinstance(rot, int) or rot[1] != ad[1] or (sgn(rot[2]) - sgn(ad[2])) % 16:
            raise SystemExit(f'{pc:05X}: word of quad at {ad} by {rot} depends on the alignment')
        w = ad
    if w[2] & 3 and not w[1]: raise SystemExit(f'{pc:05X}: unaligned word')
    return mem_word(w, ver)

def as_float(x, pc):
    if x[0] == 'quad':
        if x[1][1]: raise SystemExit(f'{pc:05X}: a loaded quad used as a float without a rotate (depends on the alignment)')
        return word_of(x, 0, pc)
    if x[0] in ('w', 'fa', 'fs', 'fm', 'fma', 'fms', 'fnms'): return x
    raise SystemExit(f'{pc:05X}: not a float {x}')

for l in lines:
    m = re.match(r'([0-9A-F]{5,8})\s+(\S+)\s*(.*)', l)
    if not m: continue
    a = int(m.group(1), 16)
    if a < lo or a >= hi: continue
    op = m.group(2); ops = [x.strip().replace('$', '') for x in m.group(3).split(',')] if m.group(3).strip() else []
    def memop(s):
        mm = re.match(r'(-?0x[0-9A-Fa-f]+|-?\d+)\((r\d+)\)', s)
        return add(get(mm.group(2)), const(int(mm.group(1), 0)))
    if op in ('nop', 'lnop', 'hbra', 'hbr', 'hbrr'): continue
    if op == 'bi': break
    if op in ('il', 'ila'): env[ops[0]] = const(int(ops[1], 0))
    elif op == 'ilhu': env[ops[0]] = const(int(ops[1], 0) << 16)
    elif op == 'iohl':
        x = get(ops[0])
        if x[0] != 'aff' or x[1]: raise SystemExit(f'{a:05X}: iohl')
        env[ops[0]] = const(x[2] | int(ops[1], 0))
    elif op == 'a': env[ops[0]] = add(get(ops[1]), get(ops[2]))
    elif op == 'ai': env[ops[0]] = add(get(ops[1]), const(int(ops[2], 0)))
    elif op in ('ori', 'shlqbyi') and int(ops[2], 0) == 0: env[ops[0]] = get(ops[1])
    elif op in ('lqx', 'lqd', 'lqa'):
        ad = add(get(ops[1]), get(ops[2])) if op == 'lqx' else (memop(ops[1]) if op == 'lqd' else const(int(ops[1], 0)))
        if any(k == 'sp' for k, _ in ad[1]):
            if len(ad[1]) != 1 or ad[2] & 15: raise SystemExit(f'{a:05X}: stack address {ad}')
            if ad not in stack: raise SystemExit(f'{a:05X}: stack load before store')
            env[ops[0]] = stack[ad]
        else:
            env[ops[0]] = ('quad', ad, len(stores))
    elif op == 'rotqby':
        q = get(ops[1]); s = get(ops[2])
        if q[0] != 'quad' or s[0] != 'aff': raise SystemExit(f'{a:05X}: rotqby {q} {s}')
        env[ops[0]] = word_of(q, s, a)
    elif op == 'rotqbyi':
        q = get(ops[1])
        if q[0] != 'quad': raise SystemExit(f'{a:05X}: rotqbyi of {q}')
        env[ops[0]] = word_of(q, int(ops[2], 0), a)
    elif op in ('fa', 'fs', 'fm'): env[ops[0]] = (op, as_float(get(ops[1]), a), as_float(get(ops[2]), a))
    elif op in ('fma', 'fms', 'fnms'): env[ops[0]] = (op, as_float(get(ops[1]), a), as_float(get(ops[2]), a), as_float(get(ops[3]), a))
    elif op == 'cwd': env[ops[0]] = ('mask', add(get(ops[1]), const(int(ops[2], 0))))
    elif op == 'cwx': env[ops[0]] = ('mask', add(get(ops[1]), get(ops[2])))
    elif op == 'shufb':
        v, q, mk = get(ops[1]), get(ops[2]), get(ops[3])
        if q[0] != 'quad' or mk[0] != 'mask': raise SystemExit(f'{a:05X}: shufb {q[0]} {mk[0]}')
        env[ops[0]] = ('wst', as_float(v, a), mk[1], q)
    elif op in ('stqd', 'stqx'):
        ad = memop(ops[1]) if op == 'stqd' else add(get(ops[1]), get(ops[2]))
        v = get(ops[0])
        if any(k == 'sp' for k, _ in ad[1]):
            if len(ad[1]) != 1 or ad[2] & 15: raise SystemExit(f'{a:05X}: stack address {ad}')
            stack[ad] = v; stack_order.append((ad, v, ops[0]))
        elif v[0] == 'wst':
            _, fv, mk, q = v
            if not ad[1]: raise SystemExit(f'{a:05X}: store to an absolute address')
            if q[1] != ad or mk[1] != ad[1] or (sgn(mk[2]) - sgn(ad[2])) % 16:
                raise SystemExit(f'{a:05X}: store at {ad} of a quad from {q[1]} with the mask of {mk}')
            for a2, _, pc2 in stores[q[2]:]:
                if a2[1] == ad[1] and 0 < abs(sgn(a2[2]) - sgn(ad[2])) < 16:
                    raise SystemExit(f'{a:05X}: store at {ad} after the store at {pc2:05X} into what may be the same quad')
            stores.append((ad, fv, a))
        else:
            raise SystemExit(f'{a:05X}: store of {v[0]}')
    else:
        raise SystemExit(f'{a:05X}: unhandled {op} {ops}')

final = {}
for ad, v, _ in stores: final[ad] = v          # the last store to each word wins
final = list(final.items())

nodes = {}; order = []
def visit(n):
    if n in nodes: return nodes[n]
    lv = 0 if n[0] == 'w' else 1 + max(visit(c)[1] for c in n[1:])
    nodes[n] = (len(order), lv); order.append(n)
    return nodes[n]
for _, v in final: visit(v)

def cexpr(ad):
    terms = [k if v == 1 else f'{v}u*{k}' for k, v in ad[1]]
    if ad[2] or not terms: terms.append(f'0x{ad[2] & 0xffffffff:X}u')
    return ' + '.join(terms)

out = []; P = out.append
args = ', '.join(f'uint32_t {s}' for s in SYMS if s != 'sp')
P(f'/* generated by spu_straightline2_c.py from 0x{lo:X}-0x{hi:X}: {len(order)} values, {len(stores)} word stores ({len(final)} words) */')
reg = {}
for n in order:
    if n[0] == 'w':
        b = n[1][1][0][0] if n[1][1] else 'abs'
        r = reg.setdefault(b, [None, None, None, None]); c = sgn(n[1][2]) if n[1][1] else n[1][2]
        r[0] = c if r[0] is None else min(r[0], c); r[1] = c if r[1] is None else max(r[1], c)
for ad, _ in final:
    b = ad[1][0][0]; r = reg.setdefault(b, [None, None, None, None]); c = sgn(ad[2])
    r[2] = c if r[2] is None else min(r[2], c); r[3] = c if r[3] is None else max(r[3], c)
P('/* regions (first and last word offset): ' + '; '.join(
    f'{b}: reads {"-" if r[0] is None else "0x%X..0x%X" % (r[0], r[1])}, writes {"-" if r[2] is None else "0x%X..0x%X" % (r[2], r[3])}' for b, r in reg.items()) + ' */')
P(f'static void {name}(uint8_t* ls, {args})')
P('{')
P(f'    uint32_t v[{len(order)}];')
for n in order:
    if n[0] == 'w': P(f'    v[{nodes[n][0]}] = ls_w(ls, {cexpr(n[1])});')
maxlv = max(lv for _, lv in nodes.values())
nops = 0
for lv in range(1, maxlv + 1):
    for op in ('fa', 'fs', 'fm', 'fma', 'fms', 'fnms'):
        group = [n for n in order if n[0] == op and nodes[n][1] == lv]
        for i in range(0, len(group), 4):
            g = group[i:i + 4]; nops += 1
            ar = len(g[0]) - 1
            P('    {')
            P('        u128 ' + ', '.join(f'x{k}' for k in range(ar)) + ';')
            for k in range(ar):
                P('        ' + ' '.join(f'x{k}._u32[{j}] = {("v[%d]" % nodes[g[j][k + 1]][0]) if j < len(g) else "0"};' for j in range(4)))
            P(f'        const u128 r = spu_{op}(' + ', '.join(f'x{k}' for k in range(ar)) + ');')
            P('        ' + ' '.join(f'v[{nodes[g[j]][0]}] = r._u32[{j}];' for j in range(len(g))))
            P('    }')
for ad, n in final:
    P(f'    ls_put_w(ls, {cexpr(ad)}, v[{nodes[n][0]}]);')
P('}')
P(f'/* {nops} vector ops for {sum(1 for n in order if n[0] != "w")} scalar ops, depth {maxlv}, {sum(1 for n in order if n[0] == "w")} words read */')
def describe(v):
    if v[0] == 'aff': return 'value ' + cexpr(v)
    if v[0] == 'mask': return 'cwd mask of ' + cexpr(v[1])
    if v[0] == 'unk': return 'entry ' + v[1]
    if v[0] == 'quad': return 'quad loaded from ' + cexpr(v[1])
    return v[0]
# The stack frame, as whole registers: every value here is lane-wise the same
# function of the entry registers (il/ilhu/iohl splat, a/ai add lane by lane), a
# cwd mask (a function of the preferred-slot address) or an entry register.
REG = {v: int(k[1:]) for k, v in init.items()}
def lane_expr(v, lane):
    terms = [(f'ctx->gpr[{REG[k]}]._u32[{lane}]' if c == 1 else f'{c}u * ctx->gpr[{REG[k]}]._u32[{lane}]') for k, c in v[1]]
    if v[2] or not terms: terms.append(f'0x{v[2]:X}u')
    return ' + '.join(terms)
P(f'static void {name}_frame(uint8_t* ls, const spu_context* ctx)')
P('{')
P('    u128 q;')
for ad, v, r in stack_order:
    where = f'ctx->gpr[{REG["sp"]}]._u32[0] + 0x{ad[2]:X}u'
    if v[0] == 'unk': P(f'    ls_put_q(ls, {where}, &ctx->gpr[{int(v[1][1:])}]);')
    elif v[0] == 'aff':
        P('    ' + ' '.join(f'q._u32[{k}] = {lane_expr(v, k)};' for k in range(4)) + f' ls_put_q(ls, {where}, &q);')
    elif v[0] == 'mask': P(f'    q = cwd_mask({lane_expr(v[1], 0)}); ls_put_q(ls, {where}, &q);')
    else: P(f'#error stack store of {v[0]} at {cexpr(ad)}')
P('}')
P('/* stack stores (sp = r1 at entry), in order: */')
for ad, v, r in stack_order: P(f'/*   [{cexpr(ad)}] = {r}: {describe(v)} */')
for r in ('r1', 'r3'):
    v = env.get(r); P(f'/* final {r}: {describe(v) if v else "?"} */')
print('\n'.join(out))
