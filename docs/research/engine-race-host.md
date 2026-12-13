# Genesis/SVP host on the PC: the race runs from the ROM

`engine/build/host/vr_host ROM [--skip] [--ram FILE] [--boot-ram FILE]` boots
Virtua Racing from the user's big-endian ROM, replays `tools/svp/race.py`'s
schedule (700 idle; ten 55+5 START presses; 400 idle; 120 B; 600 race frames
with the same LEFT/RIGHT pattern), and saves 64 KB work-RAM snapshots.  The
SVP is our own interpreter (`engine/svp`) at full work; `--skip` is accepted
for parity with `svp_replay` but is not used for these numbers.

Musashi is `github.com/kstenerud/Musashi` at master commit
`313ebf1bd9f4d0d93341eb5ce21fd8a119e9dbdd` (MIT, see its `readme.txt`).  Its
`m68kmake` generates `engine/build/m68k/m68kops.[ch]` at build time; our
configuration is `engine/m68k/m68kconf.h`.

## What the machine stubs do

- **68000/bus**: Musashi 68000; ROM read-only at 0x000000; 64 KB work RAM at
  0xFF0000 and 0xE00000; Z80 RAM at 0xA00000; SVP DRAM window
  0x300000-0x31FFFF shared word-for-word with `svp_dsp_t`; SVP ports
  0xA15000-0xA1500F through `svp_dsp_m68k_read/write`.  Port registers are
  16-bit; 0xA15006 pauses the DSP for 0x0A.  The 0x390000 cell-arrange window
  returns 0.  Unknown accesses are logged once and return 0; none occurred in
  the run.
- **VDP**: data-port writes are ignored (no picture); control-port writes
  decode register 0's H-interrupt enable; status reports only the vertical
  blank bit (0x08); DMA completes at once.  YM2612/PSG writes are silent.
- **Interrupts**: level 6 at line 224 (held until acknowledged) and level 4
  at the calibrated HInt cadence.  Musashi's acknowledge callback clears the
  pending level.
- **Controller**: port 1 is a 3-button pad on the TH protocol.  TH high
  returns directions plus B/C; TH low returns Up/Down and A/START; from the
  second TH-low phase the pad shifts out zero ID bits.  Port 2 is empty,
  port 3 has nothing; 0xA10001 returns version 0x00 (USA/NTSC).  The game's
  controller-detect routine needs the ID phases: without them it stores
  0x00 in `$D87C` instead of GPGX's 0x03 (both ports detected).
- **Z80**: bus request/reset are granted at once and the 8 KB Z80 RAM is plain
  memory.  No Z80 CPU is run; this schedule never waits on a Z80 answer.

The schedule's `vr_host` JSON (one measured run):

```json
{"boot_frames": 1820, "host_seconds": 3.0835, "scenes_in_race": 150}
```

150 scenes is inside the expected 140-160.  A second run changes only
`host_seconds`; 2420 emulated frames / 3.0835 s = **784.8 frames/s**.

## Timing choices (all calibrated against the recordings)

| choice | value | reason |
|---|---|---|
| line | 262 x 3,420 master clocks | NTSC frame; 68000 = master/7 |
| frame boundary | line 225 -> line 224 | GPGX's captured RAM is just after the VBlank handler resets `$D864`, which is what the boot-RAM reference shows |
| HInt cadence | every 5 lines | matches GPGX's `$D864` countdown and gives the 4-frame command-2 rhythm of the 150-scene race |
| CPU start | first frame held | GPGX's work RAM is still zero for frames 0-2; one held frame puts the first writes on frame 3 |
| SVP ops/line | 744 | `ceil(194,814/262)` from `local/svp/pm_ops.json` (600 frames; mean 145,885.5, max 194,814).  A fixed budget that fits the largest recorded frame; scenes that need less wait |
| pad latency | 4 frames | our menu/boot state machine runs a few frames ahead of GPGX at the same schedule frame; delaying what the pad port reports aligns the race clock |

The pad latency is a calibration, not a pad-hardware detail; see the last
section.  The frame-boundary and HInt constants were chosen by comparing
`local/engine/boot_ram.bin` (1820 frames) and the race HUD, not by copying a
core.  The boot dump is close but not byte-identical: 8/1820 frames match;
the first difference is frame 7 in stack scratch (`0xFFFA`, `0xFFFB`,
`0xFFFF`).  The game still takes the title/menu path and reaches the race.

## Race comparison

`vr_host ROM --ram R` writes 600 x 65,536 bytes; `compare_race.py` compares it
with `local/hud/ram600.npy` (same schedule, GPGX) using speed u16 BE at
0xFF9004, position u8 at 0xFF9029 and time u8 at 0xFFD055:

```json
{"first_ram_difference": {"address": "0xD8D5", "frame": 0}, "position_equal_fraction": 0.99, "ram_equal_frames": 0, "speed_mae": 0.0, "time_equal_fraction": 1.0}
```

Speed is exact on all 600 frames, time is exact, position differs on six
single frames (0.99).  Whole-RAM equality is not achieved: the first differing
byte is `$D8D5` (a game flag) at race frame 0, so `ram_equal_frames` is 0.
The SVP replay remains `match 150/150`.

## What the game needed that the plan did not list

- The controller ID phases (not just buttons): the boot check writes `$D87C`.
- A frame boundary just after VBlank and a specific HInt cadence; the VDP is
  otherwise a stub.
- A four-frame pad-report delay to compensate for our faster menu state
  machine.
- Z80 RAM plus instant bus/reset grant; no Z80 CPU or sound handshake.
- The SVP command counter must key on the full 16-bit write of value 2 to
  0x30FE08, not on any byte write.

## What is not determined

- Why our 68000/menu state machine runs about four frames ahead of GPGX under
  the same schedule (Musashi-versus-GPGX instruction timing, or the VBlank
  phase); the four-frame pad delay compensates for it but is not a root fix.
- Why boot work RAM still differs in a few stack/scratch bytes and `$D8D5`;
  full byte equality was not reached, and only the race HUD was required.
- The earlier command-9 attract/demo deadlock is not exercised once the menu
  path is taken; what command 9 expects, and whether our SVP would complete
  it, is still unknown.
- Exact VDP timing beyond the interrupt enables: register 10's HInt counter,
  DMA timing and the other status bits are not modelled.
- Z80/sound behaviour: the game loads Z80 RAM, but this schedule never needs
  a Z80 answer, so no sound CPU is emulated.
