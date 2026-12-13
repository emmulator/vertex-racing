# vertex-racing: optimization review and implementation guide (2026-11-27)

For a model that will implement these items. Nothing here is implemented. Read "Ground rules" first.
The review covers two things: why the picture jiggles (part A) and where speed can still be found (part B),
then what that means for the 150 MHz build (part C).

State reviewed: commit 81d67e9 (task 105 builds on the console; task 106, FM on core 1, was in progress).
Experiment scripts and raw results: `local/review/e1` (picture stability), `e2` (core 0 cost), `e3` (jiggle).
`local/` is git-ignored and ROM-derived: never commit it.

## Ground rules (from the project; they apply to every item)

- One deliverable per task, exact files, numeric success criteria, an explicit fallback. Split measuring
  from fixing. Where this guide says "target is an estimate", the first task is the measurement that sets
  the real threshold; do not gate a fix on an unmeasured number.
- Each task goes into `docs/superpowers/plans/2026-11-16-live-engine.md` with a gate in
  `scripts/check_engine_task.py` (and the map in `scripts/check_task.py`), as tasks 96-106 do.
- Never edit `third_party/`. Never commit ROM-derived material (`local/`, state files, `svp_xlat*`, `.um2`
  built with `ROM=`, `CODE*.BIN`, WAVs, logs). PicoDrive / Genesis Plus GX: ideas only, no code.
- Default builds are reproducible; a task that must not change them pins their sha256 (see gate 106).
- The emulator (Vectrex_EMU) is accurate for SRAM CPU work on core 0. It runs core 1's converter about 2.4x
  slow, has no PSRAM/XIP timing model, and does not model the tube's analog behaviour. Anything about PSRAM
  cost or about how lines land on the tube needs the console.
- Host checks that already exist and must keep passing: `make -C engine -B host` (no warnings),
  `engine/build/host/svp_replay local/engine/svpscenes` = `match 150/150`, `vr_host` `--ram`/`--polys`
  comparisons, `vec_check` output comparisons.

## Summary

| # | item | what it fixes | evidence | size | confidence |
|---|---|---|---|---|---|
| A1 | stable draw order, direction and re-zero | static lines jump when anything else changes | console observation + e3 J3 | medium | high that it is the main cause; gain needs the console |
| A2 | steadier automatic cut | small polygons (trees) flip in and out | console observation + e1 B3 | small | medium |
| A3 | sub-pixel line ends on the true edge | cut ends wobble, short lines tilt | e3 J2 | medium | high (measured) |
| A4 | drop whisker fragments | clutter inside the car; beam time | e1 B1 | small | medium |
| A5 | steady the game's one-pixel corner dither | slow lines swing | e3 J1, J4 | small-medium | medium; needs a guard |
| A6 | trees look like loose sticks on the tube | picture quality | photo, 2026-11-27 | investigation | unknown |
| B0 | three pending hardware measurements | sizes B1-B4 | docs marked "pending" | user runs builds | - |
| B1 | skip the 68000's framebuffer clear | core 0 | e2 Q1, exactness proven on host | small | high for exactness; gain needs B0 |
| B2 | SVP block chaining | core 0 | svp-cost.md, e2 Q4 | medium | medium |
| B3 | skip 68000 wait-loop slices | core 0 | e2 Q5 | small | low-medium |
| B4 | Z80 and FM cost (sound build) | both cores | console logs | large | medium |
| - | 30 pictures/s, in-between pictures, 45 Hz refresh | - | see "Not recommended" | - | - |

Recommended order: A1, A2, B1 (independent, all small or medium), then A3+A4 together, then B2, then A5.
B0 can happen any time the user is at the console.

---

## Part A: the jiggle

### What was observed

Console, `vrac300.um2` (task 105), 2026-11-27, user's report:
- Car standing still at the start: the scene is stable, with occasional jitters that stop after a few seconds.
- Still standing, other cars pass: parts of the scene jump, including both rows of trees along their whole
  visible length, although the camera has not moved.
- Photo while standing still (cut 5): the trees appear as loose, disconnected sticks, not closed triangles.

Reading: the tube repeats an identical list faithfully. A line whose coordinates did not change still moves
when other content changes. So the first cause is not the game's coordinates but how the list is ordered
and drawn.

### What was measured (recorded race `local/engine/t89/race.vrp`, 150 consecutive scenes, console options
`--dist 45 --thin 10 --road-bright 1`)

