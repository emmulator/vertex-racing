#!/usr/bin/env python3
"""Summarize local/svp/pmwrites.npz as JSON on stdout.

Keys: total_writes, writes_by_space, top_writer_pcs (top 12), emit_writes_by_overlay
(the packet-store PCs 0x11e-0x125 and 0x159-0x15e), frames.
The sig -> overlay mapping is the run-time IRAM fingerprint measured for the four
overlays (docs/research/overlay-*.md); unknown sigs are labelled sig:<n>.
"""
import os, sys, json
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
NPZ = os.path.join(ROOT, "local/svp/pmwrites.npz")
SIG_TO_OVERLAY = {2517: "b1c7a7f0", 35349: "655090f8",
                  10129: "b541e133", 10061: "57c08ae6"}
SPACES = ("DRAM", "IRAM", "ROM", "other")

def overlay_name(s):
    return SIG_TO_OVERLAY.get(int(s), "sig:%d" % int(s))

d = np.load(NPZ)
frame = d["frame"].astype(np.int64)
space = d["space"].astype(np.int64)
addr = d["addr"].astype(np.int64)
pc = d["pc"].astype(np.int64)
sig = d["sig"].astype(np.int64)
total = int(frame.size)

counts = np.bincount(space, minlength=len(SPACES))
writes_by_space = {name: int(counts[i]) for i, name in enumerate(SPACES)}

top = []
if total:
    key = ((sig.astype(np.uint64) << 18) | (pc.astype(np.uint64) << 2) |
           space.astype(np.uint64))
    order = np.argsort(key, kind="stable")
    sk, sa = key[order], addr[order]
    uk, idx, cnt = np.unique(sk, return_index=True, return_counts=True)
    amin = np.minimum.reduceat(sa, idx)
    amax = np.maximum.reduceat(sa, idx)
    rows = []
    for i in range(len(uk)):
        s = int(uk[i] >> 18)
        p = int((uk[i] >> 2) & 0xffff)
        sp = int(uk[i] & 3)
        rows.append(dict(overlay=overlay_name(s), pc=p, count=int(cnt[i]),
                         space=SPACES[sp], addr_min=int(amin[i]), addr_max=int(amax[i])))
    rows.sort(key=lambda r: (-r["count"], r["overlay"], r["pc"], r["space"]))
    top = rows[:12]

emit = {}
mask = ((pc >= 0x11e) & (pc <= 0x125)) | ((pc >= 0x159) & (pc <= 0x15e))
if total and mask.any():
    sel_sig = sig[mask].astype(np.uint64)
    sel_pc = pc[mask].astype(np.uint64)
    uk, cnt = np.unique((sel_sig << 16) | sel_pc, return_counts=True)
    for i in range(len(uk)):
        name = overlay_name(int(uk[i] >> 16))
        emit.setdefault(name, {})[f"0x{int(uk[i] & 0xffff):03x}"] = int(cnt[i])
    for name in emit:
        emit[name] = dict(sorted(emit[name].items()))

frames = len(json.load(open(os.path.join(ROOT, "local/svp/pm_ops.json"))))
out = dict(total_writes=total, writes_by_space=writes_by_space,
           top_writer_pcs=top, emit_writes_by_overlay=emit, frames=frames)
print(json.dumps(out, indent=1, sort_keys=True))
