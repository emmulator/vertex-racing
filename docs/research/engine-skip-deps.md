# What the race reads that only the skipped rasterizer and blitter write

Diagnosis only: no engine fix.  Measurements use the race-start state S written by
`vr_host ROM --save-state S`, then `--load-state S --no-input`.  The default boot/race
run (no state file) is used only for `--skip-deps`.

## Polygon counts per scene

`--polys` scenes, every 10th; full SVP vs task-40 `--skip`:

| scene | full | skip |
|---:|---:|---:|
| 0 | 293 | 293 |
| 10 | 266 | 208 |
| 20 | 238 | 174 |
| 30 | 248 | 182 |
| 40 | 258 | 162 |
| 50 | 262 | 69 |
| 60 | 260 | 33 |
| 70 | 252 | 22 |
| 80 | 237 | 10 |
| 90 | 238 | 15 |
| 100 | 250 | 18 |
| 110 | 266 | 36 |
| 120 | 249 | 25 |
| 130 | 261 | 17 |
| 140 | 240 | 15 |
| 149 | 236 | 14 |

Mean over scenes after the 50th: full 247.9, skip 20.2 (0.082x); whole run full 251.0,
skip 74.4.  The skip drains to about 10-20 and stays there; the full run stays about 240-290.

## `--skip-deps` words, grouped by meaning

`vr_host ROM --skip-deps deps.jsonl` (full SVP, default boot + drive schedule) wrote 1,652
JSON lines, every one `"writer": "raster"`; no blit-written word was read by a non-raster/blit
reader in this run.

- **0x8000-0xFD70, every 16th word (2,008 slots): the geometry output list.**  Geometry
  writes the first word of a slot as a sequence/valid marker (recorded stores at program word
  0x112 and 0x14D, values 1, 2, ...), then its packet words; the rasterizer consumes the slot
  through PM0 and clears that first word to 0 (recorded stores at write PC 0x389, 27,776 of
  them, all zero, covering 0x8000-0xFD70 step 16).  Geometry reads the first word back at
  0x10A (1,448 words) and 0x145 (200 words) before reusing a slot; reader header is 0x19B5.
- **0x1360-0x1361 and 0x1CA0-0x1CA1: two rasterizer list heads read by the 68000** at
  68000 PCs 0x5914 and 0x58D6 (two words each).  They are rasterizer output consumption, not
  geometry input.  The other four heads (0x0000, 0x3000, 0x4360, 0x4CA0) are rewritten by the
  68000 before it reads them, so they do not qualify.
- No resident-code reads qualified.

## Evidence that the first words are the dependency

At the end of the 600-frame race, the 2,008 slot first words are 141 nonzero in the full run
and 1,676 nonzero in the skip: the full run clears them, the skip leaves stale markers.  A
temporary diagnostic (not committed) zeroed those 2,008 words after every race frame in a skip
run.  The per-scene polygon counts then matched the full run exactly (mean 251.08 vs 250.95;
after scene 50, 247.9 vs 247.9; the table above is identical), while the same skip without the
forcing drains as shown.  The temporary commands were `--dump-dram` for the snapshots and
`--force-clear` for the forcing; both were reverted before the commit.

Dependency: the rasterizer's clear-to-zero of the geometry list's first words at 0x8000-0xFD70
(16-word stride; recorded clear stores at PC 0x389) is what frees slots across scenes.  The
geometry overlay reads those words at program word PCs 0x10A and 0x145; when `--skip` leaves
them nonzero the list never frees and the geometry stops adding polygons, which is the drain.
The blitter is not implicated in this run, and the 68000's two list-head reads do not change
the polygon count.

## What is not determined

- Whether the first word is exactly a sequence counter, a valid flag, or both; the compare at
  0x10A is against 0x11A after `+1`, which looks like a list-full sentinel but was not decoded.
- Whether forcing only the slots the full run actually cleared would suffice; the diagnostic
  cleared all 2,008.
- Whether a different drive schedule or pad delay exposes blit-written dependencies; this run
  had none.
- What consumes the 68000's two list-head reads (the host's VDP stub does not run the upload).
