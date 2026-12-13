# YM2612 features used by Virtua Racing

Measurement of the YM2612 features Virtua Racing's sound driver uses in the
menu and race windows of the shared schedule, from task 12's register log
`local/snd/soundlog.npz` (no emulator). Script: `tools/snd/fm_features.py`;
JSON: `docs/research/fm-features.json`.

## Method

- One pass in write order keeps the YM address latch and register state. A
  key-on is a `0x28` data write with a nonzero operator mask, as task 12
  counts it, so `keyon_events` equals `docs/research/sound-activity.json`.
- Address-port writes only set the latch; the state and counts below use
  data-port writes.
- "In effect at a key-on" is the state just before the write; state carries
  across the menu/race boundary. Channels 1-3 use port 0, channels 4-6 port 1
  (`0x100` offset). Algorithm/feedback is `0xB0+n`/`0x1B0+n`, AMS/FMS/pan is
  `0xB4+n`/`0x1B4+n`, and operator registers are `0x30`/`0x40`/.../`0x90` +
  `4*op + channel` (+`0x100` for ch4-6). The core's `YM2612ResetChip` leaves 0
  in `0x30`-`0xB2` and `0xC0` in `0xB4`-`0xB6`, both ports.
- `freq_hz` uses task 92's formula, sampled at key-on from `0xA0+n`/`0xA4+n`.
- `patches` is the set of the 28 operator values plus full `0xB0` and `0xB4`
  bytes at key-on, counted across channels; `patches_per_channel` counts the
  same tuples per channel, so its sum can exceed `patches`.

## Key-on events

| channel | ch1 | ch2 | ch3 | ch4 | ch5 | ch6 |
|---|---:|---:|---:|---:|---:|---:|
| menu | 84 | 36 | 81 | 24 | 16 | 16 |
| race | 47 | 20 | 78 | 0 | 14 | 24 |

These equal `docs/research/sound-activity.json` in both windows.

## Algorithms and feedback at key-on

`algorithms` is `0xB0+n` bits 3-5; `feedback` is bits 0-2. "none" is an empty
list (no key-on for that channel in the window).

| channel | algorithms menu | algorithms race | feedback menu | feedback race |
|---|---|---|---|---|
| ch1 | 2, 3, 5, 7 | 5 | 0, 4 | 0 |
| ch2 | 2, 3, 5, 7 | 7 | 0, 2, 4, 6 | 4 |
| ch3 | 3, 5, 7 | 5 | 0, 4, 6 | 0 |
| ch4 | 5, 7 | none | 0, 2, 4, 5, 6 | none |
| ch5 | 5, 7 | 7 | 0, 2, 6 | 4 |
| ch6 | 6, 7 | 6, 7 | 2, 4 | 2, 4 |

Across channels the menu uses algorithms 2, 3, 5, 6, 7 and feedback 0, 2, 4,
5, 6; the race uses algorithms 5, 6, 7 and feedback 0, 2, 4.

## Optional features and DAC

| feature | menu | race |
|---|---|---|
| LFO ever enabled | false | false |
| LFO rates | none | none |
| SSG-EG used | false | false |
| channel-3 special mode | false | false |
| timer writes (`0x24`-`0x27`) | 42 | 54 |
| DAC enabled at frame end | 0.1775 | 0.3683 |

AMS/FMS are 0 for every keyed-on channel in both windows; ch4 has no key-on in
the race, so its lists are empty.

## Instruments

| channel | all (`patches`) | ch1 | ch2 | ch3 | ch4 | ch5 | ch6 |
|---|---:|---:|---:|---:|---:|---:|---:|
| menu | 48 | 16 | 9 | 13 | 7 | 4 | 3 |
| race | 5 | 1 | 1 | 1 | 0 | 1 | 2 |

`patches` is the global distinct set; `patches_per_channel` is the per-channel
set.

## Key-on frequency range (Hz)

| channel | menu min | menu max | race min | race max |
|---|---:|---:|---:|---:|
| ch1 | 58.3177 | 3524.2594 | 82.5998 | 220.2662 |
| ch2 | 41.2999 | 1175.295 | 261.7185 | 1175.295 |
| ch3 | 58.3177 | 3524.2594 | 65.4296 | 293.8237 |
| ch4 | 73.4559 | 659.9858 | null | null |
| ch5 | 49.0214 | 659.9858 | 130.8593 | 881.0648 |
| ch6 | 523.437 | 2093.7482 | 523.437 | 2093.7482 |

## What a smaller FM engine could leave out

- LFO: `ever_enabled` is false and no LFO rates were written in either window,
  so LFO generation, its rate table and AM/PM modulation can be omitted.
- SSG-EG and channel-3 special mode: both are false, so SSG-EG envelope modes,
  CSM and 3-slot mode can be omitted.
- AMS/FMS: every keyed-on channel has AMS and FMS 0, so LFO depth scaling can
  be omitted (consistent with the LFO being off).
- Timers: the timer range is written 42 times in the menu and 54 times in the
  race, but only the count is recorded, not the enable bits; a minimal engine
  must accept the writes, and whether timer support is needed is not determined.
- Keep algorithm/feedback (the observed values vary), the DAC (the enable bit
  is set at frame end in a nonzero share of frames), and the six channel/key-on
  paths (the menu keys all six channels; the race keys five and has no ch4
  key-on).

## What is not determined

- The audible result: which instrument or sound each channel plays, and whether
  the features that are present are audible.
- Channels keyed on before a window: features are sampled only at key-on, so a
  channel with no key-on in the race (ch4) has empty algorithm, feedback,
  AMS/FMS and frequency ranges even if it is still sounding.
- The register state between key-ons: algorithm, feedback, AMS/FMS and operator
  values can change without a new key-on; those changes are not sampled here.
- Timer behaviour: `timer_writes` counts writes to `0x24`-`0x27` but does not
  record the timer-enable/load bits, so whether the timers actually run is not
  determined.
- DAC output: `dac_enabled_fraction` is the share of frames with `0x2B` bit 7
  set at frame end; it does not measure sample data, sample rate or audibility.
- The PSG and the rendered mix: this task covers YM2612 register features only.
- Other courses, race states or input schedules: only this menu and race window
  are measured.
