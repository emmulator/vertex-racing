# Skipping the rasterizer and blitter
A vector display needs the geometry overlays' packets, not the rasterizer
(b1c7a7f0, header 0x1eb7) or the ROM-to-DRAM blitter (655090f8, header 0x229f);
`svp_dsp_set_skip(d, mask)` sets SVP_SKIP_RASTER (1) / SVP_SKIP_BLIT (2), and
mask 0 keeps task 27's exact interpreter.

## Hook

`svp_dsp_run` watches the resident loader entry at ROM word PC 0x0481. The
command-2 sequencer has just written the overlay header to RAM1 word 0x00 (IRAM
word 0x100), so that word names the image. When its skip bit is set, the
interpreter emulates the loader's `ret` without copying the image and remembers
the pending header. The sequencer then pushes the overlay's usual return address
and branches to the overlay entry. When execution reaches that entry (0x1ea7 for
0x1eb7, 0x0000 for 0x229f), the interpreter emulates the overlay's own tail,
`ld PC,(r5)` at IRAM word 0x039e, using the return address the sequencer pushed,
and resumes the sequencer as if the overlay had returned. No skipped image is
copied or executed. The hook is in `engine/svp/svp_dsp.c`; the API, the mask
bits and the fields it uses are documented in `engine/svp/svp_dsp.h`.

## Kept-write test

Every DRAM write knows the writing instruction's word PC (`last_pc`) and the
header of the last image the loader installed (`loaded_overlay`). Overlay code
runs below word PC 0x400; resident code, the loader and the dispatcher run at
0x400 and above. A write is dropped **iff** `last_pc < 0x400` and
`loaded_overlay` is a skipped header; every other write is kept. The full replay
therefore defines the kept sequence, and the mask-3 skip replay must reproduce it
in order with op stamps dropped.

## Results

```
plain:          match 150/150   ops_per_sec 179678415
--skip:         kept match 150/150  kept_writes_mean 3187.3933
                ops_mean 254949.1333  full_ops_mean 582600.9333
--skip --chain: chain kept match 150/150
```

`ops_mean / full_ops_mean = 0.4376`: the skip replay runs 43.8% of the full
scene ops. All 150 scenes have 68000 events whose recorded op stamp lies beyond
the shorter skip run; the replay reports `tail events applied at end in 150/150
scenes` and applies them in recorded order. The chain run starts scenes 1-149
from the previous skip run's registers, RAM0/RAM1 and IRAM (DRAM only from each
recording) and still matches every kept write.

## Ops per scene

Per-overlay split for scene 0 (our interpreter, full run):

| bucket | ops | share |
|---|---:|---:|
| resident / loader / dispatcher | 4,771 | 0.79% |
| geometry 0x19b5 | 287,821 | 47.73% |
| rasterizer 0x1eb7 | 272,705 | 45.22% |
| blitter 0x229f | 11,450 | 1.90% |
| transient 0x126f | 26,313 | 4.36% |
| total | 603,060 | 100% |

Race-scene means over the 150 scenes: resident 4,708.22 (0.81%), geometry
230,744.22 (39.61%), rasterizer 324,617.36 (55.72%), blitter 1,221.44 (0.21%),
transient 0x126f 21,309.69 (3.66%), full 582,600.93, skip 254,949.13. The two
skipped overlays are 55.9% of full instructions; the skip mean is 43.8% of full
because the run stops at the dispatcher and trailing events are applied without
executing.

Every scene (index: full/skip ops):

```
  0:603060/317092  1:591937/313105  2:593035/313249  3:615703/323972  4:577185/316751  5:569101/316511  6:545157/299213  7:550577/300791  8:559420/300298  9:568628/304667
  10:562348/298890  11:571344/302882  12:583713/306112  13:573780/306468  14:564779/306371  15:558543/305429  16:551320/300659  17:554799/300060  18:553933/300713  19:570526/302697
  20:551668/302502  21:516551/273212  22:514810/272846  23:511667/271371  24:511092/270653  25:508076/259606  26:515372/259800  27:494730/259299  28:474801/255394  29:486225/254814
  30:486415/254630  31:483699/254965  32:493209/255238  33:492499/254527  34:483829/255279  35:488234/255104  36:508089/256330  37:500929/254053  38:504623/253650  39:495642/244953
  40:474470/238515  41:465527/229110  42:465592/229945  43:476052/231350  44:477711/227832  45:483771/226909  46:472423/224621  47:486883/224913  48:518045/228931  49:498803/227997
  50:516298/232557  51:529000/237197  52:522394/235978  53:573343/247092  54:576312/253760  55:590168/260066  56:593918/262533  57:576480/256857  58:576332/266528  59:588875/267063
  60:610295/272501  61:585351/265140  62:591158/265096  63:595750/265384  64:573401/250022  65:625267/260393  66:653999/267991  67:656905/269789  68:652948/269079  69:618100/258032
  70:619533/257872  71:621791/258173  72:647489/272134  73:688015/279634  74:704980/281107  75:673039/280141  76:667184/266176  77:623485/247444  78:610531/246985  79:613428/246941
  80:605568/247414  81:581731/237056  82:584555/237280  83:591240/240073  84:596114/243264  85:605164/242545  86:621210/254056  87:611520/253500  88:628787/259754  89:627404/259659
  90:633186/264311  91:647150/268586  92:615596/247260  93:613468/246858  94:624528/247472  95:627749/246703  96:631690/247019  97:663387/257430  98:653568/257495  99:675309/268002
  100:688445/268294  101:678174/267046  102:680707/267420  103:694049/264652  104:673665/259858  105:622406/248453  106:628995/247926  107:614761/247048  108:609698/246735  109:659337/247823
  110:658838/249592  111:647716/241884  112:646899/242280  113:610231/230520  114:616359/230355  115:632214/234293  116:634105/234738  117:630988/234176  118:626184/233072  119:632665/237186
  120:620789/236530  121:620857/236103  122:621765/235446  123:620470/237643  124:601735/226733  125:609630/225121  126:608259/225211  127:615432/235651  128:619587/235557  129:614337/235448
  130:631068/243439  131:630550/243967  132:633090/243613  133:627457/242939  134:623516/242462  135:625744/242958  136:607271/237726  137:594346/234157  138:606777/233727  139:600994/231072
  140:576494/229298  141:559153/227659  142:536440/214893  143:509281/212766  144:492563/210614  145:494151/206173  146:506866/206225  147:516284/204757  148:507470/202217  149:496310/199233
```

