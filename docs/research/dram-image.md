# Rebuilding the SVP rasterizer's DRAM picture

## What was measured
`tools/svp/dram_image.py` replays the rasterizer overlay b1c7a7f0's PM4 DRAM writes
(`local/svp/pmwrites.npz`, task 5) in log order into a 64K-word DRAM array and decodes a
scene's picture as a 256x224 colour-index image. It compares the decoded image's boundaries
with the frame's flat-colour boundaries using task 9's metric
(`tools/svp/packet_render_check.py`: dedither, label, merge_small, viewport mask, dilate1).
Scene k is race frames 4k..4k+3, compared with frame 4k+3 (frame offset 3); 150 scenes were
checked.

## Layout
The picture is a 256x192 4bpp image. A 32-word DRAM block holds 16 rows of one 8-pixel x-cell:
block = strip*32 + xcell, word = base + block*32 + 2*row + word_in_cell. A cell is 2 words (8
pixels); in a word the high nibble (bits 15-12) is the leftmost pixel and the low nibble the
rightmost. The fill routine's 2-word cells at a 32-word stride are what fixes this cell order.
The picture is double-buffered: even scenes use word base 0x3000 (12288), odd scenes base 0.

The 3D viewport is the picture's 192 rows at screen rows 15..206, i.e. `{x0: 0, y0: 15,
x1: 256, y1: 207}`. The task-9 mask excludes the HUD rectangles inside those rows.

Overwrite mode skips zero nibbles: the SVP doc defines overwrite as writing only the half-bytes
that are not zero, and the replay applies that rule to the fill PCs 0x38-0x77. Of 1,422,631 fill
writes, 62,116 contain a zero nibble, so 124,232 nibbles are skipped. Replacing all nibbles
instead gives F1 0.6488 versus 0.6482, so the frame metric does not distinguish the rule; the
SVP doc's definition is used.

## Results
| quantity | median | p10 | min |
|---|---:|---:|---:|
| precision | 0.5613 | 0.3827 | 0.3169 |
| recall | 0.8109 | 0.7219 | 0.622 |

| hypothesis (same metric, 150 scenes) | median recall | median precision | median F1 |
|---|---:|---:|---:|
| cell-interleaved, cumulative, fill overwrite skips zero | 0.8109 | 0.5613 | 0.6482 |
| linear 4bpp 256x192 | 0.9172 | 0.4465 | 0.5964 |
| nibble order reversed | 0.8312 | 0.5618 | 0.6576 |
| row pairs swapped (r^1) | 0.8291 | 0.5646 | 0.6561 |
| DRAM reset at each scene | 0.7077 | 0.5613 | 0.6040 |
| fill overwrite replaces zero nibbles | 0.8109 | 0.5622 | 0.6488 |
| blitter overlay writes included | 0.8196 | 0.5569 | 0.6566 |

Colour consistency (mean H(frame colour | decoded index) over the first 30 scenes; lower means
each index maps more consistently to one frame colour):

| decode | mean H |
|---|---:|
| cell/MSB-left, sequential rows | 1.7461 |
| nibble order reversed | 1.9783 |
| row pairs swapped | 2.0288 |

## What the numbers say
- Recall median 0.8109: most frame boundaries in the 3D viewport are within 1 px of a decoded
  boundary.
- Precision median 0.5613: about 56% of decoded boundaries are within 1 px of a frame boundary.
  The rest are stale pixels, unwritten background, or boundaries between indices that share a
  frame colour.
- The linear decode has the highest recall (0.9172) but the lowest precision (0.4465) and F1
  (0.5964); it scatters the same words into more boundaries and is not the storage order. The
  cell/MSB-left layout has the lowest colour-consistency entropy (1.7461), so it is the decode
  that maps indices consistently to frame colours.
- Reversed nibbles and row-pair swap score slightly higher boundary F1 (0.6576 and 0.6561 vs
  0.6482) but worse colour consistency (1.9783 and 2.0288), so they are decode artifacts.
- Resetting DRAM at each scene lowers recall to 0.7077 (F1 0.6040): the cumulative replay keeps
  stale pixels from the previous same-parity scene, and those help recall but also produce false
  boundaries.
- Including the blitter raises recall to 0.8196 (F1 0.6566); it is outside the rasterizer-only
  replay.
- The rasterizer draws the road/car but not the sky/background, so the decoded picture is
  incomplete. The black top of the decoded picture is the unwritten region, and its boundary
  contributes to the score.

## What is not determined
- Whether the 68000 or the blitter clears or redraws regions the rasterizer leaves stale, so the
  cumulative precision is a lower bound on the rasterizer's own contribution.
- The exact SVP-index-to-Genesis-palette mapping; the metric uses boundaries, not colours.
- The scene-to-frame timing at the packet/frame boundary; frame offset 3 is the task-9
  convention, not a unique measurement.
- Whether the 32-word block's 16-row order is exactly sequential in hardware; the
  colour-consistency test supports it, but the boundary metric slightly prefers a row-pair swap.
- The DRAM state before race frame 0; the replay starts from a zeroed array.
- Whether the overwrite rule is observable in the frame metric; it is taken from the SVP doc and
  the emulator's pm_io, and the metric is inconclusive.
