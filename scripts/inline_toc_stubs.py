#!/usr/bin/env python3
"""Inline the TOC-switch linker stubs at their direct call sites.

    inline_toc_stubs.py <recompiled dir> [--undo]

About half of the EBOOT's direct calls (`bl`) go through a 4-instruction stub
that switches the TOC and jumps on:
    std r2,40(r1); addis r2,r2,H; addi r2,r2,L; b target
The lifter makes each stub a function of its own that ends by setting
g_trampoline_fn, so every such call is: call the stub (memory-model snapshot,
the store, two adds), return, then the caller's DRAIN_TRAMPOLINE calls the
target -- ~60-80 host instructions and an extra call/return per call.

This pass finds every lifted function whose body IS exactly that stub
(wrapped/hooked/overridden functions never match: their text differs) and
rewrites each direct call
    ctx->lr = R; func_STUB(ctx); DRAIN_TRAMPOLINE(ctx);
into the stub's own effects, in the same order, then a direct call:
    ctx->lr = R; vm_write64(r1 + 0x28, r2); r2 += H<<16; r2 += L; func_TARGET(ctx); DRAIN_TRAMPOLINE(ctx);
and each tail branch `{ g_trampoline_fn = func_STUB; return; }` likewise
(effects, then the trampoline to the target). The target sees the same LR, r2
and memory; `b` does not touch LR. The stub functions stay for indirect
callers. Each rewrite carries a /*tocstub:func_STUB*/ marker; --undo restores
the original text exactly. Idempotent. Run after hook_lifted.py (scripts/lift.sh).
"""
import os, re, sys

STUB = re.compile(
    r'^void (func_[0-9A-F]{8})\(ppu_context\* ctx\) \{\r?\n'
    r'    PPU_MM_SNAP\r?\n'
    r'        vm_write64\(ctx->gpr\[1\] \+ 0x28, ctx->gpr\[2\]\);\r?\n'
    r'        (ctx->gpr\[2\] = ctx->gpr\[2\] \+ \(int64_t\)\(int32_t\)\(\(uint32_t\)0x[0-9A-Fa-f]+ << 16\);)\r?\n'
    r'        (ctx->gpr\[2\] = ctx->gpr\[2\] \+ \(int64_t\)\(-?(?:0x)?[0-9A-Fa-f]+\);)\r?\n'
    r'        \{ g_trampoline_fn = \(void\(\*\)\(void\*\)\)(func_[0-9A-F]{8}); return; \}', re.M)
CALL = re.compile(r'ctx->lr = (0x[0-9A-F]+); (func_[0-9A-F]{8})\(ctx\); DRAIN_TRAMPOLINE\(ctx\);')
TAIL = re.compile(r'\{ g_trampoline_fn = \(void\(\*\)\(void\*\)\)(func_[0-9A-F]{8}); return; \}')
MARK = re.compile(r'/\*tocstub:(func_[0-9A-F]{8}):(call|tail)(?::(0x[0-9A-F]+))?\*/[^\n]*?/\*end\*/')


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    rdir = sys.argv[1]
    undo = "--undo" in sys.argv[2:]
    files = sorted(f for f in os.listdir(rdir) if f.startswith("ppu_recomp_") and f.endswith(".cpp"))
    texts = {}
    for f in files:
        with open(os.path.join(rdir, f), newline="", encoding="utf-8") as fh:
            texts[f] = fh.read()
    if undo:
        total = 0
        for f, s in texts.items():
            def back(m):
                stub, kind, lr = m.group(1), m.group(2), m.group(3)
                if kind == "call":
                    return f"ctx->lr = {lr}; {stub}(ctx); DRAIN_TRAMPOLINE(ctx);"
                return f"{{ g_trampoline_fn = (void(*)(void*)){stub}; return; }}"
            s2, n = MARK.subn(back, s)
            if n:
                with open(os.path.join(rdir, f), "w", newline="", encoding="utf-8") as fh:
                    fh.write(s2)
            total += n
        print("restored %d site(s)" % total)
        return
    stubs = {}
    for s in texts.values():
        for m in STUB.finditer(s):
            stubs[m.group(1)] = (m.group(2), m.group(3), m.group(4))
    # a stub whose target is itself a stub: leave both alone (keep it simple)
    for k in [k for k, v in stubs.items() if v[2] in stubs]:
        del stubs[k]
    print("%d TOC stub function(s)" % len(stubs))
    calls = tails = 0
    for f, s in texts.items():
        def do_call(m):
            nonlocal calls
            lr, fn = m.group(1), m.group(2)
            if fn not in stubs:
                return m.group(0)
            hi, lo, tgt = stubs[fn]
            calls += 1
            return (f"/*tocstub:{fn}:call:{lr}*/ ctx->lr = {lr}; vm_write64(ctx->gpr[1] + 0x28, ctx->gpr[2]); "
                    f"{hi} {lo} {tgt}(ctx); DRAIN_TRAMPOLINE(ctx); /*end*/")
        s2 = CALL.sub(do_call, s)
        # tail branches, but never inside a stub's own body (those ARE the stub)
        out, pos = [], 0
        own = {m.start(): m.end() for m in STUB.finditer(s2)}
        def do_tail(m):
            nonlocal tails
            fn = m.group(1)
            if fn not in stubs:
                return m.group(0)
            hi, lo, tgt = stubs[fn]
            tails += 1
            return (f"/*tocstub:{fn}:tail*/ {{ vm_write64(ctx->gpr[1] + 0x28, ctx->gpr[2]); {hi} {lo} "
                    f"g_trampoline_fn = (void(*)(void*)){tgt}; return; }} /*end*/")
        for a, b in sorted(own.items()):
            out.append(TAIL.sub(do_tail, s2[pos:a])); out.append(s2[a:b]); pos = b
        out.append(TAIL.sub(do_tail, s2[pos:]))
        s3 = "".join(out)
        if s3 != s:
            with open(os.path.join(rdir, f), "w", newline="", encoding="utf-8") as fh:
                fh.write(s3)
    print("inlined %d call site(s), %d tail branch(es)" % (calls, tails))


if __name__ == "__main__":
    main()
