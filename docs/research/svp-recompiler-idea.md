# Idea, not started: translate the SVP's code to C at build time

Noted 2026-11-17 as the large speed lever if a faster interpreter, the frame loop and 300 MHz
are not enough. Nothing here is built yet.

## Why

On the console (VRCORE, 2026-11-17, skip build, cut 16) a frame took ~115 ms: the SSP1601
interpreter ~58 ms (~65,000 interpreted ops per emulated frame, ~130 CPU cycles per op), the
converter ~15 ms, the 68000 9 ms. The real game needs ~15 scenes/s, about 3.8 M geometry ops/s
(`docs/research/svp-skip.md`: ~255,000 ops per scene with the rasterizer and blitter skipped).
An interpreter at 150 MHz will not reach that; translated code usually runs 5-10x faster.

## What it would be

- The SVP runs no code of its own: its resident code (dispatcher `0x0425`, loader `0x0481`) and
  its overlays (geometry `0x19b5`, raster `0x1eb7`, blitter `0x229f`, plus `0x15b5`, `0x126f`)
  are Sega's code in the cartridge ROM (`docs/research/svp-resident-code.md`, the overlay docs).
  With the skip, the geometry overlay and the resident code are nearly all the work.
- A translator (ours, committable) reads the user's ROM at build time and writes C: one function
  per basic block (or per overlay with a jump table on the PC), registers and flags as C variables,
  the PM/pointer-register memory accesses through the same bus functions as `engine/svp/svp_dsp.c`.
  The interpreter stays as the fallback for any PC the translation does not cover.
- Exactness has ready oracles: `svp_replay` (150 recorded scenes, every DRAM write in order), the
  per-op trace of task 28, and the race comparisons (`vr_host --ram/--polys` against the recording).

## The rule that must hold

The generated C is a mechanical translation of Sega's copyrighted program code: it is
ROM-derived and must never be committed or shared (like `local/`). It is generated into a build
directory (or `local/`) from the user's own ROM by the build, compiled into their `.um2`, and
nobody else's build ever sees it. The translator itself is our code and may be committed.

## Open questions before starting

- How much of the geometry overlay is straight-line code versus PC-relative jumps and
  computed branches; whether self-modifying writes to IRAM occur after an overlay is loaded.
- SRAM: the translated code must fit beside the rest (`docs/engine-console.md`, memory map);
  code size versus speed (one big function per overlay may not fit).
