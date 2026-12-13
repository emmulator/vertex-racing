# SVP code flow, measured (task 48)

Task 48 skip replay (`--load-state` at race start, `--skip --pad-delay 4`,
150 race scenes) interpreted 39,108,976 SVP ops. ROM-derived JSON stays under `local/`.

## Per-key static flow

| key | blocks | words | ops | hot 50% | hot 90% | hot 99% |
|---|---|---|---|---|---|---|
| `126f` | 109 | 595 | 3161220 | 3/53 | 11/171 | 54/388 |
| `19b5` | 186 | 993 | 34665943 | 3/98 | 9/164 | 12/179 |
| `rom` | 71 | 1588 | 1281813 | 2/12 | 6/1046 | 43/1456 |

## Indirect sites and observed targets

One row per (key, site); `ret` returns to a call return address, `pc` is a
computed PC write (`ld PC,...`). Targets are the distinct next PCs observed.

| key | site | kind | observed targets |
|---|---|---|---|
| `126f` | `003e` | ret | 0192 01ff 021f 0230 025c 0274 029e |
| `126f` | `007b` | ret | 011c 0156 016c 0186 01f0 0207 0213 0238 |
| `126f` | `0092` | ret | 0122 0152 0171 018a 01f4 0203 0217 0234 |
| `126f` | `00a7` | ret | 0116 0167 01ec 024e 02b8 02d6 02f0 |
| `126f` | `00b6` | ret | 0069 007e 0095 |
| `126f` | `00ce` | ret | 010f 014d 0161 0181 01e7 020e 0224 |
| `126f` | `00da` | ret | 0245 024a 025a 0272 0298 02b2 02d0 02ea |
| `126f` | `00f3` | ret | 0255 0263 0276 02a0 02ba 02d8 02f7 |
| `126f` | `010b` | ret | 0125 |
| `126f` | `0149` | ret | 024c |
| `126f` | `02fb` | pc | 08bf |
| `19b5` | `001e` | pc | 1992 19a3 |
| `19b5` | `0053` | ret | 0012 1d8d 1db4 |
| `19b5` | `005f` | ret | 0012 |
| `19b5` | `0095` | ret | 003e 0040 0042 0048 |
| `19b5` | `00b7` | ret | 003e 0040 0042 0048 |
| `19b5` | `00d3` | ret | 00ee 00f0 00f2 00f4 012b 012d 012f |
| `19b5` | `00e8` | ret | 00ee 00f0 00f2 00f4 012b 012d 012f |
| `19b5` | `0126` | ret | 004e 005a 01fc 0219 0242 0280 |
| `19b5` | `015f` | ret | 004e 005a |
| `19b5` | `0164` | pc | 0165 016d 017b 0189 |
| `19b5` | `0168` | ret | 00fe |
| `19b5` | `017a` | ret | 00fe 0139 0167 |
| `19b5` | `0188` | ret | 00fe 0139 |
| `19b5` | `018f` | ret | 00fe |
| `19b5` | `0194` | pc | 0171 017f 0195 019d |
| `19b5` | `0198` | ret | 0139 |
| `19b5` | `01a4` | ret | 0139 0197 |
| `19b5` | `01b4` | ret | 00fa 0135 |
| `19b5` | `01c1` | ret | 000e 1d80 1da3 |
| `19b5` | `01ea` | ret | 004a 0056 |
| `19b5` | `01ee` | pc | 00ea 01ef 01f0 020d 022a 0236 0253 025f 0274 0291 029d 02ac 02b8 02c7 |
| `19b5` | `01ef` | ret | 004e |
| `19b5` | `02d9` | pc | 0127 02da 02db 02ea 0305 0311 0320 032c |
| `19b5` | `02da` | ret | 005a |
| `19b5` | `0375` | ret | 01f5 01fa 0212 0217 022f 0234 023b 0240 0258 025d 0264 0269 0279 027e 0296 029b 02a2 02a7 02b1 02b6 02bd 02c2 02cc 02d1 02e0 02e5 02ef 02f4 030a 030f 0316 031b 0325 032a 0331 0336 |
| `rom` | `0437` | pc | 0425 088a |
| `rom` | `0488` | pc | 04c3 064d 076b |
| `rom` | `0889` | ret | 08ab 08b7 08d7 |
| `rom` | `0d5a` | ret | 08c3 |
| `rom` | `126e` | pc | 089f |
| `rom` | `181e` | pc | 08cb |
| `rom` | `19b4` | pc | 08df |
| `rom` | `1d96` | pc | 1976 |
| `rom` | `1dbd` | pc | 19b0 |
| `rom` | `1dcc` | ret | 1965 197d |
| `rom` | `1e01` | ret | 1959 |
| `rom` | `1e08` | ret | 1960 |
| `rom` | `1e4d` | pc | 08e9 |
| `rom` | `2295` | pc | 0941 |
| `rom` | `2793` | ret | 08e1 |
| `rom` | `279b` | ret | 0957 |

## Notes

* `unmatched` is empty for all keys: every executed PC is an `unidasm -arch ssp1601` instruction start.
* `code_writes` is empty: no non-loader IRAM write hit a word that had executed as code, so no block invalidation.
* Executed loader order is `15b5`, `126f`, `19b5`, `1eb7`, `229f`; the skip run copies only the first three, so key `126f` includes resident `15b5` code at low IRAM.

Translation verdict: a block-level translator can dispatch all 52 indirect sites (37 ret, 15 computed; at most 14 targets for a computed site), needs no code invalidation (`code_writes` empty), and covers 90% of ops with 1,381 code words and 99% with 2,023; the executed keys are `126f`, `19b5` and `rom` (1eb7/229f skipped).
