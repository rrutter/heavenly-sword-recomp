#!/usr/bin/env python3
"""Remember the result of a PURE loop of a lifted job module (in place, or to --out).

    spu_lift_memo.py <spu_recomp.c> [--out FILE] --var NAME [--udiv NAME2 HEADER [--fast NAME3 HEADER3]] ADDR [ADDR ...]

ADDR is a label of the lift whose block is register-only statements ending in a branch back
to the label (no memory, no channel, no call): what the loop leaves in its registers is a
function of what they held on arrival and of nothing else. Every copy of that block in the
file (a chunk of its own and the copies inlined into larger functions) is rewritten so that,
when the run-time switch `int NAME` is non-zero, the thread keeps the last arrival state and
the state the loop left, and the same arrival state again takes the remembered result instead
of running the loop. All four lanes of every register the loop reads are compared and all
four lanes of every register it writes are restored, so the result is bit-identical by
construction. NAME = 2 runs the loop on every hit as well and compares (NAME_bad() on a
difference); NAME = 1 does that on every 4096th hit. NAME_stat(lookups, hits) is called
every 2^20 lookups of a thread.

First user: army2 (423DC202), loop 0x7A58 = a bit-by-bit divide of a per-soldier value by the
constant 13 that the compiler left inside the per-neighbour loop: 31% of the job's samples on
the PS5 (log 162), about 280 SPU instructions for a result that is the same for every
neighbour of a soldier. The native tree's --memo is the same idea inside a tree
(spu_native_tree_jm.py); the tree as a whole was no faster on the PS5, this keeps the lift.

--udiv NAME2 HEADER (2026-12-12): a loop that is the SPU compiler's bit-by-bit unsigned divide
(T = Q | M; M >>= 1; G = D > N; S = N - D; D >>= 1; Q = selb(T, Q, G); N = selb(S, N, G); while M)
also gets, ahead of the memo, the one-step form of HEADER (port/ext/hs_spu_udiv.h): when the run-time
switch `int NAME2` is non-zero the registers get what the loop would leave (every arrival state is
handled, all four words) and the loop is not run, except for about one use in 4096, picked by a hash
of the dividend (no counter, no thread-local state), which runs the loop as well and compares: the
spot check that stays on in flight. NAME2 = 2 runs the loop as well on every use and compares
(NAME2_bad() on a difference; NAME2_note(handled, &Q, &M, &D, &N) counts and may show the arrival state). No thread-local state: the memo's five
thread-local variables cost more than the loop on the PS5 (emulated TLS), which is why flight 150
gained nothing. A loop of another shape is an error.

--fast NAME3 HEADER3 (2026-12-13, needs --udiv): three exact cuts in the pass the divide loop belongs to
(port/ext/hs_army2_fast.h; `int NAME3` holds the bits in force: 1 divide, 2 conversions, 4 reciprocal,
8 check mode).
  1. the divide loop round by round in vector form (hs_spu_udiv_rounds of HEADER) instead of the
     lift's statements; check mode, and about one use in 4096 without it, runs the loop as well and
     compares (NAME3_bad(0); NAME3_count(0, 1) counts in check mode);
  2. every `r = spu_cuflt(x, 155)` of the pass becomes hs_a2_cuflt155(x);
  3. the pass's `a = spu_frest(c)` ... `a = spu_fi(c, a)` pair becomes hs_a2_frest25 / hs_a2_fi25.
"The pass" is the statements from the loop's end to the next label or the function's end. Each copy
must hold exactly FAST_CUFLT conversions and one frest/fi pair, or the script stops: a lift that has
changed is not rewritten by guesswork.

Idempotent: a file that already carries the marker is left alone. Generated game code: the
output is never committed."""
import re
import sys

MARK = "/* spu_lift_memo */"
PURE = re.compile(r"^\s+r_(\d+) = spu_\w+\(([^;]*)\);$")
PUREARG = re.compile(r"^(?:r_(\d+)|-?\d+|0x[0-9A-Fa-f]+)$")
SKIP = re.compile(r"^\s*/\*[^*]*\*/;$")
FAST_CUFLT = 4      # conversions in one copy of army2's pass 0x7A58


