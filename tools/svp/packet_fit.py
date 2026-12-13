#!/usr/bin/env python3
"""Fit a per-scene affine map from packet words to screen pixels.

The global map from task 9 is x = 134 + x_word/26, y = 99 - y_word/19.  For
each of the 150 scenes (race frames 4k..4k+3, compared with frame 4k+3) this
script fits sx, sy, ox, oy of x = ox + x_word*sx, y = oy - y_word*sy by a
coarse-to-fine grid search that maximises F1 = 2PR/(P+R) of task 9's edge
precision and recall.  The global map is always evaluated and kept when it
ties or wins, so no scene can score below the global map.

It reuses render_packets.py for the packet loading and rendering, and
packet_render_check.py for the frame capture, the boundary mask and the edge
metric.  The 600 RGB frames are cached in local/svp/frames600.npy and the
boundary masks in local/svp/packet_fit_boundary.npz, both git-ignored.
"""
import hashlib
import json
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)

import render_packets as rp  # noqa: E402
import packet_render_check as prc  # noqa: E402

FRAMES_NPY = os.path.join(ROOT, "local/svp/frames600.npy")
BOUNDARY_NPZ = os.path.join(ROOT, "local/svp/packet_fit_boundary.npz")
N_SCENES = 150
FRAME_OFFSET = prc.FRAME_OFFSET

# Task 9's global map.
GLOBAL_SX = 1.0 / 26.0
GLOBAL_SY = 1.0 / 19.0
GLOBAL_OX = 134.0
GLOBAL_OY = 99.0

# Coarse grid: global scale x {0.50, 0.75, 1.00, 1.25, 1.50}; global offset
# plus {-24, -12, 0, 12, 24}.  This contains the global map exactly.
COARSE_SCALE_MULT = (0.50, 0.75, 1.00, 1.25, 1.50)
COARSE_OFFSETS = (-24.0, -12.0, 0.0, 12.0, 24.0)
# Refine around the coarse best: scale +/- 0.125 of the global scale, offset
# +/- 6 px, in 5 steps (half the coarse step).
REFINE_SCALE_DELTA = (-0.125, -0.0625, 0.0, 0.0625, 0.125)
REFINE_OFFSETS = (-6.0, -3.0, 0.0, 3.0, 6.0)
# Fine grid around the refined best: scale +/- 0.03125 of the global scale,
# offset +/- 1.5 px, in 3 steps.
FINE_SCALE_DELTA = (-0.03125, 0.0, 0.03125)
FINE_OFFSETS = (-1.5, 0.0, 1.5)


def load_frames():
    """Load the cached 600 frames, or capture and cache them once."""
    shape = (prc.N_FRAMES, rp.FRAME_SIZE[1], rp.FRAME_SIZE[0], 3)
    if os.path.exists(FRAMES_NPY):
        frames = np.load(FRAMES_NPY, allow_pickle=False)
        if frames.shape == shape and frames.dtype == np.uint8:
            return frames
    frames = prc.capture_frames()
    np.save(FRAMES_NPY, frames)
    return frames


def frame_fingerprint(frames):
    h = hashlib.sha1()
    h.update(str(frames.shape).encode("ascii"))
    h.update(frames.tobytes())
    return h.hexdigest()


def load_boundaries(frames):
    """Return [(boundary, viewport_mask, dilated_boundary)] per scene."""
    fp = frame_fingerprint(frames)
    if os.path.exists(BOUNDARY_NPZ):
        d = np.load(BOUNDARY_NPZ, allow_pickle=False)
        if "fingerprint" in d and str(d["fingerprint"]) == fp:
            b, mask, bd = d["b"], d["mask"], d["bd"]
            if b.shape[0] == N_SCENES:
                return [(b[k], mask[k], bd[k]) for k in range(N_SCENES)]
    b_list, mask_list, bd_list = [], [], []
    for k in range(N_SCENES):
        fr = 4 * k + FRAME_OFFSET
        b, mask = prc.boundary_mask(frames[fr])
        b_list.append(b)
        mask_list.append(mask)
        bd_list.append(prc.dilate1(b))
    np.savez(
        BOUNDARY_NPZ,
        fingerprint=np.array(fp),
        b=np.array(b_list),
        mask=np.array(mask_list),
        bd=np.array(bd_list),
    )
    return [(b_list[k], mask_list[k], bd_list[k]) for k in range(N_SCENES)]


