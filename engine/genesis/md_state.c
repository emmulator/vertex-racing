/*
 * md_state.c - save and load the machine at a frame boundary.
 *
 * The state is a fixed-layout little-endian byte stream, written field by
 * field so the PC (64-bit pointers) and the RP2350 (32-bit pointers) agree
 * byte for byte.  Pointer fields (ROM, DRAM, callbacks, the clock hook) are
 * not saved: md_init()/md_init_mem() establishes them and md_load_state()
 * leaves them alone.  The overlay-skip mask and the host timing counters are
 * host configuration, not machine state, and are not saved either; the
 * caller sets md_set_svp_skip() after a load (md.h documents this).
 *
 * Layout (all integers little-endian):
 *   header   "VRST", u32 version (2), u32 FNV-1a-32 of the ROM bytes,
 *            u32 layout word (see below)
 *   md       every non-pointer scalar/array of md_t (rom_bytes, counters,
 *            controller latches, VDP registers, unknown-address log)
 *   svp      every non-pointer DSP field (registers, RAM0/RAM1/IRAM, PMAC,
 *            PM state, overlay bookkeeping, op count)
 *   packets  the polygon collector: two scene buffers (17 bytes per polygon:
 *            u8 vertex count, 4 x i16 x, 4 x i16 y), counts and parse state
 *   RAM      65,536 bytes of 68000 work RAM
 *   ZRAM     8,192 bytes of Z80 RAM
 *   DRAM     65,536 words (16 bits) shared with the SVP
 *   68000    SR, D0-D7, A0-A7, USP, ISP, MSP, PC, VBR, SFC, DFC, PPC, IR
 *            through m68k_get_reg/m68k_set_reg, then Musashi's `stopped`
 *            mask and `int_level` (`virq` line) from m68kcpu.h
 *
 * Size: 16 + 212 + 3,191 + 13,087 + 65,536 + 8,192 + 131,072 + 112 = 221,418.
 */
#include "md.h"

#include <stdint.h>
#include <string.h>

#include "m68k.h"
#include "m68kcpu.h"

#define MD_STATE_MAGIC0 'V'
#define MD_STATE_MAGIC1 'R'
#define MD_STATE_MAGIC2 'S'
#define MD_STATE_MAGIC3 'T'
#define MD_STATE_VERSION 2u

/* Bump this when the meaning of a saved field changes without its byte
 * count changing (units, encoding, a new field reusing a reserved value).
 * The layout word below also covers every size that changes the stream. */
#define MD_STATE_LAYOUT_REV 1u

/* Byte counts of each section (see the layout above). */
#define MD_STATE_HEADER      16u
#define MD_STATE_MD_SCALARS  212u
#define MD_STATE_UNKNOWN     32u
#define MD_STATE_SVP        3191u
/* 17 serialized bytes per polygon, two scene buffers, then the collector's
 * counts and parse state (8 + 4 + 16 + 2 + 1 = 31 bytes). */
#define MD_STATE_PACKETS \
    (2u * SVP_PACKET_MAX_POLYS * 17u + 31u)
#define MD_STATE_RAM        MD_RAM_BYTES
#define MD_STATE_ZRAM       MD_ZRAM_BYTES
#define MD_STATE_DRAM       (MD_DRAM_WORDS * 2u)
#define MD_STATE_M68K        (26u * 4u + 8u)
#define MD_STATE_TOTAL \
    (MD_STATE_HEADER + MD_STATE_MD_SCALARS + MD_STATE_SVP + \
     MD_STATE_PACKETS + MD_STATE_RAM + MD_STATE_ZRAM + MD_STATE_DRAM + \
     MD_STATE_M68K)

/* 26 registers: SR, D0-D7, A0-A6, A7, USP, ISP, MSP, PC, VBR, SFC, DFC,
 * PPC, IR.  SR goes first so the S/M flags are in place before the stack
 * pointer registers are written. */
