# Where a display pass's time goes on the console (task 73)

`make -C uvmc2/vracer all ROM=... XIP_PROFILE=1` adds a `VRCORE time` line per
one-second stats window and one `VRCORE bench` line at start; task 73's default
build had neither and was byte-identical to task 72's.  Times are
`uvm2_now_us()` (TIMER0); a "race pass" is a `loop()` that emulated race frames.

## Fields (microseconds per race pass, frames per pass x10)
| field | covers |
|---|---|
| `pass` | start of one `loop()` to the start of the next |
| `emu` | wall time around every `md_run_frame()` (race loop, `autostart_frame()`) |
| `m68k` | `g_md.m68k_us` delta: `md.c`'s `run_line()` around `m68k_execute()` |
| `svp` | `g_md.svp_us` delta: `run_line()` around `svp_dsp_run()` |
| `frest` | `emu - m68k - svp`: `run_line()` overhead, line/IRQ setup, clock reads |
| `vec` | `convert_new_scene()`: packet copy, cache invalidate, `vec_convert()` |
| `chk` | `rom_check_step()` + `code_check_step()` |
| `draw` | `draw()` + `vpy_flush()` |
| `out` | task 74: publish to the next frame open, less emulation: the loop's own gap, ~0 |
| `rest` | `pass - emu - vec - chk - draw - out`: `loop()` overhead, including `stats_log()` |
| `fpl` | emulated frames per pass, x10 |

`pass = emu + vec + chk + draw + out + rest` by construction; `frest` is inside
`emu`, so `m68k + svp <= emu`.

Task 74 moved the frame boundary into `loop()`: it opens the frame, draws and
publishes, then emulates while core 1 redraws the list, so `out` is ~0 and the
old `v_WaitRecal()` wait is filled by emulation instead.  The emulator table
below is task 73's, before that change.

## Emulator (Vectrex_EMU, race-start state, `run 3000`)
| MHz | `VRCORE time` |
|---:|---|
| 150 | `VRCORE time pass=109999 emu=44609 m68k=19298 svp=24962 frest=349 vec=43233 chk=520 draw=4895 out=16727 rest=15 fpl=20` |
| 300 | `VRCORE time pass=100000 emu=44894 m68k=19368 svp=25179 frest=347 vec=43234 chk=260 draw=2455 out=9147 rest=10 fpl=40` |

Bench (uncached walks: SVP DRAM, PSRAM uncached alias 0x15400000 = PSRAM
offset 0x400000, first 2,048 words; the race rewrites DRAM every frame):
| MHz | `VRCORE bench` |
|---:|---|
| 150 | `VRCORE bench hit_ns=33 miss_ns=33 unc_rd_ns=33 unc_wr_ns=33 sram_rd_ns=33 src=0` |
| 300 | `VRCORE bench hit_ns=16 miss_ns=16 unc_rd_ns=16 unc_wr_ns=16 sram_rd_ns=16 src=0` |

Vectrex_EMU has no XIP or PSRAM timing model: every walk costs the same per
access (33 ns at 150 MHz, 16 at 300) and `src=0` marks loop-count means.

## Hardware run (pending)
| MHz | pass | emu | m68k | svp | frest | vec | chk | draw | out | rest | fpl |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 150 | | | | | | | | | | | |
| 300 | | | | | | | | | | | |

## SVP uncached DRAM traffic
Task 64's host profile: 2,791 DRAM reads + 4,408 writes per race frame.  With
the hardware bench, `ms/frame = (2791 * unc_rd_ns + 4408 * unc_wr_ns) / 1e6`.
`sram_rd_ns` is the same walk on SRAM, for comparison if DRAM moves to SRAM
(the bench has no SRAM write).

## Task 77: the two-core pipeline
With `VR_DUAL=1` (the Makefile default) core 0 only emulates: `vec` and `draw`
are no longer its passes, and the `VRCORE mhz` line's `vec_ms` and `build_ms`
are core 1's numbers.  `vec_ms` is now the mean per **converted scene** (core
1's `vec_convert()` time) and `build_ms` the mean per **drawn pass** (core 1's
`uvm2_frame_begin()` to `uvm2_frame_end()`); `scenes_s` counts core 1's
conversions.  `VR_DUAL=0` keeps the old per-frame `vec_ms` and per-pass
`build_ms`.  The handshake and slots are in `docs/research/dual-core.md`.

## What is not determined
- The console's real `VRCORE time` and `VRCORE bench` lines: the table is
  empty until the hardware run.
- Whether the emulator's refresh wait (`out`) matches the console's.
- The per-frame split of `vec` between packet copy, invalidate and
  `vec_convert()`.
