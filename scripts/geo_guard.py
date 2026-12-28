#!/usr/bin/env python3
"""Calls to port/ext/hs_geo_guard.cpp in the game's free queue (func_0072BF98) and in its immediate path
(func_0072C07C). Called by guard_points.py, which has checked the functions, after hook_lifted.py ... --override 0x00B3A2D0 0x00B3C388.
Idempotent. --look: only sees whether every line is there, changes nothing."""
import os, re, sys
def HS_PT(a): return a      # version_port.py: another edition's address, or an odd number where it has none
MARK = " /*hs_geo_guard*/"
DECL = 'extern "C" uint32_t hs_geo_gate(uint32_t ref, uint32_t stamp, uint32_t obj); extern "C" void hs_geo_immediate(uint32_t obj, uint32_t counter); extern "C" void hs_main_pass(void);' + MARK
SITES = [
    (HS_PT(0x0072BF98), "        ctx->gpr[0] = vm_read32(ctx->gpr[11] + 0x8);", 1,
     "        ctx->gpr[0] = hs_geo_gate((uint32_t)ctx->gpr[0], (uint32_t)ctx->gpr[9], (uint32_t)ctx->gpr[10]);" + MARK),
    # @TOC@(r2) + 0x98: the frame counter, as the queued path of the same function reads it a few lines on: its place in the table is taken
    # from there, because it differs between editions (US and Europe -0x57D0, Asia and Japan -0x54CC)
    (HS_PT(0x0072C07C), "        ctx->gpr[2] = vm_read32(ctx->gpr[11] + 0x4);", 0,
     "        hs_geo_immediate((uint32_t)ctx->gpr[3], vm_read32(vm_read32((uint32_t)vm_read64(ctx->gpr[1] + 0x28) + @TOC@) + 0x98));" + MARK),
    # one pass of the main loop: counted, nothing else (HS_FRAME_COUNTS); an edition without this place goes without the count
    (HS_PT(0x004F0AD4), "        PPU_G(31) = ctx->gpr[3] | ctx->gpr[3];", 1, "        hs_main_pass();" + MARK),
]
COUNTER = re.compile(r"ctx->gpr\[11\] = vm_read32\(ctx->gpr\[2\] \+ (-?0x[0-9A-F]+)\);\r?\n +ctx->gpr\[10\] = vm_read32\(ctx->gpr\[1\] \+ 0xC8\);\r?\n +ctx->gpr\[9\] = vm_read32\(ctx->gpr\[11\] \+ 0x98\);")
def main():
    d = sys.argv[1]; look = "--look" in sys.argv; done = set(); COUNT_ONLY = SITES[2][0]
    for name in sorted(os.listdir(d)):
        if not (name.startswith("ppu_recomp_") and name.endswith(".cpp")): continue
        path = os.path.join(d, name)
        s = open(path, newline="", encoding="utf-8").read()
        nl = "\r\n" if "\r\n" in s[:4096] else "\n"; new = s
        for place, line, after, add in SITES:
            fn = "%08X" % place
            at = new.find("void func_%s(ppu_context* ctx) {" % fn) if not place & 3 else -1
            if at < 0: continue
            end = new.find("%svoid func_" % nl, at + 10)
            body = new[at:end]
            if MARK in body: done.add(place); continue
            if body.count(line + nl) != 1: sys.exit("%s: %d matches for its line" % (fn, body.count(line + nl)))
            if "@TOC@" in add:
                toc = COUNTER.findall(body)
                if len(toc) != 1: sys.exit("%s: the frame counter's place in the table is read %d times, not once" % (fn, len(toc)))
                add = add.replace("@TOC@", toc[0]); print("geo_guard: the frame counter is at table offset %s in this edition" % toc[0])
            body = body.replace(line + nl, (line + nl + add + nl) if after else (add + nl + line + nl))
            new = new[:at] + DECL + nl + body + new[end:]
            done.add(place)
        if new != s and not look: open(path, "w", newline="", encoding="utf-8").write(new); print("geo_guard:", name)
    miss = [p for p, *_ in SITES if p not in done]
    if COUNT_ONLY in miss: print("geo_guard: no pass counter in this edition (HS_FRAME_COUNTS only)")
    if set(miss) - {COUNT_ONLY}: sys.exit("geo_guard: not found: " + " ".join("%08X" % p for p in miss))
main()
