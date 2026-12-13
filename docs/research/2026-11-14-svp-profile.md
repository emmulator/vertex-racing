# Virtua Racing (Genesis, SVP): what the chip does per frame

Goal of this repository (vertex-racing): find out whether a Vectrex/UVMC2 version of Virtua Racing can be built
from the Genesis game's own polygon data, and what engine that would need. Started 2026-11-14.

## Measured (Genesis Plus GX + op counters, Beginner course, gas held)
- SVP ops per 60 Hz frame: mean 145,622 (min 31,028, max 195,126) over 900 frames; 8.7 M ops/s; the chip is idle
  about 24% of the offered cycles. Scene updates at ~15 Hz (1-frame, 3-frame rhythm); ~580,000 ops per scene.
- 99% of ops run from SVP internal RAM (words 0x000-0x3ff): four code overlays, loaded by the game
  (58.6% / 19.3% / 10.9% / 10.4% of ops over 1200 frames; seven one-frame transients are overlay loads).
- DRAM words changed per 60 Hz frame: mean ~5,500, max ~12,000 (DRAM also holds the SVP's output).
- Visible-edge proxy from rendered frames (12 frames): 200-430 strokes per frame (coarse/moderate), clouds
  excluded; see the handoff ~/handoffs/2026-11-14-vr-edge-count/.
- MAME 0.289 (flatpak) aborts on an assertion with this cart even with svp.bin present; the profile therefore
  uses Genesis Plus GX (tools/svp/ssp16-instrumentation.patch).

## Tools (tools/svp/)
- `lr.py`: headless libretro harness (ctypes). `capture.py`: runs the race, records per-overlay PC histograms
  and overlay dumps into local/svp/. `listing.py`: annotated listings with MAME's unidasm (`-xchbytes`).
- Build the core: clone libretro/Genesis-Plus-GX, `git apply tools/svp/ssp16-instrumentation.patch`,
  `make -f Makefile.libretro`; the counters are not exported (link.T), `capture.py` reads them via `nm`.
- local/ is git-ignored (ROM-derived): the ROM, overlay dumps, listings, the built core.

## Open questions
1. Which overlay is the polygon fill, and where does the post-projection polygon list live?
2. Can a Vectrex/UVMC2 engine take that list (skip fill and tile conversion) and run a native transform?
3. Cost of interpreting SSP1601 on the RP2350 (estimate only: ~90-175 M host cycles/s, unmeasured).
