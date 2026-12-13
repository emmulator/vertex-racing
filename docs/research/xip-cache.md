# PSRAM XIP cache misses on the console (task 64)
Measuring only.  The default 150 MHz build reads `XIP_CTR_HIT`/`XIP_CTR_ACC`
once a second and reports `xip=` in `VRCORE mem`; `make all ROM=...
XIP_PROFILE=1` adds one `VRCORE xip` line a second with the accesses per
emulated frame and hit percentage inside `m68k_execute`, `svp_dsp_run`,
`vec_convert` and `else`, plus one start-up microbenchmark.  The counters are
global to the XIP block and `XIP_CTR_ACC` includes noncacheable accesses (the
uncached PSRAM alias), so a phase's hit percentage is a lower bound on its
cached-read hit rate.

## Emulator run (Vectrex_EMU, 150 MHz, `run 3000`, race-start state)
| build | `VRCORE mem` | `VRCORE xip` |
|---|---|---|
| default | `rom=1 romerr=0 qmi=0x601e4102 code=1 xip=0` | none |
| `XIP_PROFILE=1` | same, `xip=0` | `m68k=0/0% svp=0/0% vec=0/0% else=0/0%` |
Vectrex_EMU implements only XIP_CTRL offset 0, so `XIP_CTR_HIT`/`ACC` read 0
on every line and the phase counters and `xip=` are 0.  The start-up bench
reports `hit_ns=33 miss_ns=33 src=0 acc=0 hit=0%`: with no cache model the
two walks cost the same, and `src=0` says the ns figures are loop-count means,
not counter-derived hit/miss costs.  **The hardware run is pending.**

## Expected traffic (host profile, 600 race frames)

| phase | XIP-window accesses/frame | how |
|---|---:|---|
| 68000 dispatch + cycle tables | 9,811 | 4,905.6 instructions x 2 |
| 68000 ROM instruction/data | 6,971 | memory callbacks |
| SVP ROM | 3,933 | 1,773 fetches + 2,160 data reads |
| SVP DRAM (uncached) | 7,199 | 2,791 reads + 4,408 writes |
| `vec_convert` | not measured | polygons through the cached window |
The hardware profile gives hits per phase and the bench gives `miss_ns`;
`miss cost/frame = (accesses/frame - hits/frame) * miss_ns / 1e6` ms.  Until
then the per-phase costs are pending.  The 68000 table and ROM rows are upper
bounds (every read could miss), not counter measurements.

Biggest miss source: the 68000's opcode-indexed Musashi tables, up to 9,811
scattered reads/frame from a 576 KB working set against the 16 KB cache,
ahead of the 68000's 6,971 ROM reads/frame and the SVP's 3,933 ROM reads/frame.

## Candidate fixes and estimates

| candidate | estimate |
|---|---|
| (a) SRAM dispatch table for the race's opcodes | 240 handlers ran; 138 cover 99.0%.  A small SRAM hash in front of the tables removes up to 9,811 XIP reads/frame (the two table reads per instruction). |
| (b) cycle tables merged into the dispatch entries | removes one of the two reads: up to 4,906 XIP reads/frame. |
| (c) the ROM's hot words in SRAM | up to 6,971 ROM reads/frame become SRAM reads; the hot subset is smaller. |
| (d) anything else the numbers show | SVP DRAM is 7,199 uncached accesses/frame, not cache misses; moving it to SRAM cuts QMI time but saves no XIP misses.  The converter's polygon reads are the remaining cacheable stream and the hardware `vec=` count must size them. |

All savings are `reads/frame * miss_ns / 1e6` ms/frame; the hardware
`miss_ns` is the missing factor.  The estimates are traffic bounds, not
measured after a change.

## What is not determined

- The hardware hit/miss counts and the real `miss_ns`; only the emulator was
  run, and it has no XIP cache model.
- The per-phase miss cost: it needs the hardware profile's hits and the bench.
- Whether the 68000's hot table lines survive in the 16 KB cache; the traffic
  bound assumes they do not.
- The converter's XIP access count and the SVP's share of cache misses.
