"""pack_kit.py -- the PS5 kit's graphics library without its debug information, for the two packers.

The driver archive is built with line tables, and those name the folders of the PC it was built on. They never reach
the finished PS5 program (the link leaves debug information out), so the packed copy goes without them: smaller, and
nobody's folder names in it. PROVENANCE.txt keeps the hash of the archive as built and gets the packed one's.
"""
import hashlib, os, subprocess

LIB = os.path.join("radv", "lib", "libvulkan_radeon.ps5.a")


def sha256(p):
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def strip_debug(kit, llvm_bin):
    """kit: the PACKED copy of the kit (it is changed in place). llvm_bin: a folder with LLVM 20's llvm-objcopy."""
    lib = os.path.join(kit, LIB)
    tool = os.path.join(llvm_bin, "llvm-objcopy" + (".exe" if os.name == "nt" else ""))
    before, built = os.path.getsize(lib), sha256(lib)
    prov = os.path.join(kit, "radv", "PROVENANCE.txt")
    text = open(prov, encoding="utf-8").read()
    if built not in text:
        raise SystemExit("the driver archive is not the one PROVENANCE.txt names")
    subprocess.run([tool, "--strip-debug", "--enable-deterministic-archives", lib], check=True)
    data = open(lib, "rb").read()
    if b".debug_line" in data or b"/home/" in data:
        raise SystemExit("the driver archive still holds folder names: not packed")
    with open(prov, "a", encoding="utf-8", newline="\n") as f:
        f.write("packed without debug information (llvm-objcopy --strip-debug), sha256: %s\n" % sha256(lib))
    print("driver archive: %.0f MB -> %.0f MB without debug information" % (before / 2 ** 20, len(data) / 2 ** 20))
