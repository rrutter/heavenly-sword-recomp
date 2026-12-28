#!/usr/bin/env python3
"""Points in the lifted PPU code for port/ext/hs_anim_late.cpp (HS_ANIM_LATE).

    anim_late_points.py <recompiled dir> [--trace]

At the entry of the functions that may touch a soldier's bones: one test of hs_late_pending (0 unless main's wait for the
soldiers is put off). At the entry of the cloth start, the walk and the soldiers' update, and at the end of the update half:
one test of hs_late_on. Called by guard_points.py, which has checked the functions, on the finished lift. Idempotent. --look: only sees
whether they are all there. Game code is not changed otherwise.
--trace (test builds only): the frame clock and the frame's end call port/ext/hs_late_trace.cpp.
"""
import glob, os, re, sys
def HS_PT(a): return a      # version_port.py: another edition's address, or an odd number where it has none (guard_points.py refuses then)
d = sys.argv[1]; look = "--look" in sys.argv
GUARD = [HS_PT(0x006D21E0), HS_PT(0x006D17E0), HS_PT(0x006D26E8), HS_PT(0x006D2828), HS_PT(0x006D29E0), HS_PT(0x006D1CAC), HS_PT(0x006D1508), HS_PT(0x006AEFAC), HS_PT(0x006AB8F4), HS_PT(0x00B45DD0), HS_PT(0x00A6686C)]
PLACE = [HS_PT(0x00A21A8C), HS_PT(0x006CEFAC), HS_PT(0x006E00C0)]
END = HS_PT(0x004EAE80)
DECL = ('extern "C" int hs_late_pending, hs_late_on; extern "C" void hs_late_guard(ppu_context*, unsigned); extern "C" void hs_late_place(ppu_context*, unsigned);')
found, new = set(), 0
trace = 0
for p in sorted(glob.glob(os.path.join(d, "ppu_recomp_*.cpp"))):
    s = open(p, newline="", encoding="utf-8", errors="surrogateescape").read(); o = s
    nl = "\r\n" if "\r\n" in s[:4096] else "\n"
    for a in GUARD + PLACE:
        sig = "%svoid func_%08X(ppu_context* ctx) {%s" % (nl, a, nl)
        if sig not in s: continue
        found.add(a)
        line = ("    if (__builtin_expect(hs_late_pending, 0)) hs_late_guard(ctx, 0x%Xu);" if a in GUARD else "    if (hs_late_on > 0) hs_late_place(ctx, 0x%Xu);") % a
        if line in s: continue
        assert s.count(sig) == 1
        s = s.replace(sig, sig + line + nl); new += 1
    sig = "%svoid func_%08X(ppu_context* ctx) {%s" % (nl, END, nl)               # the end of the update half: a wrapper
    if sig in s:
        found.add(END); fe = "func_%08X" % END
        if fe + "_late(" not in s:
            i = s.index(sig); j = s.index(nl + "}" + nl, i) + len(nl + "}" + nl)
            f = s[i:j].replace("void " + fe + "(", "static void " + fe + "_late(", 1)
            f += "void @F@(ppu_context* ctx) {%s    @F@_late(ctx); while (PPU_TRAMP(ctx)) { void (*f)(void*) = PPU_TRAMP(ctx); PPU_TRAMP(ctx) = 0; f((void*)ctx); }%s    if (hs_late_pending) hs_late_place(ctx, 0x@E@u);%s}%s" % (nl, nl, nl, nl); f = f.replace("@F@", fe).replace("@E@", "%X" % END)
            s = s[:i] + f + s[j:]; new += 1
    sig = "%svoid func_006DEE30(ppu_context* ctx) {%s" % (nl, nl)               # tests: main may wait here for the army's jobs it has just pushed (HS_HALVES_ARMYSYNC)
    if "--trace" in sys.argv and sig in s and "func_006DEE30_late(" not in s:
        i = s.index(sig); j = s.index(nl + "}" + nl, i) + len(nl + "}" + nl)
        f = s[i:j].replace("void func_006DEE30(", "static void func_006DEE30_late(", 1)
        f += 'extern "C" void hs_late_trace_army(void);%svoid func_006DEE30(ppu_context* ctx) {%s    func_006DEE30_late(ctx); while (PPU_TRAMP(ctx)) { void (*f)(void*) = PPU_TRAMP(ctx); PPU_TRAMP(ctx) = 0; f((void*)ctx); }%s    hs_late_trace_army();%s}%s' % (nl, nl, nl, nl, nl)
        s = s[:i] + f + s[j:]; trace += 1
    if "--trace" in sys.argv and "hs_late_trace_tb" not in s:
        i = s.find("%svoid func_00A401D8(ppu_context* ctx) {" % nl)
        if i >= 0:
            j = s.index(nl + "}", i); f = s[i:j]; assert f.count("ppu_timebase_now()") == 1
            s = s[:i] + f.replace("ppu_timebase_now()", "hs_late_trace_tb((unsigned)ctx->gpr[3])") + s[j:]; trace += 1
        k = "PPU_NV_BEFORE ctx->lr = 0x%08X;" % HS_PT(0x004F0C74)
        if k in s: assert s.count(k) == 1; s = s.replace(k, "hs_late_trace_frame(); " + k); trace += 1
    if s != o and not look:
        i = s.index("func_"); i = s.rfind(nl, 0, i) + len(nl)
        decl = DECL if DECL not in s else ""
        if "hs_late_trace" in s and "hs_late_trace_frame(void);" not in s: decl += ' extern "C" void hs_late_trace_frame(void); extern "C" unsigned long long hs_late_trace_tb(unsigned);'
        if decl: s = s[:i] + decl + nl + s[i:]
        open(p, "w", newline="", encoding="utf-8", errors="surrogateescape").write(s)
miss = set(GUARD + PLACE + [END]) - found
print("late wait: %d points new, %d functions, trace points %d" % (new, len(found), trace))
if miss: sys.exit("not found: " + " ".join("%08X" % a for a in sorted(miss)))
