#!/usr/bin/env python3
"""Translate the SVP code a recorded run executed into C.

Usage: svp2c.py ROM OUTDIR [--hot PCT --hist FILE] [--keys K[,K...]]

ROM is the user's cartridge image.  OUTDIR receives svp_xlat.c and
svp_xlat.h; both are ROM-derived build output and must never be committed.

The blocks come from the task-48 PC histogram: one key per loaded overlay
header for IRAM code and "rom" for cartridge-resident code.  A block is a
maximal run of executed instructions between leaders (a direct branch or call
target, the successor of a terminator, or a PC with no executed predecessor).
With --hot N only the blocks covering N% of each key's executed ops are
translated; everything else stays with the interpreter.  With --keys only the
listed overlay keys are translated; ROM code and the other overlays stay with
the interpreter.  --min-instructions N leaves blocks shorter than N
instructions with the interpreter (a short block can cost more to enter than
to interpret).  --lookup map replaces the per-overlay switch on PC with a
1,024-entry direct map (2 KB of rodata per overlay, one indexed load per block);
the default stays the switch.

Each generated function executes its instructions once, with the same C
operations as engine/svp/svp_dsp.c: the same register, flag, stack and RAM
updates, and the same PM/PMC and program-read helpers.  The dispatcher only
enters a block when its instruction count fits the caller's remaining op
budget, so a slice never runs past its budget.  The per-key lookup is a
switch on PC, so no 1,024-entry map is needed per overlay; the Z/N flags are
materialized only where the next instruction reads them, block accounting is
added once per block, and rare pointer/stack paths are out-of-line helpers.
"""
import argparse
import json
import os
import struct
import sys

ST_Z = 0x2000
ST_N = 0x8000

# Decoded instruction kinds, matching engine/svp/svp_dsp.c.
DK_NOP = 0
DK_MLA = 1
DK_MOD = 2
DK_LD_D_PROG = 3
DK_CALL_BRA = 4
DK_RET = 5
DK_LD_D_S = 6
DK_LD_D_S_BLIND_READ = 7
DK_LD_D_S_BLIND_WRITE = 8
DK_LD_D_S_PMC_RESET = 9
DK_LD_D_RI = 10
DK_LD_RI_S = 11
DK_LD_A_RAM = 12
DK_LDI_D_IMM = 13
DK_LD_D_II = 14
DK_LDI_RI_IMM = 15
DK_LD_RAM_A = 16
DK_LD_D_R = 17
DK_LD_R_S = 18
DK_LDI_R_SIMM = 19
DK_ALU_REG = 20
DK_ALU_RI = 21
DK_ALU_RAM = 22
DK_ALU_IMM = 23
DK_ALU_II = 24
DK_ALU_R = 25
DK_ALU_SIMM = 26

# Five bits per high-byte entry, packed exactly as the interpreter's table.
DECODE_BY_HI = [
    0x06, 0x28, 0xb5, 0x16, 0x63, 0x0d, 0x38, 0xf7,
    0x1e, 0x84, 0x00, 0xc4, 0x28, 0x25, 0x00, 0x73,
    0xce, 0x39, 0xe7, 0x9c, 0x14, 0xd4, 0x0a, 0x80,
    0xb5, 0x17, 0x60, 0x0c, 0x00, 0x00, 0x00, 0xe4,
    0x0c, 0x00, 0x08, 0x1a, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x84, 0x0c, 0x40,
    0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x14, 0xd4, 0x0a, 0x80,
    0xb5, 0x17, 0x60, 0x0c, 0x00, 0x00, 0x00, 0xe4,
    0x0c, 0x00, 0x00, 0x1a, 0x00, 0x00, 0x00, 0x00,
    0x14, 0xd4, 0x0a, 0x80, 0xb5, 0x17, 0x60, 0x0c,
    0x00, 0x00, 0x42, 0x08, 0x21, 0x84, 0x08, 0x1a,
    0x00, 0x00, 0x00, 0x00, 0x14, 0xd4, 0x0a, 0x80,
    0xb5, 0x17, 0x60, 0x0c, 0x00, 0x00, 0x00, 0xe4,
    0x0c, 0x00, 0x08, 0x1a, 0x00, 0x00, 0x00, 0x00,
    0x14, 0xd4, 0x0a, 0x80, 0xb5, 0x17, 0x60, 0x0c,
    0x00, 0x00, 0x00, 0xe4, 0x0c, 0x00, 0x00, 0x1a,
    0x00, 0x00, 0x00, 0x00, 0x14, 0xd4, 0x0a, 0x80,
    0xb5, 0x17, 0x60, 0x0c, 0x00, 0x00, 0x00, 0xe4,
    0x0c, 0x00, 0x00, 0x1a, 0x00, 0x00, 0x00, 0x00,
    0x00,
]

# PCs the interpreter must keep (loader entry, fast-forward wait loops).
RESERVED_RANGES = ((0x0425, 0x0438), (0x2789, 0x278C))
RESERVED_PCS = {0x0481}


def table_get(table, index):
    bit = index * 5
    idx = bit >> 3
    return ((table[idx] | (table[idx + 1] << 8)) >> (bit & 7)) & 0x1F


def decode_kind(op):
    if (op >> 8) == 0:
        dst = (op >> 4) & 0xF
        src = op & 0xF
        if op == 0x0065:
            return DK_RET
        if dst == 0 and 8 <= src <= 12:
            return DK_LD_D_S_BLIND_READ
        if src == 0 and 8 <= dst <= 12:
            return DK_LD_D_S_BLIND_WRITE
        if dst == 0 and src == 15:
            return DK_LD_D_S_PMC_RESET
        return DK_LD_D_S
    return table_get(DECODE_BY_HI, op >> 8)


def op_len(kind):
    if kind in (DK_CALL_BRA, DK_LDI_D_IMM, DK_LDI_RI_IMM, DK_ALU_IMM):
        return 2
    return 1


def pc_writes(kind, op):
    if kind == DK_RET:
        return True
    if kind in (DK_LD_D_PROG, DK_LD_D_S, DK_LD_D_RI, DK_LD_D_II, DK_LD_D_R):
        return ((op >> 4) & 0xF) == 6
    return False


