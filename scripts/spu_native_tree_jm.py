#!/usr/bin/env python3
"""Native call trees for WWS job modules (the job-module variant of spu_native_tree.py).

    spu_native_tree_jm.py <spu_recomp.c> <out.c> [--against <module's spu_recomp.c>] [--count N]
                          [--fast ADDR=MACRO ...] [--include FILE ...] ADDR [ADDR ...]

Input: the PLAIN lift of one job module (scripts/lift_jobmods.sh <dir>; one C
function per chunk, before spu_promote_regs.py). For each root ADDR it writes
ONE native C function `nt_<image>_<ADDR>` holding the root and every function
it calls directly, exactly as spu_native_tree.py does for the Havok images:
registers are C locals, branches are gotos, a direct call pushes its return
point on a small return stack, local store is used in place, and every
instruction is the lifter's own statement (same helper, same operands, same
order), so the results are bit-identical to the lifted module's.

What a job-module lift (--merge-chunks --const-bi) has on top of the Havok
images, and how it is carried over:

  * `bid` / `bie` to a known address (the job manager's "interrupts off around
    a service call" idiom): the interrupt-enable assignment stays, the branch
    is a goto under the lift's own SPU_CONST_BI_OK test;
  * the pending-interrupt check at every branch target: kept (NT_INTCHK), and
    it leaves the tree like any other bail;
  * indirect calls (the job manager's services) and channels: host calls with
    the registers written back and reloaded around them, as in the lift.

Leaving the tree (a bail) is always finished by the LIFTED module, never by
the SPU interpreter (whose exact float rounding differs from the job modules'
fast floats): in the root's own code the function returns 1 with ctx->pc set
and the caller's drain goes on in the lift; inside an inlined callee the tree
runs the lift from that pc up to the callee's return (what the lifted call
does itself) and then continues natively at the return point.

Returns of a tree: 0 = the root returned; 1 = left in the root's own code
(ctx->pc = where the lift goes on); 2 = stop / halt assert; 3 = the return
stack overflowed (never expected; the dispatcher treats it as fatal).

--count N writes a PROFILING variant instead (block counters, dumped per thread
after N runs of the root, block list in <out.c>.blocks.txt): for a PC side build only.

--fast ADDR=MACRO gives an inlined callee a hand-written version: at every call of
ADDR the tree first tries `MACRO()` (from an --include'd header, written in the tree's
own names: ls, r_N, NT_RD, NT_WR) when the run-time switch hs_jobnt_fast is on; 1 = the
call is done, 0 = the translated function runs as before. A hand-written version only
keeps what the SPU ABI lets a caller use (not the callee's dead stack frame, not the
scratch registers), so such a tree is checked at the root's interface
(HS_CLIP_NATIVE=4), not on every register.

--cases ROOT=A,B,... names the targets of a jump table in ROOT's own code (read them from the
module's bytes, never guess them: a chunk no branch reaches is not always a case). Their chunks
become part of ROOT's body and an indirect jump made in ROOT's own frame to one of them stays in
the tree; any other target leaves the tree as before. First user: army2's per-soldier function
0x66C8, a 17-way switch on the soldier's state (table at 0x6A40).
--cases F=A,B,... with F a callee the tree runs inline does the same for F's jump table: the cases
become part of F's body, and a computed jump made anywhere inside an inlined callee to one of them
stays in the tree (batch render job: 0x7A98, 0x54C0, 0x42F0).

--dead leaves out the statements between an unconditional computed jump and the next label. The
lift decodes a jump table's words as instructions behind the jump; where they decode to something
the generator cannot translate, the whole function would otherwise stay lifted (0x42F0's table).

--loops FN puts a fast-forward helper (port/ext/hs_nt_loops.h) at the head of every copy loop of the
three plain kinds (sixteen bytes a turn: aligned, aligned counting to zero, unaligned through a
shuffle). The helper does all turns but the last when FN() returns 1 and the loop's own code makes the
last, so the registers come out as before; see the header for its conditions.

--memo ROOT=A[,B...] remembers the result of a PURE loop: chunk A must be one block of register-only
statements that ends in a branch back to itself (no memory, no channel, no call), so the registers it
leaves are a function of the registers it reads on arrival and of nothing else. The tree keeps, per
thread and per jump into the chunk, the last arrival state and the state the loop left; the same
arrival state again takes the remembered result instead of running the loop. Bit-identical by
construction (all four lanes of every register the loop writes). First user: army2's bit-by-bit
divide at 0x7A58, run once per neighbour with the same dividend and the constant divisor 13.

--against names the (promoted) module the tree will be linked into; the run
fails unless both are the same lift (the same set of functions).

The roots are external functions; the hook that scripts/spu_jobnt_hooks.py
puts at the top of the lifted root passes them to hs_jobnt_hook
(port/ext/hs_jobnt.c). The output is generated game code: never commit it.
"""
import importlib.util
import os
import re
import sys

