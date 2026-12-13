# Does skipping the rasterizer change the game's data, or only its timing?

## Method

Three runs of the live engine from the user's ROM with `--pad-delay 4`, using
our interpreter for the SVP (the rasterizer and blitter are the two skipped
overlays, headers `0x1eb7` and `0x229f`):

```
vr_host ROM --pad-delay 4 --ram F --log-skipped L      # full SVP
vr_host ROM --skip --charge L --pad-delay 4 --ram C    # skip, charged
vr_host ROM --skip --pad-delay 4 --ram S               # plain skip
```

`--log-skipped` writes one little-endian u32 per would-be skip: the ops the
skip drops from the loader entry to the overlay's return, less the sequencer
ops after the loader's `ret` that a skip run still executes.  `--charge`
spends those counts as stalls at the matching firings.  `compare_ram.py`
compares the 600 x 65,536-byte work-RAM dumps byte by byte.

The full run logged 300 events (one raster and one blit per scene), 39,035,690
ops in total; the first counts are `272543 1181 273668 12299 266532 12299`.
The charged run used 189 of the 300 counts (23,909,946 ops) and fired its 126th
SVP scene before the 600 frames ended, so 111 counts were left.  The charge
reproduces the dropped segments' op counts; the run then diverges in the
resident wait loop because the 68000's own work follows the data.

## Runs

```
full:   {"boot_frames": 1820, "host_seconds": 3.2063, "scenes_in_race": 150}
charge: {"boot_frames": 1820, "host_seconds": 2.9450, "scenes_in_race": 125}
skip:   {"boot_frames": 1820, "host_seconds": 3.1413, "scenes_in_race": 136}
```

## Comparisons

```
compare_ram.py F C
{"equal_frames": 237, "first_difference":
 {"a": [3], "addresses": ["0xD8E6"], "b": [4], "frame": 234}}

compare_ram.py F S
{"equal_frames": 136, "first_difference":
 {"a": [3], "addresses": ["0xD8E6"], "b": [2], "frame": 2}}
```

The first differing byte, `0xD8E6`, is the scene-wait counter: the 68000 reads
the SVP done flag at `0x24918` (`tst.w $30FE02`) and, when it is zero, does
`addq.b #1,$D8E6.w` at `0x24920`.  The plain skip is already off by frame 2;
charging holds the counter equal for 234 frames.  After that the car state
follows: speed first differs at frame 242 and position at 307 (time stays
equal on all 600 frames).  The charged run therefore changes the game's data,
not only its timing.

Verdict: data dependency

## 68000 reads of the framebuffer

The 600-frame 68000 access log (`local/svp/m68k_log.npz`, task 26) has
1,844,025 reads in `0x300000-0x30BFFF` and six read-handler PCs.  All are the
VDP upload code at `0x258A4-0x259B0`; the read instructions are the `(A1)+`
loads, and the handler PC is the PC at the access (a few bytes past the load).
The values are copied to the VDP data port (`A5`) or staged in `$D8D6`/`$D8D4`
and then written to the VDP; the routines pause the SVP with `0xA15006=10`
around the copy and release it with `0`.

| logged PC | reads | addresses read | read site and what it does |
|---|---:|---|---|
| `0x258C4` | 743,925 | `0x303942-0x30BFFE` | routine `0x258A4`: `move.w (A1)+,$D8D6.w` at `0x258BC`; word to `$D8D6`, then VDP data port |
| `0x258D6` | 300 | `0x303940/42`, `0x309940/42` | routine `0x258CC`: `move.l (A1)+,(A5)` at `0x258D0`; 32-bit word straight to the VDP data port |
| `0x25902` | 355,200 | `0x3026C0-0x309940` | routine `0x258E2`: `move.w (A1)+,$D8D6.w` at `0x258FA`; word to `$D8D6`, then VDP data port |
| `0x25914` | 300 | `0x3026C0/02`, `0x3086C0/02` | routine `0x258E2`: `move.l (A1)+,(A5)` at `0x2590E` and `move.l (A1),(A6)` at `0x25912`; 32-bit copy to the VDP |
| `0x25994` | 744,000 | `0x300002-0x3086C0` | routine `0x25974`: `move.w (A1)+,$D8D6.w` at `0x2598C`; word to `$D8D6`, then VDP data port |
| `0x259A6` | 300 | `0x300000/02`, `0x306000/02` | routine `0x25974`: `move.l (A1),(A6)` at `0x259A4`; 32-bit copy to the VDP |

The words include the rasterizer's named list heads (`0x300000/1`,
`0x303940/41`, and the even-scene bases) and pixel data.  The routines use the
values only as VDP data; the dependency on the game's state is indirect: the
68000 upload work and the scene-wait counter follow the data, so the SVP and
the 68000 lose their lock-step rhythm.

## What is not determined

- Whether the speed/position divergence comes from the lost pixel/list values
  themselves or from the residual wait-loop timing after the charged segments;
  a control that also forces the resident wait-loop time would separate them.
- The meaning of the six two-word list heads and of the blitter's tile words.
- Whether the 68000 ever consumes a framebuffer word for logic rather than VDP
  display; the log records accesses, not their purpose.
- How the race would behave with the dropped DRAM writes replayed while the
  skip timing is kept.
