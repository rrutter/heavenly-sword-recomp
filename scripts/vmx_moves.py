#!/usr/bin/env python3
"""Lifted vector byte moves as helper calls (runtime/ppu/ppu_vmx.h).

    vmx_moves.py <recompiled dir> [--check]

Older lifts carry vperm, vsldoi, lvsl and lvsr inline at every site: a byte loop
into a temporary and a 16-byte copy back (about 175 host instructions for one
vperm, plus a store-forwarding stall). This pass rewrites exactly those four
single-line shapes in ppu_recomp_*.cpp into

    vmx_vperm(&ctx->vr[D], &ctx->vr[A], &ctx->vr[B], &ctx->vr[C]);
    vmx_vsldoi(&ctx->vr[D], &ctx->vr[A], &ctx->vr[B], SH);
    vmx_lvsl(&ctx->vr[D], (EA));      vmx_lvsr(&ctx->vr[D], (EA));

which ppu_vmx.h turns into two shuffles and a blend, one palignr, or one byte add;
with PPU_VMX_LEGACY=1 into the former byte loops (the switch back), and with
PPU_VMX_VERIFY=1 into both, compared. Nothing else in a file changes. The current
lifter (tools/ppu_lifter.py) writes the helper calls itself, so this is for a lift
made before 2026-12-08; it does nothing on a file that is already converted.

--check only counts (old shapes left, helper calls present) and changes nothing.
Run it after the other passes of scripts/lift.sh or before: it touches no line they do.
"""
import glob
import os
import re
import sys

V = r"&ctx->vr\[(\d+)\]"
VPERM = re.compile(r"^(\s*)\{ uint8_t\* a = \(uint8_t\*\)" + V + r"; uint8_t\* b = \(uint8_t\*\)" + V +
                   r"; uint8_t\* c = \(uint8_t\*\)" + V + r"; uint8_t\* d = \(uint8_t\*\)" + V +
                   r"; uint8_t tmp\[16\]; for \(int i = 0; i < 16; i\+\+\) \{ uint8_t sel = c\[i\] & 0x1F; "
                   r"tmp\[i\] = \(sel < 16\) \? a\[sel\] : b\[sel - 16\]; \} memcpy\(d, tmp, 16\); \}(\r?\n?)$")
VSLDOI = re.compile(r"^(\s*)\{ uint8_t tmp\[32\]; memcpy\(tmp, " + V + r", 16\); memcpy\(tmp\+16, " + V +
                    r", 16\); memcpy\(" + V + r", tmp \+ (\d+), 16\); \}(\r?\n?)$")
LVSL = re.compile(r"^(\s*)\{ uint8_t b = \(uint8_t\)\(\((.+)\) & 0xF\); for \(int i = 0; i < 16; i\+\+\) "
                  r"\(\(uint8_t\*\)" + V + r"\)\[i\] = b \+ i; \}(\r?\n?)$")
LVSR = re.compile(r"^(\s*)\{ uint8_t b = \(uint8_t\)\(16 - \(\((.+)\) & 0xF\)\); for \(int i = 0; i < 16; i\+\+\) "
                  r"\(\(uint8_t\*\)" + V + r"\)\[i\] = b \+ i; \}(\r?\n?)$")


def convert(line, n):
    if "sel < 16" in line:
        m = VPERM.match(line)
        if m:
            ind, a, b, c, d, nl = m.groups()
            n["vperm"] += 1
            return "%svmx_vperm(&ctx->vr[%s], &ctx->vr[%s], &ctx->vr[%s], &ctx->vr[%s]);%s" % (ind, d, a, b, c, nl)
        n["unmatched"] += 1
    elif "tmp + " in line:
        m = VSLDOI.match(line)
        if m:
            ind, a, b, d, sh, nl = m.groups()
            if int(sh) > 15:
                sys.exit("vsldoi with a count over 15: %s" % line.strip())
            n["vsldoi"] += 1
            return "%svmx_vsldoi(&ctx->vr[%s], &ctx->vr[%s], &ctx->vr[%s], %s);%s" % (ind, d, a, b, sh, nl)
        n["unmatched"] += 1
    elif "= b + i" in line:
        m = LVSR.match(line)
        if m:
            ind, ea, d, nl = m.groups()
            n["lvsr"] += 1
            return "%svmx_lvsr(&ctx->vr[%s], (%s));%s" % (ind, d, ea, nl)
        m = LVSL.match(line)
        if m:
            ind, ea, d, nl = m.groups()
            n["lvsl"] += 1
            return "%svmx_lvsl(&ctx->vr[%s], (%s));%s" % (ind, d, ea, nl)
        n["unmatched"] += 1
    return line


def main():
    args = [a for a in sys.argv[1:] if a != "--check"]
    check = "--check" in sys.argv[1:]
    if len(args) != 1:
        sys.exit(__doc__)
    files = sorted(glob.glob(os.path.join(args[0], "ppu_recomp_*.cpp")))
    if not files:
        sys.exit("no ppu_recomp_*.cpp in %s" % args[0])
    tot = {"vperm": 0, "vsldoi": 0, "lvsl": 0, "lvsr": 0, "unmatched": 0}
    have = {"vmx_vperm(": 0, "vmx_vsldoi(": 0, "vmx_lvsl(": 0, "vmx_lvsr(": 0}
    for p in files:
        n = dict.fromkeys(tot, 0)
        with open(p, "r", encoding="latin-1", newline="") as f:
            lines = f.readlines()
        out = []
        for ln in lines:
            for k in have:
                if k in ln:
                    have[k] += 1
            out.append(convert(ln, n))
        changed = sum(n[k] for k in ("vperm", "vsldoi", "lvsl", "lvsr"))
        if changed and not check:
            tmp = p + ".vmxtmp"
            with open(tmp, "w", encoding="latin-1", newline="") as f:
                f.writelines(out)
            os.replace(tmp, p)
        for k in tot:
            tot[k] += n[k]
    print("%s %d files: vperm %d, vsldoi %d, lvsl %d, lvsr %d %s; helper calls already there: vperm %d, vsldoi %d, lvsl %d, lvsr %d"
          % ("checked" if check else "converted", len(files), tot["vperm"], tot["vsldoi"], tot["lvsl"], tot["lvsr"],
             "old shapes found" if check else "sites rewritten",
             have["vmx_vperm("], have["vmx_vsldoi("], have["vmx_lvsl("], have["vmx_lvsr("]))
    if tot["unmatched"]:
        sys.exit("%d line(s) look like one of the shapes but did not match exactly: not converted, look at them" % tot["unmatched"])


if __name__ == "__main__":
    main()
