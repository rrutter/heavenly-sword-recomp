"""What the player gave us: a game folder or a disc image (.iso), opened the same way.

A GameSource lists and reads the disc's files by their disc path ("PS3_GAME/USRDIR/EBOOT.BIN").
Folders are accepted at three levels: the disc root (PS3_DISC.SFB + PS3_GAME/), the PS3_GAME
folder itself, or a parent folder that holds exactly one disc root.

ISO images: an ISO 9660 reader with no outside library. A PS3 disc image is either
  * decrypted -- every file reads as itself (made by PS3 Disc Dumper's "decrypt" or similar), or
  * encrypted -- a raw rip (redump style): the file system and PS3_DISC.SFB read fine, but file data
    in the disc's encrypted regions is noise until it is decrypted with that disc's key.
`encryption()` tells the two apart by looking at bytes whose plain form is known (PARAM.SFO starts
with "\\0PSF", EBOOT.BIN with "SCE\\0") together with the region table in sector 0.
"""
import os, struct

SECTOR = 2048
HS_TITLE_IDS = ("BCUS98132", "BCES00078", "BCJS30016", "BCAS20016", "BCKS10010")


class SourceError(Exception):
    pass


def sfb_title_id(data):
    """TITLE_ID out of PS3_DISC.SFB (".SFB" table of 32-byte entries at 0x20), e.g. 'BCUS-98132'."""
    if data[:4] != b".SFB":
        return None
    for off in range(0x20, 0x200, 0x20):
        name = data[off:off + 16].split(b"\0", 1)[0]
        if not name:
            break
        voff, vlen = struct.unpack_from(">II", data, off + 16)
        if name == b"TITLE_ID":
            return data[voff:voff + vlen].split(b"\0", 1)[0].decode("ascii", "replace")
    return None


class FolderSource:
    kind = "folder"

    def __init__(self, root):
        self.root = root

    def exists(self, rel):
        return os.path.isfile(os.path.join(self.root, rel))

    def size(self, rel):
        return os.path.getsize(os.path.join(self.root, rel))

    def read(self, rel, n=None, offset=0):
        with open(os.path.join(self.root, rel), "rb") as f:
            f.seek(offset)
            return f.read() if n is None else f.read(n)

    def open(self, rel):
        return open(os.path.join(self.root, rel), "rb")

    def files(self):
        out = []
        for d, dn, fn in os.walk(self.root):
            dn.sort()
            for f in sorted(fn):
                p = os.path.relpath(os.path.join(d, f), self.root).replace(os.sep, "/")
                if p == "PS3_DISC.SFB" or p.startswith("PS3_GAME/"):
                    out.append(p)
        return out

    def encryption(self):
        return "none"      # files in a folder are what they are; a bad EBOOT shows up in its hash

    def describe(self):
        return "game folder %s" % self.root


