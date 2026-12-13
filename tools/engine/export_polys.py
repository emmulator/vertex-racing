#!/usr/bin/env python3
"""Write the 150 recorded race scenes to a VRP1 polygon file.

The scenes are tools/svp/render_packets.load_all_packets(): scene k is race
frames 4k..4k+3 and holds the geometry overlays' raw packet polygons in the
order the SVP wrote them (painter's order).  VRP1, little-endian:

    magic "VRP1", u32 scene count;
    per scene: u32 race frame, u16 polygon count;
    per polygon: u8 vertex count (3 or 4), then (i16 x, i16 y) packet words.

Run: python3 tools/engine/export_polys.py OUT
"""
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, "tools", "svp"))

import render_packets as rp  # noqa: E402

MAGIC = b"VRP1"


def main():
    if len(sys.argv) != 2:
        raise SystemExit("usage: export_polys.py OUT")
    out_path = sys.argv[1]
    scenes = rp.load_all_packets()
    if len(scenes) != 150:
        raise SystemExit("expected 150 scenes, got %d" % len(scenes))

    parts = [MAGIC, struct.pack("<I", len(scenes))]
    polygons = 0
    for scene_index, polygons_in_scene in enumerate(scenes):
        parts.append(struct.pack("<IH", scene_index * 4,
                                 len(polygons_in_scene)))
        for poly in polygons_in_scene:
            if len(poly) not in (3, 4):
                raise SystemExit("scene %d: bad vertex count %d" %
                                 (scene_index, len(poly)))
            record = bytearray([len(poly)])
            for x, y in poly:
                record += struct.pack("<hh", x, y)
            parts.append(bytes(record))
            polygons += 1

    data = b"".join(parts)
    directory = os.path.dirname(out_path)
    if directory:
        os.makedirs(directory, exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(data)
    print("wrote %s: %d scenes, %d polygons, %d bytes" %
          (out_path, len(scenes), polygons, len(data)))


if __name__ == "__main__":
    main()
