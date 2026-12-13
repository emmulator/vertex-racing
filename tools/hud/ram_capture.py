#!/usr/bin/env python3
"""Capture the 68000 work RAM after every race frame of the shared schedule.

Runs `start_race()` and `race_frame(0..599)` from tools/svp/race.py, reads the
64 KB 68000 work RAM through the libretro API after each frame, converts it to
the 68000's own byte order, and saves local/hud/ram600.npy (600x65536 uint8).
Also checks that frame 599's picture equals local/svp/frames600.npy[599].

Genesis Plus GX stores work_ram byte-swapped inside each 16-bit word on a
little-endian host (`READ_BYTE(BASE,ADDR) = BASE[ADDR^1]` in core/macros.h),
so the saved array is the adjacent-byte swap of the raw pointer.
"""
import ctypes as C
import os
import sys
import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
os.environ.setdefault("CORE", os.path.join(ROOT, "local/svp/core/genesis_plus_gx_libretro.so"))
os.environ.setdefault("ROM", os.path.expanduser("~/ROMs/genesis/Virtua Racing (USA).md"))
sys.path.insert(0, os.path.join(ROOT, "tools/svp"))

from race import start_race, race_frame          # noqa: E402
from lr import lib, state                        # noqa: E402

OUT = os.path.join(ROOT, "local/hud/ram600.npy")
FRAMES = os.path.join(ROOT, "local/svp/frames600.npy")
RETRO_MEMORY_SYSTEM_RAM = 2


def read_work_ram():
    """Return the 64 KB 68000 work RAM in 68000 byte order (big-endian bytes)."""
    lib.retro_get_memory_data.restype = C.c_void_p
    lib.retro_get_memory_data.argtypes = [C.c_uint]
    lib.retro_get_memory_size.restype = C.c_size_t
    lib.retro_get_memory_size.argtypes = [C.c_uint]
    ptr = lib.retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM)
    size = lib.retro_get_memory_size(RETRO_MEMORY_SYSTEM_RAM)
    if not ptr or size != 0x10000:
        raise RuntimeError(f"work RAM unavailable: ptr={ptr!r} size={size}")
    raw = np.ctypeslib.as_array((C.c_ubyte * size).from_address(ptr)).copy()
    # raw[i] is the byte at 68000 address i^1; swap each 16-bit word back.
    return raw.reshape(-1, 2)[:, ::-1].reshape(-1)


def main():
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    start_race()
    ram = np.empty((600, 0x10000), np.uint8)
    last = None
    for k in range(600):
        race_frame(k)
        ram[k] = read_work_ram()
        last = state["frame"].copy()
        if k % 100 == 0:
            print(f"frame {k} captured", flush=True)
    np.save(OUT, ram)

    frames = np.load(FRAMES)
    ok = np.array_equal(last, frames[599])
    print(f"saved {OUT} {ram.shape}")
    print("frame 599 picture", "matches" if ok else "DIFFERS from", FRAMES)
    if not ok:
        raise SystemExit(1)


if __name__ == "__main__":
    main()
