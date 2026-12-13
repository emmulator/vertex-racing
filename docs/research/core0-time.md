# Where core 0's time goes in the 300 MHz race (task 101)

Measurement only: no engine or console source changed.  The console sample is
`VRCORE mhz=300 emu_fps=56.4 scenes_s=14.1 m68k_ms=5 svp_ms=5 xlat=1 ffpct=74
vec_ms=21 fpl=3.7 out_ms=0 build_ms=2 cut=2 auto=1` and
`VRCORE pace n=16 iv=66 ivsd=0 ivmax=66 lat=101 latmax=103 step=40 skip=0 ovr=0
lst=17400 lstmax=18776` (given in the task).  The PC profile is gprof over the
same 600-frame race; the console ms/s are derived from the line's rounded
fields, not measured on hardware.

## VRCORE fields and units

| field | measures | unit |
|---|---|---|
| `mhz` | core clock (`UVM2_SYS_MHZ`) | MHz |
| `emu_fps` | emulated race frames per wall second | frames/s |
| `scenes_s` | scenes converted per wall second | scenes/s |
| `m68k_ms` | mean 68000 emulation time per emulated frame | ms/frame |
| `svp_ms` | mean SVP time per emulated frame | ms/frame |
| `xlat` | translated SVP active | 0/1 |
| `ffpct` | SVP ops skipped by fast-forward, of interpreted+skipped | % |
| `vec_ms` | core 1's mean converter time per converted scene (VR_DUAL=1) | ms/scene |
| `fpl` | emulated frames per `loop()` pass | frames/pass |
| `out_ms` | mean time between passes | ms/pass |
| `build_ms` | core 1's mean per drawn pass (VR_DUAL=1) | ms/pass |
| `cut` | current area cutoff | px^2 |
| `auto` | cutoff is in auto mode | 0/1 |
| pace `n` | shown pictures counted in the window | pictures |
| pace `iv`, `ivsd`, `ivmax` | interval between shown pictures: mean, stddev, max | ms |
| pace `lat`, `latmax` | conversion-done to screen: mean, max | ms |
| pace `step` | emulated frames per shown picture x10 | frames x10 |
| pace `skip` | scenes dropped because core 1 was busy | scenes |
| pace `ovr` | UVM2 frame overruns | frames |
| pace `lst`, `lstmax` | bus cycles per picture list: mean, max | bus cycles |

The code also prints `o60` (lists over 60 Hz) and `lstn` (lists counted).
`vec_ms` is not core 0: with `VR_DUAL=1` the converter runs on core 1; the
VRCORE line reports its cost next to core 0's emulation.

## Console ms per second of the 1000 ms second

| component | arithmetic | ms/s |
|---|---|---:|
| 68000 | `m68k_ms` x `emu_fps` = 5 x 56.4 | 282.0 |
| SVP | `svp_ms` x `emu_fps` = 5 x 56.4 | 282.0 |
| converter | `vec_ms` x `scenes_s` = 21 x 14.1 | 296.1 |
| other | 1000 - 282.0 - 282.0 - 296.1 | 139.9 |
| total | | 1000.0 |

The integer ms and one-decimal fps/sps make each product approximate.
`other` is the remainder of the second, not a measured function: core 0's
`run_line()` overhead, input, stats, logging, waits and idle, plus rounding.
Because the converter is core 1, the four values are the line's per-second
costs, not a strict core-0-only split.

## PC profile method

- `gcc -std=c11 -O2 -pg -no-pie`, `-DSVP_XLAT -DM68K_INSTRUCTION_HOOK=M68K_OPT_ON`,
  no `MD_PROFILE`/`MD_Z80` (the console build's defines; the default host
  `vr_host` adds `MD_PROFILE`, which inflates `md.c` callbacks).
- Race: `vr_host ROM --save-state S`, then 20 runs of
  `vr_host ROM --load-state S --pad-delay 4`; 600 frames, `scenes_in_race` 150.
  `gprof -s` merges the runs: 11.17 s of PC samples.  `_init` (PLT/mcount
  stubs) is 12.53% and is excluded; mcount time in libc is not sampled, so
  shares are of attributed self time.
- Converter: a local `vec_check` copy with the cutoff array set to `{2}`, 20
  runs over the 150 recorded scenes; 2.84 s of samples.
- Scale: `pct / 100 x component console ms/s`; assumes the same function mix
  on the M33.  The PC and M33 differ in inlining, cache, FPU and ARM xlat.

