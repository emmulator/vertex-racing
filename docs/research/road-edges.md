# Road edges at full brightness

## Rule

`vec_set_road_bright(on)` is a file-static setting, default 0 (off).  With a
nonzero colour distance and the setting on, an edge run is a *road edge* when
the canonicalised polygon colour and the outside colour are the road byte
0x77 and the ground byte 0xaa, in either order.  A thin strip's centre line
is never a road edge.  Each edge keeps the bit, and `build_chains` only joins
edges of one kind; ordering is unchanged.
With the setting on, every chain is split at 127 points instead of 255 (the
joint is repeated, as before), so bit 7 of a point count is free.  A road
chain's count byte carries bit 7; `draw_block.c` masks it with `& 0x7f` and
draws that chain at `VR_Z_ROAD` (default 127) instead of `VR_Z_OTHER`
(default 90, the old `DRAW_BRIGHT`).  The HUD keeps `VR_Z_OTHER`.
`main.c` calls `vec_set_road_bright(VR_ROAD_BRIGHT)` before `vpy_init()`;
the Makefile defaults are `VR_ROAD_BRIGHT=1`, `VR_Z_ROAD=127`,
`VR_Z_OTHER=90`.
`engine/host/vec_check.c` takes `--road-bright B` (default 0) and masks bit 7
when it reads block counts with the setting on.  With `--road-bright 0` its
output is byte-identical to the previous commit at `--dist 0` and `--dist 45`
on both VRP2 files below.  The race VRP2 was recorded with
`vr_host ROM --save-state S`, then `vr_host ROM --load-state S --polys2 P`;
every run uses `--dist 45`.
## Mean strokes and chains (`--dist 45`, 150 scenes)

Race VRP2:

| cutoff | strokes off | strokes on | road strokes on | chains off | chains on |
|---:|---:|---:|---:|---:|---:|
| 0 | 306.70 | 306.70 | 19.71 | 140.50 | 145.79 |
| 4 | 249.70 | 249.70 | 19.99 | 122.39 | 126.65 |
| 16 | 195.59 | 195.59 | 13.72 | 101.25 | 103.79 |
| 64 | 121.08 | 121.08 | 6.35 | 63.21 | 64.31 |

`local/engine/turn.vrp`:

| cutoff | strokes off | strokes on | road strokes on | chains off | chains on |
|---:|---:|---:|---:|---:|---:|
| 0 | 288.28 | 288.28 | 24.13 | 122.57 | 127.07 |
| 4 | 228.01 | 228.01 | 22.66 | 105.01 | 108.53 |
| 16 | 170.63 | 170.63 | 18.51 | 85.66 | 88.46 |
| 64 | 105.47 | 105.47 | 9.55 | 55.05 | 56.11 |

Strokes do not change: splitting a chain repeats a joint but adds no stroke.
At cutoff 16 on the turn, road strokes are 18.51 (gate needs 10), strokes are
unchanged at 170.63, and chains grow from 85.66 to 88.46 (1.033, gate allows
1.35).

## What is not determined

- The console cost of the extra outside-colour sample per kept run and of the
  extra intensity changes; only host conversion time was measured.
- Whether 0x77/0xaa covers every road/ground byte: the canonical classes come
  from one turn capture.
- Whether 127 is the right road intensity on the console's beam, and whether
  the 127-point split is needed for any chain that is not a road chain.
- Whether a duplicate pixel pair should take the first run's road bit (our
  choice) or OR the bits of every run on that pair, and whether these means
  hold for another capture, another `--dist`, or the console.