static const m68k_register_t s_regs[26] = {
    M68K_REG_SR,
    M68K_REG_D0, M68K_REG_D1, M68K_REG_D2, M68K_REG_D3,
    M68K_REG_D4, M68K_REG_D5, M68K_REG_D6, M68K_REG_D7,
    M68K_REG_A0, M68K_REG_A1, M68K_REG_A2, M68K_REG_A3,
    M68K_REG_A4, M68K_REG_A5, M68K_REG_A6, M68K_REG_A7,
    M68K_REG_USP, M68K_REG_ISP, M68K_REG_MSP,
    M68K_REG_PC,
    M68K_REG_VBR, M68K_REG_SFC, M68K_REG_DFC,
    M68K_REG_PPC, M68K_REG_IR
};

/* FNV-1a-32, the ROM identity in the file header. */
static uint32_t rom_hash(const uint8_t *p, uint32_t n)
{
    uint32_t h = 2166136261u;

    while (n-- != 0u) {
        h ^= *p++;
        h *= 16777619u;
    }
    return h;
}

/* The layout word: FNV-1a-32 over the manual revision and every constant
 * that decides the saved stream's size or its field meanings.  A build with
 * a different packet/IRAM/RAM size, or a bumped revision, writes and accepts
 * a different word, so an old file is refused instead of being misread. */
static uint32_t state_layout(void)
{
    uint32_t h = 2166136261u;

#define LAYOUT_MIX(v) (h = (h ^ (uint32_t)(v)) * 16777619u)
    LAYOUT_MIX(MD_STATE_LAYOUT_REV);
    LAYOUT_MIX(SVP_PACKET_MAX_POLYS);
    LAYOUT_MIX(SVP_DSP_IRAM_WORDS);
    LAYOUT_MIX(SVP_DSP_RAM_WORDS);
    LAYOUT_MIX(MD_RAM_BYTES);
    LAYOUT_MIX(MD_ZRAM_BYTES);
    LAYOUT_MIX(MD_DRAM_WORDS);
    LAYOUT_MIX(MD_STATE_MD_SCALARS);
    LAYOUT_MIX(MD_STATE_SVP);
    LAYOUT_MIX(MD_STATE_PACKETS);
    LAYOUT_MIX(MD_STATE_M68K);
    LAYOUT_MIX(MD_STATE_TOTAL);
#undef LAYOUT_MIX
    return h;
}

/* ------------------------------------------------------------------ */
/* writer                                                             */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t *p;
    uint32_t off;
} sw_t;

static void sw8(sw_t *w, uint8_t v)
{
    w->p[w->off++] = v;
}

static void sw16(sw_t *w, uint16_t v)
{
    sw8(w, (uint8_t)(v & 0xFFu));
    sw8(w, (uint8_t)(v >> 8));
}

static void sw32(sw_t *w, uint32_t v)
{
    sw8(w, (uint8_t)(v & 0xFFu));
    sw8(w, (uint8_t)((v >> 8) & 0xFFu));
    sw8(w, (uint8_t)((v >> 16) & 0xFFu));
    sw8(w, (uint8_t)((v >> 24) & 0xFFu));
}

static void swblob(sw_t *w, const uint8_t *p, uint32_t n)
{
    uint32_t i;

    for (i = 0; i < n; i++)
        sw8(w, p[i]);
}

static void sw16s(sw_t *w, const uint16_t *p, uint32_t n)
{
    uint32_t i;

    for (i = 0; i < n; i++)
        sw16(w, p[i]);
}

/* ------------------------------------------------------------------ */
/* reader                                                             */
/* ------------------------------------------------------------------ */

typedef struct {
    const uint8_t *p;
    uint32_t off;
} sr_t;

static uint8_t sr8(sr_t *r)
{
    return r->p[r->off++];
}

static uint16_t sr16(sr_t *r)
{
    uint16_t v = (uint16_t)sr8(r);

    v = (uint16_t)(v | (uint16_t)((uint16_t)sr8(r) << 8));
    return v;
}

static uint32_t sr32(sr_t *r)
{
    uint32_t v = (uint32_t)sr8(r);

    v |= (uint32_t)sr8(r) << 8;
    v |= (uint32_t)sr8(r) << 16;
    v |= (uint32_t)sr8(r) << 24;
    return v;
}

static void srblob(sr_t *r, uint8_t *p, uint32_t n)
{
    uint32_t i;

    for (i = 0; i < n; i++)
        p[i] = sr8(r);
}

