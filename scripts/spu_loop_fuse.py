#!/usr/bin/env python3
"""Fuse a hot SPU loop's lifted blocks into one native C loop (a native hook).

    spu_loop_fuse.py <spu_recomp.c> <out.c> <spec> [<spec> ...]
    spec = <name>:<HEAD>:<count C expression>

Each lifted block of a loop is a separate host function, so every trip of a
small loop pays the block dispatch (pc store, step check, tail call) once per
block, and every register lives in ctx->gpr (memory). This takes the loop's
blocks -- HEAD, then each block's unconditional SPU_DIRECT successor, until a
block whose conditional branch goes back to HEAD (the test) -- and writes a
hook function for HEAD that runs n-1 whole trips on local copies of the
registers, with the very same helpers in the very same order, then writes the
registers back and returns 0: the lifted code runs the last trip and the exit,
so every register and every byte of local store ends as it would have.

<count> is a C expression for the trips left at HEAD's entry (including the one
about to run), over the loop's registers as locals r<N> (u128), e.g.
"(int64_t)(int32_t)r38._u32[0] - (int32_t)r32._u32[0]". The hook does nothing
unless 2 <= n <= 65536. The script refuses blocks with anything but register
assignments and local-store reads/writes (no calls, channels, other branches).

Mode (HS_FUSE_MODE, else HS_FMOD_NATIVE; HS_FUSE_<NAME>=0 turns one off):
1 native; 2 verify -- one trip predicted per entry (stores into a small shadow
log, loads see it), checked at the next HEAD entry (registers + stored quads);
3 bench -- 256 entries lifted, 256 native, alternating: cycles per trip of each
in the same run, so the game's path does not matter ([fuse-bench] lines).
"""
import re
import sys

DIRECT = re.compile(r"^\{ SPU_DIRECT\(ctx, 0x([0-9A-F]+), (\w+)\); \}$")
BACK = re.compile(r"^if \((.*)\) \{ SPU_DIRECT\(ctx, 0x([0-9A-F]+), (\w+)\); \}$")
OK_STMT = re.compile(r"^(ctx->gpr\[\d+\] = [^;]*;|spu_ls_write128\(ctx, [^;]*\);|/\*[^*]*\*/;?)$")
BAD = ("SPU_RET", "spu_rdch", "spu_wrch", "spu_drain", "goto", "host_depth", "->pc", "spu_link", "g_spu")


def blocks(text, image):
    out = {}
    for m in re.finditer(r"^void " + image + r"_spu_func_([0-9A-F]{8})\(spu_context\* ctx\) \{\n(.*?)^\}\n", text, re.M | re.S):
        out[int(m.group(1), 16)] = [l.strip() for l in m.group(2).split("\n") if l.strip()]
    return out


def chain(bl, head):
    """[(addr, statements)] from HEAD to the test block; the test's statements end before its back branch"""
    out, a, seen = [], head, set()
    while True:
        if a in seen or a not in bl:
            sys.exit(f"0x{head:X}: chain broken at 0x{a:X}")
        seen.add(a)
        lines = [l for l in bl[a] if "spu_native_hooks" not in l]
        stmts = []
        for i, l in enumerate(lines):
            if l.endswith("/* branch hint (ignored) */;") or l == "/* nop */;":
                continue
            m = BACK.match(l)
            if m and int(m.group(2), 16) == head:
                out.append((a, stmts, m.group(1)))
                return out
            m = DIRECT.match(l)
            if m:
                if i != len(lines) - 1:
                    sys.exit(f"0x{a:X}: SPU_DIRECT not last")
                out.append((a, stmts, None))
                a = int(m.group(1), 16)
                break
            if not OK_STMT.match(l) or any(b in l for b in BAD):
                sys.exit(f"0x{a:X}: cannot fuse statement: {l}")
            stmts.append(l)
        else:
            sys.exit(f"0x{a:X}: block falls off the end")


def regs_of(s):
    return {int(x) for x in re.findall(r"ctx->gpr\[(\d+)\]", s)}


def localize(s, verify):
    s = re.sub(r"ctx->gpr\[(\d+)\]", r"r\1", s)
    if verify:
        s = s.replace("spu_ls_read128(ctx, ", "vf_read(ctx, ").replace("spu_ls_write128(ctx, ", "vf_write(")
    return s