_here = os.path.dirname(os.path.abspath(__file__))
_spec = importlib.util.spec_from_file_location("spu_native_tree", os.path.join(_here, "spu_native_tree.py"))
nt = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(nt)

INTCHK = re.compile(r"^if \(ctx->int_enable && \(ctx->event_status & ctx->event_mask\)\) \{ ctx->pc = 0x([0-9A-F]+); "
                    r"g_spu_trampoline_fn = \w+; return; \}$")
CBI_GOTO = re.compile(r"^ctx->int_enable = ([01]); if \(SPU_CONST_BI_OK\(ctx\)\) \{ goto loc_([0-9A-F]+); \}$")
CBI_DIRECT = re.compile(r"^ctx->int_enable = ([01]); if \(SPU_CONST_BI_OK\(ctx\)\) \{ SPU_DIRECT\(ctx, 0x([0-9A-F]+), \w+\); \}$")
CBI_FALL = re.compile(r"^ctx->int_enable = ([01]); ctx->pc = ctx->gpr\[(\d+)\]\._u32\[0\]; "
                      r"g_spu_trampoline_fn = spu_indirect_branch; return;$")
CBI_INT = re.compile(r"^if \(SPU_CONST_BI_OK\(ctx\) && !\(ctx->int_enable && \(ctx->event_status & ctx->event_mask\)\)\) "
                     r"\{ ctx->int_enable = ([01]); SPU_DIRECT\(ctx, 0x([0-9A-F]+), \w+\); \}$")
LINKDIRECT = re.compile(r"^ctx->gpr\[(\d+)\] = spu_link\(0x([0-9A-F]+)\); \{ SPU_DIRECT\(ctx, 0x([0-9A-F]+), \w+\); \}$")
IEPREFIX = re.compile(r"^(ctx->int_enable = [01];) (.+)$")
# a stop with any code (army2 has `stop 0x3E00`; the Havok images only ever had 0x3FFF): leaves the tree like the known one
STOPANY = re.compile(r"^(ctx->stop_code = 0x[0-9A-F]+u; ctx->status = SPU_STATUS_STOPPED_BY_STOP; spu_stop\(ctx\);) return;$")

_v1_translate = nt.translate


