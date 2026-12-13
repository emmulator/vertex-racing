# The live engine on the UVMC2: `vracer.um2` (first console build)
`uvmc2/vracer/build_uvm2/vracer.um2` runs the user's own Virtua Racing ROM live: Musashi runs the
68000, `engine/svp` interprets the SVP, and `engine/vector` turns each finished scene into vectors.
Core 0 emulates and converts; core 1 replays the newest command list.  Both builds run at 60 Hz:
the 300 MHz build puts a new picture on screen every 4 refreshes (66.7 ms, 15 pictures/s, 60
emulated frames/s, the Genesis's own rhythm); the 150 MHz build every 6 (100 ms, 10 pictures/s, 40
emulated frames/s).  Each picture's cutoff follows its list cost (the automatic cut below).
## Build

```sh
cp uvmc2/local.mk.example uvmc2/local.mk        # once; tool paths, git-ignored
make -C uvmc2/vracer vracer ROM=/path/to/rom   # the main build
```
`local.mk` is read from `uvmc2/vracer/` then `uvmc2/`; the SDK and pico-sdk default to the repository's submodules.  Since 2026-12-04 the main build is `build_uvm2/vracer.um2`: 300 MHz, a 50 Hz display pass, three passes a picture, sound, the lean HUD and the converter's tidy rules (`VR_TIDY=7`); it reads `VRACER/CODE300.DAT`.  Since 2026-12-05 the sound code (Z80, FM, the sound driver; about 38 KB) is linked in SRAM instead of the cold section (`VR_SND_SRAM=1`; `0` gives the earlier layout): on the console that took the Z80 from 2.2 to 1.6 ms a frame and the frame rate in a race from 51.6 to 54.5 a second.  Copy the build's `CODE300.DAT` to the card's `VRACER/` with the `.um2`.  There is no 150 MHz target any more (dropped 2026-12-04: about 5 pictures a second without sound); `UVM2_SYS_MHZ=150` on a variant still compiles.  A setting on make's command line (`UVM2_HZ=60`, `VR_TIDY=0`, `VR_HUD_LEAN=0`, ...) wins over a target's own; `make sndvar VAR_NAME=...` builds a named variant of the main build.  The earlier targets `vrac300`, `vrac150`, `snd300` and `snd350` are gone, and the gates of older tasks that build them by name no longer run.  Without `ROM=...` the build is interpreter-only; `VR_SKIP=0` keeps the full rasterizer and blitter.
The 300 MHz build is at your own risk: `docs/research/overclock-300mhz.md`.
With `ROM=...` the build first runs `make -C engine xlat ROM=...`, then compiles the generated translation into both images; that code is made from the user's ROM only in that build, never committed or shared, like `local/`.
## Sound build
The main build has sound (`VR_SOUND=1`); it was the separate `snd300` target until 2026-12-04.
`VR_SOUND=1` compiles `engine/genesis/md.c` with `MD_SND_HOOK` and links `engine/snd/zsnd`, `engine/z80` and
`engine/fm` into core 0: the 68000's sound-side writes and reads go to zsnd, `zsnd_run_line` runs once
per scanline, and after each emulated frame its 534/535 samples (32 kHz) are rendered with the YM
writes at their line's sample and written to the jack.  With no jack, zsnd still runs but nothing is
rendered or written.  
The sound build steps the FM chip at half its native rate (`FM_HALF_RATE=1`, 26,634 Hz, no FIR;
`make snd300 VR_FM_HALF=0` builds the exact engine): on the PC this is 46% less FM time
(25 ms against 47 ms for the 600 race frames).  Pitch and tempo are unchanged; patches with operator
feedback change timbre and content above 13.3 kHz aliases.  Judged acceptable by ear, 2026-11-28.
With `ROM=...` the sound build also compiles the geometry translation.  Its
z80.c, fm.c and zsnd.c are cold code (`.coldcode`, linked at `0x11610000`,
`-mlong-calls`), so the image reads a larger `CODE300S.DAT` (209,620 B); the
YM write log and rendered-sample buffer are at PSRAM `0x600000`/`0x601000`, and
the jack ring is 1,024 words (4,096 B) through `UVM2_JACK_RING_LOG2=10`.  The
sound build links with `--gc-sections` and `--wrap=fprintf` (the Z80's
invalid-opcode `fprintf` would otherwise pull vfprintf and malloc into SRAM).
With `VR_SOUND=1` each stats window also logs:

