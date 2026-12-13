#!/usr/bin/env python3
"""Compare per-op SVP trace files (format: engine/svp/svp_trace.h).

Usage:
  svp_trace_diff.py A B       compare two traces
  svp_trace_diff.py --check A verify A's header and consecutive op stamps
  svp_trace_diff.py --selftest
"""
import os
import struct
import sys
import tempfile

MAGIC = b"SVPT"
VERSION = 1
HEADER_SIZE = 12
RECORD_SIZE = 110

# Field layout of svp_trace_rec_t, after the leading uint32_t op.
FIELD_SPECS = [
    ("pc", "H", 4),
    ("x", "H", 6),
    ("y", "H", 8),
    ("a", "I", 10),
    ("st", "H", 14),
    ("stack_ptr", "H", 16),
    ("stack[0]", "H", 18),
    ("stack[1]", "H", 20),
    ("stack[2]", "H", 22),
    ("stack[3]", "H", 24),
    ("stack[4]", "H", 26),
    ("stack[5]", "H", 28),
    ("p", "I", 30),
    ("r[0]", "B", 34),
    ("r[1]", "B", 35),
    ("r[2]", "B", 36),
    ("r[3]", "B", 37),
    ("r[4]", "B", 38),
    ("r[5]", "B", 39),
    ("r[6]", "B", 40),
    ("r[7]", "B", 41),
    ("pmac_read[0]", "I", 42),
    ("pmac_read[1]", "I", 46),
    ("pmac_read[2]", "I", 50),
    ("pmac_read[3]", "I", 54),
    ("pmac_read[4]", "I", 58),
    ("pmac_write[0]", "I", 62),
    ("pmac_write[1]", "I", 66),
    ("pmac_write[2]", "I", 70),
    ("pmac_write[3]", "I", 74),
    ("pmac_write[4]", "I", 78),
    ("pm_raw[0]", "H", 82),
    ("pm_raw[1]", "H", 84),
    ("pm_raw[2]", "H", 86),
    ("pm_raw[3]", "H", 88),
    ("pm_raw[4]", "H", 90),
    ("pmc", "I", 92),
    ("pmc_phase", "H", 96),
    ("xst", "H", 98),
    ("al", "H", 100),
    ("crc_ram", "I", 102),
    ("crc_iram", "I", 106),
]


class TraceError(Exception):
    pass


def read_trace(path):
    """Return (bytes, record count) after checking the header."""
    try:
        with open(path, "rb") as f:
            data = f.read()
    except OSError as e:
        raise TraceError(f"{path}: {e}")
    if len(data) < HEADER_SIZE:
        raise TraceError(f"{path}: too short for a trace header")
    magic, version, rec_size = struct.unpack_from("<4sII", data, 0)
    if magic != MAGIC:
        raise TraceError(f"{path}: bad magic {magic!r}, want {MAGIC!r}")
    if version != VERSION:
        raise TraceError(f"{path}: version {version}, want {VERSION}")
    if rec_size != RECORD_SIZE:
        raise TraceError(f"{path}: record size {rec_size}, want {RECORD_SIZE}")
    body = len(data) - HEADER_SIZE
    if body % rec_size:
        raise TraceError(f"{path}: body {body} not a multiple of {rec_size}")
    return data, body // rec_size


def record_op(data, index):
    return struct.unpack_from("<I", data, HEADER_SIZE + index * RECORD_SIZE)[0]


def check_ops(data, count, path):
    prev = None
    for i in range(count):
        op = record_op(data, i)
        if prev is not None and op != prev + 1:
            raise TraceError(
                f"{path}: record {i} has op {op}, does not follow {prev}")
        prev = op


def check_file(path):
    data, count = read_trace(path)
    check_ops(data, count, path)
    return count


def record_fields(data, index):
    base = HEADER_SIZE + index * RECORD_SIZE
    return {name: struct.unpack_from("<" + fmt, data, base + offset)[0]
            for name, fmt, offset in FIELD_SPECS}


