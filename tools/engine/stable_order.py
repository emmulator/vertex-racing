#!/usr/bin/env python3
"""Measure stable drawing orders on a VRS1 vector file.

Reads the file written by

    vec_check P.vrp OUT.bin --dist 45 --thin 10 --road-bright 1

and, for cuts 4 and 16, compares the file's own chain order ("baseline")
with three ordering rules:

  dir    - keep the file's chains, orient every chain by geometry
  chain  - re-chain the bare segments (road and non-road separately), then
           orient by geometry
  gridN  - the chain rule, then order the chains by a serpentine N x N grid
           over 256 x 224 and mark the first chain of every non-empty cell
           as a re-zero

It prints per-rule numbers and asserts that every rule keeps the multiset of
unordered segments of every picture.  With --json it prints the same numbers
as JSON (floats rounded to four decimals, sorted keys).

The file format is uvmc2/src/scenes_format.h.  With --road-bright 1 bit 7 of
a polyline's point count is the road flag; it is masked off and kept with the
chain.
"""

import json
import math
import sys

CUTS = (4, 16)
RULES = ("baseline", "dir", "chain", "grid3", "grid4", "grid6")
GRID = {"grid3": 3, "grid4": 4, "grid6": 6}
TOL = 2.0
MAX_CHAIN_POINTS = 127
START = (128.0, 112.0)


# ---------------------------------------------------------------- file input

def read_vrs(path):
    with open(path, "rb") as f:
        data = f.read()
    if data[:4] != b"VRS1":
        raise SystemExit("%s: not a VRS1 file" % path)
    scene_count = int.from_bytes(data[4:6], "little")
    cutoff_count = data[6]
    cutoffs = list(data[7:7 + cutoff_count])
    table = 7 + cutoff_count
    offsets = []
    for i in range(scene_count * cutoff_count):
        o = table + 4 * i
        offsets.append(int.from_bytes(data[o:o + 4], "little"))
    scenes = []
    for s in range(scene_count):
        row = []
        for c in range(cutoff_count):
            off = offsets[s * cutoff_count + c]
            n = int.from_bytes(data[off:off + 2], "little")
            p = off + 2
            chains = []
            for _ in range(n):
                pc = data[p]
                p += 1
                road = bool(pc & 0x80)
                count = pc & 0x7F
                pts = []
                for _ in range(count):
                    pts.append((data[p], data[p + 1]))
                    p += 2
                chains.append({"points": pts, "road": road})
            row.append(chains)
        scenes.append(row)
    return cutoffs, scenes


# ------------------------------------------------------------ chain geometry

def orient_chain(points):
    """Rule 1: start at the smaller (y, x) end, closed chains at their
    smallest point towards the smaller of its two neighbours."""
    n = len(points)
    if n < 2:
        return list(points)
    if points[0] == points[-1]:
        # The stored chain closes on itself; walk the distinct cycle points.
        m = n - 1
        if m <= 1:
            return list(points)
        first = min(range(m), key=lambda i: (points[i][1], points[i][0]))
        nxt = points[(first + 1) % m]
        prv = points[(first - 1) % m]
        if (nxt[1], nxt[0]) < (prv[1], prv[0]):
            order = [points[(first + i) % m] for i in range(m)]
        else:
            order = [points[(first - i) % m] for i in range(m)]
        order.append(order[0])
        return order
    if (points[0][1], points[0][0]) <= (points[-1][1], points[-1][0]):
        return list(points)
    return list(reversed(points))


def rechain(chains):
    """Rule 2: chain the bare segments, road and non-road separately."""
    segs = []
    for ch in chains:
        pts = ch["points"]
        for i in range(len(pts) - 1):
            segs.append({"a": pts[i], "b": pts[i + 1], "road": ch["road"],
                         "id": len(segs)})
    unused = set(range(len(segs)))
    out = []
    while unused:
        # The start is the smallest unused segment end.  A point shared by
        # several segments picks the one with the smallest other end; that
        # also chooses the road class the chain stays in.
        best = None
        for sid in unused:
            s = segs[sid]
            for end, other in ((s["a"], s["b"]), (s["b"], s["a"])):
                key = (end[1], end[0], other[1], other[0], sid)
                if best is None or key < best[0]:
                    best = (key, sid, end)
        _, sid, start = best
        road = segs[sid]["road"]
        pts = [start]
        far = start
        while len(pts) < MAX_CHAIN_POINTS:
            cand = None
            for u in unused:
                s = segs[u]
                if s["road"] != road:
                    continue
                if s["a"] == far:
                    other = s["b"]
                elif s["b"] == far:
                    other = s["a"]
                else:
                    continue
                key = (other[1], other[0], u)
                if cand is None or key < cand[0]:
                    cand = (key, u, other)
            if cand is None:
                break
            _, u, other = cand
            unused.remove(u)
            pts.append(other)
            far = other
        out.append({"points": pts, "road": road})
    return out


