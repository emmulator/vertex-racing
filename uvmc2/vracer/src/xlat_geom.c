/*
 * Build-time translation of the SVP code the race runs.
 *
 * The generated source is written under engine/build/xlat/geom by the build
 * (engine/Makefile's xlat target) from the user's own ROM; it is ROM-derived
 * build output, never committed and never shared, like local/.  This file is
 * only compiled when make is given ROM=..., and it includes that generated
 * file rather than copying it, so the .um2 holds no game code in the tree.
 *
 * Task 60 freed enough SRAM that the whole table fits, and task 61 measured
 * the image's own -O2 as faster than the earlier -Os translation, so no
 * per-file optimization pragma is needed: the generated functions build with
 * the same flags as the rest of the engine.
 */
#ifdef SVP_XLAT

#include "svp_xlat.c"

#endif /* SVP_XLAT */
