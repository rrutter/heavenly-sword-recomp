#!/usr/bin/env python3
"""Kernel calls put into the generated job-module call trees (nt_tree.c).

    jm_tree_patch.py <step> <nt_tree.c>

Each step is one hand-written kernel attached at a fixed point of a generated tree; the
shell generators (scripts/*_native_gen.sh) and the builder (builder/hsbuild) both call it.
Steps: anim_k10ee8, anim_k6940, anim_k52c0, bs_k5530, bs_k4d50, flags_k4268, and rename:<tag> (the dispatcher calls
hs_jobnt_{callee_bail,fast_miss,fast} -> hs_jobnt_<tag>_...). Moved here verbatim from the
shell scripts' inline Python; no game code inside.
"""
import re, sys

def anim_k10ee8(p):
    # every copy of 0x10EE8 (its own root, or inlined in a bigger tree such as D7E0's) gets the kernel at its entry
    s = open(p, encoding="utf-8").read()
    CALL = ("    ak_on = hs_anim_k10ee8(ctx, ls, &r_3, &r_4, &r_5, &r_6, &r_7, &r_8, &r_9,"
            " &r_10, &r_11, &r_12, &r_13, &r_14, &ak_f5);\n")
    FIX = "    if (ak_on) { r_4._u32[3] = ak_f5; r_5._u32[3] = ak_f5; r_6._u32[3] = ak_f5; ak_on = 0; }\n"
    out = []; n = 0
    for m in re.finditer(r'(?ms)^int nt_b2bca427_\w+\(spu_context\* ctx\)\n\{\n.*?(?=^int nt_b2bca427_|\Z)', s):
        f = m.group(0)
        if "    L_10EE8:;\n" in f:
            assert f.count("    L_10EE8:;\n") == 1 and f.count("    L_11F50:;\n") == 1
            f = f.replace("{\n", "{\n    uint32_t ak_f5 = 0; int ak_on = 0;\n", 1)
            f = f.replace("    L_10EE8:;\n", "    L_10EE8:;\n" + CALL)
            f = f.replace("    L_11F50:;\n", FIX + "    L_11F50:;\n")
            n += 1
        out.append((m.start(), m.end(), f))
    for a, b, f in reversed(out): s = s[:a] + f + s[b:]
    first = re.search(r'(?m)^int nt_b2bca427_', s).start()
    s = s[:first] + ("int hs_anim_k10ee8(spu_context*, uint8_t*, u128*, u128*, u128*, u128*, u128*, u128*, u128*, u128*,"
                     " u128*, u128*, u128*, u128*, uint32_t*);\n") + s[first:]
    open(p, "w", encoding="utf-8").write(s)
    print("kernel call put at the entry of 0x10EE8 in %d function(s)" % n)

def anim_k6940(p):
    s = open(p, encoding="utf-8").read()
    CALL = ("    ks_on = hs_anim_k6940(ctx, ls, &r_3, &r_4, &r_5, &r_6, &r_7, &r_8, &r_9, &r_10, &r_11, &r_12, &r_13,"
            " &r_14, &r_15, &r_16, &r_17, &ks_fix3);\n")
    ZERO = "    r_3 = spu_il(0);\n"; SUM = "    r_3 = ks_on ? ks_fix3 : spu_il(0);\n"
    out = []; n = 0
    for m in re.finditer(r'(?ms)^int nt_b2bca427_\w+\(spu_context\* ctx\)\n\{\n.*?(?=^int nt_b2bca427_|\Z)', s):
        f = m.group(0)
        if "    L_6940:;\n" in f:
            assert f.count("    L_6940:;\n") == 1 and f.count("    L_69C8:;\n") == 1
            a = f.index("    L_6940:;\n"); b = f.index("    L_69C8:;\n")
            assert a < b and f[a:b].count(ZERO) == 1
            f = f[:a] + f[a:b].replace(ZERO, SUM) + f[b:]
            f = f.replace("{\n", "{\n    u128 ks_fix3 = spu_il(0); int ks_on = 0;\n", 1)
            f = f.replace("    L_6940:;\n", "    L_6940:;\n" + CALL)
            n += 1
        out.append((m.start(), m.end(), f))
    for a, b, f in reversed(out): s = s[:a] + f + s[b:]
    first = re.search(r'(?m)^int nt_b2bca427_', s).start()
    s = s[:first] + ("int hs_anim_k6940(spu_context*, uint8_t*, u128*, u128*, u128*, u128*, u128*, u128*, const u128*, const u128*,"
                     " u128*, const u128*, const u128*, u128*, const u128*, const u128*, const u128*, u128*);\n") + s[first:]
    open(p, "w", encoding="utf-8").write(s)
    print("key search call put at the entry of 0x6940 in %d function(s)" % n)

