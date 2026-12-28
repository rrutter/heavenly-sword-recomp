"""ppu_ir.py: the lifted PPU functions as a small list of operations with the registers each reads and writes.

parse_dir(recompiled dir) -> { name: Fn }. The input is ppu_lifter.py's output after the passes of lift.sh; its
statements have under a thousand shapes (forms.py), so each line is recognised by pattern. A line this file does not
know makes its function OPAQUE: it is never rewritten, and a caller treats it as reading and writing everything.

Registers are bits: G0-31 = 0-31, F0-31 = 32-63, V0-31 = 64-95, C0-C7 = 96-103 (the 4-bit condition fields, C0 = the
lowest four bits of ctx->cr = the PowerPC's cr7), CTR 104, XER 105 (only its carry bit is ever set in this title), LR 106.
In the converted text a register is the plain name (G3, F1, V2, C0, CTR, XER, LR).
"""
import re, os, sys, pickle, multiprocessing as mp

NAMES = ['G%d' % i for i in range(32)] + ['F%d' % i for i in range(32)] + ['V%d' % i for i in range(32)] + ['C%d' % i for i in range(8)] + ['CTR', 'XER', 'LR']
BIT = {n: 1 << i for i, n in enumerate(NAMES)}
TOK = re.compile(r'\b(G[12]?\d|G3[01]|F[12]?\d|F3[01]|V[12]?\d|V3[01]|C[0-7]|CTR|XER|LR)\b')
ALL = (1 << 107) - 1

def bits(names):
    r = 0
    for n in names: r |= BIT[n]
    return r
def names(mask): return [n for i, n in enumerate(NAMES) if mask >> i & 1]

class Fn:
    __slots__ = ('name', 'file', 'ops', 'opaque', 'why', 'line')
    def __init__(s, name, file, line): s.name = name; s.file = file; s.ops = []; s.opaque = False; s.why = ''; s.line = line

# op = (kind, text, uses, defs, extra)
#  label  text = name
#  stmt   text
#  br     text = condition ('' = always), extra = label        (falls through when conditional)
#  sw     text, extra = [(value, label)], default = an indirect jump
#  ret    text = condition
#  tail   text = condition, extra = target function
#  call   extra = (target, return address)
#  icall  extra = return address ; itail: indirect jump, then return
#  sys, hle (extra = nid), fence -> stmt

class Bad(Exception): pass

R_G = re.compile(r'ctx->gpr\[(\d+)\]|PPU_G\((\d+)\)'); R_F = re.compile(r'ctx->fpr\[(\d+)\]'); R_V = re.compile(r'ctx->vr\[(\d+)\]')
def regs(s):
    s = R_G.sub(lambda m: 'G' + (m.group(1) or m.group(2)), s); s = R_F.sub(r'F\1', s); s = R_V.sub(r'V\1', s)
    return s.replace('ctx->lr', 'LR').replace('PPU_CTR', 'CTR')

