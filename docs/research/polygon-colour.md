# Which SVP word is a polygon's colour
## What was measured
The geometry overlay 0x19b5 writes a header word to record slot R at PC 0x11c
(quads) or 0x157 (triangles), then 8 or 6 packet words.  The rasterizer
b1c7a7f0 reads the slot's first word at PC 0x98, stores it in RAM0[7], and its
span fill (PCs 0x38-0x77) writes the packed word from RAM0[0].  Slot reuse
means the latest PC 0x11c store at R is not always the word the rasterizer
reads, so this measurement uses the value actually read at PC 0x98 and links
the fills that follow it through `on_dram_read`.  `vr_host --colour-json`
records, per rasterizer-read record, the header and every fill word before the
next record read; the map uses the first 300 race frames and is tested on the
last 300.

## Result
| quantity | full run | `--skip` |
|---|---:|---:|
| records (PC 0x11c/0x157 stores) | 40,426 | 40,426 |
| records filled | 15,130 | 0 |
| distinct read headers | 134 | 134 |
| distinct fill words | 49 | 0 |
| header present | 1.0000 | 1.0000 |
| map entries | 32 | 0 |
| match, train (frames 0-299) | 0.9798 | - |
| match, test (frames 300-599) | 0.9645 | - |

Colour source: the high byte of the rasterizer's record header word (the DRAM
word read at PC 0x98, written at PC 0x11c/0x157); colour = (H >> 8) & 0xff,
and the fill word is that byte repeated (0xNNNN) or a dither pair with the
same high byte (e.g. 0xab00 -> 0xbaba or 0xabab).

## The map and the match
The map key is the high byte in the high half of a word (0x0100, 0x0200, ...,
0xff00); the value is the most common fill word for that key in the first 300
frames, e.g. 0x2800 -> 0x2828, 0x8800 -> 0x8888, 0xab00 -> 0xbaba.  The JSON
has all 32 entries.

A record can use more than one fill word: the low byte of the read header
selects a dither pattern, so the same colour appears as a solid word and as
checkerboard pairs (0xbaba/0xabab, 0x2828/0x8282, ...).  The 0.9645 test
fraction counts a record when the map's word is one of the fill words it used.
Requiring its single most common word falls to 0.7734; the best possible
single-word map on the test set is 0.8068 (oracle).  The header determines the
colour byte, not one unique fill word.

## How it was confirmed
The full run used `vr_host ROM --save-state S` then `--load-state S
--colour-json`; the `--skip` run used the same state with the rasterizer
skipped.  `make -C engine host` is warning-free and `svp_replay` still matches
150/150 scenes.  Without `-DMD_PROFILE`, md.c compiles to the same .text
(4204 bytes) as HEAD~1.
## Colour in the polygon list
Task 68's collector remembers the last PC 0x11c/0x157 store (DRAM word R, word
H) while overlay 0x19b5 is loaded and gives a packet started at R+1 `H >> 8`;
other packets get 0xff.  `--polys2` writes VRP2 with `u8 n, u8 colour`.

## The painting order
The overlay files each packet in a depth table: PC 0x112 stores the bucket
count at B and PC 0x118 the record address R at B + count (triangles:
0x14d/0x153).  Painting by descending slot address (ties in emission order)
raises the every-third-scene pixel match from 0.5373 to 0.5548 (median
0.6067 to 0.6571, better in 92%); `--polys2` now emits that order.

## What is not determined
- Whether the colour byte is a Genesis palette index, RGB332, or a VDP palette
  index; the dither table and the low-byte pattern selector are not decoded.
- Why a given record chooses one dither variant; it may depend on span
  position, edge order, or the slot's previous contents.
- Whether the 32 map keys cover every header outside the race.
- Whether PC 0x98 always matches the record it fills in every scene; this
  measurement only shows the race's 15,130 filled records.
- The exact scene/frame boundary of the train/test split (300 frames is the
  task's split, not a hardware boundary).
