#!/usr/bin/env python3
"""Mark the context parameter of every lifted PPU function __restrict.

    restrict_lifted.py <recompiled dir> [--undo] [--files 000,003,...] [--funcs a.txt]

--files limits it to those ppu_recomp_NNN.cpp; --funcs to the function names
listed (one per line) -- for bisecting.

Each lifted function keeps the PPU registers in ctx->gpr[], ctx->cr, ... and
guest memory goes through typed stores and out-of-line slow paths (MMIO, the
RSX put/poll words). Without restrict the compiler must assume any of those
may change *ctx, so it reloads registers after every guest load and store.
With `ppu_context* __restrict ctx` it may keep them in host registers: nothing
reaches a PPU thread's context except through the ctx pointer it is handed
(each thread owns its own; guest memory never overlaps it; every routine that
reads or writes registers -- HLE, syscalls, indirect calls, trampolines --
receives ctx). The program's meaning is unchanged.
Idempotent. scripts/lift.sh applies it to every lift.
"""
import os, re, sys

def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    rdir = sys.argv[1]
    undo = "--undo" in sys.argv[2:]
    files = funcs = None
    a = sys.argv[2:]
    if "--files" in a: files = set(a[a.index("--files") + 1].split(","))
    if "--funcs" in a: funcs = set(open(a[a.index("--funcs") + 1], encoding="utf-8").read().split())
    pat = re.compile(r'^((?:static )?void func_[0-9A-F]{8}(?:_body)?)\(ppu_context\* ctx\) \{', re.M)
    rpat = re.compile(r'^((?:static )?void func_[0-9A-F]{8}(?:_body)?)\(ppu_context\* __restrict ctx\) \{', re.M)
    total = 0
    for name in sorted(os.listdir(rdir)):
        if not (name.startswith("ppu_recomp_") and name.endswith(".cpp")):
            continue
        if files is not None and name[11:14] not in files:
            continue
        path = os.path.join(rdir, name)
        with open(path, newline="", encoding="utf-8") as f:
            s = f.read()
        if undo:
            s2, n = rpat.subn(r'\1(ppu_context* ctx) {', s)
        else:
            def sub(m):
                if funcs is not None and m.group(1).split()[-1] not in funcs:
                    return m.group(0)
                return m.group(1) + '(ppu_context* __restrict ctx) {'
            s2 = pat.sub(sub, s)
            n = s2.count('__restrict ctx) {') - s.count('__restrict ctx) {')
        if n:
            with open(path, "w", newline="", encoding="utf-8") as f:
                f.write(s2)
        total += n
        print("%s: %d" % (name, n))
    print("total %d" % total)

if __name__ == "__main__":
    main()
