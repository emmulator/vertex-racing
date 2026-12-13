#!/usr/bin/env python3
"""Print the YM2612 feature summary of local/snd/soundlog.npz (task 93).

Reads task 12's register log and, for the menu and race windows, reports which
YM2612 features were in effect at each key-on: algorithm/feedback, AMS/FMS,
SSG-EG, channel-3 special mode, timers, LFO and DAC enable, plus the distinct
instruments (operator registers + 0xB0/0xB4) and the key-on frequency range.
No emulator is run.  All floats are rounded to 4 decimals and keys are sorted
so the output is stable.

Definitions:
  key-on event   YM data write to 0x28 with a nonzero operator mask (the task 12
                 rule), so keyon_events equals docs/research/sound-activity.json.
  in effect      the register state just before the key-on write, carried over
                 from earlier writes and across the menu/race boundary.
  channel        (0x28 & 3) + 3 if (0x28 & 4), ch1..ch6.
  register map   ch1-3 use port 0, ch4-6 port 1 (0x100 offset).  The 0xB0+n
                 FB/algorithm register is 0xB0+n for ch1-3 and 0x1B0+n for
                 ch4-6; the 0xB4+n AMS/FMS/pan register is 0xB4+n / 0x1B4+n.
                 Operator registers are 0x30/0x40/.../0x90 + op*4 + channel
                 (plus 0x100 for ch4-6).  The reset state (Genesis Plus GX
                 YM2612ResetChip) is 0 for 0x30-0xB2 and 0xC0 for 0xB4-0xB6,
                 both ports; 0x22 and 0x27 are 0 after chip init.
  freq_hz        task 92's formula: fnum * 7670453 / (144 * 2^(21 - block)),
                 fnum = ((0xA4+n & 7) << 8) | 0xA0+n and block = 0xA4+n >> 3.
"""
import json
import os

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
LOG = os.path.join(ROOT, "local/snd/soundlog.npz")

CHANNELS = ["ch%d" % i for i in range(1, 7)]
OP_BLOCKS = (0x30, 0x40, 0x50, 0x60, 0x70, 0x80, 0x90)


def reg_base(ch, block):
    """Register address of one operator block for channel ch (0..5)."""
    return (0x100 if ch >= 3 else 0) + block + (ch % 3)


