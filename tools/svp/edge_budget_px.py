#!/usr/bin/env python3
"""Stroke budget per scene from the SVP polygon packets, in screen pixels.

This repeats task 10's method (tools/svp/edge_budget.py, imported unchanged)
with the packet-to-pixel map measured by task 17.  Task 17 found that its
per-scene s and cx are not stable by its own criteria, so the plan's fallback
map is used: s = 1, cx = 128, cy = 107 on the 256x224 frame, i.e.

    x_px = 128 + x_word
    y_px = 107 - y_word

The scene definition, painter's-order visibility test, greedy chaining and the
13-commands-per-stroke / 5-per-jump cost model are task 10's.  A horizon_band
entry repeats the threshold-4 counts after dropping edges whose both clipped
endpoints lie at or within 6 px below the scene's horizon row.

The horizon row of a scene is the median of the rows in the top half of the
frame (rows 0..111) that hold the most mapped packet-edge pixels.

Run: python3 tools/svp/edge_budget_px.py  (prints one JSON object)
"""
import json
import os
import sys

import numpy as np
from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)

import edge_budget as eb  # noqa: E402
import render_packets as rp  # noqa: E402

THRESHOLDS = (0, 4, 16, 64)

# Task 17's medians are s=1.01, cx=129, cy=111, but task 17 reports s and cx
# outside its stability window (p10..p90 widths 0.08 and 8.2 px), so this uses
# the plan's fallback map.
MAP_S = 1.0
MAP_CX = 128.0
MAP_CY = 107.0

HORIZON_BAND_PX = 6


def map_polygon(poly):
    """Map packet words to screen pixels with task 17's single map."""
    return [(MAP_CX + MAP_S * x, MAP_CY - MAP_S * y) for x, y in poly]