static void sr16s(sr_t *r, uint16_t *p, uint32_t n)
{
    uint32_t i;

    for (i = 0; i < n; i++)
        p[i] = sr16(r);
}

/* ------------------------------------------------------------------ */
/* public API                                                         */
/* ------------------------------------------------------------------ */

uint32_t md_state_size(void)
{
    return MD_STATE_TOTAL;
}

void md_save_state(const md_t *m, uint8_t *out)
{
    sw_t w = { out, 0 };
    uint32_t i;
    uint32_t j;
    uint32_t k;

    /* Task 108: a virtual framebuffer clear must look like real zeros in the
     * saved stream, so materialize both ranges before serializing DRAM. */
    md_fbskip_flush(m);

    sw8(&w, MD_STATE_MAGIC0);
    sw8(&w, MD_STATE_MAGIC1);
    sw8(&w, MD_STATE_MAGIC2);
    sw8(&w, MD_STATE_MAGIC3);
    sw32(&w, MD_STATE_VERSION);
    sw32(&w, rom_hash(m->rom, m->rom_bytes));
    sw32(&w, state_layout());

    /* md_t scalars, in declaration order. */
    sw32(&w, m->rom_bytes);
    sw32(&w, m->scenes);
    sw32(&w, m->scenes_done);
    sw32(&w, m->frames);
    sw32(&w, m->line);
    sw8(&w, m->pad);
    sw8(&w, m->port1_ctrl);
    sw8(&w, m->port2_ctrl);
    sw8(&w, m->port3_ctrl);
    sw8(&w, m->port1_dir);
    sw8(&w, m->port2_dir);
    sw8(&w, m->port3_dir);
    sw8(&w, m->pad_pulse[0]);
    sw8(&w, m->pad_pulse[1]);
    sw32(&w, m->pad_last_fall[0]);
    sw32(&w, m->pad_last_fall[1]);
    sw32(&w, m->cpu_cycles);
    swblob(&w, m->vdp_regs, sizeof(m->vdp_regs));
    sw8(&w, m->vdp_latch);
    sw8(&w, m->vdp_latch_hi);
    sw8(&w, m->hint_enabled);
    sw8(&w, m->vblank);
    sw8(&w, m->vint_pending);
    sw8(&w, m->hint_pending);
    sw8(&w, m->svp_paused);
    for (i = 0; i < MD_STATE_UNKNOWN; i++)
        sw32(&w, i < sizeof(m->unknown) / sizeof(m->unknown[0])
                     ? m->unknown[i] : 0u);
    sw32(&w, m->unknown_count);

    /* svp_dsp_t, minus pointers and skip/timing-measurement internals. */
    sw16(&w, m->svp.x);
    sw16(&w, m->svp.y);
    sw32(&w, m->svp.a);
    sw16(&w, m->svp.st);
    sw16(&w, m->svp.stack_ptr);
    sw16s(&w, m->svp.stack, 6u);
    sw16(&w, m->svp.pc);
    sw32(&w, m->svp.p);
    swblob(&w, m->svp.r, sizeof(m->svp.r));
    sw16s(&w, m->svp.ram0, SVP_DSP_RAM_WORDS);
    sw16s(&w, m->svp.ram1, SVP_DSP_RAM_WORDS);
    sw16s(&w, m->svp.iram, SVP_DSP_IRAM_WORDS);
    for (i = 0; i < 5u; i++)
        sw32(&w, m->svp.pmac_read[i]);
    for (i = 0; i < 5u; i++)
        sw32(&w, m->svp.pmac_write[i]);
    for (i = 0; i < 5u; i++)
        sw16(&w, m->svp.pm_raw[i]);
    sw16(&w, m->svp.gr13);
    sw32(&w, m->svp.pmc);
    sw16(&w, m->svp.pmc_phase);
    sw16(&w, m->svp.xst);
    sw16(&w, m->svp.al);
    sw16(&w, m->svp.wait_state);
    sw8(&w, m->svp.halted);
    sw32(&w, m->svp.op_count);
    sw16(&w, m->svp.loaded_overlay);
    sw16(&w, m->svp.last_pc);
    sw32(&w, m->svp.stall_ops);
    sw32(&w, m->svp.skipped_ops);

    /* Polygon packets: two buffers, 17 serialized bytes per polygon. */
    for (i = 0; i < 2u; i++) {
        for (j = 0; j < SVP_PACKET_MAX_POLYS; j++) {
            const md_poly_t *p = &m->packets.scene[i][j];

            sw8(&w, p->n);
            for (k = 0; k < 4u; k++)
                sw16(&w, (uint16_t)p->x[k]);
            for (k = 0; k < 4u; k++)
                sw16(&w, (uint16_t)p->y[k]);
        }
    }
    sw32(&w, m->packets.count[0]);
    sw32(&w, m->packets.count[1]);
    sw8(&w, m->packets.active);
    sw8(&w, m->packets.last);
    sw8(&w, m->packets.have_last);
    sw8(&w, m->packets.started);
    sw16s(&w, m->packets.words, 8u);
    sw16(&w, m->packets.next_pc);
    sw8(&w, m->packets.nwords);

    /* Memory. */
    swblob(&w, m->ram, MD_RAM_BYTES);
    swblob(&w, m->zram, MD_ZRAM_BYTES);
    sw16s(&w, m->dram, MD_DRAM_WORDS);

    /* 68000 registers and the two Musashi internals a frame boundary needs. */
    for (i = 0; i < sizeof(s_regs) / sizeof(s_regs[0]); i++)
        sw32(&w, m68k_get_reg(NULL, s_regs[i]));
    sw32(&w, (uint32_t)m68ki_cpu.stopped);
    sw32(&w, (uint32_t)m68ki_cpu.int_level);
}