## Top functions (share of component, scaled to console ms/s)

### 68000 (Musashi + md.c), 282.0 ms/s

| function | % of m68k | ms/s |
|---|---:|---:|
| `m68k_execute` | 23.9 | 67.3 |
| `read16` | 12.8 | 36.2 |
| `m68k_write_memory_16` | 7.3 | 20.7 |
| `md_svp_write` | 6.4 | 18.1 |
| `md_instr_hook` | 5.5 | 15.5 |
| `write16` | 4.6 | 12.9 |
| `m68k_op_add_16_er_d` | 3.7 | 10.3 |

### SVP (`engine/svp`, interpreter + translation), 282.0 ms/s

| function | % of SVP | ms/s |
|---|---:|---:|
| `svp_dsp_run` | 63.0 | 177.8 |
| `xlat_lookup` | 9.5 | 26.7 |
| `set_dst` | 3.9 | 11.1 |
| `get_src` | 3.7 | 10.4 |
| `alu_op` | 3.3 | 9.4 |
| `refresh_decode` | 2.7 | 7.5 |
| `pm_write` | 2.3 | 6.5 |

### Converter (`engine/vector`), 296.1 ms/s

| function | % of converter | ms/s |
|---|---:|---:|
| `walk_segment` | 51.8 | 153.3 |
| `conv_step_one` | 32.0 | 94.9 |
| `fill_span` | 3.5 | 10.4 |
| `find_next_edge` | 3.2 | 9.4 |
| `clip_segment` | 1.8 | 5.2 |
| `shared_insert` | 1.8 | 5.2 |
| `edge_covered` | 1.4 | 4.2 |

The biggest single cost is `svp_dsp_run` at 177.8 ms/s (63.0% of SVP);
`walk_segment` (153.3), `conv_step_one` (94.9) and `m68k_execute` (67.3)
follow.  The converter profile is a fixed cutoff 2 proxy; the console's auto
cutoff varies 0..64, so the mix at other cuts is not measured.

## Candidate levers (estimates, no implementation)

- **SVP block-dispatch fast path** (svp; `svp_dsp_run`): 17.8 ms/s.
  `svp_dsp_run` is 63.0% of SVP self time; hoisting the per-block xlat/slow/skip tests and keeping the block pointer in the loop cuts 10% of its self time (assumed).
- **SVP block lookup table** (svp; `xlat_lookup`): 13.4 ms/s.
  `xlat_lookup` is 9.5% of SVP; replacing its nested header/pc switch with a page-indexed table halves its self time (assumed).
- **Converter per-sample early-out** (vec; `walk_segment`): 15.3 ms/s.
  `walk_segment` is 51.8% of converter self time; a row-mask/run-level early-out in the 1/4-px sample walk cuts 10% of its self time (assumed).
- **m68k bus-decode fast path** (m68k; `read16`, `write16`, `md_svp_write`, `m68k_write_memory_16`): 17.6 ms/s.
  These four are 31.8% of m68k self time; inlining the SVP DRAM window decode and adding a work-RAM/ROM fast path cuts 20% of their self time (assumed).
- **m68k instruction-hook page bitmap** (m68k; `md_instr_hook`): 7.8 ms/s.
  `md_instr_hook` is 5.5% of m68k; a 256-byte page bitmap rejects most PCs before the two fast-forward range compares, halving its self time (assumed).
- **Converter phase-dispatch inline** (vec; `conv_step_one`): 9.5 ms/s.
  `conv_step_one` is 32.0% of converter self time; inlining the phase dispatch cuts 10% of its self time (assumed).

## What is not determined

- The M33's actual function mix: the scaled numbers assume the PC shares hold on the M33; inlining, cache, FPU and the ARM xlat can change them.
- The exact console ms/s: the line's integer ms and one-decimal fps/sps are rounded, so the products are approximate.
- What `other` contains: it is derived, not timed, and includes core 0's run_line/input/stats/waits/idle plus rounding; the converter is core 1.
- The converter's mix at cutoffs other than 2, including the console's varying auto cutoff.
- The console's `VR_SKIP=1` overlay skip is not in the host run; the host's `--skip` changes the data path, so the skipped xlat blocks may change the SVP mix.
- The unattributed `_init` (12.53% PLT/mcount) and libc mcount time; the shares are of attributed self time only.
- The lever savings: they are assumptions from shares, not measured after a change.
