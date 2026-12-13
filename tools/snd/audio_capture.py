#!/usr/bin/env python3
"""Record the original core's audio over start_race() + 600 race frames.

Runs the shared deterministic schedule (tools/svp/race.py) with the unmodified
Genesis Plus GX core in local/svp/core/, captures every sample the core hands
to the libretro audio-batch callback, and writes two 16-bit stereo WAVs at the
core's reported sample rate:

  local/snd/menu.wav   boot, title and menus (start_race())
  local/snd/race.wav   race_frame(0..599)

It then prints one JSON object (menu and race windows) with the measurements
and the projected storage sizes at the UVMC2 jack's 32 kHz mono rate.  All
floats are rounded to 4 decimals and keys are sorted so the output is stable.
"""
import os, sys, json, wave, ctypes as C
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
OUT = os.path.join(ROOT, "local/snd")
os.makedirs(OUT, exist_ok=True)

os.environ.setdefault("CORE", os.path.join(ROOT, "local/svp/core/genesis_plus_gx_libretro.so"))
os.environ.setdefault("ROM", os.path.expanduser("~/ROMs/genesis/Virtua Racing (USA).md"))
sys.path.insert(0, os.path.join(ROOT, "tools/svp"))

import lr
from race import start_race, race_frame

N_RACE = 600
JACK_RATE = 32000


class Geometry(C.Structure):
    _fields_ = [("base_width", C.c_uint), ("base_height", C.c_uint),
                ("max_width", C.c_uint), ("max_height", C.c_uint),
                ("aspect_ratio", C.c_float)]


class Timing(C.Structure):
    _fields_ = [("fps", C.c_double), ("sample_rate", C.c_double)]


class AVInfo(C.Structure):
    _fields_ = [("geometry", Geometry), ("timing", Timing)]


av = AVInfo()
lr.lib.retro_get_system_av_info(C.byref(av))
sample_rate = int(round(av.timing.sample_rate))
assert sample_rate > 0, av.timing.sample_rate

AUD = C.CFUNCTYPE(C.c_size_t, C.c_void_p, C.c_size_t)
state = {"window": "menu", "menu": [], "race": [],
         "menu_callbacks": 0, "race_callbacks": 0}


@AUD
def audio_batch(data, frames):
    """Copy the core's interleaved stereo int16 frames into the window."""
    name = state["window"]
    state[name + "_callbacks"] += 1
    if data and frames:
        # frames is the number of sample frames; each is left then right int16.
        state[name].append(np.frombuffer(C.string_at(data, frames * 4),
                                         dtype=np.int16).copy())
    return frames


lr.lib.retro_set_audio_sample_batch(audio_batch)
lr.keep.append(audio_batch)

# Menu window: all of start_race() (boot, title, menus; 1,820 emulated frames).
start_race()

# Race window: the shared 600-frame schedule.  The last menu callback has
# already returned, so no menu samples leak into the race list.
state["window"] = "race"
for k in range(N_RACE):
    race_frame(k)


def collect(name):
    if not state[name]:
        return np.zeros(0, dtype=np.int16)
    return np.concatenate(state[name])


def write_wav(path, samples):
    with wave.open(path, "wb") as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(sample_rate)
        w.writeframes(samples.astype("<i2", copy=False).tobytes())


def analyze(samples, frames):
    n = samples.size // 2
    x = samples.astype(np.int32).reshape(n, 2) if n else np.zeros((0, 2), np.int32)
    left, right = x[:, 0], x[:, 1]
    peak = int(np.abs(x).max()) if n else 0
    rms = float(np.sqrt(np.mean(x.astype(np.float64) ** 2))) if n else 0.0

    block = max(1, int(round(sample_rate * 0.01)))
    nblocks = n // block if n else 0  # complete 10 ms blocks only
    silent = 0
    for b in range(nblocks):
        seg = x[b * block:(b + 1) * block]
        if int(np.abs(seg).max()) < 64:
            silent += 1
    silent_fraction = float(silent / nblocks) if nblocks else 0.0

    if n > 1 and left.std() > 0 and right.std() > 0:
        lr_correlation = float(np.corrcoef(left, right)[0, 1])
    else:
        lr_correlation = 0.0

    win = max(1, int(round(10 * sample_rate)))
    if n == 0:
        loudest_10s_rms = 0.0
    elif n <= win:
        loudest_10s_rms = rms
    else:
        # Per-frame sum of L^2 + R^2; the loudest 10 s window is the maximum
        # window sum, divided by both channels' sample count.
        sumsq = np.concatenate(([0.0], np.cumsum(np.sum(x.astype(np.float64) ** 2, axis=1))))
        window_sums = sumsq[win:] - sumsq[:-win]
        loudest_10s_rms = float(np.sqrt(window_sums.max() / (2.0 * win)))

    seconds = round(n / sample_rate, 4)
    pcm16 = int(round(seconds * JACK_RATE * 2))
    adpcm4 = int(round(seconds * JACK_RATE / 2))  # pcm16 / 4, rounded to a byte
    return {
        "sample_rate": sample_rate,
        "channels": 2,
        "frames": frames,
        "samples_per_channel": int(n),
        "seconds": seconds,
        "peak": peak,
        "rms": round(rms, 4),
        "silent_fraction": round(silent_fraction, 4),
        "lr_correlation": round(lr_correlation, 4),
        "loudest_10s_rms": round(loudest_10s_rms, 4),
        "sizes_bytes": {
            "pcm16": pcm16,
            "adpcm4": adpcm4,
        },
        "kib_per_minute": {
            "pcm16": round(JACK_RATE * 2 * 60 / 1024, 4),
            "adpcm4": round(JACK_RATE * 0.5 * 60 / 1024, 4),
        },
    }


menu = collect("menu")
race = collect("race")
write_wav(os.path.join(OUT, "menu.wav"), menu)
write_wav(os.path.join(OUT, "race.wav"), race)

if menu.size == 0 and race.size == 0:
    # The fallback path: no samples reached the callback at all.
    note = os.path.join(ROOT, "docs/superpowers/blocked-task-13.md")
    os.makedirs(os.path.dirname(note), exist_ok=True)
    with open(note, "w") as f:
        f.write("# Blocked: task 13 audio capture\n\n")
        f.write("The libretro audio-batch callback delivered no samples.\n\n")
        f.write("Callback data pointers: %r\n" % (
            {"menu_callbacks": state["menu_callbacks"], "race_callbacks": state["race_callbacks"],
             "menu_chunks": len(state["menu"]), "race_chunks": len(state["race"])},))
        f.write("\nThe core reported sample rate %.4f and fps %.10f.\n"
                % (av.timing.sample_rate, av.timing.fps))
    print(json.dumps({"error": "no audio samples from the callback"}, sort_keys=True))
    sys.exit(1)

out = {"menu": analyze(menu, 1820),  # start_race(): 700 + 10*55 + 10*5 + 400 + 120
       "race": analyze(race, N_RACE)}
print(json.dumps(out, indent=2, sort_keys=True))
