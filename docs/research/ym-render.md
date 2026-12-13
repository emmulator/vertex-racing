# YM2612 synthesis on the PC from the host engine's register log (task 95)

`tools/ym/ym_render` plays the `vr_host --ym-log` stream (task 94) through
ymfm's YM2612 (`engine/ymfm/`, BSD 3-Clause, vendored unmodified) and writes a
44.1 kHz stereo 16-bit WAV. PC only; nothing here is in the console builds.

    make -C tools/ym
    tools/ym/ym_render local/snd/t94/ym.bin local/snd/ym/race.wav 1820 600
    tools/ym/ym_render local/snd/t94/ym.bin local/snd/ym/menu.wav 0 1820

Timing is NTSC: 896,040 master clocks per frame, one chip sample per 1,008
(53,267 Hz, 888.93 samples per frame), linearly resampled to 44.1 kHz. The
log has no time inside a frame, so each frame's writes are spread evenly over
its samples. Writes before the first frame asked for are applied silently, so
the chip state is the game's. Output gain 1.4 matches the GPGX recordings'
RMS level.

## Comparison with the GPGX recordings (`local/snd/ch/*_all.wav`, task 92)

Mono mix; envelope = RMS in 20 ms windows.

| window | length ours / GPGX | RMS ours / GPGX | peak ours / GPGX | envelope corr (lag 0) | best lag | corr at best lag | log-spectrum corr |
|---|---|---|---|---:|---:|---:|---:|
| race, frames 1820-2419 | 10.013 / 10.013 s | 1900 / 1915 | 11924 / 13626 | 0.438 | -80 ms | 0.945 | 0.785 |
| menu, frames 0-1819 | 30.372 / 30.372 s | 1184 / 1144 | 10831 / 10551 | 0.633 | -80 ms | 0.776 | 0.831 |

The GPGX recording runs 4 windows (80 ms) offset from ours; at that offset the
race envelopes agree at 0.945. The offset is in how the two recordings were
started, not in the register stream (the key-on counts per channel match
exactly, task 94).

## Speed

Rendering the 10.013 s race took 0.29 s of one x86 core on bajjite (about 34x
real time) at the chip's full 53 kHz rate. That margin will not survive the
move to the RP2350's 150 MHz Cortex-M33 without changes; measuring it there,
or a slimmer engine run at the cart jack's 32 kHz, is the next step.

## Not determined

- Whether the remaining difference is the in-frame write timing (DAC samples
  bunch differently from GPGX's), the 5% extra DAC writes (task 94), or the
  two YM cores' differences. A per-channel comparison needs a channel mute.
- How it sounds to a listener: `local/snd/ym/race.wav` and `menu.wav` are for
  that (ROM-derived, not committed).
