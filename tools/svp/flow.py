#!/usr/bin/env python3
"""Static control-flow measurement of the SVP code a race run executed.

Usage: flow.py ROM HIST --json OUT

ROM is the cartridge image; HIST is the JSON written by
`vr_host --pc-hist`.  The SVP overlay images follow two-word headers in the
ROM (IRAM destination, word count), as documented in
docs/research/svp-resident-code.md.  Each executed overlay is decoded from its
image, the resident cart-ROM code from words 0x400-0xffff.  Instruction
boundaries come from MAME's `unidasm -arch ssp1601` (the same command
tools/svp/listing.py runs), so they agree with it by construction.

The output has one entry per histogram key: `blocks`, `words` (code words in
executed basic blocks), `ops`, `indirect` (ret / ld PC sites and the observed
targets), `hot` (blocks and words needed for 50, 90 and 99% of the key's ops)
and `unmatched` (executed PCs that are not instruction starts; it must be
empty).
"""
import argparse
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
IRAM_WORDS = 0x400
ROM_START = 0x400
ROM_WORDS = 0x10000
FLATPAK_UNIDASM = "/var/lib/flatpak/app/org.mamedev.MAME/current/active/files/bin/unidasm"
LOCAL_FLATPAK_UNIDASM = os.path.expanduser(
    "~/.local/share/flatpak/app/org.mamedev.MAME/current/active/files/bin/unidasm")
LINE_RE = re.compile(r"^([0-9a-f]+): ((?:[0-9a-f]{4} ?)+?)\s{2,}(.*)$")


