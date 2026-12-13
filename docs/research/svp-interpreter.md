# Our SSP1601 interpreter

`engine/svp/svp_dsp.c` is a plain C11 SSP1601 (SVP DSP) interpreter written from
Grazvydas Ignotas's (notaz, 2008) `local/svp/ref/svpdoc.txt`, which asks to credit notaz
and Tasco Deluxe for the original SVP research. It allocates nothing, makes no OS calls,
and keeps the whole machine in `svp_dsp_t` (`engine/svp/svp_dsp.h`) so the RP2350 build
can place it in static storage.

## Machine model

- 32-bit accumulator `A`; the instruction "A" operand is its high 16 bits, `AL` is its
  low 16 bits. `P = sign_extend(X) * sign_extend(Y) * 2`.
- Six-word circular stack, 8-bit pointer registers `r0`-`r7`, two 256-word RAM banks,
  1024-word IRAM and the cart ROM as program memory (word addresses `0x000`-`0x3ff`
  IRAM, `>= 0x400` ROM).
- Five programmable-memory access registers (PM0, PM1, PM2, XST, PM4) plus PMC and AL.
  PMAC = low 16-bit address word + high 16-bit mode (`d/s/n/v` and address bits 16-20).

## Instructions implemented

- Load/move: `ld d,s`; `ld d,(ri)`; `ld (ri),s`; `ldi d,imm`; `ld d,((ri))` (indirect
  program read with post-increment of the RAM pointer); `ldi (ri),imm`; `ld RAMj[a],A`;
  `ld A,RAMj[a]`; `ld d,ri`; `ld ri,s`; `ldi ri,simm`; `ld d,(a)`.
- ALU (`ooo` 1, 3, 4, 5, 6, 7 = sub/store-sub, sub-flags, add, and, or, xor) with
  sources register, `(ri)`, direct RAM, immediate, `((ri))`, pointer register, and
  8-bit signed immediate.
- Conditional modifier `mod cond, op` (`>>1`, `<<1`, negate, absolute value) with
  conditions "always", Z-match and N-match.
- Program control: `call cond,addr`, `bra cond,addr`, `ret`.
- Multiply-accumulate: `mld`, `mpya`, `mpys`; the new X/Y values are loaded and P is
  recomputed, and the flags follow the documented A result except for `mld` (below).
- External access: PM0-PM2 and PM4 read/write their programmed memory; register 11 is
  XST, not a third PM register; PMC is programmed through its two-word sequencer.

## Points svpdoc.txt left unclear, settled by the recordings

- **Register order.** `svpdoc` numbers external registers `8=PM0, 9=PM1, 10=PM2,
  11=XST, 12=PM4, 13=EXT5, 14=PMC, 15=AL`. In particular 11 is XST. While ST5/ST6
  are clear, PM0 is only the XST status word: a `ldi PM0,...` is ignored, while a write
  to XST sets PM0 bit 0. The scene-0 trace first differed at op 35 because an
  `ldi PM0,0` had incorrectly cleared XST.
- **`mld` flags.** The document says `A = 0; update_flags()`, but the recordings clear
  Z and N on `mld` rather than setting Z for A=0 (first seen at op 993). The
  implementation clears those two flags; `mpya`/`mpys` update them normally.
- **PMC sequencer.** `pmc_phase` is a two-bit state, not a single flag. A PMC read
  advances 0->1->2->0. A PMC write uses bit 0: with bit 0 clear it writes the address
  word and leaves the mode word alone; with bit 0 set it writes the mode word. Writing
  an address while phase 2 therefore gives phase 3, and the following mode write goes
  back to phase 2. A blind `ld -,PMx` / `ld PMx,-` copies PMC into that PMAC and resets
  the phase to 0.
- **PMC follows every PM access.** After any PM read or write, PMC is the accessed
  PMAC *after* its post-increment, not just for PM0/PM4. A PM2 read at op 28504 first
  exposed this (PMC low was one word behind).
- **Special increment.** `svpdoc` says the special-increment mode adds 32 on an odd
  address; the recordings give **+31**. Even addresses use +1.
