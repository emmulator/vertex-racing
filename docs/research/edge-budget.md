# Stroke budget per scene from the SVP polygon packets

## What was measured

`tools/svp/edge_budget.py` reads `local/svp/pmwrites.npz` through task 9's
`tools/svp/render_packets.py` and turns each scene's geometry packets into a
UVMC2 stroke budget.

- Scene k is the four 60 Hz race frames 4k..4k+3, so the 600-frame race gives
  150 scenes.
- Packet order in the log is taken as painter's order: later packets draw over
  earlier ones. Packet words map to the 256x224 frame with task 9's affine map
  `x = 134 + x/26`, `y = 99 - y/19`.
- For each threshold in {0, 4, 16, 64} px, polygons smaller than the threshold
  are dropped first. The remaining polygons are walked backwards; an edge is
  kept if any point sampled along its clipped on-screen segment (about 4
  samples per pixel) is not inside or on the boundary of a later kept polygon.
- Kept edges are chained greedily through shared endpoints. One edge is one
  stroke; one chain is one blanked jump. Commands = 13 x strokes + 5 x jumps.

## Results

| min area (px) | strokes mean / p90 / max | jumps mean / p90 / max | commands mean / p90 / max |
|---:|---:|---:|---:|
| 0 | 650.4067 / 771.3 / 861 | 147.5667 / 179.0 / 192 | 9193.12 / 10899.2 / 12113 |
| 4 | 68.2667 / 85.1 / 102 | 21.58 / 27.1 / 35 | 995.3667 / 1240.2 / 1501 |
| 16 | 46.3533 / 60.0 / 74 | 15.0133 / 20.0 / 25 | 677.66 / 876.5 / 1077 |
| 64 | 33.62 / 44.0 / 58 | 11.4333 / 15.0 / 18 | 494.2267 / 650.2 / 844 |

Raw perimeter edges per scene before any removal: mean 1027.5067, max 1393.

## What the numbers say

- **Threshold 0** keeps every packet, including zero-area and near-zero-area
  packets. It averages 650.4 strokes (p90 771.3, max 861) and 147.6 jumps, or
  9193.1 commands on average. That is above Roger Boesch's 600-line shimmer
  level, and the worst scene's 12,113 commands exceed the SDK's 8,192-command
  list.
- **Threshold 4** drops polygons smaller than 4 px² before visibility. It
  averages 68.3 strokes (p90 85.1, max 102) and 21.6 jumps, or 995.4 commands
  (max 1,501). It is the first tested threshold that reaches the 300-stroke
  rule and fits the 8,192-command list; the worst scene uses 1,501 commands.
- Thresholds 16 and 64 reduce the budget further: 46.4 and 33.6 strokes on
  average, 1,077 and 844 commands at worst. They are safely inside both the
  300-line steady rule and the command list.
- The large step from threshold 0 to 4 shows that most packets are tiny or
  degenerate after mapping: the all-packets case is dominated by edges of
  near-zero-area polygons, and dropping them removes most of the strokes.
- The budget counts only the visible packet edges. The rasterizer's span fills,
  textures, background and HUD are not in the packet log (task 9 found a low
  edge recall), so this is a lower bound on the strokes a UVMC2 port would need
  to reproduce the picture.

## What is not determined

- Whether the game draws every packet edge; the 68000's display list and the
  rasterizer's span fills are not in the log.
- Whether the empirical x/26, y/19 mapping's scale is exact; a different scale
  would change polygon areas, visibility and the budget.
- Whether the log order is the true painter's order; it is the only order the
  capture records.
- Whether zero-area and tiny packets are near-plane rejects or real small
  geometry; the threshold treats them as droppable.
- Whether the 4-samples-per-pixel visibility test matches the game's occlusion;
  an edge with a visible sliver narrower than 0.25 px could be dropped.
- Whether greedy chaining is optimal; a minimum-jump chain decomposition could
  reduce jumps and commands.
- The real beam time of a stroke; the SDK model is a flat 13 commands per
  stroke and 5 per jump, ignoring line length.
- Whether the 8,192-command list is per frame or per scene; the budget is
  applied per scene.
