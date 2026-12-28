"""appicon.py -- the PC program's name and icon, made on the player's PC from their own disc (PS3_GAME/PIC1.PNG).

The game's art is never in this repository nor in a release; what is made here stays in the build's work folder and in
the finished program. If any of it fails, the build goes on without an icon. Python's standard library only.
"""
import os, shutil, struct, subprocess

from . import ps5art

NAME = "Heavenly Sword"
PICTURE = "PS3_GAME/PIC1.PNG"
# the squares cut out of PIC1.PNG (1920 x 1080): left, top, side. Small icons show the face only, or nothing can be made out
CROP_LARGE, CROP_SMALL = (1050, 0, 800), (1340, 40, 380)
SIZES = [(256, CROP_LARGE), (64, CROP_LARGE), (48, CROP_SMALL), (32, CROP_SMALL), (24, CROP_SMALL), (16, CROP_SMALL)]

RC = """1 ICON "app.ico"
1 VERSIONINFO
FILEVERSION {v}
PRODUCTVERSION {v}
FILEOS 0x40004
FILETYPE 1
BEGIN
  BLOCK "StringFileInfo"
  BEGIN
    BLOCK "040904b0"
    BEGIN
      VALUE "FileDescription", "{name}"
      VALUE "ProductName", "{name}"
      VALUE "FileVersion", "{s}"
      VALUE "ProductVersion", "{s}"
      VALUE "OriginalFilename", "HeavenlySword.exe"
      VALUE "Comments", "Fan-made native build, made on this PC from the player's own disc"
    END
  END
  BLOCK "VarFileInfo"
  BEGIN
    VALUE "Translation", 0x409, 1200
  END
END
"""
# Windows gives a program its folder's name in the PC's own code page: a Japanese folder on a Western PC arrives as question marks
# and the game finds none of its files. With this the program is handed UTF-8 instead (Windows 10 1903 and later; older ones ignore it).
MANIFEST = """<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">
<application xmlns="urn:schemas-microsoft-com:asm.v3"><windowsSettings>
<activeCodePage xmlns="http://schemas.microsoft.com/SMI/2019/WindowsSettings">UTF-8</activeCodePage>
</windowsSettings></application>
</assembly>
"""


def _dib(rows, n):
    """One picture of an .ico: 32-bit pixels bottom up, then an empty mask."""
    px = bytearray()
    for r in reversed(rows):
        q = bytearray(b"\xff" * (n * 4))
        q[0::4], q[1::4], q[2::4] = r[2::3], r[1::3], r[0::3]
        px += q
    mask = bytes((n + 31) // 32 * 4 * n)
    return struct.pack("<IiiHHIIiiII", 40, n, n * 2, 1, 32, 0, len(px) + len(mask), 0, 0, 0, 0) + bytes(px) + mask


def write_ico(pictures, path):
    """pictures: [(size, rows)]; 256 goes in as a PNG, as Windows expects."""
    blobs = []
    for n, rows in pictures:
        if n >= 256:
            ps5art.write_png(path + ".part", n, n, rows)
            with open(path + ".part", "rb") as f:
                blobs.append(f.read())
            os.remove(path + ".part")
        else:
            blobs.append(_dib(rows, n))
    head, pos = struct.pack("<HHH", 0, 1, len(blobs)), 6 + 16 * len(blobs)
    for (n, _), b in zip(pictures, blobs):
        head += struct.pack("<BBBBHHII", n & 255, n & 255, 0, 0, 1, 32, len(b), pos)
        pos += len(b)
    with open(path, "wb") as f:
        f.write(head + b"".join(blobs))


def write_bmp(rows, n, path):
    """For the Linux window (SDL reads .bmp by itself)."""
    pad = bytes(-n * 3 % 4)
    px = b"".join(b"".join(bytes((r[i + 2], r[i + 1], r[i])) for i in range(0, n * 3, 3)) + pad for r in reversed(rows))
    with open(path, "wb") as f:
        f.write(b"BM" + struct.pack("<IHHI", 54 + len(px), 0, 0, 54) +
                struct.pack("<IiiHHIIiiII", 40, n, n, 1, 24, 0, len(px), 0, 0, 0, 0) + px)


def pictures(src, folder):
    """[(size, rows of RGB)] from the player's disc."""
    p = os.path.join(folder, "pic1.png")
    with open(p, "wb") as f:
        f.write(src.read(PICTURE))
    w, h, rows = ps5art.read_png(p)
    os.remove(p)
    if (w, h) != (1920, 1080):
        raise ValueError("PIC1.PNG is %d x %d, 1920 x 1080 expected" % (w, h))
    return [(n, ps5art.icon(rows, *crop, size=n)) for n, crop in SIZES]


def make(src, folder, toolchain, env, version, log):
    """Windows: the compiled resource (icon, name, version) to link in. Linux: the window's icon as a .bmp. None if it fails."""
    try:
        os.makedirs(folder, exist_ok=True)
        rc = RC.format(name=NAME, v=",".join((version.split(".") + ["0"] * 4)[:4]), s=version)
        try:
            pics = pictures(src, folder)
        except Exception as e:
            log.info("no icon: %s" % e)
            pics = None
        if toolchain == "clang":
            if not pics:
                return None
            out = os.path.join(folder, "app.bmp")
            write_bmp(dict(pics)[64], 64, out)
            return out
        if pics:
            write_ico(pics, os.path.join(folder, "app.ico"))
        else:
            rc = rc.split("\n", 1)[1]                    # the name alone
        if toolchain == "llvm-mingw":                    # Microsoft's linker puts a manifest of its own in, and two are an error
            with open(os.path.join(folder, "app.manifest"), "w", encoding="ascii", newline="\n") as f:
                f.write(MANIFEST)
            rc += '1 24 "app.manifest"\n'
        with open(os.path.join(folder, "app.rc"), "w", encoding="ascii", newline="\n") as f:
            f.write(rc)
        path = next(v for k, v in env.items() if k.upper() == "PATH")
        if toolchain == "llvm-mingw":
            out, cmd = "app_res.o", ["x86_64-w64-mingw32-windres", "-O", "coff", "-i", "app.rc", "-o", "app_res.o"]
        else:
            out, cmd = "app.res", ["llvm-rc" if shutil.which("llvm-rc", path=path) else "rc", "/FO", "app.res", "app.rc"]
        cmd[0] = shutil.which(cmd[0], path=path) or cmd[0]
        r = subprocess.run(cmd, cwd=folder, env=env, capture_output=True, text=True, errors="replace",
                           creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0), encoding="utf-8")
        out = os.path.join(folder, out)
        if r.returncode or not os.path.isfile(out):
            raise RuntimeError((r.stderr or r.stdout or "the resource compiler failed").strip()[-300:])
        return out
    except Exception as e:
        log.info("no program icon and name, the build goes on: %s" % e)
        return None