- **Pointer modulo.** `(rX-)` and `(rX+)` wrap only the low `RPL` bits of the pointer
  and preserve the upper bits. `r3`/`r7` use the modifier as a fixed bank word 0-3.
- **ALU widths.** Memory operands are sign-extended and enter the ALU in the upper
  half; 8-bit immediates are zero-extended; A and P are used as full 32-bit values.
- **Nibble overwrite.** In `v` mode the write preserves nonzero half-bytes in memory,
  but the DRAM-write callback records the value that was requested, not the merged
  value. Recording write 3745 (`0x0000` over an old `0x2828`) settled this.
- **PMC to RAM.** `ld (ri),PMC` stores the address word with its nibbles swapped on
  the way to RAM. The recording's first such store held `0xc6c6` where PMC's low word
  was `0x6c6c`.
- **Wait bookkeeping.** `wait_state` is reference-emulator polling bookkeeping from
  the scene format (0x8000 = waiting on the 68000 word 0x30fe08), not SSP1601 state.
  The recordings always end there, so the replay does not compare it.

## Verification and speed

`engine/host/svp_replay` loads each `local/engine/svpscenes/scene_NNN.bin`, applies the
68000 events at their recorded op stamps, and compares every SVP DRAM write and the
end architecture state. On this host the full run reports:

```
match 150/150  ops_per_sec 205269985
```

The scene-0 per-op trace (603,060 records) is also identical to the reference replay's
trace, and `--trace SCENE FROM COUNT OUT` writes the same 110-byte record format as the
task-28 reference tool.

## Faster interpreter (task 46)

Baseline on this host before the change: `match 150/150`, `ops_per_sec` 121.7,
124.6 and 129.6 M (median 124.6 M).  A `-pg` build put 60.6% of the samples in
`svp_dsp_run` (the inlined fetch/dispatch/execute body); the rest was dominated
by 38.6 M `ptr_read`, 20.3 M `set_dst`, 17.4 M `alu_op`, 15.9 M `get_src` and
3.2 M `pm_write` calls.
The IRAM program is now classified once per write: `iram_kind[1024]` holds one
kind byte per word, refreshed by the overlay loader's IRAM writes and by
`svp_dsp_set_state` (and lazily after a state load).  The classifier is a
packed 5-bit table keyed by the instruction word's high byte; `ret` (0x0065)
is the one low-byte exception.  Resident ROM code is decoded on the fly, since
it is only about 1% of a scene's fetches.  `exec_decoded` dispatches on the
kind instead of the opcode bit tests.  A hook-free `run_fast` path skips the
skip, fast-forward, stall and trace branches; the hook-active and `MD_PROFILE`
cases keep the old loop.  Only the small flag/memory/stack helpers are inlined;
the classifier and refresh are out of line to stay inside the RP2350 SRAM
budget.

After: `match 150/150`, `ops_per_sec` 198.8, 204.6, 205.3, 209.8 and 211.9 M
(five runs; median 205.3 M, 1.65x).  The `-pg` profile is now 32%
`exec_decoded`, 32% `svp_dsp_run`, 7% `alu_op`, 4% `set_dst` and 4% `ext_read`;
`decode_kind` is 1.4 M calls.  The 150 MHz image's `__bss_end__` is `0x2007F554`, under the `0x2007F564` limit.

## The game's configurations (task 47)

The single loop fetches first, decodes ROM words on the fly and marks both fast-forward
wait-loop ranges with a spare kind bit, so the per-op fast-forward test is one bit;
`skip_active` keeps the skip, hook and stall checks out of a plain replay.  Saved-race
medians here are 0.24 s with `--skip` and 0.50 s without (task-46 build 0.35 s / 0.73 s);
replay is 202.5 M ops/s, `__bss_end__` 0x2007F41C (capacity 4600), VRCORE `svp_ms=39 race=625`.

## What is not determined

`wait_state` polling and the exact 68000-side timing of the two polled DRAM words are
not modelled; the interpreter runs a fixed op budget. Interrupts, the `OV` and `L`
flags, `MACS`/`OP`/`RB`, and EXT5 are unused by this game and are not implemented.
