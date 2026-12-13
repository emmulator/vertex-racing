# Packet-to-pixel map against the rasterizer's decoded picture

## What was measured

`tools/svp/packet_fit_dram.py` repeats task 11's per-scene fit of
`x = ox + x_word*sx`, `y = oy - y_word*sy`, but the ground truth is task 14's decoded 4bpp
index picture (`tools/svp/dram_image.py`) instead of the emulator frame. Packet scene k is
race frames 4k..4k+3; 150 scenes were used. The decoded picture is the 256x192 cell-interleaved
buffer placed at screen rows 15..206, with exact colour-index boundaries, task 9's 3D viewport
mask, and no dedithering, HUD or sprites. The decoded pictures are rebuilt by replaying the
rasterizer's sig-2517 PM4 DRAM writes once and snapshotting the cumulative DRAM array at each
scene boundary; the snapshots were checked against `dram_image.replay_dram()` for scenes 0, 50
and 149.

The metric is task 9's: P is the share of packet edge pixels within 1 px of a decoded boundary,
R is the share of decoded boundary pixels within 1 px of a packet edge, and F1 = 2PR/(P+R).
Task 9's global map `x = 134 + x/26`, `y = 99 - y/19` was evaluated for every scene and kept
when it tied or won, so no per-scene F1 is below the global map's.

## Scene offset

The packet-to-DRAM scene offset was measured with the global map:

| offset | scenes | global F1 median |
|---:|---:|---:|
| -1 | 149 | 0.3076 |
| 0 | 150 | 0.3124 |
| +1 | 149 | 0.3088 |
| +2 | 148 | 0.3097 |

Offset 0 is the best, so packet scene k is compared with decoded scene k. The four medians span
only 0.0048 F1, so the offset is not strongly resolved by this metric.

## Results

| quantity | global map | per-scene fit |
|---|---:|---:|
| precision median | 0.8828 | 0.8069 |
| recall median | 0.1902 | 0.6406 |
| F1 median | 0.3124 | 0.6940 |

The per-scene fit raises median F1 by 0.3816, mostly through recall (0.1902 to 0.6406);
precision falls from 0.8828 to 0.8069.

## Parameter spread

| parameter | p10 | median | p90 | (p90-p10)/median |
|---|---:|---:|---:|---:|
| sx | 0.8314 | 1.7578 | 5.8257 | 2.8412 |
| sy | 1.0707 | 7.3618 | 18.4737 | 2.3640 |
| ox | 86.0 | 134.0 | 182.0 | 0.7164 |
| oy | 99.0 | 243.0 | 395.8 | 1.2214 |
| sy/sx | 0.1760 | 5.1487 | 13.6295 | 2.6130 |

Every spread is well above 10% of the median, so the per-scene parameters are not stable. The
fitted scales are also far above the global map: sx median 1.7578 versus the global 1/26, sy
median 7.3618 versus the global 1/19. The sx range 0.8314..5.8257 spans a factor of 7.0 and the
sy range 1.0707..18.4737 spans a factor of 17.3. The sy/sx median 5.1487 is far from the global
26/19 = 1.3684 and from the geometry overlay's nominal 1.25.

Median F1 is 0.6940, below 0.8, so F1 is not high.

## Grid and bound limitation

The grid was widened from task 11's. It uses a factor-2 coarse scale ladder from 0.25x to 256x
the global scale, coarse offsets -256..+256 px, proportional scale refinement (+/-50%, +/-12.5%,
+/-3.125%) and offset refinement (+/-128, +/-32, +/-8 px). The reachable bounds are sx
0.0041..17.1346, sy 0.0056..23.4474, ox -290..558 and oy -325..523. In this grid, 2 of 150
scenes (1.3%) stop at a bound, both at the sx bound; the sy, ox and oy bound counts are 0. This
is below the 10% target.

## What the variation tracks

Pearson correlations with log-measurable scene properties:

| fitted quantity | scene index | polygon count | packet x span | packet x centre |
|---|---:|---:|---:|---:|
| sx | -0.3639 | -0.4655 | -0.3427 | 0.3219 |
| sy | 0.4797 | 0.1642 | 0.5137 | -0.3741 |
| ox | 0.1658 | 0.1039 | 0.1791 | -0.1164 |
| oy | 0.5830 | 0.1758 | 0.5986 | -0.4736 |
| sy/sx | 0.4514 | 0.2243 | 0.4482 | -0.3713 |

The y offset and y scale track the scene index and the packet x span moderately (0.5830 and
0.5986 for oy; 0.4797 and 0.5137 for sy). The x scale correlates negatively with polygon count
and y span (-0.4655 and -0.4378). The x offset is nearly uncorrelated with all measured
properties (scene index 0.1658, x centre -0.1164). So the variation is partly explained by the
scene index and the packet's coordinate range, but no single measured property explains it, and
ox is not explained at all.

## What the numbers say

- The per-scene fit improves F1 over the global map, but the parameters are not stable: the
  scales span more than a factor of 7 (sx) and 17 (sy), and the sy/sx ratio is far from the
  global ratio.
- The fitted scales are much larger than the global map and put most packet vertices far
  off-screen. Because the fit maximises F1 on the same decoded boundaries it scores, and
  stretching packet edges raises recall, these values are an in-sample edge-alignment optimum,
  not necessarily a physical packet-to-pixel projection.
- The decoded picture is incomplete: the rasterizer does not draw the sky/background and the
  cumulative replay keeps stale pixels, so not every decoded boundary is a packet edge. This
  gives the stretch more boundaries to align with.
- The variation tracks the scene index and packet coordinate range for oy/sy and sx, but not for
  ox; the numbers alone do not separate a real scene-dependent projection from the in-sample
  effect.

## What is not determined

- Whether the per-scene variation is a real scene-dependent projection or an artifact of
  maximising an edge-alignment score in-sample.
- The true optima for the 2 scenes that still stop at the sx bound.
- Whether a held-out fit (fit on some scenes, score on others) would show the same improvement.
- The exact packet-to-DRAM projection used by the rasterizer; the fit is an affine approximation
  with only four parameters.
- The true pipeline latency: offset 0 is marginally best, but offsets -1, +1 and +2 are within
  0.0048 F1.
- How much the decoded picture's stale pixels and missing sky/background affect the boundaries
  and the fitted parameters.
