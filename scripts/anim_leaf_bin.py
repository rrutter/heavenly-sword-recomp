#!/usr/bin/env python3
"""The soldier animation job's leaf kernels from the player's own game file, as the release builder makes them:

    anim_leaf_bin.py <EBOOT.elf> <lifted module folder>

Reads the module's image out of the game (the module found by the name of its folder, jobmod_<sum>_<place>), hands it to
anim_leaf_gen.py beside the lifted spu_recomp.c and writes hs_anim_leaf.c there. Output is game code, never committed."""
import os, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
for p in (os.path.join(HERE, "..", "ps3recomp", "tools"),):
    if os.path.isdir(p):
        sys.path.insert(0, p)
import hashlib
from lift_jobmods import find_engine_modules


def main():
    elf, d = sys.argv[1], os.path.abspath(sys.argv[2])
    name = os.path.basename(d)                                      # jobmod_<first 12 of the sum>_<low bits of the address>
    raw = [b for ea, b in find_engine_modules(open(elf, "rb").read()) if hashlib.sha1(b).hexdigest()[:12] == name.split("_")[1]]
    if not raw:
        sys.exit("anim_leaf_bin: %s is not in %s" % (name, elf))
    with tempfile.TemporaryDirectory() as t:
        b = os.path.join(t, "image.bin")
        open(b, "wb").write(raw[0])
        subprocess.run([sys.executable, "-I", "-X", "utf8", os.path.join(HERE, "anim_leaf_gen.py"), os.path.join(d, "spu_recomp.c"), b,
                        os.path.join(d, "hs_anim_leaf.c")], check=True)


main()
