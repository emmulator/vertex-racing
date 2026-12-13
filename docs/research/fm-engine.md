# A slim C YM2612 engine for the cart

`engine/fm/fm.c` is the FM core the UVMC2 cart can run: plain C99, integer
arithmetic only, no heap, all tables `static const` except the 1024-entry sine
waveform, which `fm_init` builds once into the struct.  `sizeof(fm_t)` is
3452 bytes (host `cc -std=c99`, from the gate's size check), well under the
4096-byte budget.

## What was ported

The YM2612 FM path is ported from Aaron Giles' ymfm (`engine/ymfm/`,
BSD 3-Clause; the notice is in `fm.c`):

- the sine, attenuation-to-volume, attenuation-increment and detune tables
  and the keycode/block/fnum phase-step arithmetic (`ymfm_fm.ipp`,
  `ymfm_opn.cpp`);
- the envelope generator: attack/decay/sustain/release, key scaling,
  total level, the 4/3 envelope-rate counter and the 0x380 quiet cutoff;
- the phase generator (fnum/block, detune, multiple) and the 10.10 phase
  accumulator;
- the eight 4-operator algorithms, operator feedback, and the channel
  operator order `0,2,1,3` that ymfm uses for the OPN(A) register map;
- key-on/off (0x28), the 0xA0-0xAF latched frequency pairs, total level,
  L/R enables (0xB4 bits 6-7), DAC data/enable (0x2A/0x2B/0x2C), the DAC
  discontinuity (+4/-3) and ymfm's `*128*64/(6*65)` scaling.

`fm_step` advances one chip-rate sample (53,267 Hz).  `fm_render` runs the
chip sample through a 15-tap bandstop FIR (16-20 kHz, Q15) and then resamples
with a Q24 phase accumulator and a Q15 interpolation fraction to `out_rate`,
returning `(L+R)/2`.  The FIR removes the band that would fold into
10-16 kHz at 32 kHz; the Q24 resampler alone is within 11 LSB of the old
double linear interpolator, and the filtered race WAV is four samples
shorter than ymfm's.
`tools/ym/fm_render.c` uses the same FIR and Q24 resampler and keeps the 1.4
gain so the two WAVs can be compared directly.

The per-channel algorithm, feedback shift and output enables are cached in
`prepare`; the four-operator output is a switch on the cached algorithm and
`clock_envelope` is inlined.  `env_total4` is precomputed when either part
changes, so the sample loop does no clamp or quiet branch.
## What was simplified or omitted

LFO (AM/PM), SSG-EG, channel-3 special mode, timers, ADPCM, noise/rhythm and
the 2-operator OPN mode are absent.  Task 93 measured that Virtua Racing
never enables LFO, SSG-EG or channel-3 special mode, writes timers but leaves
them disabled (`0x27 = 0`), uses the DAC on channel 6 and does not use the
PSG.  AMS/FMS are 0 at every key-on, so the LFO AM offset can be dropped.
The PSG and the 68000/Z80 side are outside this engine.
## Aliasing

At 32 kHz the old linear resampler put 15.28% of race channel 4's energy
(last 2.5 s) in 10-16 kHz; ymfm at 44.1 kHz puts 7.2% there.  The 15-tap
bandstop at 16-20 kHz, the band that folds into 10-16 kHz, lowers the share
to 8.51% with the gate's Hann-windowed spectrum.  A full lowpass at 16 kHz
lowers it further but drops the channel-3/4 envelope correlation below 0.95
(0.87/0.92), because the reference's aliased energy also shapes its 20 ms
RMS envelope.  The notch leaves 20-26.6 kHz folded below 10 kHz; see
"What is not determined".
## Gate table

`tools/ym/ym_render` (ymfm) and `tools/ym/fm_render` (this engine) on the
same `vr_host --ym-log`, `--rate 32000`, mono mix, RMS in 20 ms windows,
lag 0.  The RMS figures are the whole-file RMS of the rendered window.

| case | need | corr | RMS ymfm | RMS ours |
|---|---:|---:|---:|---:|
| race mix (1820, 600) | 0.98 | 0.9998 | 1901 | 1847 |
| race ch1 | 0.95 | 1.0000 | 1145 | 1145 |
| race ch2 | 0.95 | 0.9978 | 736 | 726 |
| race ch3 | 0.95 | 0.9525 | 874 | 843 |
| race ch4 | 0.95 | 0.9771 | 1085 | 1028 |
| race ch5 | 0.95 | 0.9969 | 721 | 713 |
| race ch6 (DAC) | 0.95 | 1.0000 | 1158 | 1157 |
| menu mix (0, 1820) | 0.95 | 0.9990 | 1184 | 1165 |

Aliasing: race ch4, samples from 7.5 s, 10-16 kHz share 8.51% (need <= 9.0).
## Speed

`uvmc2/fmbench` at 150 MHz in Vectrex_EMU, `run 2100`, FMBENCH lines after
the first: this machine measured load max 68 menu / 68 race before the task
and 54 / 55 after (need <= 40).  The filter costs about 3 points; the rest
is `fm_step`'s four-operator output.  The target is missed; the full table
and what was tried are in `docs/superpowers/blocked-task-97.md`.

## Build

`make -C tools/ym` builds both tools with `-Wall -Wextra` and no warnings.
`fm.c` also compiles with `cc -std=c99 -Wall -Wextra -O2` and, when installed,
`arm-none-eabi-gcc -mcpu=cortex-m33 -mthumb -O2 -Wall -Wextra`.

## What is not determined

- Whether the 40% load target can be reached on this emulator with exact
  YM arithmetic.  The product approximation for attenuation-to-volume is
  within 5 LSB but the feedback channels diverge (race ch4 envelope
  correlation 0.585), so it cannot be used for them; the exact path is
  already table-lookup based.
- The audible effect of the aliasing that remains below 10 kHz (from
  20-26.6 kHz folding).  The gate only measures 10-16 kHz.
- The console's own load with the new engine; the emulator is the gate.
