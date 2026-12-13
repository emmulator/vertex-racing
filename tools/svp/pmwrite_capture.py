#!/usr/bin/env python3
"""Capture every SVP write to programmed memory during the 600-frame race schedule.

Uses the instrumented Genesis Plus GX core: core/cart_hw/svp/ssp16.c keeps a ring
buffer (svp_pmw_ring) of writes through PM0-PM4, with the current overlay sig.
Output: local/svp/pmwrites.npz (frame, reg, space, addr, value, pc, sig) and
local/svp/pm_ops.json (one SVP op count per frame).  ROM-derived, git-ignored.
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
head_addr = at("svp_pmw_head")
count_addr = at("svp_pmw_count")
ring_addr = at("svp_pmw_ring")
ring_size = C.c_uint32.from_address(at("svp_pmw_ring_size")).value
assert ring_size == 1 << 20, ring_size

def ops():
    return C.c_ulonglong.from_address(ops_addr).value

def head():
    return C.c_uint32.from_address(head_addr).value

def count():
    return C.c_ulonglong.from_address(count_addr).value

Ring = C.c_uint32 * (ring_size * 6)
ring = np.ctypeslib.as_array(Ring.from_address(ring_addr)).reshape(ring_size, 6)

# Boot and menus are not part of the measured schedule: drop their writes.
start_race()
C.c_uint32.from_address(head_addr).value = 0
C.c_ulonglong.from_address(count_addr).value = 0

chunks = {k: [] for k in ("frame", "reg", "space", "addr", "value", "pc", "sig")}
op_counts = []
count_prev = 0
for k in range(N):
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
        else:
            start, nread = (h - n) % ring_size, n
        if start + nread <= ring_size:
            chunk = ring[start:start + nread].copy()
        else:
            chunk = np.concatenate([ring[start:].copy(),
                                    ring[:nread - (ring_size - start)].copy()])
        chunks["frame"].append(np.full(nread, k, np.uint16))
        chunks["reg"].append(chunk[:, 0].astype(np.uint8))
        chunks["space"].append(chunk[:, 1].astype(np.uint8))
        chunks["addr"].append(chunk[:, 2].astype(np.uint32))
        chunks["value"].append(chunk[:, 3].astype(np.uint16))
        chunks["pc"].append(chunk[:, 4].astype(np.uint16))
        chunks["sig"].append(chunk[:, 5].astype(np.uint16))
    count_prev = int(c)

def cat(key, dtype):
    if not chunks[key]:
        return np.zeros(0, dtype=dtype)
    return np.concatenate(chunks[key]).astype(dtype, copy=False)

data = dict(frame=cat("frame", np.uint16), reg=cat("reg", np.uint8),
            space=cat("space", np.uint8), addr=cat("addr", np.uint32),
            value=cat("value", np.uint16), pc=cat("pc", np.uint16),
            sig=cat("sig", np.uint16))
np.savez(os.path.join(OUT, "pmwrites.npz"), **data)
json.dump([int(x) for x in op_counts], open(os.path.join(OUT, "pm_ops.json"), "w"))
print(json.dumps({"writes": int(data["frame"].size), "frames": N,
                  "ops": int(sum(op_counts))}))
