# Play Virtua Racing on the PC as vectors

This is the user's own ROM run live: the 68000 and the SVP are emulated, the
SVP's polygons become vector strokes, and the HUD is drawn over them.  Sound
and the Genesis picture are not part of this build.

## Setup

```sh
make -C engine host
tools/engine/setup_play.sh          # makes .venv/ and installs pygame-ce
.venv/bin/python tools/engine/vr_play.py
```

The ROM defaults to `$ROM`, then `~/ROMs/genesis/Virtua Racing (USA).md`.
The window is 768x672 (3x the 256x224 picture) and resizable.  The first ~30
seconds show `STARTING RACE  AUTOMATIC` (or `MANUAL`) while the game boots
through its menus; then the race starts at 60 emulated frames per second.
`--state FILE` skips those ~30 seconds when FILE already exists (see below).

## Race-start state files

`--state FILE` loads FILE when it exists and `vr_load_state()` accepts it
(wrong magic/version/size or another ROM is rejected), and the race starts at
once with `boot_frames` 0.  Otherwise the auto-start runs and, at race frame 0
before any race frame, the same 225,766-byte file is written.  It is the
layout in `docs/research/engine-state.md`; the console uses
`VRACER/RACEA.STA` / `VRACER/RACEM.STA` for the same bytes.  These files are
made from the user's ROM: never put them in git.  `vr_host --save-state` and
`vr_host --load-state` do the same without pygame.

## Controls

| PC keyboard | gamepad | Vectrex control | Game pad bit |
|---|---|---|---|
| Left / Right arrows | left stick left/right, d-pad | steer | pad LEFT / RIGHT |
| Up arrow | left stick up, d-pad up | gas | pad B |
| Down arrow | left stick down, d-pad down | brake | pad A |
| Z | face button 1 | button 1: shift down | pad UP |
| X | face button 2 | button 2: shift up | pad DOWN |
| C | face button 3 | button 3: change view | pad C |
| Enter | face button 4 | button 4: START (pause) | pad START |

Buttons 3+4 together cycle the polygon cutoff (0, 4, 16, 64; start 16).  The
gamepad's left-stick thresholds are `STICK_THRESHOLD` at the top of
`tools/engine/vr_play.py`; the d-pad is an alternative stick.  In manual mode
the gear number is shown bottom right, from work RAM `0xFF907D + 1`
(`docs/research/hud-ram.md`); automatic mode shows `AUTOMATIC` instead.

## Options

- `--manual` selects the manual gearbox at the course select (pad A is held
  with the confirming START); shift with buttons 1/2.
- `--skip` skips the SVP rasterizer and blitter from the race start on.  It is
  faster and shows fewer polygons; the 68000 then reads the framebuffer words
  those overlays no longer write, so the HUD drifts (`docs/research/engine-skip-effect.md`).
- `--rom PATH` picks another ROM file.
- `--cutoff N` starts at one of 0, 4, 16, 64.
- `--state FILE` loads a race-start state file if it exists, else writes one
  at the race start.
## Headless test mode

```sh
.venv/bin/python tools/engine/vr_play.py --manual --headless --frames 600 \
    --script local/script.txt --shot out.png
```

`--headless` opens no window.  The script has `FRAME BUTTONS` lines applied
from the race start; `UP DOWN LEFT RIGHT` are stick directions (up is gas),
`B1`..`B4` are the four buttons.  A line's buttons are asserted on its frame
and the next one, because the game's shift latch needs two controller reads (a
real button press lasts longer than 1/60 s).  The run prints one JSON object
with `race_started`, `boot_frames`, `scenes`, `strokes_last`, `speed_max` and
`gears_seen`, and writes the last frame as a PNG when `--shot` is given;
`--frames N` is 600 and `boot_frames` is 0 when `--state` loaded a file.

## What is not determined

- Whether a state file made by one ROM revision loads with another: the FNV
  hash identifies only the 2,097,152 ROM bytes, not the game version.
