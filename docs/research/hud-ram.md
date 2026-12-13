# HUD speed, position and time: digit readings and work-RAM addresses

Measurement on the 600-frame Beginner race of the shared schedule
(`start_race()` then `race_frame(0..599)`). Data: `local/svp/frames600.npy`
and the new `local/hud/ram600.npy`; both are git-ignored ROM-derived data.
Tools: `tools/hud/ram_capture.py`, `tools/hud/hud_read.py`,
`tools/hud/hud_ram.py`.

## Reading the HUD digits

The HUD is one fixed bitmap font drawn in solid yellow `(238,238,0)`.
Comparing each frame on that colour mask ignores the dithered background.
The three digit fields are fixed 6x14-pixel cells:

| field | cells (y, x) | leading blank |
|---|---|---|
| position | (23,9), (23,17) | yes (1-9) |
| time | (31,121), (31,129) | no |
| speed | (185,9), (185,17), (185,25) | yes (<100) |

All 600 frames gave a confident reading for each quantity
(`frames_read` = 600 for speed, position and time). The cells cluster into
exactly 10 glyph classes. The countdown labels them: frame 103 reads 72, and
the two-digit countdown drops by 1 at each change of glyph pair, walking the
units digit through 4,3,2,1,0,9,8,7,6,5,4. The resulting runs are 74
(frames 0-27), 73 (28-87), 72 (88-147), 71 (148-207), 70 (208-267), 69
(268-327), 68 (328-387), 67 (388-447), 66 (448-507), 65 (508-567) and 64
(568-599). The other confirmed frames agree: 68 at frame 363 and 65 at
frame 563.

Readings over the 600 frames:

| quantity | min | max | distinct |
|---|---|---|---|
| speed | 59 | 232 | 99 |
| position | 5 | 12 | 8 |
| time | 64 | 74 | 11 |

The plan's spot values recur: speed 172 at frames 100-103, 121 at 40-43 and
360-365, 99 at 16-19 and 560-563; position 7 at 60-64, 10 first at frame 312,
and 12 at the end.

## RAM capture

`ram_capture.py` reads `RETRO_MEMORY_SYSTEM_RAM` (id 2) through the libretro
API: 65536 bytes at 0xFF0000. Genesis Plus GX stores each 16-bit word
byte-swapped on a little-endian host (`READ_BYTE(BASE,ADDR) = BASE[ADDR^1]`
in its `core/macros.h`), so the script swaps adjacent bytes back and saves
the array in the 68000's own byte order (600x65536 uint8). Frame 599's
captured picture equals `frames600.npy[599]` exactly.

## Searching the RAM

Every address 0xFF0000-0xFFFFFF (two-byte encodings up to 0xFFFFFE) was
searched as u8, u16 big-endian, 1-byte BCD and 2-byte BCD, at lags 0..8.
Lag L compares picture frame k with RAM frame k-L (RAM leading the picture);
the denominator is the number of confident readings with k>=L. The test is
exact equality, with no tolerance.

| quantity | best address | encoding | lag | matches / compared | match_fraction |
|---|---|---|---|---|---|
| speed | 0xFF9005 | u8 | 6 | 594/594 | 1.0000 |
| position | 0xFF9029 | u8 | 6 | 594/594 | 1.0000 |
| time | 0xFFD055 | u8 | 2 | 598/598 | 1.0000 |

All three best candidates match at 1.0000. Notes on the candidates:

- The u16_be candidate at 0xFF9004, 0xFF9028 or 0xFFD054 is the same
  zero-extended 16-bit word as the u8 best. The displayed values are below
  256 in this capture, so the byte and word reads cannot be distinguished.
- Position has further byte copies at 0xFFD304 and 0xFFD30C (u8), each
  594/594 at lag 6, with u16_be mirrors at the preceding address.
- The next speed candidates are the same byte at lag 7 (0.7673) and lag 5
  (0.7664); the next time candidates are lag 1 (0.9833) and lag 3 (0.9832).
  These are lag sensitivity of the same address, not independent locations.
- No best match is below 0.9. For speed and time no address outside the top
  five reaches 0.9; for position a sixth perfect copy, 0xFFD30B (u16_be,
  594/594 at lag 6), is omitted from the top five by the tie-break.

## Boot RAM capture

`tools/engine/boot_ram_capture.py` replays `start_race()` one frame at a time
(700 + 10 x (55 + 5) + 400 + 120 = 1,820 frames), reads the same 64 KB
`RETRO_MEMORY_SYSTEM_RAM` after every frame with the same adjacent-byte swap
as `ram_capture.py`, and writes `local/engine/boot_ram.bin` as 1,820 x 65,536
raw bytes (no header), printing `{"frames": 1820, "bytes": 119275520}`. Two
runs are byte-identical.

