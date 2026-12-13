# SVP-to-C translator (task 49)

## What it does

`tools/svp/svp2c.py ROM OUTDIR [--hot PCT --hist FILE] [--keys K[,K...]]` reads
the user's ROM at build time and writes `svp_xlat.c` and `svp_xlat.h`.  It decodes
the SSP1601 program the game executes, using the task-48 per-PC histogram to find the keys
and the loader chain, then emits one C function per basic block.  The generated
C has exactly the interpreter's effects: registers, flags, stack, RAM, PM/PMC,
bus calls, and the `op_count` / `ops_interpreted` / `skipped_ops` counters.
Blocks are looked up by `(loaded_overlay, PC)` for IRAM and by PC for ROM.
The loader entry, the skip entries, the fast-forward loops and the stall sites
stay with the interpreter; any PC without a block also runs op by op.  A block
is entered only when it fits the current slice's op budget and no skip
measurement or stall is active.

With `--keys`, only the listed overlays are translated; ROM and the other keys
stay with the interpreter.  Per-key lookup is a `switch` on PC, block accounting
is one update per block, and Z/N flags are materialized only where read.  Rare
stack and pointer paths use noinline helpers.

The translation is generated only under `engine/build/xlat/` and is never
committed.  `engine/svp/svp_dsp.c` owns the dispatcher and the exported helpers
`svp_xlat_prog_read`, `svp_xlat_pm_read/write/blind` and
`svp_xlat_pmc_read/write`; `svp_dsp_set_xlat` selects a table, and NULL is the
interpreter-only default.

## Build

`make -C engine xlat ROM=/path/to/rom` writes `build/xlat/hist.json` from a
race-start save, generates the full table plus `--hot 90` and `--hot 99`
variants, builds `build/host/svp_replay_x` and `build/host/vr_host_xbench` with
the translation enabled, and compiles `build/xlat/svp_xlat_arm.o` with the
`.um2` ARM compiler and flags.  The full table has 325 blocks and 2,565
instructions; the hot variants have 95 blocks / 1,714 instructions and 175
blocks / 2,079 instructions.

The same target builds `build/xlat/geom/`: a histogram holding only key `19b5`
(`--keys 19b5 --hot 90`, 19 blocks / 211 instructions), `svp_replay_xg`,
`vr_host_xgbench`, and an `-Os` ARM object whose `.text` + `.rodata` size it
prints.

## Exactness and speed

`svp_replay_x` gives `match 150/150`; with `--skip` it gives
`kept match 150/150`; with `--skip --chain` it gives `chain kept match 150/150`.
For full and `--skip`, at `--pad-delay` 0 and 4, `vr_host_xbench` and `vr_host`
write byte-identical `--ram` and `--polys` from the same `--load-state`.
`svp_replay_xg` gives the same three results, and `vr_host_xgbench` matches
`vr_host` byte for byte on full and `--skip` at pad delay 0 and 4.  Five
`--pad-delay 4 --skip` runs: 0.4305 s vs 0.2873 s, ratio 0.667.

Median of five `--load-state S --pad-delay 4 --skip` runs: `vr_host_bench`
0.4348 s, `vr_host_xbench` 0.2270 s, ratio 0.522 (about 1.9x faster).

## ARM `.text` sizes

Compiled with the `.um2` flags (`-mthumb -mcpu=cortex-m33 -mfloat-abi=softfp`,
`-O2`, function sections):

- full: 95,172 bytes
- `--hot 90`: 64,260 bytes
- `--hot 99`: 76,580 bytes
- geometry (`--keys 19b5 --hot 90`, `-Os`): 4,748 bytes `.text` + `.rodata`

## What is not determined

This task builds only the PC translation; no `.um2` was built or run.  The
console execution speed and whether the full table fits the `.um2` SRAM budget
are not measured.  The geometry-only `-Os` object's console speed is not measured.
The histogram comes from one skip run, so blocks reached only on other paths
fall back to the interpreter; code invalidation was not observed in task 48,
but the generated IRAM blocks are not guarded against it.

## Task 57 measured variants

All use the switch lookup and the `-Os` ARM object; size is `.text` + `.rodata`.
| variant | ARM bytes | race ops | `svp_ms` |
| --- | --- | --- | --- |
| 19b5 hot90 (task 56) | 4,748 | 79.980% | 15 |
| 19b5 hot90 + 126f hot90 | 8,134 | 87.273% | 14 |
| 19b5 hot95 + 126f hot90 | 10,334 | 91.508% | 13 |
| 19b5 hot99 + 126f hot90 | 13,764 | 95.092% | 12 |
The final row uses `UVM2_CMD_CAPACITY=4400` and `SVP_PACKET_MAX_POLYS=384`
and leaves `__bss_end__` at `0x2007F47C`; it is exact but misses the 11 ms goal,
so `blocked-task-57.md` records the search.  A sorted-table binary search and a
noinline flag helper each saved about 2 KB but raised `svp_ms` to 17; rom hot65
also fit only with `svp_ms=12` and cost more bytes per op than 19b5/126f.

## Task 61 measured variants

All are exact (replay 150/150, kept and chain 150/150); size is `.text` + `.rodata`
at the `.um2` flags, share is the histogram's race ops, lookup is the switch.
| variant | ARM bytes | race ops | `svp_ms` |
| --- | --- | --- | --- |
| task 57: 19b5 hot99 + 126f hot90, `-Os` | 13,764 | 95.092% | 12 |
| full table, `-O2`, switch | 92,956 | 97.821% | 11 |
| full table, `-O2`, 1,024-entry map lookup | 91,828 | 97.821% | 11 |
| full table, `-O2`, without the 04c3-0889 loader copy | 48,480 | 97.120% | 11 |
| full table, `-Os` | 91,360 | 97.821% | 12 |
`-O2` beats `-Os` by 1 ms; the map saves 1,128 bytes, not a millisecond.  The
full table's `__bss_end__` is `0x20064614`; the interpreter-owned 2.18% (idle
loop, loader entry, wait loops) keeps `svp_ms` at 11 (`blocked-task-61.md`).


## Task 78: block chaining, tried and reverted

Task 78 (cbc2062) made each generated block return its statically known
successor block and let `run_loop()` chain to it.  It was exact (replay
150/150; `vr_host` and `vr_host_xgbench` byte-identical) and removed two
thirds of the lookups (`look`/`blk` 0.343), but Vectrex_EMU showed no speed
gain (38.45 vs 37.95 emulated fps at 150 MHz, 52.6 vs 53.4 at 300) and the
image grew by ~4 KB of SRAM.  After task 76's batching only ~310 ops per frame
are interpreted and one block per frame is refused, so the lookup it removed
was no longer a large cost.  Reverted (c1c211f) to keep the SRAM.
