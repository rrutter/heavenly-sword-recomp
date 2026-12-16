#!/bin/sh
# Write the native call trees of the two heavy army jobs: nt_tree.c next to each lifted module.
# Generated game code -- never commit it.
#
# Usage: scripts/army_native_gen.sh [spu-extra-dir] [scratch-dir]
#        (defaults: port/spu_extra, run/scratch/bs_lift -- any plain lift of the job modules)
#
# As scripts/flags_native_gen.sh. Roots (fresh-eyes report 2026-12-10, PS5 log 157):
#   army2 (423DC202, jobmod_f1c0f81adb70): 0x66C8, the per-soldier function: a 17-way switch on the soldier's
#         state (jump table at 0x6A40, read from the module's bytes in game/EBOOT.elf at EA 0x100AC600 +
#         0x2A40; its 11 distinct targets are the --cases below) that holds the neighbour loop
#         0x74B8..0x7B84 (83% of a job). It makes ONE transfer, the put of its slice of the unit array
#         (through 0x4368, inlined), so the check mode's double run puts the same bytes twice.
#   army3 (4242AE02, jobmod_00ca79eb6add): 0x4038 (inlines 0x8BA8 and 0x57C0, the big one) and 0x8BA8 on its own,
#         99% of the job between them.
# Then configure with -DHS_ARMY_NATIVE_TREES=ON; run with HS_ARMY2_NATIVE / HS_ARMY3_NATIVE = 1|2|0.
set -e
cd "$(dirname "$0")/.."
OUT="${1:-port/spu_extra}"
TMP="${2:-run/scratch/bs_lift}"
if [ ! -f "$TMP/jobmods/jobmod_f1c0f81adb70_e8BD8/spu_recomp.c" ]; then
    sh scripts/lift_jobmods.sh "$TMP" > "$TMP.log" 2>&1 || { tail -5 "$TMP.log"; exit 1; }
fi
MOD=jobmods/jobmod_f1c0f81adb70_e8BD8
.venv/Scripts/python -I scripts/spu_native_tree_jm.py "$TMP/$MOD/spu_recomp.c" "$OUT/$MOD/nt_tree.c" \
    --against "$OUT/$MOD/spu_recomp.c" \
    --cases 66C8=6A88,7E00,7F60,7FD8,8018,80B0,8200,8230,82F8,8328,8650 --memo 66C8=7A58 66C8
sed -i 's/\bhs_jobnt_\(callee_bail\|fast_miss\|fast\)\b/hs_jobnt_army2_\1/g' "$OUT/$MOD/nt_tree.c"
MOD=jobmods/jobmod_00ca79eb6add_e6840
.venv/Scripts/python -I scripts/spu_native_tree_jm.py "$TMP/$MOD/spu_recomp.c" "$OUT/$MOD/nt_tree.c" \
    --against "$OUT/$MOD/spu_recomp.c" --memo 4038=90B0,9F00 --memo 8BA8=90B0,9F00 4038 8BA8
sed -i 's/\bhs_jobnt_\(callee_bail\|fast_miss\|fast\)\b/hs_jobnt_army3_\1/g' "$OUT/$MOD/nt_tree.c"
