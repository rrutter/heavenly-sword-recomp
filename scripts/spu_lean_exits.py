#!/usr/bin/env python3
"""Cheaper exits for register-promoted lifted SPU functions (after spu_promote_regs.py).

    spu_lean_exits.py <spu_recomp.c> [--out FILE] [--ab VAR]

spu_promote_regs.py keeps a function's SPU registers in C locals and, at every statement
that hands ctx to other code, writes ALL of them back to ctx->gpr and reloads ALL of them:

    { <store all>  if (ctx->gpr[2]._u32[0] == 0) { SPU_DIRECT(ctx, 0x6C58, fn); }  <load all> }

so a conditional branch out of the function stores ~40 registers even when it is not
taken, and a taken one stores registers this function never changed. PS5 line profile
(flight 151): 42% / 56% of the two renderer job modules' samples sit on such lines.

Three changes, none of which touches an SPU operation or its order:
  1. a conditional exit (`if (reg cmp const) { SPU_DIRECT | SPU_RET }`) tests the local
     and stores only inside the taken branch;
  2. a store writes only the registers assigned since ctx->gpr and the locals last agreed
     (function entry, or the reload after a statement that took ctx). The others hold in
     ctx->gpr exactly what the local holds;
  3. in a function without labels or multi-line blocks (the lifter's chunk functions) a
     register is loaded right before the first line that uses it, not at entry, so an
     early exit does not load what it never reads.
At every point where other code can see ctx->gpr (a call taking ctx, an exit) it holds
what it held before this pass.

--ab VAR   keep BOTH bodies: NAME__old and NAME__lean, and NAME becomes a thunk that picks
           by the run-time int VAR (0 old, 1 lean). A function whose only ctx-taking code is
           SPU_DIRECT also gets isolated copies of both bodies (the transfer returns to the
           trampoline instead of tail-calling), and with VAR >= 2 a sampled call runs lean
           and old from the same state and compares registers, pc and the whole local store
           (hs_lean_verify, port/ext/hs_lean.c).
Idempotent (marker). Generated game code: the output is never committed."""
import re
import sys

MARK_P = "/* spu_promote_regs */"
MARK = "/* spu_lean_exits */"
HEAD = re.compile(r"^(static )?void (\w+)\(spu_context\* ctx\) \{\s*$")
GPR = re.compile(r"ctx->gpr\[(\d+)\]")
ASSIGN = re.compile(r"\br_(\d+)\b((?:\._\w+)?(?:\[\d+\])*)\s*(?:[-+*/|&^%]|<<|>>)?=(?!=)")
REF = re.compile(r"\br_(\d+)\b")
LABEL = re.compile(r"^\s*(?:case\b[^:]*|default|[A-Za-z_]\w*)\s*:(?!:)")
CALL_CTX = re.compile(r"\b(\w+)\s*\(\s*ctx\s*[,)]")
SAFE_CALLS = {"spu_ls_read128", "spu_ls_write128", "spu_link", "SPU_DIRECT", "if", "while", "for", "switch", "return", "sizeof"}
EXIT = r"(SPU_DIRECT\(ctx, [^;{}]*\);|SPU_RET\(ctx\);)"

PRELUDE = r'''
%s
extern int %s;
extern unsigned hs_spu_lean_mask;
extern void hs_lean_verify(spu_context*, void (*)(spu_context*), void (*)(spu_context*), const char*);
#define SPU_DIRECT_ISO(ctx, PC, FN) do { (ctx)->pc = (uint32_t)(PC); g_spu_trampoline_fn = FN; return; } while (0)
#ifdef SPU_DIRECT_TAILCALLS
#  define SLX_GO(F) __attribute__((musttail)) return F(ctx)
#else
#  define SLX_GO(F) do { F(ctx); return; } while (0)
#endif
/* the check's sampling counter is ctx->lean_n (spu_context.h), not a thread-local: no TLS call on the hot path */
'''


