#!/usr/bin/env python3
"""Fit the packet-to-pixel map against the rasterizer's decoded DRAM picture.

Task 11 fitted the affine map x = ox + x_word*sx, y = oy - y_word*sy per scene
against the emulator frame's dedithered flat-colour boundaries.  This script
does the same coarse-to-fine F1 search, but the ground truth is task 14's
decoded 4bpp index picture (exact colour indices, no dedithering, HUD or
sprites): packet edges are scored against the colour boundaries of
tools/svp/dram_image.py's decoded image.  The packet-to-DRAM scene offset is
measured by scanning offsets -1..+2 with task 9's global map; the per-scene
fit is then run at the best offset.

The decoded pictures are rebuilt by replaying the rasterizer's PM4 DRAM writes
once and snapshotting the cumulative DRAM array at each scene boundary, using
dram_image.py's decode/decode-boundary functions unchanged.  The replay was
checked against dram_image.replay_dram() for scenes 0, 50 and 149.

ROM-derived inputs stay in git-ignored local/; only counts and statistics are
printed.
"""
import json
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)

import dram_image as di  # noqa: E402
import packet_fit as pf  # noqa: E402
import packet_render_check as prc  # noqa: E402
import render_packets as rp  # noqa: E402

N_SCENES = di.N_SCENES
FRAME_OFFSET = di.FRAME_OFFSET
OFFSETS = (-1, 0, 1, 2)

# Wide coarse-to-fine grid.  The coarse scales are a factor-2 ladder from
# 0.25x to 256x the global scale and the coarse offsets span -256..+256 px.
# Each refinement stage is proportional to the current best scale (+/-50%,
# +/-12.5%, +/-3.125%), so it keeps resolution at every coarse scale, and the
# offsets refine by +/-128, +/-32 and +/-8 px.  The final reachable range is
# 0.10596x..445.5x the global scale and -424..+424 px around the global map.
# Task 11's narrower grid left 127 of 150 scenes on a bound when scored against
# the decoded picture; the first three widenings left 37, 43 and 27 on a bound,
# because the in-sample F1 improves as the packet geometry is stretched.
COARSE_SCALE_MULT = (0.25, 0.50, 1.00, 2.00, 4.00, 8.00, 16.00, 32.00,
                     64.00, 128.00, 256.00)
COARSE_OFFSETS = (-256.0, 0.0, 256.0)
REFINE1_SCALE_FRACTION = (-0.50, -0.25, 0.0, 0.25, 0.50)
REFINE1_OFFSETS = (-128.0, -64.0, 0.0, 64.0, 128.0)
REFINE2_SCALE_FRACTION = (-0.125, -0.0625, 0.0, 0.0625, 0.125)
REFINE2_OFFSETS = (-32.0, -16.0, 0.0, 16.0, 32.0)
FINE_SCALE_FRACTION = (-0.03125, 0.0, 0.03125)
FINE_OFFSETS = (-8.0, 0.0, 8.0)

# Final bounds actually reachable by the grid, used for the bound check.  The
# scale refinement is multiplicative, so the bounds are the products of the
# extreme coarse value and the extreme refinement factors.
SCALE_LO_MULT = (COARSE_SCALE_MULT[0]
                 * (1.0 + REFINE1_SCALE_FRACTION[0])
                 * (1.0 + REFINE2_SCALE_FRACTION[0])
                 * (1.0 + FINE_SCALE_FRACTION[0]))
SCALE_HI_MULT = (COARSE_SCALE_MULT[-1]
                 * (1.0 + REFINE1_SCALE_FRACTION[-1])
                 * (1.0 + REFINE2_SCALE_FRACTION[-1])
                 * (1.0 + FINE_SCALE_FRACTION[-1]))
OFFSET_LO = COARSE_OFFSETS[0] + REFINE1_OFFSETS[0] + REFINE2_OFFSETS[0] + FINE_OFFSETS[0]
OFFSET_HI = COARSE_OFFSETS[-1] + REFINE1_OFFSETS[-1] + REFINE2_OFFSETS[-1] + FINE_OFFSETS[-1]


