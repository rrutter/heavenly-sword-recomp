#!/usr/bin/env python3
"""Wrap lifted PPU functions with port hooks.

    hook_lifted.py <recompiled dir> [--override] 0xADDR [0xADDR ...]

For each guest function func_XXXXXXXX the lifted body is renamed to
func_XXXXXXXX_body and a wrapper takes its name:

    void func_XXXXXXXX(ppu_context* ctx) {
        hs_hook(0xXXXXXXXX, ctx, 0);   // before
        func_XXXXXXXX_body(ctx);
        hs_hook(0xXXXXXXXX, ctx, 1);   // after
    }

hs_hook (port/ext/hs_hooks.cpp) dispatches by address. Every caller, direct
or through the function table, reaches the wrapper, so the hook sees each
call. The lifted sources are generated output: re-run this after a lift.

--override: the wrapper hands the whole call to the port instead,

    void func_XXXXXXXX(ppu_context* ctx) {
        hs_override(0xXXXXXXXX, ctx, func_XXXXXXXX_body);
    }

and hs_override (port/ext/hs_lua_longjmp.cpp) decides how the body runs --
for control flow the lifter cannot express (setjmp/longjmp). scripts/lift.sh
applies the overrides the port needs to be correct.
Idempotent: an already wrapped function is left alone.
"""
import os
import re
import sys


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    rdir = sys.argv[1]
    args = sys.argv[2:]
    override = "--override" in args
    want = {int(a, 16) for a in args if a != "--override"}
    done = set()
    for name in sorted(os.listdir(rdir)):
        if not (name.startswith("ppu_recomp_") and name.endswith(".cpp")):
            continue
        path = os.path.join(rdir, name)
        with open(path, newline="", encoding="utf-8") as f:
            s = f.read()
        nl = "\r\n" if "\r\n" in s[:4096] else "\n"
        changed = False
        for addr in want - done:
            fn = "func_%08X" % addr
            sig = "void %s(ppu_context* ctx) {" % fn
            if sig not in s:
                continue
            if "%s_body(" % fn in s:           # already wrapped
                done.add(addr)
                continue
            s = s.replace(sig, "static void %s_body(ppu_context* ctx) {" % fn, 1)
            start = s.index("static void %s_body(ppu_context* ctx) {" % fn)
            end = re.compile(re.escape(nl) + "}" + re.escape(nl)).search(s, start).end()
            if override:
                wrapper = nl.join([
                    sig,
                    "    hs_override(0x%08Xu, ctx, %s_body);" % (addr, fn),
                    "}", ""])
            else:
                wrapper = nl.join([
                    sig,
                    "    hs_hook(0x%08Xu, ctx, 0);" % addr,
                    "    %s_body(ctx);" % fn,
                    "    hs_hook(0x%08Xu, ctx, 1);" % addr,
                    "}", ""])
            s = s[:end] + wrapper + s[end:]
            changed = True
            done.add(addr)
            print("wrapped %s in %s" % (fn, name))
        if changed:
            decl = ('extern "C" void hs_override(unsigned addr, ppu_context* ctx, void (*body)(ppu_context*));'
                    if override else
                    'extern "C" void hs_hook(unsigned addr, ppu_context* ctx, int after);')
            if decl not in s:
                first = s.index("void func_") if "void func_" in s else 0
                first = s.rfind(nl, 0, s.index("func_", first)) + len(nl)
                s = s[:first] + decl + nl + s[first:]
            with open(path, "w", newline="", encoding="utf-8") as f:
                f.write(s)
    missing = want - done
    if missing:
        sys.exit("not found: " + ", ".join("0x%08X" % a for a in sorted(missing)))


if __name__ == "__main__":
    main()
