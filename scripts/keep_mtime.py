#!/usr/bin/env python3
"""Keep the modification time of generated files whose content did not change.

    keep_mtime.py save    <dir> <state.json>
    keep_mtime.py restore <dir> <state.json>

Why: every CMake re-run lifts the SPU images again (ps3recomp_generate_spu) and applies the port's
rewrites to them. The files come out byte-identical, but with a new time stamp, so ninja recompiles
every one of them and everything that includes their headers -- on the PS5 tree that is the physics
call trees, about 100 minutes on one core. `save` (before the lift) records size, time stamp and a
hash of every .c/.h under <dir>; `restore` (at the end of the configure) puts the old time stamp back
on each file whose content is the same as before. A file that changed keeps its new time.
"""
import hashlib, json, os, sys


def digest(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def files(root):
    for d, _, names in os.walk(root):
        for n in names:
            if n.endswith((".c", ".h")):
                yield os.path.join(d, n)


def main():
    if len(sys.argv) != 4 or sys.argv[1] not in ("save", "restore"):
        sys.exit(__doc__)
    mode, root, state = sys.argv[1:]
    if mode == "save":
        out = {}
        if os.path.isdir(root):
            for p in files(root):
                st = os.stat(p)
                out[os.path.relpath(p, root)] = [st.st_size, st.st_atime_ns, st.st_mtime_ns, digest(p)]
        with open(state, "w", encoding="utf-8") as f:
            json.dump(out, f)
        print("keep_mtime: %d files recorded" % len(out))
        return
    try:
        with open(state, encoding="utf-8") as f:
            old = json.load(f)
    except (OSError, ValueError):
        print("keep_mtime: no state, nothing restored")
        return
    kept = changed = 0
    for rel, (size, atime, mtime, sha) in old.items():
        p = os.path.join(root, rel)
        try:
            st = os.stat(p)
        except OSError:
            continue
        if st.st_mtime_ns == mtime:
            continue
        if st.st_size == size and digest(p) == sha:
            os.utime(p, ns=(atime, mtime))
            kept += 1
        else:
            changed += 1
    print("keep_mtime: %d unchanged files got their time stamp back, %d changed" % (kept, changed))


if __name__ == "__main__":
    main()
