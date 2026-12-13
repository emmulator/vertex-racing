# ymfm (vendored, unmodified)

Aaron Giles' Yamaha FM sound-chip emulator, BSD 3-Clause (see `LICENSE`).
Source: https://github.com/aaronsgiles/ymfm commit
81aec25ccbb98f4873a255f7551ac4dadac59b4a (2026-07-27). Only the files the
YM2612 (OPN2) needs are copied; nothing is changed.

Used on the PC only, by `tools/ym/ym_render` (task 95), to turn the
`vr_host --ym-log` register stream into a WAV. It is not linked into the
console builds.
