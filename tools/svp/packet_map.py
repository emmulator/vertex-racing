#!/usr/bin/env python3
"""Measure the SVP packet-word to screen-pixel map about the screen centre.

For each of the 150 scenes (scene k = race frames 4k..4k+3, compared with
frame 4k+3) this script grid-searches the three-parameter map

    x_px = cx + s * x_word
    y_px = cy - s * y_word

with s in [0.85, 1.15] step 0.01, cx in [118, 138], cy in [95, 120], and picks
the point that maximises task 9's edge F1 against packet_render_check's
dedithered flat-colour boundaries in the 3D viewport.

The packet outlines are rendered once per scale on a canvas that extends past
the viewport, then integer-translated to each (cx, cy) grid point.  A crop of
the canvas is the exact frame-space edge image for that shift, because the
canvas covers every base coordinate the crop can sample and the translation is
an integer number of pixels.  The F1 is computed from the same quantities task
9 uses: X = |e & dilate1(b)| and Ne = |e|, Nb = |b|, so precision = X/Ne,
recall = X/Nb and F1 = 2*X/(Ne+Nb).

Run: python3 tools/svp/packet_map.py  (prints one JSON object)
"""
import json
import os
import sys

import numpy as np
from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)

import render_packets as rp  # noqa: E402
import packet_render_check as prc  # noqa: E402

FRAMES_NPY = os.path.join(ROOT, "local/svp/frames600.npy")
FRAME_OFFSET = 3
FRAME_SIZE = rp.FRAME_SIZE
VIEW_W, VIEW_H = FRAME_SIZE

# Search grid.
S_STEPS = 31            # 0.85 .. 1.15 in 0.01 steps
CX_MIN, CX_MAX = 118, 138
CY_MIN, CY_MAX = 95, 120
FIXED_S, FIXED_CX, FIXED_CY = 1.0, 128, 107

# Rendering canvas: base coordinates are s*x_word and -s*y_word, drawn at
# (PAD_X + s*x_word, PAD_Y - s*y_word).  This window covers the union of all
# crops over the grid (base x in [-138, 138], base y in [-120, 128]) with a
# margin so clipping happens outside the sampled crop.
PAD_X, PAD_Y = 160, 150
CANVAS_W, CANVAS_H = 320, 310


def scene_of(frame_idx):
    """Scene k's packets are the four race frames 4k..4k+3."""
    return frame_idx // 4


def render_base(polygons, scale):
    """Outline every packet on the canvas at the given scale (origin shift 0)."""
    im = Image.new("1", (CANVAS_W, CANVAS_H), 0)
    draw = ImageDraw.Draw(im)
    for poly in polygons:
        pts = [(PAD_X + scale * x, PAD_Y - scale * y) for x, y in poly]
        pts.append(pts[0])
        draw.line(pts, fill=1, width=1)
    return np.asarray(im, dtype=bool)


def score(edge_canvas, mask, boundary_dil, n_boundary, cx, cy):
    """Edge F1 for one (cx, cy) shift of the canvas edge image."""
    y0 = PAD_Y - cy
    x0 = PAD_X - cx
    crop = edge_canvas[y0:y0 + VIEW_H, x0:x0 + VIEW_W]
    e = crop & mask
    n_edge = int(np.count_nonzero(e))
    x = int(np.count_nonzero(e & boundary_dil))
    if n_edge == 0 or x == 0:
        return 0.0
    return 2.0 * x / (n_edge + n_boundary)


def percentiles(values, which):
    a = np.asarray(values, dtype=float)
    return {name: round(float(np.percentile(a, p)), 4) for name, p in which}


def main():
    frames = np.load(FRAMES_NPY, mmap_mode="r")
    scenes = rp.load_all_packets()

    fit_s, fit_cx, fit_cy = [], [], []
    fixed_f1, fit_f1 = [], []
    scenes_at_bound = 0
    checked = 0

    for scene, polygons in enumerate(scenes):
        frame_idx = 4 * scene + FRAME_OFFSET
        if frame_idx >= len(frames) or not polygons:
            continue

        boundary, mask = prc.boundary_mask(frames[frame_idx])
        if boundary.sum() == 0:
            continue
        boundary_dil = prc.dilate1(boundary)
        n_boundary = int(boundary.sum())

        best_f1 = -1.0
        best = None
        fixed = None
        for i in range(S_STEPS):
            scale = (85 + i) / 100.0
            edge_canvas = render_base(polygons, scale)
            if i == S_STEPS // 2:  # scale 1.00
                fixed = score(edge_canvas, mask, boundary_dil, n_boundary,
                              FIXED_CX, FIXED_CY)
            for cy in range(CY_MIN, CY_MAX + 1):
                for cx in range(CX_MIN, CX_MAX + 1):
                    f1 = score(edge_canvas, mask, boundary_dil, n_boundary, cx, cy)
                    if f1 > best_f1:
                        best_f1 = f1
                        best = (scale, cx, cy)

        if fixed is None:
            raise RuntimeError("fixed map scale 1.00 was not searched")
        fit_s.append(best[0])
        fit_cx.append(best[1])
        fit_cy.append(best[2])
        fixed_f1.append(fixed)
        fit_f1.append(best_f1)
        checked += 1

        if (best[0] in (0.85, 1.15)
                or best[1] in (CX_MIN, CX_MAX)
                or best[2] in (CY_MIN, CY_MAX)):
            scenes_at_bound += 1

    out = {
        "scenes": checked,
        "s": percentiles(fit_s, (("median", 50), ("p10", 10), ("p90", 90))),
        "cx": percentiles(fit_cx, (("median", 50), ("p10", 10), ("p90", 90))),
        "cy": percentiles(fit_cy, (("median", 50), ("p10", 10), ("p90", 90))),
        "f1_at_fixed": percentiles(fixed_f1, (("median", 50), ("p10", 10))),
        "f1_at_fit": percentiles(fit_f1, (("median", 50), ("p10", 10))),
        "scenes_at_bound": scenes_at_bound,
        "notes": [
            "Scene k is race frame 4k+%d; only scenes with packets and a non-empty "
            "edge image are scored." % FRAME_OFFSET,
            "Per-scene grid: s in 0.85..1.15 step 0.01, cx in 118..138 step 1, "
            "cy in 95..120 step 1; the map is x_px = cx + s*x_word, "
            "y_px = cy - s*y_word.",
            "The metric is packet_render_check's dedithered flat-colour boundaries "
            "in the 3D viewport: e = rendered packet edges masked to the viewport, "
            "b = frame boundaries, X = |e & dilate1(b)|, Ne = |e|, Nb = |b|, "
            "F1 = 2*X/(Ne+Nb).",
            "Packet outlines are drawn in log (painter's) order as closed polylines; "
            "a per-scale canvas covers every shift, so integer translations give the "
            "exact frame-space edge image without re-rendering per grid point.",
            "f1_at_fixed is the same metric at s=1, cx=128, cy=107 for every scene; "
            "that point is inside the grid, so f1_at_fit is never below it.",
            "scenes_at_bound counts scenes whose best s, cx or cy lies on a search "
            "boundary (s 0.85/1.15, cx 118/138, cy 95/120).",
        ],
    }
    print(json.dumps(out, indent=1, sort_keys=True))


if __name__ == "__main__":
    main()
