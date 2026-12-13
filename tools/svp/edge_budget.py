#!/usr/bin/env python3
"""Stroke budget per scene from the SVP geometry overlays' polygon packets.

Reads local/svp/pmwrites.npz through task 9's render_packets module, applies
painter's order (later packets draw over earlier ones), removes polygon edges
that are fully covered by later polygons or lie off screen, chains the
remaining visible edges into polylines, and prints one JSON object with the
per-threshold stroke, jump and command budgets.

Scene k is the four 60 Hz race frames 4k..4k+3 (150 scenes).  A visible edge is
one stroke; a greedy chain of visible edges costs one blanked jump.  The UVMC2
cost model is 13 commands per stroke plus 5 per jump.
"""
import json
import math
import os
import sys
from collections import defaultdict

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)

import render_packets as rp  # noqa: E402

THRESHOLDS = (0, 4, 16, 64)
SAMPLES_PER_PX = 4


def _intersect_axis(a, b, axis, bound):
    """Intersection of segment a-b with the axis-aligned line axis=bound."""
    if axis == 0:
        denom = b[0] - a[0]
        if abs(denom) < 1e-12:
            return (bound, a[1])
        t = (bound - a[0]) / denom
        return (bound, a[1] + t * (b[1] - a[1]))
    denom = b[1] - a[1]
    if abs(denom) < 1e-12:
        return (a[0], bound)
    t = (bound - a[1]) / denom
    return (a[0] + t * (b[0] - a[0]), bound)


def clip_polygon(poly, w, h):
    """Sutherland-Hodgman clip of a polygon to the screen rectangle."""
    pts = [(float(x), float(y)) for x, y in poly]
    for axis, bound, keep_ge in ((0, 0.0, True), (0, float(w), False),
                                 (1, 0.0, True), (1, float(h), False)):
        if not pts:
            break
        out = []
        prev = pts[-1]
        prev_in = prev[axis] >= bound if keep_ge else prev[axis] <= bound
        for cur in pts:
            cur_in = cur[axis] >= bound if keep_ge else cur[axis] <= bound
            if cur_in:
                if not prev_in:
                    out.append(_intersect_axis(prev, cur, axis, bound))
                out.append(cur)
            elif prev_in:
                out.append(_intersect_axis(prev, cur, axis, bound))
            prev = cur
            prev_in = cur_in
        pts = out
    return pts


def polygon_area(poly):
    """Absolute shoelace area, in square screen pixels."""
    if len(poly) < 3:
        return 0.0
    acc = 0.0
    for i, (x1, y1) in enumerate(poly):
        x2, y2 = poly[(i + 1) % len(poly)]
        acc += x1 * y2 - x2 * y1
    return abs(acc) * 0.5


def clip_segment(a, b, w, h):
    """Liang-Barsky clip of segment a-b to the screen; None if fully outside."""
    x1, y1 = a
    x2, y2 = b
    dx = x2 - x1
    dy = y2 - y1
    t0, t1 = 0.0, 1.0
    for p, q in ((-dx, x1), (dx, w - x1), (-dy, y1), (dy, h - y1)):
        if abs(p) < 1e-12:
            if q < 0.0:
                return None
            continue
        r = q / p
        if p < 0.0:
            if r > t1:
                return None
            if r > t0:
                t0 = r
        else:
            if r < t0:
                return None
            if r < t1:
                t1 = r
    if t1 - t0 <= 1e-9:
        return None
    return ((x1 + t0 * dx, y1 + t0 * dy), (x1 + t1 * dx, y1 + t1 * dy))


def edge_samples(a, b):
    """Points every 1/4 px along a clipped segment, including both ends."""
    dx = b[0] - a[0]
    dy = b[1] - a[1]
    length = math.hypot(dx, dy)
    n = max(1, int(math.ceil(length * SAMPLES_PER_PX)))
    ts = np.linspace(0.0, 1.0, n + 1)
    return [(a[0] + t * dx, a[1] + t * dy) for t in ts]


def point_in_polygon(p, poly):
    """Ray-cast test; points on the boundary count as inside."""
    x, y = p
    inside = False
    n = len(poly)
    for i in range(n):
        x1, y1 = poly[i]
        x2, y2 = poly[(i + 1) % n]
        cross = (x2 - x1) * (y - y1) - (y2 - y1) * (x - x1)
        if (abs(cross) < 1e-6
                and min(x1, x2) - 1e-6 <= x <= max(x1, x2) + 1e-6
                and min(y1, y2) - 1e-6 <= y <= max(y1, y2) + 1e-6):
            return True
        if (y1 > y) != (y2 > y):
            xint = x1 + (y - y1) * (x2 - x1) / (y2 - y1)
            if xint > x:
                inside = not inside
    return inside


def covered_by_any(p, later):
    """True if p is inside or on the boundary of any later polygon."""
    x, y = p
    for x0, y0, x1, y1, poly in later:
        if not (x0 - 1e-6 <= x <= x1 + 1e-6 and y0 - 1e-6 <= y <= y1 + 1e-6):
            continue
        if point_in_polygon(p, poly):
            return True
    return False


