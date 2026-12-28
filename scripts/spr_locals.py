#!/usr/bin/env python3
"""spr_locals.py [--check] <generated ppu_recomp_*.cpp>...

CTR and XER as function-locals (PPU_CTR_LOCAL / PPU_XER_LOCAL at compile
time): XenonRecomp's ctr_as_local / xer_as_local, the same mechanism as
cr_locals.py (run after it). Per lifted function that uses ctx->ctr or
ctx->xer:

  ctx->ctr / ctx->xer      -> PPU_CTR / PPU_XER (inside function bodies;
                              &ctx->xer for ppc_sraw/srad becomes &PPU_XER)
  after PPU_MM_SNAP           PPU_CTR_LOAD / PPU_XER_LOAD
  a line handing ctx to anything (lifted calls, lv2, HLE, DRAIN_TRAMPOLINE,
  helpers -- e.g. ps3_indirect_call reads ctx->ctr)
                           -> PPU_<R>_FLUSH before, PPU_<R>_RELOAD after
  `if (c) return;`         -> `if (c) { PPU_<R>_FLUSH return; }`
  `{ PPU_CR_FLUSH return; }` (cr_locals.py's) gains the flushes too
  any other line with a return -> PPU_<R>_FLUSH before

With the switches 0 (the default) the macros give back exactly the old code.
XER stays in the context whenever PPU_SO_LIVE is defined (PPU_SO reads
ctx->xer). Idempotent: a file with PPU_CTR_LOAD or PPU_XER_LOAD is skipped.
"""
import re, sys

MACROS = '''/* PPU_CTR_LOCAL / PPU_XER_LOCAL (scripts/spr_locals.py): CTR and XER in
 * locals, written back before anything handed ctx and before every return,
 * reloaded after a call. 0 = in the context directly, as before. XER stays in
 * the context when PPU_SO_LIVE is defined (PPU_SO reads ctx->xer). */
#ifndef PPU_CTR_LOCAL
#define PPU_CTR_LOCAL 0
#endif
#ifndef PPU_XER_LOCAL
#define PPU_XER_LOCAL 0
#endif
#if PPU_CTR_LOCAL
#define PPU_CTR_LOAD   uint64_t _ctr = ctx->ctr;
#define PPU_CTR        _ctr
#define PPU_CTR_FLUSH  ctx->ctr = _ctr;
#define PPU_CTR_RELOAD _ctr = ctx->ctr;
#else
#define PPU_CTR_LOAD
#define PPU_CTR        ctx->ctr
#define PPU_CTR_FLUSH
#define PPU_CTR_RELOAD
#endif
#if PPU_XER_LOCAL && !defined(PPU_SO_LIVE)
#define PPU_XER_LOAD   uint32_t _xer = ctx->xer;
#define PPU_XER        _xer
#define PPU_XER_FLUSH  ctx->xer = _xer;
#define PPU_XER_RELOAD _xer = ctx->xer;
#else
#define PPU_XER_LOAD
#define PPU_XER        ctx->xer
#define PPU_XER_FLUSH
#define PPU_XER_RELOAD
#endif
'''

REGS = (('ctr', 'CTR'), ('xer', 'XER'))
HANDS_CTX = re.compile(r'[(,]\s*(?:\(\s*void\s*\*\s*\)\s*)?\(?\s*ctx\s*\)?\s*[,)]')
IF_RETURN = re.compile(r'^(\s*if \(.*\)) return;\s*$')
CR_RET = '{ PPU_CR_FLUSH return; }'
RETURN = re.compile(r'\breturn\b')

def transform(text):
    lines = text.split('\n')
    out = []
    i, n = 0, len(lines)
    funcs = changed = 0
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
        used = [(r, R) for r, R in REGS if any(re.search(r'\bctx->%s\b' % r, b) for b in body)]
        if not used:
            out.extend(body); i = j; continue
        changed += 1
        indent = re.match(r'\s*', ln).group(0)
        flush = ' '.join('PPU_%s_FLUSH' % R for _, R in used)
        reload = ' '.join('PPU_%s_RELOAD' % R for _, R in used)
        # the loads go after PPU_CR_LOAD when there is one, else after the snap
        k = 0
        if body and body[0].strip() == 'PPU_CR_LOAD':
            out.append(body[0]); k = 1
        for _, R in used:
            out.append(indent + 'PPU_%s_LOAD' % R)
        for b in body[k:]:
            s = b
            for r, R in used:
                s = re.sub(r'\bctx->%s\b' % r, 'PPU_%s' % R, s)
            ind = re.match(r'\s*', s).group(0)
            st = s.strip()
            comment_only = st.startswith('/*') and st.find('*/') == len(st) - 2
            if not st or comment_only or (st.endswith(':') and ' ' not in st):
                out.append(s); continue
            if st in ('PPU_CR_FLUSH', 'PPU_CR_RELOAD', 'PPU_CR_LOAD'):
                out.append(s); continue
            probe = s.replace('PPU_SO(ctx)', '')
            if CR_RET in s:
                out.append(s.replace(CR_RET, '{ PPU_CR_FLUSH %s return; }' % flush)); continue
            m = IF_RETURN.match(s)
            if m and not HANDS_CTX.search(probe):
                out.append(m.group(1) + ' { %s return; }' % flush); continue
            hands = bool(HANDS_CTX.search(probe))
            if hands or RETURN.search(s):
                out.append(ind + flush)
                out.append(s)
                if hands:
                    out.append(ind + reload)
                continue
            out.append(s)
        i = j
    res = '\n'.join(out)
    inc = '#include "ppu_recomp.h"\n'
    k = res.find(inc)
    if k >= 0:
        res = res[:k + len(inc)] + MACROS + res[k + len(inc):]
    return res, funcs, changed

def main():
    check = '--check' in sys.argv
    for p in [a for a in sys.argv[1:] if not a.startswith('--')]:
        raw = open(p, newline='', encoding="utf-8").read()
        nl = '\r\n' if '\r\n' in raw else '\n'
        t = raw.replace('\r\n', '\n')
        if 'PPU_CTR_LOAD' in t or 'PPU_XER_LOAD' in t:
            print(p, 'already done'); continue
        res, funcs, changed = transform(t)
        body = res.split(MACROS)[-1]
        left = len(re.findall(r'\bctx->(?:ctr|xer)\b', body))
        print('%s: %d functions, %d use CTR/XER, ctx->ctr/xer left: %d' % (p, funcs, changed, left))
        if not check:
            open(p, 'w', newline='', encoding="utf-8").write(res.replace('\n', nl))

main()
