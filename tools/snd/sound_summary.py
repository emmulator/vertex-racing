#!/usr/bin/env python3
"""Print the JSON summary of local/snd/soundlog.npz (tasks 12).

Reads the write log produced by tools/snd/sound_capture.py and reports, for the
menu and race windows, YM2612/PSG/DAC write counts, rates, per-frame
distribution, key-on events and distinct YM registers.  All floats are rounded
to 4 decimals and keys are sorted so the output is stable.
"""
import os, sys, json
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
LOG = os.path.join(ROOT, "local/snd/soundlog.npz")

COMMON_NOTES = [
    "YM writes are every fm_write call (both address-port and data-port writes).",
    "PSG writes are every psg_write call.",
    "dac_writes counts YM data-port writes to register 0x2A (DAC data).",
    "key-on = YM register 0x28 data write with a nonzero operator mask; channel = (data & 3) + 3 if (data & 4), giving ch1..ch6.",
    "ym_registers_used counts distinct (port, register) pairs selected by YM writes (port 0 = 0x00-0xFF, port 1 = 0x100-0x1FF).",
    "Rates use 60 frames per second.",
    "menu = all frames of start_race() (boot through menu); race = race_frame(0..599).",
    "The log ring is drained after every emulated frame; cycles are the core cycle counters passed to the hooks.",
]

def main():
    d = np.load(LOG)
    frames = [int(x) for x in d["frames"]]
    fr = d["frame"].astype(np.int64)
    ty = d["type"]
    po = d["port"]
    da = d["data"]
    win = d["window"]

    # The YM address latch persists across frames and windows, so walk the log
    # once in order and attribute each write to its window.
    ym_latch = 0
    dac = [0, 0]
    keyon = [{f"ch{i}": 0 for i in range(1, 7)} for _ in range(2)]
    regs = [set(), set()]
    for f, t, p, v, w in zip(fr, ty, po, da, win):
        t = int(t); p = int(p); v = int(v); w = int(w)
        if t != 0:
            continue
        if p == 0:
            ym_latch = v
        elif p == 2:
            ym_latch = v | 0x100
        reg = ym_latch if (p & 1) else (v if p == 0 else v | 0x100)
        regs[w].add((reg >> 8, reg & 0xFF))
        if (p & 1) and (ym_latch & 0x1FF) == 0x2A:
            dac[w] += 1
        if (p & 1) and (ym_latch & 0x1FF) == 0x28 and (v & 0xF0):
            ch = (v & 3) + (3 if (v & 4) else 0)
            keyon[w][f"ch{ch + 1}"] += 1

    out = {}
    for w, name in ((0, "menu"), (1, "race")):
        m = win == w
        nf = frames[w]
        ym = int((m & (ty == 0)).sum())
        psg = int((m & (ty == 1)).sum())
        ym_counts = np.bincount(fr[m & (ty == 0)], minlength=nf)
        all_counts = np.bincount(fr[m], minlength=nf)
        notes = list(COMMON_NOTES)
        if psg == 0:
            notes.append("No PSG writes were logged in this window.")
        out[name] = {
            "frames": nf,
            "ym_writes": ym,
            "ym_writes_per_second": round(ym * 60.0 / nf, 4),
            "ym_writes_per_frame": {
                "mean": round(ym / nf, 4),
                "p90": round(float(np.percentile(ym_counts, 90)), 4),
                "max": int(ym_counts.max()),
            },
            "psg_writes": psg,
            "psg_writes_per_second": round(psg * 60.0 / nf, 4),
            "dac_writes": dac[w],
            "dac_writes_per_second": round(dac[w] * 60.0 / nf, 4),
            "keyon_events": keyon[w],
            "channels_keyed": sum(1 for v in keyon[w].values() if v > 0),
            "frames_with_any_write_fraction": round(float(np.count_nonzero(all_counts)) / nf, 4),
            "ym_registers_used": len(regs[w]),
            "notes": notes,
        }
    print(json.dumps(out, indent=2, sort_keys=True))

if __name__ == "__main__":
    main()