class IsoSource:
    kind = "iso"

    def __init__(self, path):
        self.path = path
        self.f = open(path, "rb")
        self.entries = {}          # disc path -> list of (lba, length) extents
        pvd = self._sectors(16, 1)
        if pvd[1:6] != b"CD001" or pvd[0] != 1:
            raise SourceError("not an ISO 9660 disc image")
        self.joliet = False
        for v in range(17, 32):           # Joliet volume: the real names (the primary volume's are
            sd = self._sectors(v, 1)      # upper-cased, '#' -> '_', cut at 31 characters)
            if not sd or sd[0] == 255 or sd[1:6] != b"CD001":
                break
            if sd[0] == 2 and sd[88:90] == b"%/" and sd[90:91] in (b"@", b"C", b"E"):
                pvd, self.joliet = sd, True
                break
        self._walk(pvd[156:156 + 34], "")

    def _sectors(self, lba, n):
        self.f.seek(lba * SECTOR)
        return self.f.read(n * SECTOR)

    def _walk(self, rec, prefix, depth=0):
        lba, length = struct.unpack_from("<I", rec, 2)[0], struct.unpack_from("<I", rec, 10)[0]
        data = self._sectors(lba, (length + SECTOR - 1) // SECTOR)[:length]
        pos = 0
        while pos < len(data):
            rl = data[pos]
            if rl == 0:                           # records never cross a sector: skip to the next one
                pos = (pos // SECTOR + 1) * SECTOR
                continue
            r = data[pos:pos + rl]
            pos += rl
            nl = r[32]
            name = r[33:33 + nl]
            if name in (b"\0", b"\1"):
                continue
            name = (name.decode("utf-16-be", "replace") if self.joliet else
                    name.decode("ascii", "replace")).split(";", 1)[0]
            flags = r[25]
            full = prefix + name
            if flags & 2:
                if depth < 32:
                    self._walk(r, full + "/", depth + 1)
            else:
                ext = (struct.unpack_from("<I", r, 2)[0], struct.unpack_from("<I", r, 10)[0])
                self.entries.setdefault(full, []).append(ext)   # multi-extent files: records in order

    def exists(self, rel):
        return rel in self.entries

    def size(self, rel):
        return sum(n for _, n in self.entries[rel])

    def first_lba(self, rel):
        return self.entries[rel][0][0]

    def read(self, rel, n=None, offset=0):
        if rel not in self.entries:
            raise SourceError("no %s in the image" % rel)
        out, want = bytearray(), (self.size(rel) - offset) if n is None else n
        for lba, ln in self.entries[rel]:
            if offset >= ln:
                offset -= ln
                continue
            take = min(ln - offset, want - len(out))
            self.f.seek(lba * SECTOR + offset)
            out += self.f.read(take)
            offset = 0
            if len(out) >= want:
                break
        return bytes(out)

    def open(self, rel):
        return _IsoFile(self, rel)

    def files(self):
        return sorted(p for p in self.entries if p == "PS3_DISC.SFB" or p.startswith("PS3_GAME/"))

    def regions(self):
        """The disc's region table (sector 0): [(first, last, encrypted)], or [] if there is none."""
        s0 = self._sectors(0, 1)
        n = struct.unpack_from(">I", s0, 0)[0]
        if not 0 < n < 64:
            return []
        bounds = struct.unpack_from(">%dI" % (2 * n), s0, 8)
        out, enc = [], False
        for i in range(2 * n - 1):                # boundaries in sectors; plain, encrypted, plain, ...
            out.append((bounds[i] + 1, bounds[i + 1] - 1, True) if enc else (bounds[i], bounds[i + 1], False))
            enc = not enc
        return out

    def encryption(self):
        """'none' (decrypted image), 'encrypted' (needs the disc key), or 'damaged'."""
        probes = [("PS3_GAME/PARAM.SFO", b"\0PSF"), ("PS3_GAME/USRDIR/EBOOT.BIN", b"SCE\0")]
        plain = [self.exists(p) and self.read(p, 4) == magic for p, magic in probes]
        if all(plain):
            return "none"
        regions = self.regions()

        def in_encrypted(lba):
            return any(a <= lba <= b and e for a, b, e in regions)
        if any(self.exists(p) and in_encrypted(self.first_lba(p)) for p, _ in probes):
            return "encrypted"
        return "damaged"

    def describe(self):
        return "disc image %s" % self.path


class _IsoFile:
    """A minimal read-only file object over one file of an IsoSource (for hashing and copying)."""

    def __init__(self, src, rel):
        self.src, self.rel, self.pos, self.n = src, rel, 0, src.size(rel)

    def read(self, n=-1):
        if n is None or n < 0:
            n = self.n - self.pos
        n = min(n, self.n - self.pos)
        if n <= 0:
            return b""
        b = self.src.read(self.rel, n, self.pos)
        self.pos += len(b)
        return b

    def __enter__(self):
        return self

    def __exit__(self, *a):
        return False


def find_disc_root(path):
    """A folder the player picked -> the disc root inside it, or None."""
    path = os.path.abspath(path)
    if os.path.isfile(os.path.join(path, "PS3_GAME", "PARAM.SFO")):
        return path
    if os.path.basename(path).upper() == "PS3_GAME" and os.path.isfile(os.path.join(path, "PARAM.SFO")):
        return os.path.dirname(path)
    hits = []
    try:
        for d in sorted(os.listdir(path)):
            if os.path.isfile(os.path.join(path, d, "PS3_GAME", "PARAM.SFO")):
                hits.append(os.path.join(path, d))
    except OSError:
        pass
    if len(hits) > 1:      # several games side by side: the Heavenly Sword one(s)
        hs = []
        for h in hits:
            try:
                with open(os.path.join(h, "PS3_DISC.SFB"), "rb") as f:
                    if (sfb_title_id(f.read()) or "").replace("-", "") in HS_TITLE_IDS:
                        hs.append(h)
            except OSError:
                pass
        hits = hs
    return hits[0] if len(hits) == 1 else None


def open_source(path):
    """Open what the player picked. Raises SourceError with a plain message when it is neither."""
    if os.path.isdir(path):
        root = find_disc_root(path)
        if not root:
            raise SourceError("no PS3_GAME folder with a PARAM.SFO in it")
        return FolderSource(root)
    if os.path.isfile(path):
        with open(path, "rb") as f:
            head = f.read(4)
            f.seek(16 * SECTOR + 1)
            cd = f.read(5)
        if cd == b"CD001":
            return IsoSource(path)
        if head == b"SCE\0":
            raise SourceError("this is an EBOOT.BIN on its own; pick the whole game folder or the .iso")
        if head[:2] == b"PK" or head[:4] in (b"7z\xbc\xaf", b"Rar!"):
            raise SourceError("this is an archive; unpack it first and pick the folder inside")
    raise SourceError("not a game folder or a disc image")
