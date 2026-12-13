#!/usr/bin/env python3
"""Compare the SVP's polygon packets with the emulator's frame.

Runs race.py against the instrumented Genesis Plus GX core in local/svp/core/,
captures 600 frames, loads local/svp/pmwrites.npz (task 5), re-renders each
scene's packets with tools/svp/render_packets.py, and prints one JSON object.
"""
import json
import os
import sys
from collections import defaultdict, deque

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)

import render_packets as rp  # noqa: E402

FRAMES_NPY = os.path.join(ROOT, "local/svp/frames600.npy")
CORE = os.path.join(ROOT, "local/svp/core/genesis_plus_gx_libretro.so")
ROM = os.path.expanduser("~/ROMs/genesis/Virtua Racing (USA).md")
N_FRAMES = 600
FRAME_OFFSET = 3  # scene k's packets (frames 4k..4k+3) are shown at frame 4k+3

# The 3D viewport: exclude the black letterbox rows and the fixed HUD panels.
HUD_RECTS = [
    (0, 15, 100, 40),    # 7th/16
    (0, 40, 72, 108),    # left-hand position gauge
    (100, 15, 160, 52),  # TIME
    (165, 15, 256, 52),  # LAPTIME
    (0, 168, 105, 207),  # SPEED
    (168, 176, 256, 207),  # BEGINNER
]