def lean(body, st):
    """body: the lines of one promoted function (without head and closing brace). Returns the lean lines or None."""
    k = next((i for i, ln in enumerate(body[:3]) if MARK_P in ln), None)
    if k is None:
        return None
    prefix, body = body[:k], body[k:]          # a hook line before the declaration stays as it is
    regs = [int(n) for n in re.findall(r"\br_(\d+) = ctx->gpr\[\d+\]", body[0])]
    if not regs:
        return None
    store = " ".join("ctx->gpr[%d] = r_%d;" % (n, n) for n in regs)
    load = " ".join("r_%d = ctx->gpr[%d];" % (n, n) for n in regs)
    rest = body[1:]
    plain = [ln.replace(store, " ").replace(load, " ") for ln in rest]
    w_all = set()
    for ln in plain:
        w_all.update(int(m.group(1)) for m in ASSIGN.finditer(ln))
    has_label = any(LABEL.match(ln) for ln in rest)
    balanced = all(ln.count("{") == ln.count("}") and not ln.lstrip().startswith("#") for ln in rest)
    mode = "complex" if not balanced else ("labelled" if has_label else "straight")
    st[mode] += 1
    lazy = mode == "straight"
    regset = set(regs)

    def sub_store(d):
        return " ".join("ctx->gpr[%d] = r_%d;" % (n, n) for n in regs if n in d)

    a_shape = re.compile(r"^\{ " + re.escape(store) + r" if \(([^{};]*)\) \{ " + EXIT + r" \} " + re.escape(load) + r" \}$")
    out = []
    dirty = set() if mode != "complex" else set(w_all)
    loaded = set()
    for ln, pl in zip(rest, plain):
        nl = "\r\n" if ln.endswith("\r\n") else "\n"
        s = ln.strip()
        ind = ln[:len(ln) - len(ln.lstrip())]
        if mode == "labelled" and LABEL.match(ln):
            dirty = set(w_all)
        new, reset = ln, False
        ss = sub_store(dirty)
        if store in ln:
            m = a_shape.match(s)
            if m and "ctx" not in GPR.sub("", m.group(1)) and "SPU_" not in m.group(1):
                cond = GPR.sub(lambda g: "r_%s" % g.group(1), m.group(1))
                # the registers the test reads must be this function's locals
                if all(int(n) in regset for n in GPR.findall(m.group(1))):
                    # assignments earlier on this line: none (the shape has none); the store is what is dirty now
                    new = "%sif (%s) { %s %s }%s" % (ind, cond, ss, m.group(2), nl)
                    st["sunk"] += 1
                else:
                    m = None
            if not m:
                wrapped = s.startswith("{ " + store) and s.endswith(load + " }")
                # a statement between the store and the load may assign locals? No: it works on ctx->gpr.
                new = ln.replace(store, ss if ss else "/* nothing to store */")
                if wrapped:
                    if re.match(r"^\{ " + re.escape(store) + r" \{ SPU_DIRECT\(ctx, [^;{}]*\); \} " + re.escape(load) + r" \}$", s):
                        new = new.replace(" " + load, "")          # never falls through
                    else:
                        reset = mode != "complex"
            st["stores_before"] += len(regs); st["stores_after"] += len(regset & dirty)
        # what this line reads and writes as locals (outside the store / load lists)
        npl = pl
        if store in ln:
            npl = new.replace(load, " ")
            if ss:
                npl = npl.replace(ss, " ")
        refs = [int(n) for n in REF.findall(npl)]
        asg = [(int(m.group(1)), m.group(2)) for m in ASSIGN.finditer(npl)]
        if lazy:
            need = []
            full = re.match(r"^r_(\d+) = ([^;]*);\s*(/\*.*\*/;?)?$", s)
            for n in refs:
                if n in loaded or n in need or n not in regset:
                    continue
                if full and int(full.group(1)) == n and not re.search(r"\br_%d\b" % n, full.group(2)):
                    continue                      # a plain whole-register assignment: no load needed
                need.append(n)
            if need:
                out.append("%s%s%s" % (ind, " ".join("r_%d = ctx->gpr[%d];" % (n, n) for n in need), nl))
                st["lazy_loads"] += len(need)
            loaded.update(need)
            if full:
                loaded.add(int(full.group(1)))
        out.append(new)
        if reset:
            dirty = set()
            loaded = set(regs)
        dirty.update(n for n, _ in asg)
    if lazy:
        decl = "    " + MARK_P + " " + MARK + " u128 " + ", ".join("r_%d" % n for n in regs) + ";" + ("\r\n" if body[0].endswith("\r\n") else "\n")
    else:
        decl = body[0].replace(MARK_P, MARK_P + " " + MARK)
    return prefix + [decl] + out


