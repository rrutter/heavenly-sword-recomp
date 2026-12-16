# sym2.py: symbolic execution of a straight-line SPU float function (scalar, preferred slot)
# -> C source computing the same values with 4-lane SPU float helpers, batching independent
# ops of the same kind. Handles: address arithmetic on base symbols (assumed 16-aligned),
# lq*/rotqby/rotqbyi word loads, lqa constants, fa/fs/fm/fma/fms/fnms, cwd+shufb+stqd word
# stores, stack frame (stqd/lqd of whole registers relative to r1).
# usage: sym2.py file.s lo hi name r3=o0 r4=o1 r5=in r1=sp  > out.c
import sys, re
lines = open(sys.argv[1]).read().split('\n')
lo, hi, name = int(sys.argv[2], 16), int(sys.argv[3], 16), sys.argv[4]
init = dict(a.split('=') for a in sys.argv[5:])
# r3=a3+12: the register is a 16-aligned base a3 plus 12 (its known alignment mod 16);
# the generated function takes a3 (= r3 - 12).
INIT_OFF = {}
for r, v in list(init.items()):
    if '+' in v: v, k = v.split('+'); init[r] = v; INIT_OFF[r] = int(k, 0)
SYMS = list(dict.fromkeys(init.values()))

def aff(d, c=0): return ('aff', tuple(sorted((k, v) for k, v in d.items() if v)), c)
def const(v): return aff({}, v)
PTRS = {}
def asaff(x):
    if x[0] == 'quad' and not x[1][1]: x = ('w', ('aff', (), x[1][2] & ~15))
    if x[0] == 'w' and not x[1][1]:      # pointer loaded from a constant address: new base symbol
        nm = f'p{x[1][2]:X}'; PTRS[nm] = x[1][2]; return aff({nm: 1})
    return x
def add(x, y):
    x, y = asaff(x), asaff(y)
    if x[0] == 'aff' and y[0] == 'aff':
        d = dict(x[1])
        for k, v in y[1]: d[k] = d.get(k, 0) + v
        return aff(d, x[2] + y[2])
    raise SystemExit(f'non-affine add {x} {y}')

env = {}
for r, s in init.items(): env[r] = aff({s: 1}, INIT_OFF.get(r, 0))
def get(r):
    if r not in env: env[r] = ('unk', r)
    return env[r]

def align(a): return ('aff', a[1], a[2] & ~15)
def word_at(q, off_in_quad):
    a = q[1]
    return ('w', ('aff', a[1], (a[2] & ~15) + (off_in_quad & 15)))
def as_float(x):
    if x[0] == 'quad': return word_at(x, 0)
    if x[0] in ('w', 'fa', 'fs', 'fm', 'fma', 'fms', 'fnms'): return x
    raise SystemExit(f'not a float {x}')

