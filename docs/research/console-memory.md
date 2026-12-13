# Console memory plan

Measured on the 150 MHz build.  `vr_host --load-state S --pad-delay 4` ran 600
frames; `--m68k-hist` and the plain run produced byte-identical RAM dumps.  The
histogram sums 2,943,339 instructions (2,943,200 with `--skip`).  The ELF and
map below are the default `make -C uvmc2/vracer all` outputs.  KB here is 1024 B.

## SRAM map by component

| component | bytes | KB |
|---|---:|---:|
| `m68kops` (handler code + tables) | 235,232 | 229.7 |
| game (`main.c`, incl. `g_md` + `g_work`) | 126,344 | 123.4 |
| SDK (incl. command lists) | 67,192 | 65.6 |
| Rust bus | 15,134 | 14.8 |
| converter (`vec.c`) | 14,640 | 14.3 |
| pico-sdk | 13,191 | 12.9 |
| FatFs | 12,319 | 12.0 |
| VPy (`vpy.c`, incl. `s_sb`) | 11,120 | 10.9 |
| machine (`md.c` + `md_state.c`) | 10,488 | 10.2 |
| SVP interpreter | 6,793 | 6.6 |
| other | 6,903 | 6.7 |
| Musashi CPU/softfloat | 5,491 | 5.4 |
| libc | 1,696 | 1.7 |

Sections: `.text` 309,896 B, `.rodata` 47,376 B, `.data` 1,028 B, `.bss`
162,736 B.  `__bss_end__ = 0x2007F400`, 356 B below the 0x2007F564 gate limit.
`.heap` is 2,048 B and the two dummy stacks are 2,048 B each.

Key symbols: `g_md` 96,768 B = 65,536 B work RAM + 8,192 B Z80 RAM + 17,408 B
packet buffers (two 512-polygon scenes, 17 B each) + 5,632 B SVP/other state.
`g_work` 15,400 B, `s_cmds` 27,600 B (two 4,600-command lists), `s_sb` 10,240 B
(1,024 strokes), FatFs BSS 1,126 B plus 11,193 B of code/rodata.

## 68000 handlers

2,008 handlers exist; 193,698 B of handler code.  Only 240 ran, using 20,838 B.
They are concentrated: 138 handlers cover 99% (11,514 B) and 197 cover 99.9%
(16,386 B).  1,768 never ran, 172,860 B.  The 35 68010+-only handlers are
4,364 B and executed zero instructions (the ROM is a 68000 program).

## Work RAM, Z80, packets and VPy

Work RAM has 64 1-KB pages; 17 saw traffic.  The 600-frame run made 1,353,123
reads and 499,119 writes; 13 pages hold 99% of those 1,852,242 accesses.  Page
63 alone has 460,736 accesses (234,118 read, 226,618 write), page 0 is read-only
with 367,676 reads.  The hot region is the stack/globals at the top and low
work RAM, not a uniform 64 KB.

Z80 RAM traffic is tiny: 165 reads and 3,048 writes.  The largest completed
scene held 357 polygons; VPy queued at most 375 strokes in a frame (logged peak
from the `PSRAM_CODE_TEST` run, 1,189 frames).

## Run-once code

`md_state.c` (save/load), `uvm2_wizard.c`, `uvm2_options.c`, `uvm2_hud.c` and
`uvm2_text.c` contribute 12,322 B.  They run at boot, race start, save or in
menus, not per race frame.

## PSRAM execution

A 4 KB checksum loop copied through the uncached alias and called through the
cached XIP window returned the same checksum as its SRAM twin:
`VRCORE psram ok=1 sram_us=192 psram_us=191` in Vectrex_EMU.  This proves the
execution path, not real hardware; **real hardware must confirm it**.  A block
linked at a PSRAM load address is not loaded by the stock multicart loader
(the SDK says a PSRAM payload is not a module and the multicart does not load
it), so a card file read at start is the way code gets there.  The SDK's
`uvm2_monitor_load` already reads `MONITOR.BIN` from the card into PSRAM; the
same read/write path applies.

Memory plan: move the 1,768 never-run handlers (168.8 KB, including the 35 68010+-only handlers' 4.3 KB) to PSRAM via a card-file read at start; 0 us/frame measured, 0 until an unseen opcode runs; move the 12.0 KB run-once group to PSRAM; 0 us/frame in the race, slower only at boot/save; shrink `s_sb` from 1,024 to 512 strokes, freeing 5.0 KB; 0 us/frame at the measured 375-stroke peak; shrink the packet buffers from 512 to 384 polygons each, freeing 4.25 KB; 0 us/frame at the measured 357-polygon peak; trim the two command lists from 4,600 to 4,200 commands, freeing 2.34 KB; 0 us/frame, still above the ~4,000-command stall point.  Do not move `g_work` (15.0 KB) or the hot work/Z80 RAM: that code/scratch needs SRAM.

## What is not determined

- Real-hardware PSRAM execution and its timing; the 192/191 us result is the
  emulator only.
- Whether the multicart loader honours a PSRAM load address.  The SDK's
  `memmap_psram.ld` leaves that as an open question; the card-read path above
  does not depend on it.
- The per-frame cost of executing cold 68000 handlers from PSRAM: zero here
  because none ran, but an unseen opcode would pay XIP fetch latency.
- Whether 68010+-only handlers are unreachable in every scene of this ROM; none
  ran in these 600 frames.
- The exact split of the 5,632 B `g_md` remainder between SVP state and other
  `md_t` fields.