def pure(body):
    """only SPU_DIRECT (and the pure helpers) take ctx: the body can run twice from the same state"""
    for ln in body:
        for m in CALL_CTX.finditer(ln):
            if m.group(1) not in SAFE_CALLS and not m.group(1).startswith(("spu_ls_read", "spu_ls_write")):
                return False
        if re.search(r"\b(SPU_RET|spu_stop|spu_halt|fprintf|spu_indirect_branch\s*\()", ln.replace("g_spu_trampoline_fn = spu_indirect_branch", "")):
            return False
        if "static " in ln:
            return False
    return True


def main():
    args = sys.argv[1:]
    out_path, ab = None, None
    if "--out" in args:
        i = args.index("--out"); out_path = args[i + 1]; del args[i:i + 2]
    if "--ab" in args:
        i = args.index("--ab"); ab = args[i + 1]; del args[i:i + 2]
    if len(args) != 1:
        sys.exit(__doc__)
    path = args[0]
    src = open(path, newline="", encoding="utf-8").read()
    if MARK in src:
        if out_path and out_path != path:
            open(out_path, "w", newline="", encoding="utf-8").write(src)
        print("%s: already lean" % path)
        return
    nl = "\r\n" if "\r\n" in src[:4096] else "\n"
    lines = src.splitlines(keepends=True)
    st = {k: 0 for k in ("straight", "labelled", "complex", "sunk", "stores_before", "stores_after", "lazy_loads", "funcs", "pure")}
    out, i = [], 0
    last_inc = max((k for k, ln in enumerate(lines[:200]) if ln.startswith("#include")), default=-1)
    while i < len(lines):
        m = HEAD.match(lines[i])
        if not m:
            out.append(lines[i])
            if i == last_inc and ab:
                out.append((PRELUDE % (MARK, ab)).replace("\n", nl))
            i += 1
            continue
        j = i + 1
        while not lines[j].startswith("}"):
            j += 1
        body = lines[i + 1:j]
        new = lean(body, st)
        if new is None:
            out.extend(lines[i:j + 1]); i = j + 1
            continue
        st["funcs"] += 1
        name, static = m.group(2), m.group(1) or ""
        if not ab:
            out.append(lines[i]); out.extend(new); out.append(lines[j])
        else:
            close = lines[j]
            out.append("static void %s__old(spu_context* ctx) {%s" % (name, nl)); out.extend(body); out.append("}" + nl)
            out.append("static void %s__lean(spu_context* ctx) {%s" % (name, nl)); out.extend(new); out.append("}" + nl)
            chk = ""
            if pure(body):
                st["pure"] += 1
                out.append("static void %s__old_iso(spu_context* ctx) {%s" % (name, nl))
                out.extend(ln.replace("SPU_DIRECT(", "SPU_DIRECT_ISO(") for ln in body); out.append("}" + nl)
                out.append("static void %s__lean_iso(spu_context* ctx) {%s" % (name, nl))
                out.extend(ln.replace("SPU_DIRECT(", "SPU_DIRECT_ISO(") for ln in new); out.append("}" + nl)
                chk = ("    if (__builtin_expect(m > 1, 0) && !(++ctx->lean_n & hs_spu_lean_mask)) { hs_lean_verify(ctx, %s__lean_iso, %s__old_iso, \"%s\"); return; }%s"
                       % (name, name, name, nl))
            out.append("%svoid %s(spu_context* ctx) {%s    const int m = %s;%s%s    if (m) SLX_GO(%s__lean);%s    SLX_GO(%s__old);%s"
                       % (static, name, nl, ab, nl, chk, name, nl, name, nl))
            out.append(close)
        i = j + 1
    if not ab:
        out.insert(0, MARK + nl)
    open(out_path or path, "w", newline="", encoding="utf-8").write("".join(out))
    print("%s: %d promoted functions made lean (%d straight, %d with labels, %d complex); %d conditional exits store only when taken; "
          "registers written at an exit %d -> %d; %d loads moved to first use%s"
          % (out_path or path, st["funcs"], st["straight"], st["labelled"], st["complex"], st["sunk"], st["stores_before"],
             st["stores_after"], st["lazy_loads"], ("; both bodies kept (switch %s), %d functions with a side-by-side check" % (ab, st["pure"])) if ab else ""))


if __name__ == "__main__":
    main()
