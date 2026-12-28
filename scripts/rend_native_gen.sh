#!/bin/sh
# Write the native call tree of the renderer job: nt_tree.c next to the lifted module.
# Generated game code -- never commit it.
#
# Usage: scripts/rend_native_gen.sh [spu-extra-dir] [plain-lift-dir]
#        (defaults: port/spu_extra, run/scratch/bs_lift -- any plain lift of the job modules)
#
# As scripts/bren_native_gen.sh (the batch renderer is the same renderer with another front end). Root:
#   renderer (427BA002, jobmod_3a8ceb08ce63): 0xA968, the job's worker, called once a job from 0xBA28 / 0xBC38.
#         For each draw it fetches seven blocks and one more, fixes the addresses in them, builds the draw
#         commands (0x7A80 and what it calls) and puts the pixel shader copy and the commands.
# Its three switches, cases read from the module's bytes in the game file (run/scratch/jm_table.py
# 100E5900 <table> <n>; never guessed): 0x7A80's on the low 3 bits of a draw's kind (table 0x7E20, 4 cases),
# 0x54C0's (table 0x5500, 8 entries), and the one in 0x42F0's tail 0x40A0 (table 0x40E0, 12 cases).
# Then configure with -DHS_REND_NATIVE_TREES=ON; run with HS_REND_NATIVE = 1|2|0.
set -e
cd "$(dirname "$0")/.."
OUT="${1:-port/spu_extra}"
TMP="${2:-run/scratch/bs_lift}"
PY="${PYTHON:-.venv/Scripts/python}"
MOD=jobmods/jobmod_3a8ceb08ce63_e7FD8
if [ ! -f "$TMP/$MOD/spu_recomp.c" ]; then
    sh scripts/lift_jobmods.sh "$TMP" > "$TMP.log" 2>&1 || { tail -5 "$TMP.log"; exit 1; }
fi
"$PY" -I scripts/spu_native_tree_jm.py "$TMP/$MOD/spu_recomp.c" "$OUT/$MOD/nt_tree.c" \
    --against "$OUT/$MOD/spu_recomp.c" --dead \
    --cases 7A80=7E30,9098,9070,9090 \
    --cases 54C0=56A8,5918,5888,56A0,5738 \
    --cases 42F0=4110,4240,4250,4260,4270,4280,4290,42A0,42B0,42C0,42D0,42E0 \
    ${REND_TREE_OPTS:-} A968
sed -i 's/\bhs_jobnt_\(callee_bail\|fast_miss\|fast\)\b/hs_jobnt_rend_\1/g' "$OUT/$MOD/nt_tree.c"
