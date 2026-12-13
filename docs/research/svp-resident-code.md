# Cart-ROM-resident SVP code and the overlay loader

The SVP keeps a small program in cart ROM at word addresses 0x400-0xffff. Over the 1200-frame race profile
it executed 1,497,617 operations there; the ranges below cover 98.07% of them. The resident code is a
command dispatcher plus an overlay loader. It polls a command word in DRAM, jumps through a handler table,
and a command-2 sequencer loads IRAM code images from two-word headers that sit immediately before each
image in program ROM, then chains through the loaded overlays. The overlays themselves are described in
`docs/research/overlay-*.md`; the overlay-load table is at the end.

## Executed regions

| range | role | confidence | what it does |
|---|---|---|---|
| 0425-0437 | dispatch | high | reads the DRAM command word at word 0x7f04 through PM4, writes an acknowledge 0, then indirect-jumps through the handler table at program word 0x0438 |
| 0481-0889 | loader | high | generic overlay loader: reads a two-word inline header (IRAM destination, word count), programs PM4 for an IRAM write, subtracts the count from 0x0888 to enter a 966-slot unrolled copy, copies the following ROM words into IRAM, and returns |
| 088a-0957 | dispatch | high | command-2 sequencer: writes inline-header addresses (15b5, 126f, 19b5, 1eb7, 229f) to IRAM word 0x100, calls 0481, and chains through overlay entry points and resident setup routines |
| 0d50-0d5a | dram-copy | high | writes eight IRAM words 0xc0-0xc7 to PM4 at DRAM word 0x7f40, then returns |
| 17f3-181e | loader | high | seeds 14 IRAM words 0x10-0x1d and copies a 36-word table from program word 0x181f into IRAM 0x20, then dispatches |
| 1957-19b4 | transform | medium | sets geometry constants and counters in the IRAM F-registers and 0x110/0x112, seeds IRAM 0x3d and 0x47, and chains into the resident helpers and overlay entry 0; the constants' exact meaning is not determined |
| 1d86-1d90 | dispatch | high | reads words from EXT2 and calls the loaded overlay's entry at IRAM word 0x1f, counting down F1 |
| 1dbe-1dcc | loader | high | writes A to three IRAM words starting at 0x3d and three starting at 0x47 (stride 2) through PM4 to seed geometry parameters |
| 1e09-1e10 | loader | high | zeroes IRAM words 0x00-0x3f (64 words) before overlay use |
| 1e12-1e2d | loader | high | initialises IRAM 0x75-0x79 and the program-memory pointer at 0x100, then copies a 40-word table from program word 0x1e4e into IRAM 0xc0 |
| 1e45-1e47 | loader | high | fills 15 IRAM words 0xb1-0xbf with 2 |
| 2283-228f | loader | high | fills 15 IRAM words 0xb1-0xbf with 2 and copies eight words from program word 0x2296 into IRAM 0xc0 |
| 2784-2793 | wait-loop | high | programs PMC for DRAM words 0x7f03 and 0x7f01, polls EXT4 until the word reads 0, writes 0, and returns |

Rows are word-address ranges from `local/svp/rom_resident.lst`; they are disjoint, and the coverage is
the share of that listing's executed operations whose PC falls in one of them.

## Overlay loads

| b1c7a7f0 | 3d72 | 0481 |
| 655090f8 | 4542 | 0481 |
| b541e133 | 336e | 0481 |
| 57c08ae6 | 336e | 0481 |

The loader routine is at word 0x0481. Each overlay is preceded in program ROM by a two-word header: word 0
is the destination IRAM address low 16 bits (0x8000 for IRAM word 0, 0x8240 for IRAM word 0x240) and word 1
is the copy length in words. The sequencer hard-codes the header addresses, so the source is selected by
the sequencer's fixed program rather than by a separate descriptor table. The loader writes header word 0
to PMC, writes the fixed mode word 0x081c (IRAM, increment 1), blind-writes PM4, then subtracts header
word 1 from 0x0888 and jumps into the unrolled copy at that address. The copy body at 0x04c3-0x0888 has
966 store slots; entering at 0x0888 - length copies exactly length words from header + 2 onward into IRAM.

For the four profile overlays this gives: b1c7a7f0 uses header 0x1eb7 (length 945, entry 0x04d7);
655090f8 uses header 0x229f (length 841, entry 0x053f); b541e133 and 57c08ae6 share header 0x19b5
(length 965, entry 0x04c3), which is why they have the same ROM offset. The two extra headers loaded by
the same sequencer (0x15b5 at ROM offset 0x2b6e and 0x126f at 0x24e2) are smaller images: lengths 571 and
285, the second targeting IRAM word 0x240.

## What is not determined

- The 68000-side code that writes the command word at DRAM word 0x7f04 and the meaning of the command
  values. The profile executes only commands 0 (idle), 2 (the overlay chain), 17 and 19 (handshakes);
  the handlers for commands 1 and 3-12 are absent from the executed listing.
- The roles of the two extra images loaded by the sequencer (headers 0x15b5 and 0x126f); they are among
  the one-frame transients and are not classified here.
- The alternate branch at 0x08ff, taken when IRAM word 0x1c8 is nonzero, is absent from the executed
  listing, so the other path is not mapped.
- The consumer meaning of the tables copied at 0x181f (36 words), 0x1e4e (40 words) and 0x2296 (8 words):
  they are loaded into IRAM for the overlays and are not interpreted here.
- The exact meaning of the transform constants seeded at 0x1957: whether they are projection scale, clip
  bounds or something else cannot be decided from the resident code alone.
