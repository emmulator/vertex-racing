# A standalone Genesis sound module and the 68000-to-Z80 command log (task 98)

This lifts the host engine's Genesis sound side out of `md.c`'s `MD_Z80`
code into `engine/snd/zsnd.c` and replays the 68000's sound-side writes
through it on the PC.  The Z80 core is `engine/z80/` (superzazu, MIT,
vendored); nothing here is synthesised.

## What was built

- `zsnd_init()`, `zsnd_m68k_write()` and `zsnd_run_line()`: 8 KB sound RAM,
  the four YM2612 ports and timer A/B, the 9-bit `0x6000` bank register and
  `bank << 15` ROM window, bus request and reset, 228 T-states per scanline,
  and the IM 1 interrupt raised at line 224 before the line runs.  The ROM is
  the file's big-endian bytes, as `md_t.rom`.
- `md_set_sound_write_callback()` in `md.c`/`md.h`, inside `#ifdef MD_Z80`
  only: every 68000 byte write to `0xA00000-0xA0FFFF`, `0xA04000-0xA04003`,
  `0xA11100/1` or `0xA11200/1`, with the absolute frame and scanline.  A
  16-bit write arrives as two calls, high byte first.
- `vr_host --z80-cmd-log FILE` (a `-DMD_Z80` build) writes those calls.
- `tools/ym/z80_replay ROM CMDLOG OUT_YMLOG [FRAMES]` runs `zsnd` for 262
  lines per frame (default 2,420 frames) and writes the YM data writes.

## Formats

Both streams are little-endian and have no header.

    --z80-cmd-log   8 bytes: u16 frame, u16 line, u32 (addr << 8 | data)
    --ym-log        5 bytes: u16 frame, u8 part, u8 reg, u8 data

The frame is absolute (the race starts at frame 1,820) and the line is
0..261.  `md_run_frame()` runs line 225 through line 224, so the replay
applies records by their position in the frame, `(line + 37) % 262`, not by
numeric line order; a record stamped line 90 belongs after line 225.

A 16-bit write to a bus-request or reset register is applied by `md.c` once,
from the high byte (bit 8).  The log still has both bytes; `zsnd` applies the
high byte and treats an immediately following low byte as the same word, so
the low byte does not re-hold reset or re-request the bus.

## Comparison

Run on the usual 1,820 boot/menu frames and 600 race frames:

    vr_host ROM --ym-log A --z80-cmd-log C
    z80_replay ROM C B

`C` held 29,769 command records (238,152 bytes) and `A` held 89,506 YM data
records (447,530 bytes).  `B` is byte-identical to `A` (same 89,506 records),
so replaying only the 68000's sound-side writes through `zsnd` reproduces the
host's YM register stream exactly.

`sizeof(zsnd_t)` is 8,360 bytes.  `md.c` compiled without `MD_Z80` has the
same `.text` size as before the change, 5,548 bytes, and `svp_replay` still
matches 150/150.

## What is not determined

- Byte writes to the low control addresses `0xA11101`/`0xA11201` on their own
  are not exercised by this ROM; the module applies them as `md.c`'s byte path
  does, but the replay's pair rule cannot tell such a byte from the low half
  of a 16-bit write.
- Unaligned 16-bit writes to the sound ranges are not modelled (the 68000 does
  not make them); `md.c` and `zsnd` would differ there.
- `--load-state` does not save the Z80 state, so a command log replayed from a
  saved state is not covered.
- PSG writes are counted by the host but not synthesised by `zsnd`; the cart's
  live timing and YM synthesis are task 99.
