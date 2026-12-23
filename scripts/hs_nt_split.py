#!/usr/bin/env python3
"""Split a generated native-tree file (hs_nt_<img>.c) into N parts that compile in parallel.

    hs_nt_split.py <hs_nt_X.c> <N>   -> writes <hs_nt_X>_p00.c .. _p<N-1>.c and <hs_nt_X>_tab.c,
                                        prints the written paths (one per line)
    hs_nt_split.py <hs_nt_X.c> <N> --idle   -> the functions that only HS_PHYS_NATIVE=2 runs (not pure: 0 in
                                        the table's last column) go into files of their own, _i00.c ..: half
                                        of the functions, four fifths of the lines and every giant one, so
                                        nearly all of the compile time, for code the default mode never runs

The trees are independent functions (none calls another), so each part gets the
shared prelude (includes, helpers, macros) and a share of the functions, balanced
by line count; the table and its registration go in _tab.c with declarations.
The functions lose `static` so the table can reach them; their code is unchanged.
A whole 8 MB file took clang over an hour as one translation unit.
"""
import re
import sys


def write_if_changed(path, text, newline=None):
    """Leave an unchanged file alone, so a CMake re-run does not make ninja recompile it."""
    try:
        with open(path, encoding="utf-8", newline=newline) as f:
            if f.read() == text:
                return
    except OSError:
        pass
    with open(path, "w", encoding="utf-8", newline=newline) as f:
        f.write(text)

DECL = re.compile(r"^void (\w+_spu_func_[0-9A-F]{8})\(spu_context\*\);\r?$")
FUNC = re.compile(r"^static int (nt_\w+)\(spu_context\* ctx\)\r?$")


def main():
    src, n = sys.argv[1], int(sys.argv[2])
    lines = open(src, encoding="utf-8", errors="replace").read().split("\n")
    first = next(i for i in range(len(lines) - 1) if DECL.match(lines[i]) and FUNC.match(lines[i + 1]))
    tab = next(i for i, l in enumerate(lines) if l.startswith("typedef struct { void (*lifted)(spu_context*);"))
    prelude, body, tail = lines[:first], lines[first:tab], lines[tab:]
    blocks, decls = [], []
    cur = None
    for i, l in enumerate(body):
        if DECL.match(l) and i + 1 < len(body) and FUNC.match(body[i + 1]):
            cur = []
            blocks.append(cur)
            decls.append((DECL.match(l).group(1), FUNC.match(body[i + 1]).group(1)))
        cur.append(re.sub(r"^static int (nt_\w+)\(", r"int \1(", l))
    idle = set()
    if "--idle" in sys.argv[3:]:
        pure = dict(re.findall(r"\b(nt_\w+), 0x[0-9A-Fa-f]+u, (\d) \}", "\n".join(tail)))
        idle = {nf for _, nf in decls if pure[nf] == "0"}
    base = src[:-2] if src.endswith(".c") else src
    out = []
    for letter, group in (("p", [b for b, d in zip(blocks, decls) if d[1] not in idle]), ("i", [b for b, d in zip(blocks, decls) if d[1] in idle])):
        parts = [[] for _ in range(n)]
        sizes = [0] * n
        for b in sorted(group, key=len, reverse=True):
            k = sizes.index(min(sizes))
            parts[k].extend(b)
            sizes[k] += len(b)
        for k in range(n):
            if not parts[k]:
                continue
            p = "%s_%s%02d.c" % (base, letter, k)
            write_if_changed(p, "\n".join(prelude + parts[k]) + "\n")
            out.append(p)
    p = base + "_tab.c"
    head = [l for l in prelude if l.startswith("#include")]
    write_if_changed(p, "\n".join(
        head + ["void %s(spu_context*);" % lf for lf, _ in decls] + ["int %s(spu_context*);" % nf for _, nf in decls] + tail) + "\n")
    out.append(p)
    print("\n".join(out))


if __name__ == "__main__":
    main()
