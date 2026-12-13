#!/usr/bin/env python3
"""Capture the 68000 work RAM after every boot frame of the shared schedule.

Replays `start_race()` from tools/svp/race.py one frame at a time (the schedule
is 700 + 10 x (55 + 5) + 400 + 120 = 1820 frames), reads the 64 KB 68000 work
RAM through the libretro API after each frame, converts it to the 68000's own
byte order, and writes local/engine/boot_ram.bin (frames x 65536 uint8, no
header). Prints {"frames": N, "bytes": B} on stdout.

Genesis Plus GX stores work_ram byte-swapped inside each 16-bit word on a
little-endian host (`READ_BYTE(BASE,ADDR) = BASE[ADDR^1]` in core/macros.h),
so the saved bytes are the adjacent-byte swap of the raw pointer, exactly as
tools/hud/ram_capture.py saves local/hud/ram600.npy.
"""
import ctypes as C
import json
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
os.environ.setdefault("CORE", os.path.join(ROOT, "local/svp/core/genesis_plus_gx_libretro.so"))
os.environ.setdefault("ROM", os.path.expanduser("~/ROMs/genesis/Virtua Racing (USA).md"))
sys.path.insert(0, os.path.join(ROOT, "tools/svp"))

import numpy as np                                # noqa: E402
import race                                       # noqa: E402
from lr import lib                                 # noqa: E402

OUT = os.path.join(ROOT, "local/engine/boot_ram.bin")
RETRO_MEMORY_SYSTEM_RAM = 2
FRAME = 0x10000

lib.retro_get_memory_data.restype = C.c_void_p
lib.retro_get_memory_data.argtypes = [C.c_uint]
lib.retro_get_memory_size.restype = C.c_size_t
lib.retro_get_memory_size.argtypes = [C.c_uint]


def read_work_ram():
    """Return the 64 KB 68000 work RAM in 68000 byte order (big-endian bytes)."""
    ptr = lib.retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM)
    size = lib.retro_get_memory_size(RETRO_MEMORY_SYSTEM_RAM)
    if not ptr or size != FRAME:
        raise RuntimeError(f"work RAM unavailable: ptr={ptr!r} size={size}")
    raw = np.ctypeslib.as_array((C.c_ubyte * size).from_address(ptr))
    # raw[i] is the byte at 68000 address i^1; swap each 16-bit word back.
    return raw.reshape(-1, 2)[:, ::-1].reshape(-1)


def main():
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    orig_run = race.run
    frames = 0

    with open(OUT, "wb") as out:
        def capture_run(n, held=()):
            """Run a schedule step one frame at a time, saving RAM after each."""
            nonlocal frames
            for _ in range(n):
                orig_run(1, held=held)
                out.write(read_work_ram().tobytes())
                frames += 1
                if frames % 200 == 0:
                    print(f"frame {frames} captured", file=sys.stderr, flush=True)

        race.run = capture_run
        race.start_race()

    want = 700 + 10 * (55 + 5) + 400 + 120
    if frames != want:
        raise SystemExit(f"schedule ran {frames} frames, expected {want}")
    print(json.dumps({"frames": frames, "bytes": frames * FRAME}))


if __name__ == "__main__":
    main()