def translate(chunk_addr, body):
    """as spu_native_tree.translate, plus the job-module forms; no function is kept out of a
    tree for an indirect jump (a bail inside a callee is finished by the lift, see the header)"""
    out, succ, calls, regs = [], [], [], {0}
    dead = False
    for s in body:
        if DEAD:
            # --dead: what stands between an unconditional computed jump and the next label is never run
            # (the lift decodes a jump table's words as instructions and "falls into" them)
            if nt.LABEL.match(s):
                dead = False
            elif dead:
                continue
            elif nt.IJUMP.match(s) or CBI_FALL.match(s):
                dead = True
        regs.update(int(n) for n in nt.GPR.findall(s))
        m = INTCHK.match(s)
        if m:
            out.append("NT_INTCHK(0x%Xu);" % int(m.group(1), 16)); continue
        m = CBI_GOTO.match(s)
        if m:
            out.append("ctx->int_enable = %s; if (SPU_CONST_BI_OK(ctx)) goto L_%X;" % (m.group(1), int(m.group(2), 16))); continue
        m = CBI_DIRECT.match(s)
        if m:
            a = int(m.group(2), 16); succ.append(a)
            out.append("ctx->int_enable = %s; if (SPU_CONST_BI_OK(ctx)) goto L_%X;" % (m.group(1), a)); continue
        m = CBI_FALL.match(s)
        if m:
            out.append("{ ctx->int_enable = %s; _t = r_%s._u32[0]; goto nt_ijump; }" % (m.group(1), m.group(2))); continue
        m = CBI_INT.match(s)
        if m:
            a = int(m.group(2), 16); succ.append(a)
            out.append("if (SPU_CONST_BI_OK(ctx) && !(ctx->int_enable && (ctx->event_status & ctx->event_mask))) "
                       "{ ctx->int_enable = %s; goto L_%X; }" % (m.group(1), a)); continue
        m = LINKDIRECT.match(s)
        if m:
            a = int(m.group(3), 16); succ.append(a)
            out.append("r_%s = spu_link(0x%s); goto L_%X;" % (m.group(1), m.group(2), a)); continue
        m = STOPANY.match(s)
        if m:
            out.append("{ NT_WRITEBACK(); %s return 2; }" % m.group(1)); continue
        pre = ""
        m = IEPREFIX.match(s)
        if m:
            pre, s = m.group(1) + " ", m.group(2)
        t = _v1_translate(chunk_addr, [s])
        if t is None:
            return None
        o1, s1, c1, r1, _ij = t
        if pre:
            o1 = [pre.strip()] + o1
        out.extend(o1); succ.extend(s1); calls.extend(c1); regs.update(r1)
    return out, succ, calls, regs, False


nt.translate = translate

CASES = {}         # function -> jump-table targets in its own code (--cases); the root, or a callee run inline
DEAD = False       # --dead: skip the statements behind an unconditional computed jump (see translate)
_v1_body = nt.body


def body(f, chunks, cache):
    order = _v1_body(f, chunks, cache)
    if order is None or f not in CASES:
        return order
    for c in CASES[f]:
        cb = _v1_body(c, chunks, cache)
        if cb is None:
            sys.exit("--cases %X: case 0x%X is no chunk the generator can translate" % (f, c))
        order.extend(a for a in cb if a not in order)
    return order


nt.body = body

MEMO = {}          # root -> chunks that are pure self-loops (--memo)
PURE = re.compile(r"^    r_(\d+) = spu_\w+\(([^;]*)\);$")
PUREARG = re.compile(r"^(?:r_(\d+)|-?\d+|0x[0-9A-Fa-f]+)$")


