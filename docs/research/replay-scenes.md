# Replay scene stroke lists (v2)

One binary file holds all 150 captured race scenes at four polygon-area
cutoffs. It is the input for the UVMC2 replay player (task 20). Task 25
changed the builder's draw rules; the file format and the player did not
change.

- Source data: `local/svp/pmwrites.npz` (ROM-derived, git-ignored).
- Output: `local/replay/SCENES.BIN` (ROM-derived, git-ignored; it is copied to
  the SD card as `VRREPLAY/SCENES.BIN`, an 8.3 name).
- Builder: `tools/replay/build_scenes.py`, which prints the JSON committed as
  `docs/research/replay-scenes.json`.
- C layout: `uvmc2/src/scenes_format.h`.

## Format

Little-endian, no padding.

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | magic `VRS1` |
| 4 | 2 | u16 scene count = 150 |
| 6 | 1 | u8 threshold count = 4 |
| 7 | 4 | u8 thresholds `0, 4, 16, 64` |
| 11 | 2400 | u32 offset table, indexed `[scene][threshold]` |
| 2411 | rest | blocks |

Each block starts with a u16 polyline count. Each polyline is a u8 point count
(2..255) followed by that many `(u8 x, u8 y)` screen pixels. x is 0..255, y is
0..223, y down. A polyline's first point is the blanked move and every further
point is one stroke, so an N-point polyline draws N-1 strokes. A chain longer
than 255 points is split into overlapping pieces that repeat the split point,
so the stroke count is unchanged. The file is 586,562 bytes; the last block
starts at byte 585,802.

## v2 rules

The builder still imports task 18's `map_polygon`, clip, area and sample
functions, but applies these rules in order, per scene and cutoff:

1. Back faces: map each polygon's points to screen pixels and take the
   shoelace signed area `0.5 * sum(x[i]*y[i+1] - y[i]*x[i+1])` (y down). Only
   polygons with signed area below `-1e-9` are used; back-facing and edge-on
   polygons draw nothing and occlude nothing.
2. Visible parts: walk the used polygons last to first. For each clipped edge,
   test every `edge_samples()` sample with `covered_by_any(sample, later)`.
   Each maximal run of consecutive uncovered samples becomes one segment from
   the run's first sample to its last. Round both ends with the existing
   `_pixel`; drop same-pixel segments and exact duplicate unordered pixel
   pairs (keeping the first). Add the used polygon to `later`.
3. Chains: apply the greedy chain rule (start each unused edge, extend from
   its right end then its left end, first unused edge in adjacency order) on
   the rounded pixel endpoints.
4. Order: from pixel (128, 112), repeatedly take the remaining chain with the
   nearest end, reversing it when its last point is nearer; the position
   becomes its last point. Ties go to the lower chain index, then the first
   point before the last. Split long chains with `split_chain` as before.

The clipped-area cutoff is unchanged: a used polygon whose clipped area is
below the cutoff draws nothing and occludes nothing. Coordinates are rounded
to the nearest pixel and clamped after clipping.

## Before and after

Means over 150 scenes. The old numbers are task 25's measurement of the v1
file; the new ones are the committed JSON.

| cutoff (px2) | v1 strokes | v2 strokes | v1 lit px | v2 lit px | v1 blank px | v2 blank px |
|---|---|---|---|---|---|---|
| 0 | 605.64 | 453.86 | 7058 | 4974.23 | 5108 | 1130.24 |
| 4 | 396.88 | 384.31 | 6198 | 4648.49 | 4451 | 1081.95 |
| 16 | 301.05 | 294.56 | 5502 | 4175.15 | 4011 | 1025.65 |
| 64 | 162.33 | 168.19 | 4238 | 3357.40 | 2925 | 866.07 |

## Results

| cutoff (px2) | strokes mean/max | polylines mean/max | points mean/max | lit px mean/max | blank px mean/max |
|---|---|---|---|---|---|
| 0 | 453.86 / 597 | 136.7467 / 190 | 590.6067 / 787 | 4974.2279 / 6277.3013 | 1130.2395 / 1697.444 |
| 4 | 384.3133 / 520 | 123.7133 / 173 | 508.0267 / 693 | 4648.4893 / 5911.7383 | 1081.9499 / 1566.0447 |
| 16 | 294.56 / 414 | 103.08 / 150 | 397.64 / 562 | 4175.1523 / 5489.573 | 1025.6492 / 1565.8596 |
| 64 | 168.1867 / 260 | 64.6267 / 103 | 232.8133 / 363 | 3357.3976 / 4312.0358 | 866.0674 / 1218.5078 |

`points` is the stored point count per scene, i.e. strokes plus polylines.
`lit_px` sums stroke lengths per scene; `blank_px` sums blanked-move lengths
from (128, 112) through the block in file order.

## Checks

Re-running `python3 tools/replay/build_scenes.py` reproduced the committed
JSON. A decoder read the file back: magic `VRS1`, 150 scenes, thresholds
`0, 4, 16, 64`, 600 monotonic offsets, every block consumed exactly, point
counts 2..44, no y above 223, no zero-length stroke, and the final cursor
equal to the file length 586,562. Per cutoff, the decoded strokes, lit and
blank means equal the JSON to four decimals.

## What is not determined

- Whether v2 hides too much on a real tube and in Vectrex_EMU is not judged
  here; the rules are geometric, not a visual-quality test.
- The back-face test trusts the packet winding: any polygon whose mapped
  shoelace signed area is not below `-1e-9` is discarded, including edge-on
  ones, so a wrongly wound front face would vanish.
- Visibility is sampled about every 1/4 px; a covered or uncovered run
  shorter than that can be missed, and the segment ends are then rounded.
- The nearest-end chain order is greedy, not a globally optimal draw order.
- Whether the cutoff-0 worst scene can be drawn at the target rate is a
  player (task 20) measurement, not part of this file.