def diff_traces(path_a, path_b):
    """Return (exit code, message) for two trace files."""
    a, na = read_trace(path_a)
    b, nb = read_trace(path_b)
    check_ops(a, na, path_a)
    check_ops(b, nb, path_b)

    for i in range(min(na, nb)):
        opa = record_op(a, i)
        opb = record_op(b, i)
        if opa != opb:
            return 1, f"first difference at record {i}: op {opa} != {opb}"
        fa = record_fields(a, i)
        fb = record_fields(b, i)
        diffs = [(name, fa[name], fb[name], fmt)
                 for name, fmt, _ in FIELD_SPECS if fa[name] != fb[name]]
        if diffs:
            lines = [f"first difference at record {i}, op {opa}"]
            for name, va, vb, fmt in diffs:
                width = struct.calcsize(fmt) * 2
                lines.append(f"  {name}: 0x{va:0{width}x} != 0x{vb:0{width}x}")
            return 1, "\n".join(lines)
    if na != nb:
        return 1, (f"trace lengths differ: {na} != {nb} records "
                   f"(first {min(na, nb)} identical)")
    return 0, f"identical ({na} records)"


def make_trace(path, ops, pc=0x0100, x=1):
    data = bytearray(HEADER_SIZE + len(ops) * RECORD_SIZE)
    struct.pack_into("<4sII", data, 0, MAGIC, VERSION, RECORD_SIZE)
    for i, op in enumerate(ops):
        base = HEADER_SIZE + i * RECORD_SIZE
        struct.pack_into("<IHH", data, base, op, pc + i, x)
    with open(path, "wb") as f:
        f.write(data)


def selftest():
    with tempfile.TemporaryDirectory(prefix="svp_trace_selftest_") as tmp:
        a = os.path.join(tmp, "a.bin")
        b = os.path.join(tmp, "b.bin")
        c = os.path.join(tmp, "c.bin")

        make_trace(a, [10, 11, 12])
        make_trace(b, [10, 11, 12])
        rc, msg = diff_traces(a, b)
        if rc != 0 or msg != "identical (3 records)":
            raise TraceError(f"selftest identical failed: {rc} {msg}")
        if check_file(a) != 3:
            raise TraceError("selftest --check failed")

        make_trace(c, [10, 11, 12])
        data = bytearray(open(c, "rb").read())
        struct.pack_into("<H", data, HEADER_SIZE + RECORD_SIZE + 6, 2)
        with open(c, "wb") as f:
            f.write(data)
        rc, msg = diff_traces(a, c)
        if rc != 1 or "op 11" not in msg or "x:" not in msg or "0x0002" not in msg:
            raise TraceError(f"selftest difference failed: {rc} {msg}")

        make_trace(b, [10, 12, 13])
        try:
            check_file(b)
        except TraceError:
            pass
        else:
            raise TraceError("selftest bad-op check did not fail")

        bad = bytearray(open(a, "rb").read())
        bad[4:8] = struct.pack("<I", 2)
        with open(c, "wb") as f:
            f.write(bad)
        try:
            read_trace(c)
        except TraceError:
            pass
        else:
            raise TraceError("selftest bad-version check did not fail")


def main(argv):
    if len(argv) == 1 and argv[0] == "--selftest":
        try:
            selftest()
        except (TraceError, OSError) as e:
            print(f"selftest failed: {e}", file=sys.stderr)
            return 1
        print("selftest ok")
        return 0
    if len(argv) == 2 and argv[0] == "--check":
        try:
            n = check_file(argv[1])
        except TraceError as e:
            print(f"check failed: {e}", file=sys.stderr)
            return 2
        print(f"checked {n} records; ops consecutive")
        return 0
    if len(argv) == 2:
        try:
            rc, msg = diff_traces(argv[0], argv[1])
        except TraceError as e:
            print(f"diff failed: {e}", file=sys.stderr)
            return 2
        print(msg)
        return rc
    print(__doc__.strip(), file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