def edge_visible(samples, later):
    """An edge is visible unless every sampled point is covered by later fills."""
    n = len(samples)
    # Try the midpoint and the endpoints first: most visible edges are only
    # partly covered, so this finds an uncovered point immediately.
    for i in (n // 2, 0, n - 1):
        if not covered_by_any(samples[i], later):
            return True
    for p in samples:
        if not covered_by_any(p, later):
            return True
    return False


def greedy_jumps(edges):
    """Chain undirected edges greedily; return the number of polylines."""
    if not edges:
        return 0
    adj = defaultdict(list)
    for eid, (a, b) in enumerate(edges):
        ka = (round(a[0], 6), round(a[1], 6))
        kb = (round(b[0], 6), round(b[1], 6))
        adj[ka].append(eid)
        adj[kb].append(eid)
    used = [False] * len(edges)
    jumps = 0
    for start in range(len(edges)):
        if used[start]:
            continue
        used[start] = True
        jumps += 1
        a, b = edges[start]
        left = (round(a[0], 6), round(a[1], 6))
        right = (round(b[0], 6), round(b[1], 6))
        # Extend the trail from both ends, one unused edge at a time.
        while True:
            nxt = None
            for eid in adj[right]:
                if not used[eid]:
                    nxt = eid
                    break
            if nxt is None:
                break
            used[nxt] = True
            a2, b2 = edges[nxt]
            ka = (round(a2[0], 6), round(a2[1], 6))
            kb = (round(b2[0], 6), round(b2[1], 6))
            right = kb if ka == right else ka
        while True:
            nxt = None
            for eid in adj[left]:
                if not used[eid]:
                    nxt = eid
                    break
            if nxt is None:
                break
            used[nxt] = True
            a2, b2 = edges[nxt]
            ka = (round(a2[0], 6), round(a2[1], 6))
            kb = (round(b2[0], 6), round(b2[1], 6))
            left = kb if ka == left else ka
    return jumps


def stats(values):
    a = np.asarray(values, dtype=float)
    return {
        "mean": round(float(a.mean()), 4),
        "p90": round(float(np.percentile(a, 90)), 4),
        "max": int(a.max()),
    }


def analyse_scene(polygons, w, h):
    """Return raw edges and per-threshold (strokes, jumps) for one scene."""
    raw_edges = sum(len(poly) for poly in polygons)

    entries = []
    for poly in polygons:
        mapped = rp.map_polygon(poly)
        clipped = clip_polygon(mapped, w, h)
        area = polygon_area(clipped)
        segments = []
        n = len(mapped)
        for i in range(n):
            seg = clip_segment(mapped[i], mapped[(i + 1) % n], w, h)
            if seg is None:
                continue
            segments.append((seg[0], seg[1], edge_samples(seg[0], seg[1])))
        entries.append((area, clipped, segments))

    results = {}
    for threshold in THRESHOLDS:
        later = []
        visible = []
        # Painter's order: later packets draw over earlier ones, so walk the
        # log backwards and test an edge against the fills of later polygons.
        for area, clipped, segments in reversed(entries):
            if area < threshold:
                continue
            for a, b, samples in segments:
                if edge_visible(samples, later):
                    visible.append((a, b))
            if area > 1e-9 and len(clipped) >= 3:
                xs = [p[0] for p in clipped]
                ys = [p[1] for p in clipped]
                later.append((min(xs), min(ys), max(xs), max(ys), clipped))
        results[threshold] = (len(visible), greedy_jumps(visible))
    return raw_edges, results


def main():
    scenes = rp.load_all_packets()
    w, h = rp.FRAME_SIZE
    n_scenes = len(scenes)

    raw = []
    per_threshold = {t: {"strokes": [], "jumps": []} for t in THRESHOLDS}
    for polygons in scenes:
        raw_edges, results = analyse_scene(polygons, w, h)
        raw.append(raw_edges)
        for threshold, (strokes, jumps) in results.items():
            per_threshold[threshold]["strokes"].append(strokes)
            per_threshold[threshold]["jumps"].append(jumps)

    thresholds = []
    for threshold in THRESHOLDS:
        strokes = per_threshold[threshold]["strokes"]
        jumps = per_threshold[threshold]["jumps"]
        commands = [13 * s + 5 * j for s, j in zip(strokes, jumps)]
        thresholds.append({
            "min_area_px": threshold,
            "strokes": stats(strokes),
            "jumps": stats(jumps),
            "commands": stats(commands),
        })

    out = {
        "scenes": n_scenes,
        "thresholds": thresholds,
        "raw": {
            "edges_per_scene": {
                "mean": round(float(np.mean(raw)), 4),
                "max": int(max(raw)),
            },
        },
        "assumptions": [
            "Scene k is the four consecutive 60 Hz race frames 4k..4k+3; the 600-frame log gives 150 scenes.",
            "Packet order in the log is painter's order: later packets draw over earlier ones, so visible edges are found by walking the polygons backwards.",
            "Packet (x, y) words map to screen pixels with task 9's affine map x = 134 + x/26, y = 99 - y/19, clipped to the 256x224 frame.",
            "Polygon area is the clipped on-screen area in square pixels (shoelace after Sutherland-Hodgman clipping); polygons with area < min_area_px are dropped before visibility, so they neither draw nor occlude.",
            "An edge is visible unless every point sampled along its clipped on-screen segment (about 4 samples per pixel) is inside or on the boundary of a later kept polygon's clipped fill; zero-area polygons have no fill and cannot occlude.",
            "A visible edge is drawn as its whole on-screen segment, not split at partial occlusion; it costs one stroke.",
            "Visible edges are chained greedily through shared clipped endpoints, extending each trail from both ends; each chain costs one blanked jump.",
            "Raw edges are all polygon perimeter edges (3 per triangle, 4 per quad) before area, visibility or on-screen removal; shared edges are counted once per polygon, not deduplicated.",
            "Commands = 13 x strokes + 5 x jumps, the UVMC2 SDK's flat stroke and blanked-jump costs.",
        ],
    }
    print(json.dumps(out, indent=1, sort_keys=True))


if __name__ == "__main__":
    main()
