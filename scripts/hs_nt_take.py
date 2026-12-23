#!/usr/bin/env python3
"""Move named functions of a job's native tree file (nt_tree.c) into a file of their own.

    hs_nt_take.py <nt_tree.c> <rest.c> <taken.c> ROOT [ROOT ...]     (hex, e.g. D7E0)

The trees are independent functions (none calls another), so both files get the shared prelude and
their share of the functions, unchanged. For a root that a build keeps but does not run by default
(the soldier animation's 5,900-line D7E0, 2,814 of the 2,815 s its file took the PS5's clang): the
taken file can then be compiled without the slow optimizer step (HS_NO_SLP), the rest as before.
"""
import os
import re
import sys

from hs_nt_split import write_if_changed

FUNC = re.compile(r"^int nt_[0-9a-f]+_([0-9A-F]+)\(spu_context\* ctx\)$")


def main():
    src, rest, taken = sys.argv[1:4]
    want = {int(a, 16) for a in sys.argv[4:]}
    lines = open(src, encoding="utf-8").read().replace("\r\n", "\n").split("\n")
    at = [i for i, l in enumerate(lines) if FUNC.match(l)]
    if not at:
        sys.exit("no tree functions in " + src)
    out = {False: lines[:at[0]], True: lines[:at[0]]}
    for i, end in zip(at, at[1:] + [len(lines)]):
        a = int(FUNC.match(lines[i]).group(1), 16)
        out[a in want] = out[a in want] + lines[i:end]
        want_seen.add(a)
    if want - want_seen:
        sys.exit("not in %s: %s" % (src, " ".join("%X" % a for a in sorted(want - want_seen))))
    for path, part in ((rest, out[False]), (taken, out[True])):
        os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
        write_if_changed(path, "\n".join(part).rstrip("\n") + "\n")
    print("%s: %d functions, %d of them (%s) in %s" % (os.path.basename(src), len(at), len(want), " ".join("%X" % a for a in sorted(want)), os.path.basename(taken)))


want_seen = set()

if __name__ == "__main__":
    main()
