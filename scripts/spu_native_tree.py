#!/usr/bin/env python3
"""Compile pure SPU call trees of a lifted image into native C functions.

    spu_native_tree.py <spu_recomp.c> <out.c> [--max-stmts N] [ADDR ...]

Input: the plain lift of one SPU image (one C function per chunk, before any
promotion or hook rewrite). For each root -- every directly called function, or
just the ADDRs given -- this follows the chunks the root can reach (branches,
fall-throughs, direct calls) and, if every statement on the way is pure (register
arithmetic, local-store reads/writes, branches, direct calls and returns, the
halt asserts), writes ONE native C function for the whole tree:

  * every SPU register the tree touches is a C local (never addressed, so the
    compiler keeps them in host registers: nothing aliases them);
  * branches are gotos; a direct call pushes its return point on a small
    return stack and jumps to the callee's label; `bi $rN` pops it (checking
    that $rN holds the expected link, else it bails out);
  * local store is read and written in place, big-endian, as the lift does;
  * each instruction is still the lifter's own statement -- the same helper,
    the same operands, in the same order -- so the results are bit-identical.

Anything else (a channel, an indirect call or jump, a stop) makes the tree
impure and the root is skipped. Returns: 0 = the root returned (registers written
back; the caller sets pc to the return address); 1 = bailed out (registers
written back, ctx->pc = where to go on, the caller drains to the return); 2 =
a halt assert fired (already reported, as the lift does).

At the end a table { lifted root, native root, addr } and a registration
constructor; port/ext/hs_phys_verify.c runs them (HS_PHYS_NATIVE=1) and checks
them against the SPU interpreter (HS_PHYS_VERIFY=N). The output is generated
game code: never commit it.
"""
import re
import sys

HEAD = re.compile(r"^(?:static )?void (\w+?)_spu_func_([0-9A-F]{8})\(spu_context\* ctx\) \{[ \t]*$")
GPR = re.compile(r"ctx->gpr\[(\d+)\]")
DIRECT = re.compile(r"^\{ SPU_DIRECT\(ctx, 0x([0-9A-F]+), \w+\); \}$")
CDIRECT = re.compile(r"^if \((.*)\) \{ SPU_DIRECT\(ctx, 0x([0-9A-F]+), \w+\); \}$")
CGOTO = re.compile(r"^if \((.*)\) goto loc_([0-9A-F]+);$")
GOTO = re.compile(r"^goto loc_([0-9A-F]+);$")
LABEL = re.compile(r"^loc_([0-9A-F]+):$")
RET = re.compile(r"^SPU_RET\(ctx\);$")
RETREG = re.compile(r"^SPU_RET_REG\(ctx, (\d+)\);$")
CRET = re.compile(r"^if \((.*)\) \{ SPU_RET\(ctx\); \}$")
CALL = re.compile(r"^ctx->gpr\[(\d+)\] = spu_link\(0x([0-9A-F]+)\); \{ int32_t _si = \(int32_t\)ctx->image_id; "
                  r"uint32_t _dr = ctx->drain_ret_pc; ctx->drain_ret_pc = 0x[0-9A-F]+; ctx->host_depth\+\+; "
                  r"\w+_spu_func_([0-9A-F]{8})\(ctx\); spu_drain_call\(ctx, 0x[0-9A-F]+\); ctx->host_depth--; "
                  r"ctx->drain_ret_pc = _dr; spu_img_restore\(ctx, _si\); \}$")
HALT = re.compile(r"^if \((.*)\) \{ (extern void spu_halt\(spu_context\*\); fprintf\(stderr, \"\[spu\] HALT-ASSERT [^\"]*\", ctx->image_id\); "
                  r"ctx->status = SPU_STATUS_STOPPED_BY_HALT; spu_halt\(ctx\);) return; \}$")
ASSIGN = re.compile(r"^ctx->gpr\[(\d+)\] = (.*);$")
WRCH = re.compile(r"^spu_wrch\(ctx, (\w+), ctx->gpr\[(\d+)\]\);$")
RDCH = re.compile(r"^ctx->gpr\[(\d+)\] = spu_rdch\(ctx, (\w+)\);$")
ICALL = re.compile(r"^\{ uint32_t _tg = ctx->gpr\[(\d+)\]\._u32\[0\]; ctx->gpr\[(\d+)\] = spu_link\(0x([0-9A-F]+)\); (.*) \}$")
IJUMP = re.compile(r"^ctx->pc = ctx->gpr\[(\d+)\]\._u32\[0\]; g_spu_trampoline_fn = spu_indirect_branch; return;$")
STOPD = re.compile(r"^(ctx->stop_code = 0x3FFFu; ctx->status = SPU_STATUS_STOPPED_BY_STOP; spu_stop\(ctx\);) return;$")
LSW = re.compile(r"^spu_ls_write128\(ctx, (.*)\);$")
SKIP = ("/*", "spu_arch_fence();")


