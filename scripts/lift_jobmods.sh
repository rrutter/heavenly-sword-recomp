#!/bin/sh
# Lift the 12 SPURS job modules embedded in the EBOOT (the world-render and
# other jobs the workload-0 job manager streams into LS 0x4000). Without them
# the job manager runs every job in the SPU interpreter (~1% of SPU speed) and
# the game's job list never drains. Output is generated (gitignored).
#
# Usage: scripts/lift_jobmods.sh [out-dir]     (default port/spu_extra)
# A side copy (out-dir elsewhere, built with -DHS_SPU_EXTRA_DIR=<out-dir>) keeps
# the builds that share port/spu_extra untouched while a change is tested.
# Run scripts/promote_hot_jobs.sh [out-dir] afterwards.
set -e
cd "$(dirname "$0")/.."
OUT="${1:-port/spu_extra}"

# Extra entry points, per module ($LBP_JOBMOD_EXTRA_FUNCS_<first 12 of the sha>).
# The lifter stops each module at the last instruction it can reach from the
# entries it knows; a helper that is only reached through a computed branch and
# lies past that point is not lifted, and the runtime then runs it in the SPU
# interpreter ("[spu-smc] microstep ... handing to the interpreter";
# SPU_INTERP_STATS=<sec> counts it). Measured 2026-12-06 (docs/perf_backlog.md):
#   anim  b2bca4270516  0x13C00/0x13C1C/0x13C7C  chunked DMA helper, every frame
#                       (prologue battle: 1.7 M calls, 41 M interpreted steps in 150 s)
#   army  7e05bf1b10ed  0x12BB8                  atomic update helper, army battles
# With both seeded the interpreter does not run at all in 2-2 or the prologue.
export LBP_JOBMOD_EXTRA_FUNCS_b2bca4270516="${LBP_JOBMOD_EXTRA_FUNCS_b2bca4270516-0x13C00,0x13C1C,0x13C7C}"
export LBP_JOBMOD_EXTRA_FUNCS_7e05bf1b10ed="${LBP_JOBMOD_EXTRA_FUNCS_7e05bf1b10ed-0x12BB8}"
# OPT-IN until the Whiptail fight (the only place this code runs) has been played
# on it: water 772932e575cf, the block 0x70C8..0x7E9C (~76 functions).
#   LBP_JOBMOD_EXTRA_FUNCS_772932e575cf=0x7E90 scripts/lift_jobmods.sh <out-dir>

.venv/Scripts/python ps3recomp/tools/lift_jobmods.py --engine-elf game/EBOOT.elf \
    --out "$OUT/jobmods" --register "$OUT/jobmods_register.c" \
    --symbol-prefix hs --merge-chunks --const-bi