def load_words(path):
    data = open(path, "rb").read()
    if len(data) % 2:
        raise SystemExit("flow.py: odd ROM size")
    return [struct.unpack_from(">H", data, 2 * i)[0]
            for i in range(len(data) // 2)]


def parse_listing(text):
    ins = {}
    for line in text.splitlines():
        m = LINE_RE.match(line)
        if not m:
            continue
        addr = int(m.group(1), 16)
        raw = m.group(2).split()
        ins[addr] = {
            "len": len(raw),
            "text": m.group(3).strip(),
        }
    return ins


def disassemble(words, basepc):
    """Run MAME's unidasm on host-order words, as tools/svp/listing.py does."""
    if not words:
        return {}
    with tempfile.TemporaryDirectory(prefix="svp-flow-") as td:
        path = os.path.join(td, "code.bin")
        with open(path, "wb") as f:
            for w in words:
                f.write(struct.pack("<H", w))
        candidates = []
        if os.environ.get("UNIDASM"):
            candidates.append([os.environ["UNIDASM"]])
        candidates.append(["flatpak", "run", "--filesystem=" + td,
                           "--command=unidasm", "org.mamedev.MAME"])
        found = shutil.which("unidasm")
        if found:
            candidates.append([found])
        for p in (FLATPAK_UNIDASM, LOCAL_FLATPAK_UNIDASM):
            if os.path.exists(p):
                candidates.append([p])
        for pre in candidates:
            cmd = pre + [path, "-arch", "ssp1601", "-xchbytes",
                         "-basepc", "%x" % basepc]
            env = dict(os.environ)
            if pre[0] == "flatpak":
                env["XDG_RUNTIME_DIR"] = td
            try:
                r = subprocess.run(cmd, capture_output=True, text=True,
                                   env=env, timeout=120)
            except (OSError, subprocess.TimeoutExpired):
                continue
            if r.returncode == 0 and r.stdout.strip():
                ins = parse_listing(r.stdout)
                for d in ins.values():
                    d.update(classify(d["text"]))
                return ins
    raise SystemExit("flow.py: no working unidasm (set UNIDASM or install MAME)")


def classify(text):
    """Return the control-flow effect of one unidasm instruction line."""
    t = text.strip()
    if t == "ret":
        return {"kind": "ret", "target": None, "ends": True,
                "indirect": True, "fallthrough": False}
    m = re.match(r"^(bra|bcc)\s+(.*?),\s*([0-9A-Fa-f]+)$", t)
    if m:
        cond = m.group(2).strip()
        return {"kind": "branch", "target": int(m.group(3), 16),
                "ends": True, "indirect": False,
                "fallthrough": not (m.group(1) == "bra" and cond == "always")}
    m = re.match(r"^call\s+(.*?),\s*([0-9A-Fa-f]+)$", t)
    if m:
        return {"kind": "call", "target": int(m.group(2), 16),
                "ends": True, "indirect": False, "fallthrough": True}
    if re.match(r"^(ld|ldi)\s+PC\b", t):
        return {"kind": "pc", "target": None, "ends": True,
                "indirect": True, "fallthrough": False}
    return {"kind": "other", "target": None, "ends": False,
            "indirect": False, "fallthrough": True}


def build_blocks(ins, counts):
    """Split a decoded region into basic blocks and attach execution counts."""
    addrs = sorted(ins)
    if not addrs:
        return []
    first = addrs[0]
    leaders = {first}
    fallthrough_pred = set()
    for a in addrs:
        d = ins[a]
        nxt = a + d["len"]
        if d["fallthrough"] and nxt in ins:
            fallthrough_pred.add(nxt)
        if d["target"] is not None and d["target"] in ins:
            leaders.add(d["target"])
        if d["ends"] and nxt in ins:
            leaders.add(nxt)
    for a in addrs:
        if a not in fallthrough_pred and a != first:
            leaders.add(a)

    blocks = []
    for start in sorted(leaders):
        if start not in ins:
            continue
        a = start
        members = []
        words = 0
        ops = 0
        seen = set()
        while a in ins and a not in seen:
            seen.add(a)
            d = ins[a]
            members.append(a)
            words += d["len"]
            ops += counts.get(a, 0)
            nxt = a + d["len"]
            if d["ends"] or nxt not in ins:
                break
            if nxt in leaders:
                break
            a = nxt
        if members:
            blocks.append({"start": start, "end": members[-1],
                           "words": words, "ops": ops,
                           "members": members})
    return blocks


def find_loaders(words):
    """Overlay headers loaded by `ld (r7|00), header` (opcode 0x0d03)."""
    loaders = {}
    limit = min(len(words) - 1, ROM_WORDS)
    for p in range(ROM_START, limit):
        if words[p] != 0x0d03:
            continue
        h = words[p + 1]
        if h + 1 >= len(words):
            continue
        dest = words[h] & 0x3ff
        n = words[h + 1]
        if 0 < n <= IRAM_WORDS and h + 2 + n <= len(words):
            loaders[p] = (h, dest, n)
    return loaders


def hot_sizes(blocks, total_ops):
    hot = []
    ordered = sorted((b for b in blocks if b["ops"] > 0),
                     key=lambda b: (-b["ops"], b["start"]))
    for pct in (50, 90, 99):
        target = total_ops * pct / 100.0
        acc = 0
        n = 0
        w = 0
        for b in ordered:
            if acc >= target:
                break
            acc += b["ops"]
            n += 1
            w += b["words"]
        hot.append({"pct": pct, "blocks": n, "words": w})
    return hot


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("rom")
    ap.add_argument("hist")
    ap.add_argument("--json")
    args = ap.parse_args()

    words = load_words(args.rom)
    hist = json.load(open(args.hist))
    by = hist["by"]
    indirect_obs = {}
    for key, site, target, _count in hist.get("indirect", []):
        indirect_obs.setdefault((key, int(site, 16)), set()).add(
            int(target, 16))
    loaders = find_loaders(words)
    rom_hist = by.get("rom", {})
    executed_sites = sorted(int(pc, 16) for pc in rom_hist
                            if int(pc, 16) in loaders)
    chain = [loaders[p][0] for p in executed_sites]

    image_cache = {}
    image_ins = {}

    def image(header):
        if header not in image_cache:
            if header + 1 >= len(words):
                image_cache[header] = (0, {})
            else:
                dest = words[header] & 0x3ff
                n = words[header + 1]
                if n <= 0 or n > IRAM_WORDS or header + 2 + n > len(words):
                    image_cache[header] = (0, {})
                else:
                    image_cache[header] = (dest,
                                           disassemble(words[header + 2:
                                                              header + 2 + n],
                                                       dest))
        return image_cache[header]

    per_key = {}
    ins_by_key = {}
    counts_by_key = {}

    for key in by:
        counts = {int(pc, 16): c for pc, c in by[key].items()}
        if key == "rom":
            ins = disassemble(words[ROM_START:ROM_WORDS], ROM_START)
            order = []
        else:
            h = int(key, 16)
            order = chain[:chain.index(h) + 1] if h in chain else [h]
            layout = {}
            for hh in order:
                dest, dimg = image(hh)
                for a, d in dimg.items():
                    layout[a] = d
            # Any executed PC left over may come from an image loaded earlier
            # (not in the executed chain); fill gaps from the ROM's images.
            unmatched = [pc for pc in counts if pc not in layout]
            if unmatched:
                for hh in sorted(loaders.values(), key=lambda x: x[0]):
                    dest, dimg = image(hh[0])
                    for a, d in dimg.items():
                        if a not in layout:
                            layout[a] = d
            ins = layout
        ins_by_key[key] = ins
        counts_by_key[key] = counts
        blocks = build_blocks(ins, counts)
        executed = [b for b in blocks if b["ops"] > 0]
        total = sum(counts.values())
        unmatched = sorted(pc for pc in counts if pc not in ins)
        per_key[key] = {
            "blocks": len(executed),
            "words": sum(b["words"] for b in executed),
            "ops": total,
            "indirect": [],
            "hot": hot_sizes(blocks, total),
            "unmatched": ["%04x" % pc for pc in unmatched],
        }

    # Targets seen in the histogram.  A ret returns to a call's return
    # address; a computed PC write enters a PC that no decoded constant edge
    # reaches (a block entry that is neither a branch/call target nor a
    # fall-through successor).
    executed = set()
    fallthrough = set()
    direct_targets = set()
    call_returns = set()
    for key, ins in ins_by_key.items():
        counts = counts_by_key[key]
        for pc, c in counts.items():
            if c <= 0:
                continue
            executed.add(pc)
            d = ins.get(pc)
            if not d:
                continue
            nxt = pc + d["len"]
            if d["fallthrough"] and counts.get(nxt, 0) > 0:
                fallthrough.add(nxt)
            if d["kind"] == "call" and counts.get(nxt, 0) > 0:
                call_returns.add(nxt)
            if d["target"] is not None and d["target"] in counts:
                direct_targets.add(d["target"])
    orphans = sorted(executed - direct_targets - fallthrough)
    returns = sorted(call_returns)

    for key, ins in ins_by_key.items():
        counts = counts_by_key[key]
        sites = []
        for pc in sorted(ins):
            if counts.get(pc, 0) <= 0:
                continue
            d = ins[pc]
            if not d["indirect"]:
                continue
            obs = indirect_obs.get((key, pc))
            if obs is not None:
                target_set = sorted(obs)
            else:
                target_set = returns if d["kind"] == "ret" else orphans
            sites.append({
                "pc": "%04x" % pc,
                "ins": d["text"],
                "kind": d["kind"],
                "targets": ["%04x" % t for t in target_set],
            })
        per_key[key]["indirect"] = sites

    text = json.dumps(per_key, indent=1, sort_keys=True)
    if args.json:
        with open(args.json, "w") as f:
            f.write(text + "\n")
    else:
        print(text)


if __name__ == "__main__":
    main()
