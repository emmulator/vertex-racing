#!/usr/bin/env python3
"""Join vr_host's 68000 handler histogram with the 150 MHz vracer.elf.

The histogram is written by `vr_host --m68k-hist FILE` (a -DMD_PROFILE
build).  The ELF and its linker map are the 150 MHz `make -C uvmc2/vracer
all` outputs by default.  Nothing here runs the ROM or is committed: only
this script and the numbers it prints are.
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
from collections import Counter

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__))))
DEFAULT_ELF = os.path.join(ROOT, "uvmc2/vracer/build_uvm2/pico/vracer.elf")
DEFAULT_MAP = DEFAULT_ELF + ".map"

M68010_PREFIXES = (
    "m68k_op_bkpt",
    "m68k_op_movec_",
    "m68k_op_moves_",
    "m68k_op_rtd_",
    "m68k_op_move_16_frc_",
)

# Objects whose code runs once (boot menus, the wizard, state save/load).
RUN_ONCE_OBJECTS = (
    "md_state.c.obj",
    "uvm2_wizard.c.obj",
    "uvm2_options.c.obj",
    "uvm2_hud.c.obj",
    "uvm2_text.c.obj",
)


def find_nm():
    env = os.environ.get("ARM_NM")
    if env:
        return env
    candidates = (
        os.path.expanduser(
            "~/.local/opt/arm-gnu-toolchain-15.2.rel1-x86_64-arm-none-eabi/"
            "bin/arm-none-eabi-nm"),
        shutil.which("arm-none-eabi-nm"),
        shutil.which("nm"),
    )
    for path in candidates:
        if path and os.path.exists(path):
            return path
    sys.exit("mem_plan: no arm-none-eabi-nm (or nm) found")


def nm_symbols(elf):
    out = subprocess.run(
        [find_nm(), "-S", "--defined-only", elf],
        check=True, capture_output=True, text=True).stdout
    sizes = {}
    for line in out.splitlines():
        parts = line.split()
        if len(parts) != 4:
            continue
        _addr, size, _type, name = parts
        try:
            n = int(size, 16)
        except ValueError:
            continue
        if n > sizes.get(name, 0):
            sizes[name] = n
    return sizes


def handler_stats(hist, sizes):
    counts = {k: int(v) for k, v in hist.get("handlers", {}).items()}
    total = int(hist.get("m68k_instructions", 0))
    all_handlers = {k: v for k, v in sizes.items() if k.startswith("m68k_op_")}
    ran = [(k, v) for k, v in counts.items() if v > 0]
    ran.sort(key=lambda kv: (-kv[1], kv[0]))

    def covered(fraction):
        need = total * fraction
        got = 0
        bytes_ = 0
        n = 0
        for name, count in ran:
            got += count
            bytes_ += all_handlers.get(name, 0)
            n += 1
            if got >= need:
                break
        return {"count": n, "bytes": bytes_, "instructions": got}

    m68010 = [k for k in all_handlers if k.startswith(M68010_PREFIXES)]
    m68010_ran = sum(counts.get(k, 0) for k in m68010)
    never = [k for k in all_handlers if counts.get(k, 0) == 0]
    return {
        "m68k_instructions": total,
        "handlers": {
            "all": {"count": len(all_handlers),
                    "bytes": sum(all_handlers.values())},
            "ran": {"count": len(ran),
                    "bytes": sum(all_handlers.get(k, 0) for k, _ in ran),
                    "instructions": total},
            "ran_99": covered(0.99),
            "ran_99_9": covered(0.999),
            "never_ran": {"count": len(never),
                          "bytes": sum(all_handlers[k] for k in never)},
            "m68010_only": {"count": len(m68010),
                            "bytes": sum(all_handlers[k] for k in m68010),
                            "instructions": m68010_ran},
        },
    }


OUTSEC_RE = re.compile(
    r"^\.(text|rodata|data|bss|heap|stack1_dummy|stack_dummy)"
    r"\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)")
INPUT_RE = re.compile(
    r"^\s+\.([A-Za-z0-9_.$-]+)\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)"
    r"\s+(\S+.*)$")
INPUT_NAME_RE = re.compile(r"^\s+\.([A-Za-z0-9_.$-]+)\s*$")
ADDR_RE = re.compile(
    r"^\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)\s+(\S+.*)$")


def component(path):
    if "m68kops.c.obj" in path:
        return "m68kops"
    if "m68kcpu.c.obj" in path or "softfloat" in path:
        return "musashi_cpu"
    if "/engine/genesis/md.c.obj" in path or "md_state.c.obj" in path:
        return "machine"
    if "/engine/svp/" in path:
        return "svp"
    if "/engine/vector/" in path:
        return "converter"
    if "/vpy-c/vpy.c.obj" in path:
        return "vpy"
    if "/uvmc2/vracer/src/main.c.obj" in path:
        return "game"
    if "uvm2-sdk" in path and "fatfs" not in path:
        return "sdk"
    if "fatfs" in path:
        return "fatfs"
    if "cargo-target" in path:
        return "rust"
    if "pico-sdk" in path:
        return "pico"
    if "libg.a" in path or "/libc" in path:
        return "libc"
    return "other"


def parse_map(path):
    sections = {}
    components = Counter()
    files = Counter()
    cur = None
    pending = None
    started = False
    with open(path, errors="replace") as f:
        for line in f:
            if not started:
                if line.startswith("Linker script and memory map"):
                    started = True
                continue
            if (line.startswith(".debug") or line.startswith("/DISCARD/")
                    or line.startswith("OUTPUT(")):
                break
            m = OUTSEC_RE.match(line)
            if m:
                cur = "." + m.group(1)
                sections[cur] = int(m.group(3), 16)
                pending = None
                continue
            m = INPUT_RE.match(line)
            if m and cur:
                size = int(m.group(3), 16)
                obj = m.group(4).strip()
                if obj and " " not in obj:
                    components[component(obj)] += size
                    files[obj] += size
                pending = None
                continue
            m = INPUT_NAME_RE.match(line)
            if m and cur:
                pending = (cur, m.group(1))
                continue
            m = ADDR_RE.match(line)
            if m and pending:
                size = int(m.group(2), 16)
                obj = m.group(3).strip()
                if obj and " " not in obj:
                    components[component(obj)] += size
                    files[obj] += size
                pending = None
                continue
            pending = None
    return sections, components, files


def g_md_parts(symbols):
    """Split g_md into the work RAM, Z80 RAM, packet buffers and the rest."""
    g_md = symbols.get("g_md", 0)
    work = 64 * 1024
    z80 = 8 * 1024
    packets = 2 * 512 * 17  # two scene buffers, 512 polygons, 17 bytes each
    return {
        "bytes": g_md,
        "work_ram": work,
        "z80_ram": z80,
        "packet_buffers": packets,
        "svp_and_other": max(0, g_md - work - z80 - packets),
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("hist", help="vr_host --m68k-hist JSON")
    ap.add_argument("--elf", default=DEFAULT_ELF)
    ap.add_argument("--map", default=DEFAULT_MAP)
    args = ap.parse_args()
    for path in (args.hist, args.elf, args.map):
        if not os.path.exists(path):
            sys.exit("mem_plan: missing %s" % path)

    hist = json.load(open(args.hist))
    symbols = nm_symbols(args.elf)
    sections, components, files = parse_map(args.map)
    run_once = sum(v for k, v in files.items()
                   if any(o in k for o in RUN_ONCE_OBJECTS))
    key = ("g_md", "g_work", "s_cmds", "s_sb", "FatFs", "s_fs")
    out = handler_stats(hist, symbols)
    out["sram"] = {
        "sections": dict(sorted(sections.items())),
        "components": dict(sorted(components.items())),
        "symbols": {k: symbols[k] for k in key if k in symbols},
        "g_md_parts": g_md_parts(symbols),
        "run_once": run_once,
    }
    print(json.dumps(out, indent=2, sort_keys=True))


if __name__ == "__main__":
    main()