```text
VRCORE snd ms=75 z80_ms=25 fm_ms=49 under=0 keyons=85,36,73,26,16,16 dac=26916
```
`ms`/`z80_ms`/`fm_ms` are sound milliseconds per second of wall time (total, zsnd, engine/fm);
`under` counts frames whose `uvm2_jack_space()` was 0; `keyons` and `dac` count, since start, the
part-I `0x28` writes with an operator mask (per channel) and the part-I `0x2A` writes.  A race started
from `VRACER/RACEA.STA`/`RACEM.STA` also loads the companion `RACEA.SND`/`RACEM.SND` when its hash
matches, so it has sound; without a usable `.SND` the sound side starts reset, as before.
## Card layout
Put the user's own ROM on the FAT card as `VRACER/VR.MD`, exactly 2,097,152 bytes.  It is never in git and never inside the `.um2`; if it is missing or another size the screen shows `NO VRACER/VR.MD`.
The matching cold-code file goes next to it: `VRACER/CODE150.DAT` for the 150 MHz image, `VRACER/CODE300.DAT` for the 300 MHz one, and `VRACER/CODE300S.DAT` (213,056 B) for the sound build.
(Before 2026-11-28 these files were named `.BIN`; the UVMC2 menu lists `.BIN` files as Vectrex games, so they are `.DAT` now.  Old `CODE*.BIN` files on a card can be deleted.)
The build writes it next to each `.um2` (`build_uvm2/CODE150.DAT`, `build300/CODE300.DAT`, `build300snd/CODE300.DAT`); copy it with the ROM, e.g. `mcopy -i card.img uvmc2/vracer/build_uvm2/CODE150.DAT ::/VRACER/CODE150.DAT`.
The sound build's race-start files are `VRACER/RACEA.SND`/`RACEM.SND` (11,687 B) beside the `.STA` files.

**Start menu (2026-11-28).**  The cart opens on its own menu, and shows it again at TIME UP: stick
left/right picks the course (Beginner, Medium, Expert), up/down the gearbox, button 4 starts the
race.  Each choice has its own race-start file: `RACEA`/`RACEM.STA` for the first course,
`RAC2A`/`RAC2M` and `RAC3A`/`RAC3M` for the others (and the same names with `.SND` in the sound
build).  `engine/build/host/vr_host_snd ROM --grid --course 0|1|2 [--manual] --save-state F.STA
--save-sound F.SND` makes them.  Race frame 0 is the frame after the last START press (boot frame
1,300): the cars are on the grid and the game's start sequence, about 420 frames, is still to come.
Before 2026-11-28 it was 520 frames later, already driving; `vr_host` without `--grid` still saves
that frame, which the measurement gates use.  The boot itself is not cheap to emulate (the SVP is
busy in the menus): in Vectrex_EMU the 1,300 frames took about a minute.  When the card lacks the chosen file the cart boots the game,
presses RIGHT on the course-select screen that many times, and writes the file at race frame 0.
Emulator scripts need a button 4 press (`btn 8`) to leave the menu; the task gates written before
this date do not send one.
A missing or wrong file shows `NO VRACER/CODE150.DAT` (or 300) and no race runs; it is our own code, not the ROM, but still build output and never committed.
## Starting and controls
The engine runs `tools/svp/race.py`'s auto-start: 700 boot frames, ten START presses, 400 wait and
120 gas frames (1,820 game frames), then the race.  The screen says `STARTING RACE  AUTOMATIC`, or
`MANUAL` when button 1 is held before the course is confirmed (it is then held with the confirming
START, as the game asks).  A race-start state file on the card skips the boot (see below).

