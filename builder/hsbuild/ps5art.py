"""ps5art.py -- the PS5 title's icon and background, made from the player's own disc (PS3_GAME/PIC1.PNG).

The title template carries its own pictures, and the game's art is never in this repository, so the builder makes
icon0.png (512 x 512) and pic0.dds / pic1.dds (3840 x 2160, BC7) itself. Python's standard library only.
"""
import os, struct, zlib

# the part of PIC1.PNG (1920 x 1080) the square icon shows: Nariko with the whole logo beside her
ICON_CROP = (640, 0, 1080)                     # left, top, side
W4 = (0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64)


def read_png(path):
    """(width, height, [row of RGB bytes]) of an 8-bit RGB or RGBA picture (alpha over black)."""
    with open(path, "rb") as f:
        b = f.read()
    if b[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG")
    pos, idat, hdr = 8, b"", None
    while pos < len(b):
        n, tag = struct.unpack(">I4s", b[pos:pos + 8])
        if tag == b"IHDR":
            hdr = struct.unpack(">IIBBBBB", b[pos + 8:pos + 21])
        elif tag == b"IDAT":
            idat += b[pos + 8:pos + 8 + n]
        pos += 12 + n
    w, h, depth, ctype, _, _, lace = hdr
    if depth != 8 or ctype not in (2, 6) or lace:
        raise ValueError("an 8-bit RGB picture is expected")
    bpp = 3 if ctype == 2 else 4
    raw, st, prev, rows = zlib.decompress(idat), w * bpp, bytearray(w * bpp), []
    for y in range(h):
        t = raw[y * (st + 1)]
        r = bytearray(raw[y * (st + 1) + 1:(y + 1) * (st + 1)])
        if t == 1:
            for i in range(bpp, st):
                r[i] = (r[i] + r[i - bpp]) & 255
        elif t == 2:
            r = bytearray([(a + c) & 255 for a, c in zip(r, prev)])
        elif t == 3:
            for i in range(st):
                r[i] = (r[i] + (((r[i - bpp] if i >= bpp else 0) + prev[i]) >> 1)) & 255
        elif t == 4:
            for i in range(st):
                a = r[i - bpp] if i >= bpp else 0
                c = prev[i - bpp] if i >= bpp else 0
                u = prev[i]
                pa, pb, pc = abs(u - c), abs(a - c), abs(a + u - 2 * c)
                r[i] = (r[i] + (a if pa <= pb and pa <= pc else u if pb <= pc else c)) & 255
        prev = r
        if bpp == 4:
            o = bytearray(w * 3)
            for c in range(3):
                o[c::3] = bytes([(v * a + 127) // 255 for v, a in zip(r[c::4], r[3::4])])
            rows.append(bytes(o))
        else:
            rows.append(bytes(r))
    return w, h, rows


def write_png(path, w, h, rows):
    def chunk(tag, d):
        return struct.pack(">I", len(d)) + tag + d + struct.pack(">I", zlib.crc32(tag + d))
    raw = b"".join(b"\0" + bytes(r) for r in rows)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
                chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def _spans(src, dst):
    """For each target pixel the source pixels it covers, with their shares."""
    out, k = [], src / dst
    for i in range(dst):
        a, e, s = i * k, (i + 1) * k, []
        j = int(a)
        while j < src and j < e - 1e-9:
            s.append((j, (min(e, j + 1) - max(a, j)) / k))
            j += 1
        out.append(s)
    return out


def icon(rows, left, top, side, size=512):
    sp = _spans(side, size)
    wide = []
    for y in range(top, top + side):
        r = rows[y]
        wide.append([sum(r[(left + j) * 3 + c] * f for j, f in s) for s in sp for c in range(3)])
    return [bytes([min(255, int(sum(wide[j][i] * f for j, f in s) + 0.5)) for i in range(size * 3)]) for s in sp]


def _block(px):
    """One BC7 block (mode 6) of 4 x 4 pixels that are the four colours px, each 2 x 2 (the picture at twice its size)."""
    best, a, e = -1, px[0], px[0]
    for i in range(3):
        for j in range(i + 1, 4):
            p, q = px[i], px[j]
            d = (p[0] - q[0]) ** 2 + (p[1] - q[1]) ** 2 + (p[2] - q[2]) ** 2
            if d > best:
                best, a, e = d, p, q
    e0, e1 = [v >> 1 for v in a], [v >> 1 for v in e]
    d = [(y - x) * 2 for x, y in zip(e0, e1)]
    n = d[0] * d[0] + d[1] * d[1] + d[2] * d[2]
    ix = []
    for p in px:
        t = sum((p[c] - (e0[c] * 2 + 1)) * d[c] for c in range(3)) * 64 / n if n else 0
        ix.append(min(range(16), key=lambda k: abs(W4[k] - t)))
    if ix[0] > 7:                              # the first index has three bits: turn the line around
        e0, e1, ix = e1, e0, [15 - i for i in ix]
    v, s = 64, 7
    for x in (e0[0], e1[0], e0[1], e1[1], e0[2], e1[2], 127, 127):
        v |= x << s
        s += 7
    v |= 3 << s                                # both low bits: 255 alpha
    s += 2
    for k in range(16):
        v |= ix[(k >> 3) * 2 + ((k & 3) >> 1)] << s
        s += 3 if k == 0 else 4
    return v.to_bytes(16, "little")


def background(w, h, rows):
    """The picture at twice its size as a BC7 DDS (3840 x 2160 from 1920 x 1080)."""
    out, seen = [], {}
    for y in range(0, h, 2):
        a, b = rows[y], rows[y + 1]
        for x in range(0, w * 3, 6):
            key = a[x:x + 6] + b[x:x + 6]
            blk = seen.get(key)
            if blk is None:
                blk = seen[key] = _block((key[0:3], key[3:6], key[6:9], key[9:12]))
            out.append(blk)
    data = b"".join(out)
    hdr = b"DDS " + struct.pack("<7I", 124, 0xA1007, h * 2, w * 2, len(data), 1, 1) + bytes(44) + \
        struct.pack("<2I4s5I", 32, 4, b"DX10", 0, 0, 0, 0, 0) + struct.pack("<5I", 0x1000, 0, 0, 0, 0) + \
        struct.pack("<5I", 98, 3, 0, 1, 1)
    return hdr + data


def make(pic1, sce_sys):
    """icon0.png, pic0.dds and pic1.dds in sce_sys from the disc's PIC1.PNG."""
    w, h, rows = read_png(pic1)
    if (w, h) != (1920, 1080):
        raise ValueError("PIC1.PNG is %d x %d, 1920 x 1080 expected" % (w, h))
    write_png(os.path.join(sce_sys, "icon0.png"), 512, 512, icon(rows, *ICON_CROP))
    dds = background(w, h, rows)
    for n in ("pic0.dds", "pic1.dds"):
        with open(os.path.join(sce_sys, n), "wb") as f:
            f.write(dds)
