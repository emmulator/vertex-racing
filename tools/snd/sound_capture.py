#!/usr/bin/env python3
"""Capture every YM2612 and PSG write during the shared menu + 600-frame race.

Uses the instrumented Genesis Plus GX core in local/snd/core/ whose patch
(tools/snd/ym-psg-log.patch) keeps a ring buffer of every fm_write/psg_write
with the frame-relative cycle timestamp.  The ring is drained after every
emulated frame from our own libretro audio-batch callback, which runs at the
end of retro_run.

Output (all under the git-ignored local/snd/):
  soundlog.npz  frame, cycles, type (0=YM, 1=PSG), port, data, window (0=menu, 1=race)
  ops.json      SVP op count for each of the 600 race frames

The SVP op counter is the core's svp_ops symbol, read through nm offsets from
retro_init exactly like tools/svp/pmwrite_capture.py does.
"""
import os, sys, json, subprocess, ctypes as C
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
os.environ.setdefault("CORE", os.path.join(ROOT, "local/snd/core/genesis_plus_gx_libretro.so"))
os.environ.setdefault("ROM", os.path.expanduser("~/ROMs/genesis/Virtua Racing (USA).md"))
sys.path.insert(0, os.path.join(ROOT, "tools/svp"))
from lr import *
from race import start_race, race_frame

OUT = os.path.join(ROOT, "local/snd")
os.makedirs(OUT, exist_ok=True)
N_RACE = 600

# Resolve core symbols from nm offsets, as pmwrite_capture.py does.
syms = {}
for line in subprocess.run(["nm", os.environ["CORE"]], capture_output=True, text=True).stdout.splitlines():
    p = line.split()
    if len(p) == 3:
        syms[p[2]] = int(p[0], 16)
base = C.cast(lib.retro_init, C.c_void_p).value - syms["retro_init"]

def at(name):
    return base + syms[name]

# Ring layout must match snd_log_entry_t in tools/snd/ym-psg-log.patch.
RAW = np.dtype([("frame", "<u4"), ("cycles", "<u4"), ("type", "<u2"),
                ("port", "<u2"), ("data", "<u2"), ("pad", "<u2")])
ring_size = C.c_uint32.from_address(at("snd_log_ring_size")).value
assert ring_size and (ring_size & (ring_size - 1)) == 0, ring_size
ring_bytes = (C.c_char * (ring_size * RAW.itemsize)).from_address(at("snd_log_ring"))
raw = np.frombuffer(ring_bytes, dtype=RAW, count=ring_size)
head_addr = at("snd_log_head")
count_addr = at("snd_log_count")
frame_addr = at("snd_log_frame")
ops_addr = at("svp_ops")

def ops():
    return C.c_ulonglong.from_address(ops_addr).value

count_prev = 0

def drain():
    """Return the entries logged since the previous drain."""
    global count_prev
    total = int(C.c_ulonglong.from_address(count_addr).value)
    n = total - count_prev
    count_prev = total
    if n <= 0:
        return None
    assert n <= ring_size, (n, ring_size)
    head = C.c_uint32.from_address(head_addr).value
    start = (head - n) % ring_size
    if start + n <= ring_size:
        chunk = raw[start:start + n].copy()
    else:
        chunk = np.concatenate([raw[start:].copy(),
                                raw[:n - (ring_size - start)].copy()])
    return chunk

state = {"window": 0, "menu_frames": 0, "race_frames": 0,
         "menu": [], "race": [], "ops": [], "prev_ops": None}
keep = []

AUD = C.CFUNCTYPE(C.c_size_t, C.c_void_p, C.c_size_t)

@AUD
def audio_cb(data, frames):
    chunk = drain()
    w = state["window"]
    if chunk is not None:
        (state["menu"] if w == 0 else state["race"]).append(chunk)
    if w == 0:
        state["menu_frames"] += 1
    else:
        state["race_frames"] += 1
        cur = ops()
        state["ops"].append(int(cur - state["prev_ops"]))
        state["prev_ops"] = cur
    return frames

keep.append(audio_cb)
lib.retro_set_audio_sample_batch(audio_cb)

# Menu window: everything before the race (boot + menus), drained every frame.
start_race()

# Reset the ring and frame counter for the race window.  The final menu-frame
# callback already drained, so the ring is empty here.
C.c_uint32.from_address(head_addr).value = 0
C.c_ulonglong.from_address(count_addr).value = 0
C.c_uint32.from_address(frame_addr).value = 0
count_prev = 0
state["window"] = 1
state["prev_ops"] = ops()
for k in range(N_RACE):
    race_frame(k)

def cat(chunks, key):
    if not chunks:
        return np.zeros(0, dtype=RAW[key])
    return np.concatenate([c[key] for c in chunks]).astype(RAW[key], copy=False)

menu = state["menu"]
race = state["race"]
menu_writes = sum(len(c) for c in menu)
race_writes = sum(len(c) for c in race)
window = np.concatenate([np.zeros(menu_writes, np.uint8), np.ones(race_writes, np.uint8)])
data = dict(frame=np.concatenate([cat(menu, "frame"), cat(race, "frame")]),
            cycles=np.concatenate([cat(menu, "cycles"), cat(race, "cycles")]),
            type=np.concatenate([cat(menu, "type"), cat(race, "type")]),
            port=np.concatenate([cat(menu, "port"), cat(race, "port")]),
            data=np.concatenate([cat(menu, "data"), cat(race, "data")]),
            window=window,
            frames=np.array([state["menu_frames"], state["race_frames"]], np.uint32))
np.savez(os.path.join(OUT, "soundlog.npz"), **data)
json.dump(state["ops"], open(os.path.join(OUT, "ops.json"), "w"))
print(json.dumps({"menu_frames": state["menu_frames"], "race_frames": state["race_frames"],
                  "writes": int(window.size), "menu_writes": int(menu_writes),
                  "race_writes": int(race_writes),
                  "ops_sum": int(sum(state["ops"]))}))
