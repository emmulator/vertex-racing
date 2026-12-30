# Vertex Racing

Virtua Racing (Sega Genesis / Mega Drive, the SVP cartridge) on a Vectrex, through the
[UVMC2](https://github.com/tullulah/uvmc2-sdk) cartridge.

The engine runs the game's own code from **your** ROM file on the SD card (the 68000 emulated, the SVP chip's 3D code
on our own interpreter, the Z80 and FM chip for sound) and draws the SVP's polygons as vectors. No game data is in
this repository or in its releases; you supply the ROM.

<p>
  <img src="docs/images/vr-road.jpg" alt="The road between the hills, on a Vectrex" width="32%">
  <img src="docs/images/vr-checkpoint.jpg" alt="A checkpoint" width="32%">
  <img src="docs/images/vr-ferris-wheel.jpg" alt="The Ferris wheel" width="32%">
</p>

- ROM: Virtua Racing (USA), 2 MB. It is the only version this was made and tested with. (2,097,152 bytes, CRC-32 `7E1A324A`,
  SHA-1 `ff969ae53120cc4e7cb1a8a7e47458f2eb8a2165`.)
- Sound comes from the UVMC2's audio jack only, not from the Vectrex speaker.
- The version is `VR_VERSION` in `uvmc2/vracer/src/version.h`.

## Two ways to get it

| | Release package | Your own build |
|---|---|---|
| What | `vertex-racing-<version>.zip` from the releases page | `make bundle ROM=...` on your PC |
| Needs | only your ROM | your ROM and the tools below |
| Speed | slow: the SVP's code is interpreted | **full speed**: the SVP's code is translated when you build |
| May be shared | yes | no: it contains code made from the ROM |

The translation that makes the game run at full speed is made from the ROM, so it cannot be given out. For the game
as it is meant to play, build it yourself.

### The release package

Copy `vertex-racing-<version>.uvp` (a Universal Vectrex Package, the UVMC2 SDK's one-file format) to the root of the
UVMC2's SD card and start the UVMC2 SDK's installer (`installer.um2`) from the cartridge's menu: the cartridge does not
install packages by itself. Then copy your ROM to the card as `vertex-racing/VR.MD`. The zip also has the same files loose
in `card/`, to copy by hand, which needs no installer. The package's `README.txt` has the details.

## Building your own

Tested on Linux (Fedora, x86-64). Other systems with the same tools should work but have not been tried.

### 1. Tools

| Tool | Version used | For |
|---|---|---|
| Arm GNU Toolchain (`arm-none-eabi-gcc`, `-size`, `-objcopy`) | 15.2.rel1 | the cartridge program |
| Rust through `rustup` (`cargo`) | any; `rustup` installs the pinned 1.91.1 and the `thumbv8m.main-none-eabi` target on first use | the SDK's drawing layer |
| CMake | 3.13 or newer (4.5 used) | the pico-sdk build |
| A C compiler for the PC (`cc`), `make` | GCC 16 | the build-time translator |
| Python 3 | 3.x, standard library only | build scripts |
| `git`, `zip`, `sed`, `awk`, `strings` | | fetching, packing |

The Arm toolchain is at <https://developer.arm.com/downloads/-/arm-gnu-toolchain-downloads> (the `arm-none-eabi`
one); `rustup` at <https://rustup.rs>.

### 2. The source and its submodules

```sh
git clone https://github.com/emmulator/vertex-racing.git
cd vertex-racing
git submodule update --init
```

The submodules are the UVMC2 SDK (v1.5.1 and the four commits after it, ac6eb94), the Raspberry Pi pico-sdk (2.2.0, and it must be that version) and the
Musashi 68000 emulator. `--recursive` is not needed.

### 3. Tool paths (only if the tools are not on your PATH)

```sh
cp uvmc2/local.mk.example uvmc2/local.mk     # then edit the paths in it
```

`make -C uvmc2/vracer sdk-check` says which tool is missing, or prints the SDK versions when all are found.

### 4. Build

```sh
make bundle ROM="/path/to/Virtua Racing (USA).md"
```

This translates the ROM's SVP code, builds the program with it, and packs everything the card needs into one
file, a Universal Vectrex Package:

```
local/bundle/vertex-racing-<version>-full.uvp
    uvmc2/vertex-racing.um2                 the program
    gamedata/vertex-racing/CODE300.DAT      its code file
    gamedata/vertex-racing/VR.MD            your ROM
    gamedata/vertex-racing/NOTICES.TXT      the licence notices
```

It holds your ROM and code made from it: keep it to yourself. The first build takes a minute or so; most of it is
the Rust drawing layer.

### 5. Onto the card

Copy the `.uvp` to the root of the UVMC2's SD card and start the UVMC2 SDK's installer (`installer.um2`, built from
`third_party/uvmc2-sdk/tools/installer`) from the cartridge's menu; it puts the files in place. The cartridge's own
menu does not install packages. A `.uvp` is a plain zip, so it can also be unpacked by hand: `uvmc2/vertex-racing.um2` to the root of the
card and what is in `gamedata/` to the root as well (`vertex-racing/...`). `vertex-racing.um2` and
`vertex-racing/CODE300.DAT` belong together: always install both.

### 6. First run

The game makes a few files of its own in `vertex-racing/` the first time they are needed:

- the demo, recorded the first time it plays ("RECORDING DEMO"; let it run to the end, about three minutes). While
  it records, the SEGA logo and the ranking are shown in a plainer form; played back they are complete.
- the mode screen, once;
- your records, `SCORES.DAT`.

