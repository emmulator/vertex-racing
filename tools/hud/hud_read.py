#!/usr/bin/env python3
"""Read the three HUD digit fields out of the recorded race frames.

The HUD is drawn in one fixed bitmap font in the solid yellow colour
(238,238,0); the dithered background is ignored by comparing on that colour
mask.  The fields are the fixed screen cells measured from the frames:

    position  two cells at y=23, x=9 and x=17   (leading cell blank for 1-9)
    time      two cells at y=31, x=121 and x=129
    speed     three cells at y=185, x=9, 17, 25 (leading cells blank below 100)

Each cell is 6x14 pixels.  Identical masks are clustered into glyph classes;
the classes are then labelled 0-9 from the countdown's known decreasing
sequence: race frame 103 shows 72, and the two-digit countdown drops by 1 at
each change of glyph pair (72 -> ... -> 64 over frames 0-599), which walks the
units digit through all ten classes.
"""
import os
import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
FRAMES = os.path.join(ROOT, "local/svp/frames600.npy")

CELL_W, CELL_H = 6, 14
HUD_COLOUR = np.array([238, 238, 0], np.uint8)
# (y0, x0) of each fixed cell, in screen pixels.
FIELDS = {
    "position": [(23, 9), (23, 17)],
    "time":     [(31, 121), (31, 129)],
    "speed":    [(185, 9), (185, 17), (185, 25)],
}
ANCHOR_FRAME = 103
ANCHOR_VALUE = 72


def load_frames(path=FRAMES):
    return np.load(path)


def colour_mask(frame, colour=HUD_COLOUR):
    return np.all(frame == colour, axis=2)


def cell_mask(mask, y0, x0):
    return mask[y0:y0 + CELL_H, x0:x0 + CELL_W]


def cluster_glyphs(masks_by_frame):
    """Map every non-blank 6x14 cell mask to a class id.

    Returns (ids, classes) where ids[field][frame, cell] is a class id
    (-1 for a blank cell) and classes is a list of masks, class id = index.
    """
    lookup = {}
    classes = []
    ids = {}
    for field, cells in masks_by_frame.items():
        arr = np.full((len(cells), len(FIELDS[field])), -1, np.int16)
        for k, cell_list in enumerate(cells):
            for c, cell in enumerate(cell_list):
                if not cell.any():
                    continue
                key = cell.tobytes()
                if key not in lookup:
                    lookup[key] = len(classes)
                    classes.append(cell.copy())
                arr[k, c] = lookup[key]
        ids[field] = arr
    return ids, classes


def _extract_masks(frames):
    out = {field: [] for field in FIELDS}
    for frame in frames:
        m = colour_mask(frame)
        for field, cells in FIELDS.items():
            out[field].append([cell_mask(m, y0, x0) for y0, x0 in cells])
    return out


def label_glyphs(ids):
    """Label glyph classes from the countdown sequence.

    Returns (labels, runs).  labels maps class id -> digit.  runs is a list of
    (first_frame, last_frame, tens_class, units_class, value).
    """
    time_ids = ids["time"]
    runs = []
    prev = None
    for k, pair in enumerate(time_ids):
        pair = tuple(int(v) for v in pair)
        if -1 in pair:
            prev = None
            continue
        if pair != prev:
            runs.append([k, k, pair[0], pair[1]])
            prev = pair
        else:
            runs[-1][1] = k
    if not runs:
        raise RuntimeError("no readable time digits")
    anchor = next((i for i, r in enumerate(runs) if r[0] <= ANCHOR_FRAME <= r[1]), None)
    if anchor is None:
        raise RuntimeError(f"no time run contains anchor frame {ANCHOR_FRAME}")
    labels = {}
    for i, run in enumerate(runs):
        value = ANCHOR_VALUE - (i - anchor)
        if value < 0 or value > 99:
            continue
        tens, units = divmod(value, 10)
        for cls, digit in ((run[2], tens), (run[3], units)):
            if cls in labels and labels[cls] != digit:
                raise RuntimeError(f"glyph class {cls} labelled both {labels[cls]} and {digit}")
            labels[cls] = digit
        run.append(value)
    return labels, runs


def _read_digits(ids, labels):
    """Turn class ids into numeric readings; -1 means not confident."""
    n = len(ids["position"])

    def cells(field, k):
        return [int(v) for v in ids[field][k]]

    def number(digits, leading_blank):
        """digits: class ids, -1 blank.  Return int or -1."""
        first = None
        for i, d in enumerate(digits):
            if d != -1:
                first = i
                break
        if first is None:
            return 0 if leading_blank else -1
        if not leading_blank and first != 0:
            return -1                      # a hole before the first digit
        value = 0
        for d in digits[first:]:
            if d == -1 or d not in labels:
                return -1
            value = value * 10 + labels[d]
        return value

    out = {field: np.full(n, -1, np.int32) for field in FIELDS}
    for k in range(n):
        out["position"][k] = number(cells("position", k), leading_blank=True)
        out["time"][k] = number(cells("time", k), leading_blank=False)
        out["speed"][k] = number(cells("speed", k), leading_blank=True)
    return out


def read_all(frames=None):
    """Return dict with the glyph classes and per-frame speed/position/time."""
    if frames is None:
        frames = load_frames()
    masks = _extract_masks(frames)
    ids, classes = cluster_glyphs(masks)
    labels, runs = label_glyphs(ids)
    readings = _read_digits(ids, labels)
    return {
        "frames": frames,
        "ids": ids,
        "classes": classes,
        "labels": labels,
        "runs": runs,
        "readings": readings,
    }


def main():
    result = read_all()
    labels = result["labels"]
    print(f"glyph classes: {len(result['classes'])}")
    print("digit labels:", " ".join(f"{c}:{d}" for c, d in sorted(labels.items())))
    print("countdown runs:")
    for first, last, _t, _u, value in result["runs"]:
        print(f"  frames {first:3d}-{last:3d}: {value:2d}")
    print("frame speed position time")
    for k in range(len(result["readings"]["time"])):
        r = result["readings"]
        def show(v):
            return "-" if v < 0 else str(int(v))
        print(f"{k:4d} {show(r['speed'][k]):>5} {show(r['position'][k]):>8} {show(r['time'][k]):>4}")


if __name__ == "__main__":
    main()
