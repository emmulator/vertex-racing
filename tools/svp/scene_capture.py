#!/usr/bin/env python3
"""Capture every race scene's SVP work from the instrumented core.

A scene starts at the resident dispatcher's command-word read: word PC
0x042a (byte offset 0x0854), a PM4 read of DRAM word 0x7f04 with value 2.
It ends at the next execution of that same read (any value).  The capture
records the architectural state at both boundaries, the 64K-word DRAM at the
start, every 68000 DRAM write and SVP port access during the scene (stamped
with the SVP op count since the start), and every SVP DRAM write.

Output: local/engine/svpscenes/scene_NNN.bin (ROM-derived, git-ignored).
With --summary, read those files and print the JSON on stdout.

The scene file format is documented in engine/svp/svp_scene.h.
"""
import os, sys, json, struct, subprocess
from collections import Counter
import ctypes as C
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
os.environ.setdefault("CORE", os.path.join(ROOT, "local/svp/core/genesis_plus_gx_libretro.so"))
os.environ.setdefault("ROM", os.path.expanduser("~/ROMs/genesis/Virtua Racing (USA).md"))
sys.path.insert(0, HERE)

OUT = os.path.join(ROOT, "local/engine/svpscenes")
N = 600
EXTRA = 8

MAGIC = b"SVPS"
VERSION = 1
HEADER_SIZE = 64
ARCH_SIZE = 3176
DRAM_WORDS = 0x10000
DRAM_WINDOW = (0x300000, 0x31FFFF)
PORT_WINDOW = (0xA15000, 0xA1500F)

EV_DRAM_WRITE, EV_PORT_WRITE, EV_PORT_READ = 0, 1, 2
EVENT_NAMES = {EV_DRAM_WRITE: "dram_write", EV_PORT_WRITE: "port_write", EV_PORT_READ: "port_read"}


class _Arch(C.Structure):
    _fields_ = [
        ("x", C.c_uint16), ("y", C.c_uint16), ("a", C.c_uint32),
        ("st", C.c_uint16), ("stack_ptr", C.c_uint16),
        ("stack", C.c_uint16 * 6), ("pc", C.c_uint16), ("p", C.c_uint32),
        ("r", C.c_uint8 * 8), ("ram0", C.c_uint16 * 256),
        ("ram1", C.c_uint16 * 256), ("iram", C.c_uint16 * 1024),
        ("pmac_read", C.c_uint32 * 5), ("pmac_write", C.c_uint32 * 5),
        ("pm_raw", C.c_uint16 * 5), ("gr13", C.c_uint16),
        ("pmc", C.c_uint32), ("pmc_phase", C.c_uint16), ("xst", C.c_uint16),
        ("al", C.c_uint16), ("wait_state", C.c_uint16),
    ]


class _Record(C.Structure):
    _fields_ = [
        ("type", C.c_uint32), ("frame", C.c_uint32), ("cmd", C.c_uint32),
        ("op", C.c_uint64), ("pc", C.c_uint32), ("arch", _Arch),
        ("dram", C.c_uint16 * DRAM_WORDS),
    ]


M68K_ENTRY = np.dtype([("frame", "<u4"), ("addr", "<u4"), ("value", "<u4"),
                       ("pc", "<u4"), ("rw", "<u2"), ("size", "<u2")])
DRAMW_ENTRY = np.dtype([("op", "<u8"), ("addr", "<u4"), ("value", "<u2"),
                        ("pad", "<u2")])
assert M68K_ENTRY.itemsize == 20
assert DRAMW_ENTRY.itemsize == 16


def symtab():
    syms = {}
    for line in subprocess.run(["nm", os.environ["CORE"]], capture_output=True,
                               text=True).stdout.splitlines():
        p = line.split()
        if len(p) == 3:
            syms[p[2]] = int(p[0], 16)
    base = C.cast(lib.retro_init, C.c_void_p).value - syms["retro_init"]
    return syms, base


def ring_bytes(addr, item_size, count, last, head, size):
    """Bytes of entries added since `last`, oldest first."""
    n = int(count - last)
    if n <= 0:
        return b""
    if n > size:
        n = size
    start = (head - n) % size
    parts = []
    while n > 0:
        take = min(n, size - start)
        parts.append(C.string_at(addr + start * item_size, take * item_size))
        n -= take
        start = 0
    return b"".join(parts)


