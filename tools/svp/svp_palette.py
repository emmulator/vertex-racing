#!/usr/bin/env python3
"""Measure the on-screen Genesis colour of each 4-bit SVP colour index.

For each of the 150 race scenes this replays the rasterizer's DRAM writes
(local/svp/pmwrites.npz, task 5) once, snapshots the decoded 256x224 index
picture at the scene's last race frame (4k+3), and tallies the matching Genesis
frame's RGB over the interior viewport pixels of each index.  A pixel is
interior when its 3x3 neighbourhood in the index image holds one index, so a
one-pixel edge misalignment is not counted.  The viewport is screen rows
15..206 (the whole 192-row picture, HUD rectangles included).  Index 0 is where
the SVP draws nothing, so the VDP background shows.

The JSON maps "0".."15" to {"rgb", "share", "n", "luma"}: rgb is the most
common frame colour, share its fraction of that index's interior pixels, n the
pixels counted, and luma = 0.299 R + 0.587 G + 0.114 B rounded to 0.1.  Ties
in the most common colour go to the lower RGB integer.  ROM-derived inputs stay
in git-ignored local/.
"""
import argparse
import json
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)

import dram_image as di  # noqa: E402

FRAMES_NPY = os.path.join(ROOT, "local/svp/frames600.npy")
OUT_DEFAULT = os.path.join(ROOT, "docs/research/svp-palette.json")
N_SCENES = 150
FRAME_OFFSET = di.FRAME_OFFSET      # scene k is shown at frame 4k+3
VIEWPORT_Y0 = di.PICTURE_Y          # 15
VIEWPORT_Y1 = di.PICTURE_Y + di.PICTURE_H  # 207
N_INDICES = 16
LUMA_W = (0.299, 0.587, 0.114)


def scene_images():
    """Replay the log once and return the 150 decoded 256x224 index images."""
    log = di.load_pmwrites()
    dram = np.zeros(di.DRAM_WORDS, np.uint16)
    imgs = np.empty((N_SCENES, 224, 256), np.uint8)
    scene = 0
    for i in range(len(log["frame"])):
        f = int(log["frame"][i])
        while scene < N_SCENES and f > 4 * scene + FRAME_OFFSET:
            imgs[scene] = di.decode_scene(scene, dram=dram)
            scene += 1
        if int(log["space"][i]) != 0:
            continue
        # Match replay_dram()'s default: rasterizer PM4 writes only.
        if not (int(log["sig"][i]) == di.RASTERIZER_SIG
                and int(log["reg"][i]) == 4):
            continue
        pc = int(log["pc"][i])
        skip = bool(di.FILL_PC_LO <= pc <= di.FILL_PC_HI)
        di._apply(dram, int(log["addr"][i]), int(log["value"][i]), skip)
    while scene < N_SCENES:
        imgs[scene] = di.decode_scene(scene, dram=dram)
        scene += 1
    return imgs


def interior_mask(imgs):
    """True where the 3x3 neighbourhood in the index image is one index."""
    pad = np.pad(imgs, ((0, 0), (1, 1), (1, 1)), mode="constant",
                 constant_values=255)
    h, w = imgs.shape[1], imgs.shape[2]
    mask = np.ones(imgs.shape, bool)
    for dy in (-1, 0, 1):
        for dx in (-1, 0, 1):
            if dy == 0 and dx == 0:
                continue
            mask &= (pad[:, 1 + dy:1 + dy + h, 1 + dx:1 + dx + w] == imgs)
    return mask


def tally(imgs, frames):
    """Return the per-index palette dict."""
    mask = interior_mask(imgs)
    mask[:, :VIEWPORT_Y0, :] = False
    mask[:, VIEWPORT_Y1:, :] = False
    counts = [{} for _ in range(N_INDICES)]
    totals = np.zeros(N_INDICES, np.int64)
    for k in range(N_SCENES):
        sel = mask[k]
        if not sel.any():
            continue
        idx = imgs[k][sel]
        rgb = frames[4 * k + FRAME_OFFSET][sel]
        key = ((rgb[:, 0].astype(np.int32) << 16)
               | (rgb[:, 1].astype(np.int32) << 8)
               | rgb[:, 2].astype(np.int32))
        for i in range(N_INDICES):
            ks = key[idx == i]
            if ks.size == 0:
                continue
            u, c = np.unique(ks, return_counts=True)
            for uu, cc in zip(u.tolist(), c.tolist()):
                counts[i][uu] = counts[i].get(uu, 0) + cc
            totals[i] += ks.size

    out = {}
    for i in range(N_INDICES):
        n = int(totals[i])
        if n == 0:
            raise SystemExit(f"index {i} has no interior pixels")
        value, count = max(counts[i].items(), key=lambda kv: (kv[1], -kv[0]))
        r, g, b = (value >> 16) & 255, (value >> 8) & 255, value & 255
        luma = round(LUMA_W[0] * r + LUMA_W[1] * g + LUMA_W[2] * b, 1)
        out[str(i)] = {
            "rgb": [r, g, b],
            "share": round(count / n, 4),
            "n": n,
            "luma": luma,
        }
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out", default=OUT_DEFAULT,
                    help="JSON output path (default: docs/research/svp-palette.json)")
    args = ap.parse_args()

    frames = np.load(FRAMES_NPY, mmap_mode="r")
    if frames.shape != (600, 224, 256, 3):
        raise SystemExit(f"{FRAMES_NPY}: shape {frames.shape}, want (600,224,256,3)")
    out = tally(scene_images(), frames)
    text = json.dumps(out, indent=1, sort_keys=True) + "\n"
    out_dir = os.path.dirname(os.path.abspath(args.out))
    os.makedirs(out_dir, exist_ok=True)
    with open(args.out, "w") as f:
        f.write(text)
    print(text, end="")


if __name__ == "__main__":
    main()
