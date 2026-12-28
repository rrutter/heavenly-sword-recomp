#!/bin/sh
# Clean-slate lift: pristine EBOOT.elf -> upstream tools, no patches.
set -e
cd "$(dirname "$0")/.."
PY=.venv/Scripts/python
T=ps3recomp/tools
date
$PY $T/ppu_loader.py game/EBOOT.elf -o port/analysis/
date
$PY scripts/add_functions.py port/analysis/EBOOT.functions.json
$PY $T/ppu_lifter.py game/EBOOT.elf --functions port/analysis/EBOOT.functions.json \
    --hle-stubs port/analysis/EBOOT.imports.json -o port/recompiled/
date
$PY $T/gen_hle_nids.py --all --out port/recompiled/ppu_hle_nids.cpp
# Lua error recovery (setjmp/longjmp) -- port/ext/hs_lua_longjmp.cpp
$PY scripts/hook_lifted.py port/recompiled --override 0x003700E4 0x00E54650 0x00E54774
# the game's vector memcpy, native when HS_VCOPY=1 -- port/ext/hs_vcopy.cpp
$PY scripts/hook_lifted.py port/recompiled --override 0x00B37824
# the transform hierarchy walk and its flag getter, prefetched when HS_HIER_PF=D -- port/ext/hs_hier.cpp
$PY scripts/hook_lifted.py port/recompiled --override 0x006CEFAC 0x006D1508
# Havok's own worker-thread entry (never started by the game), the helper's entry when HS_HK_HELPERS=1 -- port/ext/hs_hkhelp.cpp
$PY scripts/hook_lifted.py port/recompiled --override 0x009B603C
# the game's collision filter (pair test), one PPU thread at a time while the helper is in a step -- port/ext/hs_hooks.cpp (hs_hk_filter)
$PY scripts/hook_lifted.py port/recompiled --override 0x009AFCCC
# the animation lists: job submit, wait and unlink, cut into more jobs when HS_ANIM_SPLIT=N -- port/ext/hs_animsplit.cpp
$PY scripts/hook_lifted.py port/recompiled --override 0x00B45E04 0x00B47550 0x00B47614
# Havok's contact callback fires, skipped inside the agent sector job's PPU handler (func_00BEFA84) when HS_HK_QUIET=1 -- port/ext/hs_hooks.cpp (hs_hk_fire)
$PY scripts/hook_lifted.py port/recompiled --override 0x00BF6ED4 0x00BF7070 0x00BF720C 0x00BF73A8 0x00BCDCC0 0x00BCDE64 0x00BCE008 0x00BCD63C
$PY scripts/hook_lifted.py port/recompiled 0x00BEFA84
# diagnostics of HS_HK_QUIET_LOG: TOI events added / handled, the game's four contact listeners (rare calls)
$PY scripts/hook_lifted.py port/recompiled 0x00C4D504 0x00C4BE74 0x009B48E4 0x009B4844 0x009B3DF0 0x009B492C
# port hooks (hs_hooks.cpp): tutorial log, vblank count, job-list waits/publishes, Havok step spans (PS3_FTRACE kind 24)
$PY scripts/hook_lifted.py port/recompiled 0x0056214C 0x005621D0 0x00562328 0x005623D8 0x00779C04 0x00BD5C88 0x00BEDA94 0x00CAE0E8 0x00CAE13C 0x00CAE364 0x00CAE3EC 0x00E24108
# HS_CLIP_SPIN (12-13): the culling poll func_00CADCC8, asked in a spin by the render preparation (hs_hooks.cpp clip_spin_after)
$PY scripts/hook_lifted.py port/recompiled 0x00CADCC8
# inline the TOC-switch linker stubs at their direct call sites (134k calls)
$PY scripts/inline_toc_stubs.py port/recompiled
# the condition register as a function-local, behind PPU_CR_LOCAL (after the
# stub inlining: it must see the inlined call lines)
$PY scripts/cr_locals.py port/recompiled/ppu_recomp_*.cpp
# CTR and XER likewise, behind PPU_CTR_LOCAL / PPU_XER_LOCAL (after cr_locals)
$PY scripts/spr_locals.py port/recompiled/ppu_recomp_*.cpp
# r14-r31 call-preservation probes (PPU_NV_CHECK) and r14-r31 as locals
# (PPU_NV_LOCAL; the generated files carry the switch)
$PY scripts/nv_check.py port/recompiled/ppu_recomp_*.cpp
$PY scripts/nv_locals.py port/recompiled/ppu_recomp_*.cpp
# replay prefetch points in the list walks (HS_REPLAY_PF=D) -- port/ext/hs_replay.cpp; last: its
# anchors are lines of the finished lift
$PY scripts/replay_points.py port/recompiled
# geometry read in place: free only what the GPU has finished with -- port/ext/hs_geo_guard.cpp; main's later wait for the soldiers'
# animation (HS_ANIM_LATE): one test at the entry of a few functions -- port/ext/hs_anim_late.cpp. Every place is checked first.
$PY scripts/guard_points.py port/recompiled game/EBOOT.elf
date
echo LIFT-DONE