- e1 B4: the cut itself barely changes a picture. Lit length present at cut 0 but absent at cut 16: 2.3%
  mean; at cut 32: 5.1%.
- e1 B3: polygons within +-25% of the cut: 12 per scene at cut 4, 27 at cut 16. Matched polygons that are
  kept in one picture and dropped in the next: 6.1 per pair at cut 4, 10.5 at cut 16.
- e1 B1: 24-29% of segments are shorter than 3 px (3-4% of lit length); 42-50% are shorter than 6 px.
- e3 J1: of slow-moving corners tracked for 6+ scenes, about 25% dither back and forth by one pixel.
- e3 J2: 62.7% of segments have at least one "cut end" (where the edge goes behind another polygon). Cut ends
  are rounded to whole pixels: mean 0.23 px off the true edge line, max 1.48. They move 2.5x as much between
  pictures as the edge's own corners. Segment angle error against the true edge: mean 8.2 degrees for
  segments under 3 px, 2.3 for 3-6 px, 0.9 for 6-12 px.
- e3 J3: of segments that are the same in consecutive pictures (both ends within 2 px), 28.4% are drawn in
  the opposite direction next time, 31.3% have a chain start that moved more than 2 px, and only 49.0% follow
  the same previous segment.

Converter facts (`engine/vector/vec.c`, line numbers at 81d67e9): `emit_run` (1123-1148) rounds each run end
with `round_pixel`; `build_one_chain` (1354-1408) starts from the first unused edge in edge-array order and
extends right end then left end; `order_one` (1441) picks the remaining chain with the nearest end from the
previous chain's end, starting at (128,112), and reverses the chain if its last point is nearer;
`write_one` (1716-1769) stores points as one byte x, one byte y.

SDK facts (`third_party/uvmc2-sdk/uvm2-sdk/uvm2_draw.c`, read only): `move_abs_internal` (2729) re-zeros the
beam (`uvm2_draw_reset`) only when the jump is at least `uvm2_zero_jump` units (default `UVM2_ZERO_JUMP` 24)
or after `uvm2_zero_every` ramps (default 0 = off). Between re-zeros, position error accumulates. Both are
`volatile int32_t` globals a game may set; `UVM2_ZERO_JUMP`/`UVM2_ZERO_EVERY` are compile-time defaults.

Consequence: which chains get a fresh zero, where each chain starts, and which way each line is drawn all
depend on every other line in the picture. One passing car reshuffles all of it.

### A1. Stable draw order, direction and re-zero

Goal: a line that exists in two consecutive pictures is drawn the same way in both: same direction, same
chain start, same place relative to the last re-zero.

Design (three rules, all inside the converter and the draw path):
1. Canonical chain direction. After a chain is built, orient it by geometry alone: the end with the smaller
   (y, then x) is the start. Remove the "reverse if the last point is nearer" rule in `order_one`.
2. Canonical chain construction. Start chains from the unused edge with the smallest (y, x) end, not the
   first in array order; at a junction with several candidates take the one with the smallest key (for
   example smallest turn angle, ties by (y, x)). The result must depend only on the set of edges.
3. Spatial order with a re-zero per cell. Divide the screen into a fixed grid (start with 4 x 4 cells of
   64 x 56 px). Emit chains cell by cell in a fixed serpentine cell order; within a cell sort by start point
   (y, x). Mark the first chain of each non-empty cell in the block (a flag bit) and have
   `uvmc2/vracer/src/draw_block.c` call `uvm2_draw_reset()` before it. Set `uvm2_zero_jump = 0` for the
   block's chains so no other re-zero happens at data-dependent places (restore it for the HUD).
   A chain's position error then depends only on the chains of its own cell.

Step 1, measure (no product change): a Python prototype on the dumped strokes (`local/review/e3/lib.py`,
`j23.py` and the dump driver `dump.c` read and compare stroke files) that re-chains and re-orders each
scene with the three rules and reports, at cut 4 and 16: the J3 numbers again, the blank travel (sum of
jump lengths in px) and the number of chains, against today's. Today's J3 values are the baseline:
opposite direction 28.4%, same predecessor 49.0%, chain start moved 31.3% (cut 16). Rule 1 alone must give
opposite direction 0% for matched segments in chains whose end points did not change; report what it
actually gives. The prototype's numbers become the gate thresholds for step 2. Also report blank travel:
if it rises more than 25%, try a coarser grid (3 x 3) and report both.