def memo_loop(code, root, a, k):
    lines = code.split("\n")
    # the loop's label: a chunk head ("L_A:; NT_INTCHK(A);", reached by jumps only) or a branch target
    # inside a chunk ("L_A:;" then the lift's own "NT_INTCHK(A);", also reached by falling into it)
    head = "    L_%X:; NT_INTCHK(0x%Xu);" % (a, a)
    fall = []
    if lines.count(head) == 1:
        hi = lines.index(head)
        head = [head]
    elif lines.count("    L_%X:;" % a) == 1 and lines[lines.index("    L_%X:;" % a) + 1] == "    NT_INTCHK(0x%Xu);" % a:
        hi = lines.index("    L_%X:;" % a) + 1
        head = lines[hi - 1:hi + 1]
        fall = ["    nt_m%X_%d_s = 0;" % (root, k)]
        lines[hi - 1:hi] = []          # the label line moves into the block below
        hi -= 1
    else:
        sys.exit("--memo %X: loop label not found" % a)
    ins, outs, j = [], [], hi + 1
    while True:
        m = PURE.match(lines[j])
        if not m:
            break
        for arg in m.group(2).split(","):
            ma = PUREARG.match(arg.strip())
            if not ma:
                sys.exit("--memo %X: not a register-only statement: %s" % (a, lines[j].strip()))
            if ma.group(1) and int(ma.group(1)) not in outs and int(ma.group(1)) not in ins:
                ins.append(int(ma.group(1)))
        if int(m.group(1)) not in outs:
            outs.append(int(m.group(1)))
        j += 1
    m = re.match(r"^    if \(r_(\d+)\._u32\[0\] [!=]= 0\) goto L_%X;$" % a, lines[j])
    if not m or j == hi + 1:
        sys.exit("--memo %X: the block does not end in a branch back to itself: %s" % (a, lines[j].strip()))
    if int(m.group(1)) not in outs and int(m.group(1)) not in ins:
        ins.append(int(m.group(1)))
    v = "nt_m%X_%d" % (root, k)
    eq = " && ".join("r_%d._u64[0] == %s_k[%s_s][%d]._u64[0] && r_%d._u64[1] == %s_k[%s_s][%d]._u64[1]" % (r, v, v, i, r, v, v, i)
                     for i, r in enumerate(ins))
    lines[j] = lines[j].replace("goto L_%X;" % a, "goto NTM_%X;" % a)
    block = (fall + head + [
              "    if (%s_ok[%s_s] && %s) { %s goto NTMD_%X; }" % (v, v, eq, " ".join("r_%d = %s_o[%s_s][%d];" % (r, v, v, i) for i, r in enumerate(outs)), a),
              "    " + " ".join("%s_k[%s_s][%d] = r_%d;" % (v, v, i, r) for i, r in enumerate(ins)),
              "    NTM_%X:;" % a]
             + lines[hi + 1:j + 1]
             + ["    %s %s_ok[%s_s] = 1;" % (" ".join("%s_o[%s_s][%d] = r_%d;" % (v, v, i, r) for i, r in enumerate(outs)), v, v),
                "    NTMD_%X:;" % a])
    # every jump into the chunk from outside it gets a slot of its own (the arrival state differs per site)
    pre, post, sites = lines[:hi], lines[j + 1:], [len(fall)]

    def slot(mm):
        sites[0] += 1
        return "{ %s_s = %d; goto L_%X; }" % (v, sites[0] - 1, a)
    jump = re.compile(r"(?<!: )goto L_%X;" % a)
    pre = [jump.sub(slot, ln) for ln in pre]
    post = [jump.sub(slot, ln) for ln in post]
    n = max(sites[0], 1)
    decl = ["#ifndef NT_MEMO_TLS", "#if defined(_MSC_VER)", "#  define NT_MEMO_TLS __declspec(thread)", "#else", "#  define NT_MEMO_TLS __thread", "#endif", "#endif"]
    decl += ["static NT_MEMO_TLS u128 %s_k[%d][%d], %s_o[%d][%d];" % (v, n, len(ins), v, n, len(outs)),
             "static NT_MEMO_TLS int %s_ok[%d], %s_s;" % (v, n, v)]
    print("root 0x%X: loop 0x%X remembered (%d statements; reads %s; writes %s; %d jump site(s) into it)"
          % (root, a, j - hi - 1, " ".join("$%d" % r for r in ins), " ".join("$%d" % r for r in outs), sites[0]))
    return "\n".join(decl + pre + block + post)


FAST = {}          # callee address -> call-site macro (--fast)
PRE = {}           # callee address -> name (--pre): <name>_need(ls, $3) ? <name>_exact(ctx) : the tree's own copy

BAIL_V1 = "    NT_WRITEBACK(); ctx->pc = _t; return sp ? 3 : 1;"


