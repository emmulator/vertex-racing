# Overlay b1c7a7f0: the SVP's 2D span/rasterizer overlay

This is the biggest overlay in the profile (58.6% of all SVP ops, 523 frames). Mechanically it is a
**2D polygon rasterizer/edge engine**, not the 3D transform: it consumes lists of 2D points, clips and
subdivides edges, computes fixed-point interpolation terms, and writes flat-color pixel spans into DRAM
through the PM4 external register. The 52% first region is an unrolled DRAM fill: it writes the packed
16-bit word held in IRAM word 0x0000 into up to 64 PM4 cell slots (2-word cells, 32-word stride), in
nibble-overwrite mode, then writes one masked word. The packed word is two 8-bit pixel values (built as
`(X*Y*2) & 0xff | X`), so this is flat-shaded span filling, not list building. The overlay contains no
`mld`/`mpya` matrix chain; the only multiplies are seven reads of the P register (`ld A, P` /
`add A, P`, which recompute `P = X*Y*2`), used for edge/interpolation increments. The remaining hot
regions parse 0x75/0x76-marked point streams, assemble two clipped vertex lists, and drive a DRAM linked
list through PM0/PM1/PM4.

Confidence: medium (high for the fill and DRAM traffic, medium for the clip/edge interpretation, low for
the outer driver). The exact DRAM layout and the meaning of the 0x75/0x76 codes are not proven from this
listing alone.

## Hot regions

| range | role | confidence | what it does |
|---|---|---|---|
| 0000-00d3 | scanline-fill | high | derives a PM4 address/mode from RAM 0xf0-0xf8, then fills a DRAM span with the packed word in IRAM[0]: up to 64 PM4 cell slots (2-word cell, 32-word stride, nibble overwrite), ending with one masked word |
| 00d5-00ee | dispatch | low | parses a point/command stream from the r0/r1 buffers, tests values 0x75/0x76, and calls the midpoint helper 2df at a 0x75 crossing |
| 00fe-0142 | edge-step | medium | walks the same stream in reverse, appends x/y pairs to the r2 buffer, emits 0x75/0x76 markers, and calls 2df at a 0x76 crossing |
| 019a-01f3 | clip | medium | builds two zero-terminated vertex lists from the RAM1 lists at r4/r5, inserting 0x76 terminators and 0x00/0xff codes selected by the 0x123/0x125 flags |
| 0274-02b4 | edge-setup | medium | computes fixed-point edge terms (X*Y*2 via P, table lookups from F6/F7), stores them to IRAM[0] and IRAM[3], then loops over spans calling 0x0000 and accumulating two 32-bit values in 0xf0/0xf1 |
| 0336-0376 | clip | medium | classifies endpoints as 0/1/2, calls the midpoint intersection helper, and tracks min/max coordinates in 0x106/0x107 |
| 0378-039c | dispatch | low | outer driver: reads PM0 status, follows a DRAM pointer chain through PM1/PM4, and calls the list builder at 0x0097 once per entry |

Covered share of this overlay's executed ops: 88.5% (sum of the seven ranges above, computed from
`local/svp/hist_b1c7a7f0.npy`; the rows are exactly the top blocks from `blocks_b1c7a7f0.txt`, plus
merging the adjacent tail blocks into 0378-039c).

## Inputs and outputs

- **PM4 / EXT4** is the main DRAM data port. The fill writes through it at 0038-0077 and 0080-0082; the
  list builder reads through it at 0097-00d1. The write direction is programmed with a blind PM4 access,
  and the PMC mode words used include 0x4418 (DRAM write, cell increment, nibble overwrite) and 0x0818
  (DRAM write, increment 1).
- **PMC / EXT6** is read and written throughout to set the PM4 address and mode, and to hand addresses to
  PM0/PM1. Reading it also shifts the two-write address/mode state machine.
- **PM0 / EXT0** is read at 037c (the 68000 command/status word) and written as 0 at 0388.
- **PM1 / EXT1** is read at 038d-038e; the word fetched from DRAM is then used as the next PMC address,
  so this is a linked-list walk through DRAM.
- **Internal RAM/IRAM** is the working store: scratch words 0x0000-0x0003 and 0x0100-0x0103 are the fixed
  r3/r7 slots; 0x0075-0x0076 and 0x0122-0x0125 hold stream values/flags; 0x0088-0x008f and 0x0090-0x00a0
  are loop/vertex buffers; 0x00e8-0x00ee hold masks and status; 0x00f0-0x00f8 hold interpolation terms
  and 32-bit accumulators; 0x0104-0x0109 hold saved pointers/codes. Program memory is read as a data table
  through `ld X, (A)` / `ld Y, (A)` (for example the table base at 0x01f3).
- **DRAM address ranges:** not determined. The code computes them at run time from the IRAM scratch words
  above and from the linked-list words it reads; no DRAM address appears as a literal in this overlay.
  The 68000/resident loader supplies the base pointers.
- **Output:** flat-color span/pixel words and linked-list updates in DRAM, plus PM0 status to the 68000.
