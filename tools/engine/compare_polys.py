#!/usr/bin/env python3
"""Compare VRP1 polygon files, scene by scene.

VRP1 (little-endian): magic "VRP1", u32 scene count; per scene u32 race frame,
u16 polygon count, then per polygon u8 vertex count (3 or 4) and that many
i16 (x, y) packet-word pairs, in the SVP's write order.

With one file the comparison is against tools/svp/render_packets.load_all_packets()
(150 reference scenes).  A recorded scene file starts at race frame 4k+2 while
reference scene k is frames 4k..4k+3, so a recorded scene contains a suffix of
reference scene k followed by a prefix of reference scene k+1.  The comparator
finds that packet boundary (the head is a suffix of ref[k], the tail a prefix
of ref[k+1]) and rebuilds reference scene k from the tail of scene k-1 and the
head of scene k.  With two files the scenes are compared by index.

Prints JSON: scenes_a, scenes_b, equal_scenes, polygons_a, polygons_b,
first_difference ({"scene": s, "polygon": i} or null).
"""
import json
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, "tools/svp"))

import render_packets  # noqa: E402


def load_vrp(path):
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < 8 or data[:4] != b"VRP1":
        raise SystemExit("%s: not a VRP1 file" % path)
    n = struct.unpack_from("<I", data, 4)[0]
    off = 8
    scenes = []
    for _ in range(n):
        if off + 6 > len(data):
            raise SystemExit("%s: truncated scene header" % path)
        frame, count = struct.unpack_from("<IH", data, off)
        off += 6
        polys = []
        for _ in range(count):
            if off >= len(data):
                raise SystemExit("%s: truncated polygon" % path)
            nv = data[off]
            off += 1
            if nv not in (3, 4):
                raise SystemExit("%s: bad vertex count %d" % (path, nv))
            if off + 4 * nv > len(data):
                raise SystemExit("%s: truncated vertices" % path)
            verts = []
            for _ in range(nv):
                x, y = struct.unpack_from("<hh", data, off)
                off += 4
                verts.append((x, y))
            polys.append(tuple(verts))
        scenes.append({"frame": frame, "polys": polys})
    if off != len(data):
        raise SystemExit("%s: %d trailing bytes" % (path, len(data) - off))
    return scenes


def normalize(scenes):
    return [[tuple(poly) for poly in scene] for scene in scenes]


def first_difference(a, b):
    n = min(len(a), len(b))
    for i in range(n):
        if a[i] != b[i]:
            return {"scene": i, "polygon": 0}
    if len(a) != len(b):
        return {"scene": n, "polygon": 0}
    return None


def first_poly_difference(a, b):
    na = min(len(a), len(b))
    for i in range(na):
        if a[i] != b[i]:
            return i
    if len(a) != len(b):
        return na
    return None


def is_suffix(items, suffix):
    return len(suffix) <= len(items) and items[len(items) - len(suffix):] == suffix


def is_prefix(items, prefix):
    return items[:len(prefix)] == prefix


def split_points(our, ref):
    """Find s for each scene k: our[k][:s] is a suffix of ref[k] and
    our[k][s:] is a prefix of ref[k+1].  Returns a list of ints or None."""
    splits = []
    for k in range(len(our)):
        polys = our[k]["polys"]
        cands = []
        for s in range(len(polys) + 1):
            head = polys[:s]
            tail = polys[s:]
            if not is_suffix(ref[k], head):
                continue
            if k + 1 < len(ref) and not is_prefix(ref[k + 1], tail):
                continue
            cands.append(s)
        # The last scene's trailing packets belong to frames 600/601 and are
        # not in any reference scene; the largest split keeps them out.
        splits.append(max(cands) if cands else None)
    return splits


def compare_one(our, ref):
    scenes_a = len(our)
    scenes_b = len(ref)
    polygons_a = sum(len(s["polys"]) for s in our)
    polygons_b = sum(len(s) for s in ref)
    got = []

    if scenes_a == scenes_b:
        splits = split_points(our, ref)
        for k in range(scenes_a):
            s = splits[k]
            head = our[k]["polys"][:s] if s is not None else our[k]["polys"]
            if k == 0:
                left = []
            elif splits[k - 1] is not None:
                left = our[k - 1]["polys"][splits[k - 1]:]
            else:
                left = []
            got.append(left + head)
    else:
        got = [s["polys"] for s in our]

    equal = 0
    first = None
    for k in range(min(len(got), scenes_b)):
        if got[k] == ref[k]:
            equal += 1
        elif first is None:
            first = {"scene": k, "polygon": first_poly_difference(got[k], ref[k])}
    if first is None and len(got) != scenes_b:
        first = {"scene": min(len(got), scenes_b), "polygon": 0}

    return {
        "scenes_a": scenes_a,
        "scenes_b": scenes_b,
        "equal_scenes": equal,
        "polygons_a": polygons_a,
        "polygons_b": polygons_b,
        "first_difference": first,
    }


def compare_two(a, b):
    polygons_a = sum(len(s["polys"]) for s in a)
    polygons_b = sum(len(s["polys"]) for s in b)
    equal = 0
    first = None
    for i in range(min(len(a), len(b))):
        pa = a[i]["polys"]
        pb = b[i]["polys"]
        if pa == pb:
            equal += 1
        elif first is None:
            first = {"scene": i, "polygon": first_poly_difference(pa, pb)}
    if first is None and len(a) != len(b):
        first = {"scene": min(len(a), len(b)), "polygon": 0}
    return {
        "scenes_a": len(a),
        "scenes_b": len(b),
        "equal_scenes": equal,
        "polygons_a": polygons_a,
        "polygons_b": polygons_b,
        "first_difference": first,
    }


def main(argv):
    if len(argv) not in (2, 3):
        raise SystemExit("usage: compare_polys.py A [B]")
    a = load_vrp(argv[1])
    if len(argv) == 3:
        b = load_vrp(argv[2])
        result = compare_two(a, b)
    else:
        ref = normalize(render_packets.load_all_packets())
        result = compare_one(a, ref)
    print(json.dumps(result, indent=1, sort_keys=True))


if __name__ == "__main__":
    main(sys.argv)
