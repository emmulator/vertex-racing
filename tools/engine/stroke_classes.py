#!/usr/bin/env python3
"""Classify the strokes of a VRS1 by the colours beside them.

Usage: stroke_classes.py VRP2 VRS1

For every scene, paint its VRP2 polygons into a 256x224 colour-byte image in
file order (PIL; zero-area polygons skipped; x = 128 + px, y = 107 - py).
Then for every cutoff in the VRS1, take each stroke (a consecutive pair of
points of a polyline), its midpoint and unit normal, and read the colour 2 px
to either side.  Off-screen or unpainted is sky.  A stroke is road when either
side is road or white, else scenery when either side is green (both nibbles
0xa..0xc), else other.  Prints one JSON object with the mean strokes per scene
in each class and the total, per cutoff.
"""
import json
import math
import struct
import sys

import numpy as np
from PIL import Image, ImageDraw

WIDTH = 256
HEIGHT = 224

ROAD = {0x67, 0x69, 0x76, 0x77, 0x79, 0x96, 0x97, 0x99}
WHITE = {0x22, 0x28, 0x82, 0x2E, 0xE2}


def is_green(colour):
    """Both nibbles are green palette indices 0xa..0xc."""
    return 0xA <= (colour >> 4) <= 0xC and 0xA <= (colour & 0x0F) <= 0xC


def read_vrp2(path):
    """Return [(frame, [(colour, [(x, y), ...]), ...]), ...]."""
    data = open(path, "rb").read()
    if data[:4] != b"VRP2":
        raise SystemExit(f"{path}: not a VRP2 file")
    scenes = []
    off = 8
    count = struct.unpack_from("<I", data, 4)[0]
    for _ in range(count):
        frame, n_polys = struct.unpack_from("<IH", data, off)
        off += 6
        polys = []
        for _ in range(n_polys):
            n_vertices = data[off]
            colour = data[off + 1]
            off += 2
            points = []
            for _ in range(n_vertices):
                x, y = struct.unpack_from("<hh", data, off)
                off += 4
                points.append((x, y))
            polys.append((colour, points))
        scenes.append((frame, polys))
    return scenes


def read_vrs1(path):
    """Return (cutoffs, blocks) with blocks[scene][cutoff] = list of polylines."""
    data = open(path, "rb").read()
    if data[:4] != b"VRS1":
        raise SystemExit(f"{path}: not a VRS1 file")
    n_scenes = struct.unpack_from("<H", data, 4)[0]
    n_cutoffs = data[6]
    cutoffs = list(data[7:7 + n_cutoffs])
    table = 7 + n_cutoffs
    offsets = struct.unpack_from(f"<{n_scenes * n_cutoffs}I", data, table)
    blocks = []
    for scene in range(n_scenes):
        row = []
        for cutoff in range(n_cutoffs):
            off = offsets[scene * n_cutoffs + cutoff]
            n_lines = struct.unpack_from("<H", data, off)[0]
            off += 2
            lines = []
            for _ in range(n_lines):
                n_points = data[off]
                off += 1
                points = []
                for _ in range(n_points):
                    points.append((data[off], data[off + 1]))
                    off += 2
                lines.append(points)
            row.append(lines)
        blocks.append(row)
    return cutoffs, blocks


def polygon_area2(points):
    """Twice the signed area in packet words; zero means degenerate."""
    total = 0
    for i, (x0, y0) in enumerate(points):
        x1, y1 = points[(i + 1) % len(points)]
        total += x0 * y1 - x1 * y0
    return total


def paint_scene(polys):
    """Paint the polygons in file order; return (colour bytes, painted mask)."""
    image = Image.new("L", (WIDTH, HEIGHT), 0)
    mask = Image.new("L", (WIDTH, HEIGHT), 0)
    draw = ImageDraw.Draw(image)
    draw_mask = ImageDraw.Draw(mask)
    for colour, points in polys:
        if polygon_area2(points) == 0:
            continue
        pixels = [(128 + x, 107 - y) for x, y in points]
        draw.polygon(pixels, fill=colour)
        draw_mask.polygon(pixels, fill=1)
    return np.asarray(image, dtype=np.uint8), np.asarray(mask, dtype=np.uint8) != 0


def side_class(colour):
    if colour in ROAD or colour in WHITE:
        return "road"
    if is_green(colour):
        return "green"
    return "other"


def sample(colours, painted, x, y):
    if 0 <= x < WIDTH and 0 <= y < HEIGHT and painted[y, x]:
        return side_class(int(colours[y, x]))
    return "sky"


def stroke_class(colours, painted, p0, p1):
    x0, y0 = p0
    x1, y1 = p1
    dx = x1 - x0
    dy = y1 - y0
    length = math.hypot(dx, dy)
    if length == 0.0:
        return "other"
    nx = -dy / length
    ny = dx / length
    mx = (x0 + x1) / 2.0
    my = (y0 + y1) / 2.0
    sides = []
    for sign in (1.0, -1.0):
        x = int(math.floor(mx + sign * 2.0 * nx + 0.5))
        y = int(math.floor(my + sign * 2.0 * ny + 0.5))
        sides.append(sample(colours, painted, x, y))
    if "road" in sides:
        return "road"
    if "green" in sides:
        return "scenery"
    return "other"


def main(argv):
    if len(argv) != 3:
        raise SystemExit("usage: stroke_classes.py VRP2 VRS1")
    scenes = read_vrp2(argv[1])
    cutoffs, blocks = read_vrs1(argv[2])
    if len(scenes) != len(blocks):
        raise SystemExit("VRP2 and VRS1 have different scene counts")

    sums = [{name: 0 for name in ("road", "scenery", "other", "total")}
            for _ in cutoffs]
    for scene, (_, polys) in enumerate(scenes):
        colours, painted = paint_scene(polys)
        for c in range(len(cutoffs)):
            counts = sums[c]
            for line in blocks[scene][c]:
                for i in range(len(line) - 1):
                    counts[stroke_class(colours, painted, line[i], line[i + 1])] += 1
                    counts["total"] += 1

    n_scenes = len(scenes)
    per_cutoff = []
    for c, cutoff in enumerate(cutoffs):
        entry = {"cutoff": cutoff}
        for name in ("road", "scenery", "other", "total"):
            entry[name] = round(sums[c][name] / n_scenes, 4)
        per_cutoff.append(entry)
    print(json.dumps({"per_cutoff": per_cutoff}, sort_keys=True))


if __name__ == "__main__":
    main(sys.argv)