def gen(name, head, ch, count, env):
    allstmts = [s for _, st, _ in ch for s in st] + [c for _, _, c in ch if c]
    used = sorted(set().union(*(regs_of(s) for s in allstmts)))
    written = sorted({int(m) for s in allstmts for m in re.findall(r"^ctx->gpr\[(\d+)\] =", s)})
    test = ch[-1][2]
    body = {}
    for verify in (0, 1):
        b = []
        for a, st, _ in ch:
            b.append(f"            /* 0x{a:X} */")
            b += ["            " + localize(s, verify) for s in st]
        if verify:
            b.append(f"            if (!({localize(test, verify)})) t_vf.n = 99;   /* the count said one more trip: flag it */")
        else:
            b.append(f"            if (!({localize(test, verify)})) __builtin_trap();   /* the count said one more trip */")
        body[verify] = "\n".join(b)
    decl = "    u128 " + ", ".join(f"r{r} = ctx->gpr[{r}]" for r in used) + ";"
    wb = "    " + " ".join(f"ctx->gpr[{r}] = r{r};" for r in written)
    chk = "\n".join(f"        if (memcmp(&p->r[{i}], &ctx->gpr[{r}], 16)) bad = {r};" for i, r in enumerate(written))
    save = " ".join(f"t_{name}.r[{i}] = r{r};" for i, r in enumerate(written))
    blist = " ".join(f"0x{a:X}" for a, _, _ in ch)
    return f"""
/* ---- {name}: loop at 0x{head:X} (blocks {blist}); trips left: {count} ---- */
static unsigned long long g_{name}_trips, g_{name}_checked, g_{name}_bad;
static HS_TLS unsigned long long t_{name}_next;
static HS_TLS struct {{ int pending; u128 r[{len(written)}]; }} t_{name};
int hs_fuse_{name}(spu_context* ctx, void (*lifted)(spu_context*))
{{
    (void)lifted;
    static int m = -1;
    if (m < 0) {{ const char* e = getenv("{env}"); const char* d = getenv("HS_FUSE_{name.upper()}"); const char* fm = getenv("HS_FUSE_MODE"); m = (d && *d == '0') ? 0 : fm ? atoi(fm) : (e ? atoi(e) : 0); }}
    if (!m) return 0;
    if (m == 2 && t_{name}.pending) {{
        __typeof__(t_{name})* p = &t_{name};
        p->pending = 0;
        int bad = -1;
{chk}
        if (bad < 0) bad = vf_check(ctx);
        __atomic_add_fetch(&g_{name}_checked, 1, __ATOMIC_RELAXED);
        if (bad >= 0 && __atomic_add_fetch(&g_{name}_bad, 1, __ATOMIC_RELAXED) <= 8)
            fprintf(stderr, "[fuse] {name} MISMATCH at %s %d\\n", bad >= 1000 ? "store" : "r", bad >= 1000 ? bad - 1000 : bad);
        fuse_report("{name}", &g_{name}_trips, &g_{name}_checked, &g_{name}_bad, &t_{name}_next);
    }}
{decl}
    const int64_t n = (int64_t)({count});
    if (m == 3) {{   /* bench: alternate 256 entries lifted / 256 native; cycles per trip of each */
        static HS_TLS unsigned long long t_prev, t_cnt; static HS_TLS int64_t t_prevn;
        static HS_TLS unsigned long long cyc[2], trips[2], t_rep;
        const unsigned long long now = __builtin_ia32_rdtsc();
        const int nat = (int)((t_cnt++ >> 8) & 1);
        if (!nat) {{
            if (t_prev && n == t_prevn - 1) {{ cyc[0] += now - t_prev; trips[0]++; }}
            t_prev = now; t_prevn = n;
            return 0;
        }}
        t_prev = 0;
        if (n < 2 || n > 65536) return 0;
        for (int64_t i = 0; i < n - 1; i++) {{
{body[0]}
        }}
{wb}
        cyc[1] += __builtin_ia32_rdtsc() - now; trips[1] += (unsigned long long)(n - 1);
        if (trips[0] + trips[1] - t_rep >= 4000000) {{
            t_rep = trips[0] + trips[1];
            fprintf(stderr, "[fuse-bench] {name}: lifted %.1f cycles/trip (%llu trips), native %.1f cycles/trip (%llu trips)\\n",
                    trips[0] ? (double)cyc[0] / trips[0] : 0.0, trips[0], trips[1] ? (double)cyc[1] / trips[1] : 0.0, trips[1]);
        }}
        return 0;
    }}
    if (n < 2 || n > 65536) return 0;
    if (m == 2) {{
        vf_reset();
        {{
{body[1]}
        }}
        {save}
        t_{name}.pending = 1;
        return 0;
    }}
    for (int64_t i = 0; i < n - 1; i++) {{
{body[0]}
    }}
{wb}
    __atomic_add_fetch(&g_{name}_trips, (unsigned long long)(n - 1), __ATOMIC_RELAXED);
    fuse_report("{name}", &g_{name}_trips, &g_{name}_checked, &g_{name}_bad, &t_{name}_next);
    return 0;
}}
"""