stores = []        # (addr_aff, float node)  word stores, in order
stack = {}         # addr_aff -> value (whole quad stores relative to sp)
stack_order = []
quad_loaded = {}   # aligned addr -> index in stores at load time (RMW check)
t = 0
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
    elif op == 'ilhu': env[ops[0]] = const((int(ops[1], 0) << 16) & 0xffffffff)
    elif op == 'iohl': x = get(ops[0]); env[ops[0]] = const(x[2] | int(ops[1], 0))
    elif op == 'a': env[ops[0]] = add(get(ops[1]), get(ops[2]))
    elif op == 'ai': env[ops[0]] = add(get(ops[1]), const(int(ops[2], 0)))
    elif op in ('ori', 'shlqbyi') and int(ops[2], 0) == 0: env[ops[0]] = get(ops[1])
    elif op in ('lqx', 'lqd', 'lqa'):
        ad = add(get(ops[1]), get(ops[2])) if op == 'lqx' else (memop(ops[1]) if op == 'lqd' else const(int(ops[1], 0)))
        al = align(ad)
        if any(k == 'sp' for k, _ in ad[1]):
            if al not in stack: raise SystemExit(f'stack load before store {hex(a)}')
            env[ops[0]] = stack[al]
        else:
            env[ops[0]] = ('quad', ad)
            quad_loaded[(ops[0], al)] = len(stores)
    elif op == 'rotqby':
        q = get(ops[1]); s = asaff(get(ops[2]))
        if q[0] != 'quad' or s[0] != 'aff' or s[1] != q[1][1]: raise SystemExit(f'rotqby {hex(a)} {q} {s}')
        env[ops[0]] = word_at(q, s[2])
    elif op == 'rotqbyi':
        q = get(ops[1])
        if q[0] != 'quad': raise SystemExit(f'rotqbyi {hex(a)}')
        env[ops[0]] = word_at(q, (q[1][2] & 15) * 0 + int(ops[2], 0) + 0) if False else ('w', ('aff', q[1][1], (q[1][2] & ~15) + (int(ops[2], 0) & 15)))
    elif op in ('fa', 'fs', 'fm'): env[ops[0]] = (op, as_float(get(ops[1])), as_float(get(ops[2])))
    elif op in ('fma', 'fms', 'fnms'): env[ops[0]] = (op, as_float(get(ops[1])), as_float(get(ops[2])), as_float(get(ops[3])))
    elif op == 'cwd':
        env[ops[0]] = ('mask', add(get(ops[1]), const(int(ops[2], 0))))
    elif op == 'cwx':
        env[ops[0]] = ('mask', add(get(ops[1]), get(ops[2])))
    elif op == 'shufb':
        v, q, mk = get(ops[1]), get(ops[2]), get(ops[3])
        if q[0] != 'quad' or mk[0] != 'mask': raise SystemExit(f'shufb {hex(a)}')
        env[ops[0]] = ('wst', as_float(v), mk[1], q, ops[2])
    elif op == 'stqd' or op == 'stqx':
        ad = memop(ops[1]) if op == 'stqd' else add(get(ops[1]), get(ops[2]))
        v = get(ops[0])
        if any(k == 'sp' for k, _ in ad[1]):
            stack[align(ad)] = v; stack_order.append((align(ad), v))
        elif v[0] == 'wst':
            # word store: the quad at ad, the word the cwd mask selects. With the mask's
            # address congruent to ad mod 16 (same base) the word is at ad for any 4-aligned
            # base, so output bases need not be 16-aligned.
            if v[3][1] != ad or v[2][1] != ad[1] or (v[2][2] - ad[2]) % 16:
                raise SystemExit(f'store addr {hex(a)}: quad {v[3][1]} mask {v[2]} at {ad}')
            wa = ad
            # no other store that can share this quad (|delta| < 16, same base) since the load
            if any(s[0][1] == ad[1] and abs(s[0][2] - ad[2]) < 16
                   for s in stores[quad_loaded.get((v[4], align(v[3][1])), 0):]):
                raise SystemExit(f'RMW interleave {hex(a)} at {ad}')
            stores.append((wa, v[1]))
        else:
            raise SystemExit(f'store of {v} at {hex(a)}')
    else:
        raise SystemExit(f'unhandled {hex(a)} {op} {ops}')

# ---- DAG -> C
nodes = {}; order = []
def visit(n):
    if n in nodes: return nodes[n]
    if n[0] == 'w': lv = 0
    else: lv = 1 + max(visit(c)[1] for c in n[1:])
    nodes[n] = (len(order), lv); order.append(n)
    return nodes[n]
for _, v in stores: visit(v)

def cexpr_addr(ad):
    terms = [k if v == 1 else f'{v}u*{k}' for k, v in ad[1]]
    terms.append(f'0x{ad[2] & 0xffffffff:X}u') if ad[2] or not terms else None
    return ' + '.join(terms)

out = []
P = out.append
args = ', '.join(f'uint32_t {s}' for s in SYMS if s != 'sp')
P(f'/* pointer symbols (must be 16-aligned): ' + ', '.join(f'{k} = ls_w(0x{v:X})' for k, v in PTRS.items()) + ' */')
P(f'/* generated by sym2.py from {sys.argv[1]} 0x{lo:X}-0x{hi:X}: {len(order)} values, {len(stores)} word stores */')
P(f'static void {name}(uint8_t* ls, {args})')
P('{')
for k, v in PTRS.items(): P(f'    const uint32_t {k} = ls_w(ls, 0x{v:X}u);')
P(f'    uint32_t v[{len(order)}];')
for n in order:
    if n[0] == 'w': P(f'    v[{nodes[n][0]}] = ls_w(ls, {cexpr_addr(n[1])});')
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
for ad, n in stores:
    P(f'    ls_put_w(ls, {cexpr_addr(ad)}, v[{nodes[n][0]}]);')
P('}')
P(f'/* {nops} vector ops for {sum(1 for n in order if n[0] != "w")} scalar ops, depth {maxlv} */')
# stack side effects and final register file description
P(f'/* stack stores (sp = r1 at entry): */')
for ad, v in stack_order:
    P(f'/*   [{cexpr_addr(ad)}] = {v[0]} {v[1] if v[0] in ("unk",) else (cexpr_addr(v[1]) if v[0] in ("mask",) else (cexpr_addr(v) if v[0]=="aff" else ""))} */')
for r in ('r3',):
    v = env.get(r)
    P(f'/* final {r}: {v[0]} {cexpr_addr(v[1]) if v and v[0] in ("mask","quad") else (cexpr_addr(v) if v and v[0]=="aff" else "")} */')
print('\n'.join(out))
