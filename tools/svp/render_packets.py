#!/usr/bin/env python3
"""Re-render the SVP geometry overlays' polygon packets in screen pixels.

Importable API
--------------
load_all_packets() -> list of scenes; each scene is a list of polygons, and each
    polygon is a list of (x, y) signed 16-bit packet words.
load_packets(scene) -> one scene's polygons.
map_polygon(poly) -> the polygon's vertices in 256x224 screen pixels.
render_edges(polygons, ...) -> boolean edge image (for the check script).
render_filled(polygons, ...) -> RGB painter's-order fill image.

The packet stores are the geometry overlays' eight-word (quad) runs at word
PCs 0x11e-0x125 and six-word (triangle) runs at 0x159-0x15e.  A scene is the
four 60 Hz frames 4k..4k+3 (150 scenes over the 600-frame race).
"""
import os

import numpy as np
from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
NPZ = os.path.join(ROOT, "local/svp/pmwrites.npz")

# The two geometry overlay signatures (docs/research/overlay-*.md).
GEOMETRY_SIGS = (10129, 10061)
QUAD_PCS = np.arange(0x11e, 0x126)
TRI_PCS = np.arange(0x159, 0x15f)

# Empirical best-fit mapping from packet words to the emulator frame.  The
# geometry overlay's nominal projection scales x by 128 and y by 160, but the
# packet words are not in that pixel unit: this affine fit aligned the packet
# edges with the frames' flat-colour boundaries best (see the check script).
SCREEN_X_SCALE = 1.0 / 26.0
SCREEN_Y_SCALE = 1.0 / 19.0
SCREEN_X_OFFSET = 134.0
SCREEN_Y_OFFSET = 99.0
SCREEN_Y_FLIP = True
FRAME_SIZE = (256, 224)

_CACHED_SCENES = None


def load_all_packets(npz_path=NPZ):
    """Return [scene][polygon][(x, y)], scene k = frames 4k..4k+3.

    Only runs made by the two geometry overlays and matching the exact eight-
    or six-word packet-store PC sequence are kept.  A packet that straddles a
    frame boundary is assigned to the frame of its first word.
    """
    d = np.load(npz_path)
    frame = d["frame"].astype(np.int64)
    pc = d["pc"].astype(np.int64)
    sig = d["sig"].astype(np.int64)
    value = d["value"].astype(np.int64)

    at_store = ((pc >= 0x11e) & (pc <= 0x125)) | ((pc >= 0x159) & (pc <= 0x15e))
    idx = np.flatnonzero(at_store & np.isin(sig, GEOMETRY_SIGS))

    n_scenes = int(frame.max()) // 4 + 1
    scenes = [[] for _ in range(n_scenes)]
    if idx.size == 0:
        return scenes

    breaks = np.flatnonzero(np.diff(idx) != 1)
    starts = np.r_[0, breaks + 1]
    ends = np.r_[breaks, idx.size - 1]
    for s, e in zip(starts, ends):
        run = idx[s:e + 1]
        n = int(run.size)
        expected = QUAD_PCS if n == 8 else TRI_PCS if n == 6 else None
        if expected is None:
            continue
        if not np.array_equal(pc[run], expected):
            continue
        if np.unique(sig[run]).size != 1:
            continue
        words = value[run].astype(np.int16)
        verts = [(int(words[i]), int(words[i + 1])) for i in range(0, n, 2)]
        scenes[int(frame[run[0]]) // 4].append(verts)
    return scenes


def load_packets(scene, npz_path=NPZ):
    """Return one scene's packet polygons (cached after the first load)."""
    global _CACHED_SCENES
    if _CACHED_SCENES is None:
        _CACHED_SCENES = load_all_packets(npz_path)
    return _CACHED_SCENES[scene]


def map_polygon(poly):
    """Map packet (x, y) words to screen pixels (clipping is left to PIL)."""
    out = []
    for x, y in poly:
        sy = SCREEN_Y_OFFSET - y * SCREEN_Y_SCALE if SCREEN_Y_FLIP else SCREEN_Y_OFFSET + y * SCREEN_Y_SCALE
        out.append((SCREEN_X_OFFSET + x * SCREEN_X_SCALE, sy))
    return out


def placement_stats(polygons, size=FRAME_SIZE):
    """Count polygons with no vertex inside the frame (they draw no pixels)."""
    w, h = size
    unplaced = 0
    for poly in polygons:
        pts = map_polygon(poly)
        if not any(0 <= x < w and 0 <= y < h for x, y in pts):
            unplaced += 1
    return unplaced


def render_edges(polygons, size=FRAME_SIZE, mask=None):
    """Draw every polygon's outline as 1-bit pixels; optionally mask them."""
    im = Image.new("1", size, 0)
    draw = ImageDraw.Draw(im)
    for poly in polygons:
        pts = map_polygon(poly)
        draw.line(pts + [pts[0]], fill=1, width=1)
    arr = np.array(im, dtype=bool)
    if mask is not None:
        arr &= mask
    return arr


def render_filled(polygons, size=FRAME_SIZE, background=(0, 0, 0)):
    """Filled painter's-order render: later packets overwrite earlier ones."""
    im = Image.new("RGB", size, background)
    draw = ImageDraw.Draw(im)
    n = max(1, len(polygons))
    for i, poly in enumerate(polygons):
        # Deterministic palette; the packet log has no colour information.
        r = (i * 67 + 40) % 256
        g = (i * 131 + 80) % 256
        b = (i * 197 + 120) % 256
        draw.polygon(map_polygon(poly), fill=(r, g, b))
    return im


if __name__ == "__main__":
    import sys

    scenes = load_all_packets()
    k = int(sys.argv[1]) if len(sys.argv) > 1 else 0
    print(f"scene {k}: {len(scenes[k])} polygons, {placement_stats(scenes[k])} unplaced")
    render_filled(scenes[k]).save(os.path.join(ROOT, f"local/svp/scene_{k}_filled.png"))