PRE = r"""/* GENERATED by scripts/spu_loop_fuse.py -- do not edit; regenerate. */
#define SPU_FLOAT_RZ_IMAGE 1
#include "spu_context.h"
#include "spu_helpers.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#if defined(_MSC_VER)
#  define HS_TLS __declspec(thread)
#else
#  define HS_TLS __thread
#endif

static void fuse_report(const char* name, unsigned long long* t, unsigned long long* c, unsigned long long* b, unsigned long long* nextp)
{
    const unsigned long long n = __atomic_load_n(t, __ATOMIC_RELAXED) + __atomic_load_n(c, __ATOMIC_RELAXED);
    if (n < *nextp) return;
    *nextp = n + 2000000;
    fprintf(stderr, "[fuse] %s: %llu native trips, %llu verified, %llu mismatched\n", name, *t, *c, *b);
}

/* verify: the predicted trip's stores go to a shadow log, its loads see the log */
static HS_TLS struct { int n; uint32_t a[32]; u128 v[32]; } t_vf;
static void vf_reset(void) { t_vf.n = 0; }
static u128 vf_read(spu_context* ctx, uint32_t a)
{
    a &= SPU_LS_MASK & ~15u;
    for (int i = t_vf.n - 1; i >= 0; i--) if (t_vf.a[i] == a) return t_vf.v[i];
    return spu_ls_read128(ctx, a);
}
static void vf_write(uint32_t a, u128 v)
{
    a &= SPU_LS_MASK & ~15u;
    if (t_vf.n < 32) { t_vf.a[t_vf.n] = a; t_vf.v[t_vf.n] = v; t_vf.n++; }
}
static int vf_check(spu_context* ctx)
{
    if (t_vf.n >= 32) return 2000;   /* the log overflowed, or the count was wrong (99) */
    for (int i = 0; i < t_vf.n; i++) {
        int last = 1;
        for (int j = i + 1; j < t_vf.n; j++) if (t_vf.a[j] == t_vf.a[i]) last = 0;
        if (!last) continue;
        const u128 v = spu_ls_read128(ctx, t_vf.a[i]);
        if (memcmp(&v, &t_vf.v[i], 16)) return 1000 + i;
    }
    return -1;
}
"""


def main():
    src, outp = sys.argv[1], sys.argv[2]
    text = open(src, encoding="utf-8").read()
    image = re.search(r"\b(spu_[0-9a-f]+)_spu_func_[0-9A-F]{8}\(spu_context\* ctx\) \{", text).group(1)
    bl = blocks(text, image)
    parts = [PRE]
    for spec in sys.argv[3:]:
        name, head, count = spec.split(":", 2)
        head = int(head, 16)
        ch = chain(bl, head)
        print(f"{name}: 0x{head:X} -> " + " ".join(f"0x{a:X}({len(st)})" for a, st, _ in ch) + f", back if {ch[-1][2]}")
        parts.append(gen(name, head, ch, count, "HS_FMOD_NATIVE"))
    open(outp, "w", encoding="utf-8").write("".join(parts))


if __name__ == "__main__":
    main()