def horizon_row(polygons, w, h):
    """Median row of the top half with the most mapped packet-edge pixels."""
    im = Image.new("1", (w, h), 0)
    draw = ImageDraw.Draw(im)
    for poly in polygons:
        pts = map_polygon(poly)
        pts.append(pts[0])
        draw.line(pts, fill=1, width=1)
    arr = np.asarray(im, dtype=bool)
    counts = arr[:h // 2].sum(axis=1)
    top = int(counts.max())
    rows = np.flatnonzero(counts == top)
    if rows.size == 0 or top == 0:
        return None
    return int(round(float(np.median(rows))))


def analyse_scene(polygons, w, h):
    """Raw edges, per-threshold (strokes, jumps), threshold-4 visible edges."""
    raw_edges = sum(len(poly) for poly in polygons)

    entries = []
    for poly in polygons:
        mapped = map_polygon(poly)
        clipped = eb.clip_polygon(mapped, w, h)
        area = eb.polygon_area(clipped)
        segments = []
        n = len(mapped)
        for i in range(n):
            seg = eb.clip_segment(mapped[i], mapped[(i + 1) % n], w, h)
            if seg is None:
                continue
            segments.append((seg[0], seg[1], eb.edge_samples(seg[0], seg[1])))
        entries.append((area, clipped, segments))

    results = {}
    visible_at_4 = []
    for threshold in THRESHOLDS:
        later = []
        visible = []
        # Painter's order: later packets draw over earlier ones, so walk the
        # log backwards and test an edge against the fills of later polygons.
        for area, clipped, segments in reversed(entries):
            if area < threshold:
                continue
            for a, b, samples in segments:
                if eb.edge_visible(samples, later):
                    visible.append((a, b))
            if area > 1e-9 and len(clipped) >= 3:
                xs = [p[0] for p in clipped]
                ys = [p[1] for p in clipped]
                later.append((min(xs), min(ys), max(xs), max(ys), clipped))
        results[threshold] = (len(visible), eb.greedy_jumps(visible))
        if threshold == 4:
            visible_at_4 = visible
    return raw_edges, results, visible_at_4


def main():
    scenes = rp.load_all_packets()
    w, h = rp.FRAME_SIZE
    n_scenes = len(scenes)

    raw = []
    per_threshold = {t: {"strokes": [], "jumps": []} for t in THRESHOLDS}
    band_strokes, band_jumps, band_dropped = [], [], []
    band_rows = []
    band_scenes = 0

    for polygons in scenes:
        raw_edges, results, visible4 = analyse_scene(polygons, w, h)
        raw.append(raw_edges)
        for threshold, (strokes, jumps) in results.items():
            per_threshold[threshold]["strokes"].append(strokes)
            per_threshold[threshold]["jumps"].append(jumps)

        # Horizon band at threshold 4: drop an edge when both clipped ends are
        # at or within HORIZON_BAND_PX below the scene's horizon row.
        row = horizon_row(polygons, w, h)
        if row is None:
            kept = visible4
            dropped = 0
        else:
            kept = [(a, b) for a, b in visible4
                    if not (row <= a[1] <= row + HORIZON_BAND_PX
                            and row <= b[1] <= row + HORIZON_BAND_PX)]
            dropped = len(visible4) - len(kept)
            band_rows.append(row)
            band_scenes += 1
        band_strokes.append(len(kept))
        band_jumps.append(eb.greedy_jumps(kept))
        band_dropped.append(dropped)

    thresholds = []
    for threshold in THRESHOLDS:
        strokes = per_threshold[threshold]["strokes"]
        jumps = per_threshold[threshold]["jumps"]
        commands = [13 * s + 5 * j for s, j in zip(strokes, jumps)]
        thresholds.append({
            "min_area_px": threshold,
            "strokes": eb.stats(strokes),
            "jumps": eb.stats(jumps),
            "commands": eb.stats(commands),
        })

    band_commands = [13 * s + 5 * j for s, j in zip(band_strokes, band_jumps)]
    horizon_stats = eb.stats(band_rows) if band_rows else None
    if horizon_stats is not None:
        horizon_stats["median"] = round(float(np.median(band_rows)), 4)
    horizon_band = {
        "min_area_px": 4,
        "band_px": HORIZON_BAND_PX,
        "scenes_with_horizon": band_scenes,
        "horizon_row": horizon_stats,
        "edges_dropped": eb.stats(band_dropped),
        "strokes": eb.stats(band_strokes),
        "jumps": eb.stats(band_jumps),
        "commands": eb.stats(band_commands),
    }

    out = {
        "scenes": n_scenes,
        "thresholds": thresholds,
        "horizon_band": horizon_band,
        "raw": {
            "edges_per_scene": {
                "mean": round(float(np.mean(raw)), 4),
                "max": int(max(raw)),
            },
        },
        "assumptions": [
            "Scene k is the four consecutive 60 Hz race frames 4k..4k+3; the 600-frame log gives 150 scenes.",
            "Packet order in the log is painter's order: later packets draw over earlier ones, so visible edges are found by walking the polygons backwards.",
            "Task 17's per-scene medians are s=1.01, cx=129, cy=111, but its stability test found s and cx outside the allowed spread (0.08 for s, 8.2 px for cx), so the plan's fallback map is used: s=1, x = 128 + x_word, y = 107 - y_word, clipped to the 256x224 frame.",
            "Polygon area is the clipped on-screen area in square pixels (shoelace after Sutherland-Hodgman clipping); polygons with area < min_area_px are dropped before visibility, so they neither draw nor occlude.",
            "An edge is visible unless every point sampled along its clipped on-screen segment (about 4 samples per pixel) is inside or on the boundary of a later kept polygon's clipped fill; zero-area polygons have no fill and cannot occlude.",
            "A visible edge is drawn as its whole on-screen segment, not split at partial occlusion; it costs one stroke.",
            "Visible edges are chained greedily through shared clipped endpoints, extending each trail from both ends; each chain costs one blanked jump.",
            "Raw edges are all polygon perimeter edges (3 per triangle, 4 per quad) before area, visibility or on-screen removal; shared edges are counted once per polygon, not deduplicated.",
            "Commands = 13 x strokes + 5 x jumps, the UVMC2 SDK's flat stroke and blanked-jump costs.",
            "The budget is compared with the 300-stroke steady rule and Roger Boesch's 600-line shimmer level (the task-10 references), and with the UVMC2 SDK's 8,192-command list.",
            "The horizon row of a scene is the median row among the rows in the top half (0..111) that hold the most mapped packet-edge pixels; the horizon_band counts drop threshold-4 visible edges whose both clipped endpoints lie at or within 6 px below that row.",
            "When no mapped edge pixel falls in the top half, that scene has no horizon row and nothing is dropped there.",
        ],
    }
    print(json.dumps(out, indent=1, sort_keys=True))


if __name__ == "__main__":
    main()
