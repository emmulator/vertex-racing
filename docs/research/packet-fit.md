# Per-scene fit of the packet-to-pixel map

## What was measured

`tools/svp/packet_fit.py` fits, for each of the 150 scenes, the four parameters of
`x = ox + x_word*sx`, `y = oy - y_word*sy` by a coarse-to-fine grid search that maximises
F1 = 2PR/(P+R) of task 9's edge precision P and recall R. Scene k is race frames 4k..4k+3 and is
compared with frame 4k+3 (task 9's offset). Task 9's global map `x = 134 + x/26`, `y = 99 - y/19`
is evaluated for every scene and kept when it ties or wins, so no scene can score below it.

The grid (from the JSON notes) is centred on the global map:

- Coarse: sx = (1/26)*{0.50, 0.75, 1.00, 1.25, 1.50}; sy = (1/19)*the same five multipliers;
  ox = 134 + {-24, -12, 0, 12, 24}; oy = 99 + {-24, -12, 0, 12, 24} (625 candidates).
- Refine around the coarse best: scale +/- 0.125 of the global scale in five steps; offset +/- 6 px
  in five steps (625 candidates).
- Fine around the refined best: scale +/- 0.03125 of the global scale in three steps; offset +/- 1.5 px
  in three steps (81 candidates).

The metric is task 9's: dedithered flat-colour boundaries, small regions merged, 3D viewport only,
HUD panels and letterbox excluded. P is the share of rendered packet-edge pixels within 1 px of a
frame boundary; R is the share of frame boundary pixels within 1 px of a packet edge.

## Results

| quantity | task-9 global map | per-scene fit |
|---|---:|---:|
| precision median | 0.6937 | 0.6996 |
| recall median | 0.2277 | 0.2902 |
| F1 median | 0.3447 | 0.4099 |

The per-scene fit raises median F1 from 0.3447 to 0.4099, a gain of 0.0652 (18.91%). Precision
barely changes (0.6937 to 0.6996); recall rises from 0.2277 to 0.2902. The gain therefore comes
mostly from placing more packet edges near frame boundaries, not from making the existing edges
more precise.

Parameter spread across the 150 scenes:

| parameter | p10 | median | p90 | (p90-p10)/median |
|---|---:|---:|---:|---:|
| sx | 0.0276 | 0.0517 | 0.0637 | 0.6983 |
| sy | 0.0658 | 0.0822 | 0.0872 | 0.2603 |
| ox | 108.2 | 131.0 | 158.15 | 0.3813 |
| oy | 87.0 | 99.0 | 102.0 | 0.1515 |
| sy/sx | 1.1602 | 1.5703 | 2.9205 | 1.1210 |

The scales and the x offset are not stable: sx spans 0.0276..0.0637 (p10..p90, a factor of 2.308),
ox spans 108.2..158.15, and sy/sx spans 1.1602..2.9205 (a factor of 2.5172). The y offset is the
most stable (87.0..102.0, around the global 99).

`sy_over_sx` has median 1.5703, which is 0.2019 above the global map's 26/19 = 1.3684 and 0.7703
above 0.8. The geometry overlay's nominal x128:y160 projection implies sx/sy = 0.8, i.e. sy/sx =
1.25, so 0.8 is the inverse ratio; the measured median is also 0.3203 above that nominal 1.25. The
p10..p90 range 1.1602..2.9205 shows the ratio itself is not constant across scenes.

Boundary limitation: in this grid, 26 scenes stop at a sx bound, 40 at a sy bound, 15 at an ox
bound and 0 at an oy bound. For those scenes the fitted value is truncated by the grid, so the p90
values above are lower bounds on the spread, not necessarily interior optima.

## What the numbers say

- The global map is not the per-scene optimum: the median per-scene F1 is 0.0652 higher, mainly
  through recall (0.2277 to 0.2902).
- The fitted parameters are not stable: sx varies by a factor of 2.308 over p10..p90, ox by about
  50 px, and sy/sx by a factor of 2.5172. A single fixed map does not describe the per-scene optima
  well.
- The median sy/sx (1.5703) is nearer 26/19 = 1.3684 than 0.8, but it is not close to either; it is
  also above the overlay's nominal sy/sx of 1.25, and its own spread is large.
- The fit is in-sample: it maximises F1 on the same frame boundaries that score it. Some improvement
  over a fixed map is therefore expected even if the true map is constant, and moving or stretching
  the packet geometry can raise recall by putting edges on more boundaries. These numbers alone do
  not separate a genuinely scene-dependent map from that in-sample effect.

## What is not determined

- Whether the per-scene variation is a real scene-dependent projection or an artifact of maximising
  an edge-alignment score in-sample.
- The true optima for the 26/40/15 bound-limited scenes; the grid truncates them.
- Whether a held-out fit (fit on some scenes, score on others) would show the same improvement.
- Whether the geometry overlay's nominal 128:160 projection would fit better with a different offset
  or scale; the grid is centred on task 9's global map and does not include that scale.
- What the 68000/rasterizer actually does with the packets, and how much of the picture is drawn by
  other stages.
