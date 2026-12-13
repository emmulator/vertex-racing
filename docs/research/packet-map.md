# Packet words are screen pixels about the screen centre

## What was measured

`tools/svp/packet_map.py` measures, for each of the 150 race scenes, the three-parameter map

    x_px = cx + s * x_word
    y_px = cy - s * y_word

by a per-scene grid search that maximises task 9's edge F1. The metric is imported from
`packet_render_check.py`: dedithered flat-colour boundaries in the 3D viewport, HUD panels and
letterbox excluded. Scene k is the four race frames 4k..4k+3 and is compared with frame 4k+3
(task 9's offset).

The search is deliberately bounded: s in [0.85, 1.15] step 0.01, cx in [118, 138] step 1 and
cy in [95, 120] step 1. There is no free scale ladder and no separate x/y scale, so the search
tests the claim that packet words are screen pixels about the centre, rather than re-fitting an
unconstrained affine map.

Packet outlines are drawn in log (painter's) order. For each scale they are rendered once on a
canvas that covers every shift in the grid; integer translations of that canvas then give the
exact frame-space edge image at every (cx, cy), so the grid is cheap and the rasterisation does
not change between candidates.

## Results

| parameter | median | p10 | p90 |
|---|---:|---:|---:|
| s | 1.01 | 0.98 | 1.06 |
| cx (px) | 129 | 126.9 | 135.1 |
| cy (px) | 111 | 109.9 | 112 |

| edge F1 | median | p10 |
|---|---:|---:|
| fixed map (s=1, cx=128, cy=107) | 0.5034 | 0.4539 |
| per-scene best | 0.5763 | 0.5305 |

Scenes scored: 150. Scenes whose best point lies on a search boundary: 15.

## Stability

- **s is not stable**: p10..p90 is 0.98..1.06, a width of 0.08, above the 0.05 threshold.
- **cx is not stable**: p10..p90 is 126.9..135.1, a width of 8.2 px, above the 4 px threshold.
- **cy is stable**: p10..p90 is 109.9..112, a width of 2.1 px, within the 4 px threshold.

The y placement is therefore tightly measured across scenes; the scale and the x offset vary more
than the stability criterion allows. This spread is reported as is: the per-scene optima are not
one constant map.

## Single map to use

The medians give the single map:

    x_px = 129 + 1.01 * x_word
    y_px = 111 - 1.01 * y_word

It is within measurement resolution of one screen pixel per packet word about the screen centre:
s is 1.01 (0.01 from 1), cx is 129 (1.5 px from the 127.5-px horizontal centre) and cy is 111
(0.5 px from the 111.5-px vertical centre). The fixed map scores 0.5034 median F1 and the
per-scene fit scores 0.5763, a median gain of 0.0729 (p10 gain 0.0766).

## What the numbers say

- The packet words are screen pixels about the screen centre: the measured scale is near 1 and
  the offsets are near the centre, not the small per-axis scales of task 9's unconstrained
  edge-search artefact.
- The fixed map is a valid baseline but not the per-scene optimum. Every scene's best is at least
  its fixed score because the fixed point is inside the grid, and moving s, cx and cy raises the
  median F1 by 0.0729.
- The x offset and the scale are the loose parameters (8.2 px and 0.08 spread), so the single map
  is an approximation; the y offset is the reliable one (2.1 px spread).
- 15 of 150 scenes stop at a search boundary, so their fitted values are truncated by the grid
  rather than interior optima.

## What is not determined

- Whether the s/cx spread is real per-scene geometry, an effect of the edge-F1 dilation tolerance,
  or the in-sample nature of fitting and scoring on the same boundaries.
- Whether the packet words carry a fixed sub-pixel phase, or a per-scene projection that the
  three-parameter map absorbs.
- How much of the frame comes from the packets rather than the rasterizer's filled spans; the
  metric scores outlines only.
- Whether a held-out evaluation (fit on some scenes, score on others) keeps the 0.0729 gain.
