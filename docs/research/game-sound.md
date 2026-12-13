# Live Genesis sound in the 300 MHz game build (task 100)

## What was built

- `engine/genesis/md.c` has a new `MD_SND_HOOK` build flag, independent of
  `MD_Z80`.  It keeps task 98's `md_set_sound_write_callback()` (same
  signature) and adds `md_set_sound_line_callback()` (one call per scanline,
  where `MD_Z80` runs `md_run_z80_line`) plus a sound-read callback for the
  YM status and sound-RAM/control reads the 68000 makes.  Without both flags
  its `.text` is unchanged: 5,548 bytes.
- `engine/Makefile` builds `build/host/vr_host_snd`: md.c with
  `-DMD_SND_HOOK` (not `MD_Z80`), linked with `engine/snd/zsnd.c` and
  `engine/z80/z80.c`.  Its `--ym-log` comes from zsnd: the 68000's writes are
  applied as they arrive and `zsnd_run_line` runs from the line callback.
- The console path is `VR_SOUND=1` (default 0).  It compiles md.c with
  `MD_SND_HOOK` and runs zsnd and `engine/fm` on core 0.  The line callback
  runs `zsnd_run_line`; YM writes are kept with their line; after each
  emulated frame its 534/535 samples (32 kHz) are rendered with the writes at
  their line's sample and written to the jack.  No jack means zsnd still runs
  but nothing is rendered or written.
- `make -C uvmc2/vracer snd300` builds `build300snd/vrs300.um2` at 300 MHz
  with `VR_SOUND=1`, reading `VRACER/CODE300S.BIN` (`VR_CODE_ALT=3`).
- `docs/engine-console.md` has the short "Sound build" section.

## Host check

`vr_host ROM --ym-log A` and `vr_host_snd ROM --ym-log B` on the usual 1,820
boot/menu frames and 600 race frames both wrote 89,506 records (447,530
bytes), and `cmp` found them byte-identical.  The first difference before the
sound-read callback was added was at record 13,886: the 68000 had read the
Z80's sound RAM and the YM status from md's stale copy, so its driver ran a
different path.  Routing those reads to zsnd made the logs identical.

## Emulator runs

Vectrex_EMU, `run 3000`, card with `VRACER/VR.MD` and the matching CODE file.
Both runs printed 49 `VRCORE mhz=` lines; the sound run also printed 49
`VRCORE snd` lines.  Last lines:

```text
without sound:
VRCORE mhz=300 emu_fps=14.5 scenes_s=0.0 m68k_ms=4 svp_ms=58 xlat=0 ffpct=30 vec_ms=0 fpl=1.0 out_ms=0 build_ms=0 cut=16 auto=1 race=0

with sound:
VRCORE mhz=300 emu_fps=13.3 scenes_s=0.0 m68k_ms=6 svp_ms=64 xlat=0 ffpct=22 vec_ms=0 fpl=1.0 out_ms=0 build_ms=0 cut=16 auto=1 race=0
VRCORE snd ms=53 z80_ms=18 fm_ms=35 under=1 keyons=85,36,73,26,16,16 dac=26916
```

`vec_ms` is 0 in both because the emulator run did not reach the race
(`race=0`); these are boot/menu lines.  The sound build's image is 264,912
bytes against 194,272 for `vrac300.um2`; both CODE300 files are 174,744 bytes.
The emulator is not real time, so its `emu_fps` is not the console's.

## Fitting with the translation

`make -C uvmc2/vracer snd300 ROM=...` links the sound objects into SRAM.  Before
task 102 the link failed with `region RAM overflowed by 73832 bytes`; the sound
build's sections were `.text` 301,696 B, `.rodata` 54,204 B, `.data` 2,708 B,
`.bss` 235,624 B, with `__bss_end__` 0x20091868 (the default 300 MHz ROM build
ends at 0x20079f7c).  The three sound objects are 40,358 B: z80.c 30,346 B,
fm.c 7,260 B, zsnd.c 2,752 B.

- z80.c, fm.c and zsnd.c are compiled `-mlong-calls` (cold.cmake) and their
  `.text`/`.rodata` go to `.coldcode` at 0x11610000 (cold.ld).  The sound
  build's CODE file is 209,620 B, read as `VRACER/CODE300S.BIN`.
- the YM write log (3,072 B) and the rendered-sample buffer (1,072 B) move to
  PSRAM at 0x600000 and 0x601000; the Z80's 8 KB sound RAM stays in SRAM.
- the sound build links with `--gc-sections` and `--wrap=fprintf`: the Z80's
  invalid-opcode `fprintf` would otherwise pull newlib's vfprintf, dtoa, mprec
  and malloc into SRAM.  The wrapper is `src/snd_stubs.c`.
- the jack ring is 1,024 words (4,096 B) instead of 2,048 (8,192 B), set with
  `UVM2_JACK_RING_LOG2=10` for snd300 only.

