# Polygons out of the live engine

## Packet capture

The SVP geometry overlays store each polygon as a run of packet words: four
x/y pairs at program-memory word PCs `0x11e-0x125` (quad) or three pairs at
`0x159-0x15e` (triangle).  `engine/svp/svp_packets.c` watches every SVP DRAM
write and accepts a run only while the loaded image is the geometry overlay
(header `0x19b5`) and the PCs follow that exact sequence with no intervening
DRAM write.  This is the same rule as `tools/svp/render_packets.py`: a packet
starts at `0x11e` or `0x159`, every later word must be the next PC in the same
run, and any other write ends a pending run.

`md_scene_count()` counts scenes ended by the resident done-flag write
(`DRAM word 0x7f01 = 1`); `md_last_scene()` copies that scene's polygons into
the caller's fixed buffer.  Two buffers of 512 polygons are kept (active and
most recently completed), so no allocation is needed on the RP2350.
`engine/host/svp_replay.c --polys OUT DIR` replays all 150 recorded scene
files and writes one VRP1 scene per recording; `vr_host --polys OUT` writes
each scene completed during the race with the race frame in which its command
word was written.

## Full replay

```
svp_replay --polys local/engine/t32/P.vrp local/engine/svpscenes
  wrote 150 scenes, 39697 polygons
compare_polys.py local/engine/t32/P.vrp
  equal_scenes 149, polygons_a 39697, polygons_b 39715,
  first_difference {scene 0, polygon 0}
```

The plain replay still prints `match 150/150`.  Scene 0 differs only because a
recorded scene starts at race frame `4k+2`, so the 18 packets written at race
frame 0 (before the first recording) are not in any scene file.  The 0.045%
polygon difference is exactly those packets.  The comparator reconstructs
reference scene `k` from the tail of recorded scene `k-1` and the head of
recorded scene `k`.

## Live race, full SVP

```
vr_host ROM --pad-delay 4 --ram R --polys Q
  {"boot_frames": 1820, "host_seconds": 2.8803, "scenes_in_race": 150}
compare_race.py R
  {"speed_mae": 0.0, "time_equal_fraction": 1.0,
   "position_equal_fraction": 0.99, "ram_equal_frames": 0,
   "first_ram_difference": {"address": "0xD8D5", "frame": 0}}
compare_polys.py Q
  equal_scenes 38, polygons_a 37202, polygons_b 39715
```

Scenes 0-38 are packet-for-packet identical to the replay.  Reference scene 0
cannot match (the missing pre-race packets), and from reference scene 39
(the first four-frame window after the LEFT turn at race frame 150) the live
packets drift while speed, time and position still match.  Against the replay
file the live race is equal for 39 scenes with the first difference at scene
39; the one-file comparator's 38 exact scenes are the same result, with scene
0 excluded by the missing prefix.

## Race with the rasterizer and blitter skipped

`--skip` is enabled after the 1,820-frame boot/menu schedule and before the
race, because the menu needs the full SVP to reach the race; enabling it at
power-on never reaches the race.

```
vr_host ROM --skip --pad-delay 4 --ram S --polys Q2
  {"boot_frames": 1820, "host_seconds": 2.8059, "scenes_in_race": 136}
compare_race.py S
  {"speed_mae": 12.2233, "time_equal_fraction": 1.0,
   "position_equal_fraction": 0.8117, "ram_equal_frames": 0}
compare_polys.py Q2
  scenes_a 135, polygons_a 11060
```

Skipping the rasterizer and blitter shortens the SVP's work per scene, so the
race runs 136 SVP scenes in 600 frames (135 completed scenes, 4.41 frames per
scene) instead of 150 (4.0 frames per scene).  The polygon total drops from
37,202 to 11,060 and the HUD drifts, because the 68000 reads framebuffer words
the skipped rasterizer no longer writes; task 34 measures that dependency.
Host time falls only from 2.8803 s to 2.8059 s for the 2,420 boot+race frames
(840.2 vs 862.5 frames/s): the skip removes SVP work but not the 68000 work.

## What is not determined

Why the live geometry diverges after reference scene 39 while the 68000 HUD
still matches.  The model allows a fixed 744 ops per line, up to 194,928 ops
per race frame, while the recording's 600 race frames vary from 31,028 to
194,814; whether a finer 68000/SVP lock-step or an exact model of the
`0xA15006` pause (rather than the current per-line check) would make the
geometry packet-exact is not known.
