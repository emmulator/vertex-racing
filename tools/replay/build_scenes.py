#!/usr/bin/env python3
"""Build local/replay/SCENES.BIN: the 150 race scenes as stroke lists (v2).

This is task 25's converter v2.  It imports task 18's modules
(tools/svp/edge_budget_px.py + tools/svp/edge_budget.py) for the pixel map,
clipping, area, sampling and coverage tests, but changes the draw rules:

1. Back faces: a polygon is used only if the shoelace signed area of its
   mapped, unclipped screen points (y down) is below -1e-9.  Back-facing and
   edge-on polygons draw nothing and occlude nothing.  The clipped-area
   cutoff still drops small polygons completely.
2. Visible parts: for each clipped edge of a used polygon, every sample is
   tested with covered_by_any(); each maximal run of uncovered samples becomes
   one segment between the run's rounded pixel ends.  Same-pixel segments and
   exact duplicate pixel pairs are dropped.
3. Chains: the greedy chain rule (start each unused edge, extend from its
   right end then its left end, first unused edge in adjacency order) on the
   rounded pixel endpoints.
4. Order: from (128, 112), repeatedly take the remaining chain whose nearest
   end is closest, reversing it when its last point is nearer; ties go to the
   lower chain index, then the first point.  Long chains are split at 255
   points, repeating the joint.

Run: python3 tools/replay/build_scenes.py  (writes local/replay/SCENES.BIN and
prints one JSON object)
"""
import json
import math
import os
import struct
import sys
from collections import defaultdict

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, "tools", "svp"))

import edge_budget as eb  # noqa: E402
import edge_budget_px as ebp  # noqa: E402
import render_packets as rp  # noqa: E402

THRESHOLDS = tuple(ebp.THRESHOLDS)          # (0, 4, 16, 64)
MAGIC = b"VRS1"
OUT_PATH = os.path.join(ROOT, "local", "replay", "SCENES.BIN")
MAX_POINTS = 255
MIN_POINTS = 2
MAX_X = 255
MAX_Y = 223
HEADER_BYTES = 4 + 2 + 1 + len(THRESHOLDS)


def _key(point):
    """Task 18's chain endpoint key: coordinates rounded to 6 decimals."""
    return (round(point[0], 6), round(point[1], 6))


def _pixel(key):
    """Round a clipped coordinate and clamp it to the file's u8 range."""
    x = int(math.floor(key[0] + 0.5))
    y = int(math.floor(key[1] + 0.5))
    return (min(MAX_X, max(0, x)), min(MAX_Y, max(0, y)))


def signed_area(points):
    """Shoelace signed area in screen pixels, y down (positive is one facing)."""
    acc = 0.0
    n = len(points)
    for i, (x1, y1) in enumerate(points):
        x2, y2 = points[(i + 1) % n]
        acc += x1 * y2 - x2 * y1
    return 0.5 * acc


def scene_entries(polygons, w, h):
    """Map, clip and sample one scene's polygons with their signed areas."""
    entries = []
    for poly in polygons:
        mapped = ebp.map_polygon(poly)
        facing = signed_area(mapped)
        clipped = eb.clip_polygon(mapped, w, h)
        area = eb.polygon_area(clipped)
        segments = []
        n = len(mapped)
        for i in range(n):
            seg = eb.clip_segment(mapped[i], mapped[(i + 1) % n], w, h)
            if seg is None:
                continue
            segments.append((seg[0], seg[1], eb.edge_samples(seg[0], seg[1])))
        entries.append((facing, area, clipped, segments))
    return entries


def visible_segments(entries, threshold):
    """Painter's-order visible parts as rounded pixel segments (v2 rules)."""
    later = []
    segments = []
    seen = set()
    for facing, area, clipped, edge_list in reversed(entries):
        if not facing < -1e-9:
            continue
        if area < threshold:
            continue
        for a, b, samples in edge_list:
            covered = [eb.covered_by_any(p, later) for p in samples]
            i = 0
            while i < len(samples):
                if covered[i]:
                    i += 1
                    continue
                j = i
                while j + 1 < len(samples) and not covered[j + 1]:
                    j += 1
                p0 = _pixel(samples[i])
                p1 = _pixel(samples[j])
                i = j + 1
                if p0 == p1:
                    continue
                pair = (p0, p1) if p0 <= p1 else (p1, p0)
                if pair in seen:
                    continue
                seen.add(pair)
                segments.append((p0, p1))
        if area > 1e-9 and len(clipped) >= 3:
            xs = [p[0] for p in clipped]
            ys = [p[1] for p in clipped]
            later.append((min(xs), min(ys), max(xs), max(ys), clipped))
    return segments