## 68000-visible DRAM words lost

The 68000 sees DRAM words at byte address `0x300000 + 2*word`. Intersecting the
PM-write log with the 68000 DRAM reads, restricted to writes at program PC below
0x400, gives the lost output:

- **Rasterizer:** 2,138,417 writes, 24,739 distinct words, `0x0000-0xfd70`.
  22,845 of those words are read by the 68000: 22,844 in the framebuffer
  `0x0000-0x5fff` (256x192 4bpp, double-buffered: even scenes base 0x3000, odd
  base 0x0000) and `0x6000` (the rasterizer writes 0 there 79 times). The other
  ~1,894 raster words are scratch/list data the 68000 does not read.
- **Blitter:** 29,376 writes, 4,896 distinct words, `0x0d00-0x4f0f`, all read by
  the 68000 and all inside the framebuffer. Its code writes only at PC 0x224 in
  this log; the trailing `0x7f01`/`0x7f04` writes that carry its signature are
  resident code (PC 0x2799 / 0x0433) and stay in the kept sequence.
- **Named list heads:** the rasterizer writes six two-word heads that the 68000
  reads 150 times each: `0x0000/0x0001`, `0x1360/0x1361`, `0x1ca0/0x1ca1`,
  `0x3000/0x3001`, `0x4360/0x4361`, `0x4ca0/0x4ca1`.
- **Handshake kept:** the done flag `0x7f01` (byte `0x30FE02`, read 600 times) is
  written 1, and the command word `0x7f04` (byte `0x30FE08`) is cleared to 0, by
  resident code, not by either skipped overlay. Both writes remain in the skip
  run; the geometry overlay's `0x7f03` (byte `0x30FE06`) clear also remains.

## Live race: the alternate rasterizer prologue

`vr_host --skip` leaked from race frame 232 on.  The command-2 sequencer reads
DRAM word `0x7f07` into IRAM word `0x1c8` (`0x0890-0x0896`); when nonzero the
branch at `0x08ff` falls into the alternate chain `0x0901-0x0938`, which loads
the same rasterizer header `0x1eb7` but enters the ROM prologue at `0x1e97`
instead of `0x1ea7`.  Both prologues set PM registers and jump to the image at
IRAM word `0x037c`; the hook matched only `0x1ea7`, so it never finished the
pending skip and the stale image ran.  The first leaked op was at op
`400085594` from PC `0x037c`, header `0x1eb7`; pad 0 then stayed below `0x400`
and never reached the resident done write.  A second leak was the boot image
still executing when the race enabled the skip: pad delays 2 and 3 ran
rasterizer ops in race frames 0 and 1.

The fix accepts both rasterizer prologues and the blitter entry, finishes any
skippable image already executing when `svp_dsp_set_skip` is called, and pops
the software slot counter in `skip_finish` as the image tail does.  The
profiles now give raster+blit 0 for pad delays 0-4 and `scenes_in_race` 150.

## Keeping the geometry list state

The skip now synthesizes the one piece of rasterizer state the geometry reads:
the first word of each of the 2,008 16-word slots at `0x8000-0xFD70` is
cleared to 0 when the rasterizer is skipped (`skip_finish`, header `0x1EB7`).
It reproduces the rasterizer's recorded clear stores (IRAM word PC 0x388),
which task 42 showed are what frees slots; geometry reads the word at IRAM PCs
0x10A/0x145.  This is a direct DRAM store, not a bus-callback write, so the
skip's kept-write sequence and `kept match` are unchanged.
Numbers from commands run for task 43:

| run | full | skip |
|---|---:|---:|
| no-input scenes / mean polygons (all / after 50th) | 150 / 250.9533 / 247.9 | 150 / 250.9533 / 247.9 |
| no-input per-scene minimum skip/full ratio | | 1.0 |
| race pad 0 scenes / mean polygons | 150 / 248.04 | 150 / 248.2267 |
| race pad 0 interpreted ops | 87,510,304 | 37,143,416 (0.4244x) |
| `svp_replay --skip` kept | | 150/150, kept_writes_mean 3187.3933 |
| `svp_replay --skip --chain` | | chain kept match 150/150 |

`--skip --pad-delay 0` with and without `--no-ff` produced identical RAM dumps
and polygon files.  The 68000's two rasterizer head reads at 0x1360/0x1CA0 are
framebuffer pixel output (the fill stores at PCs 0x2B/0x42), not geometry input;
they remain skipped with the rest of the pixel work.

## What is not determined

- Whether the 68000 consumes every framebuffer/list word counted as read; the
  log records accesses, not their purpose.
- The meaning of the six two-word list heads and of the blitter's 4,896 tile
  words; only their addresses and readers are established.
- Whether losing the rasterizer's zero writes at `0x6000` matters when geometry
  also writes that word; the kept sequence keeps geometry's writes, but the
  expected 68000 value is not established.
- How the 68000's handshake would behave if the tail events were interleaved
  rather than applied at the end; the replay applies them after the shorter run.
