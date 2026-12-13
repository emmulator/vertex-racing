#!/usr/bin/env python3
"""Split the YM2612 DAC write stream into individual sounds (task 16).

Reads local/snd/soundlog.npz (task 12's YM2612/PSG write log), reconstructs
the DAC data writes (data-port write after an address-port write of 0x2A on
part I), splits them into runs, estimates each run's write rate from its
timestamps, groups runs with identical/prefix byte sequences into distinct
sounds, tests long runs for a loop, writes one 16-bit mono WAV per distinct
sound to local/snd/dac/NN.wav, and prints the JSON summary.

Cycle unit: the hook timestamps are master-clock cycles.  MCYCLES_PER_LINE is
3420 and an NTSC frame is 262 lines, so one frame is 896,040 cycles; the
largest per-frame value in the log is ~896,205 (frame overrun).  The core's
frame rate is 59.92274340431231, so the clock is 896,040 * fps = 53,693,175 Hz.

Rate per run = (samples - 1) / (last timestamp - first timestamp), i.e. the
mean DAC write rate over the run.  A gap longer than 20 ms or any change of
DAC enable (register 0x2B bit 7) between consecutive writes starts a new run.

All floats are rounded to 4 decimals and keys are sorted, so the printed JSON
is stable and equals the committed docs/research/dac-sounds.json.
"""
import os
import sys
import json
import glob
import wave
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
LOG = os.path.join(ROOT, "local/snd/soundlog.npz")
WAVDIR = os.path.join(ROOT, "local/snd/dac")

CLOCK_HZ = 53693175.0          # master clock: 896040 cycles/frame * 59.9227434 fps
CYCLES_PER_FRAME = 896040      # 3420 MCYCLES_PER_LINE * 262 NTSC lines
FRAME_RATE = 59.92274340431231
GAP_SECONDS = 0.020            # a run ends at a gap longer than this
LOOP_MIN_SECONDS = 1.0         # only runs longer than 1 s are tested for a loop
LOOP_MIN_MATCH = 0.90          # share of bytes that must equal the byte p earlier


def r4(x):
    return round(float(x), 4)


def median_r4(values):
    return r4(float(np.median(values))) if len(values) else 0.0