def is_terminator(kind, op):
    if kind in (DK_CALL_BRA, DK_RET):
        return True
    return pc_writes(kind, op)


def reserved(pc):
    if pc in RESERVED_PCS:
        return True
    for lo, hi in RESERVED_RANGES:
        if lo <= pc < hi:
            return True
    return False


def load_words(path):
    data = open(path, "rb").read()
    if len(data) % 2:
        raise SystemExit("svp2c.py: odd ROM size")
    return [struct.unpack_from(">H", data, 2 * i)[0]
            for i in range(len(data) // 2)]


def find_loaders(words):
    """Header addresses of overlays loaded by `ld (r7|00), header`."""
    loaders = {}
    for p in range(0x400, min(len(words) - 1, 0x10000)):
        if words[p] != 0x0D03:
            continue
        header = words[p + 1]
        if header + 1 >= len(words):
            continue
        dest = words[header] & 0x3FF
        n = words[header + 1]
        if 0 < n <= 1024 and header + 2 + n <= len(words):
            loaders[p] = (header, dest, n)
    return loaders


def image(words, header):
    dest = words[header] & 0x3FF
    n = words[header + 1]
    return dest, words[header + 2:header + 2 + n]


def key_layout(words, hist, loaders, header):
    """IRAM words visible under this loaded overlay header."""
    rom_counts = hist["by"].get("rom", {})
    sites = sorted(int(pc, 16) for pc in rom_counts
                   if int(pc, 16) in loaders)
    chain = [loaders[p][0] for p in sites]
    order = chain[:chain.index(header) + 1] if header in chain else [header]
    layout = {}
    for h in order:
        dest, img = image(words, h)
        for i, w in enumerate(img):
            layout[(dest + i) & 0x3FF] = w
    return layout


def build_blocks(layout, counts):
    """Basic blocks over executed PCs only; every executed PC lands in one."""
    ins = {}
    for pc, count in counts.items():
        if count <= 0:
            continue
        if pc not in layout:
            raise SystemExit("svp2c.py: executed PC %04x not in the image" % pc)
        kind = decode_kind(layout[pc])
        ins[pc] = (kind, op_len(kind))

    if not ins:
        return []

    leaders = set()
    fallthrough_pred = set()
    first = min(ins)
    leaders.add(first)
    for pc, (kind, length) in ins.items():
        nxt = pc + length
        op = layout[pc]
        if not is_terminator(kind, op) and nxt in ins:
            fallthrough_pred.add(nxt)
        # Direct branch/call targets are leaders when executed.  The target
        # word is the next program word for these two-word instructions.
        if kind == DK_CALL_BRA:
            target = layout.get(pc + 1)
            if target is not None and target in ins:
                leaders.add(target)
        if is_terminator(kind, op) and nxt in ins:
            leaders.add(nxt)
    for pc in ins:
        if pc not in fallthrough_pred:
            leaders.add(pc)

    blocks = []
    for start in sorted(leaders):
        if start not in ins:
            continue
        pc = start
        members = []
        seen = set()
        while pc in ins and pc not in seen:
            seen.add(pc)
            kind, length = ins[pc]
            op = layout[pc]
            members.append(pc)
            nxt = pc + length
            if is_terminator(kind, op) or nxt not in ins or nxt in leaders:
                break
            pc = nxt
        if members:
            blocks.append({"start": start, "members": members,
                           "ops": sum(counts[p] for p in members)})
    return blocks


def select_hot(blocks, total_ops, pct):
    target = total_ops * pct / 100.0
    ordered = sorted((b for b in blocks if b["ops"] > 0),
                     key=lambda b: (-b["ops"], b["start"]))
    chosen = []
    acc = 0
    for b in ordered:
        if acc >= target:
            break
        acc += b["ops"]
        chosen.append(b)
    return sorted(chosen, key=lambda b: b["start"])


class Emitter:
    def __init__(self, helpers, need_r):
        self.lines = []
        self.helpers = helpers
        self.need_r = need_r
        self.pending = None
        self.pc = 0
        self.last_pc_emitted = None

    def emit(self, *lines):
        self.lines.extend(lines)

    def use_helper(self, name):
        self.helpers.add(name)

    def mark_last_pc(self):
        if self.last_pc_emitted == self.pc:
            return
        self.emit("        d->last_pc = 0x%04xu;" % self.pc)
        self.last_pc_emitted = self.pc

    def use_flags(self):
        if self.pending is None:
            return
        expr = self.pending
        self.pending = None
        self.emit("        d->st = (uint16_t)((d->st & "
                  "(uint16_t)~0xa000u) |")
        self.emit("            ((%s) == 0 ? 0x2000u : 0u) |"
                  % expr)
        self.emit("            ((uint16_t)(((%s) >> 16) & 0x8000u)));"
                  % expr)

    def emit_flags(self, expr):
        self.emit("            d->st = (uint16_t)((d->st & "
                  "(uint16_t)~0xa000u) |")
        self.emit("                ((%s) == 0 ? 0x2000u : 0u) |" % expr)
        self.emit("                ((uint16_t)(((%s) >> 16) & "
                  "0x8000u)));" % expr)

    def defer_flags(self, expr):
        self.pending = expr

    def clear_flags(self):
        self.emit("        d->st &= (uint16_t)~0xa000u;")
        self.pending = None

    def open_op(self, pc):
        self.pc = pc
        self.emit("    {")
        self.emit("        xlat_ops++;")

    def close_op(self):
        self.emit("    }")

    def set_dst(self, dst, value):
        if dst in (3, 15):
            self.use_flags()
        if dst == 0:
            self.emit("        (void)(%s);" % value)
        elif dst == 1:
            self.use_helper("xlat_set_x")
            self.emit("        xlat_set_x(d, (uint16_t)(%s));" % value)
        elif dst == 2:
            self.use_helper("xlat_set_y")
            self.emit("        xlat_set_y(d, (uint16_t)(%s));" % value)
        elif dst == 3:
            self.emit("        d->a = (d->a & 0xffffu) | "
                      "((uint32_t)(uint16_t)(%s) << 16);" % value)
        elif dst == 4:
            self.pending = None
            self.emit("        d->st = (uint16_t)(%s);" % value)
        elif dst == 5:
            self.use_helper("xlat_push")
            self.emit("        xlat_push(d, (uint16_t)(%s));" % value)
        elif dst == 6:
            self.emit("        d->pc = (uint16_t)(%s);" % value)
        elif dst == 7:
            self.emit("        d->p = (uint32_t)(%s);" % value)
        elif dst in (8, 9, 10, 12):
            self.mark_last_pc()
            self.emit("        d->op_count = xlat_ops;")
            self.emit("        svp_xlat_pm_write(d, %uu, (uint16_t)(%s));"
                      % (dst - 8, value))
        elif dst == 11:
            self.mark_last_pc()
            self.emit("        if (!(d->st & 0x60u)) {")
            self.emit("            d->xst = (uint16_t)(%s);" % value)
            self.emit("            d->pm_raw[0] |= 1u;")
            self.emit("        } else {")
            self.emit("            d->op_count = xlat_ops;")
            self.emit("            svp_xlat_pm_write(d, 3u, (uint16_t)(%s));"
                      % value)
            self.emit("        }")
        elif dst == 13:
            self.emit("        d->gr13 = (uint16_t)(%s);" % value)
        elif dst == 14:
            self.emit("        svp_xlat_pmc_write(d, (uint16_t)(%s));"
                      % value)
        elif dst == 15:
            self.emit("        d->a = (d->a & 0xffff0000u) | "
                      "(uint32_t)(uint16_t)(%s);" % value)

    def get_src(self, src, tmp="v"):
        if src == 0:
            self.emit("        %s = 0xffffu;" % tmp)
        elif src == 1:
            self.emit("        %s = d->x;" % tmp)
        elif src == 2:
            self.emit("        %s = d->y;" % tmp)
        elif src == 3:
            self.emit("        %s = (uint16_t)(d->a >> 16);" % tmp)
        elif src == 4:
            self.use_flags()
            self.emit("        %s = d->st;" % tmp)
        elif src == 5:
            self.use_helper("xlat_pop")
            self.emit("        %s = xlat_pop(d);" % tmp)
        elif src == 6:
            self.emit("        d->pc = (uint16_t)0x%04xu;" % (self.pc + 1))
            self.emit("        %s = d->pc;" % tmp)
        elif src == 7:
            self.emit("        %s = (uint16_t)d->p;" % tmp)
        elif src in (8, 9, 10, 12):
            self.emit("        %s = svp_xlat_pm_read(d, %uu);"
                      % (tmp, src - 8))
        elif src == 11:
            self.emit("        %s = (!(d->st & 0x60u)) ? d->xst : "
                      "svp_xlat_pm_read(d, 3u);" % tmp)
        elif src == 13:
            self.emit("        %s = d->gr13;" % tmp)
        elif src == 14:
            self.emit("        %s = svp_xlat_pmc_read(d);" % tmp)
        elif src == 15:
            self.emit("        %s = (uint16_t)(d->a & 0xffffu);" % tmp)
        else:
            self.emit("        %s = 0u;" % tmp)

    def ptr_read(self, index, m, tmp):
        """Read the RAM index with the interpreter's pointer update."""
        if index == 3 or index == 7:
            self.emit("        %s = 0x%02xu;" % (tmp, m))
        elif m == 0:
            self.emit("        %s = d->r[%uu];" % (tmp, index))
        elif m == 1:
            self.emit("        %s = d->r[%uu];" % (tmp, index))
            self.emit("        d->r[%uu] = (uint8_t)(%s + 1u);"
                      % (index, tmp))
        elif m == 2:
            self.use_helper("xlat_ptr_dec")
            self.emit("        %s = xlat_ptr_dec(d, %uu);" % (tmp, index))
        else:
            self.use_helper("xlat_ptr_inc")
            self.emit("        %s = xlat_ptr_inc(d, %uu);" % (tmp, index))

    def cond(self, c, f):
        if c == 0:
            return "1"
        if c == 5:
            return "(((d->st & 0x2000u) ? 1u : 0u) == %du)" % f
        if c == 7:
            return "(((d->st & 0x8000u) ? 1u : 0u) == %du)" % f
        return "0"

    def alu(self, ooo, rhs):
        if ooo == 1:
            self.emit("        d->a = d->a - %s;" % rhs)
            self.defer_flags("d->a")
        elif ooo == 3:
            self.emit("        xlat_r = d->a - %s;" % rhs)
            self.defer_flags("xlat_r")
        elif ooo == 4:
            self.emit("        d->a = d->a + %s;" % rhs)
            self.defer_flags("d->a")
        elif ooo == 5:
            self.emit("        d->a = d->a & %s;" % rhs)
            self.defer_flags("d->a")
        elif ooo == 6:
            self.emit("        d->a = d->a | %s;" % rhs)
            self.defer_flags("d->a")
        elif ooo == 7:
            self.emit("        d->a = d->a ^ %s;" % rhs)
            self.defer_flags("d->a")
        else:
            self.emit("        (void)(%s);" % rhs)

    def mod_body(self, o, indent):
        sp = " " * indent
        if o == 2:
            self.emit(sp + "d->a = (uint32_t)((int32_t)d->a >> 1);")
        elif o == 3:
            self.emit(sp + "d->a = d->a << 1;")
        elif o == 6:
            self.emit(sp + "d->a = (uint32_t)(-(int32_t)d->a);")
        elif o == 7:
            self.emit(sp + "if (d->a & 0x80000000u)")
            self.emit(sp + "    d->a = (uint32_t)(-(int32_t)d->a);")

    def gen_op(self, pc, op, kind, block_iram):
        dst = (op >> 4) & 0xF
        src = op & 0xF
        self.open_op(pc)

        if kind == DK_NOP:
            pass
        elif kind == DK_MLA:
            h = (op >> 12) & 0xF
            mk = 0 if h == 0xB else (1 if h == 0x9 else 2)
            jj = (op >> 4) & 3
            mm = (op >> 2) & 3
            nn = (op >> 6) & 3
            ii = op & 3
            if mk == 0:
                self.emit("        d->a = 0;")
                self.clear_flags()
            elif mk == 1:
                self.emit("        d->a = d->a + d->p;")
                self.defer_flags("d->a")
            else:
                self.emit("        d->a = d->a - d->p;")
                self.defer_flags("d->a")
            self.emit("        {")
            self.emit("            uint16_t xv, yv;")
            self.emit("            uint8_t i;")
            self.emit("            (void)i;")
            self.ptr_read(ii, mm, "i")
            self.emit("            xv = d->ram0[i];")
            self.ptr_read(4 + jj, nn, "i")
            self.emit("            yv = d->ram1[i];")
            self.emit("            d->x = xv;")
            self.emit("            d->y = yv;")
            self.emit("            d->p = (uint32_t)((int32_t)(int16_t)xv * "
                      "(int32_t)(int16_t)yv * 2);")
            self.emit("        }")
        elif kind == DK_MOD:
            c = (op >> 4) & 0xF
            f = (op >> 8) & 1
            o = op & 7
            if c == 0:
                self.mod_body(o, 8)
                self.defer_flags("d->a")
            elif c in (5, 7):
                self.use_flags()
                self.emit("        if (%s) {" % self.cond(c, f))
                self.mod_body(o, 12)
                self.emit_flags("d->a")
                self.emit("        }")
        elif kind == DK_LD_D_PROG:
            self.emit("        {")
            self.emit("            uint32_t v = svp_xlat_prog_read(d, "
                      "(uint16_t)(d->a >> 16), 0);")
            self.set_dst(dst, "v")
            self.emit("        }")
        elif kind == DK_CALL_BRA:
            hi = (op >> 8) & 0xF
            f = (op >> 8) & 1
            c = (op >> 4) & 0xF
            self.emit("        {")
            self.emit("            uint16_t t = svp_xlat_prog_read(d, "
                      "0x%04xu, 0);" % (pc + 1))
            if c == 0:
                self.emit("            d->pc = (uint16_t)0x%04xu;"
                          % (pc + 2))
                if hi in (8, 9):
                    self.use_helper("xlat_push")
                    self.emit("            xlat_push(d, "
                              "(uint16_t)0x%04xu);" % (pc + 2))
                self.emit("            d->pc = t;")
            elif c in (5, 7):
                self.use_flags()
                self.emit("            d->pc = (uint16_t)0x%04xu;"
                          % (pc + 2))
                self.emit("            if (%s) {" % self.cond(c, f))
                if hi in (8, 9):
                    self.use_helper("xlat_push")
                    self.emit("                xlat_push(d, "
                              "(uint16_t)0x%04xu);" % (pc + 2))
                self.emit("                d->pc = t;")
                self.emit("            }")
            else:
                self.emit("            d->pc = (uint16_t)0x%04xu;"
                          % (pc + 2))
            self.emit("        }")
        elif kind == DK_RET:
            self.use_helper("xlat_pop")
            self.emit("        d->pc = xlat_pop(d);")
        elif kind == DK_LD_D_S:
            if dst == 3 and src == 7:
                self.use_flags()
                self.emit("        d->a = d->p;")
            elif dst == 7 and src == 3:
                self.emit("        d->p = d->a;")
            else:
                self.emit("        {")
                self.emit("            uint32_t v;")
                self.get_src(src, "v")
                self.set_dst(dst, "v")
                self.emit("        }")
        elif kind == DK_LD_D_S_BLIND_READ:
            self.emit("        svp_xlat_pm_blind(d, %uu, 0);" % (src - 8))
        elif kind == DK_LD_D_S_BLIND_WRITE:
            self.emit("        svp_xlat_pm_blind(d, %uu, 1);" % (dst - 8))
        elif kind == DK_LD_D_S_PMC_RESET:
            self.emit("        d->pmc_phase = 0;")
        elif kind == DK_LD_D_RI:
            j = (op >> 8) & 1
            index = (j << 2) | (op & 3)
            m = (op >> 2) & 3
            self.emit("        {")
            self.emit("            uint8_t i;")
            self.emit("            (void)i;")
            self.ptr_read(index, m, "i")
            self.emit("            uint16_t v = d->ram%d[i];" % j)
            self.set_dst(dst, "v")
            self.emit("        }")
        elif kind == DK_LD_RI_S:
            src = (op >> 4) & 0xF
            j = (op >> 8) & 1
            index = (j << 2) | (op & 3)
            m = (op >> 2) & 3
            self.emit("        {")
            self.emit("            uint16_t v;")
            self.emit("            uint8_t i;")
            self.emit("            (void)i;")
            self.get_src(src, "v")
            if src == 14:
                self.emit("            v = (uint16_t)(((v & 0x000fu) << 12) "
                          "| ((v & 0x00f0u) << 4) | ((v & 0x0f00u) >> 4) | "
                          "((v & 0xf000u) >> 12));")
            self.ptr_read(index, m, "i")
            self.emit("            d->ram%d[i] = v;" % j)
            self.emit("        }")
        elif kind == DK_LD_A_RAM:
            j = (op >> 8) & 1
            self.use_flags()
            self.emit("        d->a = (d->a & 0xffffu) | "
                      "((uint32_t)d->ram%d[0x%02xu] << 16);"
                      % (j, op & 0xFF))
        elif kind == DK_LDI_D_IMM:
            self.emit("        {")
            self.emit("            uint16_t v = svp_xlat_prog_read(d, "
                      "0x%04xu, 0);" % (pc + 1))
            self.set_dst(dst, "v")
            self.emit("        }")
        elif kind == DK_LD_D_II:
            j = (op >> 8) & 1
            index = (j << 2) | (op & 3)
            m = (op >> 2) & 3
            self.emit("        {")
            self.emit("            uint8_t i;")
            self.emit("            (void)i;")
            self.ptr_read(index, m, "i")
            self.emit("            uint16_t v = svp_xlat_prog_read(d, "
                      "d->ram%d[i], 0);" % j)
            self.emit("            d->ram%d[i] = "
                      "(uint16_t)(d->ram%d[i] + 1u);" % (j, j))
            self.set_dst(dst, "v")
            self.emit("        }")
        elif kind == DK_LDI_RI_IMM:
            j = (op >> 8) & 1
            index = (j << 2) | (op & 3)
            m = (op >> 2) & 3
            self.emit("        {")
            self.emit("            uint16_t v = svp_xlat_prog_read(d, "
                      "0x%04xu, 0);" % (pc + 1))
            self.emit("            uint8_t i;")
            self.emit("            (void)i;")
            self.ptr_read(index, m, "i")
            self.emit("            d->ram%d[i] = v;" % j)
            self.emit("        }")
        elif kind == DK_LD_RAM_A:
            j = (op >> 8) & 1
            self.emit("        d->ram%d[0x%02xu] = (uint16_t)(d->a >> 16);"
                      % (j, op & 0xFF))
        elif kind == DK_LD_D_R:
            j = (op >> 8) & 1
            index = (j << 2) | (op & 3)
            self.emit("        {")
            self.emit("            uint16_t v = d->r[%uu];" % index)
            self.set_dst(dst, "v")
            self.emit("        }")
        elif kind == DK_LD_R_S:
            src = (op >> 4) & 0xF
            j = (op >> 8) & 1
            index = (j << 2) | (op & 3)
            self.emit("        {")
            self.emit("            uint16_t v;")
            self.get_src(src, "v")
            self.emit("            d->r[%uu] = (uint8_t)v;" % index)
            self.emit("        }")
        elif kind == DK_LDI_R_SIMM:
            j = (op >> 10) & 1
            index = (j << 2) | ((op >> 8) & 3)
            self.emit("        d->r[%uu] = (uint8_t)0x%02xu;"
                      % (index, op & 0xFF))
        elif kind == DK_ALU_REG:
            ooo = op >> 13
            self.emit("        {")
            self.emit("            uint32_t rhs;")
            if src == 3:
                self.emit("            rhs = d->a;")
            elif src == 7:
                self.emit("            rhs = d->p;")
            else:
                self.emit("            uint16_t v;")
                self.get_src(src, "v")
                self.emit("            rhs = (uint32_t)v << 16;")
            self.alu(ooo, "rhs")
            self.emit("        }")
        elif kind == DK_ALU_RI:
            ooo = op >> 13
            j = (op >> 8) & 1
            index = (j << 2) | (op & 3)
            m = (op >> 2) & 3
            self.emit("        {")
            self.emit("            uint8_t i;")
            self.emit("            (void)i;")
            self.ptr_read(index, m, "i")
            self.emit("            uint32_t rhs = (uint32_t)(int32_t)"
                      "(int16_t)d->ram%d[i] << 16;" % j)
            self.alu(ooo, "rhs")
            self.emit("        }")
        elif kind == DK_ALU_RAM:
            ooo = op >> 13
            j = (op >> 8) & 1
            self.emit("        {")
            self.emit("            uint32_t rhs = (uint32_t)(int32_t)"
                      "(int16_t)d->ram%d[0x%02xu] << 16;" % (j, op & 0xFF))
            self.alu(ooo, "rhs")
            self.emit("        }")
        elif kind == DK_ALU_IMM:
            ooo = op >> 13
            self.emit("        {")
            self.emit("            uint16_t imm = svp_xlat_prog_read(d, "
                      "0x%04xu, 0);" % (pc + 1))
            self.emit("            uint32_t rhs = (uint32_t)imm << 16;")
            self.alu(ooo, "rhs")
            self.emit("        }")
        elif kind == DK_ALU_II:
            ooo = op >> 13
            j = (op >> 8) & 1
            index = (j << 2) | (op & 3)
            m = (op >> 2) & 3
            self.emit("        {")
            self.emit("            uint8_t i;")
            self.emit("            (void)i;")
            self.ptr_read(index, m, "i")
            self.emit("            uint16_t v = svp_xlat_prog_read(d, "
                      "d->ram%d[i], 0);" % j)
            self.emit("            d->ram%d[i] = "
                      "(uint16_t)(d->ram%d[i] + 1u);" % (j, j))
            self.emit("            uint32_t rhs = (uint32_t)(int32_t)"
                      "(int16_t)v << 16;")
            self.alu(ooo, "rhs")
            self.emit("        }")
        elif kind == DK_ALU_R:
            ooo = op >> 13
            j = (op >> 8) & 1
            index = (j << 2) | (op & 3)
            self.emit("        {")
            self.emit("            uint32_t rhs = (uint32_t)d->r[%uu] << 16;"
                      % index)
            self.alu(ooo, "rhs")
            self.emit("        }")
        elif kind == DK_ALU_SIMM:
            ooo = op >> 13
            self.emit("        {")
            self.emit("            uint32_t rhs = (uint32_t)0x%02xu << 16;"
                      % (op & 0xFF))
            self.alu(ooo, "rhs")
            self.emit("        }")

        self.close_op()


HELPER_DEFS = {
    "xlat_push": """static XLAT_NOINLINE void xlat_push(svp_dsp_t *d, uint16_t value)
{
    d->stack[d->stack_ptr] = value;
    d->stack_ptr = (uint16_t)(d->stack_ptr == 5u ? 0u : d->stack_ptr + 1u);
}
""",
    "xlat_pop": """static XLAT_NOINLINE uint16_t xlat_pop(svp_dsp_t *d)
{
    d->stack_ptr = (uint16_t)(d->stack_ptr == 0u ? 5u : d->stack_ptr - 1u);
    return d->stack[d->stack_ptr];
}
""",
    "xlat_ptr_dec": """static XLAT_NOINLINE uint8_t xlat_ptr_dec(svp_dsp_t *d, unsigned index)
{
    uint8_t value = d->r[index];
    unsigned rpl = d->st & 7u;

    if (rpl) {
        uint8_t mask = (uint8_t)((1u << rpl) - 1u);

        d->r[index] = (uint8_t)((value & (uint8_t)~mask) |
                                ((value - 1u) & mask));
    } else {
        d->r[index] = (uint8_t)(value - 1u);
    }
    return value;
}
""",
    "xlat_ptr_inc": """static XLAT_NOINLINE uint8_t xlat_ptr_inc(svp_dsp_t *d, unsigned index)
{
    uint8_t value = d->r[index];
    unsigned rpl = d->st & 7u;

    if (rpl) {
        uint8_t mask = (uint8_t)((1u << rpl) - 1u);

        d->r[index] = (uint8_t)((value & (uint8_t)~mask) |
                                ((value + 1u) & mask));
    } else {
        d->r[index] = (uint8_t)(value + 1u);
    }
    return value;
}
""",
    "xlat_set_x": """static XLAT_NOINLINE void xlat_set_x(svp_dsp_t *d, uint16_t value)
{
    d->x = value;
    d->p = (uint32_t)((int32_t)(int16_t)d->x * (int32_t)(int16_t)d->y * 2);
}
""",
    "xlat_set_y": """static XLAT_NOINLINE void xlat_set_y(svp_dsp_t *d, uint16_t value)
{
    d->y = value;
    d->p = (uint32_t)((int32_t)(int16_t)d->x * (int32_t)(int16_t)d->y * 2);
}
""",
}
HELPER_ORDER = ("xlat_push", "xlat_pop", "xlat_ptr_dec", "xlat_ptr_inc",
                "xlat_set_x", "xlat_set_y")


FOLD_MIN = 8


def fold_runs(e, spans, layout):
    """Replace a run of FOLD_MIN or more consecutive one-word instructions
    that are the same program word and whose generated C differs only in the
    instruction's own PC by one loop over that PC.  (The overlay loader's
    unrolled copy, ROM 04c3-0888, is 966 such instructions: 44 KB of ARM code
    unfolded.)  The loop body is the instruction's own text, so it does what
    the unfolded run did, in the same order."""
    def norm(i):
        pc, a, b, alone = spans[i]
        return [l.replace("0x%04xu" % pc, "@PC@") for l in e.lines[a:b]]

    out = e.lines[:spans[0][1]] if spans else list(e.lines)
    i = 0
    while i < len(spans):
        pc, a, b, alone = spans[i]
        j = i
        if alone and op_len(decode_kind(layout[pc])) == 1:
            body = norm(i)
            if True:
                while (j + 1 < len(spans) and spans[j + 1][3] and
                       spans[j + 1][0] == spans[j][0] + 1 and
                       layout[spans[j + 1][0]] == layout[pc] and
                       norm(j + 1) == body):
                    j += 1
        if j - i + 1 >= FOLD_MIN:
            out.append("    for (uint32_t xlat_pc = 0x%04xu; xlat_pc <= 0x%04xu;"
                       " xlat_pc++)" % (pc, spans[j][0]))
            out.extend(l.replace("@PC@", "(uint16_t)xlat_pc")
                       for l in norm(i))
            i = j + 1
        else:
            out.extend(e.lines[a:b])
            i += 1
    if spans:
        out.extend(e.lines[spans[-1][2]:])
    e.lines[:] = out


def block_successors(block, layout):
    """The PCs a block can hand over to: (after it, its jump target).

    The first is the PC after the block when it can fall through or not take
    its closing jump; the second is the target word of a closing jump or
    call.  None where the next PC is not known at build time (a return or a
    computed PC write)."""
    last = block["members"][-1]
    kind = decode_kind(layout[last])
    op = layout[last]
    if kind == DK_CALL_BRA:
        return last + 2, layout.get(last + 1)
    if is_terminator(kind, op):
        return None, None
    return last + op_len(kind), None


def gen_function(keyname, block, layout, block_iram, helpers):
    need_r = any(20 <= decode_kind(layout[pc]) <= 26 and
                 (layout[pc] >> 13) == 3 for pc in block["members"])
    e = Emitter(helpers, need_r)
    e.emit("static unsigned xlat_%s_%04x(svp_dsp_t *d)" % (keyname, block["start"]))
    e.emit("{")
    e.emit("    uint32_t xlat_ops = d->op_count;")
    if need_r:
        e.emit("    uint32_t xlat_r;")
    # Each instruction's lines, and whether it stands alone: no deferred
    # flags before or after it, so its text is all it does.
    spans = []
    for pc in block["members"]:
        clean = e.pending is None
        first = len(e.lines)
        e.gen_op(pc, layout[pc], decode_kind(layout[pc]), block_iram)
        spans.append((pc, first, len(e.lines), clean and e.pending is None))
    fold_runs(e, spans, layout)
    if e.pending is not None:
        e.use_flags()
    e.emit("    d->op_count = xlat_ops;")
    e.emit("    d->ops_interpreted += %uu;" % len(block["members"]))
    if block_iram:
        e.emit("    if (d->loaded_skippable) d->skipped_ops += %uu;"
               % len(block["members"]))
    last = block["members"][-1]
    e.emit("    d->last_pc = (uint16_t)0x%04xu;" % last)
    last_kind = decode_kind(layout[last])
    if not is_terminator(last_kind, layout[last]):
        # A non-terminating last instruction may be two words; the
        # interpreter leaves PC after the whole instruction.  Intermediate
        # immediate loads do not store PC any more, so this is the one place
        # that advances it for them.
        e.emit("    d->pc = (uint16_t)0x%04xu;"
               % (last + op_len(last_kind)))
    # The return value picks the successor the dispatcher chains to
    # (block_successors): 1 when a closing jump or call went to its target.
    if last_kind == DK_CALL_BRA and layout.get(last + 1) is not None:
        e.emit("    return d->pc == (uint16_t)0x%04xu;" % layout[last + 1])
    else:
        e.emit("    return 0u;")
    e.emit("}")
    return "\n".join(e.lines)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("rom")
    ap.add_argument("outdir")
    ap.add_argument("--hot", type=int, default=None)
    ap.add_argument("--hist")
    ap.add_argument("--keys",
                    help="comma-separated keys to translate (overlay hex "
                         "or rom); unlisted keys stay interpreted")
    ap.add_argument("--hot-by",
                    help="comma-separated KEY=PCT overrides for --hot; "
                         "KEY is an overlay hex key or rom")
    ap.add_argument("--skip", action="append", default=[],
                    metavar="START-END",
                    help="drop blocks with any PC in this hex range "
                         "(e.g. 04c3-0888, repeatable or comma-separated)")
    ap.add_argument("--drop", action="append", default=[],
                    metavar="START-END",
                    help="after hot selection, drop selected blocks with any "
                         "PC in this hex range (repeatable or comma-separated)")
    ap.add_argument("--min-instructions", type=int, default=1,
                    metavar="N",
                    help="drop selected blocks shorter than N instructions; "
                         "they stay with the interpreter (default 1 = keep all)")
    ap.add_argument("--lookup", choices=("switch", "map"), default="switch",
                    help="per-key block lookup: a switch on PC (default) or a "
                         "1,024-entry direct map (map trades 2 KB of rodata per "
                         "overlay for one indexed load per block)")
    args = ap.parse_args()

    if args.hot is not None and not args.hist:
        raise SystemExit("svp2c.py: --hot needs --hist")
    if args.hist and not (0 < args.hot <= 100 if args.hot is not None else True):
        raise SystemExit("svp2c.py: --hot must be 1..100")
    if args.min_instructions < 1:
        raise SystemExit("svp2c.py: --min-instructions must be 1 or more")
    hot_by = {}
    if args.hot_by:
        for part in args.hot_by.split(","):
            part = part.strip()
            if not part:
                continue
            if "=" not in part:
                raise SystemExit("svp2c.py: --hot-by wants KEY=PCT")
            name, value = part.split("=", 1)
            name = name.strip().lower()
            try:
                pct = int(value)
            except ValueError:
                raise SystemExit("svp2c.py: --hot-by PCT is not an integer")
            if not 0 < pct <= 100:
                raise SystemExit("svp2c.py: --hot-by PCT must be 1..100")
            hot_by[name] = pct
    skip_ranges = []
    for spec in args.skip:
        for part in spec.split(","):
            part = part.strip()
            if not part:
                continue
            if "-" not in part:
                raise SystemExit("svp2c.py: --skip wants START-END")
            lo, hi = part.split("-", 1)
            try:
                lo = int(lo, 16)
                hi = int(hi, 16)
            except ValueError:
                raise SystemExit("svp2c.py: --skip range is not hex")
            if hi < lo:
                raise SystemExit("svp2c.py: --skip END is before START")
            skip_ranges.append((lo, hi))
    drop_ranges = []
    for spec in args.drop:
        for part in spec.split(","):
            part = part.strip()
            if not part:
                continue
            if "-" not in part:
                raise SystemExit("svp2c.py: --drop wants START-END")
            lo, hi = part.split("-", 1)
            try:
                lo = int(lo, 16)
                hi = int(hi, 16)
            except ValueError:
                raise SystemExit("svp2c.py: --drop range is not hex")
            if hi < lo:
                raise SystemExit("svp2c.py: --drop END is before START")
            drop_ranges.append((lo, hi))

    only_keys = None
    if args.keys:
        only_keys = {part.strip().lower() for part in args.keys.split(",")
                     if part.strip()}

    os.makedirs(args.outdir, exist_ok=True)
    words = load_words(args.rom)
    if not args.hist:
        raise SystemExit("svp2c.py: --hist FILE is required (task-48 "
                         "histogram of the executed PCs)")
    raw_hist = json.load(open(args.hist))
    hist = {"by": {key.lower(): counts
                   for key, counts in raw_hist["by"].items()}}
    if only_keys is not None:
        missing = only_keys - set(hist["by"])
        if missing:
            raise SystemExit("svp2c.py: --keys not in histogram: %s"
                             % ",".join(sorted(missing)))
    loaders = find_loaders(words)

    keys = []  # (header, keyname, layout, blocks, is_rom)
    rom_counts = {}
    for key, counts in hist["by"].items():
        if key == "rom":
            rom_counts = {int(pc, 16): c for pc, c in counts.items()}
    if only_keys is None or "rom" in only_keys:
        rom_layout = {pc: words[pc]
                      for pc in range(0x400, min(len(words), 0x10000))}
        rom_blocks = build_blocks(rom_layout, rom_counts)
        keys.append((0xFFFF, "rom", rom_layout, rom_blocks, True))

    for key in sorted(hist["by"]):
        if key == "rom":
            continue
        if only_keys is not None and key not in only_keys:
            continue
        header = int(key, 16)
        counts = {int(pc, 16): c for pc, c in hist["by"][key].items()}
        layout = key_layout(words, hist, loaders, header)
        blocks = build_blocks(layout, counts)
        keys.append((header, "k%04x" % header, layout, blocks, False))

    # Drop blocks that contain an interpreter-owned PC.  The interpreter
    # keeps the loader entry, the two wait loops, and the skip entries.
    filtered = []
    for header, keyname, layout, blocks, is_rom in keys:
        kept = []
        for b in blocks:
            if any(reserved(pc) for pc in b["members"]):
                continue
            if any(lo <= pc <= hi for pc in b["members"]
                   for lo, hi in skip_ranges):
                continue
            kept.append(b)
        filtered.append((header, keyname, layout, kept, is_rom))

    # Hot selection per key.  --hot-by overrides --hot per key; a key with
    # neither is translated whole.  The target is the ops of the blocks that
    # remain after --skip and the interpreter-owned PCs, so a skipped block
    # does not inflate a key's percentage (the loader copy would otherwise
    # make every rom --hot choose all of the remaining resident code).
    selected = []
    for header, keyname, layout, blocks, is_rom in filtered:
        if header == 0xFFFF:
            name = "rom"
        else:
            name = "%04x" % header
        total = sum(b["ops"] for b in blocks)
        pct = hot_by.get(name, args.hot)
        if pct is not None:
            blocks = select_hot(blocks, total, pct)
        if drop_ranges:
            blocks = [b for b in blocks
                      if not any(lo <= pc <= hi
                                 for pc in b["members"]
                                 for lo, hi in drop_ranges)]
        if args.min_instructions > 1:
            blocks = [b for b in blocks
                      if len(b["members"]) >= args.min_instructions]
        selected.append((header, keyname, layout, blocks, is_rom))

    # Assign global block indices: ROM first, then IRAM keys.  The lookup is
    # a switch on the loaded overlay and PC; the table is in that same order.
    table = []
    maps = []
    for header, keyname, layout, blocks, is_rom in selected:
        first = len(table)
        for b in blocks:
            table.append((keyname, b))
        maps.append((header, keyname, blocks, first, is_rom))

    helpers = set()
    functions = []
    for header, keyname, layout, blocks, is_rom in selected:
        for b in blocks:
            functions.append(gen_function(keyname, b, layout, not is_rom,
                                          helpers))

    out_c = []
    out_c.append("/* Generated by tools/svp/svp2c.py from the user's ROM.")
    out_c.append(" * ROM-derived build output: never commit this file. */")
    out_c.append('#include "svp_xlat.h"')
    out_c.append("")
    if helpers:
        out_c.append("#if defined(__GNUC__)")
        out_c.append("#define XLAT_NOINLINE __attribute__((noinline))")
        out_c.append("#else")
        out_c.append("#define XLAT_NOINLINE")
        out_c.append("#endif")
        out_c.append("")
        for name in HELPER_ORDER:
            if name in helpers:
                out_c.append(HELPER_DEFS[name])
    for fn in functions:
        out_c.append(fn)
        out_c.append("")

    if table:
        # Successors: a block of the same key for an IRAM PC, a ROM block
        # for a ROM PC.  A ROM block has no IRAM successor: which overlay is
        # loaded is not known at build time.
        index = {}
        rom_index = {}
        layouts = {}
        for header, keyname, layout, blocks, is_rom in selected:
            layouts[keyname] = (layout, is_rom)
        for i, (keyname, b) in enumerate(table):
            index[(keyname, b["start"])] = i
            if layouts[keyname][1]:
                rom_index[b["start"]] = i

        def succ_ref(keyname, pc):
            if pc is None:
                return "NULL"
            if pc >= 0x400:
                i = rom_index.get(pc)
            elif layouts[keyname][1]:
                i = None
            else:
                i = index.get((keyname, pc))
            return "NULL" if i is None else "&xlat_blocks[%uu]" % i

        out_c.append("static const svp_xlat_block_t xlat_blocks[%u] = {"
                     % len(table))
        for keyname, b in table:
            s0, s1 = block_successors(b, layouts[keyname][0])
            out_c.append("    { 0x%04xu, %uu, xlat_%s_%04x, { %s, %s } },"
                         % (b["start"], len(b["members"]), keyname,
                            b["start"], succ_ref(keyname, s0),
                            succ_ref(keyname, s1)))
        out_c.append("};")
        out_c.append("")

    rom_first = 0
    rom_count = 0
    for header, keyname, blocks, first, is_rom in maps:
        if is_rom:
            rom_first = first
            rom_count = len(blocks)

    if rom_count > 0:
        out_c.append("static const svp_xlat_block_t *xlat_rom(uint16_t pc)")
        out_c.append("{")
        out_c.append("    unsigned lo = 0u, hi = %uu;" % rom_count)
        out_c.append("    while (lo < hi) {")
        out_c.append("        unsigned mid = lo + (hi - lo) / 2u;")
        out_c.append("        if (xlat_blocks[%uu + mid].pc < pc)"
                     % rom_first)
        out_c.append("            lo = mid + 1u;")
        out_c.append("        else")
        out_c.append("            hi = mid;")
        out_c.append("    }")
        out_c.append("    if (lo < %uu && xlat_blocks[%uu + lo].pc == pc)"
                     % (rom_count, rom_first))
        out_c.append("        return &xlat_blocks[%uu + lo];" % rom_first)
        out_c.append("    return NULL;")
        out_c.append("}")
        out_c.append("")

    if args.lookup == "map":
        for header, keyname, blocks, first, is_rom in maps:
            if is_rom or not blocks:
                continue
            out_c.append("static const uint16_t xlat_map_%s[1024] = {"
                         % keyname)
            for i, b in enumerate(blocks):
                out_c.append("    [0x%04xu] = %uu," % (b["start"],
                                                       first + i + 1))
            out_c.append("};")
            out_c.append("")

    out_c.append("static const svp_xlat_block_t *xlat_lookup(")
    out_c.append("    const svp_xlat_t *x, uint16_t header, uint16_t pc)")
    out_c.append("{")
    out_c.append("    (void)x;")
    if rom_count > 0:
        out_c.append("    if (pc >= 0x400u)")
        out_c.append("        return xlat_rom(pc);")
    else:
        out_c.append("    if (pc >= 0x400u)")
        out_c.append("        return NULL;")
    if table:
        out_c.append("    switch (header) {")
        for header, keyname, blocks, first, is_rom in maps:
            if is_rom or not blocks:
                continue
            out_c.append("    case 0x%04xu:" % header)
            if args.lookup == "map":
                out_c.append("    {")
                out_c.append("        uint16_t i = xlat_map_%s[pc];" % keyname)
                out_c.append("        return i ? &xlat_blocks[i - 1u] : NULL;")
                out_c.append("    }")
            else:
                out_c.append("        switch (pc) {")
                for i, b in enumerate(blocks):
                    out_c.append("        case 0x%04xu: "
                                 "return &xlat_blocks[%uu];"
                                 % (b["start"], first + i))
                out_c.append("        default: return NULL;")
                out_c.append("        }")
        out_c.append("    default:")
        out_c.append("        return NULL;")
        out_c.append("    }")
    else:
        out_c.append("    (void)header;")
        out_c.append("    (void)pc;")
        out_c.append("    return NULL;")
    out_c.append("}")
    out_c.append("")
    out_c.append("const svp_xlat_t svp_xlat = { xlat_lookup };")
    out_c.append("")

    out_h = []
    out_h.append("/* Generated by tools/svp/svp2c.py; ROM-derived build output. */")
    out_h.append("#ifndef SVP_XLAT_H")
    out_h.append("#define SVP_XLAT_H")
    out_h.append("")
    out_h.append('#include "svp_dsp.h"')
    out_h.append("")
    out_h.append("extern const svp_xlat_t svp_xlat;")
    out_h.append("")
    out_h.append("#endif")
    out_h.append("")

    with open(os.path.join(args.outdir, "svp_xlat.c"), "w") as f:
        f.write("\n".join(out_c))
    with open(os.path.join(args.outdir, "svp_xlat.h"), "w") as f:
        f.write("\n".join(out_h))

    total_ops = sum(len(b["members"]) for _keyname, b in table)
    hot_desc = []
    if args.hot is not None:
        hot_desc.append("hot %d%%" % args.hot)
    if hot_by:
        hot_desc.append("hot-by " + ",".join(
            "%s=%d%%" % (k, v) for k, v in sorted(hot_by.items())))
    if skip_ranges:
        hot_desc.append("skip " + ",".join(
            "%04x-%04x" % (lo, hi) for lo, hi in skip_ranges))
    print("svp2c: %d blocks, %d instructions%s"
          % (len(table), total_ops,
             " (" + ", ".join(hot_desc) + ")" if hot_desc else ""))


if __name__ == "__main__":
    main()