def capture():
    os.makedirs(OUT, exist_ok=True)
    for f in os.listdir(OUT):
        if f.startswith("scene_") and f.endswith(".bin"):
            os.remove(os.path.join(OUT, f))

    syms, base = symtab()

    def at(name):
        return base + syms[name]

    ops_addr = at("svp_ops")
    frame_addr = at("svp_m68k_frame")
    m68k_head_addr = at("svp_m68k_head")
    m68k_count_addr = at("svp_m68k_count")
    m68k_ring_addr = at("svp_m68k_ring")
    m68k_op_addr = at("svp_m68k_op_ring")
    m68k_size = C.c_uint32.from_address(at("svp_m68k_ring_size")).value
    dw_head_addr = at("svp_dramw_head")
    dw_count_addr = at("svp_dramw_count")
    dw_ring_addr = at("svp_dramw_ring")
    dw_size = C.c_uint32.from_address(at("svp_dramw_ring_size")).value
    rec_addr = at("svp_scene_records")
    rec_count_addr = at("svp_scene_record_count")
    rec_enabled_addr = at("svp_scene_enabled")
    records = C.cast(rec_addr, C.POINTER(_Record))
    rec_count = C.c_uint32.from_address(rec_count_addr)
    rec_enabled = C.c_uint32.from_address(rec_enabled_addr)
    frame = C.c_uint32.from_address(frame_addr)
    ops = C.c_ulonglong.from_address(ops_addr)
    m68k_head = C.c_uint32.from_address(m68k_head_addr)
    m68k_count = C.c_ulonglong.from_address(m68k_count_addr)
    dw_head = C.c_uint32.from_address(dw_head_addr)
    dw_count = C.c_ulonglong.from_address(dw_count_addr)

    start_race()

    rec_enabled.value = 1
    rec_count.value = 0
    m68k_head.value = 0
    m68k_count.value = 0
    dw_head.value = 0
    dw_count.value = 0
    rec_last = 0
    m68k_last = 0
    dw_last = 0

    scenes = []
    active = None
    events = []   # (op, kind, addr, value)
    writes = []   # (op, word_addr, value)
    errors = []

    def snapshot(rec):
        return {
            "type": int(rec.type), "frame": int(rec.frame), "cmd": int(rec.cmd),
            "op": int(rec.op), "pc": int(rec.pc),
            "arch": C.string_at(C.addressof(rec.arch), C.sizeof(_Arch)),
            "dram": C.string_at(C.addressof(rec.dram), 2 * DRAM_WORDS),
        }

    def handle_record(rec):
        nonlocal active
        snap = snapshot(rec)
        if snap["type"] == 1:
            if active is None:
                errors.append("end record without start at frame %d" % snap["frame"])
                return
            active["end"] = snap
            scenes.append(active)
            active = None
        elif snap["type"] == 0:
            if active is not None:
                errors.append("start record while active at frame %d" % snap["frame"])
                return
            if snap["frame"] <= N - 1:
                active = {"start": snap}
            # A start outside race frames 0..599 is not part of the recording.

    def drain_frame():
        nonlocal rec_last, m68k_last, dw_last
        n = int(rec_count.value)
        while rec_last < n:
            handle_record(records[rec_last & 3])
            rec_last += 1
        raw = ring_bytes(m68k_ring_addr, M68K_ENTRY.itemsize,
                         int(m68k_count.value), m68k_last,
                         int(m68k_head.value), m68k_size)
        if raw:
            chunk = np.frombuffer(raw, dtype=M68K_ENTRY).copy()
            op_raw = ring_bytes(m68k_op_addr, 8, int(m68k_count.value),
                                m68k_last, int(m68k_head.value), m68k_size)
            op_arr = np.frombuffer(op_raw, dtype="<u8")
            for i in range(len(chunk)):
                e = chunk[i]
                op, addr, value = int(op_arr[i]), int(e["addr"]), int(e["value"])
                if e["rw"] == 1 and DRAM_WINDOW[0] <= addr <= DRAM_WINDOW[1]:
                    events.append((op, EV_DRAM_WRITE, (addr - DRAM_WINDOW[0]) >> 1, value))
                elif PORT_WINDOW[0] <= addr <= PORT_WINDOW[1]:
                    kind = EV_PORT_WRITE if e["rw"] == 1 else EV_PORT_READ
                    events.append((op, kind, addr, value))
            m68k_last = int(m68k_count.value)
        raw = ring_bytes(dw_ring_addr, DRAMW_ENTRY.itemsize,
                         int(dw_count.value), dw_last,
                         int(dw_head.value), dw_size)
        if raw:
            chunk = np.frombuffer(raw, dtype=DRAMW_ENTRY).copy()
            for e in chunk:
                writes.append((int(e["op"]), int(e["addr"]), int(e["value"])))
            dw_last = int(dw_count.value)

    for k in range(N):
        frame.value = k
        race_frame(k)
        drain_frame()

    extra = 0
    while active is not None and extra < EXTRA:
        frame.value = N + extra
        race_frame(N + extra)
        drain_frame()
        extra += 1
    rec_enabled.value = 0

    if errors:
        raise SystemExit("capture: " + "; ".join(errors))
    if active is not None:
        raise SystemExit("capture: last scene did not finish")

    ev_op = np.array([e[0] for e in events], dtype=np.int64)
    ev_kind = np.array([e[1] for e in events], dtype=np.uint8)
    ev_addr = np.array([e[2] for e in events], dtype=np.uint32)
    ev_val = np.array([e[3] for e in events], dtype=np.uint16)
    wr_op = np.array([w[0] for w in writes], dtype=np.int64)
    wr_addr = np.array([w[1] for w in writes], dtype=np.uint32)
    wr_val = np.array([w[2] for w in writes], dtype=np.uint16)

    for idx, sc in enumerate(scenes):
        s, e = sc["start"], sc["end"]
        so, eo = s["op"], e["op"]
        if eo < so:
            raise SystemExit("capture: scene %d end before start" % idx)
        em = (ev_op >= so) & (ev_op < eo)
        wm = (wr_op >= so) & (wr_op < eo)
        ev = np.empty(int(em.sum()), dtype=np.dtype([("op", "<u4"), ("kind", "u1"),
                                                     ("addr", "<u4"), ("value", "<u2")]))
        ev["op"] = ev_op[em] - so
        ev["kind"] = ev_kind[em]
        ev["addr"] = ev_addr[em]
        ev["value"] = ev_val[em]
        wr = np.empty(int(wm.sum()), dtype=np.dtype([("op", "<u4"), ("addr", "<u4"),
                                                     ("value", "<u2")]))
        wr["op"] = wr_op[wm] - so
        wr["addr"] = wr_addr[wm]
        wr["value"] = wr_val[wm]

        header = bytearray(HEADER_SIZE)
        struct.pack_into("<4sHHHH5I8I", header, 0, MAGIC, VERSION, HEADER_SIZE,
                         s["frame"], 0, eo - so, len(ev), len(wr), ARCH_SIZE,
                         DRAM_WORDS, *([0] * 8))
        path = os.path.join(OUT, "scene_%03d.bin" % idx)
        with open(path, "wb") as f:
            f.write(header)
            f.write(s["arch"])
            f.write(e["arch"])
            f.write(s["dram"])
            for row in ev:
                f.write(struct.pack("<IBIH", int(row["op"]), int(row["kind"]),
                                    int(row["addr"]), int(row["value"])))
            for row in wr:
                f.write(struct.pack("<IIH", int(row["op"]), int(row["addr"]),
                                    int(row["value"])))
    print(json.dumps({"scenes": len(scenes), "events": len(events),
                      "dram_writes": len(writes), "extra_frames": extra}))