def main():
    d = np.load(LOG)
    frame = d["frame"].astype(np.int64)
    cycles = d["cycles"].astype(np.int64)
    typ = d["type"]
    port = d["port"]
    data = d["data"]
    window = d["window"]
    frames = [int(x) for x in d["frames"]]

    # Walk the YM writes once.  Address-port writes latch a register per part;
    # data-port writes apply to that part's latch.  Track the DAC-enable bit
    # (register 0x2B bit 7) and count its changes, so a run can be split at a
    # change even when several enable writes happen between DAC samples.
    latch1 = latch2 = 0
    enable = 0
    transitions = 0
    dac = []                      # (window, abs_cycles, byte, enable, transitions)
    for i in range(len(frame)):
        if int(typ[i]) != 0:
            continue
        p = int(port[i])
        v = int(data[i])
        w = int(window[i])
        f = int(frame[i])
        c = int(cycles[i])
        if p == 0:
            latch1 = v
        elif p == 2:
            latch2 = v | 0x100
        latch = latch1 if p in (0, 1) else latch2
        reg = latch & 0x1FF
        if p & 1:
            if reg == 0x2B:
                new_enable = (v >> 7) & 1
                if new_enable != enable:
                    transitions += 1
                enable = new_enable
            elif reg == 0x2A:
                dac.append((w, f * CYCLES_PER_FRAME + c, v, enable, transitions))

    # Split into runs: gap > 20 ms or any DAC-enable transition since the
    # previous DAC write.
    gap_cycles = GAP_SECONDS * CLOCK_HZ
    runs = []
    current = []
    prev = None
    for e in dac:
        if prev is not None and (e[0] != prev[0] or e[1] - prev[1] > gap_cycles
                                 or e[4] != prev[4]):
            runs.append(current)
            current = []
        current.append(e)
        prev = e
    if current:
        runs.append(current)

    seqs = [bytes(e[2] for e in r) for r in runs]

    def run_seconds(r):
        return (r[-1][1] - r[0][1]) / CLOCK_HZ

    def run_rate(r):
        s = run_seconds(r)
        return (len(r) - 1) / s if s > 0 else 0.0

    # Union runs that are identical or where one is a prefix of the other.
    n = len(runs)
    parent = list(range(n))

    def find(x):
        while parent[x] != x:
            parent[x] = parent[parent[x]]
            x = parent[x]
        return x

    def union(a, b):
        ra, rb = find(a), find(b)
        if ra != rb:
            parent[rb] = ra

    for i in range(n):
        for j in range(i + 1, n):
            a, b = seqs[i], seqs[j]
            if a == b or a == b[:len(a)] or b == a[:len(b)]:
                union(i, j)

    components = {}
    for i in range(n):
        components.setdefault(find(i), []).append(i)
    # Deterministic ids: longest representative first, then first occurrence.
    ordered = sorted(components.values(),
                     key=lambda m: (-max(len(seqs[i]) for i in m), min(m)))
    # Loop test for runs longer than 1 s: shortest p <= N/2 with at least 90%
    # of bytes equal to the byte p earlier.
    looped_run = {}
    for i, r in enumerate(runs):
        if run_seconds(r) <= LOOP_MIN_SECONDS:
            continue
        b = seqs[i]
        nbytes = len(b)
        period = None
        for p in range(1, nbytes // 2 + 1):
            if nbytes - p <= 0:
                continue
            eq = sum(1 for k in range(p, nbytes) if b[k] == b[k - p])
            if eq / (nbytes - p) >= LOOP_MIN_MATCH:
                period = p
                break
        if period is not None:
            looped_run[i] = period

    # Window statistics.
    out = {}
    for w, name in ((0, "menu"), (1, "race")):
        rr = [r for r in runs if r[0][0] == w]
        durs = [run_seconds(r) for r in rr]
        rates = [run_rate(r) for r in rr]
        comps = {find(i) for i in range(n) if runs[i][0][0] == w}
        loops = [p / run_rate(runs[i]) for i, p in looped_run.items()
                 if runs[i][0][0] == w]
        window_dac_writes = sum(1 for e in dac if e[0] == w)
        assigned_writes = sum(len(r) for r in rr)
        out[name] = {
            "frames": frames[w],
            "window_seconds": r4(frames[w] / FRAME_RATE),
            "dac_writes": window_dac_writes,
            "runs": len(rr),
            "run_seconds": {"min": r4(min(durs)), "median": median_r4(durs),
                            "max": r4(max(durs))},
            "rate_hz": {"min": r4(min(rates)), "median": median_r4(rates),
                        "max": r4(max(rates))},
            "distinct_sounds": len(comps),
            "writes_in_distinct_fraction": r4(assigned_writes / window_dac_writes) if window_dac_writes else 0.0,
            "looped_runs": len(loops),
            "loop_seconds": sorted(r4(x) for x in loops),
            "dac_active_seconds": r4(sum(durs)),
            "notes": [
                "DAC writes are YM part-I data-port writes after an address-port write of 0x2A.",
                "A run ends at a gap longer than 20 ms or at any DAC-enable (0x2B bit 7) transition.",
                "rate_hz per run is (samples-1)/(last-first timestamp); window stats cover all runs, including DAC-disabled idle runs.",
                "looped_runs counts runs longer than 1 s whose shortest period p <= N/2 reaches 90% byte equality.",
            ],
        }

    # Distinct sounds, with per-window occurrence and time totals.
    sounds = []
    total_bytes = 0
    pcm16_32k = 0.0
    for cid, members in enumerate(ordered):
        rep = max(members, key=lambda i: (len(seqs[i]), -i))
        b = seqs[rep]
        rate = run_rate(runs[rep])
        seconds = len(b) / rate if rate > 0 else 0.0
        total_bytes += len(b)
        pcm16_32k += seconds * 32000.0 * 2.0
        wocc = [0, 0]
        wsec = [0.0, 0.0]
        for i in members:
            wocc[runs[i][0][0]] += 1
            wsec[runs[i][0][0]] += run_seconds(runs[i])
        looped = any(i in looped_run for i in members)
        enabled_runs = sum(1 for i in members if runs[i][0][3] == 1)
        sounds.append({
            "id": cid,
            "dac_enabled_runs": enabled_runs,
            "dac_disabled_runs": len(members) - enabled_runs,
            "windows": [nm for nm, present in (("menu", wocc[0]), ("race", wocc[1])) if present],
            "occurrences": len(members),
            "window_occurrences": {"menu": wocc[0], "race": wocc[1]},
            "samples": len(b),
            "rate_hz": r4(rate),
            "seconds": r4(seconds),
            "window_seconds": {"menu": r4(wsec[0]), "race": r4(wsec[1])},
            "looped": bool(looped),
        })

    # Race time split: sum of actual run durations per distinct sound.
    race_total = sum(run_seconds(r) for r in runs if r[0][0] == 1)
    enabled_total = sum(run_seconds(r) for r in runs if r[0][0] == 1 and r[0][3] == 1)
    disabled_total = race_total - enabled_total
    by_sound = []
    for snd in sounds:
        sec = snd["window_seconds"]["race"]
        if sec > 0:
            by_sound.append({"id": snd["id"], "seconds": sec,
                             "enabled": snd["dac_enabled_runs"] > 0,
                             "fraction": r4(sec / race_total) if race_total else 0.0})
    by_sound.sort(key=lambda x: (-x["seconds"], x["id"]))

    out["timing"] = {
        "clock_hz": int(CLOCK_HZ),
        "cycles_per_frame": CYCLES_PER_FRAME,
        "frame_rate": r4(FRAME_RATE),
        "mcycles_per_line": 3420,
        "lines_per_frame": 262,
        "max_frame_cycles": int(cycles.max()),
    }
    out["distinct_total"] = len(sounds)
    out["shared_distinct_total"] = sum(1 for snd in sounds if len(snd["windows"]) == 2)
    out["distinct_bytes_total"] = total_bytes
    out["storage_bytes"] = {
        "raw8": total_bytes,
        "pcm16_32k": int(round(pcm16_32k)),
    }
    out["race_time_split"] = {
        "window_seconds": r4(600 / FRAME_RATE),
        "dac_active_seconds": r4(race_total),
        "dac_active_fraction": r4(race_total / (600 / FRAME_RATE)),
        "enabled_seconds": r4(enabled_total),
        "disabled_seconds": r4(disabled_total),
        "by_sound": by_sound,
    }
    out["rules"] = {
        "gap_ms": r4(GAP_SECONDS * 1000.0),
        "loop_min_seconds": LOOP_MIN_SECONDS,
        "loop_min_match": LOOP_MIN_MATCH,
        "loop_max_period_fraction": 0.5,
    }
    out["sounds"] = sounds
    out["notes"] = [
        "Cycles are master-clock cycles: 896,040 per NTSC frame (3420 MCYCLES_PER_LINE x 262 lines), 53,693,175 Hz.",
        "The largest per-frame cycle value in the log is about 896,205, confirming the 896,040-cycles/frame unit with frame overrun.",
        "Each DAC data write is one 8-bit sample; the WAVs store it as 16-bit signed PCM ((byte-128)*256) at the sound's measured rate rounded to whole Hz.",
        "Runs are grouped into one distinct sound when their byte sequences are identical or one is a prefix of another (transitive closure).",
        "A shorter prefix of a longer sound is a truncated occurrence, not a separate sound; the longest run supplies the stored bytes.",
        "Some DAC-disabled runs are constant center/idle values; they are still runs because every DAC write belongs to a run, so writes_in_distinct_fraction is 1.0.",
        "distinct_bytes_total is the sum of the stored 8-bit sample counts; storage_bytes.pcm16_32k resamples each distinct sound's seconds at 32 kHz, 16-bit mono.",
        "menu = all frames of start_race() (boot through menu); race = race_frame(0..599).",
    ]

    # Write one WAV per distinct sound (overwrite any stale files).
    os.makedirs(WAVDIR, exist_ok=True)
    for p in glob.glob(os.path.join(WAVDIR, "*.wav")):
        os.remove(p)
    for snd in sounds:
        rep = max(ordered[snd["id"]], key=lambda i: (len(seqs[i]), -i))
        b = seqs[rep]
        rate = int(round(snd["rate_hz"]))
        pcm = ((np.frombuffer(b, dtype=np.uint8).astype(np.int16) - 128) * 256).astype("<i2")
        path = os.path.join(WAVDIR, f"{snd['id']:02d}.wav")
        with wave.open(path, "wb") as wf:
            wf.setnchannels(1)
            wf.setsampwidth(2)
            wf.setframerate(rate)
            wf.writeframes(pcm.tobytes())

    print(json.dumps(out, indent=2, sort_keys=True))


if __name__ == "__main__":
    main()