def expr(e):
    """a pure expression in the lift's terms -> locals; None if it touches ctx otherwise"""
    e = e.replace("spu_ls_read128(ctx, ", "NT_RD(")
    e = GPR.sub(lambda m: "r_%s" % m.group(1), e)
    return None if "ctx" in e else e


def parse(text):
    chunks, image = {}, None
    lines = text.split("\n")
    i = 0
    while i < len(lines):
        m = HEAD.match(lines[i].rstrip("\r"))
        if not m:
            i += 1
            continue
        image = m.group(1)
        addr = int(m.group(2), 16)
        j, body = i + 1, []
        while not lines[j].startswith("}"):
            s = lines[j].strip()
            if s:
                body.append(s)
            j += 1
        chunks[addr] = body
        i = j + 1
    return image, chunks


def translate(chunk_addr, body):
    """-> (out lines, successor chunk addrs, callee addrs, regs, has indirect jump) or None if unknown"""
    out, succ, calls, regs, ij = [], [], [], {0}, False
    for s in body:
        regs.update(int(n) for n in GPR.findall(s))
        if s.startswith(SKIP) or s.endswith("/* spu_verify_hooks */"):
            continue
        m = LABEL.match(s)
        if m:
            a = int(m.group(1), 16)
            if a != chunk_addr:
                out.append("L_%X:;" % a)
            continue
        m = DIRECT.match(s)
        if m:
            a = int(m.group(1), 16); succ.append(a); out.append("goto L_%X;" % a); continue
        m = CDIRECT.match(s)
        if m:
            c = expr(m.group(1)); a = int(m.group(2), 16)
            if c is None: return None
            succ.append(a); out.append("if (%s) goto L_%X;" % (c, a)); continue
        m = CGOTO.match(s)
        if m:
            c = expr(m.group(1))
            if c is None: return None
            out.append("if (%s) goto L_%X;" % (c, int(m.group(2), 16))); continue
        m = GOTO.match(s)
        if m:
            out.append("goto L_%X;" % int(m.group(1), 16)); continue
        if RET.match(s):
            out.append("NT_RET(0);"); continue
        m = RETREG.match(s)
        if m:
            regs.add(int(m.group(1)))
            out.append("NT_RET(%s);" % m.group(1)); continue
        m = CRET.match(s)
        if m:
            c = expr(m.group(1))
            if c is None: return None
            out.append("if (%s) { NT_RET(0); }" % c); continue
        m = CALL.match(s)
        if m:
            link, ret, callee = int(m.group(1)), int(m.group(2), 16), int(m.group(3), 16)
            calls.append(callee)
            host = s[s.index("; {") + 2:]
            out.append(("CALL", link, ret, callee, host))
            continue
        m = WRCH.match(s)
        if m:
            out.append("spu_wrch(ctx, %s, r_%s);" % (m.group(1), m.group(2))); continue
        m = RDCH.match(s)
        if m:
            out.append("{ NT_WRITEBACK(); u128 _v = spu_rdch(ctx, %s); NT_RELOAD(); r_%s = _v; }" % (m.group(2), m.group(1))); continue
        m = ICALL.match(s)
        if m:
            if "gpr" in m.group(4): return None
            out.append("{ uint32_t _tg = r_%s._u32[0]; r_%s = spu_link(0x%s); NT_WRITEBACK(); %s NT_RELOAD(); }"
                       % (m.group(1), m.group(2), m.group(3), m.group(4))); continue
        m = IJUMP.match(s)
        if m:
            ij = True
            out.append("{ _t = r_%s._u32[0]; goto nt_ijump; }" % m.group(1)); continue
        m = STOPD.match(s)
        if m:
            out.append("{ NT_WRITEBACK(); %s return 2; }" % m.group(1)); continue
        m = HALT.match(s)
        if m:
            c = expr(m.group(1))
            if c is None: return None
            out.append("if (%s) { NT_WRITEBACK(); %s return 2; }" % (c, m.group(2))); continue
        m = ASSIGN.match(s)
        if m:
            e = expr(m.group(2))
            if e is None: return None
            out.append("r_%s = %s;" % (m.group(1), e)); continue
        m = LSW.match(s)
        if m:
            e = expr(m.group(1))
            if e is None: return None
            out.append("NT_WR(%s);" % e); continue
        return None
    return out, succ, calls, regs, ij


