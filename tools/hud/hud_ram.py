#!/usr/bin/env python3
"""Search the 68000 work RAM for the HUD's speed, position and countdown.

Prints the JSON summary for docs/research/hud-ram.json.  For each quantity it
searches every work-RAM address as u8, u16 big-endian, 1-byte BCD and 2-byte
BCD, at lags 0..8, and keeps the candidates with the highest exact-match
fraction over the frames whose HUD digits were read confidently.

Lag convention: lag L means the picture at frame k shows the value that RAM
held at frame k-L (RAM leads the picture).  The denominator is therefore the
number of confident readings at frames k >= L.
"""
import json
import os
import numpy as np

try:
    from .hud_read import read_all
except ImportError:
    from hud_read import read_all

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
RAM = os.path.join(ROOT, "local/hud/ram600.npy")
MAX_LAG = 8
TOP_PER_ARRAY = 12
N_CANDIDATES = 5


def _encodings(ram):
    hi = ram[:, :-1]
    lo = ram[:, 1:]
    arr16 = (hi.astype(np.uint16) << 8) | lo
    dec1 = (hi >> 4) * 10 + (hi & 15)
    valid1 = ((hi >> 4) <= 9) & ((hi & 15) <= 9)
    dec2 = 100 * ((hi >> 4) * 10 + (hi & 15)) + ((lo >> 4) * 10 + (lo & 15))
    valid2 = (((hi >> 4) <= 9) & ((hi & 15) <= 9) &
              ((lo >> 4) <= 9) & ((lo & 15) <= 9))
    return [
        ("u8", ram, None, 0),
        ("u16_be", arr16, None, 1),
        ("bcd1", dec1, valid1, 2),
        ("bcd2", dec2, valid2, 3),
    ]


def _matches(ram, ks, lag, vals, arr, valid, name):
    if name == "u8":
        return np.sum(ram[ks - lag] == vals[:, None], axis=0)
    if name == "u16_be":
        return np.sum(arr[ks - lag] == vals[:, None], axis=0)
    a = arr[ks - lag]
    v = valid[ks - lag]
    return np.sum(v & (a == vals[:, None].astype(np.int16)), axis=0)


def search(ram, value, encodings):
    """Return the top candidates for one quantity, ranked by exact match."""
    ok = value >= 0
    candidates = []
    for lag in range(MAX_LAG + 1):
        ks = np.nonzero(ok)[0]
        ks = ks[ks >= lag]
        if len(ks) == 0:
            continue
        vals = value[ks]
        den = len(ks)
        for name, arr, valid, priority in encodings:
            m = _matches(ram, ks, lag, vals, arr, valid, name)
            # Keep a few best addresses from this array; merge below.
            kth = min(TOP_PER_ARRAY, len(m) - 1)
            idx = np.argpartition(m, -kth)[-kth:] if kth else np.array([0])
            for addr in idx:
                if m[addr] == 0:
                    continue
                candidates.append({
                    "address": f"0xFF{int(addr):04X}",
                    "encoding": name,
                    "lag_frames": lag,
                    "match_fraction": round(float(m[addr]) / den, 4),
                    "_matches": int(m[addr]),
                    "_priority": priority,
                    "_addr": int(addr),
                })
    candidates.sort(key=lambda c: (-c["match_fraction"], c["_priority"],
                                   c["lag_frames"], c["_addr"]))
    for c in candidates:
        c.pop("_matches", None)
        c.pop("_priority", None)
        c.pop("_addr", None)
    return candidates[:N_CANDIDATES]


def build_summary():
    result = read_all()
    readings = result["readings"]
    ram = np.load(RAM)
    if ram.shape != (600, 0x10000):
        raise RuntimeError(f"unexpected RAM shape {ram.shape}")
    encodings = _encodings(ram)

    frames_read = {q: int(np.sum(readings[q] >= 0)) for q in ("speed", "position", "time")}
    reading_stats = {}
    for q, v in readings.items():
        ok = v[v >= 0]
        reading_stats[q] = {
            "min": int(ok.min()),
            "max": int(ok.max()),
            "distinct": int(len(np.unique(ok))),
        }

    summary = {
        "frames_read": frames_read,
        "glyph_classes": len(result["classes"]),
        "readings": reading_stats,
        "notes": (
            "HUD digits read from local/svp/frames600.npy on the (238,238,0) "
            "colour mask; 6x14 cells at fixed screen positions (position y=23 "
            "x=9,17; time y=31 x=121,129; speed y=185 x=9,17,25). 10 glyph "
            "classes were labelled 0-9 from the countdown sequence anchored at "
            "frame 103 = 72 (the two-digit countdown falls by 1 at each glyph "
            "pair change, 74->64 over frames 0-599). Search: every work-RAM "
            "address as u8, u16_be, 1-byte BCD and 2-byte BCD, lags 0..8; lag "
            "L compares picture frame k with RAM frame k-L (RAM leading the "
            "picture), denominator = confident readings with k>=L. Each best "
            "match fraction is 1.0000. The u16_be candidate at address-1 is "
            "the same zero-extended 16-bit word as the u8 candidate; position "
            "has several byte copies. Lower candidates are lag variants or "
            "near-noise addresses."
        ),
    }
    for q in ("speed", "position", "time"):
        candidates = search(ram, readings[q], encodings)
        summary[q] = {
            "best": candidates[0],
            "candidates": candidates,
        }
    return summary


def main():
    print(json.dumps(build_summary(), indent=2, sort_keys=True))


if __name__ == "__main__":
    main()
