#!/usr/bin/env python3
"""Keep SPU registers in C locals inside lifted SPU functions.

    spu_promote_regs.py <spu_recomp.c> <function name> [...]
    spu_promote_regs.py <spu_recomp.c> --all

The lifter stores every result in ctx->gpr[N], a u128 union in the context.
clang gives union accesses "may alias anything" TBAA, so each operation is a
load and a store through memory and nothing stays in an x86 register. Here
each ctx->gpr[N] the function touches becomes a local r_N: loaded at entry,
written back before every return. A call that passes ctx (another lifted
function, the runtime) writes all of them back before and reloads after, so
the callee sees and changes the real registers. Same helpers, same order of
operations: the results are bit-identical.
Functions that take the address of a register (&ctx->gpr[N]) are skipped.
Idempotent: a promoted function carries a marker and is left alone.
"""
import re, sys

MARK = "/* spu_promote_regs */"
GPR = re.compile(r"ctx->gpr\[(\d+)\]")
# a statement that hands ctx to code that may read or write the registers:
# any call taking ctx other than the pure LS/arith helpers.
SAFE = re.compile(r"\b(spu_ls_read\w*|spu_ls_write\w*|spu_link)\s*\(")
RET = re.compile(r"\breturn\b|\bSPU_RET(?:_REG)?\s*\(")
CALL_CTX = re.compile(r"\b(\w+)\s*\(\s*ctx\s*[,)]")


def promote(body_lines, nl):
    text = "".join(body_lines)
    if MARK in text or "&ctx->gpr[" in text or "&(ctx->gpr[" in text:
        return None
    regs = sorted({int(n) for n in GPR.findall(text)})
    if not regs:
        return None
    store = " ".join("ctx->gpr[%d] = r_%d;" % (n, n) for n in regs)
    load = " ".join("r_%d = ctx->gpr[%d];" % (n, n) for n in regs)
    out = []
    for ln in body_lines:
        calls = [m.group(1) for m in CALL_CTX.finditer(ln)
                 if not SAFE.match(ln[m.start():])]
        has_ret = re.search(r"\breturn\b|\bSPU_RET(_REG)?\s*\(", ln)
        new = GPR.sub(lambda m: "r_%s" % m.group(1), ln)
        if calls:
            # spill around the whole statement: the callee works on ctx->gpr.
            # The statement itself stays on ctx->gpr (unsubstituted): a line
            # such as `ctx->gpr[0] = spu_link(..); { callee(ctx); ... }` must
            # set the link register the callee reads -- substituted, it went
            # to r_0 AFTER the spill and the callee returned to a stale link
            # (aff836ee08f2 stalled loading, 1c523b916040 did no DMA).
            # With a return in the same statement the spill still goes FIRST:
            # spilled at the return instead, it overwrote what the statement had
            # just written to ctx->gpr (`ctx->gpr[3] = spu_rdch(ctx, ..); return;`)
            # with the stale locals (b2bca4270516 under --all did 8 DMA a job).
            # A statement that may fall through reloads after it either way.
            ind = re.match(r"\s*", ln).group(0)
            body = ln.strip()
            new = "%s{ %s %s %s }%s" % (ind, store, body, load, nl)
        elif has_ret:
            # write back only on the exit path itself (inside its if-block),
            # so a per-iteration interrupt check costs nothing when it doesn't fire
            new = RET.sub(lambda m: store + " " + m.group(0), new)
        out.append(new)
    decl = "    " + MARK + " u128 " + ", ".join("r_%d = ctx->gpr[%d]" % (n, n) for n in regs) + ";" + nl
    return [decl] + out


def main():
    path, names = sys.argv[1], sys.argv[2:]
    src = open(path, newline="", encoding="utf-8").read()
    nl = "\r\n" if "\r\n" in src[:4096] else "\n"
    lines = src.splitlines(keepends=True)
    head = re.compile(r"^(?:static )?void (\w+)\(spu_context\* ctx\) \{\s*$")
    out, i, n_done = [], 0, 0
    while i < len(lines):
        m = head.match(lines[i])
        if not m or not ("--all" in names or m.group(1) in names):
            out.append(lines[i]); i += 1; continue
        j = i + 1
        while not lines[j].startswith("}"):
            j += 1
        new = promote(lines[i + 1:j], nl)
        out.append(lines[i])
        out.extend(new if new is not None else lines[i + 1:j])
        n_done += new is not None
        i = j
    open(path, "w", newline="", encoding="utf-8").write("".join(out))
    print("promoted %d function(s) in %s" % (n_done, path))


if __name__ == "__main__":
    main()
