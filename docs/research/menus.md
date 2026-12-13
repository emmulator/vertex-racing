# The game's menus, and ours

The cart never shows the game's own menus (they are tile pictures); it shows its own screens and
drives the game underneath with a pad schedule from reset, then keeps the race-start state on
the card. What follows was read off a reference emulator (local only, never engine source) on
2026-12-10, with the USA ROM; frames are counted from reset.

## The attract cycle

The SEGA logo is polygons that fly together (to about frame 390), a white flash and the 2D logo
(to about 700); then the flyover with the ranking pages and PRESS START BUTTON; a big 2D "V.R."
near 3030; more flyover; the title (V.R. on blue) near 3390; and the logo again. Three rounds
make the 10,193-frame cycle the cart records.

## Mode select

START on the title (pressed at 755, title up; again at 815) brings MODE SELECT by frame 930:
Virtua Racing, Free Run, 2Players VS. in the top row, Records and Options below. LEFT and RIGHT
go round the ring, UP and DOWN change rows. START flips the chosen card over, START again opens
it.

- Virtua Racing: the ten STARTs of the race schedule (`autostart_frame`), course screen at 1110,
  the grid at 1300.
- Free Run: RIGHT at 940, START at 995, 1055 and 1115; its course screen is up by 1165 with three
  lines, the course, LAPS (5, 10, 15, 20) and TRANSMISSION; LEFT/RIGHT change a line, DOWN goes
  to the next; START (1295) goes to the track. No other cars, no clock; the HUD has LAPS n/N.
- Options: LEVEL (EASY, NORMAL, HARD), sound tests, CONTROL, EXIT; START leaves.

## RAM

| address | meaning |
|---|---|
| `0xFFFDC9` | the level: 0 easy, 1 normal, 2 hard. Written at frame 940 it gives a race that starts with 80, 75 or 65 seconds. |
| `0xFF902C` s16 | the player's finished laps (-1 before the line): Free Run's display is this plus one. |
| `0xFFFFB9` | 1 in a Virtua Racing race, 124 in a Free Run. |
| `0xFFD055` | the race's seconds; in a Free Run it still counts down and wraps, and means nothing. |

`0xFF1E48`, `0xFFFFC5` and `0xFFFFDF` follow the options screen's cursor and are not the level.

## The cart's screens

Title and credit pages (once), the recorded demo, then MODE SELECT with Virtua Racing, Free Run,
Records and Options. The race's choices are the course, the gearbox and Free Run's laps; the
state file is RACEA.STA and so on as before for the normal level, with E or H after the gearbox
letter for easy and hard and F and the laps' index for Free Run (RAC2MF1.STA). Buttons 1 and 2
held for a second leave a race. A Free Run ends when the game's picture command goes to a 2D
one (its result screen): not yet seen happening.

## Game over

When the clock runs out the game shows RESULT, the place, GAME OVER, TOTAL TIME and BEST LAP.
The total (minutes, seconds, hundredths, BCD) is at `0xFFD265`, written when that screen comes
up and zero before; the best lap is at `0xFFD259` in the same form, its minutes 0x61 until a lap
is finished. The cart waits for the total (ten seconds at most) and then shows its own screen
with the same five things.

## The cart's layout

The screen is about +-98 wide and +-122 high. MODE SELECT is four cards, two by two, the chosen
one with a second, bright frame. The race's choices show the three courses' outlines (48 points
each from the line tables at ROM 0x764AC, 0xB2166 and 0x1C0170: 125, 165 and 166 segments), the
chosen one framed: left and right the course, up or down the gearbox, button 3 Free Run's laps.
Between demos the cart draws "V.R." in block letters. The cut is always the automatic one; the
buttons 3+4 chord is gone.

## Lap times and the end of a Free Run

The game writes each finished lap at `0xFFD204 + 4 * lap`: a zero, then minutes, seconds and
hundredths in BCD (in a race too; the lap cut short by a game over is written as well). The cart
shows a new one beside the HUD for four seconds.

