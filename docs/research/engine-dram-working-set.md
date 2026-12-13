# SVP DRAM working set in the 600-frame race

Measured with `vr_host ROM [--skip] --pad-delay 0 --dram-profile FILE` on the ROM and our
interpreter; counters are `-DMD_PROFILE` only and are reset after the 1,820-frame boot.  A page is
512 DRAM words (1 KB).  "Page" is also the KB offset; byte address = 0x300000 + 1024*page.

## Per-op totals

| run | interpreted ops | SVP reads | SVP writes | SVP accesses/op | 68000 reads | 68000 writes |
|---|---:|---:|---:|---:|---:|---:|
| `--skip` | 36,797,000 | 255,628 | 287,125 | 0.0147 (r 0.0069, w 0.0078) | 1,650 | 1,872,624 |
| full | 87,510,304 | 1,697,293 | 3,085,629 | 0.0547 (r 0.0194, w 0.0353) | 1,650 | 1,872,624 |

## Coverage of SVP and 68000 accesses

The smallest set of 1-KB pages whose counts reach the share, merged into address-contiguous ranges:

| run | 90% | 99% | 100% |
|---|---|---|---|
| `--skip` SVP | 22 KB: 48-52, 59-74, 91 | 56 KB: 48-52, 59-109 | 74 KB: 48-53, 59-126 |
| full SVP | 55 KB: 2, 4, 6-23, 26, 28, 30-52, 59-61, 63-65, 68, 70-71, 73 | 108 KB: 0, 2, 4, 6-24, 26, 28, 30-52, 59-119 | 121 KB: 0, 2-24, 26-53, 59-127 |
| 68000 (both) | 44 KB: 0-43 | 49 KB: 0-47, 61 | 53 KB: 0-47, 59-63 |

## Top 20 SVP pages (page = KB, total SVP accesses)

`--skip`: 63 112045; 48 77301; 49 61121; 61 60456; 50 44098; 60 43734; 59 40432; 62 12138;
51 8489; 64 6194; 65 3308; 71 2171; 70 2149; 68 1969; 73 1899; 52 1798; 69 1747; 67 1743;
74 1741; 72 1702.

full: 48 251562; 49 157848; 50 145896; 32 138499; 8 136584; 41 112603; 40 112411; 16 112301;
17 111525; 35 109019; 11 108628; 42 107586; 18 107383; 34 106295; 10 105408; 19 104409;
43 104348; 44 102905; 20 102531; 21 101202.

## What the pages hold

- 0-47: the 256x192 4bpp framebuffer, double-buffered at word 0x0000 (odd scenes) and 0x3000
  (even scenes), plus the six named list heads (0x0000, 0x1360, 0x1ca0, 0x3000, 0x4360, 0x4ca0).
  In full this is the rasterizer's pixel traffic; the 68000 uploads 38,400 words per page here.
- 48-53: geometry PM0 output packets at 0x6000-0x6BFF (screen-space polygon words); the 68000
  reads this list in GPGX, and the rasterizer zeroes 0x6000 and uses it as scratch in full.
- 59-62: the 68000's per-scene input list at 0x7600-0x7DFF, read by the geometry overlays.
- 63: resident handshake: done 0x7f01, sync 0x7f03, command 0x7f04, branch word 0x7f07 and the
  eight-word copy at 0x7f40; the dispatcher polls 0x7f04 here.
- 64-127: geometry PM1 output list at 0x8000-0xFDFF (two words per item, 9-word stride); the
  rasterizer consumes it in full, while the skip still writes and pointer-reads it.

Hot set: pages 48-52 and 59-109 (56 KB) hold 538,210 of 542,753 SVP accesses in skip mode
(99.16%); a single contiguous range 48-109 (62 KB) holds 538,341 (99.19%).

## ROM program memory

| run | ROM instruction fetches | ROM data reads | fetches/op | data/op |
|---|---:|---:|---:|---:|
| `--skip` | 1,460,075 | 1,308,347 | 0.0397 | 0.0356 |
| full | 1,268,907 | 1,458,886 | 0.0145 | 0.0167 |

The remaining fetches come from IRAM (0.9603/op skip, 0.9855/op full): the overlays run from IRAM,
so most instruction traffic is not ROM.

## What is not determined

- The 68000 side of this host does not run the GPGX-recorded VDP-upload reads (1,844,850 in
  `docs/research/svp-68k-protocol.md`); only 1,650 reads reach the DRAM window (six list heads,
  150 each, and 600 done-flag reads).  Why the host's VDP stub skips that path is not determined.
- Whether the 68000's 38,400-writes-per-page upload into 0-47 is texture, background or command data;
  the log records addresses, not meaning.
- The exact list-item meaning in 48-53 and 64-127 (packet words vs pointer entries); the ranges come
  from the PM0/PM1 write PCs and the 9-word pointer stride, not from decoding the list contents.
- Whether the skipped geometry's pointer reads in 64-127 are needed for the full run's list state;
  task 42 measures that dependency.
- The full run's counters include the tail of the boot/menu image that is still executing when the
  600 race frames start; the skip run does not run it.  The per-scene recordings exclude it.
