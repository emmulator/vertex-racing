# Overlay b541e133: the SVP's polygon transform/projection pass

This overlay (10.9% of all SVP ops, loaded in 98 frames) is the SVP's geometry stage, not a
rasterizer. For each polygon it receives 3 or 4 vertices from the 68000 through PM0, applies a
persistent 3x4 affine matrix held in internal data RAM 0x10-0x1b (the matrix is loaded from DRAM
through PM4 by the cold 0x1b5 routine), classifies the transformed x and z against thresholds
supplied in data RAM, runs a table-selected clip/reorder handler when a vertex is near the near
plane, then projects each vertex to screen space with a program-memory lookup table (x scaled by
128, y by 160, a 5:4 aspect) and sends the 3- or 4-vertex 2D polygon to the 68000 through PM0
(six or eight words) plus two words to DRAM through PM1. The 0x74 entry is a second, biased
transform variant of the same 3x4 matrix. It does not fill pixels, build a DRAM list, or use
PM4's fill modes; the rasterizer is a different overlay.

Confidence: high for the matrix-vector transform, the projection and the output packet (the
scaling and packet layout are visible in the code); medium for the clip/cull semantics and for
what the 0x74 variant is used for at the job level.

## Hot regions

| range | role | confidence | what it does |
|---|---|---|---|
| 0074-0095 | matrix-vector | medium | reads three PM0 words, adds the words at data RAM 0x1c0-0x1c2, sets the 4th coefficient to 0x20, and runs three 4-term dot products against the persistent 4-word vectors at data RAM 0x10-0x1b; each result is scaled by 4 and stored to r1 |
| 0096-00b7 | matrix-vector | high | reads three PM0 words, sets the 4th coefficient to 0x400 (1.0 in Q10), and runs the same three 4-term dot products; each result is scaled by 16 and stored to r1. This is the per-vertex 3x4 affine transform, with the three matrix rows at data RAM 0x10-0x1b |
| 00b8-00e8 | projection | high | per vertex, reads z then y and x from the vertex buffer, looks up program memory at an index built from z plus the words at data RAM 0x110 and 0x1f3 (shifted right by 5 when the biased z is large), and stores table*y*160 then table*x*128; the 160:128 ratio is the 5:4 screen aspect |
| 010f-0129 | dispatch | high | programs PM1 via PMC (mode 0x0818), writes two words to DRAM, adds 9 to the data-RAM pointer 0x113, sends the 8-word screen-space packet (four x/y pairs) from data RAM 0x08-0x0f to PM0, then returns and starts the 3-vertex projection path (r1/r2 setup and a call to 0x00b8) |
| 01c5-01e8 | clip | medium | scans the 3 or 4 transformed vertices in three-word groups (middle word skipped); sets bit i of the side/far mask when abs(first) is at least the word at data RAM 0x112 or third is at least 0x111, and bit i of the near mask when third is below 0xF4; the side/far mask gates the handler call and the near mask selects it |

The rows cover 82.2% of this overlay's executed ops, computed from `local/svp/hist_b541e133.npy`
with the ranges above (the top blocks merged at routine boundaries).

## Inputs and outputs

- **EXT0 / PM0** is the command/vertex port. It is read at 0036 (the per-polygon command word EC)
  and three words per vertex at 0074-007c and 0096-0098. It is written at 011c (the command word
  EC) and 011e-0125 (the eight-word 2D polygon packet); the triangle path writes six words at
  0159-015e. The 68000 sees these through the XST/PM0 interface.
- **EXT6 / PMC** is written at 0106-0107 and 010f-0110 (address, then mode 0x0818) to program
  PM1; the triangle path does the same at 0141-0142, and the cold 0x1b5 matrix load uses mode
  0x0818 at 01b5-01b6.
- **EXT1 / PM1** is programmed blind at 0111/0116 and receives two data words at 0112/0118; the
  address comes from data-RAM word 0x101 and the written values from the PM1 read and data-RAM
  word 0x113.
- **EXT4 / PM4** is read only by the cold 0x1b5 routine (mode 0x0818) to copy a DRAM run into
  data RAM starting at 0x10; the transform reads the first 12 words of that run as its matrix.
  The hot regions themselves do not touch PM4.
- **Internal data RAM** is the working store: the 3x4 matrix at 0x010-0x01b; the coefficient
  slots 0x100-0x103 (r7|00..11); the vertex buffer 0x0e0-0x0eb; the output buffer 0x008-0x00f;
  the masks 0x0ee/0x0ef; the pointer/counter 0x113; and the parameter words 0x110-0x11d,
  0x1c0-0x1c2 and 0x1f3 (read but not written by this overlay).
- **DRAM address ranges:** not determined. No literal DRAM address appears in the hot code. The
  matrix source and the PM1 destination addresses are computed at run time from PMC and the
  data-RAM words above; the resident loader supplies the base pointers. Output is the 2D polygon
  packet to the 68000 and the two PM1 words in DRAM.
