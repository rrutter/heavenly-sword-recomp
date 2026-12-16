#!/usr/bin/env python3
"""Put a verify hook at the top of every directly called lifted SPU function.

    spu_verify_hooks.py <spu_recomp.c>

A direct call in lifted code is `ctx->gpr[0] = spu_link(RET); { ... F(ctx);
spu_drain_call(ctx, RET); ... }`. Each such F gets, as the first line of its
body:

    { if (hs_pv_hook(ctx, F, 0xADDR)) return; } /* spu_verify_hooks */

hs_pv_hook (port/ext/hs_phys_verify.c) returns 0 to let F run as always, or 1
after it has run F to its return itself (F, then the drain to the return
address), with the result checked against the SPU interpreter. Run after
register promotion and the other rewrites: the hook line sits before the
promoted locals are loaded. Idempotent.
"""
import re
import sys

MARK = "/* spu_verify_hooks */"


def main():
    src = sys.argv[1]
    text = open(src, encoding="utf-8", newline="").read()
    nl = "\r\n" if "\r\n" in text[:4096] else "\n"
    calls = set(re.findall(r"\b(\w+_spu_func_([0-9A-F]{8}))\(ctx\); spu_drain_call\(ctx, ", text))
    if not calls:
        sys.exit(f"{src}: no direct calls found")
    n = 0
    for name, addr in sorted(calls):
        head = re.search(r"^(?:static )?void " + re.escape(name) + r"\(spu_context\* ctx\) \{[ \t]*\r?\n", text, re.M)
        if not head:
            continue
        i = head.end()
        if text.startswith("    { if (hs_pv_hook(", i):
            continue
        line = f"    {{ if (hs_pv_hook(ctx, {name}, 0x{int(addr, 16):X}u)) return; }} {MARK}{nl}"
        text = text[:i] + line + text[i:]
        n += 1
    proto = f"extern int hs_pv_hook(spu_context* ctx, void (*fn)(spu_context*), unsigned addr); {MARK}{nl}"
    if proto not in text:
        incs = list(re.finditer(r"^#include [^\n]*\n", text[:20000], re.M))
        at = incs[-1].end() if incs else 0
        text = text[:at] + proto + text[at:]
    # forward declarations: a hook may name a function defined later in the file
    open(src, "w", encoding="utf-8", newline="").write(text)
    print(f"verify hooks: {n} of {len(calls)} called functions in {src.split('/')[-2][:12]}")


if __name__ == "__main__":
    main()