After these changes the sound build is `.text` 238,200 B, `.rodata` 50,956 B,
`.data` 1,052 B, `.bss` 227,316 B and `__bss_end__` 0x2007e7f4, leaving 6,156 B
below 0x20080000.  The default images are unchanged (sha256
`ea4c0d7c...f90f994` and `d0df2244...49e0b1`, as in the gate).  Vectrex_EMU,
`run 3000`, card with `VRACER/VR.MD` and `CODE300S.BIN`, `crashed=0`,
`frames=2993`; 49 `VRCORE mhz=` and 49 `VRCORE snd` lines, the last:

```text
VRCORE mhz=300 emu_fps=16.1 scenes_s=0.0 m68k_ms=6 svp_ms=51 xlat=1 ffpct=27 vec_ms=0 fpl=1.0 out_ms=0 build_ms=0 cut=16 auto=1 race=0
VRCORE snd ms=75 z80_ms=25 fm_ms=49 under=0 keyons=85,36,73,26,16,16 dac=26916
```

The emulator is not real time; its `emu_fps` and `snd ms` are not the console's.

## Sound state

The .STA file holds the machine at race frame 0 but no Z80/YM/FM state, so a
loaded race was silent.  Task 103 adds a companion .SND and explicit
little-endian save/load for both sound modules.

- `zsnd_state_bytes/save/load` (8,274 B): every Z80 register, the packed flag
  byte, IFF1/IFF2, IM, iff_delay, int_data, halted, int_pending/nmi_pending
  and cyc (u64); the 8 KB sound RAM; the ROM bank, reset and bus-request
  lines and the T-state count (u64); the YM address latches, status, timer A/B
  periods, countdowns and enables; and the control-pair pending bits.
  `zsnd_load` keeps the ROM pointer and callbacks from `zsnd_init`.
- `fm_state_bytes/save/load` (3,401 B): 24 operators x 30 B (phase, step,
  total level, envelope/sustain/rates/state/key bits, register offset), 6
  channels x 10 B (feedback, algorithm/shift, output bits), the 0x200-byte
  register file, the engine counters and DAC latch, the 1,024-entry sine
  table, the 16-tap FIR history/position and the resampler's Q24 phase and
  previous/current chip samples.  `fm_load` is called after `fm_init`.
- The file is `VRACER/RACEA.SND` / `VRACER/RACEM.SND` (11,687 B): magic
  `VSN1`, u32 version 1, u32 FNV-1a-32 of the matching .STA bytes, then the
  zsnd and fm blobs.
- The sound build links `src/cold.c` with `--wrap=md_save_state`,
  `--wrap=md_load_state` and `--wrap=uvm2_sd_write` (sound target only).  The
  `uvm2_sd_write` wrapper sees the .STA path and writes the .SND right after
  it; `md_load_state` loads the .SND only when its size and hash match, and
  otherwise resets zsnd/fm to power-up.  The .SND buffer is PSRAM offset
  0x510000, after the .STA and before the 0x600000 sound buffers.  The
  default builds link none of this and are byte-identical.
- The PC has the same: `vr_host_snd ROM --save-state S --save-sound N` and
  `--load-state S --load-sound N`.  The save run advances fm over the boot
  with the console's 534/535-sample frames, so N is the race-start state.

Measured on the PC: the straight run's 89,506-record `--ym-log` has 34,464
records at frame 1820 or later; the loaded run wrote 34,464 records, equal
byte for byte.  `tools/ym/fm_state_test` rendered frames 1820..2419 at 32 kHz
in two halves, saved after the first, re-initialised and loaded, and the
second halves matched sample for sample (160,206 samples).

Vectrex_EMU, `run 1500`, card with `VR.MD`, the host's S as `RACEA.STA`, its N
as `RACEA.SND` and the sound build's CODE file as `CODE300S.BIN`:
`crashed=0`, 25 `VRCORE mhz=` lines all `xlat=1`, 25 `VRCORE snd` lines.  The
last mhz line:

```text
VRCORE mhz=300 emu_fps=53.9 scenes_s=13.4 m68k_ms=7 svp_ms=5 xlat=1 ffpct=76 vec_ms=48 fpl=3.0 out_ms=0 build_ms=3 cut=64 auto=1 race=1236
```

The second snd line had `keyons=0,0,7,0,0,0 dac=0`; the last:

```text
VRCORE snd ms=246 z80_ms=85 fm_ms=160 under=0 keyons=58,31,89,1,25,27 dac=75456
```

so the key-on sum rose from 7 to 231 and dac from 0 to 75,456.  The emulator
is not real time; these `emu_fps` and `ms` are not the console's.

## What is not determined

- Whether the sound is correct on the real cartridge and what it costs there;
  only Vectrex_EMU has run it.
- The race-frame cost: the sound build's `ms` above is measured at the
  emulator's frame rate, not the console's 60 frames/s.
- Whether the 512-entry YM write buffer can overflow on another ROM log.
- Whether the console's own .SND write path (the three wrappers) produces the
  same bytes as the PC's save; the emulator test used the PC's S and N.
- What `under=` means on hardware: it counts frames whose
  `uvm2_jack_space()` was 0, which the SDK returns when the queue is already
  at its target lead, not when the DMA has run dry.
- Whether the sound build's 1,024-word jack ring (4,096 B, 32 ms) underruns on
  the console; it holds about two emulated frames, and only the 2,048-word
  ring was measured before task 102.