def greedy_chains(edges):
    """Greedy chain decomposition of the rounded pixel segments.

    Start at each unused edge, extend the trail from its right end, then from
    its left end, always taking the first unused edge in adjacency-list order.
    Endpoints are the rounded pixel pairs themselves.
    """
    if not edges:
        return []
    adj = defaultdict(list)
    for eid, (a, b) in enumerate(edges):
        adj[_key(a)].append(eid)
        adj[_key(b)].append(eid)
    used = [False] * len(edges)
    chains = []
    for start in range(len(edges)):
        if used[start]:
            continue
        used[start] = True
        a, b = edges[start]
        left = _key(a)
        right = _key(b)
        points = [left, right]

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
            ka, kb = _key(a2), _key(b2)
            if ka == right:
                points.append(kb)
                right = kb
            else:
                points.append(ka)
                right = ka

        before = []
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
            ka, kb = _key(a2), _key(b2)
            if ka == left:
                before.append(kb)
                left = kb
            else:
                before.append(ka)
                left = ka

        chains.append(list(reversed(before)) + points)
    return chains


def order_chains(chains, start=(128, 112)):
    """Order chains by nearest end from start; reverse when the last is nearer.

    Ties go to the lower chain index, and within a chain to the first point.
    """
    remaining = list(chains)
    ordered = []
    pos = start
    while remaining:
        best = None
        best_index = 0
        for index, chain in enumerate(remaining):
            first = chain[0]
            last = chain[-1]
            d_first = math.hypot(first[0] - pos[0], first[1] - pos[1])
            d_last = math.hypot(last[0] - pos[0], last[1] - pos[1])
            if d_first <= d_last:
                candidate = (d_first, index, 0)
            else:
                candidate = (d_last, index, 1)
            if best is None or candidate < best:
                best = candidate
                best_index = index
        chain = remaining.pop(best_index)
        if best[2] == 1:
            chain = list(reversed(chain))
        ordered.append(chain)
        pos = chain[-1]
    return ordered


def split_chain(points, max_points=MAX_POINTS):
    """Split a long chain into pieces of at most max_points, repeating the joint.

    Repeating the split vertex keeps every stroke: piece k ends at the vertex
    where piece k+1 starts, so the sum of (len - 1) is still len(original) - 1.
    """
    if len(points) <= max_points:
        return [points]
    pieces = []
    start = 0
    while start < len(points) - 1:
        piece = points[start:start + max_points]
        pieces.append(piece)
        if len(piece) < max_points:
            break
        start += max_points - 1
    return pieces


def encode_block(polylines):
    """u16 polyline count, then u8 point count and (u8 x, u8 y) points."""
    out = bytearray(struct.pack("<H", len(polylines)))
    for points in polylines:
        out.append(len(points))
        for key in points:
            x, y = _pixel(key)
            out.append(x)
            out.append(y)
    return bytes(out)


def _stats(values):
    return {
        "mean": round(sum(values) / len(values), 4),
        "max": round(max(values), 4),
    }


def block_lengths(polylines, start=(128, 112)):
    """Return (lit px, blank px) for one scene block in file order."""
    lit = 0.0
    blank = 0.0
    pos = start
    for points in polylines:
        blank += math.hypot(points[0][0] - pos[0], points[0][1] - pos[1])
        for a, b in zip(points, points[1:]):
            lit += math.hypot(b[0] - a[0], b[1] - a[1])
        pos = points[-1]
    return lit, blank