def dedither(img):
    """Replace 2x2 checkerboard dither pairs by their average colour."""
    a = img.astype(np.int32)
    h, w, _ = a.shape
    out = img.copy()
    a00 = a[:-1, :-1]
    a01 = a[:-1, 1:]
    a10 = a[1:, :-1]
    a11 = a[1:, 1:]
    chk = (a00 == a11).all(2) & (a01 == a10).all(2) & ~(a00 == a01).all(2)
    avg = ((a00 + a01) // 2).astype(np.uint8)
    ys, xs = np.nonzero(chk)
    for y, x in zip(ys, xs):
        v = avg[y, x]
        out[y, x] = v
        out[y + 1, x + 1] = v
        out[y, x + 1] = v
        out[y + 1, x] = v
    return out


def label(img):
    """4-connected label image of equal-colour pixels."""
    h, w, _ = img.shape
    key = ((img[:, :, 0].astype(np.int32) << 16)
           | (img[:, :, 1].astype(np.int32) << 8)
           | img[:, :, 2])
    lab = -np.ones((h, w), np.int32)
    n = 0
    for y in range(h):
        for x in range(w):
            if lab[y, x] >= 0:
                continue
            k = key[y, x]
            q = deque([(y, x)])
            lab[y, x] = n
            while q:
                cy, cx = q.popleft()
                for ny, nx in ((cy + 1, cx), (cy - 1, cx), (cy, cx + 1), (cy, cx - 1)):
                    if 0 <= ny < h and 0 <= nx < w and lab[ny, nx] < 0 and key[ny, nx] == k:
                        lab[ny, nx] = n
                        q.append((ny, nx))
            n += 1
    return lab, n


def merge_small(lab, n, minarea):
    """Merge components smaller than minarea into their longest-border neighbour."""
    h, w = lab.shape
    while True:
        area = np.bincount(lab.ravel(), minlength=n)
        small = [i for i in range(n) if 0 < area[i] < minarea]
        if not small:
            break
        small.sort(key=lambda i: area[i])
        changed = False
        for s in small:
            m = lab == s
            if not m.any():
                continue
            cnt = defaultdict(int)
            ys, xs = np.nonzero(m)
            for y, x in zip(ys, xs):
                for ny, nx in ((y + 1, x), (y - 1, x), (y, x + 1), (y, x - 1)):
                    if 0 <= ny < h and 0 <= nx < w and lab[ny, nx] != s:
                        cnt[lab[ny, nx]] += 1
            if not cnt:
                continue
            best = max(cnt, key=cnt.get)
            lab[m] = best
            changed = True
        if not changed:
            break
    return lab


def viewport_mask(size=rp.FRAME_SIZE):
    w, h = size
    mask = np.zeros((h, w), bool)
    mask[15:207, :] = True
    for x0, y0, x1, y1 in HUD_RECTS:
        mask[y0:y1, x0:x1] = False
    return mask


def boundary_mask(img, minarea=24):
    """Flat-colour boundaries inside the 3D viewport."""
    img = dedither(img)
    lab, n = label(img)
    lab = merge_small(lab, n, minarea)
    mask = viewport_mask()
    b = np.zeros(lab.shape, bool)
    d = (lab[:, :-1] != lab[:, 1:]) & mask[:, :-1] & mask[:, 1:]
    b[:, :-1] |= d
    b[:, 1:] |= d
    d = (lab[:-1, :] != lab[1:, :]) & mask[:-1, :] & mask[1:, :]
    b[:-1, :] |= d
    b[1:, :] |= d
    return b, mask


def dilate1(mask):
    out = mask.copy()
    for dy in (-1, 0, 1):
        for dx in (-1, 0, 1):
            if dy == 0 and dx == 0:
                continue
            sh = np.zeros_like(mask)
            ys = slice(max(0, dy), mask.shape[0] + min(0, dy))
            xs = slice(max(0, dx), mask.shape[1] + min(0, dx))
            yd = slice(max(0, -dy), mask.shape[0] + min(0, -dy))
            xd = slice(max(0, -dx), mask.shape[1] + min(0, -dx))
            sh[yd, xd] = mask[ys, xs]
            out |= sh
    return out


def capture_frames():
    """Run the shared race schedule and return 600 RGB frames."""
    os.environ["CORE"] = CORE
    os.environ["ROM"] = ROM
    from race import start_race, race_frame
    from lr import state

    start_race()
    frames = np.empty((N_FRAMES, 224, 256, 3), np.uint8)
    for k in range(N_FRAMES):
        race_frame(k)
        frames[k] = state["frame"]
    return frames


def stats(values):
    a = np.asarray(values, dtype=float)
    return {
        "median": round(float(np.median(a)), 4),
        "p10": round(float(np.percentile(a, 10)), 4),
        "min": round(float(np.min(a)), 4),
    }


def main():
    frames = capture_frames()
    scenes = rp.load_all_packets()

    precision = []
    recall = []
    unplaced_total = 0
    checked = 0
    for scene, polygons in enumerate(scenes):
        fr = 4 * scene + FRAME_OFFSET
        if fr >= len(frames) or not polygons:
            continue
        unplaced_total += rp.placement_stats(polygons)
        b, mask = boundary_mask(frames[fr])
        if b.sum() == 0:
            continue
        e = rp.render_edges(polygons, mask=mask)
        if e.sum() == 0:
            continue
        bd = dilate1(b)
        ed = dilate1(e)
        precision.append(float((e & bd).sum() / e.sum()))
        recall.append(float((b & ed).sum() / b.sum()))
        checked += 1

    out = {
        "mapping": (
            "Packet pairs are (x, y) signed 16-bit fixed-point words; screen "
            "pixels are x = 134 + x/26 and y = 99 - y/19, clipped to the 256x224 frame."
        ),
        "frame_offset": FRAME_OFFSET,
        "scenes_checked": checked,
        "edge_precision": stats(precision),
        "edge_recall": stats(recall),
        "notes": [
            "Packet pairs are the geometry overlays' 6/8-word stores; scene k is frames 4k..4k+3.",
            "The map is the best-fit affine mapping found by testing hypotheses against the frames; "
            "the geometry overlay's nominal 128:160 projection scale did not align.",
            "The 3D viewport excludes the black letterbox and the fixed HUD panels (position gauge, "
            "TIME, LAPTIME, SPEED, BEGINNER); HUD colour boundaries are not scored.",
            "Polygons are clipped to the 256x224 frame; no hidden-surface or painter's-order removal "
            "is applied to the edge metric.",
            f"{unplaced_total} packet(s) had no vertex inside the viewport (they are clipped or off-screen).",
            "Painter's-order fill is available in render_packets.render_filled() for visual checks, "
            "but the metric scores outlines only.",
        ],
    }
    print(json.dumps(out, indent=1, sort_keys=True))


if __name__ == "__main__":
    main()
