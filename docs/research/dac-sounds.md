# DAC sounds: splitting the YM2612 DAC write stream

Task 16 splits the YM2612 DAC data writes from task 12's log into runs,
estimates each run's write rate, groups runs into distinct sounds, tests long
runs for a loop, and writes one WAV per distinct sound.  The numbers are the
output of `tools/snd/dac_sounds.py` (`docs/research/dac-sounds.json`); the WAVs
stay in git-ignored `local/snd/dac/NN.wav`.

## Method

- Source: `local/snd/soundlog.npz` (task 12), YM2612/PSG register writes over
  the menu (1820 frames) and race (600 frames).
- A DAC sample is a part-I data-port write after an address-port write of 0x2A;
  there are 39483 in the menu and 27335 in the race.
- Cycle unit: `timing.clock_hz` = 53693175, `timing.cycles_per_frame` = 896040
  (`timing.mcycles_per_line` = 3420 x `timing.lines_per_frame` = 262), `timing.frame_rate`
  = 59.9227; `timing.max_frame_cycles` = 896205, i.e. the frame plus overrun.
- Run split: a run ends at a gap longer than `rules.gap_ms` = 20.0 ms, at a window
  change, or at any DAC-enable (0x2B bit 7) change between consecutive DAC writes.
- Run rate: `rate_hz` = (samples-1)/(last-first timestamp), the mean write rate;
  it includes internal pauses and excludes the >20.0 ms gaps that define runs.
- Grouping: runs are one sound when their bytes are identical or one is a prefix
  of the other (transitive closure); the longest run supplies the stored bytes.
- Loop test: runs longer than `rules.loop_min_seconds` = 1.0 s, shortest p <=
  `rules.loop_max_period_fraction` = 0.5 of the run with at least
  `rules.loop_min_match` = 0.9 of bytes equal the byte p earlier.
- WAV: one 16-bit signed mono PCM file per distinct sound, ((byte-128)*256),
  at its measured rate rounded to whole Hz.

## Window results

| measure | menu | race |
|---|---|---|
| DAC writes | 39483 | 27335 |
| runs | 45 | 27 |
| run seconds min | 0.0045 | 0.0142 |
| run seconds median | 0.0672 | 0.139 |
| run seconds max | 0.9077 | 1.0288 |
| rate min (Hz) | 615.457 | 733.6842 |
| rate median (Hz) | 6649.6883 | 6790.7017 |
| rate max (Hz) | 7507.7949 | 7552.2531 |
| distinct sounds | 12 | 9 |
| writes in distinct fraction | 1.0 | 1.0 |
| looped runs | 0 | 0 |

Both windows have `writes_in_distinct_fraction` 1.0 and empty `loop_seconds`;
every DAC write is in a run and every run is assigned to a distinct sound.

## Distinct sounds

`distinct_total` is 17 (12 menu, 9 race; 4 in both).  `distinct_bytes_total`
is 37042 bytes of 8-bit samples; as 16-bit mono at 32 kHz the distinct sounds need
`storage_bytes.pcm16_32k` = 347828 bytes, versus `storage_bytes.raw8` = 37042 bytes.

| id | windows | occ | samples | rate Hz | seconds | looped | en/dis | race s | race frac |
|---|---|---|---|---|---|---|---|---|---|
| 0 | race | 1 | 7291 | 7085.7212 | 1.029 | false | 1/0 | 1.0288 | 0.2489 |
| 1 | menu | 1 | 6529 | 7192.0226 | 0.9078 | false | 1/0 | 0.0 | - |
| 2 | menu | 1 | 5535 | 6649.6883 | 0.8324 | false | 1/0 | 0.0 | - |
| 3 | race | 1 | 2821 | 6790.7017 | 0.4154 | false | 1/0 | 0.4153 | 0.1005 |
| 4 | menu | 1 | 2733 | 7194.6789 | 0.3799 | false | 1/0 | 0.0 | - |
| 5 | menu | 1 | 2481 | 7195.1703 | 0.3448 | false | 1/0 | 0.0 | - |
| 6 | race | 1 | 2438 | 7074.9856 | 0.3446 | false | 1/0 | 0.3445 | 0.0834 |
| 7 | menu | 1 | 2149 | 7200.1523 | 0.2985 | false | 1/0 | 0.0 | - |
| 8 | race | 2 | 1891 | 7335.0537 | 0.2578 | false | 2/0 | 0.5162 | 0.1249 |
| 9 | menu, race | 6 | 1469 | 7213.4464 | 0.2036 | false | 6/0 | 0.631 | 0.1527 |
| 10 | menu, race | 20 | 1051 | 7283.0404 | 0.1443 | false | 20/0 | 0.8579 | 0.2076 |
| 11 | menu | 2 | 480 | 7223.2396 | 0.0665 | false | 1/1 | 0.0 | - |
| 12 | menu | 1 | 52 | 759.1792 | 0.0685 | false | 0/1 | 0.0 | - |
| 13 | menu, race | 7 | 45 | 862.7252 | 0.0522 | false | 0/7 | 0.1737 | 0.042 |
| 14 | menu, race | 24 | 35 | 896.0656 | 0.0391 | false | 0/24 | 0.1305 | 0.0316 |
| 15 | race | 1 | 29 | 804.1791 | 0.0361 | false | 0/1 | 0.0348 | 0.0084 |
| 16 | menu | 1 | 13 | 895.4086 | 0.0145 | false | 0/1 | 0.0 | - |

## Race DAC time split

The race window is 10.0129 s; runs cover 4.1328 s (`dac_active_fraction` 0.4127).
DAC-enabled runs cover `enabled_seconds` = 3.7937 s; DAC-disabled idle runs cover
`disabled_seconds` = 0.3391 s.  The table's race fractions are of the 4.1328 s run time.

## What the numbers show

- The race's run time is dominated by id 0 (1.0288 s, fraction 0.2489), id 10 (0.8579 s,
  0.2076), id 9 (0.631 s, 0.1527), id 8 (0.5162 s, 0.1249), id 3 (0.4153 s, 0.1005), id 6 (0.3445 s, 0.0834);
  the DAC-disabled idle runs total `disabled_seconds` = 0.3391 s.
- No distinct sound is a continuous loop: `looped_runs` is 0 in both windows
  and `loop_seconds` is empty.  The only run longer than 1 s is id 0 (7291 samples,
  run seconds 1.0288, stored seconds 1.029); no p <= 0.5*N reaches 0.9 equality.
  The most repeated sound is id 10 (1051 samples, 20 occurrences: 14 menu, 6
  race), i.e. repetition across separate runs, not a loop inside one run.
- The menu shares ids 9, 10, 13 and 14 with the race and adds menu-only sounds
  ids 1, 2, 4, 5, 7, 11, 12 and 16.

## What is not determined

- What the sounds are (engine, music, effects): the bytes and WAVs are measured,
  but not identified or listened to.
- The nominal DAC clock: the rates are mean write rates (615.457 to 7552.2531 Hz across
  the window minima/maxima), including idle runs; the hardware clock and timer
  are not measured directly.
- Whether the loop test would find a period with a different p bound or threshold;
  only p <= 0.5*N and 0.9 were tested.
- The audible quality of the 16-bit WAVs; the storage estimate resamples to 32 kHz,
  but the WAV files are at their measured rates.
- Whether the DAC-disabled idle runs (ids 12-16 and one run in id 11) are audible.
- The correspondence between sounds and game events, the SVP/68k frame schedule,
  and playback cost on the RP2350.
