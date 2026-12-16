#!/bin/sh
# Write the face-animation ("blendshape") job's native call tree: nt_tree.c next to
# the lifted module. Generated game code -- never commit it.
#
# Usage: scripts/bs_native_gen.sh [--count N] [spu-extra-dir] [scratch-dir]
#        (defaults: port/spu_extra, run/scratch/bs_lift)
#
# As scripts/clip_native_gen.sh: the tree is made from a PLAIN lift of the job
# modules (lifted once more into the scratch directory), checked against the module
# it will be linked into, and its dispatcher calls are renamed to the blendshape
# copy of the dispatcher (port/ext/hs_jobnt_bs.c). --count N: the profiling variant
# (a PC side build only, never fly it).
# Then configure with -DHS_BS_NATIVE_TREES=ON and run with HS_BS_NATIVE=1|2|0.
set -e
cd "$(dirname "$0")/.."
COUNT=""
if [ "$1" = "--count" ]; then COUNT="--count $2"; shift 2; fi
OUT="${1:-port/spu_extra}"
TMP="${2:-run/scratch/bs_lift}"
MOD=jobmods/jobmod_925bbb868be3_e25B0
sh scripts/lift_jobmods.sh "$TMP" > "$TMP.log" 2>&1 || { tail -5 "$TMP.log"; exit 1; }
.venv/Scripts/python -I scripts/spu_native_tree_jm.py "$TMP/$MOD/spu_recomp.c" "$OUT/$MOD/nt_tree.c" \
    --against "$OUT/$MOD/spu_recomp.c" $COUNT 5530 4D50
sed -i 's/\bhs_jobnt_\(callee_bail\|fast_miss\|fast\)\b/hs_jobnt_bs_\1/g' "$OUT/$MOD/nt_tree.c"
grep -o 'hs_jobnt_[a-z_]*' "$OUT/$MOD/nt_tree.c" | sort | uniq -c
# The hand-written kernel of 0x5530's loop (port/ext/hs_bs_kernel.c): called once, where the
# prologue enters the loop; it runs every iteration but the last (HS_BS_NATIVE=3, or any mode
# with HS_BS_NATIVE_KERNEL=1).
.venv/Scripts/python -I scripts/jm_tree_patch.py bs_k5530 "$OUT/$MOD/nt_tree.c"
# The blend loop of 0x4D50 the same way (hs_bs_k4d50): called where the prologue enters the loop.
.venv/Scripts/python -I scripts/jm_tree_patch.py bs_k4d50 "$OUT/$MOD/nt_tree.c"
