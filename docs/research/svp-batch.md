# Running the SVP in scanline batches (task 76)

The user chose speed over exactness (2026-11-24).  PicoDrive runs the SVP once
every 16 lines on ARM.  `md_t.svp_batch` is the scanlines between
`svp_dsp_run` calls: `run_line()` adds `SVP_OPS_PER_LINE` (744) to
`svp_pending` on every unpaused line, counts lines, and runs the interpreter
when the count reaches `svp_batch` and on the frame's last line, so no budget
crosses a frame.  1 is the exact per-line schedule and the default for every
host tool; `vr_host --svp-batch N` overrides it.  The console build defaults
to 32 from `VR_SVP_BATCH` in the Makefile.  Without `--svp-batch`, and with
`--svp-batch 1`, RAM and VRP2 are byte-identical to 71d245c.

## Scratch result (job tmp `batch/`, before this change)
Race-start state, `--skip`, 600 frames: N = 16 and 32 gave 150/150 scenes
identical and equal speed/time/position on every frame (RAM equal on 98.0%
and 98.5% of frames); N = 262 gave 149/150 scenes identical and the HUD still
equal on every frame.

## Gate host result (this commit)
`vr_host --load-state S --skip --ram R --polys2 P --svp-batch N`:

| N | scenes | identical | HUD equal | RAM equal |
|---|---|---|---|---|
| 16 | 150 | 149/150 | 600/600 | 594/600 (99.0%) |
| 32 | 150 | 149/150 | 600/600 | 591/600 (98.5%) |
| 262 | 150 | 149/150 | 600/600 | 255/600 (42.5%) |

Only the last scene (149, frame 599) differs; scene count and HUD stay equal.

## Console default (`VR_SVP_BATCH=32`)
Vectrex_EMU `run 3000`, race-start state, median over race 50-700 (task 74:
17.3 / 36.0 emu_fps):

| MHz | emu_fps | svp_ms |
|---|---|---|
| 150 | 18.3 | 12 |
| 300 | 38.5 | 6 |

## What is not determined
- The hardware run; only Vectrex_EMU was measured (exactness only on the 150 race scenes).
