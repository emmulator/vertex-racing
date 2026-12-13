# Vector converter in C, checked against the Python v2 rules

## Method

`engine/vector/vec.c` is the v2 converter of `tools/replay/build_scenes.py` in
plain C11 (no allocation, no OS calls).  It maps packet words with
`x = 128 + x_word`, `y = 107 - y_word`, clips polygons with Sutherland-Hodgman
to 256x224, drops back faces (signed shoelace area of the mapped, unclipped
points >= -1e-9) and polygons whose clipped area is below the cutoff, clips
each edge with Liang-Barsky, samples every 1/4 px, and turns each maximal run
of uncovered samples into one segment between the run's rounded pixel ends.
Same-pixel and duplicate pixel pairs are dropped.  The greedy chain rule
extends from an edge's right end and then its left end; chains are ordered from
(128, 112) by nearest end, reversed when the last point is nearer, and split at
255 points with the joint repeated.  The block is the VRS1 layout of
`uvmc2/src/scenes_format.h`.

Visibility is deliberately different from Python.  The work struct
`vec_work_t` is 15,400 bytes and holds a full-resolution 1-bit coverage bitmap:
224 rows x 32 bytes = 7,168 bytes, one bit per 256x224 pixel.  The converter
walks the used polygons last to first.  Each edge sample reads its rounded
pixel through a 3x3 weighted kernel (centre 3, orthogonal 2, diagonal 1,
covered at 10 of 15) and maximal uncovered runs become segments.  After a
polygon's edges are tested, its edges shared with an earlier used polygon are
marked at 4 samples per pixel, then its interior is filled at pixel centres.
The kernel and shared-edge marking approximate the reference's exact,
boundary-inclusive point-in-polygon test; a plain single-pixel lookup keeps
shared mesh edges visible and fragments the runs.

`tools/engine/export_polys.py OUT` writes the 150 recorded scenes from
`render_packets.load_all_packets()` in VRP1: 150 scenes, 39,715 polygons,
657,127 bytes.  `engine/host/vec_check.c` reads that file, converts every
scene at cutoffs 0, 4, 16 and 64, and writes a VRS1 file with the same header
and offset table as `SCENES.BIN` (644,890 bytes, against the reference
`local/replay/SCENES.BIN` at 586,562 bytes).

## Comparison against `docs/research/replay-scenes.json`

Means per scene; ratios are ours / Python v2.

| cutoff | strokes ours | ref | ratio | lit px ours | ref | ratio | blank px ours | ref | ratio |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 0 | 462.49 | 453.86 | 1.019 | 4876.6 | 4974.2 | 0.980 | 1214.2 | 1130.2 | 1.074 |
| 4 | 400.78 | 384.31 | 1.043 | 4626.7 | 4648.5 | 0.995 | 1158.6 | 1081.9 | 1.071 |
| 16 | 310.29 | 294.56 | 1.053 | 4162.4 | 4175.2 | 0.997 | 1081.4 | 1025.6 | 1.054 |
| 64 | 175.65 | 168.19 | 1.044 | 3347.6 | 3357.4 | 0.997 | 893.1 | 866.1 | 1.031 |

The gate bounds are met at every cutoff: strokes within 10%, lit within 5%,
blank at most 1.1x the Python value, and the work struct 15,400 bytes is below
16 KB.  The maxima tell the same story: strokes 597/597, 534/520, 440/414 and
263/260; lit 6003/6277, 5765/5912, 5327/5490 and 4372/4312; blank 1794/1697,
1683/1566, 1515/1566 and 1293/1219.

## Host time

On this x86-64 host at gcc -O2, `export_polys.py` takes about 0.43 s and
`vec_check` 0.61 s wall for 600 conversions (150 scenes x 4 cutoffs).  The
per-scene time inside `vec_convert` was 1410.5, 1205.2, 941.8 and 571.5 us at
cutoffs 0, 4, 16 and 64 in the gate run (repeat runs vary by a few percent).
That is a host measurement, not an RP2350 budget.

## Single precision

The converter computes in `float` (hardware on the RP2350's Cortex-M33 FPU),
except that the unclipped facing test is an exact `int64_t` shoelace of the
packet words, so the back-face set is identical to the double version.
`floor`/`ceil` are comparisons; `sqrtf` is the only libm-looking call left
(the console build adds `-fno-math-errno`, so it is one `vsqrt.f32`).  The
ARM object's only undefined symbols are `memset` and `sqrtf`.

Against a saved double build of the same 600 conversions, 36 blocks differ
(17 scenes): 7 have a different stroke count/chain split and 29 keep the same
strokes with points moved 1 px (23), 2 px (5) or 9 px (1, scene 17 cutoff 64).
The per-cutoff means move by at most 0.11 px: strokes 0 or -0.007, lit -0.008
to -0.022, blank -0.005 to -0.106.

## Scene renders

`local/engine/vec_0.png`, `vec_47.png`, `vec_88.png` and `vec_146.png` show
scenes 0, 47, 88 and 146 at cutoff 0, side by side: our block on the left in
green, the Python v2 block on the right in white.  The car, road and scenery
structure matches.  Ours keeps a few extra long silhouette or shared-boundary
strokes (clearest along the left edge of scene 0) and usually has more
polylines, which is why strokes and blank are a little high while lit is a
little low; the runs that both methods keep end at nearly the same pixels.

## What is not determined

- Whether the kernel weights and shared-edge marking are the best choice for
  other SVP content, or just for these 150 recorded scenes.
- The real RP2350 cost of the 3x3 kernel and the O(E^2) chain scan; only the
  host time above was measured.
- Whether the fixed capacities (896 edges, 448 chains, 1,344 chain points)
  cover every possible scene; only these recordings were exercised, with a
  maximum of 597 strokes and 263 at cutoff 64.
- Whether the four rendered scenes are representative of all 150; no
  per-stroke identity check was made.
- The exact subpixel agreement between the bitmap lookup and Python's
  point-in-polygon test beyond the means in the table.
