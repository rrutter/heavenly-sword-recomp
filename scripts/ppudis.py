"""Disassemble the game's PPU code by guest address: ppudis.py <start-hex> <end-hex>"""
import struct, sys
from capstone import Cs, CS_ARCH_PPC, CS_MODE_64, CS_MODE_BIG_ENDIAN
import os
b = open(os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'game', 'EBOOT.elf'), 'rb').read()
phoff, = struct.unpack('>Q', b[0x20:0x28]); n, = struct.unpack('>H', b[0x38:0x3a])
segs = []
for i in range(n):
    t, f, off, va, pa, fs, ms, al = struct.unpack('>IIQQQQQQ', b[phoff+i*56:phoff+(i+1)*56])
    if t == 1: segs.append((va, off, fs))
def read(ea, size):
    for va, off, fs in segs:
        if va <= ea < va + fs: return b[off + ea - va: off + ea - va + size]
    raise ValueError(hex(ea))
s, e = int(sys.argv[1], 16), int(sys.argv[2], 16)
md = Cs(CS_ARCH_PPC, CS_MODE_64 | CS_MODE_BIG_ENDIAN)
for ins in md.disasm(read(s, e - s), s):
    print(f"{ins.address:08X}  {ins.mnemonic:8} {ins.op_str}")
