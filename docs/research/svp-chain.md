# SVP block chaining (task 110)

## What was built

A translated block can record its successor as a 1-based index into the
generated block table.  For a fall-through, a direct jump or a direct call
the index is the target block; for a conditional jump both arms are known.
The dispatcher's inner loop takes the successor directly instead of going
back through `xlat_lookup`, the five-condition test and the budget test.
Computed jumps and returns (the sites listed in `svp-flow.md`) keep the
lookup.  `SVP_XLAT_CHAIN` (default 1) selects the chained dispatcher; 0
restores the pre-task-110 path for A/B runs.

The first working version put the successor index and the conditional arm
in `svp_xlat_block_t` and had each block function return its arm.  It was
exact and fast (see Timing) but did not fit the main build's SRAM.

## What a block can change that the dispatcher must re-test

| field | changed by a translated block? | why |
|---|---|---|
| `stall_ops` | no | only `svp_dsp_add_stall()` and `run_loop()` write it |
| `ff_measuring` | no | only `run_loop()` and `svp_dsp_set_fastforward()` |
| `skip_pending`, `skip_measure` | no | only `run_loop()`, `svp_dsp_set_skip()`, `skip_finish()` |
| `halted` | no | only reset/state load write it; it is never set to 1 |
| `loaded_overlay` | no | only the loader entry at ROM PC 0x0481 writes it, and that PC is reserved and never inside a translated block |
| IRAM contents | yes | a PM write can target 0x1c8000-0x1c83ff; `ext_write()` sets `iram_dirty`, and the chain falls back to the lookup when it is set |

The task-48 flow histogram recorded no non-loader IRAM write to a word that
had executed as code, so a data write does not invalidate a compiled block;
the dispatcher still breaks the chain on any IRAM write and re-enters
through the lookup.  The chain also checks the exit PC against the recorded
successor's `pc` and the successor's `ops` against the remaining budget.

## Successor coverage

`svp_replay_x` on the 150 recorded scenes (full replay, no skip):

- block entries: 5,254,578
- entries found by `lookup`: 1,546,136
- entries handed over directly: 3,708,442
- share of block entries that skip the lookup: 70.6%

254 of the 325 translated blocks have at least one known successor; the
other 71 end on `ret` or a computed PC write.  The geometry key `19b5`
accounts for most of the entries, and its `ret`-terminated blocks are the
main reason the share is not higher.

## Timing

The gate's number is the median SVP microseconds per emulated frame of a
no-sound `VR_C0PROF=1` main-build variant in Vectrex_EMU.

| build | `svp_us` | links? |
|---|---|---|
| baseline (no chain code) | 6,484 (plan baseline, reproduced by the gate) | yes |
| successor index in `svp_xlat_block_t` + arm return | 6,071 | no: 2,620-byte growth pushes `.bss` across the 4 KB boundary at 0x20048000, overflowing by 1,440 bytes |
| packed parallel successor arrays + PC-matching helper | 6,591 | yes, with the baseline 2,656 bytes free |
| successor stored in `d->xlat_next` | not run | no: generated text grows 1,448 bytes |

The main build has 2,656 bytes free after `.bss`, but `.bss` starts on a
4 KB boundary: any `.text`+`.rodata` growth above 916 bytes moves it from
0x20048000 to 0x20049000 and overflows.  The fast version's 2,620-byte
growth crosses that line; the compact version that fits pays for it with a
helper call and PC matching per handover, which costs more than the lookup
it removes.  No chain code is committed.

## What is not determined

- Whether a linker section placed after `.bss` (the 2,656-byte free area)
  could hold the successor arrays and let the fast version fit without
  touching the SDK linker script.
- The exact cycle split between the helper call, the PC match and the table
  load on the console; the 6,071/6,591 difference is the net of all three.
- Whether a smaller block set (dropping cold blocks from the console's
  geometry translation) would let the arm-flag version fit and stay under
  6,150 us a frame.

## 2026-12-05: committed version

Commit 2305890 (run folding) and the sound-code move left about 43 KB of
SRAM free, so the size limit above no longer applies.  The version now in
the tree:

- `svp_xlat_block_t` carries two successor pointers (`succ[0]`: the block at
  the PC after this one; `succ[1]`: the block at the target of its closing
  jump or call).  A ROM block has no IRAM successor.
- Each block function returns which of the two applies (`d->pc == target`
  for a closing jump or call, else 0).
- The dispatcher follows `succ[arm]` while it is not NULL, starts at
  `d->pc` and fits the remaining budget.  The PC test stays because a jump
  target is read from the program word at run time.  There is no
  `iram_dirty` test: the lookup it replaces never had one either.
- `SVP_XLAT_CHAIN=0` (compile time) restores one lookup per block.

Checks: `svp_replay_x` and `svp_replay_xg` 150/150, also with `--skip` and
`--skip --chain`.  The gate's `svp_us` is 5,854 against the 6,484 baseline
(-9.7%).  The main build links.