def main():
    d = np.load(LOG)
    fr = d["frame"].astype(np.int64)
    ty = d["type"].astype(np.int64)
    po = d["port"].astype(np.int64)
    da = d["data"].astype(np.int64)
    win = d["window"].astype(np.int64)
    nframes = [int(x) for x in d["frames"]]

    # YM2612 reset state, as written by YM2612ResetChip (both ports).
    regs = {}
    for base in range(0x30, 0xB3):
        regs[base] = 0
        regs[base | 0x100] = 0
    for base in range(0xB4, 0xB7):
        regs[base] = 0xC0
        regs[base | 0x100] = 0xC0

    keyed = [False] * 6
    latch = 0
    dac_events = [[], []]
    acc = []
    for _ in (0, 1):
        acc.append({
            "keyon_events": {c: 0 for c in CHANNELS},
            "algorithms": {c: set() for c in CHANNELS},
            "feedback": {c: set() for c in CHANNELS},
            "ams": {c: set() for c in CHANNELS},
            "fms": {c: set() for c in CHANNELS},
            "lfo": {"ever_enabled": False, "rates": set()},
            "ssg_eg_used": False,
            "ch3_special": False,
            "timer_writes": 0,
            "patches": set(),
            "patches_per_channel": {c: set() for c in CHANNELS},
            "freq": {c: [] for c in CHANNELS},
        })

    for f, t, p, v, w in zip(fr, ty, po, da, win):
        f = int(f); t = int(t); p = int(p); v = int(v); w = int(w)
        if t != 0:  # PSG write
            continue
        if p == 0:  # address port 0
            latch = v
            continue
        if p == 2:  # address port 1
            latch = v | 0x100
            continue
        reg = latch
        regs[reg] = v
        a = acc[w]

        if reg == 0x28:
            c = v & 3
            if c == 3:
                # The YM2612 ignores a 0x28 write with channel 3.  The four
                # such writes in this log are 0x03 (mask 0), so task 12's
                # nonzero-mask key-on count is unaffected.
                continue
            ch = c + (3 if (v & 4) else 0)
            keyed[ch] = bool(v & 0xF0)
            if keyed[ch]:
                name = CHANNELS[ch]
                a["keyon_events"][name] += 1
                b0 = regs[0xB0 + (ch % 3) + (0x100 if ch >= 3 else 0)]
                b4 = regs[0xB4 + (ch % 3) + (0x100 if ch >= 3 else 0)]
                a["algorithms"][name].add((b0 >> 3) & 7)
                a["feedback"][name].add(b0 & 7)
                a["ams"][name].add((b4 >> 4) & 3)
                a["fms"][name].add(b4 & 7)
                inst = tuple(regs[reg_base(ch, blk) + op * 4]
                             for blk in OP_BLOCKS for op in range(4))
                inst += (b0, b4)
                a["patches"].add(inst)
                a["patches_per_channel"][name].add(inst)
                lo = regs.get(0xA0 + (ch % 3) + (0x100 if ch >= 3 else 0))
                hi = regs.get(0xA4 + (ch % 3) + (0x100 if ch >= 3 else 0))
                if lo is not None and hi is not None:
                    fnum = ((hi & 7) << 8) | lo
                    block = hi >> 3
                    a["freq"][name].append(
                        fnum * 7670453.0 / (144.0 * (2.0 ** (21 - block))))

        if 0x90 <= reg <= 0x9F:
            local = reg & 3
            if local != 3:
                ch = local + (3 if reg >= 0x100 else 0)
                if keyed[ch] and (v & 0x08):
                    a["ssg_eg_used"] = True
        if reg == 0x27:
            if v & 0xC0:
                a["ch3_special"] = True
        if 0x24 <= reg <= 0x27:
            a["timer_writes"] += 1
        if reg == 0x22:
            if v & 0x08:
                a["lfo"]["ever_enabled"] = True
            a["lfo"]["rates"].add(v & 7)
        if reg == 0x2B:
            dac_events[w].append((f, bool(v & 0x80)))

    out = {}
    state = False  # DAC enable persists across the menu/race boundary
    for w, name in ((0, "menu"), (1, "race")):
        a = acc[w]
        ev = dac_events[w]
        j = 0
        enabled = 0
        for f in range(nframes[w]):
            while j < len(ev) and ev[j][0] <= f:
                state = ev[j][1]
                j += 1
            if state:
                enabled += 1
        assert j == len(ev), (name, j, len(ev))
        out[name] = {
            "keyon_events": {c: a["keyon_events"][c] for c in CHANNELS},
            "algorithms": {c: sorted(int(x) for x in a["algorithms"][c])
                           for c in CHANNELS},
            "feedback": {c: sorted(int(x) for x in a["feedback"][c])
                         for c in CHANNELS},
            "lfo": {"ever_enabled": bool(a["lfo"]["ever_enabled"]),
                    "rates": sorted(int(x) for x in a["lfo"]["rates"])},
            "ams_fms": {c: {"ams": sorted(int(x) for x in a["ams"][c]),
                            "fms": sorted(int(x) for x in a["fms"][c])}
                        for c in CHANNELS},
            "ssg_eg_used": bool(a["ssg_eg_used"]),
            "ch3_special": bool(a["ch3_special"]),
            "timer_writes": int(a["timer_writes"]),
            "dac_enabled_fraction": round(enabled / nframes[w], 4),
            "patches": len(a["patches"]),
            "patches_per_channel": {c: len(a["patches_per_channel"][c])
                                    for c in CHANNELS},
            "freq_hz_range": {
                c: {"min": round(min(a["freq"][c]), 4) if a["freq"][c] else None,
                    "max": round(max(a["freq"][c]), 4) if a["freq"][c] else None}
                for c in CHANNELS},
        }
    print(json.dumps(out, indent=2, sort_keys=True))


if __name__ == "__main__":
    main()
