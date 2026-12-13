#!/usr/bin/env python3
"""Compare two 600-frame race work-RAM dumps byte by byte.

Each file is 600 frames of 65,536 raw bytes with no header, as written by
`vr_host ROM --ram FILE`.  Prints one JSON object:

    {"equal_frames": E,
     "first_difference": {"frame": f, "addresses": [...],
                          "a": [...], "b": [...]} | null}

`first_difference` names the first differing frame and up to 16 of its
differing byte addresses (work-RAM offsets in hex) with the values from A and
B.  Keys are sorted.  A size mismatch is an error: both files must hold
exactly 600 frames.
"""
import argparse
import json
import os
import sys

import numpy as np

FRAME = 0x10000
FRAMES = 600
MAX_ADDRESSES = 16


def load_frames(path):
    size = os.path.getsize(path)
    if size != FRAMES * FRAME:
        raise SystemExit(f"{path}: size {size} is not {FRAMES} x {FRAME}")
    return np.memmap(path, dtype=np.uint8, mode="r").reshape(FRAMES, FRAME)


def compare(a, b):
    equal = 0
    first = None
    for f in range(FRAMES):
        diff = np.flatnonzero(a[f] != b[f])
        if diff.size == 0:
            equal += 1
        elif first is None:
            sel = diff[:MAX_ADDRESSES]
            first = {
                "frame": f,
                "addresses": [f"0x{i:04X}" for i in sel],
                "a": [int(a[f, i]) for i in sel],
                "b": [int(b[f, i]) for i in sel],
            }
    return {"equal_frames": equal, "first_difference": first}


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("a", help="first 600 x 65,536 raw work-RAM file")
    ap.add_argument("b", help="second 600 x 65,536 raw work-RAM file")
    args = ap.parse_args(argv)
    print(json.dumps(compare(load_frames(args.a), load_frames(args.b)),
                     sort_keys=True))
    return 0


if __name__ == "__main__":
    sys.exit(main())
