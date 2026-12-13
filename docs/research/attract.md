# The attract mode as vectors

Measured 2026-12-05 on the PC (`engine/genesis/md.c`, no pad input from reset) and in
Vectrex_EMU with a `VR_C0PROF=1` build without sound. Nothing here has run on the console yet.

## What the game does with no input

The 68000 starts each SVP picture by writing a command to DRAM word 0x7f04. The race uses
command 2 only; the collector used to begin a scene on 2 alone, so the attract mode gave no
scenes. Over the first 120 s (7,200 frames) the game writes 1,731 picture commands:

| Command | Pictures | Polygons | What it is |
|---|---|---|---|
| 5 | 226 | yes, up to 205 | title: the spinning logo parts (0-5 s, 58-63 s, 115-119 s) |
| 1 | 152 | none | 2D screens between the parts |
| 6 | 537 | yes, up to 384 | flyover / replay with the ranking table over it |
| 8 | 763 | yes, up to 384 | flyover / replay |
| 7 | 53 | none | 2D |
| 9 | (menus only) | none | seen during the START presses, not in the attract mode |

The polygon packets come from the same geometry image (0x19b5) at the same store PCs and in the
same format as the race's, so `vec_convert` takes them unchanged: all 1,731 scenes convert at
cutoff 16 (median 193 vectors, 90th percentile 287, most 409). The ranking table, the logo
bitmap and PRESS START are not polygons (they are in the SVP picture and the tile planes), so
they do not appear.

`md.c` now begins a scene on any nonzero command. The race is unchanged: `vr_host --ram` and
`--polys`, with and without `--skip`, are byte-identical to the build before.

## The SVP skips

The race's skips (`SVP_SKIP_RASTER | SVP_SKIP_BLIT`) are not valid outside command 2:

- with the blitter skipped the attract mode stops after about 160 pictures;
- with only the rasterizer skipped from frame 700 on, the 833 flyover pictures up to the title's
  return (frame 3,434) are identical to the full run, and the title (command 5) then stalls.

`md_set_svp_autoskip()` therefore sets the mask at every picture command: 2 both, 6 and 8 the
rasterizer, anything else none. Over 14,400 frames every one of its 3,530 pictures is a picture
of the full run (3,475); it has more because the full run falls below 15 pictures/s where the
rasterizer does not finish in time, which is the Genesis's own slow-down.

## Console: the menu's DEMO

Button 1 on the menu resets the machine and runs it with no pad and the automatic skips; core 1
draws the pictures without the HUD; a picture without polygons shows a caption; any button
returns to the menu.

In the emulator (300 MHz, no sound), per game frame:

| Part | SVP | 68000 | Game speed |
|---|---|---|---|
| flyover, full SVP | 51 ms | 3.9 ms | about 30% |
| flyover, automatic skips | 10-12 ms | 3.9 ms | limited by the emulator's slow converter |
| title (command 5, full SVP) | 26-60 ms | 2-4 ms | 25-50% |
| first second after reset | 193 ms | 8 ms | under 10% |

So the flyover should run near full speed on the console and the title in slow motion. The
title needs the rasterizer for a reason not yet found; the framebuffer-copy skip is also off in
the demo (it requires both SVP skips).

## The ranking table

The table the attract mode shows over the flyover is in work RAM, copied at reset from ROM
offset 0x363F6: three courses (Beginner, Medium, Expert) of 24 records of 8 bytes from
0xFFFA08, then three best-lap records at 0xFFFC48.

| Byte | Meaning |
|---|---|
| 0-2 | name, ASCII (one has a lower-case letter) |
| 3 | V.R. mode, 0-3 (the view icon) |
| 4 | 0 |
| 5-7 | minutes, seconds, hundredths, BCD |

The word at 0xFFD0B0 is the offset just past the six rows on screen: 0x30, 0x60, 0x90, 0xC0
for the Beginner pages in the first cycle (set at frames 690, 1,580, 1,980, 2,380), then 0xF0
to 0x180 for Medium in the second (from frame 4,160). The byte at 0xFFD0A2 becomes 1 at frame
3,000 and 6,380, after the table has gone, and 0 again with the next cycle.

The demo draws the course's best six in the menu font under the course name (`draw_ranking`
in `uvmc2/vracer/src/main.c`), three rows at a time: ranks 1-3 while the game shows its first
two pages, 4-6 during its last two. Rank, name and time; the V.R. mode column is left out. The
game's full six-row page with a header was about 87 characters, and text costs roughly 150-200
bus cycles a character (the 105-character menu list spans 15,846 cycles in the emulator), so it
took about half of a 30,000-cycle pass; three rows and a one-word header are about 41
characters, near the race HUD's cost. Two sampled lists with the three-row table and a flyover
scene spanned 23,529 and 25,081 cycles.

