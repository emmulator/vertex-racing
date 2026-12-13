# The converter in slices

`vec_convert_begin(w, polys, n, cutoff_px2, dist_min, out, out_max)` records
the inputs and clears the per-scene buffers.  `vec_convert_step(w, units)` does
at most `units` units of work and returns 1 when the scene is finished;
`vec_convert_result(w)` returns the block length or 0.  All state is in
`vec_work_t`; `vec_convert()` is begin, step until done, result.
## Units per phase
| phase | one unit |
|---|---|
| used pass (`setup`) | one polygon |
| shared-edge pass | one polygon |
| walk (edges + fill) | one polygon |
| endpoint index | one edge |
| `build_chains` | one chain |
| `order_chains` | one chain |
| block-length count | one chain |
| block write | one chain |

A step spends its units across phase boundaries; phase-entry memsets are not
units.
## Step report
`vec_check P OUT --dist 45 --step 8 --step-report` times every step at cutoff
16 and reports the largest step / scene total.  On the race polygons from
`vr_host --load-state S --skip --polys2 P` (and with `--svp-batch 32`), the
medians are 0.0706 / 0.0714 and the p90s 0.1081 / 0.1056.  Outputs with
`--step 1`, `8` and `64` are byte-identical to the one-call conversion, and
the one-call output is byte-identical to HEAD's for dist 0 and 45.

## Extra vec_work_t bytes
The chain scratch (`tmp`, `before`, `order`, `reverse`) shares the union with
the colour/painted buffers, which are dead after the walk.  The state fields
and the two 128-byte polygon bitmaps add 352 bytes on the host (79,856 to
80,208) and 340 bytes on the console (79,856 to 80,196); the four former
file-scope chain scratch arrays are gone, so `__bss_end__` is 0x20078C98 /
0x20078D98 (150/300 MHz), under 0x2007B800.

## What is not determined
The per-step cost on the RP2350, and whether a 20 ms refresh can take a step
of a chosen size; that is task 81's measurement.
