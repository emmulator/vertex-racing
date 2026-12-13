# The two-core pipeline: conversion and drawing on core 1 (task 77)
With `VR_DUAL=1` (the Makefile default) core 0 runs only the 68000, the SVP and
the race state machine; core 1 converts the newest polygon scene and draws every
display list.  `VR_DUAL=0` builds the single-core path unchanged, for bisecting.
## Handshake (SRAM mailbox, `main.c`)
Core 0 writes the view fields (HUD speed/position/time/gear, cut-off index, TIME
UP, save/error message and the error string pointer) and, when a scene completes,
the scene fields.  It then issues `dmb` and increments `seq`.  Core 1 reads
`seq`, issues `dmb` and copies the fields, so it never reads a half-written
mailbox.  A scene is `scene_gen` (incremented by core 0), `slot` (0 or 1) and
`n` (polygons).  Core 1 stamps the slot's generation in `slot_gen` while it
converts, clears it and writes `scene_ack = scene_gen`.  Core 0 publishes the
next scene only when a slot is free; at most one converted scene is ahead, and
a scene that arrives while both slots are busy waits instead of being skipped.
`reset_gen` is bumped by a race restart so core 1 drops the block it still
shows.
## The two PSRAM slots
| slot | address (uncached alias) | size |
|---|---|---|
| 0 | `VR_POLYS_OFF` = 0x4C1000 | 0x2000 (384 x 18 B rounded up) |
| 1 | `VR_POLYS2_OFF` = 0x4C4000 | 0x2000 |
Core 0 copies the scene into a slot through the uncached alias
(`md_last_scene`).  Core 1 invalidates that range in the XIP cache and reads it
through the cached alias (`0x11000000 + offset`) into `vec_convert_step()`.  The
converted block stays at `VR_BLOCK_OFF` (0x4C0000), written and read through the
uncached alias; the scene waiting for its beat holds it while the next scene's
polygons wait in a slot.
## What core 1 owns
`g_work`, `g_block`, `g_block_len`, `g_have_block`, the converter's state, the
SDK frame (`uvm2_frame_begin/end`) and the `draw_view()` call.  Core 1 never
touches `g_md`.  `main.c` registers `uvm2_worker = vr_worker` after `setup()`
and publishes one first list from core 0, because the SDK only calls the worker
after `uvm2_frame_request` changes.  The build defines `UVM2_CORE0_WORKER` and
`UVM2_WORKER_STREAM` for the SDK and the game (the Makefile puts them in
`UVM2_CFLAGS`, which reaches `UVM2_GAME_DEFS`), so the pass streams to the bus
by two chained DMA channels while the worker runs.
## Pacing
Core 1 publishes one picture every `VR_BEAT` display passes (4 at 300 MHz, 6 at
150 MHz; `VR_BEAT=N` overrides both).  The worker converts in slices and
returns before the streamed list ends, less a margin and never after
`VR_WORKER_BUDGET_US`, so the SDK pacer records no overruns; the filler cap is
kept 2 ms short of the period for the stream's final park and the controller
read.  Core 0 runs four emulated frames per shown picture and waits while one
converted scene is already ahead, so the game's speed follows the beat.
`VRCORE pace ... ovr=` counts SDK overruns.  `vec_ms` in the `VRCORE` line is
core 1's mean per converted scene and `build_ms` its mean per drawn pass (see
`docs/research/frame-time.md`).
## Emulator results (Vectrex_EMU, ROM + race-start state + CODE files, `run 3000`, `shot`)
Task 77's measurements, before the task 81 beat; the paced builds' `VRCORE pace`
lines are in `pacing.md`.
| build | MHz | median `emu_fps` (race 50-700) | median `scenes_s` | median `vec_ms` | shot |
|---|---:|---:|---:|---:|---:|
| `VR_DUAL=0` | 150 | 18.3 | 4.5 | 24 | 3,336 vectors |
| default | 150 | 37.95 | 4.7 | 105 | 3,300 vectors |
| default | 300 | 53.4 | 13.1 | 50 | 3,888 vectors |
Every run: `crashed=0`, `race=` > 200, `rom=1 code=1 romerr=0 codeerr=0`, no
`VRCORE` line over 150 characters.  `VR_TIMEUP_TEST=1` shows `over=1` at race
203 and `over=0` after button 4; its shot is non-blank (797 vectors).
## hardware
Empty: the console run is pending.
## What is not determined
- Whether the console's real conversion and draw times leave the same margins.
- Whether core 0's 16 ms cap is the right pace on the console, where emulation
  and PSRAM are slower than the emulator's model.
