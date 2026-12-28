#!/usr/bin/env python3
"""nv_locals.py [--check] <generated ppu_recomp_*.cpp>...

r14-r31 as function-locals (PPU_NV_LOCAL at compile time): XenonRecomp's
non_volatile_as_local. Run after cr_locals.py / spr_locals.py / nv_check.py.

The ABI makes every call preserve r14-r31 and no callee read them as inputs;
port/ext/hs_nv_check.cpp verified that on this game (HS_NV_CHECK=1: 0 calls
changed them; HS_NV_CHECK=2, poisoning them at every call, played the
prologue and chapter 1-1 incl. a forced Lua error recovery). So a caller keeps
them in host locals ACROSS calls -- no code at the 227k call lines, unlike
CTR/XER (flight 35, slower: a flush+reload at every call).

Per lifted function using ctx->gpr[14..31]:
  before the signature    #undef/#define PPU_NVF  (this function's stores)
  after PPU_MM_SNAP        PPU_NV_LD(n)...  (uint64_t _rN = ctx->gpr[N])
  ctx->gpr[N]           -> PPU_G(N)
  every `return;` and the closing brace -> `{ PPU_NVF return; }` / PPU_NVF  (the next fragment, entered
                           through the trampoline, loads them from ctx)
  any other line handing ctx (lv2 syscalls, HLE, hooks, helpers) -> PPU_NVF
                           before, PPU_NVR (reload) after
  `func_X(ctx); DRAIN_TRAMPOLINE(ctx);` / ps3_indirect_call lines: untouched
With PPU_NV_LOCAL 0 (written here) every macro gives back the old code.
"""
import re, sys

MACROS = '''/* PPU_NV_LOCAL (scripts/nv_locals.py): r14-r31 as function-locals across
 * calls (the ABI preserves them; verified by port/ext/hs_nv_check.cpp),
 * stored back before returns / tail transfers and around non-call ctx uses.
 * 0 = in the context directly, as before. */
#ifndef PPU_NV_LOCAL
#define PPU_NV_LOCAL 0
#endif
#if PPU_NV_LOCAL
#define PPU_G(n)     _r##n
#define PPU_NV_LD(n) uint64_t _r##n = ctx->gpr[n];
#define PPU_NV_ST(n) ctx->gpr[n] = _r##n;
#define PPU_NV_RL(n) _r##n = ctx->gpr[n];
#else
#define PPU_G(n)     ctx->gpr[n]
#define PPU_NV_LD(n)
#define PPU_NV_ST(n)
#define PPU_NV_RL(n)
#endif
'''
NVREF = re.compile(r'\bctx->gpr\[(1[4-9]|2[0-9]|3[01])\]')
CALL = re.compile(r'(?:func_[0-9A-F]{8}|ps3_indirect_call)\(ctx\); DRAIN_TRAMPOLINE\(ctx\);')
HANDS_CTX = re.compile(r'[(,]\s*(?:\(\s*void\s*\*\s*\)\s*)?\(?\s*ctx\s*\)?\s*[,)]')
RET = re.compile(r'\breturn;')

def transform(text):
    lines = text.split('\n')
    out = []
    i, n = 0, len(lines)
    funcs = changed = other = 0
    while i < n:
        ln = lines[i]
        out.append(ln)
        i += 1
        if ln.strip() != 'PPU_MM_SNAP':
            continue
        j = i
        while j < n and lines[j] != '}':
            j += 1
        body = lines[i:j]
        funcs += 1
        regs = sorted({int(m.group(1)) for b in body for m in NVREF.finditer(b)})
        if not regs:
            out.extend(body); i = j; continue
        changed += 1
        sig = out[-2]
        assert sig.rstrip().endswith('{'), sig
        out[-2:-1] = ['#undef PPU_NVF', '#undef PPU_NVR',
                      '#define PPU_NVF ' + ' '.join('PPU_NV_ST(%d)' % r for r in regs),
                      '#define PPU_NVR ' + ' '.join('PPU_NV_RL(%d)' % r for r in regs),
                      sig]
        ind = ln[:len(ln) - len(ln.lstrip())]
        out.append(ind + ' '.join('PPU_NV_LD(%d)' % r for r in regs))
        for b in body:
            s = NVREF.sub(lambda m: 'PPU_G(%s)' % m.group(1), b)
            st = s.strip()
            if not st or st.startswith('#') or st.startswith('//'):
                out.append(s); continue
            comment_only = st.startswith('/*') and st.find('*/') == len(st) - 2
            if comment_only:
                out.append(s); continue
            hands = False
            if not CALL.search(s):
                probe = s.replace('PPU_SO(ctx)', '')
                hands = bool(HANDS_CTX.search(probe))
            if RET.search(s):
                s = RET.sub('{ PPU_NVF return; }', s)
            if hands:
                other += 1
                si = s[:len(s) - len(s.lstrip())]
                out.append(si + 'PPU_NVF'); out.append(s); out.append(si + 'PPU_NVR')
            else:
                out.append(s)
        out.append(ind + 'PPU_NVF')   # a body that runs off its end
        i = j
    res = '\n'.join(out)
    inc = '#include "ppu_recomp.h"\n'
    k = res.find(inc)
    if k >= 0:
        res = res[:k + len(inc)] + MACROS + res[k + len(inc):]
    return res, funcs, changed, other

def main():
    check = '--check' in sys.argv
    for p in [a for a in sys.argv[1:] if not a.startswith('--')]:
        raw = open(p, newline='', encoding="utf-8").read()
        nl = '\r\n' if '\r\n' in raw else '\n'
        t = raw.replace('\r\n', '\n')
        if 'PPU_NV_LD(' in t:
            print(p, 'already done'); continue
        res, funcs, changed, other = transform(t)
        left = len(NVREF.findall(res.split(MACROS)[-1]))
        print('%s: %d functions, %d use r14-r31, %d non-call ctx lines, left %d'
              % (p, funcs, changed, other, left))
        if not check:
            open(p, 'w', newline='', encoding="utf-8").write(res.replace('\n', nl))

main()
