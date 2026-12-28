#!/usr/bin/env python3
"""cr_locals.py [--check] <generated ppu_recomp_*.cpp>...

The guest condition register as a function-local (PPU_CR_LOCAL=1 at compile
time), XenonRecomp's crRegistersAsLocalVariables. Every compare used to
read-modify-write ctx->cr in memory, and a guest store (which may alias the
context) forced it reloaded at every branch. Rewritten text, per lifted
function (each opens with PPU_MM_SNAP):

  ctx->cr          -> PPU_CR            (inside function bodies)
  after PPU_MM_SNAP   PPU_CR_LOAD       (functions that use CR)
  a line handing ctx to anything (a lifted call, lv2_syscall, an HLE import,
  DRAIN_TRAMPOLINE, a helper)       -> PPU_CR_FLUSH before, PPU_CR_RELOAD after
  `if (c) return;`  -> `if (c) { PPU_CR_FLUSH return; }`
  any other line with a return      -> PPU_CR_FLUSH before

With PPU_CR_LOCAL=0 (the default) the macros give back exactly the old code:
PPU_CR is ctx->cr and the others are empty. Idempotent: a file that already
has PPU_CR_LOAD is skipped. The macro block goes after the file's first
#include "ppu_recomp.h".
"""
import re, sys

MACROS = '''/* PPU_CR_LOCAL (scripts/cr_locals.py): the condition register in a local,
 * written back to the context before anything that is handed ctx and before
 * every return, reloaded after a call. 0 = ctx->cr directly, as before. */
#ifndef PPU_CR_LOCAL
#define PPU_CR_LOCAL 0
#endif
#if PPU_CR_LOCAL
#define PPU_CR_LOAD   uint32_t _cr = ctx->cr;
#define PPU_CR        _cr
#define PPU_CR_FLUSH  ctx->cr = _cr;
#define PPU_CR_RELOAD _cr = ctx->cr;
#else
#define PPU_CR_LOAD
#define PPU_CR        ctx->cr
#define PPU_CR_FLUSH
#define PPU_CR_RELOAD
#endif
'''

CR = re.compile(r'\bctx->cr\b')
# ctx handed to a call: "(ctx)", "(ctx,", ", ctx)", "(void*)(ctx)" ... not "ctx->"
HANDS_CTX = re.compile(r'[(,]\s*(?:\(\s*void\s*\*\s*\)\s*)?\(?\s*ctx\s*\)?\s*[,)]')
IF_RETURN = re.compile(r'^(\s*if \(.*\)) return;\s*$')
RETURN = re.compile(r'\breturn\b')

def transform(text):
    lines = text.split('\n')
    out = []
    i = 0
    n = len(lines)
    funcs = changed = 0
    while i < n:
        ln = lines[i]
        out.append(ln)
        i += 1
        if ln.strip() != 'PPU_MM_SNAP':
            continue
        # the body: up to the closing brace at column 0
        j = i
        while j < n and lines[j] != '}':
            j += 1
        body = lines[i:j]
        funcs += 1
        if not any(CR.search(b) for b in body):
            out.extend(body); i = j; continue
        changed += 1
        indent = re.match(r'\s*', ln).group(0)
        out.append(indent + 'PPU_CR_LOAD')
        for b in body:
            s = CR.sub('PPU_CR', b)
            ind = re.match(r'\s*', s).group(0)
            st = s.strip()
            # comment-only (its first comment closes at the end: a tocstub call
            # line starts AND ends with a comment, with code between) or a label
            comment_only = st.startswith('/*') and st.find('*/') == len(st) - 2
            if not st or comment_only or (st.endswith(':') and ' ' not in st):
                out.append(s); continue
            # macros that take ctx but hand it nowhere (PPU_SO folds to 0 or
            # reads ctx->xer) do not count as handing ctx over
            probe = s.replace('PPU_SO(ctx)', '')
            m = IF_RETURN.match(s)
            if m and not HANDS_CTX.search(probe):
                out.append(m.group(1) + ' { PPU_CR_FLUSH return; }')
                continue
            hands = bool(HANDS_CTX.search(probe))
            if hands or RETURN.search(s):
                out.append(ind + 'PPU_CR_FLUSH')
                out.append(s)
                if hands:
                    out.append(ind + 'PPU_CR_RELOAD')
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
        if 'PPU_CR_LOAD' in t:
            print(p, 'already done'); continue
        res, funcs, changed = transform(t)
        left = sum(1 for _ in CR.finditer(res.split(MACROS)[-1])) if MACROS in res else -1
        print('%s: %d functions, %d use CR, ctx->cr left in bodies: %d' % (p, funcs, changed, left))
        if not check:
            open(p, 'w', newline='', encoding="utf-8").write(res.replace('\n', nl))

main()
