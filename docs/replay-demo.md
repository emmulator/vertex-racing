# Replay demo: the UVMC2 player

`uvmc2/build_uvm2/vrreplay.um2` plays the captured Virtua Racing race from
`VRREPLAY/SCENES.BIN` on a UVMC2. The scene file is ROM-derived: it lives only in
`local/replay/` and on the SD card, never in git and never inside the `.um2`.

## Build
The player builds against UVMC2 SDK v1.4.14 and pico-sdk 2.2.0 (the
`third_party/uvmc2-sdk` and `third_party/pico-sdk` submodules; do not run
`git submodule update --recursive`):

```sh
cp uvmc2/local.mk.example uvmc2/local.mk && make -C uvmc2 uvm2
```

`uvmc2/local.mk` is git-ignored. The Makefile defaults `UVMC2_SDK` and
`PICO_SDK_PATH` to the submodules and writes `uvmc2/build_uvm2/vrreplay.um2`
with `UVM2_HZ=50`, `UVM2_CMD_CAPACITY=12288`, `UVM2_USB_MONITOR=1` (about 2 KB).
SDK v1.4.8-v1.4.14's OPTIONS screen, intro card and picture fit do not appear
(no `UVM2_SETTING_OPTIONS`/`uvm2_view_field`); `UVM2_INTRO=0` keeps the ~36 KB
jingle out, and v1.4.12's fixed refresh leaves playback clock-paced.

## The scene file
`VRREPLAY/SCENES.BIN` is 607,972 bytes. The player reads it into PSRAM in 64 KiB
slices and checks the `VRS1` magic, 150 scenes, the four thresholds and offsets.
The monitor owns PSRAM from `0x117C0000`; the data starts at the base, so
`VRS_PSRAM_MAX` is `0x7C0000`, and PSRAM comes up only when the SDK has not.

## Playback
Scene k is race frames 4k..4k+3, so it starts at k*4/60 s and the 150 scenes loop
every 10 s. Scenes advance by elapsed time from `uvm2_now_us()`, or by 50 Hz
frames when it returns 0. Each polyline is one chain: the first point is the
blanked move, the rest are strokes, chained end to start, so it costs one jump.
Pixels map as `x = (px - 128) * 126`, `y = (112 - py) * 126`, putting the
256-pixel width at 32256 (VPy's +/-16129) with the 256:224 aspect.

## Controls
| Input | Action |
| --- | --- |
| Button 1 | next smaller cutoff |
| Button 2 | next larger cutoff |
| Button 3 | pause / play; the race clock stops and resumes on the same scene |
| Button 4 | both info lines on / off (starts on) |
| Joystick left / right | one scene back / forward, paused only |

The cutoffs are 0, 4, 16, 64 px² and playback starts at 16. Button 4 toggles two
size-6 info lines, `CUT 16  21 MS` (cutoff, 16-frame mean frame time) and
`SCENE 044  STROKES 291` (scene, stroke count).

## Measuring on the console
Copy `third_party/uvmc2-sdk/uvm2-sdk/prebuilt/MONITOR.BIN` to the card root and connect the cartridge's USB port to the PC.

`uvmc2.py log` prints the player's `vpy_log` text as it runs. `deploy` writes the
build and `MONITOR.BIN` to the card and starts it; it needs picotool (one is built
at `~/Development/gitlocal/uvmc2-menu/build_uvm2/pico/_deps/picotool-build/picotool`):

```sh
python3 third_party/uvmc2-sdk/tools/uvmc2.py deploy uvmc2/build_uvm2/vrreplay.um2
```

## Frame-time statistics
Once a second while the race is playing (not loading, not paused) the player logs:

```text
VRSTAT cut=16 scene=25 strokes=301 ms_avg=28 ms_max=31 frames=36
```

That is the cutoff, the scene and its stroke count, the mean and longest frame
time in whole ms over that second, and the frame count. A cutoff change, a
pause/resume, or the start of playback opens a new second; loading and paused
frames are not counted.

To collect a run: deploy, log to a file, change cutoff at a scene-0 wrap (once per 10 s loop), then Ctrl-C:

```sh
python3 third_party/uvmc2-sdk/tools/uvmc2.py log | tee local/replay/usb.log
python3 tools/replay/log_stats.py < local/replay/usb.log
```

`log_stats.py` ignores other lines and prints one row per cutoff: VRSTAT seconds,
the mean of the per-second `ms_avg` values, the worst `ms_max`, and refresh Hz
(1000 / mean ms). Below it, each cutoff lists its five slowest scenes by mean
`ms_avg` (a scene can recur over several loops; its seconds are averaged).
`python3 tools/replay/log_stats.py --selftest` checks the parser and table.

The SDK pads a frame that fits the 50 Hz period, so a fitting scene logs 20 ms and
50 Hz. A mean above 20 ms means the drawing overran: the frame took its actual
draw time, the lock was lost, and the refresh is 1000 / ms. Thus 25 ms is 40 Hz:
5 ms (25%) over the 20 ms frame and 10 frames/s short of 50. The vector budget's
floor is about 33 Hz (30 ms), so 25 ms is within it but visibly below 50 Hz.

## Headless check
Use `VT_UVM2_INTRO=0`; without it the BIOS intro runs for roughly 550 frames, so
`run 150` is still the intro, not the player.

```sh
IMG=local/replay/sd.img
mformat -C -F -i "$IMG" -T 131072 :: && mmd -i "$IMG" ::/VRREPLAY
mcopy -i "$IMG" local/replay/SCENES.BIN ::/VRREPLAY/
VT=~/Development/github/hugonl31/Vectrex_EMU/core/vectrex_core
BIOS=~/Development/github/hugonl31/Vectrex_EMU/system/bios.bin
VT_UVM2_INTRO=0 VT_UVM2_SD="$IMG" "$VT" "$BIOS" \
  uvmc2/build_uvm2/vrreplay.um2 local/replay/t24/s.txt local/replay/t24
```

The gate pauses after 150 frames and shoots at cutoffs 16, 64 and 4:
4,668 / 3,057 / 5,731 vectors (4 > 16 > 64), `crashed=0`. The emulator counts
beam ramps: the SDK splits deltas longer than ~127 units, so the 301.0533-
stroke mean at 16 becomes 4,668 ramps, 15.51 per stroke. Without an SD card
(`run 120`) it draws the error message, reports 1,099 vectors and `crashed=0`.
It cannot read the USB log, so it cannot show VRSTAT lines.

## What is not determined
- Whether 4,668 ramps at cutoff 16 fit a 50 Hz frame on a real tube without
  visible dimming or flicker; the emulator reports no overrun but does not model
  brightness.
- Whether `UVM2_CMD_CAPACITY=12288` is enough for cutoff 0 with the two size-6 info lines; the headless shots do not check the SDK's drop count.
- How closely the emulator's clock, ramp count and scaling match a real UVMC2.
- Whether the VRSTAT lines reach `uvmc2.py log` on the actual cartridge: this
  session ran the emulator only, not the console and its USB port.
