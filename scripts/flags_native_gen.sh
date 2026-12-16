#!/bin/sh
# Write the cloth ("flags") job's native call tree: nt_tree.c next to the lifted module.
# Generated game code -- never commit it.
#
# Usage: scripts/flags_native_gen.sh [spu-extra-dir] [scratch-dir]
#        (defaults: port/spu_extra, run/scratch/flags_lift)
#
# As scripts/bs_native_gen.sh: the tree is made from a PLAIN lift of the job modules
# (lifted once more into the scratch directory), checked against the module it will be
# linked into, and its dispatcher calls are renamed to the flags copy of the dispatcher
# (port/ext/hs_jobnt_flags.c). Root: 0x4138, the constraint relaxation (a leaf, no DMA).
# Then configure with -DHS_FLAGS_NATIVE_TREES=ON and run with HS_FLAGS_NATIVE=1|2|0.
set -e
cd "$(dirname "$0")/.."
OUT="${1:-port/spu_extra}"
TMP="${2:-run/scratch/flags_lift}"
MOD=jobmods/jobmod_56273c8e9287_e17E0
if [ ! -f "$TMP/$MOD/spu_recomp.c" ]; then
    sh scripts/lift_jobmods.sh "$TMP" > "$TMP.log" 2>&1 || { tail -5 "$TMP.log"; exit 1; }
fi
.venv/Scripts/python -I scripts/spu_native_tree_jm.py "$TMP/$MOD/spu_recomp.c" "$OUT/$MOD/nt_tree.c" \
    --against "$OUT/$MOD/spu_recomp.c" 4138
sed -i 's/\bhs_jobnt_\(callee_bail\|fast_miss\|fast\)\b/hs_jobnt_flags_\1/g' "$OUT/$MOD/nt_tree.c"
# The hand-written loop (port/ext/hs_flags_kernel.c): called once, where the constants of
# 0x4238 fall into the loop head; it runs every iteration but the last
# (HS_FLAGS_NATIVE_KERNEL=1, any mode).
.venv/Scripts/python -I scripts/jm_tree_patch.py flags_k4268 "$OUT/$MOD/nt_tree.c"
