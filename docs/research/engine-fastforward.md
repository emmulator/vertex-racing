# Fast-forwarding the wait loops, exactly

Task 39 drops wait-loop iterations that cannot end inside a time slice.  The
other processor does not run inside a slice, so a loop polling its word cannot
leave early; an iteration with only the loop's own repeating state is pure.

## Loops skipped

The iteration length is measured while the loop runs, not assumed.

| loop | PC range | length | polled word | spins while | side effects of one pass |
|---|---|---:|---|---|---|
| SVP command dispatcher | `0x0425-0x0437` | 8 ops | DRAM `0x7f04` via PM4 | word is 0 | reads DRAM; A, Z, PMAC/PMC reach a fixed point |
| SVP resident sync | `0x2789-0x278B` | 3 ops | DRAM `0x7f03` via PM4 | word is 0 | reads DRAM; A, Z, PMAC/PMC reach a fixed point |
| 68000 VBlank counter | `0x248AC-0x248B2` | 26 cycles | byte `$D864` | byte != `0x1A` | reads only; CCR/PC/cycles |
| 68000 VBlank flag | `0xFF000C-0xFF0010` | 22 cycles | byte `$D865` | byte != 0 | reads only; CCR/PC/cycles |

The SVP exit paths (`0x042E-0x0433` acknowledges with 0, `0x278D-0x2791`
writes 0 back) are not part of the spinning iteration and are never skipped.
The 68000 checks interrupts only at a slice entry, so its polled byte is stable
for the whole slice too.

One complete iteration is executed first.  For the SVP loops that pass leaves
A, the Z flag and the PMAC/PMC programming at the value every later pass
repeats; for the 68000 loops it leaves CCR at the value every later pass
repeats.  Then `floor(available / length)` complete iterations are skipped and
the slice remainder (0..length-1 ops, or the corresponding 1..length cycles)
runs normally.  The machine state at a slice boundary, including the cycle
overrun of the 68000, is therefore identical to the uncut run.

No side-effect-free wait loop is left alone.  The only other loop-shaped code
found by task 38 is the 68000 done-flag test at `0x24A8A`, which is a single
state check, not an iteration.

## The four runs

`vr_host ROM [--skip] --pad-delay 0|4`, 600 race frames; SVP ops are race
ops, and host seconds are this machine's wall clock.

| run | pad | interpreted (ff) | skipped (ff) | seconds (ff) | interpreted (no-ff) | seconds (no-ff) |
|---|---:|---:|---:|---:|---:|---:|
| full | 0 | 87,510,304 | 29,446,496 | 1.8501 | 116,956,800 | 3.8370 |
| full | 4 | 88,288,968 | 28,667,832 | 1.7713 | 116,956,800 | 3.8773 |
| skip | 0 | 87,510,056 | 29,446,744 | 1.5820 | 116,956,800 | 3.7474 |
| skip | 4 | 87,569,304 | 29,387,496 | 1.6852 | 116,956,800 | 3.8257 |

For `--skip --pad-delay 0 --no-ff --profile`, the summed `idle` bucket is
29,768,012, the task's limit is 116,956,800 - 0.9 x 29,768,012 = 90,165,589,
and the fast-forward run interprets 87,510,056 SVP ops.  With and without
`--no-ff`, all four runs' 600-frame `--ram` dumps and `--polys` files are
byte-identical.

## The framebuffer clear (task 108)

The vector build never reads the SVP framebuffer.  With `--skip` the SVP's
rasterizer and blitter never write DRAM words 0x0000-0x5FFF either, but the
68000 still runs the ROM's clear at `0x21908-0x21FDF`: 438 copies of
`movem.l D0-D7/A1-A6,-(A0)` (opcode pair `0x48E0 0xFF7E`), 120 cycles and
28 words each, entered with all 14 registers zero and A0 at DRAM word `0x3000`
or `0x6000`.

`md_set_fbskip()` (on by default) turns on a fast path when the skip mask has
both `SVP_SKIP_RASTER` and `SVP_SKIP_BLIT` and `md_init_mem()` found those 438
pairs in the ROM.  At a hook PC inside the run with A0 even in
`0x300000-0x30C000` and all 14 registers zero, it skips `n` movems (the
number the slice would run, minus the one the hook lets execute normally,
capped by the rest of the run), advances A0 by `56*n`, PC by `4*n`, charges
`120*n` cycles and adds `28*n` to `md_fbskip_words()`.  The skipped words
become a virtual-zero range in each framebuffer half: a 68000 read there
returns 0, and a real 68000 write, `md_set_svp_skip()`/`md_set_fbskip()`, or
`md_save_state()`/`md_load_state()` materializes the range into DRAM first.

`--no-fbskip` turns the path off.  `vr_host_fbcheck` (`-DMD_FBCHECK`) also
writes the skipped zeros for real, compares every 68000 DRAM read in
0x0000-0x5FFF with the virtual answer, and counts SVP accesses to a
virtually-zero word.

Measured with the race-start state (`--load-state`, `--skip`):

| pad delay | svp batch | fbskip_words | fbcheck mismatches | fbcheck SVP accesses |
|---:|---:|---:|---:|---:|
| 0 | 1 | 1,453,200 | 0 | 0 |
| 0 | 32 | 1,453,200 | 0 | 0 |
| 4 | 1 | 1,453,200 | 0 | 0 |
| 4 | 32 | 1,453,200 | 0 | 0 |

For pad 0, batch 1 the fast path reports 419,402 68000 DRAM writes against
1,872,602 without it; the difference is 1,453,200, the skipped words.  The
four runs' `--ram` and `--polys` files are byte-identical with and without
`--no-fbskip`, `--skip --save-state` is byte-identical either way, and a
`--manual` start state also gives 0 mismatches and 0 SVP accesses.  Without
`--skip` the counter is 0.

## What is not determined
- Whether a different game or boot path contains wait loops outside these PC
  ranges and polled words.
- Whether an interrupt could ever be accepted between two instructions of a
  68000 loop; Musashi checks interrupts at slice entry here, and the gate runs
  never showed such a case.
- Whether the resident SVP loop is reached more often than this run shows;
  its 0x7f03 handshake may be absent on paths this race does not take.
- Whether another ROM revision has the same 438-pair clear; the one-time check
  simply disables the fast path if it does not.
- Whether an SVP overlay could read a virtually-zero word under a skip mask
  other than raster+blit; the fbcheck counter would show it, but this race
  never does.
- How much console time the skipped PSRAM writes save; the emulator has no
  PSRAM timing, so only the PC run above was measured.