def emit(image, root, order, inl, cache):
    name, code, _pure = nt.emit(image, root, order, inl, cache)
    if BAIL_V1 not in code:
        sys.exit("spu_native_tree.py's bail epilogue changed: update spu_native_tree_jm.py")
    # the pending-interrupt check of a branch to another chunk (the lift's SPU_DIRECT makes it;
    # a chunk's own copy starts without one). Not at a function's entry: a call makes none.
    for a in order:
        if a == root or a in inl:
            continue
        head = "    L_%X:;\n" % a
        if code.count(head) != 1:
            sys.exit("chunk head L_%X found %d times" % (a, code.count(head)))
        code = code.replace(head, "    L_%X:; NT_INTCHK(0x%Xu);\n" % (a, a))
    ids = [int(k) for k in re.findall(r"^    case (\d+): goto R_\d+;$", code, re.M)]
    bail = ["    NT_WRITEBACK(); ctx->pc = _t;",
            "    if (sp == 0) return 1;",
            "    /* inside an inlined callee: the lift runs it to its return, as the lifted call does */",
            "    { int32_t _si = (int32_t)ctx->image_id; uint32_t _dr = ctx->drain_ret_pc; ctx->drain_ret_pc = rs_ret[sp - 1];",
            "      ctx->host_depth++; g_spu_trampoline_fn = spu_indirect_branch; spu_drain_call(ctx, rs_ret[sp - 1]);",
            "      ctx->host_depth--; ctx->drain_ret_pc = _dr; spu_img_restore(ctx, _si); hs_jobnt_callee_bail(ctx, _t); }",
            "    NT_RELOAD(); --sp;"]
    if ids:
        bail.append("    switch (rs_id[sp]) {")
        bail.extend("    case %d: goto R_%d;" % (k, k) for k in ids)
        bail.append("    }")
    bail.append("    __builtin_trap();")
    code = code.replace(BAIL_V1, "\n".join(bail))
    inl_cases = sorted(set(c for f in CASES if f in inl and f != root for c in CASES[f]))
    if root in CASES or inl_cases:
        # only a real indirect jump goes through the switch: a pending-interrupt bail (NT_INTCHK) must leave
        code, n = re.subn(r"\{ _t = r_(\d+)\._u32\[0\]; goto nt_ijump; \}", r"{ _t = r_\1._u32[0]; goto nt_icase; }", code)
        if not n or code.count("nt_ijump:\n") != 1:
            sys.exit("--cases %X: no indirect jump found in the tree" % root)
        sw = ["nt_icase:"]
        if root in CASES:
            sw.append("    if (sp == 0) switch (_t & 0x3FFFFu) {")
            for c in sorted(set(CASES[root])):
                if "    L_%X:;" % c not in code:
                    sys.exit("--cases %X: case 0x%X has no label" % (root, c))
                sw.append("    case 0x%Xu: goto L_%X;" % (c, c))
            sw.append("    }")
            print("root 0x%X: %d jump-table cases stay in the tree (%d indirect jump site(s))" % (root, len(set(CASES[root])), n))
        if inl_cases:
            # a callee run inline: the code at a case's address is in this function whatever the depth,
            # and the return stack is the callee's own, so going to its label is what the jump does
            sw.append("    if (sp != 0) switch (_t & 0x3FFFFu) {")
            for c in inl_cases:
                if "    L_%X:;" % c not in code:
                    sys.exit("--cases (callee): case 0x%X has no label" % c)
                sw.append("    case 0x%Xu: goto L_%X;" % (c, c))
            sw.append("    }")
            print("root 0x%X: %d jump-table cases of inlined callees stay in the tree (%s)"
                  % (root, len(inl_cases), " ".join("%X" % f for f in sorted(CASES) if f in inl and f != root)))
        code = code.replace("nt_ijump:\n", "\n".join(sw) + "\nnt_ijump:\n")
    code = code.replace("static int %s(spu_context* ctx)" % name, "int %s(spu_context* ctx)" % name, 1)
    for k, a in enumerate(MEMO.get(root, [])):
        code = memo_loop(code, root, a, k)
    for a, macro in sorted(FAST.items()):
        if a not in inl:
            sys.exit("--fast %X: not an inlined callee of root 0x%X" % (a, root))
        call = re.compile(r"NT_PUSH\((\d+), 0x([0-9A-F]+)u, 0x%Xu\); goto L_%X; R_(\d+):;" % (a, a))
        code, n = call.subn(lambda m: "if (!(hs_jobnt_fast && %s())) { NT_PUSH(%s, 0x%su, 0x%Xu); goto L_%X; } R_%s:;"
                            % (macro, m.group(1), m.group(2), a, a, m.group(3)), code)
        if not n:
            sys.exit("--fast %X: no call site found" % a)
        print("fast path %s at %d call site(s) of 0x%X" % (macro, n, a))
    for a, fn in sorted(PRE.items()):
        if a not in inl:
            sys.exit("--pre %X: not an inlined callee of root 0x%X" % (a, root))
        call = re.compile(r"NT_PUSH\((\d+), 0x([0-9A-F]+)u, 0x%Xu\); goto L_%X; R_(\d+):;" % (a, a))
        code, n = call.subn(lambda m: "if (__builtin_expect(%s_need(ls, r_3._u32[0]), 0)) { NT_WRITEBACK(); %s_exact(ctx); NT_RELOAD(); } "
                                      "else { NT_PUSH(%s, 0x%su, 0x%Xu); goto L_%X; } R_%s:;"
                            % (fn, fn, m.group(1), m.group(2), a, a, m.group(3)), code)
        if not n:
            sys.exit("--pre %X: no call site found" % a)
        print("pre-check %s at %d call site(s) of 0x%X" % (fn, n, a))
    return name, code


