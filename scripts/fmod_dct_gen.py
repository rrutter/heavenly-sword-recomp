#!/usr/bin/env python3
"""fmod_dct_gen.py -- the two generated parts of the native sound mixer, made from the player's own game.

    python -I scripts/fmod_dct_gen.py <EBOOT.elf> <out dir>

The game's sound mixer (an SPU program inside the EBOOT) decodes MPEG audio with two long straight-line
functions, dct64 (0xEBD8) and dct36 (0x13250). port/native's hs_fmod_native_dct.c / hs_fmod_native_dct36.c run
them natively when hs_fmod_dct64.inc / hs_fmod_dct36.inc exist. Those two files are a translation of the game's
code, so they are never in the repository: this script finds the mixer in the EBOOT (by SHA-256), disassembles
the two functions and runs the generators (spu_straightline_c.py, spu_straightline2_c.py) on them.
Without the files the two functions run as lifted: the same sound, a little slower.
"""
import hashlib, os, struct, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.join(os.path.dirname(HERE), "ps3recomp", "tools")
MIXER = "33884ea31695f233a65c771351dfc891c8b40a941050b04266def531eabaa7fe"
JOBS = [("hs_fmod_dct64.inc", 0xEBD8, 0xF750, "spu_straightline_c.py", "dct64_native",
         ["r3=o0", "r4=o1", "r5=in", "r1=sp"]),
        ("hs_fmod_dct36.inc", 0x13250, 0x1406C, "spu_straightline2_c.py", "dct36_native",
         ["r3=in", "r4=o1", "r5=o2", "r6=win", "r7=ts", "r1=sp"])]


def mixer_local_store(eboot):
    """The mixer's program as it sits in local store, or None if this EBOOT does not hold it."""
    sys.path.insert(0, TOOLS)
    from extract_spu_images import find_spu_images
    for im in find_spu_images(eboot):
        off, size = im[0], im[1]
        elf = eboot[off:off + size]
        if hashlib.sha256(elf).hexdigest() != MIXER:
            continue
        ls = bytearray(0x40000)
        phoff, phentsize, phnum = struct.unpack_from(">I", elf, 28)[0], *struct.unpack_from(">HH", elf, 42)
        for i in range(phnum):
            p_type, p_off, va, _, filesz = struct.unpack_from(">5I", elf, phoff + i * phentsize)
            if p_type == 1:
                ls[va:va + filesz] = elf[p_off:p_off + filesz]
        return bytes(ls)
    return None


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    with open(sys.argv[1], "rb") as f:
        ls = mixer_local_store(f.read())
    if ls is None:
        sys.exit("the sound mixer was not found in " + sys.argv[1])
    from spu_disasm import spu_decode
    os.makedirs(sys.argv[2], exist_ok=True)
    for name, lo, hi, gen, fn, regs in JOBS:
        lines = []
        for a in range(lo, hi, 4):
            d = spu_decode(struct.unpack_from(">I", ls, a)[0], a)
            lines.append("%05X %s %s" % (a, d.mnemonic, d.operands))
        with tempfile.TemporaryDirectory() as t:
            with open(os.path.join(t, "%X.s" % lo), "w", encoding="utf-8") as f:
                f.write("\n".join(lines) + "\n")
            r = subprocess.run([sys.executable, "-I", "-X", "utf8", os.path.join(HERE, gen), "%X.s" % lo, "%X" % lo, "%X" % hi, fn] + regs,
                               cwd=t, capture_output=True, text=True, encoding="utf-8")
        if r.returncode or "static void " + fn not in r.stdout or "#error" in r.stdout:
            sys.exit("%s failed (%d): %s" % (gen, r.returncode, (r.stderr or r.stdout)[-500:]))
        with open(os.path.join(sys.argv[2], name), "w", newline="\n", encoding="utf-8") as f:
            f.write(r.stdout)
        print("%s: %s from 0x%X-0x%X, %d lines" % (name, fn, lo, hi, r.stdout.count("\n")))


if __name__ == "__main__":
    main()
