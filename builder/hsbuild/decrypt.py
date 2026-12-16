"""Decrypt step: EBOOT.BIN -> EBOOT.elf, through the removable decryption module (decryption/hs_decrypt).

When the module is not there (it can be deleted at any time without breaking the rest), the player
gives us an EBOOT.elf they decrypted themselves (RPCS3: File > All Tools > Decrypt PS3 Binaries), and
we check its hash like any other.
"""
import hashlib, os, sys

from .pipeline import REPO
from .source import SECTOR, IsoSource

MODULE_DIRS = [os.path.join(REPO, "decryption")]


def module():
    for d in MODULE_DIRS:
        if os.path.isdir(os.path.join(d, "hs_decrypt")) and d not in sys.path:
            sys.path.insert(0, d)
    try:
        import hs_decrypt
        return hs_decrypt
    except ImportError:
        return None


NO_MODULE = ("This version can't unlock your game by itself. Do it once with RPCS3 (2 minutes): "
             "File > All Tools > Decrypt PS3 Binaries, pick PS3_GAME/USRDIR/EBOOT.BIN, then give us the EBOOT.elf it makes.")


class EncryptedIsoSource(IsoSource):
    """An encrypted disc image read through the disc key: file data in encrypted regions is decrypted
    sector by sector as it is read. Needs the decryption module."""
    kind = "iso-encrypted"

    def __init__(self, path, key, mod):
        super().__init__(path)
        self.key, self.mod = key, mod
        self._regions = [(a, b) for a, b, e in self.regions() if e]

    def _enc(self, lba):
        return any(a <= lba <= b for a, b in self._regions)

    def read(self, rel, n=None, offset=0):
        if rel not in self.entries:
            raise KeyError(rel)
        want = (self.size(rel) - offset) if n is None else n
        out = bytearray()
        for lba, ln in self.entries[rel]:
            if offset >= ln:
                offset -= ln
                continue
            first = lba + offset // SECTOR
            last = lba + (min(ln, offset + want - len(out)) - 1) // SECTOR
            self.f.seek(first * SECTOR)
            raw = self.f.read((last - first + 1) * SECTOR)
            dec = bytearray()
            for i in range(0, len(raw), SECTOR):
                s = raw[i:i + SECTOR]
                dec += self.mod.decrypt_iso_sectors(s, first + i // SECTOR, self.key) if self._enc(first + i // SECTOR) else s
            skip = offset % SECTOR
            out += dec[skip:skip + min(ln - offset, want - len(out))]
            offset = 0
            if len(out) >= want:
                break
        return bytes(out)

    def encryption(self):
        return "decrypting"


def open_encrypted_iso(path):
    mod = module()
    if not mod:
        raise RuntimeError("This disc image is encrypted and this version can't unlock it. "
                           "Decrypt the image with PS3 Disc Dumper, or use a decrypted copy.")
    key = mod.load_disc_key(path)
    if not key:
        raise RuntimeError("We couldn't find the key for this disc. Put the disc's .dkey file next to the .iso.")
    src = EncryptedIsoSource(path, key, mod)
    if src.read("PS3_GAME/PARAM.SFO", 4) != b"\0PSF":
        raise RuntimeError("The disc key doesn't fit this image. Check that the .dkey belongs to this disc.")
    return src


def make_elf(src, out_path, want_sha, player_elf=None):
    """Write the decrypted EBOOT to out_path and check it against want_sha. Returns the sha256."""
    if player_elf:
        data = open(player_elf, "rb").read()
    else:
        mod = module()
        if not mod:
            raise RuntimeError(NO_MODULE)
        data = mod.decrypt_self(src.read("PS3_GAME/USRDIR/EBOOT.BIN"))
    got = hashlib.sha256(data).hexdigest()
    if want_sha and got != want_sha:
        raise RuntimeError("The unlocked EBOOT doesn't match the official one (%s...). Copy it from the disc again." % got[:8])
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    with open(out_path + ".part", "wb") as f:
        f.write(data)
    os.replace(out_path + ".part", out_path)
    return got