def body(f, chunks, cache):
    """the chunks of f reachable without calls, or None if one is unknown"""
    seen, order, work = set(), [], [f]
    while work:
        a = work.pop()
        if a in seen:
            continue
        if a not in chunks:
            return None
        seen.add(a)
        if a not in cache:
            cache[a] = translate(a, chunks[a])
        if cache[a] is None:
            return None
        order.append(a)
        work.extend(reversed(cache[a][1]))
    return order


def tree(root, chunks, cache, limit):
    """-> (chunk order, set of callees run inline) or None"""
    rb = body(root, chunks, cache)
    if rb is None:
        return None
    order, inl, done, work = list(rb), set(), {root}, []
    for a in rb:
        work.extend(cache[a][2])
    while work:
        f = work.pop(0)
        if f in done:
            continue
        done.add(f)
        fb = body(f, chunks, cache)
        if fb is None or any(cache[a][4] for a in fb):
            continue                       # run it lifted (a host call)
        inl.add(f)
        for a in fb:
            if a not in order:
                order.append(a)
            work.extend(cache[a][2])
    if sum(len(cache[a][0]) for a in order) > limit:
        return None
    return order, inl


def emit(image, root, order, inl, cache):
    tag = image[4:12]
    regs = sorted(set().union(*(cache[a][3] for a in order)))
    # registers written anywhere (written back at exits) and read anywhere (loaded at entry);
    # NT_RET(n) reads r_n, a call's link register is written
    text = []
    for a in order:
        for st in cache[a][0]:
            text.append(st if isinstance(st, str) else "r_%d = x;" % st[1])
    joined = "\n".join(text)
    wr = set(int(n) for n in re.findall(r"\br_(\d+) = ", joined))
    rd = set(int(n) for n in re.findall(r"\br_(\d+)\b(?! = )", joined)) | {0}
    for st in text:
        m = re.match(r"^NT_RET\((\d+)\);$", st)
        if m: rd.add(int(m.group(1)))
    for a in order:
        for st in cache[a][0]:
            if isinstance(st, tuple) and st[3] not in inl:
                wr |= set(regs); rd |= set(regs)      # a host call may change any of them
    if "NT_RELOAD();" in joined:
        wr |= set(regs); rd |= set(regs)
    wr &= set(regs); rd &= set(regs)
    calls = []
    body = []
    starts = set(order)
    for a in order:
        body.append("L_%X:;" % a)
        for st in cache[a][0]:
            if isinstance(st, str):
                m = re.match(r"^L_([0-9A-F]+):;$", st)
                if m and int(m.group(1), 16) in starts:
                    # the same address is also a chunk of this tree: its copy is the label
                    body.append("/* loc %s */" % m.group(1))
                    continue
            if isinstance(st, tuple):
                _, link, ret, callee, host = st
                if callee not in inl:
                    body.append("r_%d = spu_link(0x%X); NT_WRITEBACK(); %s NT_RELOAD();" % (link, ret, host))
                    continue
                k = len(calls)
                calls.append((k, link, ret))
                body.append("r_%d = spu_link(0x%X); NT_PUSH(%d, 0x%Xu, 0x%Xu); goto L_%X; R_%d:;" % (link, ret, k, ret, callee, callee, k))
            else:
                body.append(st)
    name = "nt_%s_%05X" % (tag, root)
    o = []
    o.append("static int %s(spu_context* ctx)\n{" % name)
    o.append("    uint8_t* const ls = ctx->ls;")
    o.append("    u128 %s;" % ", ".join(("r_%d = ctx->gpr[%d]" % (n, n)) if n in rd else ("r_%d" % n) for n in regs))
    o.append("    uint32_t rs_ret[NT_DEPTH]; int rs_id[NT_DEPTH]; int sp = 0; uint32_t _t;")
    o.append("#define NT_WRITEBACK() do { %s } while (0)" % " ".join("ctx->gpr[%d] = r_%d;" % (n, n) for n in sorted(wr)))
    o.append("#define NT_RELOAD() do { %s } while (0)" % " ".join("r_%d = ctx->gpr[%d];" % (n, n) for n in regs))
    o.append("    goto L_%X;" % root)
    for b in body:
        o.append("    " + b)
    # the return dispatcher
    o.append("nt_ret:")
    o.append("    if (sp == 0) { NT_WRITEBACK(); if (_t != (ctx->drain_ret_pc & 0x3FFFCu)) { ctx->pc = _t; return 1; } return 0; }")
    o.append("    --sp;")
    o.append("    if (_t != rs_ret[sp]) { NT_WRITEBACK(); ctx->pc = _t; return 1; }")
    if calls:
        o.append("    switch (rs_id[sp]) {")
        for k, _, _ in calls:
            o.append("    case %d: goto R_%d;" % (k, k))
        o.append("    }")
    o.append("    NT_WRITEBACK(); ctx->pc = _t; return 1;")
    o.append("nt_ijump:")
    o.append("    NT_WRITEBACK(); ctx->pc = _t; return sp ? 3 : 1;")
    o.append("#undef NT_WRITEBACK")
    o.append("#undef NT_RELOAD")
    o.append("}")
    code = "\n".join(o)
    pure = not any(k in code for k in ("spu_wrch(", "spu_rdch(", "NT_RELOAD();"))
    return name, code, pure


