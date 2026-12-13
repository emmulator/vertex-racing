#!/usr/bin/env python3
"""Compare work-RAM frames byte by byte and report the first frame that differs.

Both files are raw frames of 65,536 bytes with no header (the layout written by
tools/engine/boot_ram_capture.py). Prints one JSON object:

    {"frames_compared": N, "equal_frames": E,
     "first_difference": {"frame": f, "addresses": [...],
                          "ours": [...], "ref": [...]}}

`first_difference` is null when every compared byte is equal. Addresses are
68000 work-RAM offsets in hex; each list holds at most 16 entries (the first
differing bytes of that frame). `--ignore ADDR-ADDR` excludes an inclusive
address range and may be repeated; addresses accept 0x / 0o / 0b / decimal
prefixes. `--selftest` writes two synthetic files in a temp dir and checks the
equal, differing and ignored cases.

A length mismatch (different frame counts) is an error, not a RAM difference:
the files must hold the same number of frames to be comparable frame by frame.
"""
import argparse
import json
import os
import sys
import tempfile

import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
FRAME = 0x10000
MAX_ADDRESSES = 16


def load_frames(path):
    """Return (memmap, frame count), requiring whole 65,536-byte frames."""
    size = os.path.getsize(path)
    if size % FRAME:
        raise SystemExit(f"{path}: size {size} is not a multiple of {FRAME}")
    return np.memmap(path, dtype=np.uint8, mode="r"), size // FRAME


def parse_ignore(specs):
    """Return a 65,536-entry boolean mask, False for ignored addresses."""
    mask = np.ones(FRAME, dtype=bool)
    for spec in specs:
        try:
            lo_s, hi_s = spec.split("-", 1)
            lo, hi = int(lo_s, 0), int(hi_s, 0)
        except ValueError:
            raise SystemExit(f"--ignore {spec!r}: expected ADDR-ADDR (inclusive)")
        if not 0 <= lo <= hi < FRAME:
            raise SystemExit(f"--ignore {spec!r}: range must be inside 0..0xFFFF")
        mask[lo:hi + 1] = False
    return mask


def compare(ours_path, ref_path, ignore=()):
    ours, n_ours = load_frames(ours_path)
    ref, n_ref = load_frames(ref_path)
    if n_ours != n_ref:
        raise SystemExit(
            f"frame count differs: {ours_path} has {n_ours}, {ref_path} has {n_ref}")
    mask = parse_ignore(ignore)
    equal = 0
    first = None
    for f in range(n_ours):
        a = ours[f * FRAME:(f + 1) * FRAME]
        r = ref[f * FRAME:(f + 1) * FRAME]
        diff = np.flatnonzero((a != r) & mask)
        if diff.size == 0:
            equal += 1
        elif first is None:
            sel = diff[:MAX_ADDRESSES]
            first = {
                "frame": f,
                "addresses": [f"0x{i:04X}" for i in sel],
                "ours": [int(a[i]) for i in sel],
                "ref": [int(r[i]) for i in sel],
            }
    return {
        "frames_compared": n_ours,
        "equal_frames": equal,
        "first_difference": first,
    }


def selftest():
    with tempfile.TemporaryDirectory() as td:
        a = np.zeros((3, FRAME), dtype=np.uint8)
        b = a.copy()
        a[1, 0x1234] = 0x11
        b[1, 0x1234] = 0x11
        a[2, 0] = 0xAA
        b[2, 0] = 0xAA
        a_path = os.path.join(td, "a.bin")
        b_path = os.path.join(td, "b.bin")
        a.tofile(a_path)
        b.tofile(b_path)

        same = compare(a_path, b_path)
        assert same == {"frames_compared": 3, "equal_frames": 3,
                        "first_difference": None}, same

        b[1, 0x1234] = 0x22
        b.tofile(b_path)
        diff = compare(a_path, b_path)
        assert diff["frames_compared"] == 3 and diff["equal_frames"] == 2, diff
        assert diff["first_difference"] == {
            "frame": 1, "addresses": ["0x1234"], "ours": [0x11], "ref": [0x22],
        }, diff

        ignored = compare(a_path, b_path, ignore=["0x1234-0x1234"])
        assert ignored["equal_frames"] == 3 and ignored["first_difference"] is None, ignored


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("ours", nargs="?", help="our raw work-RAM frames")
    ap.add_argument("--ref", default=os.path.join(ROOT, "local/engine/boot_ram.bin"),
                    help="reference raw work-RAM frames (default: local/engine/boot_ram.bin)")
    ap.add_argument("--ignore", action="append", default=[], metavar="ADDR-ADDR",
                    help="exclude an inclusive RAM range (repeatable)")
    ap.add_argument("--selftest", action="store_true", help="check the comparator on synthetic files")
    args = ap.parse_args(argv)
    if args.selftest:
        selftest()
        print("selftest ok")
        return 0
    if not args.ours:
        ap.error("OURS is required unless --selftest is used")
    print(json.dumps(compare(args.ours, args.ref, args.ignore)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
