#!/bin/sh
# Write the visibility-culling ("clipper") job's native call tree: nt_tree.c next to
# the lifted module. Generated game code -- never commit it.
#
# Usage: scripts/clip_native_gen.sh [spu-extra-dir] [scratch-dir]
#        (defaults: port/spu_extra, run/scratch/clip_lift)
#
# The tree is made from a PLAIN lift (before register promotion), so the job modules
# are lifted once more into the scratch directory (about 10 s); the generator refuses
# to go on unless that lift has the same functions as the module in spu-extra-dir.
# Then configure with -DHS_CLIP_NATIVE_TREES=ON (port/cmake/hs_spu_extra.cmake) and
# run with HS_CLIP_NATIVE=1 (native), =2 (check against the lifted job), =0 (lifted),
# =3 (native with the hand-written kernel of port/ext/hs_clip_kernel.h), =4 (check of 3).
set -e
cd "$(dirname "$0")/.."
OUT="${1:-port/spu_extra}"
TMP="${2:-run/scratch/clip_lift}"
MOD=jobmods/jobmod_aff836ee08f2_e3578
sh scripts/lift_jobmods.sh "$TMP" > "$TMP.log" 2>&1 || { tail -5 "$TMP.log"; exit 1; }
.venv/Scripts/python -I scripts/spu_native_tree_jm.py "$TMP/$MOD/spu_recomp.c" "$OUT/$MOD/nt_tree.c" \
    --against "$OUT/$MOD/spu_recomp.c" --fast 5518=HS_CLIP_5518_FAST --pre 4088=hs_clip_casc --include hs_clip_kernel.h 57B8
