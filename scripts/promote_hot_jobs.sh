#!/bin/sh
# Register promotion (scripts/spu_promote_regs.py --all) for every function of
# every lifted SPURS job module ([out-dir], default port/spu_extra). Re-run after
# scripts/lift_jobmods.sh (the lift regenerates these files; the script skips
# functions already promoted).
#
# Verified in the army battle with WWSJOB_NATIVE_LOG=3: every module's per-job
# DMA and dispatch counts unchanged. Two spill bugs in the script once broke
# modules silently (a link register set before a call; a call and a return in
# one statement) -- the per-job DMA count is the check after any script change.
# b2bca4270516: 7.7M -> 5.8M cycles per job.
set -e
cd "$(dirname "$0")/.."
OUT="${1:-port/spu_extra}"
for d in "$OUT"/jobmods/jobmod_*/; do
    .venv/Scripts/python -I scripts/spu_promote_regs.py "$d/spu_recomp.c" --all
done
