# Per-scene SVP recordings (task 26)

One file per race scene holds the SVP's architectural state at the scene's start and end,
the 64K-word DRAM at the start, every 68000 access that can change SVP state, and every
DRAM write the SVP makes. A reference replay on Genesis Plus GX's own SVP core proves the
recording complete: it restores each start state, feeds the 68000 events at their op
stamps, and matches every recorded DRAM write and end-state field for all 150 scenes.

- Capture tool: `tools/svp/scene_capture.py` (env `CORE`, `ROM`; defaults as in `tools/svp/lr.py`).
- Output: `local/engine/svpscenes/scene_NNN.bin` (ROM-derived, git-ignored).
- Format and loader: `engine/svp/svp_scene.h`, `engine/svp/svp_scene.c` (our own code; the
  file format is documented in the header). Summary: `svp-scene-capture.json`.
- Instrumentation: `tools/svp/ssp16-scenestate.patch`, applied to a local clone of
  Genesis Plus GX (NON-COMMERCIAL licence; the patch is exported, the tree is not committed
  here). The replay harness compiles that core only from `local/`.

## Scene boundaries (exact PCs)

The resident dispatcher reads the command word with `ld A, EXT4` at **word PC 0x042a**
(byte offset **0x0854**) after programming PM4 for DRAM word **0x7f04**. A scene starts
when that read returns **2** and ends at the next execution of the same read, whatever its
value. The start state is copied after the read op has retired, so replay resumes at word
PC 0x042b with A already holding the command word and PMC at the posted read address/mode.
The end state is copied the same way (after the next command-word read).

Over race frames 0..599 this gives scenes starting in frames 2, 6, ..., 598. Two further
race frames (600, 601) are run so the last scene, which starts at frame 598, can finish.
Starts outside frames 0..599 are not recorded.

## What is in each file

The header page of `engine/svp/svp_scene.h` is authoritative; in short: magic `SVPS`,
version 1, a 64-byte header (start race frame, `end_ops`, event/write counts, sizes), then
`svp_arch_t` start and end states, the 65536-word start DRAM, then packed event records
(11 bytes) and SVP-write records (10 bytes), all little-endian.

`svp_arch_t` holds X, Y, A (32-bit), ST, STACK pointer and the six stack words, PC, P,
r0-r7, RAM0 and RAM1 (256 words each), IRAM (1024 words), PM0-PM4 read and write PMAC
words (address in the low half, mode in the high half), the raw PM0-PM4 values, PMC and
its two-bit address/mode phase, XST, AL and the reference core's tight-loop wait nibble.
Every field is documented in the header.

Event kinds are `SVP_EV_DRAM_WRITE` (addr = DRAM word index), `SVP_EV_PORT_WRITE` and
`SVP_EV_PORT_READ` (addr = 68000 byte address 0xA15000-0xA1500F). Every `op` is the number
of SVP ops since the scene's start; equal-op events keep recording order. 68000 DRAM reads
are not recorded because they cannot change SVP state; no port reads occur in the race.

## Captured numbers

`python3 tools/svp/scene_capture.py` printed
`{"scenes": 150, "events": 1873727, "dram_writes": 2659839, "extra_frames": 2}`.
The larger write count is the raw ring: it includes SVP writes outside scene windows (the
first scene starts in frame 2 and writes between scenes are excluded).

`python3 tools/svp/scene_capture.py --summary` produced the committed JSON:

| key | value |
|---|---:|
| scenes | 150 |
| first_frame / last_frame | 2 / 598 |
| ops mean / max | 582600.9333 / 704980 |
| events mean / max | 12294.4733 / 12296 |
| SVP DRAM writes mean / max / total | 17640.94 / 21071 / 2646141 |
| event kinds | dram_write 1843500, port_write 671, port_read 0 |
| file bytes total | 67370491 |

The total is 2,646,141 against the 2,646,101 in `local/svp/pmwrites.npz` (150-scene
reference), a difference of 40 words (0.0015%). The mean event count is within 2 of the
maximum because the 68000 uploads one fixed-size scene list per scene.

## Completeness proof

```
make -C tools/svp/ref_replay
tools/svp/ref_replay/ref_replay local/engine/svpscenes
match 150/150
```

`tools/svp/ref_replay` builds `ref_replay.c` plus `engine/svp/svp_scene.c` and the local
Genesis Plus GX `ssp16.c` against a tiny `shared.h` shim. For each scene it restores
`svp_arch_t`, start DRAM and start IRAM, sets `svp_ops = 0`, then runs the core to each
event's op stamp, applies the event (DRAM write, or port write/read semantics), runs to
`end_ops`, and compares both the complete SVP DRAM write list (op, word address, value)
and every end-state field. Any mismatch prints the scene, the first differing op and the
register or write; the last line is `match M/N`. It matches all 150 with no exceptions.

The recording therefore contains every input the SVP saw between the two command-word
reads and every DRAM word it wrote. The reference replay never reads a 68000-side log:
each scene file is self-contained.

## What is not determined

- Why the dispatcher's command read yields 2 exactly once per scene and which 68000 code
  writes the word; this recording starts at the read, so it does not identify the writer.
- What the two extra overlay images (headers at 0x15b5 and 0x126f) compute, and the meaning
  of the transform constants seeded by the resident setup; the recording proves they run
  identically, not what they mean.
- Whether a real SVP's PMAC write modes behave like the reference core for the unhandled
  modes; no scene uses a mode outside the DRAM, cell-increment and IRAM paths.
- Whether the reference core's tight-loop wait nibble is part of the real chip; it is kept
  in the format because the replay needs it to resume the emulator exactly.