The timing differs from the game's: it types rows in one at a time, shows the first page only
from about frame 1,050 and the last until about 2,750, while the demo shows its rows from the
offset's first change until the gone flag.

The emulator cannot judge smoothness here: its converter is slow, which holds the automatic cut
at 64 through the whole flyover with or without the table (7-15 pictures/s). Needs a console
run.

## A finished race, the name entry and the scores file (2026-12-05)

Measured on the PC with an automatic driver (steer toward the player's line four segments
ahead, timer topped up), five Beginner laps, finish at frame 20,242; then in Vectrex_EMU from a
state saved 42 frames before the line. Not run on the console.

**After the line.** The game runs a goal sequence of about 770 frames, still as 3D pictures but
no longer with command 2. With the race's fixed SVP skips the game stops there for good (scene
count stuck, phase byte never changes), so a finished race would have hung the cart. With
`md_set_svp_autoskip` it runs exactly as without skips, and 4,650 race frames of work RAM are
byte-identical between the fixed skips and the automatic ones. The cart now uses the automatic
skips in the race as well.

**Screen bytes.** `0xFFFFB9` is 1 in a race, 0 from the end of the goal sequence, 11 when the
result is over (both for a time that made the table and one that did not). `0xFFFFBC` is 13
during the name entry and the screen after it.

**The table.** A time that beats the 24th is inserted at once, the rows below move down, and
the new row's name is three spaces until the entry ends. The best-lap record at `0xFFFC48` is
handled the same way and takes the same name.

**Name entry.** Entered only when the time made the table.

| Address | Meaning |
|---|---|
| `0xFF2E9E`-`0xFF2EA0` | the three characters, spaces until chosen |
| `0xFF2EA3` | cursor: 0-25 A-Z, 26 `.`, 27 delete, 28 end; starts at 13 (N); LEFT/RIGHT move it and it wraps |
| `0xFF2EA7` | characters chosen, 0-3 |
| `0xFF2EAA` | BCD seconds left, from 30 |
| `0xFF2EA9` | 120 during entry, counts down to 0 after the end |

Pad C chooses; the third character or END writes the name into the table; at the time-out the
name stays as it is (blank if nothing was chosen). About 200 frames after the end the phase
byte becomes 11.

**The cart.** `VRACER/SCORES.DAT` is the 0x258 bytes from `0xFFFA08`. It is read at start-up,
written into work RAM after a state load, at the end of the boot schedule and at demo frame
600, and saved when the phase byte reaches 11 and the table differs. While the name entry is
up core 1 draws it in the menu font from the bytes above (stick left/right, button 3); then the
menu shows FINISH.

**Test build.** `VR_SCORE_TEST=1` (a variant, never the main build): the timer is topped up to
0x60 whenever it falls under 30, every stored time gets 9 minutes when the table is applied,
and the file is `VRACER/SCORETST.DAT`. A new entry therefore also reads 9 minutes after the
next start. Setting the lap counter (`0xFF902C`) does not shorten the race: the finish does not
come from it.

**Emulator result.** From the saved state: NEW RECORD with rank 1 and 5'08"71, N and Q chosen,
END, FINISH menu, a 600-byte SCORETST.DAT with `NQ ` first in the table and in the best lap;
a fresh start's demo shows that row first. The goal sequence ran at 15-24 game frames/s there.

## First console run (2026-12-05, `local/vrdemo-1205.log`)

- Race, 161 s: 60.0 frames/s average, slowest second 59.4, none under 59; Z80 median 70 ms/s,
  most 104 (the main-loop skip of 559a747 removed the bursts); 4 audio underruns.
- Demo, first 30 game frames: 4.7 frames/s with the SVP at 195 ms a frame. The SVP sits in its
  reset wait at ROM 0x400-0x402 (read the status word, test bit 1, loop) and the fast-forward
  did not know that loop. It does now (`FFB_LO` in `svp_dsp.c`): 5,847,840 instructions become
  23,580, and the saved state plus all of DRAM is identical at 99 points over 1,500 frames.
