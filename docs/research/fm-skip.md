# Skipping silent FM output in fm_step: measured, not implemented
Goal: skip the output arithmetic of channels or operators whose output is
exactly zero, without changing a sample.  Step 1 measured how much there is
to skip; the new share is under 15%, so `fm.c` is unchanged.

## What was measured

A private copy of HEAD's `fm.c` with counters (in `local/fmskip/`, not
committed) ran under `tools/ym/fm_render.c` over a `vr_host --ym-log`.  Race
window = frames 1820..2419 (the gate-table window of fm-engine.md); menu
window = frames 0..1819.  Counts are per `fm_step` over the five FM channels
(channel 6 is the DAC), after the envelope and phase update.

- inactive: `active` bit clear; `fm_step` already skips the channel.
- carq: every carrier (per algorithm) has `env_att >= 0x380`.
- carz: every carrier has `env_total4 >= 3328`, the smallest value at which
  `attenuation_to_volume` is zero for every sine value (exact zero criterion).
- extra: carz minus inactive, the share a new skip could win.

Race window, default build, % of fm_step calls (`-DFM_HALF_RATE=1` in the
second row of each cell):

| channel | inactive | carq | carz | extra | quiet operator-steps |
|---|---:|---:|---:|---:|---:|
| 1 | 30.9 / 37.7 | 30.9 / 37.8 | 33.8 / 39.2 | 2.9 / 1.5 | 35.1 / 40.0 |
| 2 | 32.9 / 38.8 | 33.1 / 39.2 | 36.3 / 40.8 | 3.4 / 2.0 | 33.2 / 39.1 |
| 3 | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 |
| 4 | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 |
| 5 | 41.7 / 47.6 | 41.9 / 48.0 | 45.1 / 49.6 | 3.4 / 1.9 | 42.1 / 47.9 |
| mean | 21.1 / 24.8 | 21.2 / 25.0 | 23.0 / 25.9 | 1.9 / 1.1 | |

Menu means: inactive 43.8 / 46.1, carq 44.1 / 48.2, carz 47.3 / 50.2, extra
3.6 / 4.1.  Channels 3 and 4 are keyed and audible for the whole race.

## Why nothing is implemented

carq/carz average above 15%, but 21 of the 21.2 points (race, default) are
channels the existing `active` gate already skips.  The new share is 1.9%
(default) / 1.1% (half rate) of channel-steps in the race, 3.6% / 4.1% in the
menu: it cannot reach 10% of `fm_render`, and a per-step carrier test would eat
part of it.  Quiet single operators in an active channel are rarer: channels 3
and 4 never have one.  The extra exists because `active` is recomputed only
on a register write or every 4096 steps (`prepare`), and a keyed channel
decaying past the cutoff never enters release.
## Timing and size (baseline, for reference)

`tools/ym/fm_render.c`, race window, user CPU, best of 5, `cc -O2`: 0.280 s
default, 0.321 s with `-DFM_HALF_RATE=1` (the tool steps at the native rate
and filters in both builds, so it does not show the half-rate saving).  No
console timing or `fm.o` size was taken.

## How to reproduce

    make -C engine host
    engine/build/host/vr_host "$HOME/ROMs/genesis/Virtua Racing (USA).md" \
        --ym-log local/fmskip/ym.bin
    git show HEAD:engine/fm/fm.c > local/fmskip/fm_head.c
    # add counters after the phase update in fm_step, then
    cc -std=c99 -O2 -DFM_HALF_RATE=N -Iengine/fm tools/ym/fm_render.c fm_stats.c
    ./a.out local/fmskip/ym.bin /tmp/o.wav 1820 600   # race, minus "1820 0"
    ./a.out local/fmskip/ym.bin /tmp/o.wav 0 1820     # menu

The tool steps the engine through warm-up frames too, hence the subtraction.

## What is not determined

- Whether making `active` track the cutoff (recomputing it more often, or on
  a quiet-carrier test) would give a measurable gain on the console; the
  PC numbers say at most 1-4% of channel-steps.
- The console cost of the FM engine after any change; only the PC was used.
