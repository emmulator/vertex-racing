# Sound activity: YM2612, PSG and DAC during the menu and the race

This measures how Virtua Racing's Genesis sound is produced over the shared
schedule: `start_race()` (boot, title, menus) followed by
`race_frame(0..599)`. It counts register writes, not samples; task 13 measures
the rendered audio and its storage cost.

## Method

- `tools/snd/ym-psg-log.patch` instruments the local Genesis Plus GX copy at
  the two write hooks named in the plan, `fm_write` and `psg_write`. Every call
  is appended to a power-of-two ring buffer with the CPU cycle timestamp passed
  to the hook (frame-relative, because the core subtracts the frame's cycle
  count at the end of each frame).
- `tools/snd/sound_capture.py` builds the log by draining the ring from its own
  libretro audio-batch callback after every emulated frame. It writes the
  git-ignored `local/snd/soundlog.npz` and the SVP op counts for the race in
  `local/snd/ops.json`.
- `tools/snd/sound_summary.py` prints the JSON below. The menu window is every
  frame of `start_race()`; the race window is the 600 frames of
  `race_frame(0..599)`.
- The SVP op counts in `local/snd/ops.json` equal `local/svp/ops_ref.json` for
  all 600 race frames, so the sound logging did not change emulation.

The summary keys mean:

- `ym_writes`: every `fm_write` call, both address-port and data-port writes.
- `psg_writes`: every `psg_write` call.
- `dac_writes`: YM data-port writes to register `0x2A` (DAC data).
- `keyon_events`: YM register `0x28` data writes with a nonzero operator mask;
  channel is `(data & 3) + 3` if `(data & 4)`, giving `ch1`..`ch6`.
- `ym_registers_used`: distinct `(port, register)` pairs touched by YM writes
  (port 0 = `0x00`-`0xFF`, port 1 = `0x100`-`0x1FF`).
- Rates use 60 frames per second.

## Menu window

| measure | value |
|---|---|
| frames | 1,820 |
| YM writes | 106,908 |
| YM writes per second | 3,524.4396 |
| YM writes per frame (mean / p90 / max) | 58.7407 / 246.0 / 349 |
| PSG writes | 8 |
| PSG writes per second | 0.2637 |
| DAC writes (reg `0x2A`) | 39,483 |
| DAC writes per second | 1,301.6374 |
| key-on events (`ch1`..`ch6`) | 84 / 36 / 81 / 24 / 16 / 16 |
| channels keyed | 6 |
| frames with any write | 0.7346 |
| distinct YM register pairs | 196 |

## Race window

| measure | value |
|---|---|
| frames | 600 |
| YM writes | 66,184 |
| YM writes per second | 6,618.4 |
| YM writes per frame (mean / p90 / max) | 110.3067 / 270.0 / 296 |
| PSG writes | 0 |
| PSG writes per second | 0.0 |
| DAC writes (reg `0x2A`) | 27,335 |
| DAC writes per second | 2,733.5 |
| key-on events (`ch1`..`ch6`) | 47 / 20 / 78 / 0 / 14 / 24 |
| channels keyed | 5 |
| frames with any write | 0.9383 |
| distinct YM register pairs | 42 |

## What the numbers show

- PSG activity is negligible in both windows: 8 writes in the menu and 0 during
  the race.
- DAC writes are a large part of the YM traffic: 39,483 of the 106,908 menu YM
  writes, and 27,335 of the 66,184 race YM writes.
- The race writes YM registers at 6,618.4 per second, versus 3,524.4396 per
  second in the menu, and touches 42 distinct register pairs versus 196 in the
  menu.
- Key-on events cover all six channels in the menu and five channels in the
  race; `ch4` has 0 key-on events in the race.
- The race has YM or PSG writes in 0.9383 of frames; the menu in 0.7346.

## What is not determined

- The audible result, and whether the 8 menu PSG writes are audible at all.
- The DAC data's effective sample rate and whether the `0x2A` writes form a
  continuous PCM stream; this task counts writes, not the DAC clock.
- Whether the `ch6` key-on events in the race are FM key-ons or are tied to DAC
  playback on channel 6.
- The cost of replaying this register log, or of emulating the YM2612 and PSG on
  the RP2350; task 13 measures the rendered audio and its storage cost.
- What happens outside this schedule: the log covers boot, menus and the 600
  race frames only.