def grid_order(chains, g):
    """Rule 3: order rule-2 chains by serpentine grid cell and start."""
    def cell(pt):
        x, y = pt
        return (min(g - 1, x * g // 256), min(g - 1, y * g // 224))

    order = []
    for row in range(g):
        cols = range(g) if row % 2 == 0 else range(g - 1, -1, -1)
        for col in cols:
            order.append((col, row))
    buckets = {}
    for idx, ch in enumerate(chains):
        start = ch["points"][0]
        buckets.setdefault(cell(start), []).append((start[1], start[0], idx, ch))
    out = []
    for c in order:
        items = sorted(buckets.get(c, []), key=lambda t: (t[0], t[1], t[2]))
        for j, item in enumerate(items):
            ch = item[3]
            out.append({"points": ch["points"], "road": ch["road"],
                        "zero": j == 0})
    return out


def build_picture(chains, rule):
    if rule == "baseline":
        return [{"points": ch["points"], "road": ch["road"], "zero": False}
                for ch in chains]
    if rule == "dir":
        return [{"points": orient_chain(ch["points"]), "road": ch["road"],
                 "zero": False} for ch in chains]
    rechained = [{"points": orient_chain(ch["points"]), "road": ch["road"]}
                 for ch in rechain(chains)]
    if rule == "chain":
        return [{"points": ch["points"], "road": ch["road"], "zero": False}
                for ch in rechained]
    return grid_order(rechained, GRID[rule])


# ----------------------------------------------------------------- segments

def segments_of(picture):
    segs = []
    for ci, ch in enumerate(picture):
        pts = ch["points"]
        for i in range(len(pts) - 1):
            a, b = pts[i], pts[i + 1]
            segs.append({"a": a, "b": b, "chain": ci, "pos": i,
                         "global": len(segs), "road": ch["road"],
                         "zero": ch.get("zero", False),
                         "chain_start": pts[0],
                         "len": math.hypot(b[0] - a[0], b[1] - a[1])})
    return segs


def zero_distances(picture):
    """Segments drawn since the last re-zero mark, 1-based."""
    out = []
    count = 0
    for ch in picture:
        if ch.get("zero", False):
            count = 0
        for _ in range(len(ch["points"]) - 1):
            count += 1
            out.append(count)
    return out


def picture_stats(picture):
    segments = sum(len(ch["points"]) - 1 for ch in picture)
    pos = START
    blank = 0.0
    zeros = 0
    for ch in picture:
        pts = ch["points"]
        if ch.get("zero", False):
            src = START
            zeros += 1
        else:
            src = pos
        blank += math.hypot(pts[0][0] - src[0], pts[0][1] - src[1])
        pos = pts[-1]
    return {"chains": len(picture), "segments": segments,
            "blank_px": blank, "zeros": zeros}


# ----------------------------------------------------------------- matching

def match_pictures(pk, pk1):
    """Greedy match, longest segments of picture k+1 first."""
    sk = segments_of(pk)
    s1 = segments_of(pk1)
    used = [False] * len(sk)
    m1 = [None] * len(s1)
    orient = [False] * len(s1)
    order = sorted(range(len(s1)), key=lambda i: -s1[i]["len"])
    for i in order:
        sa, sb = s1[i]["a"], s1[i]["b"]
        best = None
        for j, t in enumerate(sk):
            if used[j]:
                continue
            ta, tb = t["a"], t["b"]
            dx0 = sa[0] - ta[0]
            dy0 = sa[1] - ta[1]
            dx1 = sb[0] - tb[0]
            dy1 = sb[1] - tb[1]
            if (abs(dx0) <= TOL and abs(dy0) <= TOL and
                    abs(dx1) <= TOL and abs(dy1) <= TOL):
                d = math.hypot(dx0, dy0) + math.hypot(dx1, dy1)
                opp = False
            else:
                dx0 = sa[0] - tb[0]
                dy0 = sa[1] - tb[1]
                dx1 = sb[0] - ta[0]
                dy1 = sb[1] - ta[1]
                if not (abs(dx0) <= TOL and abs(dy0) <= TOL and
                        abs(dx1) <= TOL and abs(dy1) <= TOL):
                    continue
                d = math.hypot(dx0, dy0) + math.hypot(dx1, dy1)
                opp = True
            key = (d, t["global"])
            if best is None or key < best[0]:
                best = (key, j, opp)
        if best is not None:
            _, j, opp = best
            used[j] = True
            m1[i] = j
            orient[i] = opp
    return sk, s1, m1, orient


def pair_metrics(pk, pk1, grid):
    sk, s1, m1, orient = match_pictures(pk, pk1)
    zdk = zero_distances(pk) if grid else None
    zd1 = zero_distances(pk1) if grid else None
    matched = 0
    opposite = 0
    same_pred = 0
    start_moved = 0
    same_zero = 0
    for i, j in enumerate(m1):
        if j is None:
            continue
        matched += 1
        if orient[i]:
            opposite += 1
        if i > 0 and j > 0 and m1[i - 1] == j - 1:
            same_pred += 1
        cs1 = s1[i]["chain_start"]
        csk = sk[j]["chain_start"]
        if max(abs(cs1[0] - csk[0]), abs(cs1[1] - csk[1])) > TOL:
            start_moved += 1
        if grid and abs(zd1[i] - zdk[j]) <= 2:
            same_zero += 1
    return {
        "segments_k1": len(s1),
        "matched_n": matched,
        "opposite_n": opposite,
        "same_pred_n": same_pred,
        "start_moved_n": start_moved,
        "same_zero_n": same_zero,
    }


# ------------------------------------------------------------------- report

def measure(scenes, cut_index, rule):
    grid = rule.startswith("grid")
    stats = {"chains": 0.0, "segments": 0.0, "blank_px": 0.0, "zeros": 0.0}
    totals = {"segments_k1": 0, "matched_n": 0, "opposite_n": 0,
              "same_pred_n": 0, "start_moved_n": 0, "same_zero_n": 0}
    pictures = []
    for scene in scenes:
        pic = build_picture(scene[cut_index], rule)
        pictures.append(pic)
        st = picture_stats(pic)
        for k in stats:
            stats[k] += st[k]
    for k in range(len(pictures) - 1):
        pm = pair_metrics(pictures[k], pictures[k + 1], grid)
        for key in totals:
            totals[key] += pm[key]
    n = float(len(pictures))
    matched = totals["matched_n"]
    out = {
        "matched": round(totals["matched_n"] / totals["segments_k1"], 4)
        if totals["segments_k1"] else 0.0,
        "opposite": round(totals["opposite_n"] / matched, 4) if matched else 0.0,
        "same_pred": round(totals["same_pred_n"] / matched, 4) if matched else 0.0,
        "start_moved": round(totals["start_moved_n"] / matched, 4) if matched else 0.0,
        "chains": round(stats["chains"] / n, 4),
        "segments": round(stats["segments"] / n, 4),
        "blank_px": round(stats["blank_px"] / n, 4),
        "zeros": round(stats["zeros"] / n, 4),
    }
    if grid:
        out["same_zero_dist"] = (round(totals["same_zero_n"] / matched, 4)
                                 if matched else 0.0)
    return out, pictures


def segment_counter(picture):
    c = {}
    for ch in picture:
        pts = ch["points"]
        for i in range(len(pts) - 1):
            a, b = pts[i], pts[i + 1]
            key = (min(a, b), max(a, b), ch["road"])
            c[key] = c.get(key, 0) + 1
    return c


def main(argv):
    as_json = "--json" in argv
    args = [a for a in argv[1:] if not a.startswith("--")]
    if len(args) != 1:
        raise SystemExit("usage: stable_order.py VRS1.bin [--json]")
    cutoffs, scenes = read_vrs(args[0])
    cut_index = {}
    for c in CUTS:
        if c not in cutoffs:
            raise SystemExit("VRS1 file has no cut %d (has %s)"
                             % (c, cutoffs))
        cut_index[c] = cutoffs.index(c)

    result = {}
    all_pictures = {}
    for rule in RULES:
        result[rule] = {}
        for cut in CUTS:
            m, pictures = measure(scenes, cut_index[cut], rule)
            result[rule][str(cut)] = m
            all_pictures[(rule, cut)] = pictures

    # Every rule must keep the multiset of unordered segments of every scene.
    for cut in CUTS:
        base = all_pictures[("baseline", cut)]
        for rule in RULES[1:]:
            pics = all_pictures[(rule, cut)]
            if len(pics) != len(base):
                raise SystemExit("segments preserved: picture count differs")
            for k in range(len(base)):
                if segment_counter(base[k]) != segment_counter(pics[k]):
                    raise SystemExit(
                        "segments preserved: rule %s cut %d scene %d differs"
                        % (rule, cut, k))

    if as_json:
        print(json.dumps(result, sort_keys=True, indent=2))
    else:
        for cut in CUTS:
            print("cut %d" % cut)
            for rule in RULES:
                d = result[rule][str(cut)]
                print("  %-8s matched %.4f opposite %.4f same_pred %.4f "
                      "start_moved %.4f chains %.2f segments %.2f "
                      "blank_px %.2f zeros %.2f%s"
                      % (rule, d["matched"], d["opposite"], d["same_pred"],
                         d["start_moved"], d["chains"], d["segments"],
                         d["blank_px"], d["zeros"],
                         (" same_zero_dist %.4f" % d["same_zero_dist"])
                         if "same_zero_dist" in d else ""))
        print("segments preserved")


if __name__ == "__main__":
    main(sys.argv)
