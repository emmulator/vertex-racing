# Where the 68000's time goes on the console (task 62)
Measuring only: the default build has no counters.  The host histogram is
`vr_host ROM --load-state S --skip --pad-delay 4 --m68k-hist H` (600 race
frames); the console line is `make all ROM=... M68K_PROFILE=1` in
Vectrex_EMU (`run 3000`, race-start state).  The host `--ram` dumps with and
without `--m68k-hist` are byte-identical.

## Host numbers
| quantity | per race frame | race total |
|---|---:|---:|
| 68000 instructions | 4,905.3 | 2,943,200 |
| 68000 cycles | 73,139.7 | 43,883,820 |
| memory callbacks | 12,665.0 | 7,599,013 |
| ROM callbacks | 6,970.1 (55.0%) | 4,182,054 |
| work-RAM callbacks | 2,536.5 (20.0%) | 1,521,917 |
| SVP DRAM callbacks | 3,120.7 (24.6%) | 1,872,446 |
| I/O callbacks | 37.7 (0.3%) | 22,596 |

That is 14.91 emulated 68000 cycles per instruction.  The per-frame spread is
wide (instructions 2,544..7,935) because the skip run's scene timing changes
the 68000 work.  The two fast-forwarded wait loops still account for 4,587
cycles/frame (6.27% of all cycles); `vblank_d865` is 4,390 of them.

## Console numbers
The default 150 MHz build reports `m68k_ms=9` per emulated frame (Vectrex_EMU,
`run 3000`, `race=1239`).  The `M68K_PROFILE=1` build reports medians over its
56 one-second lines: `ipf=4,819`, `us1k=3,295` (3.30 us per instruction),
`cb=29%`, and callbacks/frame `rom=6,817 ram=2,517 dram=3,094 io=33`.  Its
`m68k_ms` is 15, not 9: the timer around every callback and the counters are
compiled in, so the absolute time and the callback share are inflated; 29% is
an upper bound.  The share was measured with `uvm2_now_us` around each
Musashi memory callback (entry/exit), so the timer overhead is inside the
interval.  The profile build runs the race from the state file without loading
CODE150.BIN (`code=0`): the race executes only the 240 handlers in SRAM (task
51), so no cold handler is called; the default build still loads and checks
the cold code (`code=1`).

## The 20 most-executed handlers

All are in SRAM; none is in PSRAM.  `ARM B` is `arm-none-eabi-nm -S` on the
150 MHz default `vracer.elf`.  The top 20 cover 57.5% of instructions (top 10:
40.3%).

| handler | insns | ARM B | where | handler | insns | ARM B | where |
|---|---:|---:|---|---:|---:|---|
| m68k_op_add_16_er_d | 210,278 | 88 | SRAM | m68k_op_neg_16_d | 59,873 | 60 | SRAM |
| m68k_op_bne_8 | 170,923 | 48 | SRAM | m68k_op_move_16_di_d | 59,194 | 76 | SRAM |
| m68k_op_move_16_d_di | 142,427 | 64 | SRAM | m68k_op_rts_32 | 54,993 | 36 | SRAM |
| m68k_op_tst_8_aw | 124,013 | 52 | SRAM | m68k_op_jsr_32_pcdi | 53,493 | 56 | SRAM |
| m68k_op_dbf_16 | 123,420 | 108 | SRAM | m68k_op_sub_16_er_di | 48,534 | 72 | SRAM |
| m68k_op_move_16_d_d | 101,293 | 60 | SRAM | m68k_op_addi_16_d | 48,182 | 72 | SRAM |
| m68k_op_andi_16_d | 91,460 | 64 | SRAM | m68k_op_asr_16_s | 48,016 | 128 | SRAM |
| m68k_op_moveq_32 | 83,487 | 52 | SRAM | m68k_op_lsr_16_s | 46,829 | 104 | SRAM |
| m68k_op_movem_32_re_pd | 69,318 | 164 | SRAM | m68k_op_move_16_d_ai | 43,650 | 64 | SRAM |
| m68k_op_lea_32_di | 69,026 | 52 | SRAM | m68k_op_bgt_8 | 43,098 | 60 | SRAM |

## Candidates and estimated saving

| candidate | estimated saving |
|---|---|
| (a) faster memory callbacks: address decode by table, ROM reads without the bus function | callbacks are ~29% of m68k time (~2.6 ms of the 9 ms); a 20-30% callback cost cut saves ~0.5-0.8 ms/frame |
| (b) hot handlers kept or inlined in SRAM | kept: 0 (all 20 are already SRAM); inlining the top 20 removes one indirect call/return for 57.5% of instructions, ~0.1-0.2 ms/frame |
| (c) fast-forward more 68000 waits | at most 0.56 ms/frame (6.27% of cycles); exactness keeps a 1..iteration remainder, so the real saving is smaller |
| (d) SVP DRAM cache in SRAM | SVP DRAM is 24.6% of callbacks and reads uncached PSRAM; halving their cost would save ~0.3 ms/frame (estimate, per-kind time not measured) |

Biggest cost: the 68000 itself at 9 ms per emulated frame, and inside it the
memory callbacks at ~29% of m68k time; ROM reads are 55% of the 12,665
callbacks per frame.

## What is not determined

- The split of the 29% between ROM, work RAM, SVP DRAM and I/O: the timer
  wraps all callbacks together; only the counts are per kind.
- The true default-build callback share: the profile build's timer and
  counters add ~6 ms/frame (15 vs 9), so 29% is an upper bound.
- The saving of (a)-(d) after a build: the numbers are estimates from counts
  and cycles, not measured after the change.
- Real-hardware timing; this is Vectrex_EMU only.
- Whether another input or scene calls a cold handler; this histogram covers
  the 600-frame race with `--skip --pad-delay 4`.

## 2026-12-05: where the time really went, and three fixes

Method: a private build of Vectrex_EMU's core that histograms core 0's PC at
the end of every slice (64 cycles or less) over the whole SRAM, symbolized
with `nm`; and `MD_SPLITPROF=1` (with `VR_C0PROF=1`), which adds `exec`,
`hook` and `ins` to the `VRCORE c0` line.  No-sound main build, recorded
race, 300 MHz.

4,785 instructions a frame took 5,056 us: about 317 processor cycles each.
Shares of the 68000's time:

| part | share |
|---|---:|
| `m68k_execute` itself (the loop around each instruction) | 37% |
| memory callbacks (`read16` and the rest) | 23% |
| `md_instr_hook` | 22% |
| the instruction handlers and their helpers | 17% |

So the handlers were the smallest part.  Three changes:

1. `m68k_execute` copied the sixteen data and address registers before every
   instruction, for a bus-error restore this machine never does: 35 of the
   loop's 58 instructions.  The console's generated `m68kcpu.c` drops the
   copy (a `sed` in `uvmc2/vracer/Makefile`; `third_party/` is unchanged and
   the PC build keeps it).
2. `md_instr_hook` ran about 40 instructions, with eight registers pushed,
   before finding that the PC was in none of its three ranges.  It now tests
   the three ranges first and leaves; the rest is `md_instr_hook_slow`.
3. `read16` returns a ROM word from the word image in one load and tests work
   RAM second.

Result in the emulator: `m68k` 5,056 -> 3,349 us a frame (-34%).  The PC
runs (`vr_host`, automatic start state, `--skip` with pad delay 0/4 and
batch 1/32, no skip, `--no-fbskip`) give byte-identical `--ram`, `--polys`
and state files before and after changes 2 and 3; change 1 is console-only.

Not done: the two table reads per instruction (handler pointer and cycle
count) still go to PSRAM; the emulator does not time those.
