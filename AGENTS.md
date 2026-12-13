# AGENTS.md — vertex-racing

Standing context for any agent (human or LLM) working in this repository.

## What this is

**vertex-racing** brings Virtua Racing (Sega Genesis, SVP chip) to the Vectrex through the UVMC2 cartridge (RP2350,
`.um2` programs). Nothing from the game is rewritten or shipped: the engine runs the game's own code from the user's
ROM file on the SD card (68000 emulated with Musashi, the SVP's geometry code on our own SSP1601 interpreter) and turns
the SVP's polygons into vector strokes. Design: `docs/superpowers/specs/2026-11-16-live-engine-design.md`.

Parts:
- **Research** (`docs/research/`, `tools/svp/`, `tools/snd/`, `tools/hud/`): what the SVP computes per frame, its
  overlays and packets, the 68000/SVP protocol, sound, HUD RAM addresses. Start at
  `docs/research/2026-11-14-svp-profile.md` and `2026-11-14-svp-pipeline.md`.
- **Replay demo** (`uvmc2/`, `tools/replay/`, `docs/replay-demo.md`): `vrreplay.um2` plays 150 recorded race scenes
  from `VRREPLAY/SCENES.BIN` on the card, with the v2 vector rules (hidden parts cut, back faces dropped, lines ordered
  by distance).
- **Live engine** (`engine/`, `tools/engine/`, plan `docs/superpowers/plans/2026-11-16-live-engine.md`): portable C,
  built for the PC first (`make -C engine host`), later as a `.um2`.

## ROM-derived material

`local/` is git-ignored and holds everything derived from the ROM: the ROM path itself lives outside the repo
(`~/ROMs/genesis/Virtua Racing (USA).md`, env `ROM`), and recordings, overlay dumps, listings, frames, RAM dumps,
scene files, `SCENES.BIN` and WAVs stay in `local/`. Never commit them and never compile them into a `.um2`.

## Licensing of third-party code

- UVMC2 SDK (`third_party/uvmc2-sdk`, Dani Ferrer, github.com/tullulah): no licence file yet, but the author intends
  MIT (his `vectrex-studio` has it). Keep his copyright notice with any of his code copied here, and say "intended
  MIT, no license file yet" wherever third-party code is listed.
- Musashi 68000 core (`third_party/musashi`, Karl Stenerud): MIT, notice in its readme; keep it.
- pico-sdk (`third_party/pico-sdk`): BSD-3-Clause.
- The SVP interpreter (`engine/svp/`) is our own, written from notaz's public `svpdoc.txt` (credit notaz and Tasco
  Deluxe, as the document asks).
- Genesis Plus GX (and PicoDrive) are under NON-COMMERCIAL licences. They are used only locally, as reference
  emulators for recording and comparing (`local/gpgx`, `tools/svp/*.patch`, `tools/svp/ref_replay/`). Nothing under
  `engine/` may derive from them or mention them; engine tasks must not open their sources.

## Build and check

```sh
make -C engine host                 # PC programs: engine/build/host/svp_replay, vr_host
make release                        # dist/vertex-racing-<version>.zip: shareable, no ROM, interpreter-only
make bundle ROM=... [CARD=...]      # local/bundle/...-full.zip: with the ROM and a card's recordings; never shared
make -C uvmc2 uvm2                  # vrreplay.um2 (needs uvmc2/local.mk, see uvmc2/local.mk.example)
python3 scripts/check_task.py N     # the gate of task N of a plan
```

Headless `.um2` test: `~/Development/github/hugonl31/Vectrex_EMU/core/vectrex_core
~/Development/github/hugonl31/Vectrex_EMU/system/bios.bin X.um2 SCRIPT OUTDIR` with `VT_UVM2_INTRO=0` and
`VT_UVM2_SD=<FAT image>` (see `scripts/check_replay_task.py`). Its frame statistics do not match SDK frames for `.um2`;
measure frame time on the console (USB log, `docs/replay-demo.md`).

## Working with dsh

(The public repository on GitHub is one commit per release and leaves out `docs/superpowers/`, `scripts/` and the
reference-emulator patches `tools/svp/*.patch` and `tools/snd/*.patch`; what this section and the capture tools say
about them applies to the private tree.)

Plans live in `docs/superpowers/plans/`; `scripts/run-task.sh N PLAN` gives task N to dsh and runs its gate. Tasks are
small, with numeric success criteria and an explicit fallback (blocked note in `docs/superpowers/blocked-task-N.md`).
Emulator work goes much faster with a reference to diff against (per-op traces, per-frame RAM): give dsh one up front.
Do not commit in this repository while a dsh task is running: `run-task.sh` treats any new commit as the task's.

## Conventions

- English (US) in code, comments and commits; commit messages have no attribution trailers.
- No `/tmp` for anything that must persist; use the repo, `local/`, or `~/.dsh/scratch`.
- Note when a constant is hardware-measured; beam and memory budgets matter on the UVMC2 (496 KB SRAM for the whole
  `.um2`, 8 MB PSRAM).
