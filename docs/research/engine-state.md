# Race-start state: `engine/genesis/md_state.c`

A race-start state file skips the 1,820-frame auto-start on the PC and on the
console.  `md_save_state()` writes a fixed 221,418-byte little-endian stream
field by field (no struct `memcpy`), so the 64-bit PC and the 32-bit RP2350
produce byte-identical files.  `md_load_state()` returns 0, -1 (bad
magic/version/size, or a layout word this build does not know) or -2 (another
ROM: its FNV-1a-32 and length differ).

## Layout

| bytes | contents |
| --- | --- |
| 16 | magic `VRST`, u32 version 2, u32 FNV-1a-32 of the ROM bytes, u32 layout word |
| 212 | `md_t` scalars: ROM length, scenes/frames/line, pad latches, VDP registers, unknown-address log |
| 3,191 | `svp_dsp_t`: X/Y/A/ST/SP, stack, PC, P, R, RAM0/RAM1/IRAM, PMAC/PM, overlay bookkeeping, op count |
| 13,087 | packet collector: two 384-polygon buffers (u8 n, 4 x i16 x, 4 x i16 y each), counts, parse state |
| 65,536 | 68000 work RAM |
| 8,192 | Z80 RAM |
| 131,072 | SVP DRAM, 65,536 words |
| 112 | 68000: 26 u32 registers, stopped mask, interrupt level |

The layout word is FNV-1a-32 over `MD_STATE_LAYOUT_REV` (a manual revision in
`md_state.c`, bumped when a saved field's meaning changes) and the section
sizes, including `SVP_PACKET_MAX_POLYS`, `SVP_DSP_IRAM_WORDS` and
`MD_RAM_BYTES`.  A v1 file (12-byte header, version 1) is refused with -1.

Pointer fields (ROM, DRAM, callbacks, clock hook) are left as `md_init()` set
them.  `md.svp_skip` and the DSP's `skip_mask`, `skip_pending` and skip
measurement state are not saved: skip is host configuration, and leaving it
out is what makes a console save (VR_SKIP on) equal a PC save made without
`--skip`.  The caller calls `md_set_svp_skip()` after a load.

## Musashi state

Twenty-six registers go through `m68k_get_reg()`/`m68k_set_reg()`: SR, D0-D7,
A0-A7, USP, ISP, MSP, PC, VBR, SFC, DFC, PPC and IR.  Musashi's `stopped` mask
and raw `int_level` (the virtual IRQ line, level << 8) are read from
`m68kcpu.h` and restored directly.  The md layer's `vint_pending` and
`hint_pending` are part of the 212 bytes, so the next `md_run_frame()` asserts
the same interrupt.  Prefetch is not saved: no `m68k_set_reg()` can set it, and
restoring PC through `m68ki_jump()` leaves a stale prefetch address that the
first fetch ignores, so the instruction stream resumes exactly.

## Results

- `svp_replay local/engine/svpscenes`: `match 150/150`.
- PC save then load, 600 race frames: RAM dumps byte-identical (also with
  `--skip`); the skip and non-skip saves are the same file.
- Manual (`--manual --save-state`) gives a different file and loads with
  `scenes_in_race` 150.
- `vr_play.py --headless --state ... --frames 600`: `boot_frames` 0,
  `race_started` true, `scenes` 149.
- Console with `RACEA.STA` copied to the card: `race=` grows from 0;
  a boot-only 24,000-frame run wrote a file byte-identical to the PC save.

## What is not determined

- Only frame-boundary states are supported; a mid-instruction snapshot would
  also need Musashi's prefetch and cycle remainder.
- The file is tied to this layout (version 2), not to a Musashi version.
- Whether a state saved by one ROM revision loads on another: the hash only
  identifies the 2,097,152 ROM bytes.
