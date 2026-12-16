#!/usr/bin/env python3
"""Put a C statement at a label of a lifted job module, in every copy of that label.

    spu_lift_call.py <spu_recomp.c> [--out FILE] ADDR "<statement>" | @<file with the statement>

The statement goes right after `loc_<ADDR>:` and its interrupt check, and at the top of the
chunk function that starts at ADDR (the form a jump from another chunk runs). It is written with the
lift's register names (r_N); in a copy whose function does not keep register N as a local,
r_N becomes ctx->gpr[N]. Idempotent (a marker comment names ADDR). Generated game code: the
output is never committed.

First user: army2's soldier scan, a skip-ahead helper at 0x74B8 (port/ext/hs_jobnt_army2.c)."""
import re
import sys


def main():
    args = sys.argv[1:]
    out = None
    if "--out" in args:
        i = args.index("--out"); out = args[i + 1]; del args[i:i + 2]
    if len(args) != 3:
        sys.exit(__doc__)
    path, a, stmt = args[0], int(args[1], 16), args[2]
    if stmt.startswith("@"):               # the statement's text in a file (one line; cmake splits a ';' in an argument)
        stmt = " ".join(open(stmt[1:], encoding="utf-8").read().split("\n")).strip()
    mark = "/* spu_lift_call %X */" % a
    text = open(path, encoding="utf-8").read()
    if mark in text:
        if out and out != path:
            open(out, "w", encoding="utf-8", newline="\n").write(text)
        print("%s: already carries the call at 0x%X" % (path, a))
        return
    lines = text.split("\n")
    label = "loc_%08X:" % a
    res, promoted, k = [], None, 0
    for i, ln in enumerate(lines):
        if "/* spu_promote_regs */" in ln:
            promoted = set(int(x) for x in re.findall(r"\br_(\d+) = ctx->gpr\[", ln))
        elif ln.startswith("void ") or ln.startswith("static void "):
            promoted = set()
        res.append(ln)
        if ln != label:
            continue
        j = i + 1
        if lines[j].lstrip().startswith("if (ctx->int_enable"):
            continue                      # the statement goes after the check (next round)
        res.append("        " + mark + " " + re.sub(r"\br_(\d+)\b", lambda m: m.group(0) if int(m.group(1)) in promoted else "ctx->gpr[%s]" % m.group(1), stmt))
        k += 1
    # labels followed by an interrupt check: after the check
    lines, res = res, []
    i = 0
    promoted = set()
    while i < len(lines):
        ln = lines[i]
        if "/* spu_promote_regs */" in ln:
            promoted = set(int(x) for x in re.findall(r"\br_(\d+) = ctx->gpr\[", ln))
        elif ln.startswith("void ") or ln.startswith("static void "):
            promoted = set()
        res.append(ln)
        if ln == label and lines[i + 1].lstrip().startswith("if (ctx->int_enable"):
            res.append(lines[i + 1])
            res.append("        " + mark + " " + re.sub(r"\br_(\d+)\b", lambda m: m.group(0) if int(m.group(1)) in promoted else "ctx->gpr[%s]" % m.group(1), stmt))
            k += 1
            i += 2
            continue
        i += 1
    # the chunk function that starts at ADDR (what a jump from another chunk runs): at its top, unless
    # the function begins with the label itself (then the label got the statement above)
    lines, res = res, []
    head = re.compile(r"^void \w+_spu_func_%08X\(spu_context\* ctx\) \{$" % a)
    i = 0
    while i < len(lines):
        ln = lines[i]
        res.append(ln)
        if head.match(ln):
            promoted = set()
            j = i + 1
            if "/* spu_promote_regs */" in lines[j]:
                promoted = set(int(x) for x in re.findall(r"\br_(\d+) = ctx->gpr\[", lines[j]))
                res.append(lines[j]); j += 1
            if lines[j] != label:
                res.append("        " + mark + " " + re.sub(r"\br_(\d+)\b", lambda m: m.group(0) if int(m.group(1)) in promoted else "ctx->gpr[%s]" % m.group(1), stmt))
                k += 1
            i = j
            continue
        i += 1
    if not k:
        sys.exit("label %s not found" % label)
    open(out or path, "w", encoding="utf-8", newline="\n").write("\n".join(res))
    print("%s: statement put at 0x%X in %d copies" % (out or path, a, k))


if __name__ == "__main__":
    main()
