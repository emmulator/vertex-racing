# A faster picture converter (core 1)

The converter's output is unchanged; only `engine/vector/vec.c` changed.  The
gate compares `vec_check` output for `local/engine/polys.vrp` and
`local/engine/turn.vrp` with the defaults, with `--dist 45 --thin 10
--road-bright 1`, and with `--step 64`: all six files are byte-identical.

## What changed

1. **Shared-edge bitmap in the shared pass.**  `shared_insert()` now reports
   whether an edge was already inserted by an earlier used polygon, and
   `shared_one()` records that answer in a 4-bit-per-polygon bitmap.  The walk
   reads the bitmap instead of re-hashing every edge with `shared_lookup()`
   (removed).  During the shared pass the bitmap lives in the then-unused
   add-edge table; the SHARED->WALK transition copies it into the dead shared
   table before the walk reuses the add-edge table for its edge hash.
2. **Blocked pixel passes.**  `walk_segment()` computes the rounded pixel for a
   block of 32 samples in a branch-free loop (the float divisions overlap),
   then runs the original coverage/run pass over the block in the same order.
   `mark_segment_pixels()` does the same with blocks of 64 before its
   dedup/cover pass.  A `#pragma GCC unroll 4` exposes more of the independent
   divisions to the scheduler.  Runs in the walk are stored as first/last
   sample indices; `emit_run()` evaluates the same float expression only when a
   run closes.  Consecutive samples that round to the same pixel reuse the
   previous `covered_sample()` result.
3. **Unrolled 3- and 4-edge scanline loops.**  `fill_polygon()` and
   `paint_polygon()` use explicit crossing tests for the common triangle/quad
   cases and keep the generic loop for larger clipped polygons.  The crossing
   expressions are unchanged.  `fill_span()` is inlined.

## Before/after

Gate-style run (`vec_check local/engine/polys.vrp OUT --dist 45 --thin 10
--road-bright 1`, cutoff 16, best of five, old built from `HEAD~1` and new from
the working tree with the gate's `cc -std=c11 -O2` command):

| build | best `us_per_scene` |
|---|---:|
| previous commit | 312.8890 |
| this change | 253.1919 |

Ratio 0.8092 (need <= 0.88).  The five runs were old 315.2981, 315.9309,
317.7148, 312.8890, 318.9234 and new 257.3963, 257.8136, 253.1919, 254.1578,
262.3895.

The instrumented phase timer (local build, same workload, all four cutoffs)
showed the shared phase falling from 8.7% to 2.1% of the converter total; the
walk's sample/coverage pass is still the largest single part.  A separate
microbenchmark of `mark_segment_pixels()` on a 200 px segment measured
1.9919 us/call before the block pass and 0.9566 us/call after it.

## Checks

- `make -C engine -B host`: no warnings (`-Wall -Wextra -Werror`).
- `svp_replay local/engine/svpscenes`: `match 150/150`.
- 78/78 `vec_check` file/argument combinations over every non-empty VRP file in
  `local/engine`, `local/engine/t32` and `local/scratch/t80` compare equal to
  the previous commit.
- `make -C uvmc2/vracer all ROM=...`: builds both `.um2` images; no warnings
  from `uvmc2/vracer/src`, `src/` or `/engine/`.

## What is not determined

- The host `us_per_scene` is not the console time; the 300 MHz core-1 effect
  was not measured here.
- The phase percentages come from an instrumented local build and a loaded
  machine; they show the direction, not a console budget.
- The block sizes (32 and 64) and the unroll factor were not tuned beyond this
  workload.
