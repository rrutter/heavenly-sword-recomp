#!/usr/bin/env python3
"""spu_memserv_fix.py <spu_recomp.c>: the Havok collide task's memserv lost-wakeup fix.

Heavenly Sword's Havok collide SPU task (image spu_71a901c9...) takes memory
blocks from shared per-size-class slots (one 0x100 line per class). When a slot
is empty the task asks the PPU 'memserv' helper for a refill (event port 10,
cmd 0xA) ONCE -- r18 latches "request sent" -- then sleeps on the line's
lock-line-reservation event until the slot changes.

Several tasks share a slot. If two tasks both find it empty, both ask; the
helper refills on the first ask and ignores the second (items present). A third
task can take the refilled items before the second waiter looks again; the
second waiter then sees an empty slot, does not ask again (r18 already set) and
sleeps until the slot changes -- which, at the end of a physics step, never
happens. The main thread waits for that worker to check out forever: the PS5
(and RPCS3) freeze after thrown props / XP jars / chapter-end stats.

Fix: at the request branch (0x1A3AC: `brz $r18, request`) also send the request
when the slot is empty and NOT busy (r8 = "busy bit clear"), i.e. every time a
waiter wakes to an empty, idle slot it asks again. A spare request only puts one
more refill (8 blocks) into the slot's cache, which is the slot's normal state.
The call goes through hs_memserv_resend() (port/ext/hs_memserv_fix.c), so it can
be switched off at run time (HS_MEMSERV_FIX=0) and is counted.

Idempotent. Prints one status line.

Asian edition (BCAS20016): its rebuilt collide program (spu_35282dbe) does not have the bug. At the same
spot (after `shli $2,$86,2`, US 0x1A3A8 / Asia 0x1A578) it sends the request every time instead of only
when $18 is clear, and never sets the $18 latch (US 0x1A670 `il $18,1` is gone; the program's $18
tests/sets drop from 24 to 22, the request sender keeps its 4 callers). So the fix is not applied there
(port/CMakeLists.txt picks spu_71a901c9 only).
"""
import re
import sys

path = sys.argv[1]
src = open(path, encoding="utf-8").read()
MARK = "hs_memserv_resend(ctx)"
if MARK in src:
    print("memserv fix: already applied")
    sys.exit(0)

pat = re.compile(
    r"(\n)(\s*)if \(ctx->gpr\[18\]\._u32\[0\] == 0\) (\{ SPU_DIRECT\(ctx, 0x1A658, (\w+_spu_func_0001A658)\); \})")
m = list(pat.finditer(src))
if len(m) != 1:
    print(f"memserv fix: expected 1 request branch at 0x1A3AC, found {len(m)}", file=sys.stderr)
    sys.exit(1)
m = m[0]
new = (f"{m.group(1)}{m.group(2)}if (ctx->gpr[18]._u32[0] == 0 || "
       f"(ctx->gpr[8]._u32[0] != 0 && {MARK})) {m.group(3)}")
src = src[:m.start()] + new + src[m.end():]
decl = "extern int hs_memserv_resend(void *ctx);\n"
# spu_context* converts to void* implicitly in C
src = decl + src
open(path, "w", encoding="utf-8").write(src)
print("memserv fix: applied at 0x1A3AC")