Step 2, implement: `engine/vector/vec.c`/`vec.h` (chain build, orientation, order, the cell flag in the
VRS1 block; document the flag in `uvmc2/src/scenes_format.h`), `uvmc2/vracer/src/draw_block.c` (re-zero at
flagged chains, `uvm2_zero_jump` handling), `engine/host/vec_check.c` if it prints the block. Add a knob
`VR_STABLE_ORDER` (default 1; 0 = today's behaviour, block byte-identical to today's, checked by the gate
against the previous commit's `vec_check` output). Gate: host builds with no warnings; with the knob at 0
all `vec_check` outputs byte-identical to `HEAD~1`; with the knob at 1 the set of segments per scene is
identical to knob 0 (same multiset of unordered pixel pairs: only order and direction change), the J3
metrics meet step 1's measured values, converter time (`vec_check` `us_per_scene`, cutoff 16, best of 5) at
most 1.10x; Vectrex_EMU run of `vrac300.um2` with no crash and the list cost (`VRCORE pace lst`, build with
`VR_PACE_LOG=1`) at most step 1's travel ratio + 5%.

Cost to watch: each `uvm2_draw_reset()` takes beam time and the automatic cut will rise a little to pay
for it. 16 re-zeros per picture is small against 190-240 segments; measure it in the emulator's `lst`.

Console check (the user): standing still while cars pass, do the trees and track lines hold still?
Fallback if they still jump: add a re-zero before every chain (`VR_ZERO_ALL=1`) as a diagnostic build. If
that is steady, the remaining error is inside cells and the grid should be finer; if it is not, the cause
is elsewhere (A2, A3) and A1 stays as it is.

### A2. A steadier automatic cut

`uvmc2/vracer/src/autocut.c` lowers the cut by `max(1, cut/8)` after every picture under 19,000 bus cycles
and raises it after every picture over 21,000. In a still scene it keeps stepping until it reaches the
band, and each step adds or removes the polygons near the threshold (12-27 per scene), which are mostly
the small ones: distant trees. That matches "jitters that stop after a few seconds", and a passing car
changes the list cost, so the cut moves again and the trees flip.

Change (only `autocut.c`/`autocut.h`, `tools/engine/autocut_test.c`, the auto-cut paragraph of
`docs/engine-console.md`):
- Raise as today (overruns must be answered at once).
- Lower only after 8 consecutive pictures below `VR_AUTOCUT_LO` (about half a second at 15 pictures/s),
  then by the same step, and reset the count after any change.
- Keep the cut on a short ladder {0, 2, 4, 6, 8, 12, 16, 24, 32, 48, 64}: a change moves one rung, so
  small cost changes do not move it at all.
The functions keep their signatures; the state (the counter) moves into a small struct passed by pointer,
or a static inside autocut.c with a reset function called where `g_auto_cut = VR_AUTOCUT_START` is set.
Test scenarios for `autocut_test.c`: (a) 100 pictures alternating cost 18,500 and 21,500: the cut changes
at most 13 times (today's rule changes it every picture); (b) 40 pictures at cost 15,000 from cut 64:
reaches 0 within 100 pictures (it must still come down; report how many it takes); (c) cost 30,000 from
cut 4: reaches at least 16 within 4 pictures (as fast as today; compare with the reference copy).
These thresholds are reachable by construction of the rule; recompute (b) by hand before fixing the gate.

Console check: standing still at the start, do the first seconds settle with fewer jitters; while driving,
does `VRCORE cut ... min= max=` span fewer values per second than in the 2026-11-27 log (it showed spans
like min 7 max 36 within one second)?

### A3. Sub-pixel line ends on the true edge

Today a cut end is rounded to a whole pixel on its own, so a partly hidden edge is drawn between two
rounded points and no longer lies on the edge: fragments of one edge are not collinear, short fragments
tilt, and the end creeps as rounding flips.

Change: keep run ends at quarter-pixel precision ON the true edge line. In `emit_run` compute both ends
from the edge's own endpoints and the run's first/last sample parameter (t along the clipped edge), round
to 1/4 px, and snap an end to the polygon corner when the run reaches the edge's end (corners are whole
pixels and must stay exact so chains still join). Points in the block become 16-bit (x, y in quarter
pixels). The draw path already takes sixteenths (`uvm2_draw_move_abs_q4`, `uvm2_draw_delta_q4`,
`VS_Q4` in `draw_block.c`), so only the block reader's scaling changes.

Things this touches, so plan them: the VRS1 point format (`uvmc2/src/scenes_format.h`, `write_one`,
`draw_block.c`, `vec_check.c`, `tools/engine/stroke_classes.py` and any tool that reads blocks; bump the
block version); block size: 1,344 chain points x 4 B = 5,376 B plus headers no longer fits the 4 KB at
`VR_BLOCK_OFF` 0x4C0000 (`uvmc2/vracer/src/main.c`; 0x4C1000 is the first polygon slot), so move the block
to a free 8 KB range and update the memory table in `docs/engine-console.md`; chain joining and the
duplicate-edge test compare end points, so they must compare quarter-pixel values; "same pixel" runs are
dropped today, see A4 for what replaces that rule.

Gate (host): re-run `local/review/e3/j23.py` J2: cut-end perpendicular distance mean at most 0.05 px
(today 0.233; quarter-pixel rounding on the line gives at most 0.125 along the line and near 0 across it),
angle error for segments under 3 px mean at most 2 degrees (today 8.2), share of segments with both ends
at corners unchanged within 1%. Stroke count within 5% of today's at cuts 4 and 16. Converter time at most
1.05x. Emulator: no crash, picture `shot` shows the same scene.

### A4. Whisker fragments

A quarter of all segments are under 3 px and carry 3-4% of the lit length; in the pictures they are
mostly the short dashes inside the car where facets meet. Each one still costs a jump or a ramp with its
fixed overhead, so they cost far more beam time than their length.

Change (in `vec.c`, with a knob `VR_MIN_RUN_Q2`, default to be chosen by the measurement): drop a run when
BOTH its ends are cut ends (neither is a polygon corner) and its length is below the knob. Runs that reach
a corner are kept whatever their length, so outlines do not open up.

Step 1, measure: with the dump driver, for thresholds 2, 3 and 4 px report segments removed, lit length
removed, and render before/after sheets (`local/review/e1/partC.py`) for scenes 20-22 and 40-45 so a
person can check no outline lost a piece. Choose the largest threshold where lit length removed is at
most 3% and no closed outline opens in the sheets.
Step 2, implement with that default; gate: segments at cut 16 down by at least the measured share minus 2
points, lit length down by at most 3%, emulator `lst` not higher.

Do A3 and A4 in that order or together: A3 changes what "length" and "same point" mean.

### A5. The game's one-pixel corner dither

The SVP gives corners as whole pixels, and about a quarter of slow-moving corners flip back and forth by
one pixel. A plain rule ("a corner within 1 px of a previous output corner takes that position") removed
the dither almost completely (528 dithering tracks to 1) but is not safe as written: of 17,477 polygons
with clipped area >= 16 px^2, 79 collapsed to zero area, 31 flipped facing and 1,449 changed area by more
than 30% (e3 J4). It also only raised the exactly-unchanged segment length from 20.6% to 24.6%, so it is
worth less than A1-A3 and comes after them.

Change, if still wanted after the console check of A1-A3: a pass on core 1 before `vec_convert_begin`
(new file `engine/vector/vec_steady.c`, pure C, host-testable) that keeps a hash of the previous picture's
output corners (about 430 per scene) and applies the snap per polygon, undoing it for that polygon when the
snapped polygon's signed area changes sign, drops below 1 px^2, or changes by more than 30%. Shared corners
snap identically because the rule is keyed by position, so meshes stay closed. Gate from
`local/review/e3/j1.py`/`j4.py`: dithering tracks of length >= 6 at most 5% of today's 528; zero collapsed
or flipped polygons; polygons with area change over 30%: 0.

### A6. Trees as loose sticks (investigation only)

On the PC the trees are closed triangles; in the photo they are disconnected strokes at odd angles. Not
explained yet. Candidates: position error accumulated along long chains between re-zeros (A1 would improve
it), very short vectors not drawn to their full length, or hold/settle timing for small jumps
(`uvm2_hold_y_min/max`). Measuring task once A1 is on the console: the user photographs a still scene; the
same state in Vectrex_EMU gives a `shot`; compare. If trees are still broken with A1, try a diagnostic
build that draws each tree-sized chain twice as slowly (SDK scale) to separate timing from drift.

---

## Part B: speed

### Where the time is (console, per emulated frame)

| | 150 MHz | 300 MHz |
|---|---|---|
| 68000 (`m68k_ms`) | 9 ms | 5-5.6 ms |
| SVP (`svp_ms`) | 9-11 ms | 4.4-5.3 ms |
| budget for 60 emulated frames/s | 16.7 ms | 16.7 ms |
| converter, core 1 (`vec_ms`, per scene) | 34-37 ms | 14-21 ms |
| sound build: Z80 on core 0 | not built | 90-200 ms per second |
| sound build: FM (core 1 after task 106) | not built | 160-260 ms per second |

The game shows a new scene every 4 frames by its own counter, so 60 emulated frames/s gives 15 pictures/s
and that is the game's ceiling (see "Not recommended").

The 68000 does not halve from 150 to 300 MHz (9 -> 5.6 ms). Fitting a/f + b gives a fixed part b of about
2 ms per frame that does not depend on the CPU clock. PSRAM transfers are clocked at the same 75 MHz in
both builds, so the fixed part is probably PSRAM traffic. This is a hypothesis from rounded log values; B0
measures it.

Host facts (e2, console configuration `--skip --svp-batch 32`, full 325-block translation):
- SVP per frame: 63,487 ops in translated blocks, 341 interpreted, 131,100 skipped by fast-forward. There
  is nothing left to translate; the cost is in running blocks (about 4,500 block entries per frame).
- 68000 per frame: 4,905 instructions; memory callbacks ROM read 6,959, work RAM 1,942 r / 595 w, SVP DRAM
  2 r / 3,119 w. Hot regions by instructions: top 1 = 10.6%, top 3 = 25.4%, top 10 = 52.5%: fairly flat, no
  single loop to replace except the one in B1.
- `m68k_execute` is called 262 times per frame; 40% of the calls are wait-loop slices of 32-34 cycles.

### B0. Three hardware measurements that are still "pending" in the docs

No code needed; the builds exist. The user runs each once (race from the state file, about 20 s) and sends
the USB log:
1. `make -C uvmc2/vracer all ROM=... XIP_PROFILE=1` at 300 and 150: the `VRCORE bench` line
   (`hit_ns miss_ns unc_rd_ns unc_wr_ns sram_rd_ns`) and `VRCORE time` lines
   (`docs/research/frame-time.md`, hardware table empty). `unc_wr_ns` sizes B1.
2. `SVP_PROFILE=1`: `VRCORE svp` / `svpn` lines (`docs/research/svp-cost.md`, hardware table empty). The
   `disp`, `pm` and `dram` shares size B2.
3. `VR_C0PROF=1` on the 150 MHz build: the `VRCORE c0` line (frame, wait, m68k, svp, mdrest), to confirm
   how far core 0 is over 16.7 ms.
Each needs its own CODE file on the card (`VR_CODE_ALT`; see the Makefile comments). Record the results in
the three docs' hardware tables.

### B1. Skip the 68000's framebuffer clear (skip builds)

Evidence (e2 Q1): 98.4% of the 68000's 1.87 M DRAM writes in the race come from one routine at 68000 PC
0x218D0-0x21FE0: 438 unrolled `movem.l D0-D7/A1-A6,-(A0)` that clear 12,288 DRAM words (the SVP's
framebuffer, DRAM words 0x0000-0x2FFF or 0x3000-0x5FFF, alternating) once per scene. It is 2.3% of
instructions but 18.7% of executed 68000 cycles, and on the console every write goes to uncached PSRAM:
about 3,100 writes per frame. With `--skip` (the console's mode: rasterizer and blitter overlays skipped)
the SVP never reads or writes those words (`--dram-profile`: 0 reads, 0 writes in pages 0-47), and the
68000 reads only 900 words there in the whole race (six list heads x 150).

Proven on the host (private prototype, `local/review/e2/md_e2.diff`, `E2_FASTCLEAR`): doing the clear in
bulk, or dropping its writes entirely, while still charging its cycles and advancing A0 and PC, leaves
`--ram` and `--polys` byte-identical at `--svp-batch` 1 and 32. Dropping the cycles as well changes the
68000's timing (150 of 600 RAM dumps differ) and is NOT proposed.

Change: `engine/genesis/md.c`, in the instruction hook next to the existing fast-forward code, active only
when the skip is on (`md_set_svp_skip` with raster and blit skipped) and behind a runtime flag like the
fast-forward one: when PC is inside the movem run (0x21908 <= PC < 0x21FE0, PC & 3 == 0), compute how many
of the remaining movems fit in the slice's remaining cycles (120 cycles each), leave the last one to
execute normally, advance A0 by -56 x n and PC by 4 x n, charge 120 x n cycles, and write nothing. The
routine's address and length are facts about the user's ROM: guard the fast path by checking the ROM words
at the first use (the opcode pattern of the run), so another ROM revision falls back to normal execution.
Whether to write the data in bulk or drop it: drop it (the prototype's mode 2), but keep the six list-head
words correct. First add a host check that fails if the 68000 ever READS a word the fast path dropped
(a debug-only shadow bitmap in `vr_host`), and run the race with it; if any read fires, write the data in
bulk instead (mode 1), which still avoids the instruction work but not the PSRAM writes.

Gate: host `--ram` and `--polys` byte-identical with the fast path on and off, at `--pad-delay` 0 and 4,
`--svp-batch` 1 and 32, automatic and manual start states; `svp_replay` 150/150; default `.um2` images
build; in Vectrex_EMU the race runs and `--polys`-equivalent console output is unchanged (use the existing
console/host scene comparison). No timing threshold on the host: the host gain is inside the noise (2-3%).
The gain is on the console: expected up to about 3,100 x `unc_wr_ns` per frame plus about 110 instructions.
If the 2 ms fixed part of `m68k_ms` is these writes, `m68k_ms` falls by about 2 at both clock speeds
(estimate, not measured; B0.1 settles it before or after).
Console check: `m68k_ms` before and after in the `VRCORE mhz` line, both builds.

### B2. SVP block chaining

Evidence: `docs/research/svp-cost.md` (Vectrex_EMU, CPU-accurate for this SRAM code; older block table):
of the SVP's time, entering/leaving blocks, the lookup and the budget test (`disp`) took 24%, the PM
helpers 14%, DRAM words 8%, the translated block bodies only 28%. e2 Q4: a frame is about 4,500 blocks of
about 14 ops; the console spends 4.4-5.3 ms on them at 300 MHz, about 1 us per block.

Change (in the generator `tools/svp/svp2c.py` and the dispatcher in `engine/svp/svp_dsp.c`; the generated
C stays under `engine/build/xlat/`, never committed):
- Each block function returns the next block's function pointer when its successor is known at generation
  time (fall-through, direct jump, both arms of a conditional), so the dispatcher loop is
  `while (budget >= blk->ops) blk = blk->fn(...)` with no lookup. Only computed jumps and returns
  (`docs/research/svp-flow.md` lists the sites and their observed targets) go through `xlat_lookup`.
- Give each such indirect site a one-entry cache (last target PC -> block).
- Check the op budget once per chained block from a per-block constant, not through the general test.
- Inline the PM read/write fast case (DRAM or ROM word, no mode change) into the block; keep the helper
  call for the rest.
Step 1, measure: rebuild with `SVP_PROFILE=1` on the current table in Vectrex_EMU and record `disp`, `pm`,
`xb` for the 300 MHz build; that is the baseline and tells how much of the 24% + 14% still exists.
Step 2, implement; gate: `svp_replay_x` 150/150 (also `--skip` and `--skip --chain`), `vr_host_xbench`
`--ram`/`--polys` byte-identical to `vr_host`, host race time (`vr_host_xbench`, median of 5, 600 frames,
`--skip`) at most 0.90x the previous commit's (target is an estimate: fix it from step 1's shares, as
half of `disp` + a third of `pm`), emulator `svp_ms` not higher, SRAM still links (the sound build has no
free SRAM: check `__bss_end__` and the cold-code size).

### B3. Skip whole wait-loop slices of the 68000

Evidence (e2 Q5): 40% of the 262 `m68k_execute` calls per frame are slices where the 68000 sits in its
wait loop for the whole line (the RAM loop at 0xFF000C-0xFF0010, 8.3% of all instructions; the fast-forward
still executes at least one iteration per slice). On the host a call costs 32 ns, so the host cannot show
the gain; on the console each call also pays the per-line timer reads and hook set-up in `run_line()`.

Step 1, measure: use B0.3's `VRCORE c0` line: `mdrest` is the per-frame cost outside the 68000 and SVP.
Add a temporary counter of time spent in wait-loop slices to the `VR_C0PROF` build (measuring only). If
wait slices cost less than 0.3 ms per frame at 150 MHz, drop this item.
Step 2: in `engine/genesis/md.c` `run_line()`, when the 68000's PC and polled byte say it is in a known
wait loop and no interrupt will be taken at this slice entry, charge the slice's cycles through the same
arithmetic the fast-forward uses and do not call `m68k_execute`. Gate: `--ram`/`--polys` byte-identical
(the fast-forward's exactness rules in `docs/research/engine-fastforward.md` apply unchanged).

### B4. Sound cost (after task 106)

With FM on core 1, core 0 still pays 90-200 ms per second for the Z80 at 300 MHz, and core 1 pays 160-260
for FM. Ideas, each needing a measurement first:
- Z80: translate the sound driver to C at build time, as `svp2c.py` does for the SVP. The driver is
  ROM-derived, so the generated code stays local, like `svp_xlat`. Measure first with the existing
  `--z80-cmd-log` replay: how many distinct Z80 PCs run in the race and what share the top blocks hold.
  The exact idle skips in `engine/snd/zsnd.c` (`zsnd_skip_idle`) must keep working.
- FM: skip operators whose envelope is fully attenuated and channels that are keyed off and silent (the
  console log's `keyons` show one channel almost unused). Measure first on the PC with `tools/ym`: the
  share of chip samples in which each channel is silent over the race's YM log. The output must stay
  byte-identical (a silent operator contributes 0), which makes the gate simple.
- FM at half the chip rate changes the sound; only consider it if 150 MHz with sound becomes a goal.

### Not recommended

- More than 15 pictures/s: the game waits on its own interrupt counter (the 68000 loop on `$D864`,
  `docs/research/engine-fastforward.md`, `engine-race-host.md`) and starts one scene per 4 frames. Running
  the machine faster would speed the game up, not smooth it.
- In-between pictures by matching polygons between scenes: there is no polygon identity in the data; the
  polygon count changes in 142 of 149 pairs; greedy matching within 12 px covers 82% of polygons but only
  47% of area (e1 A). The big polygons that matter most are the ones that fail to match.
- A lower refresh rate for more beam time (for example 45 Hz, 3 passes per picture): the SDK locks the
  drawing to the mains frequency because ripple otherwise shows as a slow wobble
  (`uvm2_draw.h`, "THE REFRESH RATE"); 45 Hz on 60 Hz mains would add a 15 Hz beat. Stay at 60.
- Per-polygon cut hysteresis: removes only 30-40% of the flips (e1 B3) and needs polygon matching. A2 gets
  most of the benefit without it.
- More 68000 handlers or tables into SRAM: the 20 hottest handlers are already there
  (`docs/research/m68k-profile.md`) and the XIP cache hit rate on the console is 94-98% per phase.
- SVP DRAM hot pages in SRAM: the working set is 22 KB for 90% (`engine-dram-working-set.md`) and SRAM has
  no room (the sound build ends at the heap). Revisit only if B0 shows `dram` is a large share.

---

## Part C: what this means for 150 MHz

Without sound, core 0 needs 18-20 ms per frame against 16.7 ms. If B1 removes about 2 ms and B2 about a
quarter of the SVP's 9-11 ms, the frame lands near 14-15 ms and the 150 MHz build could run the game at
full speed with 15 pictures/s. Both savings are estimates until B0 and the tasks' own measurements.
Core 1 at 150 MHz spends 34-37 ms per scene converting, about 550 ms per second at 15 pictures/s, which
fits, but at a cut of 25-34, so with less detail than the 300 MHz build. The build constant `VR_BEAT` is 6
at 150 MHz (10 pictures/s); once core 0 fits, try `VR_BEAT=4` and read `VRCORE pace` (`skip=`, `ovr=`).

With sound, 150 MHz is out of reach for now: the Z80 would cost 180-400 ms per second on a core that is
already over budget, and FM 320-520 on core 1 beside 550 for the converter. It would need both B4 changes
to deliver large gains. The 300 MHz build stays the main one; treat 150 MHz without sound as a stretch
goal after B1 and B2.

## What is not determined

- How much each jiggle source contributes on the tube. The PC measures how often order and direction
  change, not how far a line lands from itself when they do. A1's console check answers it.
- The PSRAM cost per access on the console and the hardware SVP profile (B0).
- Whether the 2 ms fixed part of `m68k_ms` is the framebuffer clear's writes.
- Why the trees look broken on the tube (A6).
- All numbers come from one recorded race of 150 scenes (plus a second, older recording as a cross-check
  in e1); a different track or view may shift them.
