#!/usr/bin/env python3
"""Put the replay prefetch points into the lifted list walks.

    replay_points.py <recompiled dir> [--check | --undo]

For each site below, calls to hs_rs / hs_rp / hs_rn (port/ext/hs_replay.h, inlined;
hs_replay.cpp) are inserted next to given lines of one lifted function. The calls read registers and
issue prefetches; they change nothing the lifted code reads or writes.

A site names the function and a list of edits. An edit is
    (label, line, where, text)
label: the walk's loop label the search starts from ("" = the function's first line),
line:  the exact lifted statement (without indentation), first occurrence after the label
       (ending in "...": the line that starts with this),
where: "before" or "after" that line,
text:  the call to insert.
Every inserted line carries the marker /*hs_replay*/. Idempotent: a function that
already has the marker is left alone. --check only reports what it would do;
--undo takes every inserted line out again (then run it once more to put the
current set in).
The lifted sources are generated output: scripts/lift.sh runs this after the lift.
Sites are kept in step with the table in hs_replay.h.
"""
import os
import re
import sys

MARK = " /*hs_replay*/"
DECL = '#include "ext/hs_replay.h"' + MARK

SITES = [
    # 0: the frame tick, at the top of the game's update (called once a frame from the main loop).
    (0x004EAE80, [
        ("", "ctx->gpr[9] = vm_read32(ctx->gpr[2] + 0x7304);", "before", "hs_rs(ctx, 0);"),
    ]),
    # 1: the entity update lists. 11 lists at this+0x2C..; node -> entity -> virtual calls.
    (0x000EEB90, [
        ("loc_000EEBF0:", "PPU_G(31) = vm_read32(PPU_G(30) + 0x8);", "before", "hs_rp(ctx, 1, (uint32_t)PPU_G(30));"),
        ("loc_000EEBF0:", "PPU_G(31) = vm_read32(PPU_G(30) + 0x8);", "after", "hs_rn(ctx, 1, 0, (uint32_t)PPU_G(31));"),
    ]),
    # 2: a render-prep list. node -> object -> the object's state block (first byte tested).
    (0x0071DBE0, [
        ("loc_0071DCBC:", "ctx->gpr[11] = vm_read32(ctx->gpr[9] + 0x8);", "before", "hs_rp(ctx, 2, (uint32_t)ctx->gpr[9]);"),
        ("loc_0071DCBC:", "ctx->gpr[11] = vm_read32(ctx->gpr[9] + 0x8);", "after", "hs_rn(ctx, 2, 0, (uint32_t)ctx->gpr[11]);"),
        ("loc_0071DCBC:", "ctx->gpr[9] = vm_read32(ctx->gpr[11] + 0x0);", "after", "hs_rn(ctx, 2, 1, (uint32_t)ctx->gpr[9]);"),
        # 17: the inner list of each object (node: next +0, sub-object +8 -> +0x30, +0x38)
        ("loc_0071DCE8:", "ctx->gpr[9] = ctx->gpr[11] + (int64_t)(8);", "before", "hs_rp(ctx, 17, (uint32_t)ctx->gpr[11]);"),
        ("loc_0071DCE8:", "ctx->gpr[9] = vm_read32(ctx->gpr[9] + 0x0);", "after", "hs_rn(ctx, 17, 0, (uint32_t)ctx->gpr[9]);"),
    ]),
    # 3: one of the same entity lists (this + 0x2C + 12 * r5), walked for its active flag at entity +0xB0.
    (0x000EF774, [
        ("loc_000EF7F4:", "ctx->gpr[9] = vm_read32(ctx->gpr[10] + 0x8);", "before", "hs_rp(ctx, 3, (uint32_t)ctx->gpr[10]);"),
        ("loc_000EF7F4:", "ctx->gpr[9] = vm_read32(ctx->gpr[10] + 0x8);", "after", "hs_rn(ctx, 3, 0, (uint32_t)ctx->gpr[9]);"),
    ]),
    # 4-8: the entity update func_000F02E4: five walks over the entity lists, each
    # node -> entity -> the entity's flag word at +0xB0.
    (0x000F02E4, [
        ("loc_000F03AC:", "PPU_G(31) = vm_read32(ctx->gpr[11] + 0x8);", "before", "hs_rp(ctx, 4, (uint32_t)ctx->gpr[11]);"),
        ("loc_000F03AC:", "PPU_G(31) = vm_read32(ctx->gpr[11] + 0x8);", "after", "hs_rn(ctx, 4, 0, (uint32_t)PPU_G(31));"),
        ("loc_000F04F4:", "PPU_G(31) = vm_read32(ctx->gpr[3] + 0x8);", "before", "hs_rp(ctx, 5, (uint32_t)ctx->gpr[3]);"),
        ("loc_000F04F4:", "PPU_G(31) = vm_read32(ctx->gpr[3] + 0x8);", "after", "hs_rn(ctx, 5, 0, (uint32_t)PPU_G(31));"),
        ("loc_000F0664:", "PPU_G(24) = vm_read32(PPU_G(31) + 0x8);", "before", "hs_rp(ctx, 6, (uint32_t)PPU_G(31));"),
        ("loc_000F0664:", "PPU_G(24) = vm_read32(PPU_G(31) + 0x8);", "after", "hs_rn(ctx, 6, 0, (uint32_t)PPU_G(24));"),
        ("loc_000F0950:", "PPU_G(29) = vm_read32(PPU_G(28) + 0x8);", "before", "hs_rp(ctx, 7, (uint32_t)PPU_G(28));"),
        ("loc_000F0950:", "PPU_G(29) = vm_read32(PPU_G(28) + 0x8);", "after", "hs_rn(ctx, 7, 0, (uint32_t)PPU_G(29));"),
        ("loc_000F0A3C:", "PPU_G(29) = vm_read32(ctx->gpr[3] + 0x8);", "before", "hs_rp(ctx, 8, (uint32_t)ctx->gpr[3]);"),
        ("loc_000F0A3C:", "PPU_G(29) = vm_read32(ctx->gpr[3] + 0x8);", "after", "hs_rn(ctx, 8, 0, (uint32_t)PPU_G(29));"),
    ]),
    # 9: the render loop of func_007A21DC over an array of renderables (r30). Noted with a
    # renderable: its transform node (func_00727750's result), the objects at +0x54, +0x64
    # and +0x60 (r9 as func_00760D60 leaves it), the node's world matrix (func_006D1640's
    # result) and arrays header, the seven objects whose reference count is taken and
    # dropped (r28 = 0..6), and one more with what it points to.
    (0x007A21DC, [
        ("loc_007A26C4:", "ctx->gpr[0] = vm_read32(PPU_G(30) + 0x50);", "before", "hs_rp(ctx, 9, (uint32_t)PPU_G(30));"),
        ("loc_007A26C4:", "PPU_G(29) = vm_read32(PPU_G(30) + 0x54);", "after", "hs_rn(ctx, 9, 1, (uint32_t)PPU_G(29));"),
        ("loc_007A26C4:", "PPU_G(28) = ctx->gpr[3] | ctx->gpr[3];", "after", "hs_rn(ctx, 9, 0, (uint32_t)PPU_G(28));"),
        ("loc_007A27A0:", "ctx->gpr[9] = ctx->gpr[3] + (int64_t)(0x10);", "before", "hs_rn(ctx, 9, 4, (uint32_t)ctx->gpr[3]);"),
        ("loc_007A27A0:", "ctx->gpr[0] = vm_read32(ctx->gpr[9] + 0x88);", "before", "hs_rn(ctx, 9, 5, (uint32_t)ctx->gpr[9]);"),
        ("loc_007A27A0:", "ctx->gpr[0] = PPU_G(30) + (int64_t)(0x80);", "before", "hs_rn(ctx, 9, 3, (uint32_t)ctx->gpr[9]);"),
        ("loc_007A286C:", "PPU_G(29) = vm_read32(ctx->gpr[9] + 0x4);", "after", "hs_rn(ctx, 9, 6u + (unsigned)PPU_G(28), (uint32_t)PPU_G(29));"),
        ("loc_007A28B0:", "PPU_G(28) = vm_read32(PPU_G(30) + 0x64);", "after", "hs_rn(ctx, 9, 2, (uint32_t)PPU_G(28));"),
        ("loc_007A2964:", "PPU_G(30) = vm_read32(ctx->gpr[9] + 0x4);", "after", "hs_rn(ctx, 9, 13, (uint32_t)PPU_G(30));"),
        ("loc_007A29B0:", "ctx->gpr[11] = vm_read32(PPU_G(30) + 0xC);", "after", "hs_rn(ctx, 9, 14, (uint32_t)ctx->gpr[11]);"),
    ]),
    # 10: render prep func_0078DB78, called per renderable (r30 = element r5 of an array):
    # its transform node (func_00727750's result) and what func_006D1640 leaves in r9 for
    # it (the node's arrays header on the indexed path; any other value is a useless prefetch).
    (0x0078DB78, [
        ("loc_0078DBD8:", "ctx->gpr[0] = vm_read32(PPU_G(30) + 0x40);", "before", "hs_rp(ctx, 10, (uint32_t)PPU_G(30));"),
        ("loc_0078DC58:", "PPU_NV_BEFORE ctx->lr = 0x0078DC98; func_00727750(ctx);...", "after", "hs_rn(ctx, 10, 0, (uint32_t)ctx->gpr[3]);"),
        ("loc_0078DC58:", "PPU_NV_BEFORE /*tocstub:func_006DDF40:call:0x0078DCA0*/...", "after", "hs_rn(ctx, 10, 1, (uint32_t)ctx->gpr[9]);"),
    ]),
    # ---- 11..25: picked from the Dawn Siege profile (PS5 flight 169); see hs_replay.h.
    # 11: func_006D1CAC marks a subtree changed: the walk over a node's children.
    (0x006D1CAC, [
        ("loc_006D1D48:", "ctx->gpr[0] = vm_read32(PPU_G(31) + 0x28);", "before", "hs_rp(ctx, 11, (uint32_t)PPU_G(31));"),
        ("loc_006D1D48:", "ctx->gpr[11] = vm_read32(PPU_G(31) + 0x20);", "after", "hs_rn(ctx, 11, 1, (uint32_t)ctx->gpr[11]);"),
        ("loc_006D1D48:", "ctx->gpr[9] = ppc_rldicl(ctx->gpr[9], 0, 32);", "after", "hs_rn(ctx, 11, 0, (uint32_t)ctx->gpr[9]);"),
    ]),
    # 12: func_006D1640, the address of a node's world matrix: every call.
    (0x006D1640, [
        ("", "ctx->gpr[0] = vm_read32(ctx->gpr[3] + 0x28);", "before", "hs_rp(ctx, 12, (uint32_t)ctx->gpr[3]);"),
        ("", "ctx->gpr[9] = vm_read32(ctx->gpr[3] + 0x20);", "after", "hs_rn(ctx, 12, 0, (uint32_t)ctx->gpr[9]);"),
        ("", "ctx->gpr[3] = ppc_rldicl(ctx->gpr[0], 0, 32);", "after", "hs_rn(ctx, 12, 1, (uint32_t)ctx->gpr[3]);"),
        ("loc_006D1668:", "ctx->gpr[3] = ppc_rldicl(ctx->gpr[9], 0, 32);", "after", "hs_rn(ctx, 12, 1, (uint32_t)ctx->gpr[3]);"),
    ]),
    # 13: func_006D21E0, a node's world matrix brought up to date: every call.
    (0x006D21E0, [
        ("", "ctx->gpr[10] = vm_read32(ctx->gpr[3] + 0x28);", "before", "hs_rp(ctx, 13, (uint32_t)ctx->gpr[3]);"),
        ("", "ctx->gpr[11] = vm_read32(ctx->gpr[3] + 0x20);", "after", "hs_rn(ctx, 13, 0, (uint32_t)ctx->gpr[11]);"),
        ("", "ctx->gpr[9] = ppc_rldicl(ctx->gpr[9], 0, 32);", "after", "hs_rn(ctx, 13, 1, (uint32_t)ctx->gpr[9]);"),
    ]),
    # 14: func_007A1218, the loop that copies each renderable's world matrix out: the array is read ahead.
    (0x007A1218, [
        # r9 = the address of this iteration's array entry, r26 = its number, r21 = how many
        ("loc_007A1D4C:", "PPU_G(29) = vm_read32(ctx->gpr[9] + 0x0);", "before", "hs_ra14(ctx, (uint32_t)ctx->gpr[9], (uint32_t)PPU_G(21) - (uint32_t)PPU_G(26));"),
        # 31 (5-1 profile): the search loop at 0x7A1C78 over an array of pointers, a word at +0x54 of each:
        # r5 = the address of the entry just read, the counter = the entries from it to the end
        ("loc_007A1C78:", "ctx->gpr[9] = vm_read32(ctx->gpr[5] + 0x0);", "after", "hs_ra31(ctx, (uint32_t)ctx->gpr[5], (uint32_t)PPU_CTR);"),
    ]),
    # 15, 16: func_0078DD30, two walks over an array of render objects.
    (0x0078DD30, [
        ("loc_0078DF74:", "ctx->gpr[9] = vm_read32(PPU_G(29) + 0x0);", "after", "hs_rp(ctx, 15, (uint32_t)ctx->gpr[9]);"),
        ("loc_0078E454:", "ctx->gpr[10] = vm_read32(PPU_G(30) + 0x0);", "after", "hs_rp(ctx, 16, (uint32_t)ctx->gpr[10]);"),
    ]),
    # 18: func_0071BD18, a list (node: next +0, object +8 -> +0x30, +0x38).
    (0x0071BD18, [
        ("loc_0071BD40:", "ctx->gpr[9] = ctx->gpr[11] + (int64_t)(8);", "before", "hs_rp(ctx, 18, (uint32_t)ctx->gpr[11]);"),
        ("loc_0071BD40:", "ctx->gpr[9] = vm_read32(ctx->gpr[9] + 0x0);", "after", "hs_rn(ctx, 18, 0, (uint32_t)ctx->gpr[9]);"),
    ]),
    # 19: func_006AEFAC, the objects of an in-object pointer array (a byte at +0x56 of each).
    (0x006AEFAC, [
        # 27 (5-1 profile): every call, the object's byte at +0x169 is the first thing read
        ("", "ctx->gpr[0] = vm_read8(ctx->gpr[3] + 0x169);", "before", "hs_rp(ctx, 27, (uint32_t)ctx->gpr[3]);"),
        ("loc_006AF1C0:", "ctx->gpr[11] = vm_read32(ctx->gpr[9] + 0x34);", "after", "hs_rp(ctx, 19, (uint32_t)ctx->gpr[11]);"),
    ]),
    # 20: func_0070FCD4, its loop over joints: the joint's node (r30) and its 32-byte entry (r29).
    (0x0070FCD4, [
        ("loc_0070FDE4:", "ctx->gpr[0] = vm_read32(PPU_G(29) + 0x4);", "before", "hs_rp(ctx, 20, (uint32_t)PPU_G(30));"),
        ("loc_0070FDE4:", "ctx->gpr[0] = vm_read32(PPU_G(29) + 0x4);", "before", "hs_rn(ctx, 20, 1, (uint32_t)PPU_G(29));"),
        ("loc_0070FEEC:", "ctx->gpr[9] = vm_read32(PPU_G(30) + 0x20);", "after", "hs_rn(ctx, 20, 0, (uint32_t)ctx->gpr[9]);"),
    ]),
    # 21, 22: func_00B45948, called for each animation record before the jobs are kicked.
    (0x00B45948, [
        ("", "ctx->gpr[0] = vm_read32(ctx->gpr[3] + 0x0);", "before", "hs_rp(ctx, 21, (uint32_t)ctx->gpr[3]);"),
        ("", "ctx->gpr[0] = vm_read32(ctx->gpr[3] + 0x0);", "before", "hs_rj(ctx, 21, (uint32_t)ctx->gpr[3]);"),
        ("", "ctx->gpr[6] = vm_read32(ctx->gpr[3] + 0xA8);", "after", "hs_rn(ctx, 21, 0, (uint32_t)ctx->gpr[6]);"),
        ("loc_00B45978:", "ctx->gpr[11] = vm_read32(ctx->gpr[11] + 0x8);", "after", "hs_rp(ctx, 22, (uint32_t)ctx->gpr[11]);"),
        ("loc_00B459C8:", "ctx->gpr[6] = ppc_rldicl(ctx->gpr[11], 0, 32);", "after", "hs_rn(ctx, 21, 1, (uint32_t)ctx->gpr[6]);"),
        ("loc_00B459C8:", "ctx->gpr[9] = vm_read32(ctx->gpr[6] + 0x18);", "after", "hs_rn(ctx, 21, 2, (uint32_t)ctx->gpr[9]);"),
    ]),
    # 23, 24: func_00B45190, called for each animation record after its job is done.
    (0x00B45190, [
        ("", "ctx->gpr[7] = vm_read32(ctx->gpr[3] + 0xA0);", "before", "hs_rp(ctx, 23, (uint32_t)ctx->gpr[3]);"),
        ("", "ctx->gpr[7] = vm_read32(ctx->gpr[3] + 0xA0);", "before", "hs_rj(ctx, 23, (uint32_t)ctx->gpr[3]);"),
        ("", "ctx->gpr[6] = vm_read32(ctx->gpr[3] + 0xA8);", "after", "hs_rn(ctx, 23, 0, (uint32_t)ctx->gpr[6]);"),
        ("loc_00B451AC:", "ctx->gpr[9] = vm_read32(ctx->gpr[11] + 0x8);", "after", "hs_rp(ctx, 24, (uint32_t)ctx->gpr[9]);"),
        ("loc_00B45200:", "ctx->gpr[9] = vm_read32(ctx->gpr[3] + 0xBC);", "after", "hs_rn(ctx, 23, 1, (uint32_t)ctx->gpr[9]);"),
    ]),
    # 25: func_006E3F9C, a flag lookup through [object + 0x28]: every call.
    (0x006E3F9C, [
        ("", "ctx->gpr[9] = vm_read32(ctx->gpr[3] + 0x28);", "before", "hs_rp(ctx, 25, (uint32_t)ctx->gpr[3]);"),
        ("", "ctx->gpr[9] = vm_read32(ctx->gpr[3] + 0x28);", "after", "hs_rn(ctx, 25, 0, (uint32_t)ctx->gpr[9]);"),
    ]),
    # ---- 26..31: picked from the 5-1 "Bohan's Army" profile (PS5 flight 180, log 211, main by lifted line);
    # see hs_replay.h. Off unless HS_REPLAY_SITES names them (27 and 31 are with sites 19 and 14 above).
    # 26: func_0079E814, a walk over an array of renderables: the renderable (r3), its transform node
    # (func_00727750's result) and the node's arrays header.
    (0x0079E814, [
        ("loc_0079E860:", "ctx->gpr[3] = vm_read32(ctx->gpr[9] + 0x0);", "after", "hs_rp(ctx, 26, (uint32_t)ctx->gpr[3]);"),
        ("loc_0079E8E0:", "PPU_NV_BEFORE ctx->lr = 0x0079E8E4; func_00727750(ctx);...", "after", "hs_rn(ctx, 26, 0, (uint32_t)ctx->gpr[3]);"),
        ("loc_0079E8E0:", "ctx->gpr[3] = vm_read32(ctx->gpr[3] + 0x20);", "after", "hs_rn(ctx, 26, 1, (uint32_t)ctx->gpr[3]);"),
    ]),
    # 28: func_0071C3A8, every call: the object (r3), and the vector address its call returns.
    (0x0071C3A8, [
        ("", "ctx->gpr[3] = vm_read32(ctx->gpr[3] + 0x0);", "before", "hs_rp(ctx, 28, (uint32_t)ctx->gpr[3]);"),
        ("", "PPU_NV_BEFORE /*tocstub:func_006DE590:call:0x0071C3CC*/...", "after", "hs_rn(ctx, 28, 0, (uint32_t)ctx->gpr[3]);"),
    ]),
    # 29: func_006E4DEC, every call: a byte at [object + 0x28] + 2.
    (0x006E4DEC, [
        ("", "ctx->gpr[9] = vm_read32(ctx->gpr[3] + 0x28);", "before", "hs_rp(ctx, 29, (uint32_t)ctx->gpr[3]);"),
        ("", "ctx->gpr[9] = vm_read32(ctx->gpr[3] + 0x28);", "after", "hs_rn(ctx, 29, 0, (uint32_t)ctx->gpr[9]);"),
    ]),
    # 30: func_00127A28, every call: [[object + 0x1C] + 0x84].
    (0x00127A28, [
        ("", "ctx->gpr[9] = vm_read32(ctx->gpr[3] + 0x1C);", "before", "hs_rp(ctx, 30, (uint32_t)ctx->gpr[3]);"),
        ("", "ctx->gpr[9] = vm_read32(ctx->gpr[3] + 0x1C);", "after", "hs_rn(ctx, 30, 0, (uint32_t)ctx->gpr[9]);"),
    ]),
]


