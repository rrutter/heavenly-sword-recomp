#!/usr/bin/env python3
"""nv_check.py <generated ppu_recomp_*.cpp>...

Diagnostic probes for r14-r31 call preservation (port/ext/hs_nv_check.cpp).
Every lifted call line (`func_X(ctx); DRAIN_TRAMPOLINE(ctx);` and
`ps3_indirect_call(ctx); DRAIN_TRAMPOLINE(ctx);`, each setting ctx->lr to its
return address) gets PPU_NV_BEFORE in front (after a leading label) and
PPU_NV_AFTER(<return address>) behind; each function using them declares one
scratch array after PPU_MM_SNAP. With PPU_NV_CHECK 0 (the default written
here) every macro is empty and the code is exactly as before. Idempotent.
"""
import re, sys

MACROS = '''/* PPU_NV_CHECK (scripts/nv_check.py, port/ext/hs_nv_check.cpp): r14-r31
 * call-preservation probes for a diagnostic build. 0 = no code. */
#ifndef PPU_NV_CHECK
#define PPU_NV_CHECK 0
#endif
#if PPU_NV_CHECK
extern "C" void hs_nv_before(ppu_context*, uint64_t*);
extern "C" void hs_nv_after(ppu_context*, uint64_t*, uint32_t);
#define PPU_NV_DECL      uint64_t _nv[18];
#define PPU_NV_BEFORE    hs_nv_before(ctx, _nv);
#define PPU_NV_AFTER(a)  hs_nv_after(ctx, _nv, (a));
#else
#define PPU_NV_DECL
#define PPU_NV_BEFORE
#define PPU_NV_AFTER(a)
#endif
'''
CALL = re.compile(r'(?:func_[0-9A-F]{8}|ps3_indirect_call)\(ctx\); DRAIN_TRAMPOLINE\(ctx\);')
LR = re.compile(r'ctx->lr = (0x[0-9A-Fa-f]+);')
LABEL = re.compile(r'^(\s*(?:loc_\w+:\s*)+)(.*)$')

def transform(text):
    out = []
    infunc = False
    n = 0
    for ln in text.split('\n'):
        if ln.strip() == 'PPU_MM_SNAP':
            out.append(ln); out.append(ln[:len(ln) - len(ln.lstrip())] + 'PPU_NV_DECL'); infunc = True; continue
        if infunc and ln == '}':
            infunc = False
        if infunc and CALL.search(ln) and not ln.lstrip().startswith('#'):
            m = LR.search(ln)
            if m and 'return' not in ln:
                lm = LABEL.match(ln)
                head, rest = (lm.group(1), lm.group(2)) if lm else (ln[:len(ln) - len(ln.lstrip())], ln.lstrip())
                out.append('%sPPU_NV_BEFORE %s PPU_NV_AFTER(%su)' % (head, rest, m.group(1)))
                n += 1
                continue
        out.append(ln)
    res = '\n'.join(out)
    inc = '#include "ppu_recomp.h"\n'
    k = res.find(inc)
    if k >= 0:
        res = res[:k + len(inc)] + MACROS + res[k + len(inc):]
    return res, n

for p in sys.argv[1:]:
    raw = open(p, newline='', encoding="utf-8").read()
    nl = '\r\n' if '\r\n' in raw else '\n'
    t = raw.replace('\r\n', '\n')
    if 'PPU_NV_DECL' in t:
        print(p, 'already done'); continue
    res, n = transform(t)
    print('%s: %d call sites' % (p, n))
    open(p, 'w', newline='', encoding="utf-8").write(res.replace('\n', nl))