def main():
    scenes = rp.load_all_packets()
    w, h = rp.FRAME_SIZE
    n_scenes = len(scenes)
    if n_scenes != 150 or tuple(THRESHOLDS) != (0, 4, 16, 64):
        raise SystemExit("unexpected scene or threshold set")

    # blocks[scene][threshold] = list of polylines, each a list of (x, y)
    # rounded pixel endpoints in final draw order.
    blocks = [[None] * len(THRESHOLDS) for _ in range(n_scenes)]
    for scene_index, polygons in enumerate(scenes):
        entries = scene_entries(polygons, w, h)
        for threshold_index, threshold in enumerate(THRESHOLDS):
            segments = visible_segments(entries, threshold)
            chains = order_chains(greedy_chains(segments))
            polylines = []
            for chain in chains:
                polylines.extend(split_chain(chain))
            # Every non-first point is one stroke, so the block's strokes must
            # equal the number of visible pixel segments that went in.
            if sum(len(p) - 1 for p in polylines) != len(segments):
                raise SystemExit(
                    f"stroke mismatch: scene {scene_index} cutoff {threshold}")
            blocks[scene_index][threshold_index] = polylines

    threshold_count = len(THRESHOLDS)
    data_start = HEADER_BYTES + n_scenes * threshold_count * 4
    offsets = [0] * (n_scenes * threshold_count)
    payload = []
    cursor = data_start
    for scene_index in range(n_scenes):
        for threshold_index in range(threshold_count):
            block = encode_block(blocks[scene_index][threshold_index])
            offsets[scene_index * threshold_count + threshold_index] = cursor
            payload.append(block)
            cursor += len(block)

    header = MAGIC + struct.pack("<HB", n_scenes, threshold_count) + bytes(THRESHOLDS)
    data = header + struct.pack(f"<{len(offsets)}I", *offsets) + b"".join(payload)

    per_threshold = []
    for threshold_index, threshold in enumerate(THRESHOLDS):
        strokes = []
        polylines = []
        points = []
        lit_px = []
        blank_px = []
        for scene_index in range(n_scenes):
            block = blocks[scene_index][threshold_index]
            strokes.append(sum(len(p) - 1 for p in block))
            polylines.append(len(block))
            points.append(sum(len(p) for p in block))
            lit, blank = block_lengths(block)
            lit_px.append(lit)
            blank_px.append(blank)
        per_threshold.append({
            "min_area_px": threshold,
            "strokes": _stats(strokes),
            "polylines": _stats(polylines),
            "points": _stats(points),
            "lit_px": _stats(lit_px),
            "blank_px": _stats(blank_px),
        })

    out = {
        "scenes": n_scenes,
        "thresholds": list(THRESHOLDS),
        "per_threshold": per_threshold,
        "file_bytes": len(data),
        "notes": [
            "Little-endian header: magic VRS1, u16 scene count 150, u8 threshold "
            "count 4, thresholds 0,4,16,64, then a u32 offset table indexed "
            "[scene][threshold].",
            "Each block is a u16 polyline count; each polyline is a u8 point "
            "count (2..255) followed by that many (u8 x, u8 y) screen pixels, "
            "x 0..255, y 0..223, y down.",
            "A polyline's first point is the blanked move and every further "
            "point is one stroke, so an N-point polyline draws N-1 strokes.",
            "Scene k is race frames 4k..4k+3; the 150 scenes come from "
            "local/svp/pmwrites.npz through render_packets.load_all_packets.",
            "Back faces: only polygons whose mapped, unclipped shoelace signed "
            "area (screen pixels, y down) is below -1e-9 are used; back-facing "
            "and edge-on polygons draw nothing and occlude nothing.",
            "Visible parts: each maximal run of uncovered edge_samples() samples "
            "is cut at its first and last sample, rounded to pixels with the "
            "existing _pixel; same-pixel segments and exact duplicate pixel "
            "pairs (unordered, first kept) are dropped.",
            "Chains use the greedy rule on the rounded pixel endpoints; the "
            "final order repeatedly takes the remaining chain with the nearest "
            "end from (128,112), reversing a chain whose last point is nearer.",
            "Chains longer than 255 points are split into overlapping pieces "
            "that repeat the split vertex, so the stroke count is unchanged.",
            "lit_px is the sum of stroke lengths per scene; blank_px is the sum "
            "of blanked-move lengths from (128,112) through the block in file "
            "order, both in screen pixels.",
            "Coordinates are rounded to the nearest pixel and clamped to "
            "0..255 / 0..223 after clipping.",
        ],
    }

    os.makedirs(os.path.dirname(OUT_PATH), exist_ok=True)
    with open(OUT_PATH, "wb") as f:
        f.write(data)
    print(json.dumps(out, indent=1, sort_keys=True))


if __name__ == "__main__":
    main()
