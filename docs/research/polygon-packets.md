# Polygon packets per scene (SVP, 600-frame Beginner race)

## What was measured

`tools/svp/packet_stats.py` reads the task-5 programmed-memory log `local/svp/pmwrites.npz` and prints
the JSON committed as `docs/research/polygon-packets.json`.

- Packet-store PCs: the geometry overlays' stores at 0x11e-0x125 (eight words) and 0x159-0x15e (six
  words).  All writes at those PCs come from the two geometry signatures (10129 = b541e133, 10061 =
  57c08ae6).
- A packet is a run of consecutive log records at one of those PC sequences.  Every run matched one of
  the two exact 6- or 8-word PC sequences; no other write interrupts a packet.
- Vertices are the packet's (x, y) word pairs: x is the first word of each pair, y the second (the
  projection code stores y then x; the packet is loaded in memory order).  Values are signed 16-bit.
- Scene definition: scene k is the four consecutive 60 Hz frames 4k..4k+3, so 600 frames are 150 scenes
  (the measured ~15 Hz scene rhythm).  This is a convention: one packet straddles frames 258/259 and is
  assigned to the frame of its first word; both frames are in the same scene.
- Edges: a polygon's perimeter (3 edges for a triangle, 4 for a quad), deduplicated by unordered vertex
  coordinate pair across all packets in the scene.

## Results

| quantity | value |
|---|---:|
| scenes | 150 |
| packets | 39,715 |
| quads / triangles | 34,981 / 4,734 |
| packet words matched / all writes at those PCs | 308,252 / 308,252 |
| polygons per scene mean / min / max | 264.767 / 153 / 365 |
| triangle fraction | 0.119199 |
| unique edges per scene mean / min / max | 764.1 / 485 / 1,043 |
| x range (signed) | -15,872 .. 18,654 |
| y range (signed) | -840 .. 3,265 |

## What the numbers say

- The 6/8-word packet model explains all 308,252 writes at the packet-store PCs
  (`packets_explained_fraction` = 1.0).
- A scene carries about 265 polygons (about 12% triangles) and about 764 unique 2D edges.  Both counts
  vary widely: 153-365 polygons and 485-1,043 edges per scene.
- Packet stores occur in every 4k+2 and 4k+3 frame (150 each), plus 18 of the 4k frames; 4k+1 frames
  never carry them.  That is consistent with the 4-frame scene grouping.
- The coordinate range is much wider than a screen: packets contain off-screen / near-plane projected
  vertices.  The values are raw SVP words, not pixels.

## What is not determined

- Whether the 68000 consumes every packet, and in what order; task 7 measures that side.
- The exact meaning of the extreme coordinates (near-plane clipping vs. unclipped projection) and
  whether the rasterizer later rejects those polygons.
- The scene alignment is a convention.  Shifting the 4-frame windows would change the per-scene min/max
  and edge counts slightly but not the total packet count or the mean.
