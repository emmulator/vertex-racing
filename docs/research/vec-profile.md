# Where the vector converter's time goes

`vec_convert` is instrumented only with `-DVEC_PROFILE` (`vec_prof_t`, a clock
set by `vec_profile_set_clock`, per-phase microseconds and work counts in
`engine/vector/vec.h`).  The default build has none of it; `vec_check` and
`vec_check_prof` write byte-identical OUT files (`cmp`), and the default `.um2`
build keeps `UVM2_CMD_CAPACITY=4600`.

## Method

Host: `vec_check_prof POLYS.vrp OUT.bin`, cutoff 16, 150 scenes/calls; the JSON
profile is summed over the 150 calls (means below are /150).  Console: `make -C
uvmc2/vracer all VEC_PROFILE=1` (150 MHz, capacity 4,400), Vectrex_EMU with the
ROM and `VRACER/RACEA.STA`, `run 3000`, 55 one-second `VRCORE vec` windows with
calls > 0; means are per call over those windows.

## Per-phase time and work

| phase | console µs/call | host µs/call | host share |
|---|---:|---:|---:|
| setup (clear + used pass) | 1,782 | 28.15 | 1.5% |
| edges (clip + sample + add_edge) | 73,130 | 1,160.11 | 61.8% |
| shared (search + mark) | 18,508 | 326.21 | 17.4% |
| fill (fill_polygon) | 13,123 | 142.85 | 7.6% |
| chains (build_chains) | 9,446 | 141.19 | 7.5% |
| order (order_chains) | 3,666 | 62.60 | 3.3% |
| out (count + write) | 115 | 2.55 | 0.1% |
| total | 119,880 | 1,877.84 | 100% |

Biggest phases: edges 61.0% console / 61.8% host, shared 15.4% / 17.4%,
fill 10.9% / 7.6%, chains 7.9% / 7.5%, order 3.1% / 3.3%, setup 1.5% / 1.5%,
out 0.1% / 0.1%.  Console phases sum to 119,770 µs, 0.1% below total; every
one-second line is within 0.2% of its `total=`.  Host phases sum to 1,863.66
µs, 0.8% below total.

Host counts per call (cutoff 16, 150 calls): polys 269.0, used 108.3, samples
30,578.1, kernel_reads 274,657.3, add_edge_compares 53,684.7, shared_compares
90,815.3, marked_px 6,842.2, filled_px 47,639.8, chain_scans 114,078.0,
order_compares 16,678.9, edges 317.9, chains 125.9, out_bytes 1,015.4.

## Candidates