def decoded_boundaries():
    """Return (list of boundary masks per scene, viewport mask).

    The cumulative DRAM array is replayed once (sig-2517 PM4 writes, fill PCs
    0x38-0x77 with nibble overwrite) and snapshotted at each scene's last
    frame, exactly as dram_image.main() does.
    """
    log = di.load_pmwrites()
    mask = prc.viewport_mask()
    dram = np.zeros(di.DRAM_WORDS, np.uint16)
    bounds = [None] * N_SCENES
    next_scene = 0
    for i in range(len(log["frame"])):
        f = int(log["frame"][i])
        while next_scene < N_SCENES and f > 4 * next_scene + FRAME_OFFSET:
            base = di.BUFFER_BASES[next_scene % 2]
            full = di.place_picture(di.decode_picture(dram, base))
            bounds[next_scene] = di.decoded_boundaries(full, mask)
            next_scene += 1
        if int(log["space"][i]) != 0:
            continue
        if int(log["sig"][i]) != di.RASTERIZER_SIG or int(log["reg"][i]) != 4:
            continue
        pc = int(log["pc"][i])
        skip = bool(di.FILL_PC_LO <= pc <= di.FILL_PC_HI)
        di._apply(dram, int(log["addr"][i]), int(log["value"][i]), skip)
    while next_scene < N_SCENES:
        base = di.BUFFER_BASES[next_scene % 2]
        full = di.place_picture(di.decode_picture(dram, base))
        bounds[next_scene] = di.decoded_boundaries(full, mask)
        next_scene += 1
    return bounds, mask


def score_map(polygons, dec, dec_dil, dsum, mask, sx, sy, ox, oy):
    """Task-9-style precision/recall/F1 of packet edges vs decoded boundaries."""
    rp.SCREEN_X_SCALE = sx
    rp.SCREEN_Y_SCALE = sy
    rp.SCREEN_X_OFFSET = ox
    rp.SCREEN_Y_OFFSET = oy
    rp.SCREEN_Y_FLIP = True
    e = rp.render_edges(polygons, mask=mask)
    esum = int(e.sum())
    if esum == 0 or dsum == 0:
        return 0.0, 0.0, 0.0
    p = float((e & dec_dil).sum()) / esum
    r = float((dec & prc.dilate1(e)).sum()) / dsum
    f1 = 2.0 * p * r / (p + r) if p + r else 0.0
    return p, r, f1


def coarse_candidates():
    return [
        (pf.GLOBAL_SX * sxm, pf.GLOBAL_SY * sym, pf.GLOBAL_OX + oxd, pf.GLOBAL_OY + oyd)
        for sxm in COARSE_SCALE_MULT
        for sym in COARSE_SCALE_MULT
        for oxd in COARSE_OFFSETS
        for oyd in COARSE_OFFSETS
    ]


def around(best, scale_fractions, offset_deltas):
    _, _, _, sx, sy, ox, oy = best
    out = []
    for fsx in scale_fractions:
        nsx = sx * (1.0 + fsx)
        if nsx <= 0.0:
            continue
        for fsy in scale_fractions:
            nsy = sy * (1.0 + fsy)
            if nsy <= 0.0:
                continue
            for dox in offset_deltas:
                for doy in offset_deltas:
                    out.append((nsx, nsy, ox + dox, oy + doy))
    return out


def best_of(cands, polygons, dec, dec_dil, dsum, mask):
    best = None
    for sx, sy, ox, oy in cands:
        p, r, f1 = score_map(polygons, dec, dec_dil, dsum, mask, sx, sy, ox, oy)
        if best is None or f1 > best[0] + 1e-12:
            best = (f1, p, r, sx, sy, ox, oy)
    return best


def fit_scene(polygons, dec, dec_dil, dsum, mask):
    """Coarse-to-fine fit; task 9's global map is always a candidate."""
    gp, gr, gf = score_map(
        polygons, dec, dec_dil, dsum, mask,
        pf.GLOBAL_SX, pf.GLOBAL_SY, pf.GLOBAL_OX, pf.GLOBAL_OY,
    )
    best = (gf, gp, gr, pf.GLOBAL_SX, pf.GLOBAL_SY, pf.GLOBAL_OX, pf.GLOBAL_OY)
    for cands, deltas in (
        (coarse_candidates(), None),
        (None, (REFINE1_SCALE_FRACTION, REFINE1_OFFSETS)),
        (None, (REFINE2_SCALE_FRACTION, REFINE2_OFFSETS)),
        (None, (FINE_SCALE_FRACTION, FINE_OFFSETS)),
    ):
        if cands is None:
            cands = around(best, deltas[0], deltas[1])
        b = best_of(cands, polygons, dec, dec_dil, dsum, mask)
        if b[0] > best[0] + 1e-12:
            best = b
    return best, (gp, gr, gf)


