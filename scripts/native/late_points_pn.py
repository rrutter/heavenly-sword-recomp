#!/usr/bin/env python3
"""The later wait's points (scripts/anim_late_points.py, port/ext/hs_anim_late.cpp) in a set of files with native main.

    late_points_pn.py <recompiled_pn... dir>

Native main calls its own versions of the guarded functions (pn_XXXXXXXX) without passing the lifted ones, so both get the
point: the lifted body behind PN_ENTRY, the native one at its first line, with the stack pointer and the two arguments it was
given. The end of the update half (func_004EAE80) gets it in both. Runs last, on the finished set. Idempotent. The game's code
is not changed otherwise.
--native <n>: so many of the functions must have a native version (the builder's list of the edition says how many). At the end every
point is read back from the files: one missing, or another number, is an error and the feature is refused (guard_points.py)."""
import glob, os, re, sys
def HS_PT(a): return a      # version_port.py: another edition's address, or an odd number where it has none (guard_points.py refuses then)
d = sys.argv[1]
GUARD = [HS_PT(0x006D21E0), HS_PT(0x006D17E0), HS_PT(0x006D26E8), HS_PT(0x006D2828), HS_PT(0x006D29E0), HS_PT(0x006D1CAC), HS_PT(0x006D1508), HS_PT(0x006AEFAC), HS_PT(0x006AB8F4), HS_PT(0x00B45DD0), HS_PT(0x00A6686C)]
PLACE = [HS_PT(0x00A21A8C), HS_PT(0x006CEFAC), HS_PT(0x006E00C0)]
END = HS_PT(0x004EAE80)
NONATIVE = {HS_PT(0x006D1508), HS_PT(0x006CEFAC)}                      # the port's own way in stands before these: never native
DECL = ('extern "C" int hs_late_pending, hs_late_on; extern "C" void hs_late_guard(ppu_context*, unsigned); extern "C" void hs_late_place(ppu_context*, unsigned); '
        'extern "C" void hs_late_guard_n(ppu_context*, unsigned, unsigned long long, unsigned long long, unsigned long long); extern "C" void hs_late_place_n(ppu_context*, unsigned, unsigned long long);')
