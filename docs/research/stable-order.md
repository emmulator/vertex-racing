# Stable drawing order

Measured 2026-11-28 on the deterministic race replay.  Input is the VRS1 file made by
`vec_check P.vrp V.bin --dist 45 --thin 10 --road-bright 1` from a `--polys2` polygon file;
`P.vrp` comes from `vr_host ROM --load-state S --skip --pad-delay 4 --polys2 P.vrp` after
`vr_host ROM --save-state S`.  The gate's fresh save state and the local replay produced
byte-identical `V.bin` (`cmp`), so these numbers are the gate's.

## Pictures and rules

A picture is the file's list of chains.  A segment is a pair of consecutive points in a
chain, with its direction, chain and position.  `baseline` is the file as it is.

- `dir`: keep the file's chain order; each chain starts at the end with the smaller
  (y, then x).  A closed chain (first point = last point) starts at its smallest (y, x)
  point and goes towards the neighbour of that point with the smaller (y, x).
- `chain`: rule 1 after re-chaining the bare segments.  Road and non-road segments are
  chained separately: repeatedly start at the unused segment end with the smallest
  (y, x) and extend from the chain's far end through the unused segment sharing that
  point whose other end has the smallest (y, x), until none; at most 127 points.
- `grid3`, `grid4`, `grid6`: rule 2, then chains ordered by the cell of their start point
  in a G x G grid over 256 x 224, cells in serpentine order (row 0 left to right, row 1
  right to left, ...), within a cell by start (y, x).  The first chain of each non-empty
  cell is marked as a re-zero.

Matching between consecutive pictures k and k+1 (149 pairs) is greedy: longest segments
of k+1 first; a segment matches the unused segment of k whose two end points are both
within 2 px (Chebyshev), in either orientation, with the smallest summed distance.

`matched` is matches divided by the segments of picture k+1, summed over the pairs.
`opposite`, `same_pred`, `start_moved` and `same_zero_dist` are shares of matched;
`same_pred` uses the global preceding segment in each picture's drawing sequence.
`chains`, `segments`, `blank_px` and `zeros` are per-picture means over the 150 pictures.
`blank_px` is the jump from (128, 112) to the first chain and between chains; a grid
re-zero mark makes that jump start from (128, 112).  `same_zero_dist` compares the
1-based count of segments since the last re-zero mark (a global shift does not change
the difference).  Baseline `blank_px` equals `vec_check`'s own blank_px at both cuts.

## Results, cut 16

Baseline blank_px 999.5465.

| rule | matched | opposite | same_pred | start_moved | chains | segments | blank_px | blank/base | zeros | same_zero_dist |
|------|---------|----------|-----------|-------------|--------|----------|----------|------------|-------|----------------|
| baseline | 0.5240 | 0.2320 | 0.4651 | 0.3191 | 102.6467 | 191.4133 | 999.5465 | 1.0000 | 0.0000 | - |
| dir | 0.5240 | 0.0741 | 0.5181 | 0.1793 | 102.6467 | 191.4133 | 2093.0031 | 2.0940 | 0.0000 | - |
| chain | 0.5239 | 0.0535 | 0.5906 | 0.1403 | 120.6533 | 191.4133 | 4993.8561 | 4.9961 | 0.0000 | - |
| grid3 | 0.5239 | 0.0535 | 0.6012 | 0.1402 | 120.6533 | 191.4133 | 3615.2709 | 3.6169 | 7.1800 | 0.4533 |
| grid4 | 0.5239 | 0.0534 | 0.5878 | 0.1403 | 120.6533 | 191.4133 | 3156.8150 | 3.1582 | 9.2267 | 0.5912 |
| grid6 | 0.5240 | 0.0534 | 0.5908 | 0.1403 | 120.6533 | 191.4133 | 3240.2455 | 3.2417 | 16.3267 | 0.6788 |

## Results, cut 4

Baseline blank_px 1069.8701.

| rule | matched | opposite | same_pred | start_moved | chains | segments | blank_px | blank/base | zeros | same_zero_dist |
|------|---------|----------|-----------|-------------|--------|----------|----------|------------|-------|----------------|
| baseline | 0.5446 | 0.2728 | 0.4152 | 0.3731 | 123.3400 | 238.2200 | 1069.8701 | 1.0000 | 0.0000 | - |
| dir | 0.5446 | 0.0908 | 0.4734 | 0.2135 | 123.3400 | 238.2200 | 2235.8353 | 2.0898 | 0.0000 | - |
| chain | 0.5453 | 0.0709 | 0.5427 | 0.1648 | 146.3533 | 238.2200 | 5664.4358 | 5.2945 | 0.0000 | - |
| grid3 | 0.5452 | 0.0709 | 0.5531 | 0.1648 | 146.3533 | 238.2200 | 4001.4603 | 3.7401 | 7.1867 | 0.3853 |
| grid4 | 0.5453 | 0.0710 | 0.5451 | 0.1649 | 146.3533 | 238.2200 | 3506.3931 | 3.2774 | 9.4467 | 0.5442 |
| grid6 | 0.5453 | 0.0709 | 0.5474 | 0.1650 | 146.3533 | 238.2200 | 3562.8906 | 3.3302 | 16.5533 | 0.6187 |

## Recommendation

Recommend `grid4`.  At cut 16 it cuts `opposite` from 0.2320 to 0.0534 (4.3x), raises
`same_pred` from 0.4651 to 0.5878, and has the lowest `blank_px` of the grid rules
(3.1582x baseline, against 3.6169 for grid3 and 3.2417 for grid6), with `same_zero_dist`
0.5912.  `dir` is cheaper in blank (2.0940x) but leaves `opposite` at 0.0741 and does not
re-chain; `chain` costs 4.9961x blank.  `grid6` has the best `same_zero_dist` (0.6788)
but 16.33 re-zeroes per picture.  The next task should implement `grid4`'s ordering and
re-zero marks.

The earlier 0.284/0.490 measurement differs from this script's 0.2320/0.4651 at cut 16
because its matching was slightly different; this script follows the task's greedy
longest-first, 2 px Chebyshev, smallest-summed-distance matching.  Both are inside the
gate's bounds (opposite 0.20..0.37, same_pred 0.40..0.60), so no blocked note is needed.

## What is not determined

- Whether the ordering stays stable across cuts other than 4 and 16, and across other
  races or ROM states.
- Whether the `blank_px` increase is acceptable on the console: this is geometric jump
  length, not the SDK's re-zero threshold or actual beam time.
- Whether a stable order alone removes the visible jumping when a car passes, or whether
  the chain decomposition itself must also be stabilized.
- The exact earlier matching that produced 0.284/0.490; it is not reproduced here.
