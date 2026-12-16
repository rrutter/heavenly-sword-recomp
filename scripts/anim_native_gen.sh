#!/bin/sh
# Write the soldier animation job's native call tree: nt_tree.c next to the lifted
# module. Generated game code -- never commit it.
#
# Usage: scripts/anim_native_gen.sh [--count N] ROOT [ROOT ...]   (hex, e.g. D7E0)
# As scripts/bs_native_gen.sh. Configure with -DHS_ANIM_NATIVE_TREES=ON
# -DHS_ANIM_ROOTS="D7E0;..." (the same roots) and run with HS_ANIM_NATIVE=1|2|0.
set -e
cd "$(dirname "$0")/.."
COUNT=""
if [ "$1" = "--count" ]; then COUNT="--count $2"; shift 2; fi
OUT=port/spu_extra
TMP=run/scratch/anim_lift
MOD=jobmods/jobmod_b2bca4270516_e0040
sh scripts/lift_jobmods.sh "$TMP" > "$TMP.log" 2>&1 || { tail -5 "$TMP.log"; exit 1; }
.venv/Scripts/python -I scripts/spu_native_tree_jm.py "$TMP/$MOD/spu_recomp.c" "$OUT/$MOD/nt_tree.c" \
    --against "$OUT/$MOD/spu_recomp.c" $COUNT "$@"
sed -i 's/\bhs_jobnt_\(callee_bail\|fast_miss\|fast\)\b/hs_jobnt_anim_\1/g' "$OUT/$MOD/nt_tree.c"
grep -o 'hs_jobnt_[a-z_]*' "$OUT/$MOD/nt_tree.c" | sort | uniq -c
# Root 0x10EE8 (the keyframe sampler): the per-track kernel with the key cache
# (scripts/anim_kernel_gen.py -> hs_anim_k10ee8.c), called at the root's entry; it runs
# all tracks but the last three and leaves those to the lifted loop. Only with
# HS_ANIM_NATIVE_KERNEL=1 (hs_jobnt_anim_fast); HS_ANIM_KEYCACHE=0|1|2 (no cache / cache / check every hit).
K="$OUT/$MOD/hs_anim_k10ee8.c"
rm -f "$K"
if grep -q '^    L_10EE8:;$' "$OUT/$MOD/nt_tree.c"; then
    .venv/Scripts/python -I scripts/anim_kernel_gen.py "$OUT/$MOD/nt_tree.c" "$K"
    .venv/Scripts/python -I scripts/jm_tree_patch.py anim_k10ee8 "$OUT/$MOD/nt_tree.c"
fi
# Function 0x6940 (the key search, a root of its own or inlined): the hand-written search
# (port/ext/hs_anim_ksearch.c, HS_ANIM_KSEARCH=1) is called at its entry; it runs every track but
# the last, and the tree adds its part of the $3 sum at the function's exit.
if grep -q '^    L_6940:;$' "$OUT/$MOD/nt_tree.c"; then
    .venv/Scripts/python -I scripts/jm_tree_patch.py anim_k6940 "$OUT/$MOD/nt_tree.c"
fi
# Function 0x52C0 (track numbers filed under their joint numbers): the hand-written middle loop
# (port/ext/hs_anim_ksearch.c, HS_ANIM_K52C0=1) is called right before the loop's lead-in; it does
# every group of eight but the last and advances $4, $21 and $38.
if grep -q '^    L_52C0:;$' "$OUT/$MOD/nt_tree.c"; then
    .venv/Scripts/python -I scripts/jm_tree_patch.py anim_k52c0 "$OUT/$MOD/nt_tree.c"
fi
