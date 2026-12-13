# Thin strips as one centre line

## Rule

`vec_set_thin_px(w_q2)` is a file-static setting, default 0 (off).  A *used*
quad is a thin strip after mapping when one pair of opposite edges is both at
least 4x longer than the other pair, and every endpoint of each long edge is
within `w_q2 / 4` pixels of the other long edge's line.  For such a quad the
four edges are replaced by one line from the midpoint of one short edge to the
midpoint of the other.  It uses the ordinary four-samples-per-pixel visibility
sampling and the same colour test, except that the outside colour is read on
both sides and a run is kept when either side passes.  The quad's fill into
the coverage bitmap, and its shared-edge marks, are unchanged.

`engine/host/vec_check.c` takes `--thin W` (quarter pixels, default 0) and
calls the setter before converting.  With `--thin 0` the output is
byte-identical to the previous commit at `--dist 0` and `--dist 45` on both
VRP2 files below.  The race VRP2 was recorded with `vr_host ROM --save-state
S`, then `vr_host ROM --load-state S --polys2 P`.

## Mean strokes (`--dist 45`, 150 scenes)

Race VRP2:

| W (q2) | cutoff 4 | cutoff 16 | cutoff 64 | thin/scene at cutoff 4 |
|---:|---:|---:|---:|---:|
| 0 | 249.70 | 195.59 | 121.08 | 0 |
| 6 | 240.25 | 192.91 | 120.96 | 8.01 |
| 10 | 238.22 | 191.41 | 120.77 | 10.51 |
| 14 | 236.07 | 189.35 | 119.63 | 12.39 |

`local/engine/turn.vrp`:

| W (q2) | cutoff 4 | cutoff 16 | cutoff 64 | thin/scene at cutoff 4 |
|---:|---:|---:|---:|---:|
| 0 | 228.01 | 170.63 | 105.47 | 0 |
| 6 | 215.75 | 168.21 | 105.21 | 8.52 |
| 10 | 212.28 | 165.59 | 104.74 | 11.33 |
| 14 | 209.83 | 163.21 | 103.10 | 12.64 |

At W = 10 the turn's cutoff-4 mean drops from 228.01 to 212.28 (0.931).
The strip count is a `VEC_PROFILE` counter (`thin_strips`), summed over the
150 scenes and divided by 150.  It counts a quad when it is classified and
walked, so a quad skipped as already covered is not counted.  The cutoff-4
numbers come from a local copy of `vec_check.c` whose profile pass converts
at cutoff 4 instead of 16; at cutoff 16 the same runs give 1.52/3.41/5.24 per
scene (race) and 1.59/3.75/5.02 (turn) for W = 6/10/14.

## Host time (best of 3, us/scene, `--dist 45`)

| W (q2) | race, cutoff 4 | turn, cutoff 4 |
|---:|---:|---:|
| 0 | 387.6 | 363.5 |
| 6 | 379.9 | 359.3 |
| 10 | 370.0 | 354.4 |
| 14 | 369.4 | 353.5 |

`local/engine/thin_w0.png` and `thin_w10.png` show turn scenes 59, 71, 83 and
95 at cutoff 4 in a 2x2 grid, 2x size: white strokes over the painted scene
darkened to 45%.  At W = 10 some parallel white lane edges become one line.

## What is not determined

- Whether the game itself treats these quads as one line; this is our
  classification from mapped geometry, not a recorded SVP drawing choice.
- Whether 2.5 px (W = 10) is the right width.  The stroke mean keeps falling
  and the strip count keeps rising through W = 14, with no plateau measured.
- Whether the two-sided colour test matches the game: a real strip may have a
  definite outside side, and reading both sides keeps runs the one-sided test
  would drop.
- Whether leaving the original four shared-edge marks unchanged is right for a
  thin strip; those marks can still suppress a farther polygon's edge.
- Whether the cutoff-4 counts from the local profile copy equal a normal
  build; the counter exists only with `-DVEC_PROFILE`.
- Whether these means hold for another capture, another `--dist`, or the
  console; only the host converter and these two VRP2 files were measured.