| candidate | measured cost now | estimated saving | output / check |
|---|---|---|---|
| (a) shared-edge search | shared 18,508 µs/call console, 326.21 µs/call host; 90,815 vertex-pair compares/call (~93% of shared's work units vs 6,842 marked pixels) | edge hash once per scene keyed by exact unordered pair, keeping the smallest earlier used polygon index; ~90% of shared: ~16.7 ms console, ~294 µs host | output-exact (only asks whether an earlier used polygon shares the pair); byte-identical OUT |
| (b) add_edge duplicate scan | 53,685 compares/call inside edges; ~16% of the edges work units (vs 274,657 kernel reads) | hash on the unordered pixel pair, leaving ~edges 318 probes; ~10% of edges: ~7 ms console, ~116 µs host | output-exact if the first orientation is kept; OUT |
| (c) build_chains edge scan | chains 9,446 µs/call console, 141.19 µs/call host; 114,078 edge visits/call | endpoint index (edges per endpoint, ascending edge order); ~70-80% of chains: ~7-8 ms console, ~100-113 µs host | output-exact only if the index preserves ascending edge order; OUT |
| (d) order_chains nearest-end search | order 3,666 µs/call console, 62.60 µs/call host; 16,679 candidates/call | heap or sorted nearest-end list, ~n log n (~1,000 for 126 chains); ~60-70% of order: ~2.2-2.6 ms console, ~38-44 µs host | output-exact if equal distances keep the earlier remaining chain; OUT |
| (e) sampling: float division + 9-read 3x3 kernel | edges 73,130 µs/call console / 1,160.11 µs/call host; 30,578 samples/call and 274,657 kernel reads/call host (9 per sample, 4 samples per pixel) | word-wide kernel reads 3x3 bits in one or three words instead of nine; incremental stepping removes one float division per sample; ~20-35% of edges: ~15-26 ms console, ~230-400 µs host | word-wide kernel output-exact (same weights); incremental stepping can change rounding/output; OUT + bitmap/block diff |
| (f) fill_polygon one bit per pixel | fill 13,123 µs/call console, 142.85 µs/call host; 47,640 filled pixels/call host | span masks set a run of bits per word; ~50-70% of fill: ~7-9 ms console, ~71-100 µs host | output-exact (same bitmap bits); OUT |
| (g) clear 15,400 bytes + clip twice | setup 1,782 µs/call console / 28.15 µs/call host; 269.0 used-pass clips and 108.3 second clips/call (~29%) | clear only dirty bitmap/used bits; store the used polygons' clipped vertices; ~3-6 ms console, ~40-80 µs host | output-exact if stored vertices match; OUT |
| (h) other | out 115 µs console (0.1%); used pass clips 269 to keep 108 (60% discarded); shared search reads polygons through the PSRAM XIP cache | — | profile build uses capacity 4,400, bss 0x2007F5FC, `crashed=0`; default 4,600, bss 0x2007F400 |

## After task 52
Host total is 0.777x (full) / 0.768x (`--skip`) the task-50 build's median of
three runs (216,015 vs 277,996; 216,858 vs 282,340 µs).  The 150 MHz console
median `total=` is 88,756 µs over 55 windows (75,138..97,090), `crashed=0`.
| phase | console µs | host µs/call |
|---|---:|---:|
| setup | 2,088 | 39.4 |
| edges | 66,985 | 1,105.6 |
| shared | 3,350 | 66.0 |
| fill | 12,970 | 141.1 |
| chains | 650 | 26.8 |
| order | 2,392 | 42.6 |
| total | 88,756 | 1,437.2 |

## After task 53

Host total is 87,967 µs (full) / 89,896 µs (`--skip`), 0.423x / 0.431x the
task-52 build's medians (208,165 / 208,787 µs).  The 150 MHz console median
`total=` is 63,168 µs over 56 windows, `crashed=0`.  One run's console phases:
edges 47,426, fill 8,139, shared 2,382, setup 2,054, order 2,391, chains 668,
out 128 µs (total 63,164).  The walk now clips only the edge polygons (108.3
at cutoff 16) instead of all 269 candidates.  The used pass's clipped vertices
are not kept: the ~4.5 KB they need does not fit the walk's dead buffers (the
4,480-byte chain union holds the shared/addedge scratch), and skipping the
second clip is worth only ~0.4 ms.  The bitmap is cleared (7,168 B) at the
start instead of the whole 15,344-byte work struct.

## After task 63

Only exact-zero packet areas are dropped now; at cutoff 16 the race's 150 scenes
use 17,477 polygons instead of 16,250 (+7.6%), and strokes per scene rise from
478.99 to 520.47 at cutoff 0 (+8.7%) and 317.86 to 345.09 at cutoff 16 (+8.6%).
Host `vec_check_prof` total is 94,542 µs vs 88,328 µs for the previous rule
(1.07x, median of three runs).

## After task 65

The covered-box test skips a median of 5 polygons per console call (372 over the
150-scene host profile pass) and is output-exact.  Word-wide 3x3 kernel reads and
a 3x3 edge test cut `edges` from 72,532 to 56,385 µs/call.  The 150 MHz median
`total=` is 83,178 µs over 60 windows (setup 2,927, edges 56,385, shared 6,168,
fill 13,438, chains 801, order 3,215, out 142); the 80,000 µs target is not met.

## After task 70

The luma-30 test at cutoff 16, every fifth race scene, scores precision 0.872
and recall 0.919 against the neighbour-difference reference (luma 0: 0.673 and
0.960) and cuts mean strokes from 345.09 to 211.49 (0.61x).  The colour buffer
is painted only for polygons with clipped area >= 128 and the luma is tested
once per visible run at its midpoint, both to keep console time; the 150 MHz
median `total=` is 96,887 µs (setup 15,554, edges 58,276).

## After task 71

Colour distance 45 at cutoff 16, every fifth scene, scores precision 0.924
and recall 0.931 (distance 0: 0.807/0.960), cuts mean strokes from 345.09 to
289.57 (0.84x); prof median `total=` 98,501 µs, bss 0x20078BC0.
## What is not determined

The task-52 savings are measured on the indexed build; the sampling split
inside `edges` is still not separately timed.  The profile build no longer
increments the hot-loop work counters, so its times include less
instrumentation than task 50's.  The console means cover the 55 windows that
converted at least one scene; the boot and the first window are not included.
Hash collision behavior is not separately measured.