int md_load_state(md_t *m, const uint8_t *in, uint32_t n)
{
    sr_t r;
    uint32_t i;
    uint32_t j;
    uint32_t k;
    uint32_t hash;
    uint32_t layout;
    uint32_t regs[26];
    uint32_t stopped;
    uint32_t int_level;

    if (!m || !in || n != MD_STATE_TOTAL)
        return -1;
    r.p = in;
    r.off = 0;
    if (sr8(&r) != MD_STATE_MAGIC0 || sr8(&r) != MD_STATE_MAGIC1 ||
        sr8(&r) != MD_STATE_MAGIC2 || sr8(&r) != MD_STATE_MAGIC3)
        return -1;
    if (sr32(&r) != MD_STATE_VERSION)
        return -1;
    hash = sr32(&r);
    layout = sr32(&r);
    if (layout != state_layout())
        return -1;
    if (!m->rom || hash != rom_hash(m->rom, m->rom_bytes))
        return -2;

    if (sr32(&r) != m->rom_bytes)
        return -2;

    /* Task 108: drop any virtual framebuffer zeros before the saved DRAM
     * replaces it; the file already holds the materialized zeros. */
    md_fbskip_flush(m);

    /* md_t scalars. */
    m->scenes = sr32(&r);
    m->scenes_done = sr32(&r);
    m->frames = sr32(&r);
    m->line = sr32(&r);
    m->pad = sr8(&r);
    m->port1_ctrl = sr8(&r);
    m->port2_ctrl = sr8(&r);
    m->port3_ctrl = sr8(&r);
    m->port1_dir = sr8(&r);
    m->port2_dir = sr8(&r);
    m->port3_dir = sr8(&r);
    m->pad_pulse[0] = sr8(&r);
    m->pad_pulse[1] = sr8(&r);
    m->pad_last_fall[0] = sr32(&r);
    m->pad_last_fall[1] = sr32(&r);
    m->cpu_cycles = sr32(&r);
    srblob(&r, m->vdp_regs, sizeof(m->vdp_regs));
    m->vdp_latch = sr8(&r);
    m->vdp_latch_hi = sr8(&r);
    m->hint_enabled = sr8(&r);
    m->vblank = sr8(&r);
    m->vint_pending = sr8(&r);
    m->hint_pending = sr8(&r);
    m->svp_paused = sr8(&r);
    for (i = 0; i < MD_STATE_UNKNOWN; i++) {
        uint32_t v = sr32(&r);

        if (i < sizeof(m->unknown) / sizeof(m->unknown[0]))
            m->unknown[i] = v;
    }
    m->unknown_count = sr32(&r);

    /* svp_dsp_t. */
    m->svp.x = sr16(&r);
    m->svp.y = sr16(&r);
    m->svp.a = sr32(&r);
    m->svp.st = sr16(&r);
    m->svp.stack_ptr = sr16(&r);
    sr16s(&r, m->svp.stack, 6u);
    m->svp.pc = sr16(&r);
    m->svp.p = sr32(&r);
    srblob(&r, m->svp.r, sizeof(m->svp.r));
    sr16s(&r, m->svp.ram0, SVP_DSP_RAM_WORDS);
    sr16s(&r, m->svp.ram1, SVP_DSP_RAM_WORDS);
    sr16s(&r, m->svp.iram, SVP_DSP_IRAM_WORDS);
    for (i = 0; i < 5u; i++)
        m->svp.pmac_read[i] = sr32(&r);
    for (i = 0; i < 5u; i++)
        m->svp.pmac_write[i] = sr32(&r);
    for (i = 0; i < 5u; i++)
        m->svp.pm_raw[i] = sr16(&r);
    m->svp.gr13 = sr16(&r);
    m->svp.pmc = sr32(&r);
    m->svp.pmc_phase = sr16(&r);
    m->svp.xst = sr16(&r);
    m->svp.al = sr16(&r);
    m->svp.wait_state = sr16(&r);
    m->svp.halted = sr8(&r);
    m->svp.op_count = sr32(&r);
    m->svp.loaded_overlay = sr16(&r);
    m->svp.last_pc = sr16(&r);
    m->svp.stall_ops = sr32(&r);
    m->svp.skipped_ops = sr32(&r);
    /* Skip is the caller's to set (md_set_svp_skip); nothing may carry over. */
    m->svp_skip = 0;
    m->svp.skip_mask = 0;
    m->svp.skip_pending = 0;

    /* Polygon packets. */
    for (i = 0; i < 2u; i++) {
        for (j = 0; j < SVP_PACKET_MAX_POLYS; j++) {
            md_poly_t *p = &m->packets.scene[i][j];

            p->n = sr8(&r);
            for (k = 0; k < 4u; k++)
                p->x[k] = (int16_t)sr16(&r);
            for (k = 0; k < 4u; k++)
                p->y[k] = (int16_t)sr16(&r);
        }
    }
    m->packets.count[0] = sr32(&r);
    m->packets.count[1] = sr32(&r);
    m->packets.active = sr8(&r);
    m->packets.last = sr8(&r);
    m->packets.have_last = sr8(&r);
    m->packets.started = sr8(&r);
    sr16s(&r, m->packets.words, 8u);
    m->packets.next_pc = sr16(&r);
    m->packets.nwords = sr8(&r);

    /* Memory. */
    srblob(&r, m->ram, MD_RAM_BYTES);
    srblob(&r, m->zram, MD_ZRAM_BYTES);
    sr16s(&r, m->dram, MD_DRAM_WORDS);

    /* 68000 registers. */
    for (i = 0; i < sizeof(s_regs) / sizeof(s_regs[0]); i++)
        regs[i] = sr32(&r);
    stopped = sr32(&r);
    int_level = sr32(&r);

    m68k_set_reg(M68K_REG_SR, regs[0]);
    for (i = 1; i <= 15u; i++) /* D0-D7, A0-A6 */
        m68k_set_reg(s_regs[i], regs[i]);
    m68k_set_reg(M68K_REG_A7, regs[16]);
    m68k_set_reg(M68K_REG_USP, regs[17]);
    m68k_set_reg(M68K_REG_ISP, regs[18]);
    m68k_set_reg(M68K_REG_MSP, regs[19]);
    m68k_set_reg(M68K_REG_PC, regs[20]);
    m68k_set_reg(M68K_REG_VBR, regs[21]);
    m68k_set_reg(M68K_REG_SFC, regs[22]);
    m68k_set_reg(M68K_REG_DFC, regs[23]);
    m68k_set_reg(M68K_REG_PPC, regs[24]);
    m68k_set_reg(M68K_REG_IR, regs[25]);
    m68ki_cpu.stopped = stopped;
    m68ki_cpu.int_level = int_level;

    return 0;
}
