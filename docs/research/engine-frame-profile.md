# Where the emulated frames go: SVP and 68000 wait loops

Task 38 measures the live race without changing it.  `vr_host ROM --profile P
[--skip] [--pad-delay N]` writes one JSON line per race frame (600 lines); the
counters are compiled only into `vr_host` with `-DMD_PROFILE` and the RAM dumps
with and without `--profile` are identical.

The SVP split is per executed instruction: **idle** is the command dispatcher's
wait at word PC `0x0425-0x0437`; **geometry**, **raster** and **blit** are code
below word PC `0x400` while the loader header is `0x19b5`, `0x1eb7` or `0x229f`;
**other** is every other resident, loader, sequencer and transient op.  The
68000 cycles come from Musashi's instruction hook, and `m68k_wait` counts the
two tight loops below.  All four runs report `svp_paused_lines` 0.

## The four runs

Every run executes 194,928 SVP ops per race frame (744 per line x 262 lines),
116,956,800 in 600 frames.  When the command chain has less work the dispatcher
spins, so the total is constant and only the split changes.

| run | pad | scenes started/done | idle/frame | geometry/frame | raster/frame | blit/frame | other/frame |
|---|---:|---:|---:|---:|---:|---:|---:|
| full | 0 | 150 / 149 | 49,615.8 | 54,381.1 | 83,974.4 | 305.4 | 6,651.3 |
| full | 4 | 150 / 149 | 48,304.1 | 54,834.5 | 84,768.5 | 305.4 | 6,715.6 |
| skip | 0 | 60 / 58 | 49,613.4 | 24,745.9 | 117,905.9 | 0.0 | 2,662.9 |
| skip | 4 | 136 / 134 | 49,515.0 | 132,839.4 | 6,954.6 | 0.0 | 5,619.0 |

| run | pad | 68000 cycles/frame | VBlank `$D864`/frame | VBlank `$D865`/frame | wait share | other/frame |
|---|---:|---:|---:|---:|---:|---:|
| full | 0 | 132,851.7 | 1,457.4 | 62,758.1 | 48.3% | 68,636.2 |
| full | 4 | 132,869.1 | 1,457.4 | 62,463.3 | 48.1% | 68,948.4 |
| skip | 0 | 131,003.5 | 1,023.7 | 95,260.6 | 73.5% | 34,719.3 |
| skip | 4 | 132,571.2 | 1,389.0 | 67,611.1 | 52.0% | 63,571.2 |

## The wait loops

**SVP 1: dispatcher idle, word PC `0x0425-0x0437`.**  An idle pass is 8 ops:
six poll/shift ops in `0x0425-0x042C` and `0x0435-0x0437` after the zero branch.
It reads DRAM word `0x7f04` (68000 byte `0x30FE08`) through PM4 and exits when
the word is nonzero; `0x042E-0x0433` then writes the acknowledge 0 and the
dispatcher jumps through the handler table.  One pass reads DRAM but writes
nothing, and it leaves A, the Z flag and the PMC/PMAC programming changed; those
values repeat identically on every pass.

**SVP 2: resident sync wait, word PC `0x2789-0x2793`.**  The loop body is 3 ops
(`0x2789-0x278B`), polling DRAM word `0x7f03` (byte `0x30FE06`) through PM4 and
exiting when it reads 0.  The exit path `0x278D-0x2791` writes 0 back to the
word and returns at `0x2793`.  A loop iteration changes A and the Z flag and
the PMAC/PMC programming, but it does not write memory; only the exit writes.

**68000 1: VBlank counter, `0x0248AC-0x0248B4`.**  Two instructions (compare
the byte at `$D864` with `0x1A`, branch back) take 16 + 10 = **26 cycles per
iteration**, measured as the per-PC cycle modes.  It exits when `$D864` reads
`0x1A`; the VBlank handler at `0x20D7E` decrements and reloads that byte.  One
iteration changes only CCR, PC and the cycle count; memory is read, not written.

**68000 2: VBlank flag, `0xFF000C-0xFF0012`.**  This is the race's RAM copy of
the ROM loop at `0x203CE-0x203D8`.  The two instructions (test the byte at
`$D865`, branch back) take 12 + 10 = **22 cycles per iteration**.  It exits when
`$D865` reads 0; the `bset` that sets bit 0 is at `0xFF0006`, outside the loop,
and the VBlank handler at `0x20DA8` clears the byte.  One iteration changes only
CCR, PC and cycles; memory is read, not written.

The 68000 also tests the SVP done flag once per 4-frame scene state (`0x24918`,
`0x24972`, `0x249B4`, `0x24A10`, `0x24A8A`).  That is a state check, not a tight
loop, so it is outside `m68k_wait`; it carries the skip cause below.

## Skip cause

Skip cause: after the 60th scene starts at race frame 254 (58 completed), the
68000 waits in scene state `$D8DE=0x10`, handler `0x24A62`: at PC `0x24A8A` it
tests the SVP done flag, DRAM word `0x7f01` (byte `0x30FE02`).  A nonzero value
makes it clear the flag and write command 2 to `0x30FE08`; a zero value returns
without a command.  Normally the resident SVP write at PC `0x2794-0x279B` sets
`0x7f01=1` after the blitter.  In the skip run without the pad delay the loader
skips the rasterizer image (header `0x1EB7`) but execution then continues below
IRAM word `0x400` in the image already there instead of returning to the
sequencer: every later race frame is 194,928 raster-bucket ops (frames 259-599),
the SVP never reaches the resident done write, `0x7f01` stays 0, and the 68000
issues no further command 2.  With `--pad-delay 4` the same skip reaches 136
scenes, so the freeze is a timing-dependent bypass of the skip return, not the
skip mask itself.

## What is not determined

- The exact instruction at which the skipped rasterizer segment loses the
  sequencer's return address; the profile shows the effect (header `0x1EB7`,
  PC below `0x400`, no done write) but not the slot value that causes it.
- Whether the raster-bucket code after frame 259 is wholly the boot-time image
  or a mix of stale IRAM words, and which of its writes corrupt `0x7f01`/`0x7f03`
  (`0x001E`, `0xFFDD` were observed at frame 233 and frame 259).
- Whether the VBlank handler's `$D865` clear and the 68000's wait loops ever
  differ from this fixed 26/22-cycle model under other interrupt timings.
- The 68000 cycle attribution of interrupt entry itself: cycles spent entering
  or leaving an exception are charged to the PC of the instruction that was
  interrupted.
