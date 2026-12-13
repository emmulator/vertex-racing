#!/usr/bin/env python3
"""Write the cold-code file next to a vracer .um2 and put its hash in the image.

The image is linked with cold.ld, where `.coldcode` is NOLOAD: the section
has no bytes in the ELF and is not in the .um2 payload.  This script relinks
the same objects once with cold_extract.ld (PROGBITS), extracts `.coldcode`
as build_uvm2/CODE150.DAT or build300/CODE300.DAT, hashes the file with
FNV-1a-32, and writes that hash into the `vr_code_hash` word of the image
(the .bin and the .um2).  The game compares the card file against that word
before it calls anything in it.

Nothing here is ROM-derived: the handlers are Musashi's and the SDK objects
are the SDK's.
"""
import argparse
import os
import re
import shlex
import shutil
import struct
import subprocess
import sys

SRAM_BASE = 0x20000000
CODE_ADDR = 0x11610000
CODE_MAX = 0x040000          # 0x610000 .. 0x650000 (VR_COLD_MAX), below the recorded demo
UM2_HEADER = 20
FNV_OFFSET = 2166136261


def fnv1a32(data: bytes) -> int:
    h = FNV_OFFSET
    for b in data:
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return h


def find_tool(name: str) -> str:
    root = os.environ.get("ARM_TOOLCHAIN")
    if root:
        p = os.path.join(root, "bin", "arm-none-eabi-" + name)
        if os.path.exists(p):
            return p
    p = shutil.which("arm-none-eabi-" + name)
    if p:
        return p
    p = os.path.expanduser(
        "~/.local/opt/arm-gnu-toolchain-15.2.rel1-x86_64-arm-none-eabi/"
        "bin/arm-none-eabi-" + name)
    if os.path.exists(p):
        return p
    sys.exit("code_section: no arm-none-eabi-%s" % name)


def run(argv, cwd):
    r = subprocess.run(argv, cwd=cwd, capture_output=True, text=True)
    if r.returncode:
        sys.exit("code_section: %s failed:\n%s%s"
                 % (" ".join(argv[:3]), r.stdout[-800:], r.stderr[-800:]))
    return r.stdout


def nm_addr(elf: str, sym: str) -> int:
    out = run([find_tool("nm"), "-S", "--defined-only", elf],
              os.path.dirname(elf) or ".")
    for line in out.splitlines():
        p = line.split()
        if len(p) >= 4 and p[3] == sym:
            return int(p[0], 16)
    sys.exit("code_section: %s not in %s" % (sym, elf))


def section(elf: str, want: str):
    out = run([find_tool("readelf"), "-S", "-W", elf],
              os.path.dirname(elf) or ".")
    pat = re.compile(
        r"^\s*\[\s*\d+\]\s+(\S+)\s+(\S+)\s+([0-9a-fA-F]+)\s+"
        r"([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+")
    for line in out.splitlines():
        m = pat.match(line)
        if m and m.group(1) == want:
            return int(m.group(3), 16), int(m.group(4), 16), int(m.group(5), 16)
    sys.exit("code_section: section %s not in %s" % (want, elf))


def patch(path: str, off: int, value: int):
    n = os.path.getsize(path)
    if off < 0 or off + 4 > n:
        sys.exit("code_section: %s offset 0x%x outside %d bytes"
                 % (path, off, n))
    with open(path, "r+b") as f:
        f.seek(off)
        f.write(struct.pack("<I", value))


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--build-dir", required=True)
    ap.add_argument("--name", required=True)
    ap.add_argument("--mhz", required=True, type=int)
    ap.add_argument("--source-dir",
                    default=os.path.join(
                        os.path.dirname(os.path.abspath(__file__)), "src"))
    args = ap.parse_args()

    build = os.path.abspath(args.build_dir)
    pico = os.path.join(build, "pico")
    elf = os.path.join(pico, args.name + ".elf")
    link_txt = os.path.join(pico, "CMakeFiles", args.name + ".dir", "link.txt")
    bin_ = os.path.join(pico, args.name + ".bin")
    um2_pico = os.path.join(pico, args.name + ".um2")
    um2 = os.path.join(build, args.name + ".um2")
    out = os.path.join(build, "CODE%d.DAT" % args.mhz)
    cold_extract = os.path.join(args.source_dir, "cold_extract.ld")

    if not os.path.exists(link_txt):
        sys.exit("code_section: %s is missing" % link_txt)
    argv = shlex.split(open(link_txt).read())
    found = False
    for i, t in enumerate(argv):
        if t.startswith("-Wl,--script=") and t.endswith("/cold.ld"):
            argv[i] = "-Wl,--script=" + cold_extract
            found = True
        elif t.startswith("-Wl,-Map=") and t.endswith(args.name + ".elf.map"):
            argv[i] = t[:-len(args.name + ".elf.map")] + \
                args.name + "_cold.elf.map"
        elif t == "-o" and i + 1 < len(argv):
            argv[i + 1] = args.name + "_cold.elf"
    if not found:
        sys.exit("code_section: %s has no cold.ld script" % link_txt)
    run(argv, pico)

    cold_elf = os.path.join(pico, args.name + "_cold.elf")
    run([find_tool("objcopy"), "-O", "binary", "--only-section=.coldcode",
         cold_elf, out], pico)
    addr, _off, size = section(cold_elf, ".coldcode")
    if addr != CODE_ADDR:
        sys.exit("code_section: .coldcode at 0x%x, want 0x%x"
                 % (addr, CODE_ADDR))
    if size == 0 or size > CODE_MAX:
        sys.exit("code_section: .coldcode is %d bytes (limit %d)"
                 % (size, CODE_MAX))
    data = open(out, "rb").read()
    if len(data) != size:
        sys.exit("code_section: %s is %d bytes, section %d"
                 % (out, len(data), size))
    h = fnv1a32(data)

    # The hash word is in .rodata; patch the flat image, the .um2 payload and
    # the ELF itself so all three agree.
    h_addr = nm_addr(elf, "vr_code_hash")
    off = h_addr - SRAM_BASE
    patch(bin_, off, h)
    patch(um2_pico, UM2_HEADER + off, h)
    if os.path.exists(um2):
        patch(um2, UM2_HEADER + off, h)
    ro_addr, ro_off, _ro_size = section(elf, ".rodata")
    patch(elf, ro_off + (h_addr - ro_addr), h)

    got, = struct.unpack("<I", open(bin_, "rb").read()[off:off + 4])
    if got != h:
        sys.exit("code_section: hash write to %s did not read back" % bin_)
    print("code_section: %s %d bytes hash 0x%08x"
          % (os.path.relpath(out), len(data), h))
    return 0


if __name__ == "__main__":
    sys.exit(main())