| Vectrex input | Race action |
| --- | --- |
| stick left / right | steer (pad LEFT / RIGHT) |
| stick up / down | gas / brake (pad B / A) |
| button 1 / 2 | shift down / up (pad UP / DOWN; manual only) |
| button 3 | change view (pad C) |
| button 4 | START / pause |
| buttons 3+4 together | cycle cutoff auto / 0 / 4 / 16 / 32 / 64 (auto first; `VR_CUT_START=N` starts at a fixed N px^2) |
The stick thresholds are compile-time constants `STICK_ON` 40 and `STICK_OFF` 20 (VPy units); they
need the user's check on the console.  The HUD shows speed (`$FF9004`), position (`$FF9029`), time
(`$FFD055`) and, in manual, the gear (`$FF907D + 1`), in the uvmc2-menu font.
In auto (the default) core 1 owns the cut rule, starting at 16 px^2; the cut only ever takes a
value from the ladder 0, 2, 4, 6, 8, 12, 16, 24, 32, 48, 64.  After each new picture it reads
that picture's list cost.  Above `VR_AUTOCUT_HI` (21,000 bus cycles) the up step is the largest
of `cut / 4`, 2.5 x the overshoot share x `cut`, 2.5 x the overshoot share x 16, and 2, with the
overshoot share `(cost - 20,000) / 20,000`, whether or not the picture was drawn on its beat; the
result is rounded up to the ladder and applied at once.  Below `VR_AUTOCUT_LO` (19,000) it earns
headroom instead of lowering at once: 3 per picture under 16,000 bus cycles, 1 per picture under
19,000, when the picture was drawn on its beat or its conversion took at most three quarters of a
beat (core 0, not the converter, made it late).  When the headroom reaches `need` (8; doubled, up
to 64, when an up step comes within four pictures of a lower step, and back to 8 sixteen pictures
after a lower step) the cut takes one step down the ladder.  A beat that finds core 1 still
converting raises it by the quarter, `max(2, cut / 4)`, rounded up to the ladder, only after that
conversion has run for a whole beat; one that started late leaves the cut alone.  Races start in
auto unless `VR_CUT_START=N`.
When the timer (`$FFD055`) reaches 0 the race is over: the screen shows `TIME UP` and
`PRESS 4 TO RACE AGAIN`, and emulation stops (the Genesis GAME OVER tile layer is not drawn).
Press button 4 to reload the race-start state file and run the race again; a failed reload shows
`RESTART FAILED` and stays up.  `VR_TIMEUP_TEST=1` pokes time 1 at race frame 180 for a host test.
## Drawing path
`src/draw_block.c` draws the HUD and the VRS1 block straight through the SDK: each polyline is one
`uvm2_draw_intensity()`, one `uvm2_draw_move_abs_q4()` to its first point and one
`uvm2_draw_delta_q4()` per segment.  The mapping is the one `v_directDraw32()` used: the same
VPy device-unit clamp (`+-32000`), `uvm2_view_map()` and `VS_Q4`.  `main.c` keeps `vpy_run()`, the
joystick reads and `vpy_log()`; `vpy.c` is built with `VPY_SB_MAX=16` and `-DDRAW_VIA_VPY` keeps the old per-segment path for the host check.
`make -C uvmc2/vracer draw_check` compares the two paths byte for byte over `vec_check`'s VRS1
scenes; on the race's 150 scenes at cutoff 16 all were identical.
## Converter changes on the console
Each line is one task's change; the console build's defaults are given.
- Task 87, colour classes: the ground bytes `0x6c 0x8d 0xaa 0xab 0xac 0xba 0xbb 0xbc 0xc6 0xca
  0xcb 0xcc 0xd8 0xdd 0xde 0xed 0xee` map to `0xaa`; the road bytes `0x67 0x76 0x77 0x79 0x97 0x99`
  map to `0x77`.
- Task 87, full colour map: `vec_colour_canon[256]` in `engine/vector/vec_rgb.h` maps every other
  byte to itself, so the colour distance sees each class as one colour.
- Task 88: the bank's dark blues `0x44` and `0x49` join the ground class (the full ground class is
  the 17 bytes above plus these two), and every clipped non-degenerate polygon is painted whether
  or not it passes the cut.
- Task 89, thin strips: `VR_THIN_Q2` (default 10 quarter pixels, 2.5 px) draws a thin quad as one
  centre line; 0 turns it off.
