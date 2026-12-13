# What the 68000 sends to and reads from the SVP

Measured with the instrumented Genesis Plus GX core on the deterministic 600-frame race schedule
(`tools/svp/race.py`). The capture hooks the 68000-side SVP port area (0xA15000-0xA1500F) and the cart
DRAM window (0x300000-0x31FFFF); boot and menu frames are discarded. The log records frame, read/write,
address, value, size, and the 68000 PC at handler entry. Summary JSON: `svp-68k-summary.json`.

## Results

| measurement | value |
|---|---:|
| total accesses | 3,718,574 |
| reads (sum of `by_address`) | 1,844,850 |
| writes (sum of `by_address`) | 1,873,724 |
| port-area accesses (0xA15000-0xA1500F) | 900 (0 reads, 900 writes) |
| DRAM-window accesses (0x300000-0x31FFFF) | 3,717,674 (1,844,850 reads, 1,872,824 writes) |
| distinct DRAM addresses touched | 24,892 |
| DRAM word writes per frame (mean/min/max) | 3121.373 / 0 / 12290 |

The only port address touched is 0xA15006 (900 writes, no reads). The DRAM addresses with the most
activity are the sync words:

| address | reads | writes |
|---|---:|---:|
| 0x30FE02 | 600 | 150 |
| 0x30FE04 | 0 | 150 |
| 0x30FE06 | 0 | 150 |
| 0x30FE08 | 0 | 150 |

All other DRAM traffic is spread over the window; the first 40 accesses of frame 300 are the only
per-value sequence in the summary:

| log # | access | address | value | PC |
|---:|---|---|---:|---:|
| 0 | read | 0x30FE02 | 0 | 0x02491E |
| 1 | write | 0xA15006 | 10 | 0x02598C |
| 2-32 | read | 0x306002-0x30603E | 48059 | 0x025994 |
| 33 | read | 0x306040 | 45056 | 0x025994 |
| 34 | read | 0x306042 | 0 | 0x025994 |
| 35 | read | 0x306044 | 47872 | 0x025994 |
| 36 | read | 0x306046 | 0 | 0x025994 |
| 37 | read | 0x306048 | 47872 | 0x025994 |
| 38 | read | 0x30604A | 0 | 0x025994 |
| 39 | read | 0x30604C | 48048 | 0x025994 |

## What the numbers show

- The SVP command/result registers in the port area are not used during the race: the 68000 never reads
  or writes 0xA15000, 0xA15002, or 0xA15004 in this schedule. The only port write is 0xA15006.
- The race handshake runs through DRAM: 0x30FE02 is read 600 times and written 150 times; 0x30FE04,
  0x30FE06, and 0x30FE08 are written 150 times each. 150 writes over 600 frames is one event per
  4-frame scene; 600 reads is one per frame on average.
- The frame-300 sequence starts with a status read, then a write of 10 to 0xA15006, then a block read
  from 0x306002. This is consistent with stopping the SVP and reading a DRAM-resident result or display
  list, but the counts alone do not prove which side wrote that block.
- The 68000 writes a lot of DRAM (up to 12,290 words in one frame) and reads it back. That traffic is a
  mixture of uploads and result reads; the log does not label the data.

## Not determined

- Whether the 0xA15000/0xA15002/0xA15004 command/result protocol is used outside the race (boot and menu
  frames were discarded).
- The meaning of the values written to 0x30FE04, 0x30FE06, and 0x30FE08: the summary records counts, not
  per-address values. The emulator's own comments describe 0x30FE02 as a done flag and 0x30FE08 as a job
  number, but that is not established by this 68000-side log.
- The exact command semantics, the data layout in DRAM, and whether the DRAM traffic is commands,
  geometry, textures, or output.
- The SVP-side response timing: only 68000-side accesses were recorded.