def set_map(sx, sy, ox, oy):
    rp.SCREEN_X_SCALE = sx
    rp.SCREEN_Y_SCALE = sy
    rp.SCREEN_X_OFFSET = ox
    rp.SCREEN_Y_OFFSET = oy
    rp.SCREEN_Y_FLIP = True


def score(polygons, b, mask, bd, bsum, sx, sy, ox, oy):
    """Return task 9's edge precision, recall and F1 for one map."""
    set_map(sx, sy, ox, oy)
    e = rp.render_edges(polygons, mask=mask)
    esum = int(e.sum())
    if esum == 0 or bsum == 0:
        return 0.0, 0.0, 0.0
    p = float((e & bd).sum()) / esum
    ed = prc.dilate1(e)
    r = float((b & ed).sum()) / bsum
    f1 = 2.0 * p * r / (p + r) if p + r else 0.0
    return p, r, f1


def best_of(candidates, polygons, b, mask, bd, bsum):
    best = None
    for sx, sy, ox, oy in candidates:
        p, r, f1 = score(polygons, b, mask, bd, bsum, sx, sy, ox, oy)
        if best is None or f1 > best[0] + 1e-12:
            best = (f1, p, r, sx, sy, ox, oy)
    return best


def coarse_candidates():
    return [
        (GLOBAL_SX * sxm, GLOBAL_SY * sym, GLOBAL_OX + oxd, GLOBAL_OY + oyd)
        for sxm in COARSE_SCALE_MULT
        for sym in COARSE_SCALE_MULT
        for oxd in COARSE_OFFSETS
        for oyd in COARSE_OFFSETS
    ]


def around(best, scale_deltas, offset_deltas):
    _, _, _, sx, sy, ox, oy = best
    return [
        (sx + dsx * GLOBAL_SX, sy + dsy * GLOBAL_SY, ox + dox, oy + doy)
        for dsx in scale_deltas
        for dsy in scale_deltas
        for dox in offset_deltas
        for doy in offset_deltas
    ]


def fit_scene(polygons, b, mask, bd):
    """Fit one scene; always keep task 9's global map as a candidate."""
    bsum = int(b.sum())
    global_p, global_r, global_f1 = score(
        polygons, b, mask, bd, bsum, GLOBAL_SX, GLOBAL_SY, GLOBAL_OX, GLOBAL_OY
    )
    best = (global_f1, global_p, global_r, GLOBAL_SX, GLOBAL_SY, GLOBAL_OX, GLOBAL_OY)
    coarse = best_of(coarse_candidates(), polygons, b, mask, bd, bsum)
    if coarse[0] > best[0] + 1e-12:
        best = coarse
    refine = best_of(around(best, REFINE_SCALE_DELTA, REFINE_OFFSETS), polygons, b, mask, bd, bsum)
    if refine[0] > best[0] + 1e-12:
        best = refine
    fine = best_of(around(best, FINE_SCALE_DELTA, FINE_OFFSETS), polygons, b, mask, bd, bsum)
    if fine[0] > best[0] + 1e-12:
        best = fine
    return best, (global_p, global_r, global_f1)


def stats(values):
    a = np.asarray(values, dtype=float)
    return {
        "median": round(float(np.median(a)), 4),
        "p10": round(float(np.percentile(a, 10)), 4),
        "p90": round(float(np.percentile(a, 90)), 4),
    }


