#!/usr/bin/env python3
"""Count polygons and edges per scene from the SVP programmed-memory write log.

Reads local/svp/pmwrites.npz (task 5) and prints JSON on stdout:
scenes, polygons_per_scene, tri_fraction, edges_per_scene,
packets_explained_fraction and coordinate_range.

Scene definition: scene k is the four 60 Hz frames 4k..4k+3, so the 600-frame
race is 150 scenes (~15 Hz scene rate).  A packet is a run of consecutive log
records at the geometry overlays' packet-store PCs: 0x11e-0x125 (eight words,
quad) or 0x159-0x15e (six words, triangle).  Vertices are the packet's (x, y)
word pairs; an edge is a consecutive pair within a polygon, deduplicated as an
unordered vertex pair across the scene's packets.  Coordinates are signed
16-bit words.
"""
import json
import os

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
NPZ = os.path.join(ROOT, "local/svp/pmwrites.npz")

# The two geometry overlay signatures (docs/research/overlay-*.md).
GEOMETRY_SIGS = (10129, 10061)
QUAD_PCS = np.arange(0x11e, 0x126)
TRI_PCS = np.arange(0x159, 0x15f)


def main():
    d = np.load(NPZ)
    frame = d["frame"].astype(np.int64)
    pc = d["pc"].astype(np.int64)
    sig = d["sig"].astype(np.int64)
    value = d["value"].astype(np.int64)

    at_store = ((pc >= 0x11e) & (pc <= 0x125)) | ((pc >= 0x159) & (pc <= 0x15e))
    all_store_words = int(np.count_nonzero(at_store))

    # Keep only the geometry overlays' packet-store PCs.  A run of consecutive
    # records is one packet if its PC sequence is exactly the 8- or 6-word store.
    idx = np.flatnonzero(at_store & np.isin(sig, GEOMETRY_SIGS))
    breaks = np.flatnonzero(np.diff(idx) != 1)
    starts = np.r_[0, breaks + 1]
    ends = np.r_[breaks, idx.size - 1]

    packets = []  # (first_frame, word_count, [(x, y), ...])
    matched_words = 0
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
        matched_words += n
        # The capture drains the ring per frame; one packet can straddle a frame
        # boundary.  Assign the whole packet to the frame of its first word.
        words = value[run].astype(np.int16)
        verts = [(int(words[i]), int(words[i + 1])) for i in range(0, n, 2)]
        packets.append((int(frame[run[0]]), n, verts))

    n_scenes = int(frame.max()) // 4 + 1
    scenes = [[] for _ in range(n_scenes)]
    for packet in packets:
        scenes[packet[0] // 4].append(packet)

    polygons = [len(scene) for scene in scenes]
    n_polygons = len(packets)
    n_triangles = sum(1 for _, n, _ in packets if n == 6)

    def scene_edges(scene):
        edges = set()
        for _, _, verts in scene:
            for i in range(len(verts)):
                a, b = verts[i], verts[(i + 1) % len(verts)]
                edges.add((a, b) if a <= b else (b, a))
        return len(edges)

    edges = [scene_edges(scene) for scene in scenes]
    xs = [x for _, _, verts in packets for x, _ in verts]
    ys = [y for _, _, verts in packets for _, y in verts]

    out = {
        "scenes": n_scenes,
        "polygons_per_scene": {
            "mean": round(float(np.mean(polygons)), 3),
            "min": int(min(polygons)),
            "max": int(max(polygons)),
        },
        "tri_fraction": round(n_triangles / n_polygons, 6) if n_polygons else 0.0,
        "edges_per_scene": {
            "mean": round(float(np.mean(edges)), 3),
            "min": int(min(edges)),
            "max": int(max(edges)),
        },
        "packets_explained_fraction": (
            round(matched_words / all_store_words, 6) if all_store_words else 0.0
        ),
        "coordinate_range": {
            "x_min": int(min(xs)),
            "x_max": int(max(xs)),
            "y_min": int(min(ys)),
            "y_max": int(max(ys)),
        },
    }
    print(json.dumps(out, indent=1, sort_keys=True))


if __name__ == "__main__":
    main()