- Demo, title: 20-55 frames/s (the rasterizer is needed there).
- Demo, flyover, 170 s: median 46 frames/s (77% speed) and 11-12 pictures/s. Per frame: 68000
  6-7 ms (5 in a race: the framebuffer skip is off), SVP 10 ms (4-6 in a race), FM 2.3 ms, Z80
  1.1 ms. The SVP runs 96,400 instructions a frame there against 61,000 in the race; 6,300 of
  them are not translated (race 3,300): 2,000 in the geometry image, 1,250 in the blitter
  (0x229f) and 1,000 in image 0x25eb.

The ranking rows and the course name are size 5 now (were 4), 13 characters a row.

## Second console run (2026-12-05, `local/vrdemo-1205-2.log`)

- Race, 269 s at 59.9 frames/s. After the line: 40 s at 13-20 frames/s, the SVP at 46-66 ms a
  frame, then the name entry at 60.
- The goal sequence uses picture command 3 (174 of them in 900 frames from 42 frames before the
  line). The automatic skips leave command 3 unskipped. On the host: skipping the blitter there
  is exact (polygons and work RAM identical) but saves 2% of the interpreted instructions;
  skipping the rasterizer stops the sequence after 3 pictures. The rasterizer skip knows only
  the command-2 sequencer's two prologues (0x1ea7, 0x1e97); command 3 (and the title's 5) reach
  the image another way. Not solved.
- Name entry: no time limit now. The cart holds the seconds byte (0x2EAA) at 0x30 while byte
  0x2EA9 is 120. Host: 8,000 frames on the entry screen, then a letter and END are accepted and
  the phase goes to 11 as before. The "TIME nn" line is gone.

## Recording the demo: sizes

A 14,400-frame capture of the attract mode (240 s) has 3,530 pictures, 2,896 with polygons.
As converted vector blocks they take 3.63 MB at cut 0 (1,252 bytes a picture, largest 2,201)
and 2.85 MB at cut 4; as raw polygons 13.8 MB. One flyover is about 43 s.

## The goal sequence and the title: the rasterizer's other prologues

The sequencer reaches the rasterizer image (0x1eb7) through five ROM prologues; the skip knew
two (0x1ea7, 0x1e97, the race's). Command 3 calls the rasterizer twice a picture, the second
time from ROM 0x0a18 through prologue 0x1e90 into IRAM entry 0x03a3 (about 9,000 instructions,
returning to 0x0a1a). With the skip on, the image was never loaded and the PC ran the geometry
image's leftovers at 0x03a3. The title (command 5) goes through 0x1e7d (from 0x0f5c, entry
0x037c). The others: 0x1e76 (into 0x03a3, from 0x1152) and 0x1e90 again from 0x11fa.

`skip_entry_hit` takes all five; `skip_finish` leaves the geometry list alone for the two
0x03a3 entries. Automatic masks: 2 and 3 both skips; 5, 6, 8 the rasterizer; else none.

Host, 900 frames from 42 frames before the line: same 174 command-3 pictures, 5,148 scenes and
polygon hash; interpreted instructions 94,996,883 -> 38,473,717. One work-RAM byte differs,
0xFFD8E6, the scene-wait counter (docs/research/engine-skip-effect.md). Name entry and the
ranking table are the same. Race RAM and polygons unchanged; 6,000 attract frames identical.

## The recorded demo

DEMO plays a recording when the card has one and records the game's own run when it has not
(`rec_*` and `play_*` in `uvmc2/vracer/src/main.c`). Recorded: every converted picture with its
frame (cut fixed at 4 px^2), the 68000's bytes for the sound side, and the ranking page. The
Z80 driver and the FM run during playback as in the game; the table comes from the card's
scores. One cycle is 10,193 frames (the title's command 5 first comes at 31, 3,413, 6,798 and
10,193), then it starts again from reset.

- `VRACER/DEMOn.REC`: 32-byte header (magic "VRD2", chunk, event bytes, picture bytes, first
  frame, end frame, last), 8-byte events, pictures (frame, length, block). A chunk fits PSRAM
  0x660000-0x7C0000 and ends in one of the game's 2D screens once it holds 300 KB of pictures (one title and flyover: about 400 KB of pictures and 130 KB of events).
  `VRACER/DEMO.IDX` (magic, chunks) is written last; without it the demo records again.
  Delete these files to record again.
- The cold code's window is now 0x610000-0x650000 (`VR_COLD_MAX`, `code_section.py`).
- Sound bytes: the game rewrites its 60-byte command area every frame. A byte for the driver's
  data area (0x1000 up) that is already there is left out. Host check over 14,000 frames:
  176,556 bytes, 65,935 kept, and a second Z80 fed only the kept ones makes the same 1,106,810
  YM writes at the same lines.
- `make ... VR_REC_END=N` stops the recording after N frames (emulator tests).
