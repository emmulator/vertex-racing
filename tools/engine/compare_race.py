#!/usr/bin/env python3
"""Compare our 600-frame race RAM dump with the GPGX race recording.

RAMFILE is 600 frames of 65,536 raw bytes with no header, written by
`vr_host ROM --ram RAMFILE`.  The reference is `local/hud/ram600.npy`, the
same schedule recorded from Genesis Plus GX.  Prints one JSON object:

    {"speed_mae": ..., "time_equal_fraction": ...,
     "position_equal_fraction": ..., "ram_equal_frames": ...,
     "first_ram_difference": {"frame": f, "address": "0xADDR"} | null}

Speed is the big-endian u16 at 0xFF9004; position is the u8 at 0xFF9029 and
time the u8 at 0xFFD055 (docs/research/hud-ram.md).  Floats are rounded to
four decimals and keys sorted.
"""
import argparse
import json
import os
import sys

import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
FRAME = 0x10000
FRAMES = 600
REF = os.path.join(ROOT, "local/hud/ram600.npy")

SPEED_ADDR = 0x9004
POSITION_ADDR = 0x9029
TIME_ADDR = 0xD055


def load_raw(path):
    size = os.path.getsize(path)
    if size != FRAMES * FRAME:
        raise SystemExit(f"{path}: size {size} is not {FRAMES} x {FRAME}")
    return np.fromfile(path, dtype=np.uint8).reshape(FRAMES, FRAME)


def load_ref(path):
    ref = np.load(path)
    if ref.shape != (FRAMES, FRAME):
        raise SystemExit(f"{path}: shape {ref.shape}, want {(FRAMES, FRAME)}")
    return ref


def compare(ours, ref):
    speed_ours = (ours[:, SPEED_ADDR].astype(np.uint16) << 8) | ours[:, SPEED_ADDR + 1]
    speed_ref = (ref[:, SPEED_ADDR].astype(np.uint16) << 8) | ref[:, SPEED_ADDR + 1]
    pos_ours = ours[:, POSITION_ADDR].astype(np.int16)
    pos_ref = ref[:, POSITION_ADDR].astype(np.int16)
    time_ours = ours[:, TIME_ADDR].astype(np.int16)
    time_ref = ref[:, TIME_ADDR].astype(np.int16)

    equal = np.all(ours == ref, axis=1)
    diff = np.flatnonzero(ours.reshape(-1) != ref.reshape(-1))
    first = None
    if diff.size:
        i = int(diff[0])
        first = {"frame": i // FRAME, "address": f"0x{i % FRAME:04X}"}

    return {
        "speed_mae": round(float(np.mean(np.abs(speed_ours.astype(np.int32) -
                                               speed_ref.astype(np.int32)))), 4),
        "time_equal_fraction": round(float(np.mean(time_ours == time_ref)), 4),
        "position_equal_fraction": round(float(np.mean(pos_ours == pos_ref)), 4),
        "ram_equal_frames": int(equal.sum()),
        "first_ram_difference": first,
    }


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("ramfile", help="600 x 65,536 raw work-RAM bytes")
    ap.add_argument("--ref", default=REF, help="reference .npy (default: local/hud/ram600.npy)")
    args = ap.parse_args(argv)
    print(json.dumps(compare(load_raw(args.ramfile), load_ref(args.ref)), sort_keys=True))
    return 0


if __name__ == "__main__":
    sys.exit(main())