LOOPS = None       # --loops FN: copy loops get a fast-forward helper (port/ext/hs_nt_loops.h), asked through FN()
_LH = r"^    L_(?P<a>[0-9A-F]+):;(?: |\n    )NT_INTCHK\(0x(?P=a)u\);\n"
_R = lambda n: r"(?P<%s>r_\d+)" % n
LOOP_COPY = re.compile(
    "(?P<head>" + _LH + ")"
    r"    " + _R("n") + r" = spu_ai\((?P=n), -16\);\n"
    r"    " + _R("t") + r" = NT_RD\(" + _R("s") + r"\._u32\[0\] \+ 0x0\);\n"
    r"    (?P=s) = spu_ai\((?P=s), 16\);\n"
    r"(?:    " + _R("f") + r" = spu_clgti\((?P=n), 15\);\n)?"
    r"    NT_WR\(" + _R("d") + r"\._u32\[0\] \+ 0x0, (?P=t)\);\n"
    r"    (?P=d) = spu_ai\((?P=d), 16\);\n"
    r"    if \((?P<c>r_\d+)\._u32\[0\] != 0\) goto L_(?P=a);\n", re.M)
LOOP_COPYU = re.compile(
    "(?P<head>" + _LH + ")"
    r"    " + _R("n") + r" = spu_ai\((?P=n), -16\);\n"
    r"    " + _R("t") + r" = NT_RD\(" + _R("s") + r"\._u32\[0\] \+ 0x0\);\n"
    r"    (?P=s) = spu_ai\((?P=s), 16\);\n"
    r"    " + _R("f") + r" = spu_clgti\((?P=n), 15\);\n"
    r"    " + _R("u") + r" = NT_RD\((?P=s)\._u32\[0\] \+ 0x0\);\n"
    r"    (?P=t) = spu_shufb\((?P=t), (?P=u), " + _R("m") + r"\);\n"
    r"    NT_WR\(" + _R("d") + r"\._u32\[0\] \+ 0x0, (?P=t)\);\n"
    r"    (?P=d) = spu_ai\((?P=d), 16\);\n"
    r"    if \((?P=f)\._u32\[0\] != 0\) goto L_(?P=a);\n", re.M)


def add_loops(code, root, fn):
    """--loops: the helper call goes right behind the loop's head, so every way into the loop meets it; on
    the last turn (which the loop always makes itself) it finds fewer than two turns left and does nothing."""
    found = []

    def copy(m):
        g = m.groupdict()
        regs = [g["n"], g["t"], g["s"], g["d"]] + ([g["f"]] if g["f"] else [])
        if len(set(regs)) != len(regs):
            return m.group(0)
        if g["f"]:
            if g["c"] != g["f"]:
                return m.group(0)
            zero = 0
        else:
            if g["c"] != g["n"]:
                return m.group(0)
            zero = 1
        found.append("%s %s" % (g["a"], "to zero" if zero else "aligned"))
        return m.group("head") + "    if (nt_loops) nt_ff_copy16(ls, ctx, &%s, &%s, &%s, %d);\n" % (g["n"], g["s"], g["d"], zero) \
            + m.group(0)[len(m.group("head")):]

    def copyu(m):
        g = m.groupdict()
        regs = [g["n"], g["t"], g["s"], g["d"], g["f"], g["u"], g["m"]]
        if len(set(regs)) != len(regs):
            return m.group(0)
        found.append("%s unaligned" % g["a"])
        return m.group("head") + "    if (nt_loops) nt_ff_copy16u(ls, ctx, &%s, &%s, &%s, %s);\n" % (g["n"], g["s"], g["d"], g["m"]) \
            + m.group(0)[len(m.group("head")):]

    code = LOOP_COPY.sub(copy, code)
    code = LOOP_COPYU.sub(copyu, code)
    if not found:
        sys.exit("--loops: no copy loop found in the tree of root 0x%X" % root)
    top = "    uint8_t* const ls = ctx->ls;\n"
    if code.count(top) != 1:
        sys.exit("--loops: the tree's first line changed")
    code = code.replace(top, top + "    const int nt_loops = %s();\n" % fn)
    print("root 0x%X: %d copy loops fast-forwarded when %s() says so: %s" % (root, len(found), fn, ", ".join(found)))
    return code


