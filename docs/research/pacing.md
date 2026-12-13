# When each picture reaches the screen (task 85: automatic detail at 60 Hz)
`make -C uvmc2/vracer all ROM=... VR_PACE_LOG=1` adds one `VRCORE pace` line
per stats window; the default build compiles none of it.  Both builds now run
at 60 Hz.  A new picture is published on every `VR_BEAT`-th display pass: 4
passes at 300 MHz (66.7 ms, 15 pictures/s, 60 emulated frames/s, the Genesis's
own rhythm) and 6 at 150 MHz (100 ms, 10 pictures/s, 40 emulated frames/s).
`VR_BEAT=N` overrides both.  If the next scene is not converted yet, the old
picture stays and the new one goes out as soon as it is ready; the next beat
is counted from that late picture.

## The automatic cut
In auto (the default) core 1 owns the cut rule (`vr_autocut_t`) and publishes
`g_auto_cut`, the cut in use: an integer px^2 that starts at 16.  The cut only
ever takes a value from the ladder 0, 2, 4, 6, 8, 12, 16, 24, 32, 48, 64.
After each new picture it reads that picture's list cost
(`uvm2_list_cycles()` before `uvm2_frame_end()`) and moves the cut the next
`vec_convert_begin()` uses.  The target is `VR_AUTOCUT_TARGET` 20,000 bus
cycles:
- cost > `VR_AUTOCUT_HI` (21,000): the up step is the largest of `cut / 4`,
  2.5 x the overshoot share x `cut`, 2.5 x the overshoot share x 16, and 2,
  where the overshoot share is `(cost - 20,000) / 20,000`; the result is
  rounded up to the ladder and applied at once;
- cost < `VR_AUTOCUT_LO` (19,000) and the picture was on its beat, or its
  conversion took at most three quarters of a beat: the headroom grows by 3
  under 16,000 bus cycles and by 1 otherwise, and the cut takes one ladder
  step down when the headroom reaches `need` (8; doubled, up to 64, when an
  up step comes within four pictures of a lower step, and back to 8 sixteen
  pictures after a lower step);
- a beat that arrives while core 1 is still converting the next scene (the old
  picture stays): step up by the quarter, `max(2, cut / 4)`, rounded up to the
  ladder, after that conversion has run for a whole beat;
- a beat with no scene to convert at all (core 0 has not finished one) leaves
  the cut alone;
then keep the cut on the ladder.  A 60 Hz pass leaves 22,000 bus cycles after
the worker's filler margin, so the thresholds sit below it.
`VR_CUT_START=N` starts a race at fixed N px^2; `VR_CUT_START=auto` (the
default) starts in auto.  Buttons 3+4 cycle auto / 0 / 4 / 16 / 32 / 64.  The
`VRCORE mhz` line's `cut=` is the cutoff in use and `auto=` says whether it is
auto.
Core 1's worker converts in slices (`vec_convert_begin/step/result`).  Each
call returns before the list it is streaming ends, less a 2 ms margin, and
never after `VR_WORKER_BUDGET_US` (15 ms), so the SDK's pacer normally records no
overrun; the console's few are in the results below.  The SDK's filler aims at the whole display period (16.7 ms at 60 Hz);
the worker keeps the cap 2 ms short to leave room for the stream's final park
and the controller read.  Core 0 starts a frame only while a polygon slot is
free and fewer than two scenes are ahead of the screen, so the game runs four
emulated frames per picture shown and its speed follows the beat.  At 60 Hz
that beat already paces core 0 to 60 frames/s, so the separate 60 frames/s
spin is compiled only when `UVM2_HZ < 60`.
## Fields (integers)
| field | covers |
|---|---|
| `n` | new pictures shown in the window |
| `iv` | mean ms between consecutive shown pictures, including the previous window's last |
| `ivsd` | standard deviation of those intervals, ms |
| `ivmax` | longest interval, ms |
| `lat` | mean ms from scene completion to on screen |
| `latmax` | longest such latency, ms |
| `step` | mean race frames between shown scenes, x10 (40 = 4.0) |
| `skip` | scenes core 0 completed but could not hand over |
| `ovr` | SDK pacer overruns in the window |
| `lst` | mean bus cycles of the new pictures' lists |
| `lstmax` | longest such list |
| `o60` | lists over 22,000 cycles |

## Emulator lines (Vectrex_EMU, ROM + race state + CODE files, `run 3000`)

| MHz (Hz) | VR_BEAT | representative line |
|---:|---:|---|
| 300 (60) | 8 | `VRCORE pace n=8 iv=133 ivsd=0 ivmax=133 lat=244 latmax=244 step=40 skip=0 ovr=0 lst=19437 lstmax=19437 o60=0 lstn=8` |
| 150 (60) | 12 | `VRCORE pace n=5 iv=199 ivsd=0 ivmax=200 lat=338 latmax=338 step=40 skip=0 ovr=0 lst=19423 lstmax=19436 o60=0 lstn=5` |

Medians over the pace lines after the first three: at 300 MHz 60 Hz with
`VR_BEAT=8`, `iv=133 ivsd=0 ovr=0 skip=0 step=40 lst=19805`; at 150 MHz 60 Hz
with `VR_BEAT=12`, `iv=199 ivsd=0 ovr=0 skip=0 step=40 lst=20697`.  The auto
cut starts at 16 and the race `VRCORE mhz` lines show many values (16 through
64, settling at 34 in both runs).  The first race windows have heavier lists
(up to 25,783 bus cycles) and overruns; the steady windows are clean.  The
default builds (4 passes at 300 MHz, 6 at 150 MHz) are not in the table
because the emulator converts slower than the console; they run and show every
scene without skipping.

## Auto cut, console results

The user's console logs (2026-11-25/26) give the pace lines these values:

| MHz (Hz) | iv (ms) | ivsd | latency (ms) | cut |
|---:|---:|---:|---:|---|
| 300 (60) | 66 | 0 | ~97-110 | 0-4 for about a third of a race |
| 150 (60) | 99-100 | 0 | 123-141 | mostly 20-35 |

The 300 MHz row is with tasks 87-89: the cut sat at 0-4 for about a third of a
race, with lists of 17,000-20,000 bus cycles.  Overruns came in 2-5 seconds out
of the 18-29 s logs, 1-4 passes each, after a sudden heavy scene.  The 150 MHz
row is before tasks 87-89, when the cut was mostly 20-35.

## What is not determined

- Whether the 2 ms filler margin is enough on the console's PSRAM timing.
- Whether the 300 MHz build's few overruns after a sudden heavy scene matter in
  play, and whether the cut's 0 floor is the right place to stop.
- How the 150 MHz build behaves with tasks 87-89: its console row is from
  before them.
