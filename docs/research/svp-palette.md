# SVP colour index -> Genesis colour

## What was measured
For each of the 150 race scenes, `tools/svp/dram_image.decode_scene()` rebuilds
the SVP's 256x224 4-bit index picture and `local/svp/frames600.npy` supplies the
matching Genesis frame 4k+3.  A pixel is counted only when its 3x3 neighbourhood
in the index image holds one index (interior, so a one-pixel edge misalignment
is excluded).  Frame RGB is tallied per index over screen rows 15..206, HUD
rectangles included; `share` is the most common colour's fraction of that
index's `n` pixels.  Index 0 is where the SVP draws nothing (VDP background).

## Result
| index | rgb | share | n | luma |
|---:|---|---:|---:|---:|
| 0 | (0,0,238) | 0.5955 | 1573297 | 27.1 |
| 1 | (0,0,0) | 0.7523 | 1764 | 0.0 |
| 2 | (238,238,238) | 0.6303 | 194841 | 238.0 |
| 3 | (139,0,0) | 0.5793 | 6800 | 41.6 |
| 4 | (0,0,172) | 0.7962 | 4304 | 19.6 |
| 5 | (205,206,0) | 0.7052 | 8972 | 182.2 |
| 6 | (32,32,32) | 0.6375 | 138051 | 32.0 |
| 7 | (65,68,65) | 0.8310 | 186525 | 66.8 |
| 8 | (172,170,172) | 0.7232 | 68867 | 170.8 |
| 9 | (32,68,65) | 0.8382 | 876106 | 56.9 |
| 10 | (32,137,32) | 0.8190 | 276769 | 93.6 |
| 11 | (32,101,32) | 0.6022 | 268064 | 72.5 |
| 12 | (32,68,32) | 0.5153 | 80914 | 53.1 |
| 13 | (205,206,139) | 0.6733 | 27415 | 198.1 |
| 14 | (238,238,205) | 0.7858 | 9393 | 234.2 |
| 15 | (65,0,0) | 0.9861 | 1367 | 19.4 |

## Uncertain indices
- 3 and 12 are below 0.6: their interior pixels mix several frame colours.
  Excluding the six HUD rectangles lifts 3 to 0.8756 (n 3834) but leaves 12 at
  0.6063 (n 31993), so 12 stays marginal.
- 4 and 5 are mostly HUD pixels.  Index 4's 4304 pixels are dominated by the
  gear indicator's blue (0,0,172); without HUD only 499 remain, modal colour
  (0,0,238) at 0.4669.  Index 5 falls from 8972 to 1642 pixels (0.4622).
- 1 and 15 have high shares but small samples (1764 and 1367); index 0's 0.5955
  includes HUD pixels where the SVP drew nothing.