def add_counters(code, root, dump_at, blocks_path):
    """--count: a profiling variant. A per-thread counter at the start of every straight-line
    block; when a thread has run the root dump_at times it prints its counters ([nt-cnt] id
    count). <out>.blocks.txt lists each block: id, the label it follows, its statements' ops."""
    lines = code.split("\n")
    a = lines.index("    goto L_%X;" % root) + 1
    z = lines.index("nt_ret:")
    out, blocks, cur, label, start = lines[:a], [], None, "L_%X" % root, True
    for ln in lines[a:z]:
        m = re.match(r"^    L_([0-9A-F]+):;", ln)
        if m:
            label = "L_" + m.group(1)
            out.append(ln)
            start = True
            continue
        st = ln.strip()
        if not st or st.startswith("/*"):
            out.append(ln)
            continue
        if start:
            cur = [label, []]
            blocks.append(cur)
            out.append("    NT_CNT(%d);" % (len(blocks) - 1))
            start = False
        ops = re.findall(r"\b(spu_[a-z0-9_]+|NT_RD|NT_WR|NT_RET|NT_PUSH)\(", st)
        if st.startswith("if (") and "goto" in st:
            ops.append("br_cond")
        elif st.startswith("goto"):
            ops.append("br")
        if "NT_INTCHK" not in st:
            cur[1].append("+".join(ops) or "other")
        out.append(ln)
        if "goto" in st or "NT_RET" in st or re.search(r" R_\d+:;$", st):
            start = True
    with open(blocks_path, "w", encoding="utf-8", newline="\n") as f:
        for i, (lab, ops) in enumerate(blocks):
            f.write("%d %s %d %s\n" % (i, lab, len(ops), " ".join(ops)))
    n = len(blocks)
    pre = ["#if defined(_MSC_VER)", "#  define NT_TLS __declspec(thread)", "#else", "#  define NT_TLS __thread", "#endif",
           "static NT_TLS unsigned long long nt_cnt[%d];" % n,
           "static void nt_dump(void) { for (int i = 0; i < %d; i++) if (nt_cnt[i]) fprintf(stderr, \"[nt-cnt] %%d %%llu\\n\", i, nt_cnt[i]); }" % n,
           "#define NT_CNT(i) do { if (++nt_cnt[i] == %dull && (i) == 0) nt_dump(); } while (0)" % dump_at, ""]
    return "\n".join(pre) + "\n".join(out + lines[z:]), n


