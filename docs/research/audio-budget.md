# Audio budget: storing and playing Virtua Racing's rendered sound

Task 12 counted YM2612 and PSG register writes. This task records the original
core's actual audio output over the same schedule and converts it to storage
sizes for the UVMC2's 32 kHz mono 16-bit jack.

## Method

- `tools/snd/audio_capture.py` loads the unmodified Genesis Plus GX core at
  `local/svp/core/genesis_plus_gx_libretro.so`, runs `start_race()` (boot,
  title, menus) and `race_frame(0..599)` from `tools/svp/race.py`, and replaces
  the silent libretro audio-batch callback with one that copies every
  interleaved stereo int16 sample.
- It writes `local/snd/menu.wav` and `local/snd/race.wav` at the core's
  reported sample rate (44,100 Hz, 16-bit stereo). Each WAV's sample count
  equals the JSON `samples_per_channel`.
- The menu window is all 1,820 emulated frames of `start_race()`; the race
  window is the 600 frames of `race_frame(0..599)`.
- `peak` is the largest absolute int16 sample in either channel. `rms` is the
  root mean square over both channels in int16 units. `silent_fraction` is the
  share of complete 10 ms blocks (at the core rate) whose peak is below 64; a
  trailing partial block is ignored. `lr_correlation` is the Pearson
  correlation of the left and right channels.
  `loudest_10s_rms` is the highest RMS of any 10 s window (the whole window
  when it is shorter).
- `sizes_bytes` is for 32 kHz mono and is computed from the window's
  `seconds`: `pcm16 = seconds * 32000 * 2`, `adpcm4 = pcm16 / 4`; both are
  rounded to a whole byte. `kib_per_minute` is the same rate per minute.
- The WAVs are ROM-derived and stay in git-ignored `local/`; only the JSON and
  this document are committed.

## Measurements

| measure | menu | race |
|---|---|---|
| sample_rate (Hz) | 44100 | 44100 |
| channels | 2 | 2 |
| frames (60 Hz) | 1820 | 600 |
| samples_per_channel | 1339424 | 441569 |
| seconds | 30.3724 | 10.0129 |
| peak (int16) | 10551 | 13626 |
| rms (int16) | 1167.4153 | 1915.1188 |
| silent_fraction | 0.1436 | 0.0 |
| lr_correlation | 0.9217 | 0.9995 |
| loudest_10s_rms (int16) | 1382.1125 | 1915.8979 |
| pcm16 bytes at 32 kHz mono | 1943834 | 640826 |
| adpcm4 bytes at 32 kHz mono | 485958 | 160206 |
| pcm16 KiB/minute | 3750.0 | 3750.0 |
| adpcm4 KiB/minute | 937.5 | 937.5 |

## What the numbers show

- The race is loud and continuous: `rms` is 1915.1188 and `silent_fraction` is
  0.0. The menu is quieter (`rms` 1167.4153) and has 0.1436 silent blocks.
- The race is effectively mono: `lr_correlation` 0.9995 is above 0.98. The menu
  is not by that threshold: 0.9217, although the channels are still strongly
  correlated.
- The core reports 44,100 Hz while the jack takes 32,000 Hz, a ratio of
  1.378125. Playing the recordings through the jack therefore needs
  resampling. The stored sizes above are the 32 kHz mono equivalent, not the
  size of the 44.1 kHz stereo WAVs.
- The core's reported frame rate is 59.922743 fps, so the 600-frame race is
  10.0129 s; at 44,100 Hz that is 735.9476 samples per frame on average.
- At 32 kHz mono, PCM16 is 64,000 bytes/s (3,840,000 bytes/minute) and ADPCM4
  is 16,000 bytes/s (960,000 bytes/minute), a quarter of PCM16.
- In 8 MiB of PSRAM (8,388,608 bytes), PCM16 holds 2.1845 minutes while ADPCM4
  holds 8.7381 minutes. The measured race window alone is 640,826 bytes as
  PCM16 or 160,206 bytes as ADPCM4; the menu window is 1,943,834 or 485,958
  bytes.

## What is not determined

- The CPU and memory cost of resampling 44.1 kHz to 32 kHz, of the stereo to
  mono downmix, and of ADPCM4 decoding on the RP2350; only storage sizes were
  measured.
- Whether downmixing the menu to mono is acceptable: its 0.9217 correlation is
  below the 0.98 "effectively mono" threshold, so a mono downmix could lose
  some stereo difference.
- The audible quality of 4-bit IMA ADPCM at these signal levels; no listening
  or quality metric was run.
- Whether 44.1 kHz is the original hardware rate or an emulator choice; the
  core reports it, but this task did not compare it with the DAC clock.
- The jack driver's queue depth, startup latency and underrun behaviour with
  these recordings; only the 32 kHz mono format is accounted for.
- Playback of the audio outside the measured schedule (boot, menus and the 600
  race frames).
