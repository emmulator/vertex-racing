#!/usr/bin/env python3
"""Capture every 68000-side SVP access during the 600-frame race schedule.

Hooks (in the instrumented Genesis Plus GX core): the SVP port area
0xA15000-0xA1500F (word/byte reads and writes) and the cart DRAM window
0x300000-0x31FFFF (word/byte reads and writes).  The core keeps a ring buffer
of {frame, addr, value, pc, rw, size}; the capture drains it once per frame.
Output: local/svp/m68k_log.npz and local/svp/m68k_ops.json (one SVP op count
per frame).  ROM-derived, git-ignored.
"""
import os, sys, json, subprocess, ctypes as C
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
os.environ.setdefault("CORE", os.path.join(ROOT, "local/svp/core/genesis_plus_gx_libretro.so"))
os.environ.setdefault("ROM", os.path.expanduser("~/ROMs/genesis/Virtua Racing (USA).md"))
sys.path.insert(0, HERE)
from lr import *
from race import start_race, race_frame

OUT = os.path.join(ROOT, "local/svp")
os.makedirs(OUT, exist_ok=True)
N = int(sys.argv[1]) if len(sys.argv) > 1 else 600

syms = {}
for line in subprocess.run(["nm", os.environ["CORE"]], capture_output=True, text=True).stdout.splitlines():
    p = line.split()
    if len(p) == 3:
        syms[p[2]] = int(p[0], 16)
base = C.cast(lib.retro_init, C.c_void_p).value - syms["retro_init"]

def at(name):
    return base + syms[name]

ops_addr = at("svp_ops")
head_addr = at("svp_m68k_head")
count_addr = at("svp_m68k_count")
ring_addr = at("svp_m68k_ring")
frame_addr = at("svp_m68k_frame")
ring_size = C.c_uint32.from_address(at("svp_m68k_ring_size")).value

ENTRY = np.dtype([("frame", "<u4"), ("addr", "<u4"), ("value", "<u4"),
                  ("pc", "<u4"), ("rw", "<u2"), ("size", "<u2")])
assert ENTRY.itemsize == 20, ENTRY.itemsize

RingBytes = C.c_uint8 * (ring_size * ENTRY.itemsize)
ring = np.ctypeslib.as_array(RingBytes.from_address(ring_addr)).view(ENTRY).reshape(-1)

def ops():
    return C.c_ulonglong.from_address(ops_addr).value

def head():
    return C.c_uint32.from_address(head_addr).value

def count():
    return C.c_ulonglong.from_address(count_addr).value

# Boot and menus are not part of the measured schedule: drop their accesses.
start_race()
C.c_uint32.from_address(head_addr).value = 0
C.c_ulonglong.from_address(count_addr).value = 0

chunks = {k: [] for k in ("frame", "addr", "value", "pc", "rw", "size")}
op_counts = []
count_prev = 0
overflow_frames = 0
for k in range(N):
    C.c_uint32.from_address(frame_addr).value = k
    a = ops()
    race_frame(k)
    b = ops()
    op_counts.append(int(b - a))

    c = count()
    n = int(c - count_prev)
    if n:
        h = head()
        if n >= ring_size:
            start, nread = h, ring_size
            overflow_frames += 1
        else:
            start, nread = (h - n) % ring_size, n
        if start + nread <= ring_size:
            chunk = ring[start:start + nread].copy()
        else:
            chunk = np.concatenate([ring[start:].copy(),
                                    ring[:nread - (ring_size - start)].copy()])
        for key in chunks:
            chunks[key].append(chunk[key])
    count_prev = int(c)

data = {}
for key in chunks:
    if chunks[key]:
        data[key] = np.concatenate(chunks[key])
    else:
        data[key] = np.zeros(0, dtype=ENTRY[key])
np.savez(os.path.join(OUT, "m68k_log.npz"), **data)
json.dump([int(x) for x in op_counts], open(os.path.join(OUT, "m68k_ops.json"), "w"))
print(json.dumps({"accesses": int(data["frame"].size), "frames": N,
                  "ops": int(sum(op_counts)), "overflow_frames": overflow_frames}))
