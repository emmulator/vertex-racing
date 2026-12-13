# SVP pipeline: what the four overlays do (synthesis of the dsh overlay maps)

Sources: docs/research/overlay-<hash>.md (dsh, gate-checked coverage >= 80% of each overlay's ops). Spot-checked by
the orchestrator against the listings (see "Checked" below). Interpretation is medium confidence; the exact
DRAM layout and the 68000 side are not yet read.

| overlay | share of SVP ops | role (per dsh) | evidence checked |
|---|---|---|---|
| b1c7a7f0 | 58.6% | 2D polygon rasterizer: edge clip/step, flat-colour span fill into DRAM via PM4 | no multiply ops; ~64 unrolled `ld EXT4,(r3\|00)` writes in the hot 0000-00d3 block |
| 655090f8 | 19.3% | ROM-to-DRAM row/tile blitter (reads ROM via PM4, writes rows with nibble-overwrite mode 0x4418) | no multiply ops; likely the software framebuffer-to-tile conversion Sega Retro describes (unverified) |
| b541e133 | 10.9% | geometry: 3x4 affine transform, reciprocal-table projection (x*128, y*160), near-plane clip | 36 multiply ops; vertex words read from EXT0 (PM0) |
| 57c08ae6 | 10.4% | same transform/projection/clip code as b541e133, clip-heavy profile | same |

## What it means for an engine
- Screen-space polygons leave the geometry overlays as 6- or 8-word packets (3 or 4 x/y pairs) written through
  `ld EXT0, ...` (dsh's overlay maps call EXT0 "PM0, the 68000 port"). CORRECTION (orchestrator, from
  local/svp/ref/ssp16.c `pm_io`): PM0-PM4 are programmed-memory pointers; once PMC has programmed them, an
  `ld EXTn` access reads/writes memory (DRAM/IRAM/ROM) at the programmed address, and only an unprogrammed PM0
  acts as the 68000 status register. So these packets most likely go to DRAM, from where the rasterizer overlay
  reads them back. UNVERIFIED: the write destination (task 5 of plan 2026-11-14-svp-packets measures it).
  The packet stores are at 0x11e-0x125 and 0x159-0x15e in b541e133 and can be observed without running the
  rasterizer.
- Fill and tile conversion (b1c7a7f0 + 655090f8) are 78% of all SVP ops and are useless for a vector display.
  Running only the geometry overlays is ~21% of 146k ops per 60 Hz frame = about 31k ops/frame = 1.8 M ops/s
  (vs 8.7 M ops/s for everything). Host-cycle estimate for an RP2350 interpreter: ~18-36 M cycles/s (unmeasured).
- Still to read: what the 68000 sends in (command word EC, vertex words, the matrix load at 0x1b5), what it does
  with the returned packets, and the model/track data format in ROM.

## Checked by the orchestrator (not just relayed)
- Listing of b1c7a7f0 words 0038-0083: an unrolled run of `ld EXT4, (r3|00)` (IRAM[0] written through PM4).
- Multiply ops (`mpya/mld/mpys`) per overlay: b541e133 36, 57c08ae6 36, b1c7a7f0 0, 655090f8 0.
- Hot EXT0 reads in b541e133 at 0096-0098 (three vertex words per vertex).

## Results of plan 2026-11-14-svp-packets (tasks 5-8, all gates passed; orchestrator re-derived the headline numbers)
- Packet destination: the geometry overlays' stores at 0x11e-0x125 / 0x159-0x15e are DRAM writes (not a 68000 port):
  34,981 quads + 4,734 triangles over 600 frames = 39,715 polygons in 150 scenes (one scene per 4 frames, ~15 Hz).
  Checked: 22,725+12,256 quad stores and 2,584+2,150 triangle stores per PC, /150 scenes = 264.8 polygons/scene.
- Per scene: 153-365 polygons (mean 265, 12% triangles), 485-1,043 unique 2D edges (mean 764), before any hidden-line
  removal or off-screen culling (coordinates range -15,872..18,654 raw words, so some are off-screen/near-plane).
  The raster proxy saw 200-430 visible strokes, so culling/LOD must remove roughly half to two thirds of the raw edges.
- 68000 side: during the race the 68000 never touches 0xA15000-0xA15004; it writes 0xA15006 (900 times) and talks to the
  SVP through DRAM (flags at 0x30FE02-0x30FE08, one handshake per scene), writing ~3,100 DRAM words per frame (max 12,290).
- Resident SVP code (0x400+): command dispatcher (reads the command word at DRAM word 0x7f04, jump table at 0x0438) and an
  overlay loader at 0x0481; a command-2 sequencer loads the overlays from two-word ROM headers (0x1eb7 rasterizer,
  0x229f blitter, 0x19b5 geometry, plus two more images 0x15b5 and 0x126f). Overlay source offsets verified:
  header word address*2 + 4 = the ROM byte offsets 3d72/4542/336e.
- Not determined: packet order and visibility (painter's order?), what the 68000 uploads each scene, what the two extra
  images do, and whether packets alone reproduce the picture (a host re-render compared with the emulator frame would test it).