def main():
    frames = load_frames()
    scenes = rp.load_all_packets()
    bounds = load_boundaries(frames)

    fits = []
    global_scores = []
    for k in range(N_SCENES):
        fit, global_score = fit_scene(scenes[k], *bounds[k])
        fits.append(fit)
        global_scores.append(global_score)

    sx = [f[3] for f in fits]
    sy = [f[4] for f in fits]
    ox = [f[5] for f in fits]
    oy = [f[6] for f in fits]
    ratio = [f[4] / f[3] for f in fits]

    sx_lo = GLOBAL_SX * COARSE_SCALE_MULT[0]
    sx_hi = GLOBAL_SX * (COARSE_SCALE_MULT[-1] + REFINE_SCALE_DELTA[-1] + FINE_SCALE_DELTA[-1])
    sy_lo = GLOBAL_SY * COARSE_SCALE_MULT[0]
    sy_hi = GLOBAL_SY * (COARSE_SCALE_MULT[-1] + REFINE_SCALE_DELTA[-1] + FINE_SCALE_DELTA[-1])
    ox_lo = GLOBAL_OX + COARSE_OFFSETS[0] + REFINE_OFFSETS[0] + FINE_OFFSETS[0]
    ox_hi = GLOBAL_OX + COARSE_OFFSETS[-1] + REFINE_OFFSETS[-1] + FINE_OFFSETS[-1]
    oy_lo = GLOBAL_OY + COARSE_OFFSETS[0] + REFINE_OFFSETS[0] + FINE_OFFSETS[0]
    oy_hi = GLOBAL_OY + COARSE_OFFSETS[-1] + REFINE_OFFSETS[-1] + FINE_OFFSETS[-1]

    def at_bound(value, lo, hi):
        return abs(value - lo) < 1e-9 or abs(value - hi) < 1e-9

    sx_hits = sum(at_bound(v, sx_lo, sx_hi) for v in sx)
    sy_hits = sum(at_bound(v, sy_lo, sy_hi) for v in sy)
    ox_hits = sum(at_bound(v, ox_lo, ox_hi) for v in ox)
    oy_hits = sum(at_bound(v, oy_lo, oy_hi) for v in oy)

    out = {
        "scenes": N_SCENES,
        "frame_offset": FRAME_OFFSET,
        "global": {
            "precision_median": round(float(np.median([g[0] for g in global_scores])), 4),
            "recall_median": round(float(np.median([g[1] for g in global_scores])), 4),
            "f1_median": round(float(np.median([g[2] for g in global_scores])), 4),
        },
        "per_scene": {
            "sx": stats(sx),
            "sy": stats(sy),
            "ox": stats(ox),
            "oy": stats(oy),
            "precision_median": round(float(np.median([f[1] for f in fits])), 4),
            "recall_median": round(float(np.median([f[2] for f in fits])), 4),
            "f1_median": round(float(np.median([f[0] for f in fits])), 4),
        },
        "sy_over_sx": stats(ratio),
        "notes": [
            "Scene k is race frames 4k..4k+3 and is compared with frame 4k+3 (task 9's offset).",
            "Frames are cached in local/svp/frames600.npy; boundary masks in local/svp/packet_fit_boundary.npz.",
            "Metric is task 9's: flat-colour boundaries after dedithering and merging small regions, "
            "3D viewport only, HUD panels and letterbox excluded; P = rendered edge pixels within 1 px "
            "of a boundary, R = boundary pixels within 1 px of a rendered edge, F1 = 2PR/(P+R).",
            "The global map sx=1/26, sy=1/19, ox=134, oy=99 is evaluated for every scene and kept when "
            "it ties or wins, so per-scene F1 cannot be below the global map's.",
            "Coarse grid: sx = (1/26)*{0.50,0.75,1.00,1.25,1.50}; sy = (1/19)*{0.50,0.75,1.00,1.25,1.50}; "
            "ox = 134+{-24,-12,0,12,24}; oy = 99+{-24,-12,0,12,24} (625 candidates, including the global map).",
            "Refine grid around the coarse best: sx = best_sx + (1/26)*{-0.125,-0.0625,0,0.0625,0.125}; "
            "sy likewise; ox = best_ox+{-6,-3,0,3,6}; oy likewise (625 candidates).",
            "Fine grid around the refined best: sx = best_sx + (1/26)*{-0.03125,0,0.03125}; "
            "sy likewise; ox = best_ox+{-1.5,0,1.5}; oy likewise (81 candidates).",
            f"Within this grid, {sx_hits} scenes stop at a sx bound, {sy_hits} at a sy bound, "
            f"{ox_hits} at an ox bound and {oy_hits} at an oy bound; those fitted values are boundary-limited.",
            "The grid is centered on task 9's global map; it does not include the geometry overlay's "
            "nominal 128:160 scale.",
            "The per-scene fit is in-sample: it maximises F1 on the same frame boundaries that score it, "
            "so some improvement over a fixed map is expected even if the true map is constant.",
        ],
    }
    print(json.dumps(out, indent=1, sort_keys=True))


if __name__ == "__main__":
    main()