def summary():
    files = sorted(f for f in os.listdir(OUT)
                   if f.startswith("scene_") and f.endswith(".bin"))
    scenes = []
    kinds = Counter()
    file_bytes = 0
    for name in files:
        path = os.path.join(OUT, name)
        file_bytes += os.path.getsize(path)
        with open(path, "rb") as f:
            hdr = f.read(HEADER_SIZE)
            magic, version, hsize, start_frame, _res, end_ops, evn, wrn, asz, dwords = \
                struct.unpack_from("<4sHHHHIIIII", hdr, 0)
            if magic != MAGIC or version != VERSION or hsize != HEADER_SIZE:
                raise SystemExit("bad header in %s" % name)
            if asz != ARCH_SIZE or dwords != DRAM_WORDS:
                raise SystemExit("bad sizes in %s" % name)
            f.seek(HEADER_SIZE + 2 * asz + 2 * dwords)
            for _ in range(evn):
                kind = f.read(11)[4]
                kinds[EVENT_NAMES.get(kind, "kind_%d" % kind)] += 1
            scenes.append({"start_frame": start_frame, "ops": end_ops,
                           "events": evn, "dram_writes": wrn})
    ops = [s["ops"] for s in scenes]
    evs = [s["events"] for s in scenes]
    dws = [s["dram_writes"] for s in scenes]
    out = {
        "scenes": len(scenes),
        "first_frame": min(s["start_frame"] for s in scenes),
        "last_frame": max(s["start_frame"] for s in scenes),
        "ops": {"mean": round(float(np.mean(ops)), 4),
                "max": int(max(ops))},
        "events": {"mean": round(float(np.mean(evs)), 4), "max": int(max(evs))},
        "dram_writes": {"mean": round(float(np.mean(dws)), 4),
                        "max": int(max(dws)), "total": int(sum(dws))},
        "event_kinds": dict(sorted(kinds.items())),
        "file_bytes_total": int(file_bytes),
    }
    print(json.dumps(out, indent=1, sort_keys=True))


if __name__ == "__main__":
    if "--summary" in sys.argv[1:]:
        summary()
    else:
        # Load the emulator only for capture; --summary reads the files and
        # must keep stdout/stderr clean.
        from lr import *  # noqa: F401,F403
        from race import start_race, race_frame
        capture()
