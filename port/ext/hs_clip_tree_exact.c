/* The culling job's native call tree a second time, with exact SPU floats: this file is
 * compiled WITHOUT SPU_FAST_FLOAT_ONLY (port/cmake/hs_spu_extra.cmake), so with
 * SPU_FAST_FLOAT=0 (the default) every float operation in it is the SPU's own (no infinity,
 * no NaN, saturation, the SPU's reciprocal tables). port/ext/hs_jobnt.c runs it instead of
 * the fast tree or the lifted worker for a job whose shadow-cascade ranges are degenerate
 * (port/ext/hs_clip_exact.c tells which): slower, but only a handful of cutscene frames.
 * nt_tree.c is generated game code next to the lifted module. */
#define HS_CLIP_TREE_EXACT 1
#define nt_aff836ee_057B8 nt_aff836ee_057B8_exact
#include "nt_tree.c"
