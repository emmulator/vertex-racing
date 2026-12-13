# Overlay 655090f8: the SVP's ROM-to-DRAM tile blitter

This overlay (19.3% of all SVP ops, 272 frames) is a **ROM-to-DRAM tile/texel blitter**, not a 3D
transform. Its hot code reads packed data from the cart ROM through PM4 (read mode 0x0807, bases
0x8000, 0x80f0 and 0x9130 with different strides) and writes rows into DRAM through PM4 using the
nibble-overwrite mode 0x4418. A command loop polls PM2/EXT2, a five-word descriptor at DRAM word
0x0006 supplies the source address/mode and count, and a separate scan tracks min/max coordinates
before the outer driver follows a PM1/PM4 pointer chain. The pattern is an upload/blit pass that
feeds the rasterizer with converted tile rows; it contains no `mld`/`mpya` matrix chain.

Confidence: medium-high for the blit/tile-convert role (the PM4 read/write modes and address
arithmetic are clear from `local/svp/ref/ssp16.c`), medium for the command/driver interpretation,
and low for the exact DRAM layout used by the 68000.

## Hot regions

| range | role | confidence | what it does |
|---|---|---|---|
| 0000-0021 | dispatch | medium | top-level command loop: polls EXT2/PM2, advances the pointer at IRAM 0x0004 by 8 words, and jumps through the function-pointer table at IRAM 0x01f0 |
| 0023-0037 | dram-copy | high | reads a five-word DRAM descriptor at word 0x0006 via PM4 mode 0x0818, keeps its source address/mode and count/value in IRAM, then enters the copy loop at 0215 |
| 0039-00e4 | tile-convert | high | unrolled tile-row upload loops: take indices from the r0 stream, call 0278/0298/02a8 to fetch a row from ROM, write it through PM4 to the r7 destination, and advance r7 by 0x20 words (or 2 in the short variant) |
| 0210-0266 | tile-convert | medium | inner copy loop at 0215: adjusts the destination address by F6, programs the PM4 source/destination, and copies count words with the nibble-overwrite mode 0x4418 |
| 0294-02a6 | tile-convert | high | per-row address setup at 0298: turns a tile row index into a ROM address (base 0x80f0, stride 0x20 words, mode 0x0807) and jumps to the 0215 copy loop |
| 02a8-02dd | tile-convert | medium | alternate row-setup paths: stash the address/mode in IRAM 0x0007/0x0008 and run the same PM4 copy loop with one-word and row-count variants |
| 02f2-0308 | dram-copy | medium | constant fill: writes 0x1111 through PM4 mode 0x4018, then derives a PM4 address from the 0x01e0 flag and calls the copy loop |
| 0367-037b | clip | medium | coordinate scan: reads pairs from the r0 stream, tracks min/max in IRAM 0x0106/0x0107, and returns when the negative terminator is reached |
| 037c-039c | dispatch | low | outer driver: reads PM0 status and PM1, programs PM4, and calls the 0097 blit routine once per list entry |

The rows cover 90.4% of this overlay's executed ops, computed from `local/svp/hist_655090f8.npy`
with the ranges above.

## Inputs and outputs

- **EXT6 / PMC** is written throughout to program PM4: two successive writes set the address and
  then the mode. It is also read at 0381/038a to obtain the current pointer/mode state.
- **EXT4 / PM4** is the main data port. It reads packed data from ROM with mode 0x0807 (bank 7,
  increment 1) at bases 0x8000, 0x80f0 and 0x9130, and writes DRAM with modes 0x0818 (increment 1),
  0x4418 (cell increment, nibble overwrite) and 0x4018 (cell-increment fill). Blind accesses install
  the programmed address/mode pair.
- **EXT0 / PM0** is polled as status/data at 0046, 005d, 00de, 016a, 0173, 0198, 01a2 and 037c, and is
  written as 0 at 0387-0388. **EXT2 / PM2** is the top-level command/ready word polled at 0004 and
  000b. **EXT1 / PM1** is read at 038d-038e as the next DRAM pointer in the driver chain.
- **Internal RAM** is working store: 0x0000 and 0x0010-0x0011 hold descriptor fields; X/Y hold the
  descriptor's source address/mode; 0x0004-0x0005 the stream pointer/count; 0x0007-0x0008 the alternate
  address/mode stash; 0x00f0-0x00f9 address/status scratch; 0x0106/0x0107 the coordinate min/max;
  0x01e0 the fill flag; 0x01f0 the dispatch pointer.
- **DRAM addresses:** the only literal DRAM address in the hot code is the descriptor at word 0x0006.
  All destination ranges are computed at run time from IRAM pointers (r7 and the r0/r3 lists) and are
  **not determined**; no literal destination range appears in this overlay. Output is packed
  pixel/tile words written into DRAM, plus PM0 status back to the 68000.
