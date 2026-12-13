# Re-rendering the SVP polygon packets against the emulator frames

## What was measured

`tools/svp/render_packets.py` turns the geometry overlays' 6/8-word packet stores into screen-space
polygons, and `tools/svp/packet_render_check.py` runs the shared `race.py` schedule on the
instrumented core in `local/svp/core/`, loads `local/svp/pmwrites.npz` (task 5), and compares the
re-rendered packet outlines with the emulator frames.

- Scene k is the four race frames 4k..4k+3 (150 scenes).
- The frame compared with scene k is frame 4k+3 (`frame_offset` 3).
- The metric is the task-9 edge metric: flat-colour boundaries after dedithering and merging small
  regions, 3D viewport only, HUD panels and the black letterbox excluded. `edge_precision` is the
  share of rendered polygon-edge pixels within 1 px of a frame boundary; `edge_recall` is the share
  of frame boundary pixels within 1 px of a polygon edge.
- The reported mapping is the best-fit affine map from packet words to pixels:
  `x = 134 + x/26`, `y = 99 - y/19`, clipped to 256x224. The geometry overlay's nominal x:y
  projection scale (128:160) did not align with the frames; a swapped-axis variant and the
  best-fit map were also tested.

## Results

| quantity | value |
|---|---:|
| scenes checked | 150 |
| frame offset | 3 |
| edge precision median / p10 / min | 0.6937 / 0.6226 / 0.5162 |
| edge recall median / p10 / min | 0.2277 / 0.1862 / 0.134 |
| packets with all vertices outside the viewport | 74 |

## What the numbers say

- Precision is moderately high: the median precision is 0.6937, so most rendered packet-edge
  pixels fall within one pixel of a frame colour boundary. The mapping is therefore placing packet
  vertices on recognizable picture structure, not at random.
- Recall is low: the median recall is 0.2277, so only a minority of the frame's flat-colour
  boundary pixels are near a packet edge. Most colour boundaries in the 3D viewport are not
  explained by the packet outlines.
- Taken together, the polygon packets do **not** by themselves reproduce the picture. They cover
  part of the geometry (enough to align many edges) but leave most of the frame's colour boundaries
  to other sources: the rasterizer's filled spans/texturing, the background/road surface, and
  geometry the packets do not contain.
- The best-fit pixel scale is far from the overlay's nominal 128:160 projection scale. That is
  evidence that the packet words are not simply the final screen-space coordinates in the units the
  overlay map describes, or that the frame's picture includes geometry drawn by another stage.
- The 74 packets with no vertex inside the viewport are clipped or off-screen; partially visible
  polygons are clipped by the renderer. No hidden-surface or painter's-order visibility is applied
  to the edge metric (the filled painter's-order render is available separately in
  `render_packets.render_filled()`).

## What is not determined

- Whether the 68000 consumes every packet and in what order; the log does not show the display list
  or the rasterizer's span fills.
- The exact projection/table units that convert packet words to pixels, and why the empirical fit
  differs from the overlay's 128:160 scale.
- The true scene-to-frame offset: offsets near the scene boundary were hard to distinguish, and the
  chosen offset 3 is a convention consistent with the packet timing, not a unique measurement.
- Whether hidden-surface removal or filled polygons would raise the agreement; the metric scores
  outlines only, so occluded packet edges still count against precision.
- The role of the 74 unplaced packets and whether they are near-plane or off-screen rejects.
