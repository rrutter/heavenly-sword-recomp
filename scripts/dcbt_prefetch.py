#!/usr/bin/env python3
"""The guest's dcbt prefetch hints as real prefetches, in an existing lift.

    dcbt_prefetch.py <recompiled dir> <EBOOT.elf> <EBOOT.functions.json> [--check]

Older lifts drop every dcbt as `/* dcbt: cache hint, no-op */;`, without its
operands. This pass reads the operands back from the executable and rewrites
each such line into

    PPU_DCBT(<ea>);        ea = (RA|0) + RB

which runtime/ppu/ppu_vmx.h turns into a prefetch of the 128-byte guest cache
block (two host lines), or into nothing with PPU_DCBT_NOP / PPU_VMX_LEGACY.
A prefetch is a hint: the program cannot observe it. The current lifter
(tools/ppu_lifter.py) writes PPU_DCBT itself; this is for a lift made before
2026-12-08 and does nothing on one already converted.

How a line finds its instruction: lifted statements stand in address order
inside a function, so the k-th dropped dcbt of a function is the k-th dcbt
instruction in [start, end) of that function in the executable. The pass
insists that the two counts agree per function and that every dcbt's address
lies between the addresses of the `loc_XXXXXXXX:` labels around its line;
otherwise it stops and changes nothing.

Registers r14-r31 are written PPU_G(n) (scripts/nv_locals.py's form) when the
function holds them in locals, else ctx->gpr[n], as every other statement.
"""
import glob
import json
import os
import re
import struct
import sys

OLD = "/* dcbt: cache hint, no-op */;"
FUNC = re.compile(r"^void func_([0-9A-F]{8})\(ppu_context\* ctx\) \{")
LABEL = re.compile(r"^loc_([0-9A-F]{8}):")


def load_elf(path):
    b = open(path, "rb").read()
    if b[:4] != b"\x7fELF" or b[4] != 2 or b[5] != 2:
        sys.exit("%s: not a big-endian ELF64" % path)
    phoff, = struct.unpack_from(">Q", b, 0x20)
    phentsize, phnum = struct.unpack_from(">HH", b, 0x36)
    segs = []
    for i in range(phnum):
        p_type, _flags, p_offset, p_vaddr, _paddr, p_filesz, _memsz, _align = struct.unpack_from(">IIQQQQQQ", b, phoff + i * phentsize)
        if p_type == 1 and p_filesz:
            segs.append((p_vaddr, p_vaddr + p_filesz, p_offset))

    def word(addr):
        for lo, hi, off in segs:
            if lo <= addr and addr + 4 <= hi:
                return struct.unpack_from(">I", b, off + addr - lo)[0]
        return None
    return word


def dcbts(word, start, end):
    """(address, ra, rb) of every dcbt in [start, end)"""
    out = []
    for a in range(start, end, 4):
        w = word(a)
        if w is not None and (w >> 26) == 31 and ((w >> 1) & 0x3FF) == 278:
            out.append((a, (w >> 16) & 31, (w >> 11) & 31))
    return out


def main():
    args = [a for a in sys.argv[1:] if a != "--check"]
    check = "--check" in sys.argv[1:]
    if len(args) != 3:
        sys.exit(__doc__)
    word = load_elf(args[1])
    ends = {int(f["start"], 16): int(f["end"], 16) for f in json.load(open(args[2], encoding="utf-8"))}
    files = sorted(glob.glob(os.path.join(args[0], "ppu_recomp_*.cpp")))
    plan, done, total = [], 0, 0
    for p in files:
        with open(p, "r", encoding="latin-1", newline="") as f:
            lines = f.readlines()
        done += sum(1 for ln in lines if "PPU_DCBT(" in ln)
        if not any(OLD in ln for ln in lines):
            continue
        edits = {}
        func, head, label, sites, nv = None, 0, None, [], set()

        def close():
            if not sites:
                return
            if func not in ends:
                sys.exit("%s: func_%08X is not in the function list" % (p, func))
            ins = dcbts(word, func, ends[func])
            if len(ins) != len(sites):
                sys.exit("%s: func_%08X has %d dropped dcbt lines but %d dcbt instructions" % (p, func, len(sites), len(ins)))
            for (idx, before, after), (addr, ra, rb) in zip(sites, ins):
                if (before is not None and addr < before) or (after is not None and addr >= after):
                    sys.exit("%s line %d: dcbt at 0x%X is not between its labels" % (p, idx + 1, addr))

                def reg(n):
                    if n >= 14:
                        if n not in nv:
                            # the function does not hold r<n> in a local: the context copy is the register
                            return "ctx->gpr[%d]" % n
                        return "PPU_G(%d)" % n
                    return "ctx->gpr[%d]" % n
                ea = reg(rb) if ra == 0 else "%s + %s" % (reg(ra), reg(rb))
                ln = lines[idx]
                edits[idx] = ln.replace(OLD, "PPU_DCBT(%s);" % ea)

        for i, ln in enumerate(lines):
            m = FUNC.match(ln)
            if m:
                close()
                func, label, sites, nv = int(m.group(1), 16), None, [], set()
                head = i
                continue
            if func is None:
                continue
            if i - head < 4 and "PPU_NV_LD(" in ln:
                nv.update(int(x) for x in re.findall(r"PPU_NV_LD\((\d+)\)", ln))
            m = LABEL.match(ln)
            if m:
                a = int(m.group(1), 16)
                for s in sites:
                    if s[2] is None:
                        s[2] = a
                label = a
                continue
            if OLD in ln:
                if ln.strip() != OLD:
                    sys.exit("%s line %d: the dropped dcbt is not alone on its line" % (p, i + 1))
                sites.append([i, label, None])
        close()
        total += len(edits)
        plan.append((p, lines, edits))
    if not check:
        for p, lines, edits in plan:
            for i, ln in edits.items():
                lines[i] = ln
            tmp = p + ".dcbttmp"
            with open(tmp, "w", encoding="latin-1", newline="") as f:
                f.writelines(lines)
            os.replace(tmp, p)
    print("%s: %d dropped dcbt line(s) %s in %d file(s); PPU_DCBT already there: %d"
          % ("checked" if check else "converted", total, "matched to their instructions" if check else "rewritten", len(plan), done))
    for p, lines, edits in plan[:1]:
        for i in sorted(edits)[:3]:
            print("  e.g. %s:%d: %s" % (os.path.basename(p), i + 1, edits[i].strip()))


if __name__ == "__main__":
    main()