def patch_function(s, nl, addr, edits):
    """Return (new text, message). s is the whole file."""
    fn = "func_%08X" % addr
    m = re.search(r"^(?:static )?void %s(?:_body)?\(ppu_context\* ctx\) \{" % fn, s, re.M)
    if not m:
        return s, None
    start = m.start()
    end = re.compile(re.escape(nl) + "}" + re.escape(nl)).search(s, start).end()
    body = s[start:end]
    if MARK in body:
        return s, "%s: already has its points" % fn
    lines = body.split(nl)
    for label, line, where, text in edits:
        i0 = 0
        if label:
            hits = [i for i, l in enumerate(lines) if l.strip() == label]
            if len(hits) != 1:
                sys.exit("%s: label %s found %d times" % (fn, label, len(hits)))
            i0 = hits[0]
        if line.endswith("..."):
            hit = next((i for i in range(i0, len(lines)) if lines[i].strip().startswith(line[:-3])), None)
        else:
            hit = next((i for i in range(i0, len(lines)) if lines[i].strip() == line), None)
        if hit is None:
            sys.exit("%s: line not found after %s: %s" % (fn, label or "the start", line))
        indent = lines[hit][: len(lines[hit]) - len(lines[hit].lstrip())]
        new = indent + text + MARK
        if where == "before":
            lines.insert(hit, new)
        else:
            # after the anchor and after any point already put after it
            j = hit + 1
            while j < len(lines) and lines[j].endswith(MARK):
                j += 1
            lines.insert(j, new)
    return s[:start] + nl.join(lines) + s[end:], "%s: %d points" % (fn, len(edits))


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    rdir = sys.argv[1]
    check = "--check" in sys.argv[2:]
    if "--undo" in sys.argv[2:]:
        # take every inserted line out again: the lifted text as the lift left it
        for name in sorted(os.listdir(rdir)):
            if not (name.startswith("ppu_recomp_") and name.endswith(".cpp")):
                continue
            path = os.path.join(rdir, name)
            with open(path, newline="", encoding="utf-8") as f:
                s = f.read()
            if MARK not in s:
                continue
            nl = "\r\n" if "\r\n" in s[:4096] else "\n"
            kept = [l for l in s.split(nl) if not l.endswith(MARK)]
            print("%s: %d lines taken out" % (name, s.count(nl) + 1 - len(kept)))
            with open(path, "w", newline="", encoding="utf-8") as f:
                f.write(nl.join(kept))
        return
    done = set()
    for name in sorted(os.listdir(rdir)):
        if not (name.startswith("ppu_recomp_") and name.endswith(".cpp")):
            continue
        path = os.path.join(rdir, name)
        with open(path, newline="", encoding="utf-8") as f:
            s = f.read()
        nl = "\r\n" if "\r\n" in s[:4096] else "\n"
        orig = s
        for addr, edits in SITES:
            if addr in done:
                continue
            s, msg = patch_function(s, nl, addr, edits)
            if msg:
                done.add(addr)
                print("%s  (%s)" % (msg, name))
        if s != orig:
            if DECL not in s:
                inc = '#include "ppu_recomp.h"' + nl
                at = s.index(inc) + len(inc)
                s = s[:at] + DECL + nl + s[at:]
            if not check:
                with open(path, "w", newline="", encoding="utf-8") as f:
                    f.write(s)
    missing = [a for a, _ in SITES if a not in done]
    if missing:
        sys.exit("not found: " + ", ".join("0x%08X" % a for a in missing))


if __name__ == "__main__":
    main()
