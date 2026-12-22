"""Pre-flight scan: is this a copy of Heavenly Sword we can build from? Plain answer, before any work.

    verdict = scan(path)            # quick: ids, version, encryption, EBOOT fingerprint
    verify_files(src, copy, cb)     # slow: every file's size and SHA-256 against the published list

Every verdict carries one sentence of what happened and one of what to do (the builder shows them
as they are). Nothing is decrypted, copied or written here.
"""
import hashlib, json, os

from . import sfo
from .source import IsoSource, SourceError, open_source, sfb_title_id

DATA = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "data")


def known():
    with open(os.path.join(DATA, "known_copies.json"), encoding="utf-8") as f:
        return json.load(f)


def sha256_stream(f, cb=None, total=0):
    h, done = hashlib.sha256(), 0
    while True:
        b = f.read(8 << 20)
        if not b:
            return h.hexdigest()
        h.update(b)
        done += len(b)
        if cb:
            cb(done, total)


class Verdict:
    def __init__(self, code, ok, message, fix="", **info):
        self.code, self.ok, self.message, self.fix, self.info = code, ok, message, fix, info

    def as_dict(self):
        return {"code": self.code, "ok": self.ok, "message": self.message, "fix": self.fix, **self.info}

    def __str__(self):
        return "%s: %s%s" % ("OK" if self.ok else "STOP", self.message, ("  " + self.fix) if self.fix else "")


def scan(path, hash_eboot=True):
    kc = known()
    try:
        src = open_source(path)
    except SourceError as e:
        return Verdict("not_hs", False, "This doesn't look like Heavenly Sword (%s)." % e,
                       "Pick the disc, the .iso file, or the folder that has PS3_GAME inside.")
    info = {"source": src.describe(), "kind": src.kind}
    enc = src.encryption()
    info["encryption"] = enc
    key_problem = ""
    if enc == "encrypted":              # unlock it with the disc key when there is one, then check it fully
        from .decrypt import open_encrypted_iso
        try:
            src = open_encrypted_iso(path)
            enc = "none"
            info.update(encryption="encrypted, unlocked with the disc key", kind=src.kind)
        except RuntimeError as e:
            key_problem = str(e)

    title = None
    if src.exists("PS3_DISC.SFB"):
        tid = sfb_title_id(src.read("PS3_DISC.SFB"))
        title = tid.replace("-", "") if tid else None
    params = {}
    if enc == "none" and src.exists("PS3_GAME/PARAM.SFO"):
        try:
            params = sfo.parse(src.read("PS3_GAME/PARAM.SFO"))
        except ValueError:
            params = {}
        title = title or params.get("TITLE_ID")
    info.update(title_id=title, category=params.get("CATEGORY"), version=params.get("VERSION"),
                app_ver=params.get("APP_VER"))

    if not title or title not in kc["title_ids"]:
        return Verdict("not_hs", False, "This doesn't look like Heavenly Sword.",
                       "Pick the disc, the .iso file, or the folder that has PS3_GAME inside.", **info)
    region = kc["title_ids"][title]
    info["region"] = region
    ok_titles = []                      # the editions with a supported copy, in the list's order
    for c in kc["copies"]:
        if c["status"] == "supported" and c["title_id"] not in ok_titles:
            ok_titles.append(c["title_id"])
    if title not in ok_titles:
        names = [kc["title_ids"][t] for t in ok_titles]
        ids = [t[:4] + "-" + t[4:] for t in ok_titles]

        def said(xs, word):
            return xs[0] if len(xs) == 1 else ", ".join(xs[:-1]) + " " + word + " " + xs[-1]
        return Verdict("region", False, "This is the %s edition. Only the %s edition%s work%s for now." % (
                           region, said(names, "and"), "s" if len(names) > 1 else "", "" if len(names) > 1 else "s"),
                       "Look for %s on the spine of the case." % said(ids, "or"), **info)
    if params.get("CATEGORY") == "GD" or params.get("APP_VER"):
        return Verdict("update", False, "These files are the 1.10 update, not the disc. Only the disc's own version 1.00 works.",
                       "Use your disc, or a copy made from the disc rather than from the PS3's hard drive.", **info)
    if enc == "encrypted":
        return Verdict("encrypted", True, "This is an encrypted disc image. It will be unlocked with your disc's key first.",
                       key_problem or "Put the disc's key file next to the .iso, with the same name and .dkey at the end.",
                       **info, needs_disc_key=True)
    if enc == "damaged":
        return Verdict("damaged", False, "This disc image is damaged: its files can't be read.",
                       "Make the image again from the disc.", **info)
    eb = "PS3_GAME/USRDIR/EBOOT.BIN"
    if not src.exists(eb):
        return Verdict("missing", False, "The game's EBOOT.BIN is missing.",
                       "Copy the whole disc again, including PS3_GAME/USRDIR.", **info)
    if not hash_eboot:
        return Verdict("unchecked", True, "Heavenly Sword, %s edition (EBOOT not checked yet)." % region, **info)
    size = src.size(eb)
    with src.open(eb) as f:
        digest = sha256_stream(f)
    info["eboot_sha256"] = digest
    for c in kc["copies"]:
        if c["eboot_bin"]["sha256"] == digest and c["eboot_bin"]["size"] == size:
            info["copy"] = c["id"]
            if c["status"] == "supported":
                return Verdict("supported", True, "%s. Ready to build." % c["label"], **info)
            if c["id"].endswith("1.10"):
                return Verdict("update_eboot", False, "The EBOOT in this folder is from the 1.10 update. Only the disc's own version 1.00 works.",
                               "Copy EBOOT.BIN from the disc again.", **info)
            return Verdict("unsupported", False, "%s is not supported yet." % c["label"], "", **info)
    return Verdict("modified", False, "Your copy is modified or damaged, so it can't be used.",
                   "Copy it from the disc again. A modded or patched copy won't work.", **info)


def load_file_list(copy_id):
    c = next(c for c in known()["copies"] if c["id"] == copy_id)
    out = {}
    with open(os.path.join(DATA, c["files"]), encoding="utf-8") as f:
        for ln in f:
            if ln.startswith("#") or not ln.strip():
                continue
            h, n, p = ln.rstrip("\n").split("  ", 2)
            out[p] = (h, int(n))
    return out


def verify_files(src, copy_id, cb=None):
    """Every file of the published list: present, same size, same SHA-256. Returns (bad, missing).
    cb(done_bytes, total_bytes, path) reports progress. Extra files (the port's own cache/, game/)
    are ignored."""
    want = load_file_list(copy_id)
    total = sum(n for _, n in want.values())
    bad, missing, done = [], [], 0
    for p, (h, n) in sorted(want.items()):
        if not src.exists(p):
            missing.append(p)
            done += n
            continue
        if src.size(p) != n:
            bad.append(p)
            done += n
            continue
        base = done
        with src.open(p) as f:
            got = sha256_stream(f, (lambda d, t, p=p, base=base: cb(base + d, total, p)) if cb else None)
        done = base + n
        if got != h:
            bad.append(p)
    return bad, missing
