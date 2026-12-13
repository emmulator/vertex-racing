# zsnd and engine/fm on the cart (task 99)

`uvmc2/fmbench` now runs Virtua Racing's sound side from the card: the
68000's recorded sound-side writes drive `engine/snd/zsnd.c`, and its YM2612
writes drive `engine/fm/fm.c` to the jack.  The old `FMBENCH/YM.BIN` mode is
kept as the fallback when `FMBENCH/CMD.BIN` is absent.

## What runs

`setup` loads `VRACER/VR.MD` (2,097,152 bytes) and `FMBENCH/CMD.BIN`
(238,152 bytes, 29,769 8-byte records) into PSRAM.  `restart` initialises
`zsnd` on the ROM and the first command record.  Each game frame
`play_frame_cmd` runs 262 lines in `md.c` order (225 through 224): records
whose frame position is due are applied with `zsnd_m68k_write`, then
`zsnd_run_line` gives the Z80 228 T-states and raises the IM 1 interrupt at
line 224.  Its YM writes are buffered with the line's sample position.

`play_frame_ym` is the old path: 5-byte `vr_host --ym-log` records spread
evenly over the frame.  It is used only when CMD.BIN is missing or short.

## Timing

A game frame is 534.04 jack samples at 32 kHz, so `spf` alternates 534 and
535.  A write made in the L-th line of the run (L = 0 at line 225) lands at
sample `L * spf / 262` of that frame, not at an even spread.  All writes in
one line land at the line's first sample; the Z80's own line work is not
sub-divided.

## Measurements

Host `vr_host ROM --ym-log A --z80-cmd-log C` for frames 0-2419, then the
gate's count over race frames 1820-2419, part I only:

    keyons=47,20,78,0,14,24 dac=28695

Both cart builds print the same line after their first pass's race window.

One Vectrex_EMU run of `run 2600`, card with the ROM and CMD.BIN, maxima after
the first `FMBENCH load=` line:

| build | load | z80 | fm | max_us | keyons line |
|---|---:|---:|---:|---:|---|
| 150 MHz | 95% | 48% | 52% | 19,270 | present |
| 300 MHz | 51% | 24% | 28% | 9,635 | present |

The 300 MHz build stays under the 16,688 us game frame.  The 150 MHz build
reaches the race and prints the key-ons in this run, but its slowest frames
exceed 16,688 us, so it does not keep real time; the gate allows it to miss
the key-ons line.

## Sizes

- `fmbench.um2`: 153,176 bytes (150 MHz), 154,136 bytes (300 MHz).
- ELF `.text` / `.data` / `.bss`: 154,548 / 2,700 / 92,924 bytes (150 MHz);
  155,508 / 2,700 / 92,924 bytes (300 MHz).
- `sizeof(zsnd_t)` 8,360 bytes, `sizeof(fm_t)` 3,452 bytes, `sizeof(z80)`
  80 bytes; the YM write buffer is 512 x 6 bytes.

## What is not determined

- Whether the emulator's load figures match the console; Vectrex_EMU is the
  gate, and the 150 MHz margin is already below real time there.
- How the line-boundary approximation sounds: all writes in a line land at
  its first sample, so the sub-line order inside a line is lost.
- Whether the 512-entry YM write buffer can overflow on another ROM log; this
  log's maximum is 185 writes in a frame.