`tools/engine/compare_boot.py OURS [--ref ...] [--ignore ADDR-ADDR]` compares
frame by frame, reporting `frames_compared`, `equal_frames` and, for the first
differing frame, up to 16 addresses with our and reference byte values
(`first_difference` null when all match); `--selftest` checks the cases. This is
task 30's reference for the first boot frame where `vr_host`'s RAM leaves GPGX.

## Gear in RAM
The manual gearbox is chosen at the course select by holding pad A with the
confirming START; work-RAM `0xFFD87A` is then 1 (0 with automatic).  The gear
index is `0xFF907D`: 0 is 1st gear through 6 for 7th, and the game displays
value + 1.  A shift-up (pad DOWN held two frames) increments it; in automatic
mode the byte follows the automatic 0..4 choice.  Measured with GPGX
(`local/engine/t35/ram_manual10_ref.npy`): shifts at race frames 150, 250 and
350 gave `0x907D` = 0, 1, 2 and then 3.

## What is not determined

- Which of the position copies (0xFF9029, 0xFFD304, 0xFFD30C) is the HUD's
  source or the engine's canonical variable; the measurement only shows that
  all three carry the displayed number.
- Whether the engine stores these quantities as bytes or as 16-bit words.
  Both reads match exactly because the values fit in a byte in this capture.
- Why speed and position lead the picture by 6 frames and time by 2 frames.
  This could be a display pipeline, a smoothing/update delay, or a capture
  timing effect; it is not resolved here.
- The engine meaning of the addresses and units (for example whether
  0xFF9005 is an internal speed or a display copy). Only exact equality with
  the displayed integer is measured.
- Whether the same addresses hold these HUD values on other courses, other
  race states, or a different input schedule. Only this 600-frame run was
  measured.
- The glyph bitmaps themselves are ROM-derived and are not included.

## Engine speed and the cars' places (2026-11-28)
Found on the PC build with per-frame RAM dumps, write watchpoints and scripted
driving (manual and automatic gearbox, Beginner course, and a second course
with the player standing).  All values are big-endian.

| value | address | notes |
|---|---|---|
| engine speed, master | `0xFF9076` u16 | 0..17,000 (the game clamps at 17,000); steps in the same frame as the gear |
| engine speed, smoothed | `0xFF9080` u16 | follows the master by at most 1,024 a tick; the game's own dial reads this one, over 6,000..17,000 |
| speed | `0xFF9004` u16 | km/h; the low byte alone wraps above 255 (303 was reached) |
| gear index | `0xFF907D` | 0..6 in both gearboxes |

Engine speed per km/h by gear index 0..6: 188.6, 125.5, 93.7, 75.3, 62.3,
53.5, 45.25.  The automatic gearbox shifts up above 15,000 and down below
7,500, 9,375, 10,500, 11,250, 11,786 and 12,188 for gear index 1..6.  At a
standing start the engine speed follows the throttle, not the speed.

The cars are 16 records of 0x100 bytes from `0xFF9000`; record 0 is the
player.  In each record:

| offset | format | meaning |
|---|---|---|
| +0x22 | u16 | segment index along the lap (0..124 on Beginner, 0..164 on the second course) |
| +0x2A (rivals), +0x2C (player) | s16 | lap counter; -1 for cars that start behind the line |
| +0x28 | u16 | rank 1..16 (the player's low byte is the HUD's position, `0xFF9029`) |
| +0x2E, +0x32 | s16 | world X and Z, the same units for every car |

The game ranks by `(lap << 8) + segment` and breaks ties by world X or Z.
Reproducing that gives the player's position byte in 99.2-100% of frames of
five recordings (1,300 to 6,000 frames each); without the tie rule only
74-97%.  Beginner's world bounding box is X -3,136..5,288, Z -11,360..9,384.

The game's own screen has a dial for the engine speed and a small local map
around the player (not a whole-course view).

Not determined: the meaning of record offsets +0x1C, +0x1E and +0x30; whether
the rivals' records carry engine speed and gear at the player's offsets; the
second course's name; whether the game's map dots are sprites.

The cart draws the smoothed engine speed as a bar under the HUD text:
6,000..17,000 across the bar, a tick at 15,000 and one at 17,000, and the bar
drawn twice (brighter) from 15,000 on.

## The course outline in the ROM (2026-11-28)
Each car record has, at +0x18 (u32), a pointer to the line that car follows:
a ROM table with one 8-byte record for each segment of the lap, four s16
(world X, world Z and two more values, not determined), followed by the
table's first 16 records again.  The player's pointer is the course's centre
line: `0x75BDC` on Beginner (125 segments), `0xB2166` on the second course
(165) and `0x1C0170` on the third (166, from the ROM only, not seen running).
The three course descriptors are 0x48 bytes each from ROM `0x35250`; the
line pointers are at +0x3C, +0x40 and +0x44 in each.  The rivals use two or
three lines a course (Beginner: `0x75BDC`, `0x76044`, `0x764AC`, `0x76914`).

The cart reads the player's line once a race for its course map, finds the
lap length from where the table repeats, and scales the outline's bounding
box into the map's area, so the whole course shows from the first frame.