A race starts from a snapshot of the game on the starting grid, one for each course, gearbox and level (and each
Free Run lap count). `make bundle` makes all 42 of them from your ROM on the PC (`tools/engine/make_states.sh`,
about 20 seconds), so no race has to stop for "STARTING RACE, FIRST TIME, PLEASE WAIT". A package without them,
such as the release `.uvp`, makes each one on the cartridge the first time you race it.

To carry the game's own files to another card, or keep them through a rebuild, give the card to the bundle:

```sh
make bundle ROM="/path/to/rom.md" CARD=/run/media/you/UVMC2
```

It adds the card's demo recording, states and records to the package; a state from the card is used in place of
the one made on the PC. After a new build, delete a file the game
complains about and it is made again.

### Other targets

```sh
make release                 # dist/vertex-racing-<version>.zip: the shareable .uvp and card files, no ROM, interpreter only
make vracer ROM=...          # the program alone: uvmc2/vracer/build_uvm2/vertex-racing.um2 and CODE300.DAT
make host                    # the engine's PC programs (engine/build/host/)
```

## Controls

| | |
|---|---|
| Stick left / right | steer |
| Stick up / down | gas / brake |
| Button 1 / 2 | shift down / up (manual gearbox) |
| Button 3 | view |
| Button 4 | pause |
| Buttons 1 + 2 held | leave the race |

In the menus button 4 chooses and button 1 goes back. Hold buttons 2 + 3 before the game is started, and keep them held until it
appears, for the UVMC2's screen calibration (the game looks once, as it starts).

For a printed overlay, the last four pages of that screen (STAGE W, H, X, Y) stretch and move this game's picture
alone until it sits under the sheet: width and height in thousandths, the offset in screen units. While one of them is
chosen the screen shows where the game draws: the edge of its field, the HUD's readouts as boxes, the engine-speed
bar with its marks, the line where the race's picture begins, and the player's car (its rear tyres, body and wing)
as it sits on a straight in the view the race starts in. They are kept on
the card with the controls (`.conf/VRACER.CFG`) and leave other games as they are.

To change the controls, choose CONTROLS, the last row of the game's OPTIONS screen, with button 4. It lists the
race's six (shift down, shift up, view, pause, gas, brake), each with the button or stick end it is on. Pick a line
with the stick; a button pressed there is given to that control, and the stick sideways steps it through the six
inputs. The control that had the input takes the old one in exchange, so gas and brake on buttons 1 and 2 put the
gearbox on the stick. DEFAULTS puts them back; BACK returns to the options. The choice is kept on the card
(`.conf/VRACER.CFG`) and applies to the race only: the menus stay on the buttons as printed, and leaving a race stays
on buttons 1 + 2 held, whatever is on them.

The OPTIONS screen also has a HUD row under LEVEL, with three settings. MINIMAL is the speed, the time left, the
place, the gear and the engine-speed bar, with a finished lap's time shown for four seconds at the right of the second row. MEDIUM adds the lap's
running time in the upper right corner, shows the finished lap's time under it for those four seconds, and marks
14,000 on the engine-speed bar (where the game's dial turns yellow; the longer tick at 15,000 is where it turns
red). FULL also names the speed and the time (SPD, TIME). Every readout keeps one place at all three levels,
whatever its value, so a printed overlay fits them all. Everything in the HUD is drawn before the scenery and
takes its share of the picture's 26,400 bus cycles: the lap clock about 1,400, a letter about 200. The choice is
kept on the card (`vertex-racing/HUD.DAT`). The cart's log (`tools/vrlog.sh`) carries `hud=` (0, 1, 2) and
`lapcyc=`, the lap times' cycles, on its `VRCORE cut` line.

## What is where

- `engine/` — the engine in portable C: the Genesis machine, the SVP interpreter and translator, sound, the vector
  converter. It builds for the PC too.
- `uvmc2/vracer/` — the cartridge program (`vertex-racing.um2`).
- `uvmc2/` — `vrreplay.um2`, an earlier replay demo of recorded race scenes (`docs/replay-demo.md`).
- `docs/research/` — what the SVP does per frame, the 68000/SVP protocol, sound, menus, the attract mode.
- `tools/` — the translator and measuring tools.

[AGENTS.md](AGENTS.md) has the working notes for contributors.

## Credits

Vectorized by John Emmer, with Claude and DeepSeek.

- UVMC2 cartridge, SDK and kit: Dani Ferrer, <https://github.com/tullulah> (MIT)
- Musashi 68000 emulator: Karl Stenerud (MIT)
- Z80 emulator: Nicolas Allemand (MIT)
- FM arithmetic from ymfm: Aaron Giles (BSD 3-Clause)
- pico-sdk: Raspberry Pi (BSD 3-Clause)
- The SVP was documented by notaz (Gražvydas Ignotas, `svpdoc.txt`), who credits Tasco Deluxe for the first work on
  it. The SVP interpreter here was written from that document.

Virtua Racing is © 1994 SEGA. This project is not affiliated with or endorsed by SEGA.

## License

Vertex Racing's own code is under the **GNU General Public License, version 3** ([`LICENSE`](LICENSE)).
Copyright 2026 John Emmer. Third-party code keeps its own terms: the UVMC2 SDK and Musashi (MIT), the Z80 emulator in
`engine/z80/` (MIT), ymfm in `engine/ymfm/` (BSD 3-Clause) and the pico-sdk (BSD 3-Clause); every release carries
their notices in `NOTICES.txt`. The source of every release is at <https://github.com/emmulator/vertex-racing>,
tagged with its version.