R_CMP = re.compile(r'uint32_t cr_val = (.*?)( \| PPU_SO\(ctx\))?; PPU_CR = \(PPU_CR & ~\(0xFu << (\d+)\)\) \| \(cr_val << (\d+)\); \}$')
R_CRB = re.compile(r'\(\(PPU_CR >> (\d+)\) & 1\)')
R_CRO = re.compile(r'\(PPU_CR >> \(31 - (\d+)\)\) & 1')
R_CRW = re.compile(r'PPU_CR = \(PPU_CR & ~\(1u << \(31 - (\d+)\)\)\) \| \((.*) << \(31 - (\d+)\)\);')
R_MTC = re.compile(r'^PPU_CR = \(PPU_CR & 0x([0-9A-F]{8})u\) \| \(\(uint32_t\)(\w+) & 0x([0-9A-F]{8})u\);$')
FULLCR = '(%s)' % ' | '.join('(C%d << %d)' % (i, 4 * i) for i in range(8))
def crs(s):
    m = R_CMP.search(s)
    if m:
        if m.group(3) != m.group(4) or int(m.group(3)) % 4: raise Bad('cmp ' + s)
        s = s[:m.start()] + 'C%d = %s; }' % (int(m.group(3)) // 4, m.group(1))
    s = R_CRB.sub(lambda m: '((C%d >> %d) & 1)' % (int(m.group(1)) // 4, int(m.group(1)) % 4), s)
    s = R_CRO.sub(lambda m: '(C%d >> %d) & 1' % ((31 - int(m.group(1))) // 4, (31 - int(m.group(1))) % 4), s)
    m = R_CRW.search(s)
    if m:
        if m.group(1) != m.group(3): raise Bad('crop ' + s)
        n = 31 - int(m.group(1)); s = s[:m.start()] + 'C%d = (C%d & ~(1u << %d)) | (%s << %d);' % (n // 4, n // 4, n % 4, m.group(2), n % 4) + s[m.end():]
    m = re.match(r'^\{ uint32_t field = \(PPU_CR >> (\d+)\) & 0xF; PPU_CR = \(PPU_CR & ~\(0xFu << (\d+)\)\) \| \(field << (\d+)\); \}$', s)
    if m: s = 'C%d = C%d;' % (int(m.group(2)) // 4, int(m.group(1)) // 4)
    s = s.replace(' _c |= (uint32_t)PPU_SO(ctx); PPU_CR = (PPU_CR & 0x0FFFFFFFu) | (_c << 28);', ' C7 = _c;')
    s = s.replace('PPU_CR = (PPU_CR & ~0x0F000000u) | ((ctx->fpscr >> 4) & 0x0F000000u);', 'C6 = (ctx->fpscr >> 28) & 15u;')
    s = s.replace('PPU_CR = (PPU_CR & ~0xF0u) | (_c6 << 4);', 'C1 = _c6 & 0xFu;')
    s = s.replace('PPU_CR = (PPU_CR & ~(0xFu << 28)) | (_sc ? (2u << 28) : 0u) | ((PPU_XER >> 31) << 28);', 'C7 = _sc ? 2u : 0u;')
    m = R_MTC.match(s)
    if m:
        k = int(m.group(1), 16); w = int(m.group(3), 16)
        if k ^ w != 0xFFFFFFFF: raise Bad('mtcrf ' + s)
        fs = [i for i in range(8) if (w >> 4 * i) & 15]
        if any(((w >> 4 * i) & 15) != 15 for i in fs): raise Bad('mtcrf mask ' + s)
        s = '{ uint32_t _t = (uint32_t)%s; %s }' % (m.group(2), ' '.join('C%d = (_t >> %d) & 15u;' % (i, 4 * i) for i in fs))
    m = re.match(r'^(\w+) = PPU_CR(?: & 0x([0-9A-F]{8})u)?;$', s)
    if m:
        w = int(m.group(2), 16) if m.group(2) else 0xFFFFFFFF; fs = [i for i in range(8) if (w >> 4 * i) & 15]
        if any(((w >> 4 * i) & 15) != 15 for i in fs): raise Bad('mfocrf mask ' + s)
        s = '%s = (uint32_t)(%s);' % (m.group(1), ' | '.join('(C%d << %d)' % (i, 4 * i) for i in fs))
    if s.startswith('PPU_CR = '):
        m = re.match(r'^PPU_CR = \(uint32_t\)(\w+);$', s)
        if m: s = '{ uint32_t _t = (uint32_t)%s; %s }' % (m.group(1), ' '.join('C%d = (_t >> %d) & 15u;' % (i, 4 * i) for i in range(8)))
    if 'PPU_CR' in s: raise Bad('cr ' + s)
    # the carry is the only XER bit this title can set (no PPU_SO_LIVE), so an update of the carry is a full write
    s = s.replace('PPU_XER = (PPU_XER & ~(1u << 29)) | ', 'XER = ').replace('&PPU_XER', '&XER').replace('PPU_XER', 'XER')
    return s

R_ASG = re.compile(r'^\s*(?:\{\s*)?(%s)\s*(\+?=)(?!=)(.*)$' % TOK.pattern.strip(r'\b').join(['', '']) if False else r'^\s*\{?\s*((?:G|F|V)\d+|C[0-7]|CTR|XER|LR)\s*(\+?=)(?!=)(.*)$')
def usedef(s):
    """registers read before being written, registers written for certain, by one converted statement"""
    if '/*hs_replay*/' in s: return sum({BIT[t] for t in TOK.findall(s)}), 0
    u = d = 0
    body = s.strip()
    if body.startswith('{') and body.endswith('}'): body = body[1:-1]
    if 'uint32_t t[4]' in body or 'for(' in body or 'for (' in body or re.search(r'\bd ?= ?\(uint\d+_t\*\)', body):
        # vector shapes with pointers d (the target) and a, b, c
        dd = 0
        m = re.search(r'memcpy\(&(V\d+), \w+, 16\);\s*$', body)
        if m and len(re.findall(r'memcpy\(&V', body)) == 1:
            dd = BIT[m.group(1)]; body = body[:m.start()]; us = 0
            for t in TOK.findall(body): us |= BIT[t]
            return us, dd
        m = re.search(r'\bd ?= ?\((uint\d+|int\d+|float)(?:_t)?\*\)&?(V\d+)', body)
        if m:
            full = ('d[0] = d[1] = d[2] = d[3]' in body or 'memcpy(d,' in body or 'memcpy(d ,' in body or
                    (m.group(1) == 'uint64' and re.search(r'd\[0\] ?=', body) and re.search(r'd\[1\] ?=', body)) or
                    (m.group(1) == 'uint64' and 'i<2' in body and 'd[i]' in body) or (m.group(1) in ('uint32', 'int32', 'float') and 'i<4' in body and re.search(r'd\[i\] ?=', body)))
            if full: dd = BIT[m.group(2)]; body = body[:m.start()] + body[m.end():]
            else: dd = 0
        m = re.match(r'^\s*uint8_t\* p=\(uint8_t\*\)&(V\d+); uint16_t hv=\(uint16_t\)\(\(int16_t\)-?\d+\); for\(int i=0;i<8;i\+\+\)\{ p\[i\*2\]=', body)
        if m: return 0, BIT[m.group(1)]
        m = re.search(r'ppu_vstu4\(&(V\d+),', body)
        if m: dd |= BIT[m.group(1)]; body = body[:m.start()] + body[m.end():]
        us = 0
        for t in TOK.findall(body): us |= BIT[t]
        may = 0
        m = re.search(r'\bd ?= ?\(\w+\*\)&?(V\d+)', body)
        if m: return us, BIT[m.group(1)]     # partly written: read and written
        if not dd: raise Bad('vector shape ' + s)
        return us, dd
    for q in body.split(';'):
        q = q.strip()
        if not q: continue
        w = 0; r = q
        m = R_ASG.match(q)
        if m:
            w = BIT[m.group(1)]; r = m.group(3) + (' ' + m.group(1) if m.group(2) == '+=' else '')
            m2 = re.match(r'^\s*(G\d+|F\d+)\s*=(?!=)(.*)$', m.group(3))
            if m2: raise Bad('chain ' + s)
        else:
            m = re.match(r'^memcpy\(&(F\d+|V\d+), ', q)
            if m: w = BIT[m.group(1)]; r = q[m.end():]
            else:
                m = re.match(r'^(?:\(void\)|uint32_t _c6 = )?(vmx_\w+|vm_raw_ld16|ppu_vstu4)\(&(V\d+), ?', q)
                if m: w = BIT[m.group(2)]; r = q[m.end():]
        for x in re.findall(r'ppc_sra[wd]\(&(XER),', r): w |= BIT['XER']
        r = r.replace('&XER', '')
        for t in TOK.findall(r):
            if not d & BIT[t]: u |= BIT[t]
        if '&' in r:
            for t in re.findall(r'(?<![&\w)\]] )(?<!&)&((?:G|F)\d+|CTR)\b', r):
                if not re.search(r'memcpy\(&\w+, &' + t, r): raise Bad('address of a register ' + s)
        d |= w
    return u, d

KNOWN_CTX = re.compile(r'ctx->(?:vscr|fpscr|vrsave|reserve_addr|reserve_value|reserve_valid|thread_id)\b')
FL = re.compile(r'PPU_(?:CR|CTR|XER)_(?:FLUSH|RELOAD|LOAD)\s*|PPU_NV_(?:BEFORE|DECL)\s*|PPU_NV_AFTER\(0x[0-9A-F]+u\)\s*|PPU_NV_LD\(\d+\)\s*|PPU_NVF\s*|PPU_NVR\s*|PPU_MM_SNAP\s*')
R_TL = re.compile(r'^\{?\s*g_trampoline_fn = \(void\(\*\)\(void\*\)\)(func_[0-9A-F]{8}); \{? ?return; ?\}? ?\}?$')
def line_ops(raw, ops):
    s = raw.strip()
    s = FL.sub('', s).strip()
    if not s or s in ('{ }', ';'): return
    if s.startswith('/*') and s.rstrip(';').endswith('*/') and s.count('/*') == 1:
        if 'TODO' in s: ops.append(('todo', s, 0, 0, None))
        return
    m = re.match(r'^(loc_[0-9A-F]{8}):;?$', s)
    if m: ops.append(('label', m.group(1), 0, 0, None)); return
    if s in ('return;', '{ return; }'): ops.append(('ret', '', 0, 0, None)); return
    m = re.match(r'^goto (loc_[0-9A-F]{8});$', s)
    if m: ops.append(('br', '', 0, 0, m.group(1))); return
    m = R_TL.match(s)
    if m: ops.append(('tail', '', 0, 0, m.group(1))); return
    if s.startswith('if ('):
        dep = 0
        for i, ch in enumerate(s):
            if ch == '(': dep += 1
            elif ch == ')':
                dep -= 1
                if dep == 0: break
        cond = crs(regs(s[4:i])); rest = s[i + 1:].strip()
        u = 0
        for t in TOK.findall(cond): u |= BIT[t]
        d = BIT['CTR'] if '--CTR' in cond else 0
        m = re.match(r'^goto (loc_[0-9A-F]{8});$', rest)
        if m: ops.append(('br', cond, u, d, m.group(1))); return
        if rest in ('return;', '{ return; }'): ops.append(('ret', cond, u, d, None)); return
        m = R_TL.match(rest) or R_TL.match(re.sub(r'^\{\s*(.*)\}$', r'\1', rest).strip())
        if m: ops.append(('tail', cond, u, d, m.group(1))); return
        if rest in ('{ ps3_indirect_call(ctx); return; }',): ops.append(('itail', cond, u, d, None)); return
        raise Bad('if ' + s[:160])
    if s.startswith('switch ((uint32_t)CTR)') or s.startswith('switch ((uint32_t)PPU_CTR)'):
        cs = re.findall(r'case 0x([0-9A-F]+)u: goto (loc_[0-9A-F]{8});', s)
        r = s[s.index('default:'):]
        if not re.match(r'^default: ps3_indirect_call\(ctx\); (?:\{ )?return; (?:\} )?\}(?: \{ \}| \{ return; \}| return;)?$', r): raise Bad('switch ' + r[:160])
        ops.append(('sw', '', BIT['CTR'], 0, [(int(a, 16), b) for a, b in cs])); return
    if s.startswith('ps3_hle_call('):
        m = re.match(r'^ps3_hle_call\(0x([0-9A-F]+)u, ctx\); return;', s)
        if not m: raise Bad('hle ' + s)
        ops.append(('hle', '', 0, 0, int(m.group(1), 16))); ops.append(('ret', '', 0, 0, None)); return
    if s == 'lv2_syscall(ctx);': ops.append(('sys', '', 0, 0, None)); return
    if s.startswith('PPU_FENCE('): ops.append(('stmt', s, 0, 0, 'fence')); return
    if s in ('ps3_indirect_call(ctx); return;', 'ps3_indirect_call(ctx); { return; }', '{ ps3_indirect_call(ctx); return; }', 'ps3_indirect_call(ctx);'):
        ops.append(('itail' if 'return' in s else 'icall', '', 0, 0, None)); return
    if 'DRAIN_TRAMPOLINE(ctx);' in s:
        t = re.sub(r'/\*.*?\*/', '', s).strip(); lr = None
        parts = [p.strip() for p in t.split(';') if p.strip()]
        for p in parts:
            m = re.match(r'^ctx->lr = 0x([0-9A-F]+)$', p)
            if m: lr = int(m.group(1), 16); continue
            m = re.match(r'^(func_[0-9A-F]{8})\(ctx\)$', p)
            if m: ops.append(('call', '', 0, 0, (m.group(1), lr))); continue
            if p == 'ps3_indirect_call(ctx)': ops.append(('icall', '', 0, 0, lr)); continue
            if p == 'DRAIN_TRAMPOLINE(ctx)': continue
            if 'ctx)' in p: raise Bad('call ' + s[:200])
            q = crs(regs(p + ';')); u, d = usedef(q); ops.append(('stmt', q, u, d, None))
        return
    q = crs(regs(s))
    m = re.match(r'^uint64_t (_cs_\d+) = (G\d+);$', q)
    if m: ops.append(('cs', m.group(1), BIT[m.group(2)], 0, m.group(2))); return
    m = re.match(r'^(G\d+) = (_cs_\d+);$', q)
    if m: ops.append(('csr', m.group(2), 0, BIT[m.group(1)], m.group(1))); return
    t = KNOWN_CTX.sub('', q).replace('ppu_mtfsf(ctx,', '')
    if '/*hs_replay*/' in q: t = re.sub(r'\bhs_r\w+\(ctx,', '', t)
    if re.search(r'\bctx\b', t): raise Bad('ctx ' + s[:200])
    if re.search(r'\bgoto\b|\breturn\b|func_|_call', q): raise Bad('flow ' + s[:200])
    u, d = usedef(q); ops.append(('stmt', q, u, d, None))

def parse_file(path):
    out = {}; cur = None; base = os.path.basename(path)
    for n, l in enumerate(open(path, encoding='utf-8', errors='replace')):
        if cur is None:
            m = re.match(r'^(?:static )?void (func_[0-9A-F]{8}(?:_body)?)\(ppu_context\* ctx\) \{', l)
            if m: cur = Fn(m.group(1), base, n + 1)
            continue
        if l.startswith('}'): out[cur.name] = cur; cur = None; continue
        if cur.opaque: continue
        try: line_ops(l, cur.ops)
        except Bad as e: cur.opaque = True; cur.why = str(e); cur.ops = []
    # what cannot be reached is dropped (runs of linker stubs)
    for f in out.values():
        if not f.opaque: f.ops = prune(f.ops)
    return out

def prune(ops):
    lab = {o[1]: i for i, o in enumerate(ops) if o[0] == 'label'}; seen = bytearray(len(ops)); st = [0] if ops else []
    while st:
        i = st.pop()
        while i < len(ops) and not seen[i]:
            seen[i] = 1; k = ops[i]
            if k[0] == 'br':
                if k[4] in lab: st.append(lab[k[4]])
                if not k[1]: break
            elif k[0] == 'sw':
                st.extend(lab[b] for a, b in k[4] if b in lab); break
            elif k[0] in ('ret', 'tail', 'itail') and not k[1]: break
            i += 1
    return [o for o, s in zip(ops, seen) if s]

def parse_dir(d, procs=9):
    fs = [os.path.join(d, f) for f in sorted(os.listdir(d)) if re.match(r'ppu_recomp_\d+\.cpp$', f)]; r = {}
    with mp.Pool(procs) as p:
        for o in p.imap(parse_file, fs): r.update(o)
    return r

if __name__ == '__main__':
    import collections, time
    t = time.time(); r = parse_dir(sys.argv[1]); print('%d functions, %.0f s' % (len(r), time.time() - t))
    op = [f for f in r.values() if f.opaque]; c = collections.Counter(re.sub(r'\d+|0x[0-9A-F]+', '#', f.why)[:150] for f in op)
    print('opaque', len(op), 'operations', sum(len(f.ops) for f in r.values()))
    for k, v in c.most_common(60): print(v, k)
    pickle.dump(r, open(sys.argv[2], 'wb'))
