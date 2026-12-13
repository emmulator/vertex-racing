#!/usr/bin/env python3
"""Print the JSON summary of the per-source sound capture (task 92).

Reads the eight WAVs per window written by tools/snd/channel_capture.py and the
task-12 register log local/snd/soundlog.npz.  For each window and source it
reports RMS, peak and the share of 10 ms blocks whose peak is at least 64; for
each window it reports the Pearson correlation of the sample-wise sum of the
seven single-source WAVs with the `all` WAV.  For the race it adds, per FM
channel, the frequency at the end of every frame (from registers 0xA0-0xA6 and
0x1A0-0x1A6 in the register log), the keyed-on fraction, min/max frequency over
keyed frames and the Pearson correlation of frequency with the speed.

The speed series is the work-RAM byte at 0xFF9005 aligned to the HUD frame with
the 6-frame lead measured in docs/research/hud-ram.md (see channel_capture.py).
All floats are rounded to 4 decimals and keys are sorted so the output is
stable.
"""
import json
import os
import wave

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
CH = os.path.join(ROOT, "local/snd/ch")
LOG = os.path.join(ROOT, "local/snd/soundlog.npz")

SOURCES = ["all", "ch1", "ch2", "ch3", "ch4", "ch5", "ch6", "psg"]
FM = ["ch1", "ch2", "ch3", "ch4", "ch5", "ch6"]
N_RACE = 600
BLOCK_SECONDS = 0.01
ACTIVE_PEAK = 64
MIN_KEYED = 30


def read_wav(path):
    with wave.open(path, "rb") as w:
        n = w.getnframes()
        sr = w.getframerate()
        raw = w.readframes(n)
    samples = np.frombuffer(raw, dtype="<i2")
    return samples, n, sr


def source_stats(samples, nframes, sample_rate):
    x = samples.astype(np.float64).reshape(nframes, 2) if nframes else np.zeros((0, 2))
    rms = float(np.sqrt(np.mean(x * x))) if nframes else 0.0
    peak = int(np.abs(samples).max()) if samples.size else 0
    block = max(1, int(round(sample_rate * BLOCK_SECONDS)))
    nblocks = nframes // block
    if nblocks:
        peaks = np.abs(x[:nblocks * block]).reshape(nblocks, block, 2).max(axis=(1, 2))
        active = float(np.count_nonzero(peaks >= ACTIVE_PEAK)) / nblocks
    else:
        active = 0.0
    return {"rms": round(rms, 4), "peak": peak, "active_fraction": round(active, 4)}


def freq_series(speed):
    """Return per-channel race-frame frequency, keyed fraction, min/max, speed_corr."""
    d = np.load(LOG)
    fr = d["frame"].astype(np.int64)
    ty = d["type"]
    po = d["port"]
    da = d["data"]
    win = d["window"]

    lo = {c: None for c in range(1, 7)}
    hi = {c: None for c in range(1, 7)}
    keyed = {c: False for c in range(1, 7)}
    freq = {c: [None] * N_RACE for c in range(1, 7)}
    keyser = {c: [False] * N_RACE for c in range(1, 7)}

    latch = 0
    prev = -1
    for i in range(len(fr)):
        w = int(win[i])
        f = int(fr[i])
        if w == 1:
            if prev >= 0 and f > prev:
                for ff in range(prev, f):
                    snapshot(ff, lo, hi, keyed, freq, keyser)
                prev = f
            elif prev < 0:
                prev = f

        t = int(ty[i])
        p = int(po[i])
        v = int(da[i])
        if t != 0:
            continue
        if p == 0:
            latch = v
        elif p == 2:
            latch = v | 0x100
        else:
            reg = latch
            for c in range(1, 4):
                if reg == 0xA0 + (c - 1):
                    lo[c] = v
                elif reg == 0xA4 + (c - 1):
                    hi[c] = v
            for c in range(4, 7):
                if reg == 0x1A0 + (c - 4):
                    lo[c] = v
                elif reg == 0x1A4 + (c - 4):
                    hi[c] = v
            if reg == 0x28:
                ch = (v & 3) + (3 if v & 4 else 0) + 1
                keyed[ch] = bool(v & 0xF0)

    if prev < 0:
        prev = 0
    for ff in range(prev, N_RACE):
        snapshot(ff, lo, hi, keyed, freq, keyser)

    out = {}
    for c in range(1, 7):
        name = "ch%d" % c
        keyed_frames = int(sum(keyser[c]))
        pairs = [(freq[c][f], speed[f]) for f in range(N_RACE)
                 if keyser[c][f] and freq[c][f] is not None]
        freqs = [x for x, _ in pairs]
        corr = None
        if len(pairs) >= MIN_KEYED:
            xs = np.array(freqs, dtype=np.float64)
            ys = np.array([y for _, y in pairs], dtype=np.float64)
            if xs.std() > 0 and ys.std() > 0:
                corr = float(np.corrcoef(xs, ys)[0, 1])
        out[name] = {
            "freq_hz": [round(x, 4) if x is not None else None for x in freq[c]],
            "keyed_frames": keyed_frames,
            "keyed_fraction": round(keyed_frames / N_RACE, 4),
            "min_freq_hz": round(min(freqs), 4) if freqs else None,
            "max_freq_hz": round(max(freqs), 4) if freqs else None,
            "speed_corr": round(corr, 4) if corr is not None else None,
        }
    return out


def snapshot(f, lo, hi, keyed, freq, keyser):
    for c in range(1, 7):
        keyser[c][f] = keyed[c]
        if lo[c] is not None and hi[c] is not None:
            fnum = ((hi[c] & 7) << 8) | lo[c]
            block = hi[c] >> 3
            freq[c][f] = fnum * 7670453.0 / (144.0 * (2.0 ** (21 - block)))


def main():
    out = {}
    counts = {}
    sample_rate = None
    for window in ("menu", "race"):
        arrs = {}
        nframes = None
        for src in SOURCES:
            samples, n, sr = read_wav(os.path.join(CH, "%s_%s.wav" % (window, src)))
            if nframes is None:
                nframes, sample_rate = n, sr
            arrs[src] = samples
        counts[window] = nframes
        summed = np.zeros(arrs["all"].size, dtype=np.int64)
        for src in SOURCES[1:]:
            summed += arrs[src].astype(np.int64)
        allv = arrs["all"].astype(np.float64)
        sum_corr = float(np.corrcoef(summed.astype(np.float64), allv)[0, 1])

        w = {"sum_corr": round(sum_corr, 4)}
        for src in SOURCES:
            w[src] = source_stats(arrs[src], nframes, sample_rate)
        if window == "race":
            with open(os.path.join(CH, "speed.json")) as f:
                speed = json.load(f)
            w["speed"] = speed
            for name, vals in freq_series(speed).items():
                w[name].update(vals)
        out[window] = w

    log_frames = [int(x) for x in np.load(LOG)["frames"]]
    out["meta"] = {
        "sample_rate": sample_rate,
        "active_block_seconds": BLOCK_SECONDS,
        "active_peak": ACTIVE_PEAK,
        "speed_lead_frames": 6,
        "windows": {
            "menu": {"frames": log_frames[0], "samples_per_channel": counts["menu"]},
            "race": {"frames": log_frames[1], "samples_per_channel": counts["race"]},
        },
    }
    print(json.dumps(out, indent=2, sort_keys=True))


if __name__ == "__main__":
    main()