def main():
    args = sys.argv[1:]
    out = var = None
    if "--out" in args:
        i = args.index("--out"); out = args[i + 1]; del args[i:i + 2]
    if "--var" in args:
        i = args.index("--var"); var = args[i + 1]; del args[i:i + 2]
    udiv = uhdr = None
    if "--udiv" in args:
        i = args.index("--udiv"); udiv, uhdr = args[i + 1], args[i + 2]; del args[i:i + 3]
    fast = fhdr = None
    if "--fast" in args:
        i = args.index("--fast"); fast, fhdr = args[i + 1], args[i + 2]; del args[i:i + 3]
        if not udiv:
            sys.exit("--fast needs --udiv")
    if len(args) < 2 or not var:
        sys.exit(__doc__)
    path, addrs = args[0], [int(a, 16) for a in args[1:]]
    text = open(path, encoding="utf-8").read()
    if MARK in text:
        if out and out != path:
            open(out, "w", encoding="utf-8", newline="\n").write(text)
        print("%s: already carries the loop memo" % path)
        return
    lines = text.split("\n")
    total = 0
    for a in addrs:
        label = "loc_%08X:" % a
        back = re.compile(r"^(\s+)if \(r_(\d+)\._u32\[0\] ([!=])= 0\) goto loc_%08X;$" % a)
        res, i, k = [], 0, 0
        while i < len(lines):
            if lines[i] != label:
                res.append(lines[i]); i += 1
                continue
            j = i + 1
            intchk = None
            if lines[j].lstrip().startswith("if (ctx->int_enable"):
                intchk = lines[j]; j += 1
            body, ins, outs = [], [], []
            while True:
                ln = lines[j]
                if SKIP.match(ln):
                    j += 1
                    continue
                m = PURE.match(ln)
                if not m:
                    break
                for arg in m.group(2).split(","):
                    ma = PUREARG.match(arg.strip())
                    if not ma:
                        sys.exit("loop 0x%X: not a register-only statement: %s" % (a, ln.strip()))
                    if ma.group(1) and int(ma.group(1)) not in outs and int(ma.group(1)) not in ins:
                        ins.append(int(ma.group(1)))
                if int(m.group(1)) not in outs:
                    outs.append(int(m.group(1)))
                body.append(ln); j += 1
            mb = back.match(lines[j])
            if not mb or not body:
                sys.exit("loop 0x%X: the block does not end in a branch back to itself: %s" % (a, lines[j].strip()))
            cr = int(mb.group(2))
            if cr not in outs and cr not in ins:
                ins.append(cr)
            v = "slm_%X_%d" % (a, k)
            ind = mb.group(1)
            ud_pre, ud_post = [], []
            if udiv:
                st = [re.match(r"^\s+r_(\d+) = spu_(\w+)\(([^;]*)\);$", b) for b in body]
                ops = [(int(x.group(1)), x.group(2), [y.strip() for y in x.group(3).split(",")]) for x in st]
                def reg(x):
                    return int(x[2:]) if x.startswith("r_") else None
                shape = len(ops) == 7 and [o[1] for o in ops] == ["or", "rotqmbii", "clgt", "sf", "rotqmbii", "selb", "selb"]
                if shape:
                    T, Q, M = ops[0][0], reg(ops[0][2][0]), reg(ops[0][2][1])
                    G, D, N = ops[2][0], reg(ops[2][2][0]), reg(ops[2][2][1])
                    S = ops[3][0]
                    shape = (ops[1] == (M, "rotqmbii", ["r_%d" % M, "-1"]) and ops[3][2] == ["r_%d" % D, "r_%d" % N]
                             and ops[4] == (D, "rotqmbii", ["r_%d" % D, "-1"])
                             and ops[5] == (Q, "selb", ["r_%d" % T, "r_%d" % Q, "r_%d" % G])
                             and ops[6] == (N, "selb", ["r_%d" % S, "r_%d" % N, "r_%d" % G])
                             and cr == M and mb.group(3) == "!" and len({T, Q, M, G, D, N, S}) == 7)
                if not shape:
                    sys.exit("loop 0x%X: not the unsigned divide loop --udiv knows" % a)
                names = [("q", Q), ("m", M), ("d", D), ("n", N), ("t", T), ("g", G), ("s", S)]
                u = v + "_u"
                spot = "((r_%d._u32[0] ^ r_%d._u32[1]) * 2654435761u) >> 20 == 0x5A5u" % (N, N)
                take = "{ %s goto %s_done; }" % (" ".join("r_%d = %s%s;" % (r, u, c) for c, r in names), v)
                same = " && ".join("r_%d._u64[0] == %s%s._u64[0] && r_%d._u64[1] == %s%s._u64[1]" % (r, u, c, r, u, c) for c, r in names)
                ud_pre = [
                    ind + "  extern int %s; extern void %s_bad(void); extern void %s_note(int, const void*, const void*, const void*, const void*);" % (udiv, udiv, udiv),
                    ind + "  const int %s = %s; int %sc = 0; u128 %sq, %sm, %sd, %sn, %st, %sg, %ss;" % (u, udiv, u, u, u, u, u, u, u, u),
                ]
                if fast:
                    # the vector rounds take the divide when their bit is set (the one-step form otherwise, as before)
                    ud_pre += [
                        ind + "  const int %sf = %s; const int %sr = (%sf & HS_A2F_DIV) != 0;" % (u, fast, u, u),
                        ind + "  if (%sr) {" % u,
                        ind + "      %sq = r_%d; %sm = r_%d; %sd = r_%d; %sn = r_%d;" % (u, Q, u, M, u, D, u, N),
                        ind + "      %sc = hs_spu_udiv_rounds(&%sq, &%sm, &%sd, &%sn, &%st, &%sg, &%ss);" % (u, u, u, u, u, u, u, u),
                        ind + "      if (__builtin_expect((%sf & HS_A2F_CHECK) != 0, 0)) %s_count(0, 1);" % (u, fast),
                        ind + "      else if (__builtin_expect(!(%s), 1)) %s" % (spot, take),
                        ind + "  } else",
                    ]
                ud_pre += [
                    ind + "  if (%s) {" % u,
                    ind + "      %sq = r_%d; %sm = r_%d; %sd = r_%d; %sn = r_%d;" % (u, Q, u, M, u, D, u, N),
                    ind + "      %sc = hs_spu_udiv_closed(&%sq, &%sm, &%sd, &%sn, &%st, &%sg, &%ss);" % (u, u, u, u, u, u, u, u),
                    ind + "      if (%s == 2 || %s) %s_note(%sc, &r_%d, &r_%d, &r_%d, &r_%d);" % (u, spot, udiv, u, Q, M, D, N),
                    ind + "      else if (%sc) %s" % (u, take),
                    ind + "  }",
                ]
                if fast:
                    ud_post = [ind + "  if (%sc && !(%s)) { if (%sr) %s_bad(0); else %s_bad(); }" % (u, same, u, fast, udiv)]
                else:
                    ud_post = [ind + "  if (%sc && !(%s)) %s_bad();" % (u, same, udiv)]
            eq_in = " && ".join("r_%d._u64[0] == %s_k[%d]._u64[0] && r_%d._u64[1] == %s_k[%d]._u64[1]" % (r, v, n, r, v, n) for n, r in enumerate(ins))
            eq_out = " && ".join("r_%d._u64[0] == %s_o[%d]._u64[0] && r_%d._u64[1] == %s_o[%d]._u64[1]" % (r, v, n, r, v, n) for n, r in enumerate(outs))
            res.append(label)
            if intchk:
                res.append(intchk)
            res += [
                ind + "{ " + MARK + " extern int %s; extern void %s_bad(void); extern void %s_stat(unsigned long long, unsigned long long);" % (var, var, var),
                ind + "  static SPU_THREAD_LOCAL u128 %s_k[%d], %s_o[%d]; static SPU_THREAD_LOCAL int %s_ok; static SPU_THREAD_LOCAL unsigned long long %s_n, %s_h;" % (v, len(ins), v, len(outs), v, v, v),
            ]
            res += ud_pre
            res += [
                ind + "  const int %s_m = %s; int %s_hit = 0;" % (v, var, v),
                ind + "  if (%s_m) {" % v,
                ind + "      if (!(++%s_n & 0xFFFFFu)) %s_stat(%s_n, %s_h);" % (v, var, v, v),
                ind + "      %s_hit = %s_ok && %s;" % (v, v, eq_in),
                ind + "      if (%s_hit) {" % v,
                ind + "          if ((++%s_h & 0xFFFu) && %s_m != 2) { %s goto %s_done; }" % (v, v, " ".join("r_%d = %s_o[%d];" % (r, v, n) for n, r in enumerate(outs)), v),
                ind + "      } else { %s }" % " ".join("%s_k[%d] = r_%d;" % (v, n, r) for n, r in enumerate(ins)),
                ind + "  }",
                ind + "  goto %s_body;" % v,
                "%s_loop:" % v,
            ]
            if intchk:
                res.append(intchk)
            res.append("%s_body:" % v)
            res += body
            res.append("%sif (r_%d._u32[0] %s= 0) goto %s_loop;" % (ind, cr, mb.group(3), v))
            res += [
                ind + "  if (%s_m) {" % v,
                ind + "      if (%s_hit) { if (!(%s)) %s_bad(); }" % (v, eq_out, var),
                ind + "      else { %s %s_ok = 1; }" % (" ".join("%s_o[%d] = r_%d;" % (v, n, r) for n, r in enumerate(outs)), v),
                ind + "  }",
            ]
            res += ud_post
            res += [
                "%s_done:;" % v,
                ind + "}",
            ]
            print("loop 0x%X copy %d: %d statements; reads %s; writes %s%s" % (a, k, len(body), " ".join("$%d" % r for r in ins),
                                                                             " ".join("$%d" % r for r in outs), "; interrupt check kept" if intchk else ""))
            k += 1
            i = j + 1
            if fast:
                # the pass: from the loop's end to the next label or the end of the function
                e = i
                while not (lines[e].startswith("loc_") or lines[e] == "}"):
                    e += 1
                ncu = 0; fr = None; nfi = 0
                for x in range(i, e):
                    ln = lines[x]
                    m = re.match(r"^(\s+r_\d+ = )spu_cuflt\((r_\d+), 155\);$", ln)
                    if m:
                        lines[x] = "%shs_a2_cuflt155(%s);" % (m.group(1), m.group(2)); ncu += 1
                        continue
                    m = re.match(r"^(\s+)(r_\d+) = spu_frest\((r_\d+)\);$", ln)
                    if m:
                        if fr:
                            sys.exit("loop 0x%X copy %d: a second frest in the pass" % (a, k - 1))
                        fr = (x, m.group(2), m.group(3))
                        continue
                    if fr and not nfi:
                        m = re.match(r"^(\s+)(r_\d+) = spu_fi\((r_\d+), (r_\d+)\);$", ln)
                        if m and (m.group(2), m.group(3), m.group(4)) == (fr[1], fr[2], fr[1]):
                            lines[x] = "%s%s = hs_a2_fi25(%s, %s);" % (m.group(1), fr[1], fr[2], fr[1]); nfi += 1
                            continue
                        # until the fi, nothing may write the estimate or its input
                        m = re.match(r"^\s+(r_\d+) = ", ln)
                        if m and m.group(1) in (fr[1], fr[2]):
                            sys.exit("loop 0x%X copy %d: %s is written between the frest and its fi" % (a, k - 1, m.group(1)))
                if ncu != FAST_CUFLT or not fr or nfi != 1:
                    sys.exit("loop 0x%X copy %d: the pass holds %d cuflt(.., 155), %s frest, %d matching fi; expected %d, 1, 1"
                             % (a, k - 1, ncu, "a" if fr else "no", nfi, FAST_CUFLT))
                lines[fr[0]] = re.sub(r"spu_frest\(", "hs_a2_frest25(", lines[fr[0]])
                print("loop 0x%X copy %d: fast pass, lines %d-%d: %d conversions, the frest/fi pair of %s" % (a, k - 1, i + 1, e, ncu, fr[2]))
        if not k:
            sys.exit("loop 0x%X: label %s not found" % (a, label))
        total += k
        lines = res
    if udiv:
        for i, ln in enumerate(lines):
            if ln.startswith("#include"):
                last_inc = i
        lines.insert(last_inc + 1, '#include "%s"   /* spu_lift_memo --udiv */' % uhdr.replace("\\", "/"))
        if fast:
            lines.insert(last_inc + 2, '#include "%s"   /* spu_lift_memo --fast */' % fhdr.replace("\\", "/"))
    open(out or path, "w", encoding="utf-8", newline="\n").write("\n".join(lines))
    print("%s: %d loop copies remembered (switch %s%s%s)" % (out or path, total, var, ", one-step divide switch %s" % udiv if udiv else "",
                                                               ", fast pass switch %s" % fast if fast else ""))


if __name__ == "__main__":
    main()
