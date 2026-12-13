# Stroke budget per scene with the pixel map

## What was measured

`tools/svp/edge_budget_px.py` repeats task 10's stroke-budget method with the
packet-to-pixel map measured by task 17. It imports task 10's clipping,
visibility and chaining functions from `tools/svp/edge_budget.py` unchanged.

- Scene k is the four 60 Hz race frames 4k..4k+3, so the 600-frame race gives
  150 scenes.
- Task 17's per-scene medians are s=1.01, cx=129, cy=111, but its stability
  test puts s and cx outside the allowed spread (widths 0.08 and 8.2 px), so
  the plan's fallback map is used: `x = 128 + x_word`, `y = 107 - y_word` on
  the 256x224 frame.
- For each threshold in {0, 4, 16, 64} px, polygons smaller than the threshold
  are dropped. Later packets draw over earlier ones. An edge is kept if a point
  sampled along its clipped on-screen segment (about 4 samples per pixel) is
  not inside or on the boundary of a later kept polygon.
- Kept edges are chained greedily through shared endpoints. One edge is one
  stroke; one chain is one blanked jump. Commands = 13 x strokes + 5 x jumps.
- The horizon band repeats the threshold-4 counts after dropping visible edges
  whose both clipped endpoints lie at or within 6 px below the scene's horizon
  row. The horizon row is the row in the top half with the most mapped
  packet-edge pixels; across the 150 scenes its median is 97.

## Results

| min area (px) | strokes mean / p90 / max | jumps mean / p90 / max | commands mean / p90 / max |
|---:|---:|---:|---:|
| 0 | 605.64 / 733.7 / 808 | 133.86 / 166.0 / 177 | 8542.62 / 10393.9 / 11309 |
| 4 | 396.88 / 517.0 / 565 | 102.3 / 134.0 / 146 | 5670.94 / 7366.5 / 8000 |
| 16 | 301.0533 / 393.1 / 433 | 81.72 / 110.1 / 119 | 4322.2933 / 5630.0 / 6204 |
| 64 | 162.3333 / 227.1 / 257 | 47.8733 / 66.0 / 76 | 2349.7 / 3271.5 / 3721 |

Raw perimeter edges per scene before removal: mean 1027.5067, max 1393.

Horizon band at threshold 4 (within 6 px below the scene's horizon row):

| | mean / p90 / max |
|---|---:|
| horizon row (px) | 98.0667 / 102.0 / 111 (median 97) |
| edges dropped | 34.2933 / 59.0 / 79 |
| strokes | 362.5867 / 474.1 / 519 |
| jumps | 98.9467 / 131.0 / 144 |
| commands | 5208.36 / 6807.8 / 7447 |

## What the numbers say

- **Threshold 0** keeps every packet: 605.64 mean strokes, max 808, and up to
  11309 commands. The mean is above the 600-line shimmer level and the worst
  scene is above the 8,192-command list.
- **Threshold 4** drops small packets: 396.88 mean strokes (p90 517.0, max
  565), 102.3 jumps and 5670.94 commands on average. The worst scene uses 8000
  commands, inside the 8,192-command list; the worst stroke count 565 is below
  the 600-line shimmer level, but the 396.88 mean is above the 300-stroke steady
  rule.
- **Threshold 16** is still just above the 300-stroke rule at the mean
  (301.0533), with max 433 and max commands 6204.
- **Threshold 64** is the first tested threshold inside both limits: 162.3333
  mean strokes (max 257) and 2349.7 mean commands (max 3721).
- **The horizon band** removes 34.2933 edges per scene on average (max 79) and
  lowers threshold 4 to 362.5867 mean strokes and 5208.36 mean commands. That is
  still above the 300-stroke rule at the mean, but the worst scene's 519 strokes
  and 7447 commands stay below the 600-line and 8,192-command limits.
- The threshold-0 to threshold-4 step is moderate (605.64 to 396.88 mean
  strokes): with pixel-scale polygons, most packets are large enough to survive
  a 4 px² cutoff.

## What is not determined

- Whether the game draws every packet edge; the rasterizer's span fills,
  textures, background and HUD are not in the log, so this is a lower bound on
  the strokes a UVMC2 port would need to reproduce the picture.
- Whether task 17's unstable s and cx would change the budget materially; the
  fallback uses scale 1 rather than the 1.01 median and a fixed offset.
- Whether the top-half row with the most mapped edge pixels is the true horizon,
  and whether a 6 px band below it is the right cut.
- Whether the log order is the true painter's order; it is the only order the
  capture records.
- Whether greedy chaining is optimal; a minimum-jump chain decomposition could
  reduce jumps and commands.
- Whether the 8,192-command list applies per scene or per frame; the budget is
  per scene.
- Whether threshold 4 (or 64) is the right cutoff for near-plane rejects and
  small geometry.
