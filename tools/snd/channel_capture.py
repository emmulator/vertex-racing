#!/usr/bin/env python3
"""Record each Genesis sound source on its own over the shared schedule.

The instrumented Genesis Plus GX core in local/snd/core_ch/ honours VR_CHMASK
(see tools/snd/ym-chmask.patch): bits 0-5 keep FM channels 1-6 (channel 6
includes the DAC when it is enabled), bit 6 keeps the PSG.  This script runs
the shared schedule once per mask, each in a fresh process, and writes 44.1 kHz
16-bit stereo WAVs under the git-ignored local/snd/ch/:

  menu_all.wav, menu_ch1..ch6.wav, menu_psg.wav   (all of start_race())
  race_all.wav, race_ch1..ch6.wav, race_psg.wav   (race_frame(0..599))

With mask 255 it also writes local/snd/ch/speed.json and local/snd/ch/ops.json.
The speed byte is read at 68000 address 0xFF9005 after every race frame; the
work RAM leads the displayed picture by 6 frames (docs/research/hud-ram.md),
so the stored series is shifted by that lead to give the HUD reading at each
race frame (the first 6 entries have no earlier RAM frame and keep the raw
read).  ops.json is the SVP op count per race frame, same format as task 12's
local/snd/ops.json.
"""
import os
import sys
import json
import wave
import ctypes as C
import subprocess

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
CORE = os.path.join(ROOT, "local/snd/core_ch/genesis_plus_gx_libretro.so")
ROM = os.path.expanduser("~/ROMs/genesis/Virtua Racing (USA).md")
OUT = os.path.join(ROOT, "local/snd/ch")
N_RACE = 600
SPEED_ADDR = 0x9005

# (VR_CHMASK, label)
SOURCES = [(255, "all")] + [(1 << i, "ch%d" % (i + 1)) for i in range(6)] + [(64, "psg")]


class Geometry(C.Structure):
    _fields_ = [("base_width", C.c_uint), ("base_height", C.c_uint),
                ("max_width", C.c_uint), ("max_height", C.c_uint),
                ("aspect_ratio", C.c_float)]


class Timing(C.Structure):
    _fields_ = [("fps", C.c_double), ("sample_rate", C.c_double)]


class AVInfo(C.Structure):
    _fields_ = [("geometry", Geometry), ("timing", Timing)]


def run_one(mask, label):
    """Run the schedule once with VR_CHMASK=mask and write its two WAVs."""
    os.environ["CORE"] = CORE
    os.environ["ROM"] = ROM
    os.environ["VR_CHMASK"] = str(mask)
    sys.path.insert(0, os.path.join(ROOT, "tools/svp"))

    import lr
    from race import start_race, race_frame

    # Resolve core symbols from nm offsets, as tools/svp/pmwrite_capture.py does.
    syms = {}
    for line in subprocess.run(["nm", CORE], capture_output=True, text=True).stdout.splitlines():
        p = line.split()
        if len(p) == 3:
            syms[p[2]] = int(p[0], 16)
    base = C.cast(lr.lib.retro_init, C.c_void_p).value - syms["retro_init"]

    def at(name):
        return base + syms[name]

    ops_addr = at("svp_ops")
    work_ram = at("work_ram")

    def ops():
        return C.c_ulonglong.from_address(ops_addr).value

    def speed():
        # Genesis Plus GX stores 16-bit words byte-swapped on a little-endian
        # host: READ_BYTE(BASE,ADDR) = BASE[ADDR ^ 1] (docs/research/hud-ram.md).
        return C.c_ubyte.from_address(work_ram + (SPEED_ADDR ^ 1)).value

    av = AVInfo()
    lr.lib.retro_get_system_av_info(C.byref(av))
    sample_rate = int(round(av.timing.sample_rate))
    assert sample_rate == 44100, sample_rate

    AUD = C.CFUNCTYPE(C.c_size_t, C.c_void_p, C.c_size_t)
    state = {"window": "menu", "menu": [], "race": [],
             "menu_callbacks": 0, "race_callbacks": 0}

    @AUD
    def audio_cb(data, frames):
        name = state["window"]
        state[name + "_callbacks"] += 1
        if data and frames:
            state[name].append(np.frombuffer(C.string_at(data, frames * 4),
                                             dtype="<i2").copy())
        return frames

    lr.keep.append(audio_cb)
    lr.lib.retro_set_audio_sample_batch(audio_cb)

    # Menu window: all of start_race() (boot, title, menus; 1,820 frames).
    start_race()

    # Race window: the shared 600-frame schedule.
    state["window"] = "race"
    speeds_raw = []
    ops_series = []
    prev_ops = ops()
    for k in range(N_RACE):
        race_frame(k)
        speeds_raw.append(int(speed()))
        cur = ops()
        ops_series.append(int(cur - prev_ops))
        prev_ops = cur

    # hud-ram.md: the work-RAM speed leads the displayed picture by 6 frames.
    # Align it to the HUD reading at each race frame; the first six have no
    # earlier RAM frame, so they keep the raw read.
    LEAD = 6
    speeds = speeds_raw[:LEAD] + speeds_raw[:-LEAD]

    def collect(name):
        if not state[name]:
            return np.zeros(0, dtype="<i2")
        return np.concatenate(state[name])

    def write_wav(name, samples):
        path = os.path.join(OUT, "%s_%s.wav" % (name, label))
        with wave.open(path, "wb") as w:
            w.setnchannels(2)
            w.setsampwidth(2)
            w.setframerate(sample_rate)
            w.writeframes(samples.astype("<i2", copy=False).tobytes())

    menu = collect("menu")
    race = collect("race")
    write_wav("menu", menu)
    write_wav("race", race)

    if mask == 255:
        with open(os.path.join(OUT, "speed.json"), "w") as f:
            json.dump(speeds, f)
        with open(os.path.join(OUT, "ops.json"), "w") as f:
            json.dump(ops_series, f)

    print(json.dumps({
        "mask": mask,
        "label": label,
        "sample_rate": sample_rate,
        "menu_frames": int(menu.size // 2),
        "race_frames": int(race.size // 2),
        "menu_callbacks": state["menu_callbacks"],
        "race_callbacks": state["race_callbacks"],
        "speed_first": speeds[:3],
        "speed_100_103": speeds[100:104],
        "speed_40_43": speeds[40:44],
        "ops_sum": int(sum(ops_series)),
    }, sort_keys=True))


def main():
    os.makedirs(OUT, exist_ok=True)
    if "--mask" in sys.argv:
        i = sys.argv.index("--mask")
        mask = int(sys.argv[i + 1])
        label = sys.argv[i + 2]
        run_one(mask, label)
        return
    for mask, label in SOURCES:
        subprocess.run([sys.executable, os.path.abspath(__file__),
                        "--mask", str(mask), label], check=True)


if __name__ == "__main__":
    main()