def main():
    args = sys.argv[1:]
    src, out = args[0], args[1]
    limit = 20000
    roots = []
    rest = args[2:]
    while rest:
        a = rest.pop(0)
        if a == "--max-stmts":
            limit = int(rest.pop(0))
        else:
            roots.append(int(a, 16))
    text = open(src, encoding="utf-8").read().replace("\r\n", "\n")
    image, chunks = parse(text)
    if not roots:
        roots = sorted({int(a, 16) for a in re.findall(r"\w+_spu_func_([0-9A-F]{8})\(ctx\); spu_drain_call\(ctx, ", text)})
    cache, made, skipped = {}, [], 0
    for r in roots:
        t = tree(r, chunks, cache, limit)
        if t is None:
            skipped += 1
            continue
        made.append((r, t))
    tag = image[4:12]
    o = ["/* generated by scripts/spu_native_tree.py from the lift of %s -- game code, never commit */" % tag,
         '#include "%s/spu_recomp.h"' % src.replace("\\", "/").rsplit("/", 1)[0], '#include "spu_helpers.h"', "#include <stdio.h>", "#include <string.h>", "",
         "#define NT_DEPTH 256",
         "static inline u128 nt_rd(const uint8_t* ls, uint32_t a) { u128 v; a &= 0x3FFF0u; uint32_t w[4]; memcpy(w, ls + a, 16);",
         "    for (int i = 0; i < 4; i++) v._u32[i] = __builtin_bswap32(w[i]); return v; }",
         "static inline void nt_wr(uint8_t* ls, uint32_t a, u128 v) { a &= 0x3FFF0u; uint32_t w[4];",
         "    for (int i = 0; i < 4; i++) w[i] = __builtin_bswap32(v._u32[i]); memcpy(ls + a, w, 16); }",
         "#define NT_RD(a) nt_rd(ls, (a))",
         "#define NT_WR(a, v) nt_wr(ls, (a), (v))",
         "#define NT_PUSH(id, ret, to) do { if (sp >= NT_DEPTH) { NT_WRITEBACK(); ctx->pc = (to); return 3; } rs_id[sp] = (id); rs_ret[sp] = (ret); sp++; } while (0)",
         "#define NT_RET(n) do { _t = r_##n._u32[0] & 0x3FFFCu; goto nt_ret; } while (0)",
         ""]
    names = []
    for r, (order, inl) in made:
        n, code, pure = emit(image, r, order, inl, cache)
        names.append((r, n, pure))
        o.append("void %s_spu_func_%08X(spu_context*);" % (image, r))
        o.append(code)
        o.append("")
    o.append("typedef struct { void (*lifted)(spu_context*); int (*native)(spu_context*); unsigned addr; int pure; } hs_nt_entry;")
    o.append("void hs_nt_register(const hs_nt_entry* table, int n, const char* image);")
    o.append("static const hs_nt_entry k_table[] = {")
    for r, n, pure in names:
        o.append("    { %s_spu_func_%08X, %s, 0x%Xu, %d }," % (image, r, n, r, int(pure)))
    o.append("    { 0, 0, 0, 0 } };")
    o.append("#if defined(_MSC_VER) && !defined(__clang__)")
    o.append("#error needs clang")
    o.append("#endif")
    o.append("__attribute__((constructor)) static void nt_reg_%s(void) { hs_nt_register(k_table, %d, \"%s\"); }" % (tag, len(names), tag))
    open(out, "w", encoding="utf-8").write("\n".join(o) + "\n")
    print("native trees: %d of %d roots in %s (%d pure; %d not compiled)" % (len(made), len(roots), tag, sum(p for _, _, p in names), skipped))


if __name__ == "__main__":
    main()
