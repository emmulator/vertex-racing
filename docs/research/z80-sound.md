# Z80 sound CPU in the host engine, and its YM2612 writes

This adds Virtua Racing's own Z80 sound CPU to the PC host engine and logs the
YM2612 register stream it produces. It is the first half of the approved
"host engine should produce the game's own sound" work; synthesis is task 95.
The console builds are unchanged.

## What was built

- `engine/z80/` (superzazu's Z80, MIT, vendored unmodified) is linked into
  `vr_host` only. The Makefile defines `MD_Z80` for that target; every Z80/YM
  line in `engine/genesis/md.c`, `md.h` and `engine/host/vr_host.c` is inside
  `#ifdef MD_Z80`, and `engine/genesis/md_state.c` is untouched, so today's
  v2 state files still load.
- Z80 bus: `0x0000-0x3FFF` is the 8 KB sound RAM (`m->zram`, mirrored);
  `0x4000-0x5FFF` are the four YM ports (part I/II address and data, mirrored);
  `0x6000-0x60FF` is the 9-bit bank register; `0x7F11` counts PSG writes;
  `0x8000-0xFFFF` reads the 68000 ROM through `bank << 15`.
- 68000 side: `0xA04000-0xA04003` are the YM ports (byte access);
  `0xA11100` is the bus request (read bit 0 = 0 while granted, 1 when the Z80
  owns the bus); `0xA11200` bit 8 = 0 holds reset, release restarts the Z80 at
  PC 0. `0xA00000-0xA0FFFF` keeps the existing sound-RAM access elsewhere.
- Timing: 228 Z80 T-states per scanline (3,579,545 Hz against 3420 master
  clocks per line), only while not in reset and not bus-requested. One
  maskable interrupt (IM 1) is generated at line 224, the vertical-blank line
  the 68000 VInt already uses.
- YM2612: register latches per part, timer A/B periods from `0x24`/`0x25`/
  `0x26`, loads/enables/resets from `0x27`, status bits 0-1 for the timers and
  bit 7 (busy) always 0.
- `vr_host --ym-json FILE` writes the menu and race counters:
  `ym_writes`, `dac_writes`, `keyon_events` ch1..ch6, `psg_writes`, `frames`.
  `vr_host --ym-log FILE` writes each resolved data-port write as
  little-endian `u16 frame, u8 part, u8 reg, u8 data`; frames are absolute,
  so the race starts at frame 1820.

The counters use task 12's definitions: every YM port write (address or data),
a DAC write is a part-I data write to register `0x2A`, a key-on is a `0x28`
data write with a nonzero operator mask, and PSG writes from either CPU count.
The log callback sees data-port writes only.

## Comparison with `docs/research/sound-activity.json`

Run: `vr_host ROM --ym-json local/snd/t94/ym.json` (the usual 1,820 boot/menu
frames, then the 600 race frames). The run is deterministic; two runs produced
the same JSON.

| measure | menu GPGX | menu host | diff | race GPGX | race host | diff |
|---|---:|---:|---:|---:|---:|---:|
| frames | 1,820 | 1,820 | 0 | 600 | 600 | 0 |
| YM writes | 106,908 | 110,084 | +3,176 (+2.9708%) | 66,184 | 68,928 | +2,744 (+4.1460%) |
| DAC writes | 39,483 | 40,879 | +1,396 (+3.5357%) | 27,335 | 28,695 | +1,360 (+4.9753%) |
| PSG writes | 8 | 8 | 0 | 0 | 0 | 0 |
| key-ons ch1..ch6 | 84/36/81/24/16/16 | 85/36/83/26/16/16 | +5 total | 47/20/78/0/14/24 | 47/20/78/0/14/24 | 0 |

The race key-on counts match exactly, the menu key-on total is +5 (1.9455%),
and the race DAC count is +1,360 (4.9753%), inside the gate's 5% bound. The
first resolved write is at frame 11; the GPGX log's first YM write is at
frame 12. The game writes `0x27 = 0` throughout the logged windows, so its
sound driver never enables the YM timers in this schedule.

The console builds still compile without `MD_Z80`; `md.c` without `MD_Z80`
has the same `.text` size as the previous commit (5,548 bytes), and
`svp_replay` still matches 150/150.

## What is not determined

- The audible result and the YM2612/PSG/DAC mix; this task logs registers, it
  does not synthesise or render samples.
- Why the race DAC stream is 4.9753% above GPGX's. The two streams agree on
  the key-ons but differ in per-frame DAC phase; the vendored core's
  instruction timing and the interrupt phase are the likely sources, not the
  register definitions.
- Whether the YM timer model is exercised at all: all `0x27` writes in these
  windows are zero, so the timers stay disabled.
- Behaviour outside this schedule, and any console-side sound: `MD_Z80` is
  host-only and the RP2350 build keeps the stub.
- Whether replaying `--ym-log` reproduces the stream sample for sample; that
  is task 95's job.

## 2026-12-05: the Z80 catches up instead of running every line

Console logs showed the Z80 at about 90 ms a second in a race and 140-280 in
some seconds.  A PC histogram of core 0 in the emulator (method in
`m68k-profile.md`) showed why the ordinary cost is high: the driver never
enables the YM timers, so between interrupts it sits in its wait loop, and
`zsnd_run_line()` entered that loop 262 times a frame: one skip, a 64-bit
division and three stepped instructions per line, about 1,200 processor
cycles for a line in which nothing happens.

`zsnd_defer_line()` now only notes the line.  `zsnd_sync()` runs the noted
lines at line 224 (the interrupt), before a 68000 write or read of the sound
side, and at the end of the frame; with the timers off it first lets
`zsnd_skip_idle()` skip to the end of the last noted line.  The YM callback
takes its time stamp from `z->line`.  `zsnd_run_line()` also tests the PC and
opcode before calling either shortcut, and moves `cyc` and `z80_ts` back
together before the cartridge's 32-bit `cyc` can wrap (after twenty minutes
of sound the old loop would have run 2^32 T-states in one line).

Checks: `z80_replay` with `ZSND_DEFER=1` writes the same YM log as without
and as `vr_host` (89,506 writes over the automatic race start), and with
`ZSND_LINES=1` the same line for every write.  Emulator, sound driver idle:
`z80_ms` 68 -> 6 a second.  Not measured yet: the console with music, and
what the 140-280 ms seconds are.

### The burst seconds: the driver's main loop

The console log after the change above: `z80_ms` 93 -> 75 a second in the
race, and still 200-256 in a few seconds, some with no DAC write at all.  A
105 s race's command log replayed on the PC with a step counter showed
those seconds stepping 390,000 instructions, all in one loop: the driver's
main loop from 0x00A3, which, while a sound is going (0x1F83 not 0) and
there is no sample to play, reads four bytes and jumps back, 14 instructions
and 128 T-states a pass, until the interrupt or the 68000 changes one of
them.  `zsnd_skip_idle()` now skips its whole passes (the code is checked by
hash, as the DAC loop's is).

Checks, on that 6,320-frame log: the YM log with lines is the same as before
the change, with and without `ZSND_DEFER=1`, and the same as `vr_host`'s own
Z80; `ZSND_STATE=FILE` (the whole sound state) is the same as a build with
`-DZSND_IDLE_SKIP=0 -DZSND_DAC_FAST=0` at nine frame counts, four of them
inside a burst.  The PC replay of the log takes 0.15 s against 0.37 s.