- Task 90, road edges: `VR_ROAD_BRIGHT` (default 1) marks road-against-ground runs; they are drawn
  at `VR_Z_ROAD` (default 127) instead of `VR_Z_OTHER` (default 90).
## Race-start state files
At race frame 0, before any race frame runs, the machine is written to `VRACER/RACEA.STA` or
`VRACER/RACEM.STA` (221,418 bytes) with `md_save_state()`; the screen shows `SAVING RACE START`, and
a write failure is shown for 2 s while the race goes on.  On a later boot, button 1 held at start
selects `RACEM.STA` (manual), otherwise `RACEA.STA`; if `md_load_state()` accepts it (magic, version,
size and the ROM's FNV-1a-32), the race starts at once with `STARTING RACE  ... FROM STATE` until the first scene; a bad file falls back to the auto-start.
The sound build writes `RACEA.SND`/`RACEM.SND` right after the `.STA`: magic `VSN1`, version 1,
the `.STA`'s FNV-1a-32 and the zsnd/fm blobs (11,687 B).  A later load restores it only when the size
and hash match; otherwise the sound side starts reset.  The files are made from the user's ROM: never
put them in git, and delete one to force a full boot; the PC writes the same pair
(`vr_host_snd --save-state S --save-sound N`, `--load-state S --load-sound N`).
## The VRCORE line
Once a second, and once at start-up, over `vpy_log`:

```text
VRCORE mhz=150 emu_fps=19.1 scenes_s=4.1 m68k_ms=9 svp_ms=8 xlat=1 ffpct=82 vec_ms=100 fpl=2.0 out_ms=0 build_ms=5 wait_ms=0 cut=34 auto=1 race=980
VRCORE mem rom=1 romerr=0 qmi=0x601e4102 code=1 ... over=0
```
`emu_fps` is emulated frames/s, `scenes_s` converted scenes/s, `m68k_ms`/`svp_ms`/`vec_ms` average
ms per emulated frame in the 68000, SVP and `vec_convert`, `xlat` 1 with the geometry translation,
`ffpct` the skipped share of SVP ops, `fpl` frames per pass, `out_ms` pass time from the end of the
list build, `build_ms` its HUD/block draw plus list build, `wait_ms` = `out_ms` - `build_ms`, `cut`
the cutoff in use, `auto` 1 in auto / 0 fixed, `race` race frames.
`code` is 1 only when the card's CODE file matched the hash compiled into the image.
In the race a pass reads the pad once, runs emulated frames until `VR_EMU_BUDGET_US` (compile-time,
default 40000) is spent, then draws once; the boot runs one frame per pass.
Read it over USB with the monitor on the card (`MONITOR.BIN` at the root):

```sh
python3 third_party/uvmc2-sdk/tools/uvmc2.py log
```
That command exits when no game is running.  `tools/vrlog.sh [FILE]` wraps it: it waits for a game,
prints its log, and waits again after the game stops, so it can be started first and left running.
Vectrex_EMU has no USB monitor, so the line is also mirrored on UART0 and appears on stderr as
`uvm2: VRCORE ...`.  The emulator's speed is not the console's.
## Memory map
SRAM: the SDK's two command lists of 4,400 commands (26,400 B) and `vec_convert`'s work area
(15,400 B); for a C game the pico-sdk's RAM region runs to `0x20080000`; `__bss_end__` is
`0x20079E7C` (150 MHz) / `0x20079F7C` (300 MHz) in the `ROM=...` builds with the task-57 geometry
translation and task-60 cold code; the VPy stroke buffer uses `VPY_SB_MAX=16`.  Task 57 also
reduced the polygon buffer to 384 polygons (peak measured 357).  Task 102's sound build ends at
`0x2007E7F4`, 6,156 B below the limit, with its sound code in cold code and its two sound buffers
in PSRAM (see the table).
The work area and the lists must stay in SRAM: in uncached PSRAM a full scene took ~1 s to convert
(console, 2026-11-17), and in PSRAM the console drew every line on one diagonal (seen 2026-11-17).
Hot code stays in SRAM; the cold code (the never-run Musashi handlers and the run-once state,
wizard and options code) is linked at PSRAM offset `0x610000` and loaded from the card.
PSRAM byte offsets from the XIP windows (all below the monitor's `0x117C0000`):

| offset | bytes | use |
| --- | --- | --- |
| `0x000000` | 2,097,152 | ROM, big-endian file bytes (68000) |
| `0x200000` | 2,097,152 | ROM, host-order words (SVP) |
| `0x400000` | 131,072 | SVP DRAM, 65,536 words (uncached alias) |
| `0x420000` | 262,144 | Musashi dispatch, 65,536 pointers |
| `0x460000` | 327,680 | Musashi cycle tables, 5 x 65,536 B |
| `0x4C0000` | 4,096 | the newest scene's VRS1 block |
| `0x4C1000` | 9,216 | the newest scene's polygons (uncached) |
| `0x4D0000` | 1,245,184 | race-start state buffer (221,418 B used, uncached) |
| `0x600000` | 3,072 | sound build's YM write log (uncached) |
| `0x601000` | 1,072 | sound build's rendered-sample buffer (uncached) |
| `0x604000` | 556 | the course map: the outline read from the game's line table and the car positions (uncached) |
| `0x605000` | 1,984 | the ROM and code-file check hashes (uncached; moved out of SRAM for SDK v1.4.19) |
| `0x610000` | 1,769,472 | cold code, `CODE150.DAT`/`CODE300.DAT` (174,744 B used; 209,620 B in the sound build) |
The ROM and tables are written through the uncached alias and read through the XIP cache; the
mutable DRAM stays uncached because the cache corrupts writes there.
## PSRAM timing at 300 MHz and `romerr=`
The SDK scales QMI M1 CLKDIV for 300 MHz (4, APS6404L at 75 MHz) but leaves `MIN_DESELECT` 4 and
`RXDELAY` 1 in system-clock cycles (pico-sdk `hardware/regs/qmi.h`), half the nanoseconds at 300 MHz
(4 cycles: 26.7 ns at 150 MHz, 13.3 ns at 300 MHz; the APS6404L datasheet, cited by the SDK for
tCEM = 8 us, gives its timing in ns).  `src/main.c` scales both by `UVM2_SYS_MHZ / 150`, keeps every
other field, is a no-op at 150 MHz, and `VR_QMI_SDK=1` skips it.  The running check re-reads 4 KB per
display pass through the uncached alias and its words through the cached window; `romerr=` counts
failed 64 KB blocks, and `VR_ROMCHECK_FAULT=2` flips one byte after three seconds to test it.
## What is not determined
- Whether `STICK_ON` 40 / `STICK_OFF` 20 feel right with a real Vectrex stick, the card read/write time, and whether the 300 MHz build's few overruns (`docs/research/pacing.md`) matter in play; the console logs cover picture pacing, not a full stability test.

## Demo (the game's attract mode)

Button 1 on the menu runs the game from reset with no pad, so it plays its title and attract
mode (the flyover and replays) as vectors; any button returns to the menu. The SVP skips follow
the game's picture command there (`md_set_svp_autoskip`). Measurements and limits:
`docs/research/attract.md`.

The first DEMO on a card is the game itself, slower than real, with RECORDING DEMO at the
bottom; it takes about four minutes and writes `VRACER/DEMO0.REC` and up and `VRACER/DEMO.IDX`.
After that DEMO plays those files at full speed. A button during the recording abandons it.
Delete the files to record again. They are ROM-derived: do not share them.

## Finished races and saved rankings

When a race is finished the game runs its goal sequence; a time that makes the course's table
brings up the name entry in the menu font (stick left/right picks a letter, DEL or END; button 3
chooses; 30 seconds), and the menu then shows FINISH. The tables are kept in
`VRACER/SCORES.DAT` and shown by the demo. `make -C uvmc2/vracer sndvar VAR_NAME=vrscore
VAR_ALT=5 VR_SCORE_TEST=1 ROM=...` builds a test variant in which the timer cannot run out and
every stored time is easy to beat; it uses `SCORETST.DAT`. Details: `docs/research/attract.md`.
