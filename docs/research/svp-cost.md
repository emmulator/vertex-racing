# Where the SVP's time goes on the console (task 75)
Measuring only.  `make all ROM=... SVP_PROFILE=1` adds `-DSVP_PROFILE=1` to
every console compile; the default build and the host builds compile none of
it.  The profile uses the Cortex-M33 DWT cycle counter (DEMCR.TRCENA,
DWT_CTRL.CYCCNTENA).  One category is current; a switch charges the elapsed
cycles to the category being left, so the five categories add up to `tot`.
Fields: `tot`/`us` are the DWT and md.c clock intervals around the
`svp_dsp_run` calls (us/frame); `xb` translated block bodies; `int`
interpreted decode and execute, fast-forward loops, skip handling; `pm`
PM/PMC/prog helper bodies except the DRAM words; `dram` DRAM word
reads/writes in `ext_read`/`ext_write` plus the direct touches (skip-list
clear, wait-loop poll); `disp` entry/exit, the lookup, the budget test.
Counters: `calls`, `blk`, `bref`, `iops`, `pmr`, `pmw`, `dr`, `dw`; `sw` and
`swc` are category switches/frame and the calibrated cycles per switch.

## Emulator run (Vectrex_EMU, `run 3000`, race-start state)
Medians (150/300 MHz): tot 30097/11590, us 30247/11667, xb 10096/3244,
int 5988/2954, pm 4186/1625, dram 2103/945, disp 7770/2818; blk 7349/4616,
bref 61/38, iops 3447/3189, pmr 2269/1531, pmw 1867/1768, dr 2111/2288,
dw 1220/1122, sw 51794/39952.  Categories sum to `tot` (median ratio
0.9999/0.9998); `tot`/`us` is 0.9949/0.9934.
Last lines, 150 MHz:
```
VRCORE svp tot=22833 us=22986 xb=6328 int=5890 pm=3204 dram=1887 disp=5521
VRCORE svpn calls=262 blk=4481 bref=38 iops=3164 pmr=1492 pmw=1763 dr=2289 dw=1119 sw=39336 swc=20
```
Last lines, 300 MHz:
```
VRCORE svp tot=11484 us=11561 xb=3190 int=2955 pm=1610 dram=944 disp=2783
VRCORE svpn calls=262 blk=4526 bref=38 iops=3184 pmr=1505 pmw=1764 dr=2289 dw=1120 sw=39566 swc=20
```

## Hardware (pending)
The hardware run is pending; this table is empty on purpose.
| build | tot | xb | int | pm | dram | disp |
|---|---|---|---|---|---|---|
| 150/300 MHz | pending | pending | pending | pending | pending | pending |

## Profile overhead
The calibrated switch cost is 20 cycles.  At 150 MHz, 51,794 switches/frame
x 20 = 1,035,880 cycles = 6,906 us/frame; at 300 MHz, 39,952 x 20 = 799,040
cycles = 2,663 us/frame.  This is a lower bound on the profile's cost: the
profile build's `us` is 30.2/11.7 ms, above task 73's unprofiled ~17.5/9.6
ms, and the extra branches and helper calls are the rest.

Biggest cost: xb (translated block bodies), 10,096 us/frame at 150 MHz and
3,244 at 300 (emulator medians, not hardware).
## Candidate fixes and estimates
| candidate | estimate |
|---|---|
| (a) a larger SVP slice per `svp_dsp_run` call | 262 calls/frame and 61/38 refused blocks/frame.  Doubling the slice halves the calls and lets most refused blocks run translated: 61 x ~8 ops x (int 1.74 - xb 0.18 us/op) = ~760 us/frame at 150 MHz (38 x 8 x (0.93 - 0.06) = ~265 at 300).  Exactness needs the 68000 slice doubled with it and the 150 scene recordings rechecked. |
| (b) inline DRAM access into translated code | 3,337/3,408 DRAM accesses/frame; at ~5 cycles per call/return and address mask, 3,337 x 5 / 150 = 111 us/frame (3,408 x 5 / 300 = 57 at 300).  The uncached PSRAM access itself stays. |
| (c) translate the remaining interpreted blocks | `int` is 5,988 us/frame at 150 for 3,447 ops (~1.74 us/op) against xb's ~0.18; translating them at xb's rate would leave ~600 us/frame, saving ~5.4 ms.  The loader 0x0481 and wait loops must stay interpreted, so this is an upper bound. |
## What is not determined
- The hardware lines and the hardware switch cost; only Vectrex_EMU was run.
- The split of `disp` between lookup, budget test and profile switches.
- Whether a larger slice preserves the exact 68000/SVP interleaving; that needs
  the 150 scene recordings, not just the console run.
- The unprofiled per-category times; the profile build is slower than the
  default build, so the shares, not the absolute microseconds, are the result.