lifted, native, new = set(), set(), 0
INC = '#include "ext/hs_late_quick.h"'
for p in sorted(glob.glob(os.path.join(d, "*.cpp"))):
    s = o = open(p, newline="", encoding="utf-8", errors="surrogateescape").read()
    nl = "\r\n" if "\r\n" in s[:4096] else "\n"
    for a in GUARD + PLACE:
        m = "void func_%08X(ppu_context* ctx) {" % a in s and re.search(r"(?m)^void func_%08X\(ppu_context\* ctx\) \{[^\r\n]*\r?\n" % a, s)
        if m:
            lifted.add(a)
            line = ("    if (__builtin_expect(hs_late_pending, 0)) hs_late_guard(ctx, 0x%Xu);" if a in GUARD else "    if (hs_late_on > 0) hs_late_place(ctx, 0x%Xu);") % a
            if not s.startswith(line, m.end()): s = s[:m.end()] + line + nl + s[m.end():]; new += 1
        m = " pn_%08X(ppu_context* ctx, " % a in s and re.search(r"(?m)^PN_FN \w+ pn_%08X\(ppu_context\* ctx, ([^)]*)\) \{[^\r\n]*\r?\n" % a, s)
        if m:
            native.add(a); args = m[1]; assert "uint64_t G1" in args
            g = ["G%d" % i if "uint64_t G%d" % i in args else "0" for i in (3, 4)]
            if a in (HS_PT(0x006D17E0), HS_PT(0x006D26E8), HS_PT(0x00A6686C)): assert g[1] == "G4", hex(a)
            if a in GUARD: assert g[0] == "G3", hex(a)
            line = ("    if (__builtin_expect(hs_late_pending, 0)) hs_late_guard_n(ctx, 0x%Xu, G1, %s, %s);" % (a, *g) if a in GUARD else "    if (hs_late_on > 0) hs_late_place_n(ctx, 0x%Xu, G1);" % a)
            if a in GUARD and a != HS_PT(0x006D29E0):           # the short form first (ext/hs_late_quick.h); an older line goes
                old = re.match(r"    if \(__builtin_expect\(hs_late_pending, 0\)[^\r\n]*hs_late_guard_n\(ctx, 0x%Xu[^\r\n]*\r?\n" % a, s[m.end():])
                line = line.replace("if (__builtin_expect(hs_late_pending, 0))", "if (__builtin_expect(hs_late_pending, 0) && !hs_late_quick(0x%Xu, (uint32_t)%s, (uint32_t)%s))" % (a, *g))
                if old and old[0].rstrip("\r\n") != line: s = s[:m.end()] + s[m.end() + old.end():]
            if not s.startswith(line, m.end()): s = s[:m.end()] + line + nl + s[m.end():]; new += 1
    m = "void func_%08X(ppu_context* ctx) {" % END in s and re.search(r"(?m)^void func_%08X\(ppu_context\* ctx\) \{([^\r\n]*)\r?\n" % END, s)
    if m:
        lifted.add(END)
        if "func_%08X_late(" % END not in s:
            j = s.index(nl + "}" + nl, m.start()) + len(nl + "}" + nl); f = s[m.start():j]
            head = m[1]; f = f.replace("void func_%08X(ppu_context* ctx) {%s" % (END, head), "static void func_%08X_late(ppu_context* ctx) {" % END, 1)
            f += "void func_%08X(ppu_context* ctx) {%s%s    func_%08X_late(ctx); while (PPU_TRAMP(ctx)) { void (*f)(void*) = PPU_TRAMP(ctx); PPU_TRAMP(ctx) = 0; f((void*)ctx); }%s    if (hs_late_pending) hs_late_place(ctx, 0x%Xu);%s}%s" % (END, head, nl, END, nl, END, nl, nl)
            s = s[:m.start()] + f + s[j:]; new += 1
    m = " pn_%08X(ppu_context* ctx, " % END in s and re.search(r"(?m)^PN_FN (\w+) pn_%08X\(ppu_context\* ctx, ([^)]*)\) \{" % END, s)
    if m:
        native.add(END)
        if "pn_%08X_late(" % END not in s:
            j = s.index(nl + "}" + nl, m.start()) + len(nl + "}" + nl); f = s[m.start():j]; assert m[1] != "void"
            names = ", ".join(x.split()[-1] for x in m[2].split(","))
            f = f.replace("PN_FN %s pn_%08X(" % (m[1], END), "static __attribute__((sysv_abi)) %s pn_%08X_late(" % (m[1], END), 1)
            f += "PN_FN %s pn_%08X(ppu_context* ctx, %s) {%s    const %s r = pn_%08X_late(ctx, %s);%s    if (hs_late_pending) hs_late_place_n(ctx, 0x%Xu, G1);%s    return r;%s}%s" % (m[1], END, m[2], nl, m[1], END, names, nl, END, nl, nl, nl)
            s = s[:m.start()] + f + s[j:]; new += 1
    if "hs_late_quick(" in s and INC not in s: k = max(m.end() for m in re.finditer(r"(?m)^#include[^\r\n]*\r?\n", s)); s = s[:k] + INC + nl + s[k:]
    if s != o:
        if DECL not in s:
            i = min(x for x in (s.find("func_"), s.find("pn_")) if x >= 0) if "PN_FN" in s else s.index("func_")
            k = max([m.end() for m in re.finditer(r"(?m)^#include[^\r\n]*\r?\n", s)] or [0]); s = s[:k] + DECL + nl + s[k:]
        open(p, "w", newline="", encoding="utf-8", errors="surrogateescape").write(s)
want = set(GUARD + PLACE + [END])
print("late wait in a native set: %d points new, %d lifted, %d native functions" % (new, len(lifted), len(native)))
if want - lifted: sys.exit("lifted not found: " + " ".join("%08X" % a for a in sorted(want - lifted)))
if want - NONATIVE - native: print("no native version (then only the lifted one runs): " + " ".join("%08X" % a for a in sorted(want - NONATIVE - native)))
if native & NONATIVE: sys.exit("native although the port stands before it")
# read back what is in the files now: every function's own line, once in the lifted text and once in the native one
text = "\n".join(l for p in sorted(glob.glob(os.path.join(d, "*.cpp"))) for l in open(p, encoding="utf-8", errors="surrogateescape").read().split("\n") if "hs_late_" in l)      # thirty looks through all of it took minutes
old_n = sum(len(re.findall(r"(?m)^ +if \([^\n]*\bhs_late_(?:guard|place)\(ctx, 0x%Xu\);$" % a, text)) for a in want)
pn_n = sum(len(re.findall(r"(?m)^ +if \([^\n]*\bhs_late_(?:guard|place)_n\(ctx, 0x%Xu, G1[^\n]*\);$" % a, text)) for a in want)
need = int(sys.argv[sys.argv.index("--native") + 1]) if "--native" in sys.argv else len(native)
print("late wait, read back: %d of %d old, %d of %d native" % (old_n, len(want), pn_n, need))
if old_n != len(want) or pn_n != need or len(native) != need: sys.exit("points in the text: %d of %d old, %d of %d native" % (old_n, len(want), pn_n, need))