def main():
    args = sys.argv[1:]
    if len(args) < 3:
        sys.exit(__doc__)
    src, out = args[0], args[1]
    count = 0
    if "--count" in args:
        i = args.index("--count")
        count = int(args[i + 1])
        del args[i:i + 2]
    against = None
    if "--against" in args:
        i = args.index("--against")
        against = args[i + 1]
        del args[i:i + 2]
    includes = []
    while "--fast" in args:
        i = args.index("--fast")
        a, macro = args[i + 1].split("=")
        FAST[int(a, 16)] = macro
        del args[i:i + 2]
    if "--loops" in args:
        i = args.index("--loops")
        globals()["LOOPS"] = args[i + 1]
        del args[i:i + 2]
    if "--dead" in args:
        args.remove("--dead")
        globals()["DEAD"] = True
    while "--cases" in args:
        i = args.index("--cases")
        a, lst = args[i + 1].split("=")
        CASES[int(a, 16)] = [int(x, 16) for x in lst.split(",")]
        del args[i:i + 2]
    while "--memo" in args:
        i = args.index("--memo")
        a, lst = args[i + 1].split("=")
        MEMO[int(a, 16)] = [int(x, 16) for x in lst.split(",")]
        del args[i:i + 2]
    while "--pre" in args:
        i = args.index("--pre")
        a, fn = args[i + 1].split("=")
        PRE[int(a, 16)] = fn
        del args[i:i + 2]
    while "--include" in args:
        i = args.index("--include")
        includes.append(args[i + 1])
        del args[i:i + 2]
    roots = [int(a, 16) for a in args[2:]]
    text = open(src, encoding="utf-8").read().replace("\r\n", "\n")
    image, chunks = nt.parse(text)
    if against:
        # the module the tree will be linked into must be the same lift (the same functions)
        heads = set(int(a, 16) for a in re.findall(r"^(?:static )?void %s_spu_func_([0-9A-F]{8})\(spu_context\* ctx\) \{" % re.escape(image),
                                                   open(against, encoding="utf-8").read(), re.M))
        if heads != set(chunks):
            sys.exit("%s is not the same lift as %s: %d vs %d functions, %d differ"
                     % (against, src, len(heads), len(chunks), len(heads ^ set(chunks))))
    cache, made = {}, []
    for r in roots:
        t = nt.tree(r, chunks, cache, 1000000)
        if t is None:
            sys.exit("root 0x%X of %s: a statement the generator does not know (or the root is no chunk)" % (r, image))
        made.append((r, t))
    tag = image[4:12] if image.startswith("spu_") else image.split("_")[1][:8]
    o = ["/* generated by scripts/spu_native_tree_jm.py from the plain lift of %s -- game code, never commit */" % image,
         '#include "spu_recomp.h"', '#include "spu_helpers.h"', "#include <stdio.h>", "#include <string.h>", "",
         "void hs_jobnt_callee_bail(spu_context* ctx, uint32_t pc);",
         "#define NT_DEPTH 256",
         "static inline u128 nt_rd(const uint8_t* ls, uint32_t a) { u128 v; a &= 0x3FFF0u; uint32_t w[4]; memcpy(w, ls + a, 16);",
         "    for (int i = 0; i < 4; i++) v._u32[i] = __builtin_bswap32(w[i]); return v; }",
         "static inline void nt_wr(uint8_t* ls, uint32_t a, u128 v) { a &= 0x3FFF0u; uint32_t w[4];",
         "    for (int i = 0; i < 4; i++) w[i] = __builtin_bswap32(v._u32[i]); memcpy(ls + a, w, 16); }",
         "#define NT_RD(a) nt_rd(ls, (a))",
         "#define NT_WR(a, v) nt_wr(ls, (a), (v))",
         "#define NT_PUSH(id, ret, to) do { if (sp >= NT_DEPTH) { NT_WRITEBACK(); ctx->pc = (to); return 3; } rs_id[sp] = (id); rs_ret[sp] = (ret); sp++; } while (0)",
         "#define NT_RET(n) do { _t = r_##n._u32[0] & 0x3FFFCu; goto nt_ret; } while (0)",
         "#define NT_INTCHK(a) do { if (__builtin_expect(ctx->int_enable && (ctx->event_status & ctx->event_mask), 0)) { _t = (a); goto nt_ijump; } } while (0)",
         ""]
    if FAST:
        o.append("extern int hs_jobnt_fast;      /* port/ext/hs_jobnt.c: 1 = use the hand-written callees */")
    o.extend('#include "%s"' % f for f in includes)
    if FAST or includes:
        o.append("")
    if LOOPS:
        o.extend(['#include "hs_nt_loops.h"', "int %s(void);        /* 1 = fast-forward the copy loops */" % LOOPS, ""])
    names = []
    for r, (order, inl) in made:
        # the tree's own name is by image tag: make it unique per module
        n, code = emit("spu_" + tag, r, order, inl, cache)
        if LOOPS:
            code = add_loops(code, r, LOOPS)
        if count:
            code, nb = add_counters(code, r, count, out + ".blocks.txt")
            print("counting variant: %d blocks, each thread dumps after %d runs of the root (never fly this)" % (nb, count))
        names.append((r, n, len(order), sorted(inl), code.count("NT_RELOAD();")))
        o.append(code)
        o.append("")
    open(out, "w", encoding="utf-8", newline="\n").write("\n".join(o) + "\n")
    for r, n, k, inl, hc in names:
        print("%s: root 0x%X -> %s (%d chunks; inlined %s; %d host calls / channel reads)"
              % (image, r, n, k, " ".join("%X" % a for a in inl) or "-", hc - 2))


if __name__ == "__main__":
    main()