A Free Run is on the track while `0xFFFFB9` is 124. After the last lap the byte goes to 0 and
then 11 (with `0xFFFFBC` = 13, the game's RESULT screen), and the total is at `0xFFD265` by
then; the cart shows its own RESULT with the course, the total and the laps, ten to a page.
The game's lap count is in three bytes that move together (`0xFF902B`, `0xFF902D`, `0xFFD307`):
writing all three makes the next crossing the last, which is how this was seen
(`VR_FREEFIN_TEST=1`); one alone changes the display or nothing.

## Live menus (step one: mode select and options)

Behind the cart's mode, records and options screens the game itself runs on its own mode-select
and options screens, so their music and effects are heard and the options (the sound test
included) are the game's own. Two STARTs from reset (755, 815) reach the mode screen; the cart
keeps that state on the card as `MODESEL.STA` (frame 960) and loads it afterwards.

| address | meaning |
|---|---|
| `0xFF2209` | the mode cursor: 0 Virtua Racing, 1 Free Run, 2 2Players, 3 Records, 4 Options. LEFT/RIGHT go round the top three or between the bottom two; DOWN and UP change rows. |
| `0xFFFFB6` | 0x23 on the options screen, 0 on the mode screen. |
| `0xFF1E4D` | the options row: 0 LEVEL, 1 B.G.M., 2 S.E., 3 VOICE, 4 CONTROL (5 EXIT). |
| `0xFF1E49`, `4A`, `4B` | the B.G.M., S.E. and VOICE entries. |

The entries' names are in the ROM: tables of 32-bit pointers at 0x1DB96A (23 tunes), 0x1DBAF8
(16 effects) and 0x1DBBF6 (11 voices), each name ended by 0xFF. The cart reads them from the
ROM at run time.

The cart has four cards and its own cursor; it pulses the pad until the game's cursor is on the
same card (never resting on 2Players). Button 4 on Options sends STARTs until the options
screen is up; there the stick and buttons go straight to the game (4 is A, which plays the
entry; 2 and 3 are B and C; 1 is START, which leaves), and CONTROL is stepped over. Virtua Racing, Free Run and Records are
still the cart's own screens: step two.

Button 4 chooses and button 1 goes back on every screen of the cart (12-11).

### First console run (local/vrpace-1211a.log): slow menu, silent S.E. and VOICE

**Slow.** On the mode screen the sound log read `fill=10812` and `q=4` every second: core 0 gave
core 1 a third fewer frames than the DAC plays, in bursts. Nothing set the SVP skips for the
live menus, so the game's own title car was rasterized behind a screen that never shows it.
`live_start()` now turns the rasterizer and the blitter off and the automatic skip with them.
The `VRCORE snd` line ends in `live=N,MS`: the game's frames in the second and their time
(Vectrex_EMU: 60 frames in about 230 ms on the mode screen, 535 ms in the options). Not yet
measured on the console.

**Sound test.** The sampled effects and voices are streamed: the 68000 copies 60 bytes a frame
from the ROM into one of two halves of a 120-byte ring in Z80 RAM (0x1E80 and 0x1EBC), and the
Z80 plays a half a frame, two 4-bit samples a byte.

| Z80 RAM | meaning |
|---|---|
| `0x1F80` | the request: the sample's number times eight, from the 68000. |
| `0x1F81` | written by the Z80 at every byte: 1 while it reads the first half, 0 in the second. |
| `0x1F94`, `0x1F95` | the 68000's: which half it filled last. |
| `0x1FA9`, `0x1FAA` | "this half is filled": set by the 68000, cleared by the Z80, which waits for the flag of the half it is about to play. |
| `0x1F83` | not 0 while a sample plays. |
| `0x1F96` | set to stop. |

The 68000's feeder runs once a frame from its blank handler: it reads `0x1F81` and fills the
half the Z80 is not in. The Z80 starts a half after its own frame interrupt and its handler
(about seven lines), and a half without that handler takes 58,098 T-states: 11 short of the
time to the next interrupt. So the feeder has to run after the Z80 has started the half. In
md.c it ran at lines 226 to 229, two lines after the blank, before the Z80's handler was done
(md.c gives the VDP's DMA no time); it read the half just finished, filled the wrong one, and
both sides then waited for each other. Each sample stopped after 360 DAC writes (three halves).
PC run of the same pad script, DAC writes per 20 frames after the press:

| Z80 interrupt at line | S.E. entry 0 | VOICE entry 0 |
|---|---|---|
| 224 | 360, 0, 0, ... | 360, 0, 0, ... |
| 160 | 1829, 2400, 2400, 2400, 2385, 52 | 1829, 2400, 2400, 175 |

`ZSND_INT_LINE` (engine/snd/zsnd.c) is now 160, and md.c's own Z80 (`MD_Z80`, PC only) the
same; `vr_host --ym-log` and `vr_host_snd --ym-log` are still byte-identical. The same stream
carries the voices in a race.

### Second console run (local/vracer-1211e.log)

The live menus ran 60 frames in every second (`live=60,MS`: about 250 ms on the mode screen, 570 ms
in the options), `fill=0`, and the S.E. and VOICE entries played. One second of the options had
50 frames (`fill=4344`); the log line now ends `live=N,MS,MAX` with the longest frame.

The menus' sections are framed (`BOX_DIM`): the title pages, the ranks and the lap on the records
screen, the laps row, the two times on the game-over screen, the laps on the result screen, and
on every screen the lines that name the stick and the buttons. The mode screen's chosen card
draws its two frames as one path: as two lists the outer one sat up and to the right of the
inner on the console. The framed result screen has not been seen in the emulator.

### Third console run (local/vracer-1211f.log)

- **Pauses.** Each `VRCORE live load=ok` is the mode screen's state read from the card (221 KB):
  the seconds with `live` under 60 and `fill` in the thousands. It was read again on every
  return from the race's choices; the game now goes on behind that screen too, so the state is
  read only after a race or the demo. Opening the options took two 50-frame START pulses; on
  the PC two STARTs ten frames apart open it, 50 frames after the second (the game's fade), and
  leaving takes 46. The cart's screen now changes at once and the pad waits for the game.
- **Level.** The options edit 0xFF1E48 and copy it to 0xFFFDC9 on leaving; the cart shows the
  first while the options are up.
- **Sounds.** The game asks for 0xA2 on a cursor move and 0xA1 on START (byte 0x1C09 of the
  Z80's memory, written from 0x21402). The cart writes the same byte for what its own screens
  do (`live_sfx`): a card chosen, the course, gearbox, laps and record pages. Not heard yet.
- **Rows.** The game's cursor stops at EXIT (no wrap). The cart shows four rows and does not
  pass DOWN on VOICE; button 1 is the way out.
- **Frames.** A frame drawn as one loop did not close on the console, and a second frame
  started within `UVM2_ZERO_JUMP` units of the first began where the first really ended. Each
  `draw_rect` is now two halves from the bottom left corner, each from a fresh zero
  (`uvm2_draw_reset`). The SDK's calibration screen shows the same open corner on this console:
  its TAIL and negative-rate trims are what close a loop.
- **Columns.** The control legends and the options rows are two columns, each from its left
  edge (`draw_text_left`).

### Fourth console run (local/vracer-1211g.log)

- **No music on the mode screen.** The log's key-ons stop for good while the game still runs 60
  frames a second. 0xA1 is not only the select sound: it fades the music out (PC: key-ons fall
  to none within four seconds of it, and stay there; 0xA2 leaves the music alone). The game
  asks for 0x81 to start the music again when it comes back from its options; the cart now
  asks the same when it comes back from the race's choices or the records after an 0xA1.
- **Level cycling on opening the options.** `RAM_MENU_SCREEN` reads 0x23 32 frames before the
  game sets 0xFF1E48, which holds something else until then. The cart shows the stored level
  and passes no pad for the first 40 frames (`LIVE_OPT_READY`).

## Live menus, step two: the course screen

Behind the cart's course screen (Virtua Racing's and Free Run's) the game is on its own, for
its music and its cursor sound. The race itself still starts from the card's state file.
Measured on the PC, frames from reset, the mode screen up at 960:

- Two STARTs ten frames apart on the Virtua Racing or Free Run card: 0xA1, and 88 frames after
  the second `0xFFFFBC` reads 0x0D (the course screen) and the game asks for its music (0x81).
- Virtua Racing: the course is `0xFF1889`, 0 to 2, LEFT and RIGHT, no wrap (0xA2 on a move).
  Free Run: the course `0xFF1BD6`, the laps `0xFF1BD7`, the gearbox `0xFF1BD8`, and the line the
  cursor is on `0xFF1BDC` (DOWN). The cart follows the course only; its gearbox and laps make
  the cursor sound through `live_sfx`.
- B goes back: 0xA3, the mode screen 25 frames later, its music at 65.
- START starts the race about 370 frames later (`0xFFFFB9` = 1). Virtua Racing's screen also
  starts it by itself: `0xFF1000` is a clock in BCD seconds, 20 at the start, and the code at
  0x2D0C6 goes on when it is zero. The cart writes 0x20 there every frame. Free Run's screen
  has no clock.

The log has `VRCORE live course=on` and `course=off` when the game's screen comes and goes.

The title page and the controls page stay nine seconds, the credits five each.

