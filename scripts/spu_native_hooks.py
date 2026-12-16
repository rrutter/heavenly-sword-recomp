#!/usr/bin/env python3
"""Put native-replacement hooks at the top of lifted SPU functions.

    spu_native_hooks.py <spu_recomp.c> <ADDR>=<hook> [<ADDR>=<hook> ...]

For each lifted function <image>_spu_func_<ADDR> it inserts, as the first line
of the body:

    if (<hook>(ctx, <image>_spu_func_<ADDR>)) { SPU_RET(ctx); }

and one prototype per hook at the top of the file. The hook (port/ext) returns
0 to let the lifted code run (off, or a case it does not handle), or 1 after
doing the function's whole work itself; the lifted function then returns
exactly as its own `bi $r0` would. The hook gets the lifted function too, so a
verify mode can run both and compare. Idempotent: an already-hooked function
is left alone. Fails (exit 1) if a function is not found exactly once.
"""
import re
import sys

MARK = "/* spu_native_hooks */"


def main():
    src = sys.argv[1]
    text = open(src, encoding="utf-8").read()
    m = re.search(r"\b([A-Za-z0-9_]+?)_spu_func_[0-9A-F]{8}\(spu_context\* ctx\) \{", text)
    if not m:
        sys.exit(f"{src}: no lifted functions")
    image = m.group(1)
    protos, done = [], []
    for spec in sys.argv[2:]:
        addr, hook = spec.split("=")
        name = f"{image}_spu_func_{int(addr, 16):08X}"
        head = f"void {name}(spu_context* ctx) {{\n"
        if text.count(head) != 1:
            sys.exit(f"{src}: {name} found {text.count(head)} times")
        line = f"    if ({hook}(ctx, {name})) {{ SPU_RET(ctx); }} {MARK}\n"
        i = text.index(head) + len(head)
        if not text.startswith(line, i):
            # a hook line of an earlier run (another hook name): replace it
            eol = text.find("\n", i)
            if eol > 0 and text[i:eol].rstrip().endswith(MARK):
                text = text[:i] + text[eol + 1:]
            text = text[:i] + line + text[i:]
        proto = f"extern int {hook}(spu_context* ctx, void (*lifted)(spu_context*)); {MARK}\n"
        if proto not in text and proto not in protos:
            protos.append(proto)
        done.append(f"{addr}->{hook}")
    if protos:
        # after the last #include at the top
        incs = list(re.finditer(r"^#include [^\n]*\n", text[:20000], re.M))
        at = incs[-1].end() if incs else 0
        text = text[:at] + "".join(protos) + text[at:]
    open(src, "w", encoding="utf-8").write(text)
    print(f"{image}: hooked {' '.join(done)}")


if __name__ == "__main__":
    main()