def packet_metrics(polygons):
    xs = [x for poly in polygons for x, _ in poly]
    ys = [y for poly in polygons for _, y in poly]
    if not xs:
        return {"n_polygons": 0, "x_span": 0.0, "y_span": 0.0,
                "x_center": 0.0, "y_center": 0.0}
    return {
        "n_polygons": len(polygons),
        "x_span": float(max(xs) - min(xs)),
        "y_span": float(max(ys) - min(ys)),
        "x_center": float((max(xs) + min(xs)) / 2.0),
        "y_center": float((max(ys) + min(ys)) / 2.0),
    }


def pearson(a, b):
    a = np.asarray(a, dtype=float)
    b = np.asarray(b, dtype=float)
    if a.size < 2 or b.size < 2:
        return None
    if float(np.std(a)) == 0.0 or float(np.std(b)) == 0.0:
        return None
    return round(float(np.corrcoef(a, b)[0, 1]), 4)


def main():
    scenes = rp.load_all_packets()
    bounds, mask = decoded_boundaries()
    dec_dil = [prc.dilate1(d) for d in bounds]
    dsums = [int(d.sum()) for d in bounds]
    metrics = [packet_metrics(scenes[k]) for k in range(N_SCENES)]

    # Measure the packet-to-DRAM scene offset with the fixed global map.
    offset_scan = []
    for offset in OFFSETS:
        vals = []
        for k in range(N_SCENES):
            j = k + offset
            if 0 <= j < N_SCENES:
                vals.append(score_map(
                    scenes[k], bounds[j], dec_dil[j], dsums[j], mask,
                    pf.GLOBAL_SX, pf.GLOBAL_SY, pf.GLOBAL_OX, pf.GLOBAL_OY,
                )[2])
        offset_scan.append({
            "offset": offset,
            "scenes": len(vals),
            "global_f1_median": round(float(np.median(vals)), 4) if vals else 0.0,
        })
    scene_offset = max(offset_scan, key=lambda d: (d["global_f1_median"], -abs(d["offset"])))["offset"]

    fits = []
    global_scores = []
    used_scenes = []
    for k in range(N_SCENES):
        j = k + scene_offset
        if not (0 <= j < N_SCENES):
            continue
        fit, global_score = fit_scene(
            scenes[k], bounds[j], dec_dil[j], dsums[j], mask
        )
        fits.append(fit)
        global_scores.append(global_score)
        used_scenes.append(k)

    sx = [f[3] for f in fits]
    sy = [f[4] for f in fits]
    ox = [f[5] for f in fits]
    oy = [f[6] for f in fits]
    ratio = [f[4] / f[3] for f in fits]

    sx_lo = pf.GLOBAL_SX * SCALE_LO_MULT
    sx_hi = pf.GLOBAL_SX * SCALE_HI_MULT
    sy_lo = pf.GLOBAL_SY * SCALE_LO_MULT
    sy_hi = pf.GLOBAL_SY * SCALE_HI_MULT
    ox_lo = pf.GLOBAL_OX + OFFSET_LO
    ox_hi = pf.GLOBAL_OX + OFFSET_HI
    oy_lo = pf.GLOBAL_OY + OFFSET_LO
    oy_hi = pf.GLOBAL_OY + OFFSET_HI

    def at_bound(value, lo, hi):
        return abs(value - lo) < 1e-9 or abs(value - hi) < 1e-9

    hits = {"sx": 0, "sy": 0, "ox": 0, "oy": 0}
    bound_scenes = 0
    for f in fits:
        any_hit = False
        for name, value, lo, hi in (
            ("sx", f[3], sx_lo, sx_hi), ("sy", f[4], sy_lo, sy_hi),
            ("ox", f[5], ox_lo, ox_hi), ("oy", f[6], oy_lo, oy_hi),
        ):
            if at_bound(value, lo, hi):
                hits[name] += 1
                any_hit = True
        if any_hit:
            bound_scenes += 1

    per_scene = {
        "sx": pf.stats(sx),
        "sy": pf.stats(sy),
        "ox": pf.stats(ox),
        "oy": pf.stats(oy),
        "precision_median": round(float(np.median([f[1] for f in fits])), 4),
        "recall_median": round(float(np.median([f[2] for f in fits])), 4),
        "f1_median": round(float(np.median([f[0] for f in fits])), 4),
    }
    sy_over_sx = pf.stats(ratio)

    spreads = {
        "sx": round((per_scene["sx"]["p90"] - per_scene["sx"]["p10"]) / per_scene["sx"]["median"], 4),
        "sy": round((per_scene["sy"]["p90"] - per_scene["sy"]["p10"]) / per_scene["sy"]["median"], 4),
        "ox": round((per_scene["ox"]["p90"] - per_scene["ox"]["p10"]) / per_scene["ox"]["median"], 4),
        "oy": round((per_scene["oy"]["p90"] - per_scene["oy"]["p10"]) / per_scene["oy"]["median"], 4),
        "sy_over_sx": round((sy_over_sx["p90"] - sy_over_sx["p10"]) / sy_over_sx["median"], 4),
    }

    variation = {}
    for name, values in (("sx", sx), ("sy", sy), ("ox", ox), ("oy", oy), ("sy_over_sx", ratio)):
        variation[name] = {
            "scene_index": pearson(used_scenes, values),
            "n_polygons": pearson([m["n_polygons"] for m in metrics], values),
            "x_span": pearson([m["x_span"] for m in metrics], values),
            "y_span": pearson([m["y_span"] for m in metrics], values),
            "x_center": pearson([m["x_center"] for m in metrics], values),
            "y_center": pearson([m["y_center"] for m in metrics], values),
        }

    out = {
        "scenes": len(fits),
        "scene_offset": scene_offset,
        "global": {
            "precision_median": round(float(np.median([g[0] for g in global_scores])), 4),
            "recall_median": round(float(np.median([g[1] for g in global_scores])), 4),
            "f1_median": round(float(np.median([g[2] for g in global_scores])), 4),
        },
        "per_scene": per_scene,
        "sy_over_sx": sy_over_sx,
        "scenes_at_grid_bound": bound_scenes,
        "bound_hits": hits,
        "grid": {
            "coarse_scale_mult": list(COARSE_SCALE_MULT),
            "coarse_offsets": list(COARSE_OFFSETS),
            "refine1_scale_fraction": list(REFINE1_SCALE_FRACTION),
            "refine1_offsets": list(REFINE1_OFFSETS),
            "refine2_scale_fraction": list(REFINE2_SCALE_FRACTION),
            "refine2_offsets": list(REFINE2_OFFSETS),
            "fine_scale_fraction": list(FINE_SCALE_FRACTION),
            "fine_offsets": list(FINE_OFFSETS),
            "sx_bounds": [round(sx_lo, 4), round(sx_hi, 4)],
            "sy_bounds": [round(sy_lo, 4), round(sy_hi, 4)],
            "ox_bounds": [round(ox_lo, 4), round(ox_hi, 4)],
            "oy_bounds": [round(oy_lo, 4), round(oy_hi, 4)],
        },
        "offset_scan": offset_scan,
        "stability": spreads,
        "variation": variation,
        "notes": [
            f"Scene k is race frames 4k..4k+3; the packet scene k is compared with the decoded "
            f"picture of scene k{scene_offset:+d} (offset measured with the global map; see offset_scan).",
            "Ground truth is task 14's decoded 256x192 4bpp index picture placed at screen rows 15..206, "
            "with exact colour-index boundaries and task 9's 3D viewport mask (HUD rectangles excluded).",
            "P = packet edge pixels within 1 px of a decoded boundary; R = decoded boundary pixels "
            "within 1 px of a packet edge; F1 = 2PR/(P+R).",
            "The decoded pictures are rebuilt by replaying the rasterizer's sig-2517 PM4 DRAM writes "
            "once and snapshotting the cumulative DRAM array at each scene boundary; this was checked "
            "against dram_image.replay_dram() for scenes 0, 50 and 149.",
            "The global map sx=1/26, sy=1/19, ox=134, oy=99 is evaluated for every scene and kept when "
            "it ties or wins, so per-scene F1 cannot be below the global map's.",
            "The grid is widened from task 11's: coarse scales 0.25x..256x the global scale (factor-2 "
            "ladder) and coarse offsets -256..+256 px, then proportional refinement (+/-50%, +/-12.5%, "
            "+/-3.125%) and offset refinement (+/-128, +/-32, +/-8 px), reaching 0.10596x..445.5x "
            "and -424..+424 px.",
            "A scene counts as at a grid bound when any fitted parameter equals an extreme reachable "
            "by the grid; bound_hits gives the per-parameter counts.",
            "Correlations are Pearson coefficients between fitted parameters and log-measurable scene "
            "properties (scene index, polygon count, packet coordinate span and centre).",
        ],
    }
    print(json.dumps(out, indent=1, sort_keys=True))


if __name__ == "__main__":
    main()