def anim_k52c0(p):
    s = open(p, encoding="utf-8").read()
    AT = "    if (r_38._u32[0] == 0) goto L_5548;\n"
    CALL = "    hs_anim_k52c0(ctx, ls, &r_3, &r_4, &r_7, &r_8, &r_21, &r_38);\n"
    out = []; n = 0
    for m in re.finditer(r'(?ms)^int nt_b2bca427_\w+\(spu_context\* ctx\)\n\{\n.*?(?=^int nt_b2bca427_|\Z)', s):
        f = m.group(0)
        if "    L_52C0:;\n" in f:
            assert f.count("    L_52C0:;\n") == 1 and f.count("    L_53E8:;\n") == 1
            a = f.index("    L_52C0:;\n"); b = f.index("    L_53E8:;\n")
            assert a < b and f[a:b].count(AT) == 1 and f[a:b].count("    r_38 = ") == 1
            f = f[:a] + f[a:b].replace(AT, AT + CALL) + f[b:]
            n += 1
        out.append((m.start(), m.end(), f))
    for a, b, f in reversed(out): s = s[:a] + f + s[b:]
    first = re.search(r'(?m)^int nt_b2bca427_', s).start()
    s = s[:first] + ("void hs_anim_k52c0(spu_context*, uint8_t*, const u128*, u128*, const u128*, const u128*, u128*, u128*);\n") + s[first:]
    open(p, "w", encoding="utf-8").write(s)
    print("joint table loop call put into 0x52C0 in %d function(s)" % n)

def bs_k5530(p):
    s = open(p, encoding="utf-8").read()
    f = s.index("int nt_925bbb86_05530(spu_context* ctx)")
    g = s.index("    goto L_55E8;\n", f)
    s = s[:g] + "    hs_bs_k5530(ctx, ls, &r_24, &r_6, r_11, r_1, r_21, r_22);\n" + s[g:]
    h = s.index("int nt_925bbb86_05530(spu_context* ctx)")
    s = s[:h] + "void hs_bs_k5530(spu_context*, uint8_t*, u128*, u128*, u128, u128, u128, u128);\n" + s[h:]
    open(p, "w", encoding="utf-8").write(s)
    print("kernel call put at the loop entry of 0x5530")

def bs_k4d50(p):
    s = open(p, encoding="utf-8").read()
    f = s.index("int nt_925bbb86_04D50(spu_context* ctx)")
    g = s.index("    goto L_4E20;\n", f)
    s = s[:g] + ("    hs_bs_k4d50(ctx, ls, &r_15, &r_14, &r_31, r_1, r_18, r_19, r_24, r_26, r_27, r_28, r_32, r_33,"
                 " r_36, r_38, r_39, r_53);\n") + s[g:]
    s = s[:f] + ("void hs_bs_k4d50(spu_context*, uint8_t*, u128*, u128*, u128*, u128, u128, u128, u128, u128, u128, u128,"
                 " u128, u128, u128, u128, u128, u128);\n") + s[f:]
    open(p, "w", encoding="utf-8").write(s)
    print("kernel call put at the loop entry of 0x4D50")

def flags_k4268(p):
    s = open(p, encoding="utf-8").read()
    f = s.index("int nt_56273c8e_04138(spu_context* ctx)")
    g = s.index("    L_4268:;\n", f)
    assert s.count("    L_4268:;\n") == 1 and "r_23 = spu_il(24);\n" in s[g - 40:g]
    s = s[:g] + "    hs_flags_k4268(ctx, ls, &r_20, &r_21, &r_22, r_14, r_15, r_16, r_17);\n" + s[g:]
    s = s[:f] + "void hs_flags_k4268(spu_context*, uint8_t*, u128*, u128*, u128*, u128, u128, u128, u128);\n" + s[f:]
    open(p, "w", encoding="utf-8").write(s)
    print("kernel call put before the loop head of 0x4138")


def rename(p, tag):
    s = open(p, encoding="utf-8").read()
    s = re.sub(r"\bhs_jobnt_(callee_bail|fast_miss|fast)\b", r"hs_jobnt_%s_\1" % tag, s)
    open(p, "w", encoding="utf-8", newline="\n").write(s)


STEPS = {"anim_k10ee8": anim_k10ee8, "anim_k6940": anim_k6940, "anim_k52c0": anim_k52c0, "bs_k5530": bs_k5530, "bs_k4d50": bs_k4d50, "flags_k4268": flags_k4268}


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    step, p = sys.argv[1], sys.argv[2]
    if step.startswith("rename:"):
        rename(p, step.split(":", 1)[1])
    elif step in STEPS:
        STEPS[step](p)
    else:
        sys.exit("unknown step " + step)


if __name__ == "__main__":
    main()
