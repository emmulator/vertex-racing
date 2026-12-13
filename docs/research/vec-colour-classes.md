# Colour classes and a full colour map

## Rule

With a nonzero colour distance, every clipped polygon with at least 3 vertices
and area > 0 is painted into the colour buffer, whether or not it passes the
area cutoff.  The `used` and `edge_poly` bits still come only from polygons at
or above the cutoff, so edge work is unchanged; the paint buffer just has no
holes where a below-cut polygon covers.

Before the colour distance is computed, both colour bytes (the polygon's and
the outside colour) go through `vec_colour_canon[256]` in
`engine/vector/vec_rgb.h`.  These ground bytes map to `0xaa`:

    0xaa 0xab 0xba 0xbb 0xbc 0xcb 0xcc 0xac 0xca
    0x6c 0xc6 0xdd 0xde 0xed 0xee 0x8d 0xd8 0x44 0x49

These road bytes map to `0x77`:

    0x77 0x79 0x97 0x99 0x67 0x76

Every other byte maps to itself.  The distance between two bytes of one class
is therefore 0, and the test no longer keeps the stripe between them.  The
bank's dark blues 0x44 and 0x49 border the ground at the first turn.

## Equivalence

Task 87's converter was byte-identical to the one before it rebuilt with
`PAINT_MIN_AREA 0` and run on a VRP2 whose colours were replaced through the
same table: both VRP2 files at `--dist 0` and `--dist 45`, all four cutoffs.
Painting below the cutoff keeps `--dist 0` byte-identical to task 87 on both
VRP2 files; `--dist 45` differs by design.

## Mean strokes (`--dist 45`, 150 scenes)

| VRP2 | cutoff 0 | cutoff 4 | cutoff 16 | cutoff 64 |
|---|---:|---:|---:|---:|
| race | 307.2 -> 306.7 | 252.3 -> 249.7 | 209.0 -> 195.6 | 138.5 -> 121.1 |
| turn | 298.5 -> 288.3 | 238.7 -> 228.0 | 189.9 -> 170.6 | 130.8 -> 105.5 |

The numbers are task 87 -> below-cut painting.  At cutoff 16 the ratios are
195.6 / 209.0 = 0.936 (race) and 170.6 / 189.9 = 0.898 (turn); at cutoff 64
the turn ratio is 105.5 / 130.8 = 0.806.

## Host time

Best of three `vec_check` runs at cutoff 16, `--dist 45`, race VRP2: 315.7
us/scene before, 330.1 after (ratio 1.046).  The extra time is the paint pass
for below-cut polygons.

## What the user saw

The first-turn bank drew a fan of lines: long stripes of ground colours built
from small polygons, read as sky through unpainted holes.  Tasks 87 and 88
removed most of it; task 89 turned the lane lines and tyre streaks into single
lines.  The user reported "much less noise in the curves" and a better-looking
ferris wheel.

## What is not determined

- Whether the class bytes are complete: the list comes from the stripes seen
  in this turn capture, and another track section may use bytes not listed.
- Whether the console keeps its frame time with every polygon painted: the
  2026-11-26 logs measure picture intervals (`pacing.md`), not the converter's
  own share.
- Whether painting all polygons matches the game's own colour image; this is
  our converter's paint pass, not a recorded SVP colour buffer.
