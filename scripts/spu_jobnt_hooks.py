#!/usr/bin/env python3
"""Put (or take out) the native-tree hooks of a lifted job module.

    spu_jobnt_hooks.py <spu_recomp.c> [--out <hooked copy>] [--fn <hook function>] [ADDR ...]

With ADDRs: the first line of each lifted function <image>_spu_func_<ADDR> becomes

    { extern ...; if (hs_jobnt_hook(ctx, <lifted>, nt_<tag>_<ADDR>, 0x<ADDR>u)) return; }

where nt_<tag>_<ADDR> is the tree scripts/spu_native_tree_jm.py wrote for that
root. The hook (port/ext/hs_jobnt.c) returns 1 after doing the function's whole
work (ctx->pc is then its return address, exactly as after its own `bi $r0`),
or 0 to let the lifted body run (HS_CLIP_NATIVE=0, or a call it does not take).

With --out the input is left alone and the hooked text goes to that file (only
written when it changed). That is how the build uses it: several build trees
share port/spu_extra, and only those with the trees may see the hook.

With no ADDR: every hook line of an earlier run is taken out. Idempotent either
way: earlier hook lines are always removed first.
Works on the promoted lift (the hook sits before the register locals are loaded).
"""
import re
import sys

MARK = "/* spu_jobnt_hooks */"


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    args = sys.argv[1:]
    out = None
    if "--out" in args:
        i = args.index("--out")
        out = args[i + 1]
        del args[i:i + 2]
    fn = "hs_jobnt_hook"   # --fn: another module's dispatcher (hs_jobnt_bs.c: hs_jobnt_bs_hook)
    if "--fn" in args:
        i = args.index("--fn")
        fn = args[i + 1]
        del args[i:i + 2]
    src = args[0]
    old = open(src, encoding="utf-8", newline="").read()
    nl = "\r\n" if "\r\n" in old else "\n"
    lines = [l for l in old.split(nl) if not l.rstrip().endswith(MARK)]
    text = nl.join(lines)
    m = re.search(r"\b([A-Za-z0-9_]+?)_spu_func_[0-9A-F]{8}\(spu_context\* ctx\) \{", text)
    if not m:
        sys.exit(f"{src}: no lifted functions")
    image = m.group(1)
    tag = image[4:12] if image.startswith("spu_") else image.split("_")[1][:8]
    done = []
    for a in args[1:]:
        addr = int(a, 16)
        name = f"{image}_spu_func_{addr:08X}"
        head = f"void {name}(spu_context* ctx) {{{nl}"
        if text.count(head) != 1:
            sys.exit(f"{src}: {name} found {text.count(head)} times")
        nat = f"nt_{tag}_{addr:05X}"
        line = (f"    {{ extern int {nat}(spu_context*); extern int {fn}(spu_context*, void (*)(spu_context*), "
                f"int (*)(spu_context*), unsigned); if ({fn}(ctx, {name}, {nat}, 0x{addr:X}u)) return; }} {MARK}{nl}")
        i = text.index(head) + len(head)
        text = text[:i] + line + text[i:]
        done.append(f"0x{addr:X}->{nat}")
    if out:
        try:
            same = open(out, encoding="utf-8", newline="").read() == text
        except OSError:
            same = False
        if not same:
            open(out, "w", encoding="utf-8", newline="").write(text)
    elif text != old:
        open(src, "w", encoding="utf-8", newline="").write(text)
    print(f"{image}: " + ("hooked " + " ".join(done) if done else "no native-tree hooks"))


if __name__ == "__main__":
    main()
