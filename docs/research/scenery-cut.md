# A harsher cut for green scenery, measured by stroke class

## Method

`vec_set_scenery_mult(k)` (file-static, default 1, clamped to 1..8) multiplies
the area cutoff of a *scenery* polygon: one whose colour byte has both nibbles
in 0xa..0xc, the green palette indices.  Its area test becomes
`min(255, cutoff_px2 * k)`; no other rule changes.  With k = 1 the converter is
byte-identical to the previous commit.

`engine/host/vec_check.c` takes `--scenery K` (default 1) and calls the setter
before converting.  The VRP2 was recorded with `vr_host ROM --save-state S`,
then `vr_host ROM --load-state S --polys2 P`; every run below uses
`--dist 45`.

`tools/engine/stroke_classes.py VRP2 VRS1` paints each scene's polygons into a
256x224 colour-byte image with PIL in file order (area-0 polygons skipped),
mapping x = 128 + px, y = 107 - py.  For each stroke (a consecutive pair of a
polyline) it takes the midpoint and unit normal and reads the colour 2 px to
each side; off-screen or unpainted is sky.  A side is road (0x67 0x69 0x76
0x77 0x79 0x96 0x97 0x99), white (0x22 0x28 0x82 0x2e 0xe2), green (both
nibbles 0xa..0xc), sky or other.  A stroke is road when either side is road or
white, else scenery when either side is green, else other.  The table is the
mean strokes per scene over the 150 scenes.

## Mean strokes by class (`--dist 45`)

| K | cutoff | road | scenery | other | total |
|---:|---:|---:|---:|---:|---:|
| 1 | 4 | 120.39 | 126.05 | 104.23 | 350.67 |
| 1 | 16 | 89.63 | 101.37 | 91.06 | 282.06 |
| 1 | 64 | 51.29 | 45.21 | 64.68 | 161.19 |
| 2 | 4 | 120.35 | 124.71 | 104.05 | 349.11 |
| 2 | 16 | 86.35 | 83.00 | 89.52 | 258.87 |
| 2 | 64 | 48.69 | 35.92 | 63.41 | 148.01 |
| 4 | 4 | 118.15 | 114.22 | 102.27 | 334.64 |
| 4 | 16 | 82.65 | 69.98 | 88.52 | 241.15 |
| 4 | 64 | 47.39 | 30.73 | 62.34 | 140.47 |

At cutoff 16, k = 4 drops the total from 282.06 to 241.15 (0.855, inside the
0.90 target) but the road class from 89.63 to 82.65 (0.922, a 7.8% drop), so
the 5% road target misses.  The plan's fallback applies; see
`docs/superpowers/blocked-task-86.md`.

`local/engine/scenery_k1.png` and `scenery_k4.png` show scenes 22, 52, 67 and
107 at cutoff 16 in a 2x2 grid, 2x size: white strokes over the painted scene
darkened to 45%.  At k = 4 the green triangles and banks lose their edges while
the road and lines stay.

## What is not determined

- Whether both nibbles should count as green: with both the tool gives 35.9%
  scenery at k = 1, cutoff 16; counting either nibble gives 40.4% (113.91),
  closer to the plan's ~41%.  The task's both-nibbles rule is what is measured
  above.
- Whether a different scenery cut or class rule can keep the road class within
  5%; k = 2 still drops road to 86.35 (0.963 of k = 1) and k = 4 to 0.922.
- Whether painting every polygon in file order matches the converter's own
  cutoff-filtered paint pass; this measurement paints all non-degenerate
  polygons, so the image is the same for every K.
- Whether these means hold for other race VRP2 captures, other `--dist` values
  or the console; only this capture and the host converter were measured.
