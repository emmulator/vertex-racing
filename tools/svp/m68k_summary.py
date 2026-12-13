#!/usr/bin/env python3
"""Summarize local/svp/m68k_log.npz as JSON on stdout.

Keys: total_accesses, by_address ({hex addr: {reads, writes}}),
dram_words_written_per_frame {mean,min,max}, first_frame_sequence (the first
40 accesses of frame 300), frames.
"""
import os, json
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
NPZ = os.path.join(ROOT, "local/svp/m68k_log.npz")
OPS = os.path.join(ROOT, "local/svp/m68k_ops.json")
DRAM_LO, DRAM_HI = 0x300000, 0x31FFFF


def hexaddr(a):
    return f"{int(a):06x}"


def main():
    d = np.load(NPZ)
    frame = d["frame"].astype(np.int64)
    addr = d["addr"].astype(np.int64)
    value = d["value"].astype(np.int64)
    pc = d["pc"].astype(np.int64)
    rw = d["rw"].astype(np.int64)
    size = d["size"].astype(np.int64)
    total = int(frame.size)

    by_address = {}
    if total:
        uaddr, inv, cnt = np.unique(addr, return_inverse=True, return_counts=True)
        reads = np.bincount(inv[rw == 0], minlength=uaddr.size)
        writes = np.bincount(inv[rw == 1], minlength=uaddr.size)
        for i in np.argsort(uaddr):
            by_address[hexaddr(uaddr[i])] = {"reads": int(reads[i]),
                                             "writes": int(writes[i])}

    frames = len(json.load(open(OPS)))
    words = ((rw == 1) & (addr >= DRAM_LO) & (addr <= DRAM_HI) & (size == 2))
    per_frame = np.bincount(frame[words], minlength=frames).astype(np.int64)
    dram_words = {
        "mean": round(float(per_frame.mean()), 3) if frames else 0.0,
        "min": int(per_frame.min()) if frames else 0,
        "max": int(per_frame.max()) if frames else 0,
    }

    seq = []
    sel = np.flatnonzero(frame == 300)[:40]
    for i in sel:
        seq.append({
            "frame": int(frame[i]),
            "rw": "read" if rw[i] == 0 else "write",
            "address": hexaddr(addr[i]),
            "value": int(value[i]),
            "size": int(size[i]),
            "pc": f"{int(pc[i]):06x}",
        })

    out = {
        "total_accesses": total,
        "by_address": by_address,
        "dram_words_written_per_frame": dram_words,
        "first_frame_sequence": seq,
        "frames": frames,
    }
    print(json.dumps(out, indent=1, sort_keys=True))


if __name__ == "__main__":
    main()
