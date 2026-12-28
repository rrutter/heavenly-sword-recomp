#!/usr/bin/env python3
"""Start-up loops of a lifted SPU job program handed to port/ext/hs_spu_fill.h.

    spu_fill_native.py <spu_recomp.c> --header PATH [--out FILE]

Run AFTER spu_lean_exits.py --ab. In every function whose name ends in __lean or __lean_iso:

  the .bss clear                                           hs_spu_fill16(ctx, &r_3, &r_4, &r_5, &r_6, r_126._u32[0])
    loc_X:
            spu_ls_write128(ctx, r_3._u32[0] + r_126._u32[0], r_5);
            r_3 = spu_ai(r_3, 16);
            r_6 = spu_clgt(r_4, r_3);
            if (r_6._u32[0] != 0) goto loc_X;

  an empty countdown to zero                               hs_spu_cnt_nz(ctx, &r_A)
    loc_X:
            [if (ctx->int_enable && ...) { ... return; }]
            r_A = spu_ai(r_A, -1);
            if (r_A._u32[0] != 0) goto loc_X;

  an empty countdown to minus one                          hs_spu_cnt_m1(ctx, &r_A, &r_B)
    loc_X:
            [if (ctx->int_enable && ...) { ... return; }]
            r_A = spu_ai(r_A, -1);
            r_B = spu_ceqi(r_A, -1);
            if (r_B._u32[0] == 0) goto loc_X;

gets `if (<helper>) goto hs_fill_done_N;` on the line BEFORE its label (asked once on the way in, not at
every turn, so a declined helper costs the loop nothing) and the label `hs_fill_done_N: ;` behind its last
line. The loop itself stays (the helpers decline whenever their plain rule might not hold), and the
__old / __old_iso bodies are not touched, so HS_SPU_LEAN=2 compares the new path with the loops wherever
it compares bodies. Idempotent (marker). Fails if no .bss clear is found.
Generated game code: the output is never committed."""
import re
import sys

MARK = "/* spu_fill_native */"
EOL = r"[ \t]*\r?\n"
LAB = r"(?P<lab>^loc_(?P<a>[0-9A-Fa-f]{8}):" + EOL + ")"
CHK = (r"(?P<chk>[ \t]*if \(ctx->int_enable && \(ctx->event_status & ctx->event_mask\)\) \{[^\r\n]*return; \}"
       + EOL + ")?")
FILL = re.compile(
    LAB +
    r"(?P<body>(?P<ind>[ \t]*)spu_ls_write128\(ctx, r_3\._u32\[0\] \+ r_126\._u32\[0\], r_5\);" + EOL +
    r"[ \t]*r_3 = spu_ai\(r_3, 16\);" + EOL +
    r"[ \t]*r_6 = spu_clgt\(r_4, r_3\);" + EOL +
    r"[ \t]*if \(r_6\._u32\[0\] != 0\) goto loc_(?P=a);" + EOL + ")", re.M)
NZ = re.compile(
    LAB + CHK +
    r"(?P<body>(?P<ind>[ \t]*)(?P<r>r_\d+) = spu_ai\((?P=r), -1\);" + EOL +
    r"[ \t]*if \((?P=r)\._u32\[0\] != 0\) goto loc_(?P=a);" + EOL + ")", re.M)
M1 = re.compile(
    LAB + CHK +
    r"(?P<body>(?P<ind>[ \t]*)(?P<r>r_\d+) = spu_ai\((?P=r), -1\);" + EOL +
    r"[ \t]*(?P<f>r_\d+) = spu_ceqi\((?P=r), -1\);" + EOL +
    r"[ \t]*if \((?P=f)\._u32\[0\] == 0\) goto loc_(?P=a);" + EOL + ")", re.M)
HEAD = re.compile(r"^(?:static )?void (\w+)\(spu_context\* ctx\) \{\s*$", re.M)


def main():
    args = sys.argv[1:]
    src = args[0]
    out = src
    header = None
    i = 1
    while i < len(args):
        if args[i] == "--out":
            out = args[i + 1]; i += 2
        elif args[i] == "--header":
            header = args[i + 1]; i += 2
        else:
            raise SystemExit("unknown argument " + args[i])
    if not header:
        raise SystemExit("--header PATH is required")
    s = open(src, newline="", encoding="utf-8").read()
    if MARK in s:
        if out != src:
            open(out, "w", newline="", encoding="utf-8").write(s)
        print("spu_fill_native: already done")
        return
    nl = "\r\n" if "\r\n" in s else "\n"
    serial = [0]

    def run(rx, call, text):
        heads = [(m.start(), m.group(1)) for m in HEAD.finditer(text)]

        def owner(pos):
            name = ""
            for p, n in heads:
                if p > pos:
                    break
                name = n
            return name

        done = [0]
        seen = [0]

        def rep(m):
            seen[0] += 1
            fn = owner(m.start())
            if not (fn.endswith("__lean") or fn.endswith("__lean_iso")):
                return m.group(0)
            g = m.groupdict()
            if g.get("f") is not None and g["f"] == g["r"]:
                return m.group(0)
            done[0] += 1
            serial[0] += 1
            return ("%sif (%s) goto hs_fill_done_%d;%s" % (m.group("ind"), call(m), serial[0], nl)
                    + m.group("lab") + (g.get("chk") or "") + m.group("body")
                    + "hs_fill_done_%d: ;%s" % (serial[0], nl))

        return rx.sub(rep, text), done[0], seen[0]

    s, nf, sf = run(FILL, lambda m: "hs_spu_fill16(ctx, &r_3, &r_4, &r_5, &r_6, r_126._u32[0])", s)
    if not nf:
        raise SystemExit("spu_fill_native: no .bss clear loop in a lean body of %s (%d loops seen in all)" % (src, sf))
    s, nz, sz = run(NZ, lambda m: "hs_spu_cnt_nz(ctx, &%s)" % m.group("r"), s)
    s, nm, sm = run(M1, lambda m: "hs_spu_cnt_m1(ctx, &%s, &%s)" % (m.group("r"), m.group("f")), s)
    inc = list(re.finditer(r"^#include [^\r\n]*\r?\n", s, re.M))
    at = inc[-1].end() if inc else 0
    s = s[:at] + MARK + nl + '#include "%s"%s' % (header.replace("\\", "/"), nl) + s[at:]
    open(out, "w", newline="", encoding="utf-8").write(s)
    print("spu_fill_native: lean bodies changed: %d of %d .bss clears, %d of %d countdowns to zero, "
          "%d of %d countdowns to minus one" % (nf, sf, nz, sz, nm, sm))


if __name__ == "__main__":
    main()
