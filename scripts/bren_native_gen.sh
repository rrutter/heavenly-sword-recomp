#!/bin/sh
# Write the native call tree of the batch render job: nt_tree.c next to the lifted module.
# Generated game code -- never commit it.
#
# Usage: scripts/bren_native_gen.sh [spu-extra-dir] [scratch-dir]
#        (defaults: port/spu_extra, run/scratch/bs_lift -- any plain lift of the job modules)
#
# As scripts/army_native_gen.sh. Root (docs/perf_ch5_options_2026-12-13.md item 4, PS5 log 225):
#   batchrend (43754202, jobmod_f5715cfdd695): 0xA8E0, the job's worker. The module's entry 0xC068 clears
#         the job's variables, then jumps (its own link in $0) to the job's main 0xBAC0, which calls 0xA8E0
#         once. 0xA8E0 and what it calls directly are 149 pieces of code: the whole job but its shell.
# Its three switches, cases read from the module's bytes in the game file (run/scratch/jm_table.py
# 100BC000 <table> <n>; never guessed): 0x7A98's on the low 3 bits of a batch's kind (table 0x7D50, 4
# cases, taken once a job), 0x54C0's (table 0x5500, 8 entries), and the one in 0x42F0's tail 0x40A0
# (table 0x40E0, 12 cases). --dead: the words of the 0x40E0 table decode to `stop` instructions the
# generator cannot translate, and nothing runs them.
# --loops: its copy loops (about 5,000 turns of sixteen bytes a job) get a fast-forward helper each
# (port/ext/hs_nt_loops.h), used when HS_BREN_LOOPS=1 (hs_jobnt_bren.c).
# Then configure with -DHS_BREN_NATIVE_TREES=ON; run with HS_BREN_NATIVE = 1|2|0.
set -e
cd "$(dirname "$0")/.."
OUT="${1:-port/spu_extra}"
TMP="${2:-run/scratch/bs_lift}"
MOD=jobmods/jobmod_f5715cfdd695_e8068
if [ ! -f "$TMP/$MOD/spu_recomp.c" ]; then
    sh scripts/lift_jobmods.sh "$TMP" > "$TMP.log" 2>&1 || { tail -5 "$TMP.log"; exit 1; }
fi
.venv/Scripts/python -I scripts/spu_native_tree_jm.py "$TMP/$MOD/spu_recomp.c" "$OUT/$MOD/nt_tree.c" \
    --against "$OUT/$MOD/spu_recomp.c" --dead \
    --cases 7A98=7D60,9078,90A0,9070 \
    --cases 54C0=56A8,5918,5888,56A0,5738 \
    --cases 42F0=4110,4240,4250,4260,4270,4280,4290,42A0,42B0,42C0,42D0,42E0 \
    --loops hs_bren_loops_on \
    ${BREN_TREE_OPTS:-} A8E0
sed -i 's/\bhs_jobnt_\(callee_bail\|fast_miss\|fast\)\b/hs_jobnt_bren_\1/g' "$OUT/$MOD/nt_tree.c"
