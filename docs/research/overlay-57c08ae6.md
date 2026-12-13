# Overlay 57c08ae6: the SVP's clipped polygon-transform/projection pass

This overlay (10.4% of all SVP ops, loaded in 300 frames) is a geometry stage, not a rasterizer. It
reads command/status and matrix words from PM0, applies a persistent fixed-point 3x4 transform to
vertex data in internal RAM (three 4-term dot products per vertex group), projects each transformed
vertex with a reciprocal lookup table (x scaled by 128, y by 160, a 5:4 aspect), then tests the
resulting vertices against clip thresholds. When the near mask is set, a table-selected handler
reorders the vertices, computes interpolated intersection points, and emits a 3- or 4-vertex 2D
polygon packet to the 68000 through PM0 (six or eight words) plus two words to DRAM through PM1.
The transform/projection/clip routines are the same code as overlay b541e133's; this overlay's
profile is dominated by the transform and by the near-plane clip/reorder path.

Confidence: high for the transform, projection and output packet; medium for the clip/reorder and
interpolation semantics; low for the exact DRAM addresses and the job-level meaning of the 0x74
biased variant.

## Hot regions

| range | role | confidence | what it does |
|---|---|---|---|
| 0000-003e | dispatch | medium | top-level driver: reads PM2/PM0 through PMC, advances the data-RAM pointer 0x113 and the function-pointer list at 0x1f0, calls the 0x74 transform and the 0x1c5 clip scan until the pointer reaches 0x11b |
| 0066-00b7 | matrix-vector | high | two transform variants: 0x74 reads three PM0 words, applies the bias words at data RAM 0x1c0-0x1c2, sets the 4th coefficient to 0x20 and scales results by 4; 0x96 reads three PM0 words, sets the 4th coefficient to 0x400 (1.0 in Q10) and scales by 16; both run three 4-term dot products against the persistent 3x5 block at data RAM 0x10-0x1e |
| 00b8-0126 | projection | high | per-vertex projection: reads z, y, x from the vertex buffer, looks up the reciprocal table at an index built from z minus the parameter at 0x110 plus the table base at 0x1f3 (shifted right by 5 for large z), stores table*y*160 and table*x*128, then writes the 8-word four-vertex packet to PM0 and updates the PM1/DRAM pointer |
| 0127-0165 | projection | medium | three-vertex variant: calls the projection helper three times, writes the 6-word triangle packet to PM0, then dispatches through the EC&7 table at data RAM 0x38 |
| 0167-0195 | math-helper | medium | min/max selection over the words at 0xe8/0xe5/0xe2/0xeb, a sum/4 average, a divide-by-3 via the 0x2aaa constant, and a small PC-indirect dispatch |
| 01a3-01ea | clip | medium | the cold 0x1b5 routine copies a 0x11c-word DRAM block from PM4 into data RAM 0x10; the 0x1c2 scan reads 3-4 transformed vertices in three-word groups, compares abs(first) to 0x112 and third to 0x111 and 0xf4, and sets the side/far mask 0xef and near mask 0xee |
| 01eb-0308 | dispatch | medium | PC-indirect handler table keyed by the near mask: each case selects a cyclic vertex order, calls the 0x338 interpolation helper, updates the vertex slots 0xe0-0xe8, sets EC bit 0x10, and jumps to the projection/output path at 0x127 |
| 0336-0376 | clip | medium | edge-interpolation helper: reads a vertex pair from r1/r2, computes coordinate differences, looks up the reciprocal table at 0x1f3, interpolates and stores two coordinates at the r0 output pointer; used by the clip/reorder handlers |

Covered share of this overlay's executed ops: 97.5% (sum of the eight ranges above, computed from
`local/svp/hist_57c08ae6.npy`; the top three blocks alone are 89.7% and the remaining rows add the
clip/reorder and edge-interpolation routines that matter in this overlay's frames).

## Inputs and outputs

- **EXT0 / PM0** is the command/vertex port. It is read at 0036 (the command word EC), three words
  per transform at 0074-007c and 0096-0098, and written back at 011c; the four-vertex path writes
  eight words from data RAM 0x08-0x0f at 011e-0125, and the three-vertex path writes six words at
  0157-015e. The 68000 sees these through the XST/PM0 interface.
- **EXT1 / PM1** is programmed through PMC (address then mode 0x0818) at 0106-0110 and 0141-014a,
  read at 010a/0145, and receives two data words at 0112/0118 (and 014d/0153); it carries a DRAM
  pointer that the overlay advances by 9 words (7 on the triangle path) per output item.
- **EXT2 / PM2** is read at 0004/0007 as the driver's status/parameter word.
- **EXT4 / PM4** is used only by the cold 0x1b5 matrix load: PMC mode 0x0818 then a 0x11c-word read
  into data RAM starting at 0x10.
- **EXT6 / PMC** programs all of the above; the modes seen include 0x3018 (the entry) and 0x0818
  (the PM1/PM4 data accesses).
- **Internal data RAM** is the working store: the 3x5 matrix/vector block at 0x010-0x01e, the
  coefficient slots 0x100-0x103, the vertex buffer 0x0e0-0x0eb, the masks 0x0ee/0x0ef, the output
  packet 0x008-0x00f, the pointer/counter 0x113, the function-pointer list 0x1f0, the table bases
  0x1f1/0x1f3, the projection parameters 0x110-0x11d and the bias words 0x1c0-0x1c2. The bias
  words and table bases are read but not written by this overlay; the pointer list 0x1f0 is
  advanced by the driver. Their initialization is not determined here.
- **DRAM address ranges:** not determined. No literal DRAM address appears in the hot code; the
  matrix source and the PM1 destination are computed at run time from PMC and the data-RAM words
  above, and the resident loader/68000 supplies the base pointers.
- **Output:** the 3- or 4-vertex 2D polygon packet (screen-space x/y pairs) to the 68000 through
  PM0, two words to DRAM through PM1, and the updated vertex/output buffers in data RAM.
