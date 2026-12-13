# Sound channels in Virtua Racing

Measurement of each Genesis sound source on its own over the shared schedule
(`start_race()` then `race_frame(0..599)`), using the instrumented Genesis Plus
GX copy in `local/snd/gpgx_ch/` and the patch `tools/snd/ym-chmask.patch`.
Data: `docs/research/sound-channels.json`; the WAVs are under the git-ignored
`local/snd/ch/`.

## Method

The patch makes the core's mixer honour `VR_CHMASK`, read once at `retro_init`:
one bit per source (FM channels 1-6, with channel 6 including the DAC when the
DAC is enabled, and the PSG).  A masked source contributes zero; emulation and
timing are unchanged.  `tools/snd/channel_capture.py` runs the schedule once per
mask (all sources and each single source), each in a fresh process, and writes
stereo WAVs at the JSON sample rate for the menu and race windows.

The speed byte is read at 68000 address `0xFF9005` after every race frame; the
stored series is shifted by the `speed_lead_frames` value measured in
`docs/research/hud-ram.md`, so it is the HUD reading at each race frame.  The
SVP op count per race frame with the all-sources mask equals
`local/svp/ops_ref.json`.

## Windows

| window | frames | samples/channel | sum_corr |
|---|---:|---:|---:|
| menu | 1820 | 1339424 | 0.9985 |
| race | 600 | 441569 | 1.0 |

`sum_corr` is the Pearson correlation of the sample-wise sum of the
single-source WAVs with the `all` WAV.  The race window is effectively exact
(1.0); the menu window is 0.9985, consistent with the small clipping and
16-bit rounding of the shared mixer.

## Each source on its own

`rms` and `peak` are over the interleaved stereo samples; `active_fraction` is
the share of 0.01 s blocks whose peak is at least 64.

| source | menu rms | menu peak | menu active | race rms | race peak | race active |
|---|---:|---:|---:|---:|---:|---:|
| all | 1167.4153 | 10551 | 0.8564 | 1915.1188 | 13626 | 1.0 |
| ch1 | 488.8229 | 2827 | 0.5305 | 1023.8187 | 2803 | 0.6583 |
| ch2 | 387.7992 | 3022 | 0.3441 | 405.4907 | 2301 | 0.6314 |
| ch3 | 390.8605 | 1640 | 0.544 | 659.8402 | 1734 | 1.0 |
| ch4 | 552.0173 | 2192 | 0.7758 | 909.6428 | 2143 | 1.0 |
| ch5 | 322.1458 | 2819 | 0.4445 | 360.1208 | 2261 | 0.5435 |
| ch6 | 650.0448 | 7447 | 0.2338 | 1024.8459 | 7297 | 0.4695 |
| psg | 10.6084 | 768 | 0.001 | 0.0 | 0 | 0.0 |

The PSG is essentially silent in the menu and silent in the race.  Channel 6
has the largest peaks in both windows.  Channels 3 and 4 are active in every
race block; channels 1, 2 and 5 are active in roughly half to two thirds of
them.

## FM frequency and the car's speed

For each race frame the frequency is taken from the last FNUM1/FNUM2 writes
before the frame end, `fnum * 7670453 / (144 * 2^(21 - block))` (registers
`0xA0`-`0xA6`, port 0 for channels 1-3 and port 1 for channels 4-6).  A channel
is keyed on when its last key-on write has a nonzero operator mask.

| channel | keyed frames | keyed fraction | min freq_hz | max freq_hz | speed_corr |
|---|---:|---:|---:|---:|---:|
| ch1 | 316 | 0.5267 | 82.5998 | 220.2662 | 0.1824 |
| ch2 | 315 | 0.525 | 258.061 | 1189.9252 | -0.2289 |
| ch3 | 350 | 0.5833 | 65.4296 | 297.4813 | 0.0085 |
| ch4 | 600 | 1.0 | 384.2467 | 722.5707 | 0.605 |
| ch5 | 262 | 0.4367 | 130.8593 | 888.38 | -0.3374 |
| ch6 | 129 | 0.215 | 523.437 | 2093.7482 | 0.2348 |

Channel 4 is the only FM channel keyed on for all 600 race frames and has the
highest correlation with speed (0.605).  Its frequency range over the race is
384.2467-722.5707 Hz.  The other channels have weak or negative correlations.
The speed series gives 121 at frames 40-43 and 172 at frames 100-103, the HUD
readings in `docs/research/hud-ram.md`.

## What is not determined

- Which instrument or sound each channel plays.  The isolated WAVs are the
  audio, but this measurement does not label them as engine, music or effect.
- Whether channel 4 is the engine sound itself or a related transmission/road
  sound.  Only its frequency correlation with speed is measured.
- Why channels 2 and 5 have negative correlations and channel 3 is almost
  uncorrelated.  The register data alone does not say what they are doing.
- Whether channel 6's output is FM channel 6, the DAC, or both.  The mask keeps
  channel 6 as a unit (the DAC is included when enabled), so this task does not
  separate them.
- Whether the same channel roles hold on other courses, other race states or a
  different input schedule.  Only this menu and this 600-frame race were
  measured.
- The exact cause of the small menu `sum_corr` deficit (0.9985): clipping,
  16-bit rounding or another non-linearity in the shared mixer is not isolated
  here.
- The first six speed values have no earlier work-RAM frame to align against;
  they keep the raw read and are not HUD readings.
