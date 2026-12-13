# SVP programmed-memory writes (600-frame Beginner race)

## What was measured

- The instrumented Genesis Plus GX core (`local/gpgx`, patch `tools/svp/ssp16-pmwrites.patch`) logs every
  write through a programmed PM pointer from the memory-mode branch of `pm_io`.  Each record is the PM register,
  the destination space (DRAM, IRAM, ROM, other), the word address, the value, the word address of the writing
  instruction, and the overlay signature at write time.
- `tools/svp/pmwrite_capture.py` runs `tools/svp/race.py` (boot, menu, Beginner race, gas held with periodic
  steering) and records frames 0-599.  Boot and menu writes are dropped before frame 0.  The ring is drained
  after every frame, so a wrap cannot drop a frame's writes.
- The rebuilt core is `local/svp/core/genesis_plus_gx_libretro.so`.  The gate re-runs the capture, and the
  per-frame SVP op counts match `local/svp/ops_ref.json` over all 600 frames.
- Outputs: `local/svp/pmwrites.npz` (one row per write) and `local/svp/pm_ops.json` (per-frame op counts).
- Overlay hashes are the run-time IRAM fingerprints used elsewhere in `docs/research/`.  `pm_summary.py` maps
  the known signatures to those hashes; writes under an unrecognised signature would be labelled `sig:<n>`.

## Results

Total logged writes: 3,190,047 over 600 frames.

| space | writes |
|---|---:|
| DRAM | 2,646,101 |
| IRAM | 543,946 |
| ROM | 0 |
| other | 0 |

Top 12 writer PCs.  All 12 rows are overlay b1c7a7f0, space DRAM.

| pc | count | addr_min | addr_max |
|---|---:|---:|---:|
| 0x02b | 196917 | 0 | 24574 |
| 0x082 | 196917 | 1 | 24606 |
| 0x077 | 166638 | 1 | 24575 |
| 0x092 | 147088 | 0 | 24575 |
| 0x095 | 147088 | 1 | 24606 |
| 0x076 | 123390 | 1 | 24574 |
| 0x075 | 98419 | 11 | 24543 |
| 0x074 | 81367 | 1 | 24542 |
| 0x073 | 66534 | 1 | 24511 |
| 0x072 | 59024 | 1 | 24510 |
| 0x071 | 52406 | 3 | 24479 |
| 0x070 | 47167 | 1 | 24478 |

Writes at the packet-store PCs, for the two geometry overlays:

| overlay | quad PCs 0x11e-0x125 | triangle PCs 0x159-0x15e |
|---|---:|---:|
| 57c08ae6 | 22725 at each of 8 PCs | 2584 at each of 6 PCs |
| b541e133 | 12256 at each of 8 PCs | 2150 at each of 6 PCs |

`emit_writes_by_overlay` is therefore non-empty for both geometry overlays.  The per-PC counts are equal
within each quad range and within each triangle range; the full per-PC breakdown is in the committed JSON.

## What the numbers say

- The programmed-memory write traffic is dominated by the rasterizer overlay b1c7a7f0: every one of the top 12
  PCs belongs to it and writes DRAM.  Its per-PC counts range from 47,167 to 196,917, and the address ranges
  in the table span much of the DRAM window.
- Both geometry overlays also write at the packet-store PCs.  In each geometry overlay the eight quad PCs have
  the same count and the six triangle PCs have the same count.  These writes are recorded in the DRAM space.
- The geometry stores are far below the top 12: the rasterizer's write volume hides them in the top-writer
  table, which is why their address range is not in that table.
- IRAM is the only other space with logged writes; no ROM or unhandled-mode write was recorded.
- Because both geometry overlays appear in `emit_writes_by_overlay`, the empty-result fallback does not apply.

## What is not determined

- What the geometry overlays' stores mean (whether they are 6- or 8-word polygon packets) is task 6's analysis,
  not this measurement.
- The 68000 side of the SVP port is not in this log; task 7 measures that.
- The summary does not aggregate the DRAM address range of the geometry stores; the per-write addresses are in
  `local/svp/pmwrites.npz`.
- Unprogrammed PM0 status-register accesses are reads of the 68000 status register, not programmed-memory
  writes, so they are not in this log.
