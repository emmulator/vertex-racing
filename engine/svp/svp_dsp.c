/*
 * svp_dsp.c - our SSP1601 (SVP DSP) interpreter.
 *
 * Instruction set, memory map and external-register behavior come from
 * local/svp/ref/svpdoc.txt by Grazvydas Ignotas (notaz, 2008), with Tasco
 * Deluxe credited there for the pioneering register/SVP work.  The direct
 * "ld A, RAM word" form, the PMC/PMAC sequencing and the tight-loop wait
 * behavior were settled against the per-scene recordings.
 *
 * Plain C11, no allocation and no OS calls.
 */
#include "svp_dsp.h"

#include <string.h>

/* Status bits used by the game code (svpdoc section 2.1.5). */
#define ST_Z 0x2000u
#define ST_N 0x8000u

#define PM_COUNT 5

/* Keep the classifier out of line: it is called for ROM fetches, IRAM writes
 * and state loads, and inlining it into all three sites costs more SRAM than
 * the calls do. */
#if defined(__GNUC__)
#define SVP_NOINLINE __attribute__((noinline))
#else
#define SVP_NOINLINE
#endif

/*
 * Decoded instruction kinds.  iram_kind stores one byte per IRAM word, so the
 * hot loop can dispatch without re-running the opcode classifier.  The
 * classifier is a packed 5-bit table keyed by the high byte of the
 * instruction word; word 0x0065 (ret) shares high byte 0x00 with ld d,s and
 * is resolved separately.  Operands stay in the original opcode word and are
 * extracted in exec_decoded, keeping the IRAM table at one byte per word.
 * Bit 5 of the kind byte marks the ROM PCs of the two fast-forward wait loops,
 * so the game's hot loop can test one bit when it decodes a ROM word instead
 * of scanning PC ranges on every op; exec_decoded masks it off.
 */
enum {
    DK_NOP = 0,
    DK_MLA,
    DK_MOD,
    DK_LD_D_PROG,
    DK_CALL_BRA,
    DK_RET,
    DK_LD_D_S,
    DK_LD_D_S_BLIND_READ,
    DK_LD_D_S_BLIND_WRITE,
    DK_LD_D_S_PMC_RESET,
    DK_LD_D_RI,
    DK_LD_RI_S,
    DK_LD_A_RAM,
    DK_LDI_D_IMM,
    DK_LD_D_II,
    DK_LDI_RI_IMM,
    DK_LD_RAM_A,
    DK_LD_D_R,
    DK_LD_R_S,
    DK_LDI_R_SIMM,
    DK_ALU_REG,
    DK_ALU_RI,
    DK_ALU_RAM,
    DK_ALU_IMM,
    DK_ALU_II,
    DK_ALU_R,
    DK_ALU_SIMM
};

#define DK_FF 0x20u

/* Fast-forward wait-loop PC ranges (task 39). */
#define FF0_LO 0x0425u
#define FF0_HI 0x0438u
/* The reset wait: ROM words 0x400-0x402 read the status word (PM0), test
 * bit 1 and loop while it is clear.  A read clears nothing while the bit is
 * clear, so every iteration leaves the same A and flags. */
#define FFB_LO 0x0400u
#define FFB_LEN 3u
#define FF1_LO 0x2789u
#define FF1_HI 0x278cu

/* Five bits per high-byte entry, packed to keep the RP2350 SRAM budget.
 * High byte 0x00 is handled separately because ret (0x0065) shares it with
 * the ld d,s group. */
static const uint8_t decode_by_hi[161] = {
    0x06, 0x28, 0xb5, 0x16, 0x63, 0x0d, 0x38, 0xf7, 0x1e, 0x84, 0x00, 0xc4, 0x28, 0x25, 0x00, 0x73,
    0xce, 0x39, 0xe7, 0x9c, 0x14, 0xd4, 0x0a, 0x80, 0xb5, 0x17, 0x60, 0x0c, 0x00, 0x00, 0x00, 0xe4,
    0x0c, 0x00, 0x08, 0x1a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x84, 0x0c, 0x40,
    0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x14, 0xd4, 0x0a, 0x80,
    0xb5, 0x17, 0x60, 0x0c, 0x00, 0x00, 0x00, 0xe4, 0x0c, 0x00, 0x00, 0x1a, 0x00, 0x00, 0x00, 0x00,
    0x14, 0xd4, 0x0a, 0x80, 0xb5, 0x17, 0x60, 0x0c, 0x00, 0x00, 0x42, 0x08, 0x21, 0x84, 0x08, 0x1a,
    0x00, 0x00, 0x00, 0x00, 0x14, 0xd4, 0x0a, 0x80, 0xb5, 0x17, 0x60, 0x0c, 0x00, 0x00, 0x00, 0xe4,
    0x0c, 0x00, 0x08, 0x1a, 0x00, 0x00, 0x00, 0x00, 0x14, 0xd4, 0x0a, 0x80, 0xb5, 0x17, 0x60, 0x0c,
    0x00, 0x00, 0x00, 0xe4, 0x0c, 0x00, 0x00, 0x1a, 0x00, 0x00, 0x00, 0x00, 0x14, 0xd4, 0x0a, 0x80,
    0xb5, 0x17, 0x60, 0x0c, 0x00, 0x00, 0x00, 0xe4, 0x0c, 0x00, 0x00, 0x1a, 0x00, 0x00, 0x00, 0x00,
    0x00
};

static inline uint8_t table_get(const uint8_t *table, unsigned index)
{
    unsigned bit = index * 5u;
    unsigned idx = bit >> 3;

    return (uint8_t)(((uint16_t)table[idx] |
                      ((uint16_t)table[idx + 1] << 8)) >>
                     (bit & 7u)) & 0x1fu;
}

/* Classify one program word exactly as the interpreter's branch tests did. */
static SVP_NOINLINE uint8_t decode_kind(uint16_t op)
{
    if ((op >> 8) == 0) {
        unsigned dst = (op >> 4) & 0xfu;
        unsigned src = op & 0xfu;

        if (op == 0x0065u)
            return DK_RET;
        if (dst == 0 && src >= 8 && src <= 12)
            return DK_LD_D_S_BLIND_READ;
        if (src == 0 && dst >= 8 && dst <= 12)
            return DK_LD_D_S_BLIND_WRITE;
        if (dst == 0 && src == 15)
            return DK_LD_D_S_PMC_RESET;
        return DK_LD_D_S;
    }
    return table_get(decode_by_hi, op >> 8);
}

/* 1: a translated block hands over to its known successor without the
 * lookup (task 110); 0: one lookup per block, as before. */
#ifndef SVP_XLAT_CHAIN
#define SVP_XLAT_CHAIN 1
#endif

#ifdef SVP_PROFILE
/*
 * Task 75: exclusive time categories, measured with the Cortex-M33 DWT cycle
 * counter.  Only one category is current; every switch charges the elapsed
 * cycles to the category being left, so the categories add up to `tot`.
 * Nested helpers save and restore the previous category, so a PM read that
 * reaches DRAM charges only the DRAM word access to `dram`.
 */
#define SVP_DWT_CTRL   (*(volatile uint32_t *)(uintptr_t)0xE0001000u)
#define SVP_DWT_CYCCNT (*(volatile uint32_t *)(uintptr_t)0xE0001004u)
#define SVP_DEMCR      (*(volatile uint32_t *)(uintptr_t)0xE000EDFCu)

static uint32_t s_pf_cyc[SVP_PROF_N];
static uint32_t s_pf_tot;
static uint32_t s_pf_calls;
static uint32_t s_pf_blk;
static uint32_t s_pf_bref;
static uint32_t s_pf_iops;
static uint32_t s_pf_pmr;
static uint32_t s_pf_pmw;
static uint32_t s_pf_dr;
static uint32_t s_pf_dw;
static uint32_t s_pf_sw;
static uint32_t s_pf_last;
static uint32_t s_pf_switch_cost;
static uint8_t s_pf_cat;
static uint8_t s_pf_active;
static uint8_t s_pf_ready;

static inline uint32_t pf_now(void)
{
    return SVP_DWT_CYCCNT;
}

static inline void pf_switch(uint8_t cat)
{
    uint32_t now = pf_now();

    s_pf_cyc[s_pf_cat] += now - s_pf_last;
    s_pf_last = now;
    s_pf_cat = cat;
    s_pf_sw++;
}

/* One calibration at start-up: 256 switches in a loop.  The loop's own
 * increment and compare are inside the figure, so it is a slight upper
 * bound. */
static uint32_t pf_measure_switch_cost(void)
{
    uint32_t t0, t1, i;

    t0 = pf_now();
    for (i = 0; i < 256u; i++)
        pf_switch((uint8_t)(i & 1u));
    t1 = pf_now();
    return (t1 - t0) / 256u;
}

static void pf_init(void)
{
    if (s_pf_ready)
        return;
    /* DEMCR.TRCENA and DWT_CTRL.CYCCNTENA. */
    SVP_DEMCR |= 1u << 24;
    SVP_DWT_CTRL |= 1u;
    s_pf_cat = SVP_PROF_DISP;
    s_pf_last = pf_now();
    s_pf_switch_cost = pf_measure_switch_cost();
    memset(s_pf_cyc, 0, sizeof(s_pf_cyc));
    s_pf_sw = 0;
    s_pf_cat = SVP_PROF_DISP;
    s_pf_last = pf_now();
    s_pf_active = 0;
    s_pf_ready = 1;
}

/* Save the current category, switch to `cat`; pf_leave restores. */
static inline uint8_t pf_enter(uint8_t cat)
{
    uint8_t prev = s_pf_cat;

    if (s_pf_active)
        pf_switch(cat);
    return prev;
}

static inline void pf_leave(uint8_t prev)
{
    if (s_pf_active)
        pf_switch(prev);
}

static uint32_t pf_run_begin(void)
{
    uint32_t t;

    pf_init();
    t = pf_now();
    s_pf_last = t;
    s_pf_cat = SVP_PROF_DISP;
    s_pf_active = 1;
    s_pf_calls++;
    return t;
}

static void pf_run_end(uint32_t start)
{
    uint32_t now = pf_now();

    s_pf_cyc[s_pf_cat] += now - s_pf_last;
    s_pf_tot += now - start;
    s_pf_active = 0;
    s_pf_last = now;
}

void svp_profile_reset(void)
{
    pf_init();
    memset(s_pf_cyc, 0, sizeof(s_pf_cyc));
    s_pf_tot = 0;
    s_pf_calls = 0;
    s_pf_blk = 0;
    s_pf_bref = 0;
    s_pf_iops = 0;
    s_pf_pmr = 0;
    s_pf_pmw = 0;
    s_pf_dr = 0;
    s_pf_dw = 0;
    s_pf_sw = 0;
    s_pf_active = 0;
    s_pf_cat = SVP_PROF_DISP;
    s_pf_last = pf_now();
}

void svp_profile_get(svp_profile_t *out)
{
    unsigned i;

    out->tot_cyc = s_pf_tot;
    for (i = 0; i < SVP_PROF_N; i++)
        out->cat_cyc[i] = s_pf_cyc[i];
    out->calls = s_pf_calls;
    out->blk = s_pf_blk;
    out->bref = s_pf_bref;
    out->iops = s_pf_iops;
    out->pmr = s_pf_pmr;
    out->pmw = s_pf_pmw;
    out->dr = s_pf_dr;
    out->dw = s_pf_dw;
    out->sw = s_pf_sw;
    out->switch_cost = s_pf_switch_cost;
}
#endif

static uint16_t prog_read(svp_dsp_t *d, uint16_t addr, int fetch)
{
#ifdef SVP_PROFILE
    uint8_t pf_prev = pf_enter(SVP_PROF_PM);
#endif
#ifdef MD_PROFILE
    if (addr < SVP_DSP_IRAM_WORDS) {
        if (fetch)
            d->prof_iram_fetch++;
        else
            d->prof_iram_data++;
    } else {
        if (fetch)
            d->prof_rom_fetch++;
        else
            d->prof_rom_data++;
    }
#else
    (void)fetch;
#endif
    if (addr < SVP_DSP_IRAM_WORDS) {
#ifdef SVP_PROFILE
        pf_leave(pf_prev);
#endif
        return d->iram[addr];
    }
    if (d->bus && addr < d->bus->rom_words) {
#ifdef SVP_PROFILE
        pf_leave(pf_prev);
#endif
        return d->bus->rom[addr];
    }
#ifdef SVP_PROFILE
    pf_leave(pf_prev);
#endif
    return 0;
}

static uint16_t ext_read(svp_dsp_t *d, uint32_t addr)
{
    addr &= 0x1fffffu;
    if (addr >= 0x1c8000u && addr < 0x1c8000u + SVP_DSP_IRAM_WORDS)
        return d->iram[addr - 0x1c8000u];
    if (addr >= 0x180000u && addr < 0x190000u) {
#ifdef SVP_PROFILE
        uint8_t pf_prev = pf_enter(SVP_PROF_DRAM);
        s_pf_dr++;
#endif
#ifdef MD_PROFILE
        d->prof_dram_r[(addr - 0x180000u) / SVP_DSP_DRAM_PAGE_WORDS]++;
        if (d->bus->on_dram_read)
            d->bus->on_dram_read(d->bus->ctx, addr - 0x180000u, d->last_pc);
#endif
#ifdef SVP_PROFILE
        {
            uint16_t v = d->bus->dram[addr - 0x180000u];

            pf_leave(pf_prev);
            return v;
        }
#else
        return d->bus->dram[addr - 0x180000u];
#endif
    }
    if (d->bus && addr < d->bus->rom_words)
        return d->bus->rom[addr];
    return 0;
}

#ifdef MD_PROFILE
/* Task 48 histogram helpers.  A key is created by the first IRAM op of an
 * overlay, so a write is only checked against keys that have already run. */
static int hist_find_key(const svp_pc_hist_t *h, uint16_t header)
{
    unsigned i;

    for (i = 0; i < h->nkeys; i++)
        if (h->key[i].header == header)
            return (int)i;
    return -1;
}

static int hist_key_for(svp_pc_hist_t *h, uint16_t header)
{
    int k = hist_find_key(h, header);

    if (k >= 0)
        return k;
    if (h->nkeys >= SVP_PC_HIST_KEYS)
        return -1;
    k = (int)h->nkeys++;
    memset(&h->key[k], 0, sizeof(h->key[k]));
    h->key[k].header = header;
    return k;
}

static void hist_code_write(svp_pc_hist_t *h, uint16_t header, uint16_t pc,
                            uint16_t addr)
{
    unsigned i;

    for (i = 0; i < h->ncode_writes; i++) {
        svp_code_write_t *w = &h->code_writes[i];

        if (w->header == header && w->pc == pc && w->addr == addr) {
            w->count++;
            return;
        }
    }
    if (h->ncode_writes >= SVP_PC_HIST_CODE_WRITES) {
        h->code_writes_dropped++;
        return;
    }
    h->code_writes[h->ncode_writes].header = header;
    h->code_writes[h->ncode_writes].pc = pc;
    h->code_writes[h->ncode_writes].addr = addr;
    h->code_writes[h->ncode_writes].count = 1;
    h->ncode_writes++;
}

static void hist_indirect(svp_pc_hist_t *h, uint16_t header, uint16_t site,
                          uint16_t target)
{
    unsigned i;

    for (i = 0; i < h->nindirect; i++) {
        svp_indirect_t *e = &h->indirect[i];

        if (e->header == header && e->site == site && e->target == target) {
            e->count++;
            return;
        }
    }
    if (h->nindirect >= SVP_PC_HIST_INDIRECT) {
        h->indirect_dropped++;
        return;
    }
    h->indirect[h->nindirect].header = header;
    h->indirect[h->nindirect].site = site;
    h->indirect[h->nindirect].target = target;
    h->indirect[h->nindirect].count = 1;
    h->nindirect++;
}

/* True when the instruction's next PC is computed rather than the decoded
 * constant after the instruction (ret, ld PC, ...).  ldi PC,imm is direct. */
static int indirect_pc_write(uint8_t kind, uint16_t op)
{
    switch (kind) {
    case DK_RET:
        return 1;
    case DK_LD_D_PROG:
    case DK_LD_D_S:
    case DK_LD_D_RI:
    case DK_LD_D_II:
    case DK_LD_D_R:
        return ((op >> 4) & 0xfu) == 6u;
    default:
        return 0;
    }
}
#endif

static void ext_write(svp_dsp_t *d, uint32_t addr, uint16_t value,
                      uint16_t callback_value)
{
    addr &= 0x1fffffu;
    if (addr >= 0x1c8000u && addr < 0x1c8000u + SVP_DSP_IRAM_WORDS) {
        unsigned i = addr - 0x1c8000u;

#ifdef MD_PROFILE
        if (d->hist && d->hist->enabled &&
            (d->last_pc < 0x0481u || d->last_pc > 0x0889u)) {
            int k = hist_find_key(d->hist, d->loaded_overlay);

            if (k >= 0 &&
                (d->hist->key[k].seen[i >> 3] & (1u << (i & 7u))))
                hist_code_write(d->hist, d->loaded_overlay, d->last_pc,
                                (uint16_t)i);
        }
#endif
        d->iram[i] = value;
        d->iram_kind[i] = decode_kind(value);
        d->decode_valid = 1;
        return;
    }
    if (addr >= 0x180000u && addr < 0x190000u) {
        uint32_t w = addr - 0x180000u;
#ifdef SVP_PROFILE
        uint8_t pf_prev = pf_enter(SVP_PROF_DRAM);

        s_pf_dw++;
#endif

#ifdef MD_PROFILE
        d->prof_dram_w[w / SVP_DSP_DRAM_PAGE_WORDS]++;
#endif
        d->bus->dram[w] = value;
        if (d->bus->on_dram_write)
            d->bus->on_dram_write(d->bus->ctx, w, callback_value);
#ifdef SVP_PROFILE
        pf_leave(pf_prev);
#endif
        return;
    }
    /* Game ROM is read-only. */
}

/* PMAC helpers: low 16 bits are the address low half, high 16 the mode. */
static uint32_t pmac_addr(uint32_t pmac)
{
    return ((pmac >> 16) & 0x1fu) << 16 | (pmac & 0xffffu);
}

static void pmac_set_addr(uint32_t *pmac, uint32_t addr)
{
    uint32_t mode = *pmac >> 16;
    mode = (mode & ~0x1fu) | ((addr >> 16) & 0x1fu);
    *pmac = mode << 16 | (addr & 0xffffu);
}

static unsigned pm_increment(uint32_t mode)
{
    unsigned n = (mode >> 11) & 7u;
    if (n == 0)
        return 0;
    if (n == 7)
        return 128;
    return 1u << (n - 1);
}

static void pmac_post(svp_dsp_t *d, uint32_t *pmac, uint32_t addr)
{
    uint32_t mode = *pmac >> 16;
    int32_t delta;

    if (mode & 0x4000u) { /* special increment: tile columns */
        uint32_t step = (addr & 1u) ? 31u : 1u;
        addr = (addr + (int32_t)step) & 0x1fffffu;
        pmac_set_addr(pmac, addr);
        return;
    }

    delta = (int32_t)pm_increment(mode);
    if (mode & 0x8000u)
        delta = -delta;
    addr = (uint32_t)((int32_t)(addr & 0x1fffffu) + delta) & 0x1fffffu;
    pmac_set_addr(pmac, addr);
    (void)d;
}

static uint16_t pm_read(svp_dsp_t *d, unsigned i)
{
#ifdef SVP_PROFILE
    uint8_t pf_prev = pf_enter(SVP_PROF_PM);

    s_pf_pmr++;
#endif
    uint32_t pmac, addr, mode;
    uint16_t value;

    if (i == 0 && !(d->st & 0x60u)) {
        value = d->pm_raw[0];
        d->pm_raw[0] &= (uint16_t)~2u;
#ifdef SVP_PROFILE
        pf_leave(pf_prev);
#endif
        return value;
    }

    pmac = d->pmac_read[i];
    addr = pmac_addr(pmac);
    mode = pmac >> 16;
    value = ext_read(d, addr);
    pmac_post(d, &d->pmac_read[i], addr);
    d->pmc = d->pmac_read[i];
    (void)mode;
#ifdef SVP_PROFILE
    pf_leave(pf_prev);
#endif
    return value;
}

static void pm_write(svp_dsp_t *d, unsigned i, uint16_t value)
{
#ifdef SVP_PROFILE
    uint8_t pf_prev = pf_enter(SVP_PROF_PM);

    s_pf_pmw++;
#endif
    uint32_t pmac, addr, mode;
    uint16_t old;
    uint16_t requested = value;

    if (i == 0 && !(d->st & 0x60u)) {
        /* PM0 acts as the XST status word, not as the XST register: writes
         * to the status word do not change XST. */
#ifdef SVP_PROFILE
        pf_leave(pf_prev);
#endif
        return;
    }

    pmac = d->pmac_write[i];
    addr = pmac_addr(pmac);
    mode = pmac >> 16;
    if (mode & 0x0400u) { /* nibble overwrite: only nonzero half-bytes */
        unsigned shift;
        old = ext_read(d, addr);
        for (shift = 0; shift < 16; shift += 4) {
            unsigned mask = 0xfu << shift;
            if (value & mask)
                old = (uint16_t)((old & ~mask) | (value & mask));
        }
        value = old;
    }
    ext_write(d, addr, value, requested);
    pmac_post(d, &d->pmac_write[i], addr);
    d->pmc = d->pmac_write[i];
#ifdef SVP_PROFILE
    pf_leave(pf_prev);
#endif
}

static void pm_blind(svp_dsp_t *d, unsigned i, int write_access)
{
#ifdef SVP_PROFILE
    uint8_t pf_prev = pf_enter(SVP_PROF_PM);
#endif
    if (i < PM_COUNT) {
        if (write_access)
            d->pmac_write[i] = d->pmc;
        else
            d->pmac_read[i] = d->pmc;
    }
    d->pmc_phase = 0;
#ifdef SVP_PROFILE
    pf_leave(pf_prev);
#endif
}

static uint16_t pmc_read(svp_dsp_t *d)
{
#ifdef SVP_PROFILE
    uint8_t pf_prev = pf_enter(SVP_PROF_PM);

    s_pf_pmr++;
#endif
    uint16_t value = (uint16_t)(d->pmc & 0xffffu);
    if (d->pmc_phase == 0)
        d->pmc_phase = 1;
    else if (d->pmc_phase == 1)
        d->pmc_phase = 2;
    else
        d->pmc_phase = 0;
#ifdef SVP_PROFILE
    pf_leave(pf_prev);
#endif
    return value;
}

static void pmc_write(svp_dsp_t *d, uint16_t value)
{
#ifdef SVP_PROFILE
    uint8_t pf_prev = pf_enter(SVP_PROF_PM);

    s_pf_pmw++;
#endif
    if (!(d->pmc_phase & 1u)) {
        /* Address word; the mode word is unchanged. */
        d->pmc = (d->pmc & 0xffff0000u) | value;
        d->pmc_phase = (uint16_t)(d->pmc_phase | 1u);
    } else {
        /* Mode word; the address word is unchanged. */
        d->pmc = (d->pmc & 0xffffu) | ((uint32_t)value << 16);
        d->pmc_phase = (uint16_t)((d->pmc_phase & ~1u) | 2u);
    }
#ifdef SVP_PROFILE
    pf_leave(pf_prev);
#endif
}

static inline void set_flags(svp_dsp_t *d, uint32_t value)
{
    d->st &= (uint16_t)~(ST_Z | ST_N);
    if (value == 0)
        d->st |= ST_Z;
    if (value & 0x80000000u)
        d->st |= ST_N;
}

static void update_p(svp_dsp_t *d)
{
    d->p = (uint32_t)((int32_t)(int16_t)d->x * (int32_t)(int16_t)d->y * 2);
}

static void stack_push(svp_dsp_t *d, uint16_t value)
{
    d->stack[d->stack_ptr] = value;
    d->stack_ptr = (uint16_t)((d->stack_ptr + 1u) % 6u);
}

static uint16_t stack_pop(svp_dsp_t *d)
{
    d->stack_ptr = (uint16_t)((d->stack_ptr + 5u) % 6u);
    return d->stack[d->stack_ptr];
}

static inline uint8_t ptr_read(svp_dsp_t *d, unsigned index, unsigned m)
{
    if (index == 3 || index == 7)
        return (uint8_t)m;
    if (m == 0)
        return d->r[index];
    if (m == 1) {
        uint8_t value = d->r[index];
        d->r[index] = (uint8_t)(value + 1u);
        return value;
    }
    if (m == 2) {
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
}

static uint32_t get_src(svp_dsp_t *d, unsigned s)
{
    switch (s) {
    case 0:
        return 0xffffu;
    case 1:
        return d->x;
    case 2:
        return d->y;
    case 3:
        return d->a >> 16;
    case 4:
        return d->st;
    case 5:
        return stack_pop(d);
    case 6:
        return d->pc;
    case 7:
        return d->p;
    case 8:
    case 9:
    case 10:
    case 12:
        return pm_read(d, s - 8u);
    case 11:
        if (!(d->st & 0x60u))
            return d->xst;
        return pm_read(d, 3u);
    case 13:
        return d->gr13;
    case 14:
        return pmc_read(d);
    case 15:
        return d->a & 0xffffu;
    default:
        return 0;
    }
}

static void set_dst(svp_dsp_t *d, unsigned dst, uint32_t value)
{
    switch (dst) {
    case 1:
        d->x = (uint16_t)value;
        update_p(d);
        break;
    case 2:
        d->y = (uint16_t)value;
        update_p(d);
        break;
    case 3:
        d->a = (d->a & 0xffffu) | ((uint32_t)(uint16_t)value << 16);
        break;
    case 4:
        d->st = (uint16_t)value;
        break;
    case 5:
        stack_push(d, (uint16_t)value);
        break;
    case 6:
        d->pc = (uint16_t)value;
        break;
    case 7:
        d->p = value;
        break;
    case 8:
    case 9:
    case 10:
    case 12:
        pm_write(d, dst - 8u, (uint16_t)value);
        break;
    case 11:
        if (!(d->st & 0x60u)) {
            d->xst = (uint16_t)value;
            d->pm_raw[0] |= 1u;
        } else {
            pm_write(d, 3u, (uint16_t)value);
        }
        break;
    case 13:
        d->gr13 = (uint16_t)value;
        break;
    case 14:
        pmc_write(d, (uint16_t)value);
        break;
    case 15:
        d->a = (d->a & 0xffff0000u) | ((uint32_t)(uint16_t)value);
        break;
    default:
        break;
    }
}

/* General "ld d, s" including the special 32-bit A <-> P transfers. */
static void ld_reg(svp_dsp_t *d, unsigned dst, unsigned src)
{
    if (dst == 3 && src == 7) {
        d->a = d->p;
        return;
    }
    if (dst == 7 && src == 3) {
        d->p = d->a;
        return;
    }
    set_dst(d, dst, get_src(d, src));
}

static uint32_t alu_rhs(unsigned ooo, uint32_t value)
{
    /* Memory operands are 16-bit signed values and enter the ALU in the
     * upper half with sign extension.  Logical immediates are handled by the
     * caller and are zero-extended. */
    (void)ooo;
    return (uint32_t)(uint32_t)(int32_t)(int16_t)(value & 0xffffu) << 16;
}

static void alu_op(svp_dsp_t *d, unsigned ooo, uint32_t rhs)
{
    uint32_t result;

    switch (ooo) {
    case 1:
        result = d->a - rhs;
        d->a = result;
        break;
    case 3:
        result = d->a - rhs;
        set_flags(d, result);
        return;
    case 4:
        result = d->a + rhs;
        d->a = result;
        break;
    case 5:
        result = d->a & rhs;
        d->a = result;
        break;
    case 6:
        result = d->a | rhs;
        d->a = result;
        break;
    case 7:
        result = d->a ^ rhs;
        d->a = result;
        break;
    default:
        return;
    }
    set_flags(d, result);
}

static int check_cond(const svp_dsp_t *d, unsigned c, unsigned f)
{
    switch (c) {
    case 0:
        return 1;
    case 5:
        return ((d->st & ST_Z) ? 1u : 0u) == f;
    case 7:
        return ((d->st & ST_N) ? 1u : 0u) == f;
    default:
        return 0;
    }
}

static void exec_decoded(svp_dsp_t *d, uint8_t kind, uint16_t op)
{
    d->last_pc = (uint16_t)(d->pc - 1u);

    switch (kind) {
    case DK_NOP:
        break;

    case DK_MLA: {
        unsigned h = (op >> 12) & 0xfu;
        unsigned mk = h == 0xbu ? 0u : h == 0x9u ? 1u : 2u;
        unsigned jj = (op >> 4) & 3u;
        unsigned mm = (op >> 2) & 3u;
        unsigned nn = (op >> 6) & 3u;
        unsigned ii = op & 3u;
        uint16_t xv, yv;
        int32_t product;

        if (mk == 0u) {
            d->a = 0;
        } else if (mk == 1u) {
            d->a += d->p;
            set_flags(d, d->a);
        } else {
            d->a -= d->p;
            set_flags(d, d->a);
        }
        xv = d->ram0[ptr_read(d, ii, mm)];
        yv = d->ram1[ptr_read(d, 4u + jj, nn)];
        d->x = xv;
        d->y = yv;
        product = (int32_t)(int16_t)xv * (int32_t)(int16_t)yv * 2;
        d->p = (uint32_t)product;
        if (mk == 0u)
            d->st &= (uint16_t)~(ST_Z | ST_N); /* mld clears the flags */
        break;
    }

    case DK_MOD: {
        unsigned f = (op >> 8) & 1u;
        unsigned c = (op >> 4) & 0xfu;
        unsigned o = op & 7u;

        if (check_cond(d, c, f)) {
            switch (o) {
            case 2:
                d->a = (uint32_t)((int32_t)d->a >> 1);
                break;
            case 3:
                d->a <<= 1;
                break;
            case 6:
                d->a = (uint32_t)(-(int32_t)d->a);
                break;
            case 7:
                if (d->a & 0x80000000u)
                    d->a = (uint32_t)(-(int32_t)d->a);
                break;
            default:
                break;
            }
            set_flags(d, d->a);
        }
        break;
    }

    case DK_LD_D_PROG:
        set_dst(d, (op >> 4) & 0xfu,
                prog_read(d, (uint16_t)(d->a >> 16), 0));
        break;

    case DK_CALL_BRA: {
        unsigned hi = (op >> 8) & 0xfu;
        unsigned f = (op >> 8) & 1u;
        unsigned c = (op >> 4) & 0xfu;
        uint16_t target = prog_read(d, d->pc++, 0);

        if (check_cond(d, c, f)) {
            if (hi == 0x8u || hi == 0x9u)
                stack_push(d, d->pc);
            d->pc = target;
        }
        break;
    }

    case DK_RET:
        d->pc = stack_pop(d);
        break;

    case DK_LD_D_S:
        ld_reg(d, (op >> 4) & 0xfu, op & 0xfu);
        break;

    case DK_LD_D_S_BLIND_READ:
        pm_blind(d, (op & 0xfu) - 8u, 0);
        break;

    case DK_LD_D_S_BLIND_WRITE:
        pm_blind(d, ((op >> 4) & 0xfu) - 8u, 1);
        break;

    case DK_LD_D_S_PMC_RESET:
        d->pmc_phase = 0;
        break;

    case DK_LD_D_RI: {
        unsigned j = (op >> 8) & 1u;
        unsigned index = (j << 2) | (op & 3u);
        unsigned m = (op >> 2) & 3u;
        uint16_t value = (j ? d->ram1 : d->ram0)[ptr_read(d, index, m)];

        set_dst(d, (op >> 4) & 0xfu, value);
        break;
    }

    case DK_LD_RI_S: {
        unsigned src = (op >> 4) & 0xfu;
        unsigned j = (op >> 8) & 1u;
        unsigned index = (j << 2) | (op & 3u);
        unsigned m = (op >> 2) & 3u;
        uint16_t value = (uint16_t)get_src(d, src);

        if (src == 14u)
            value = (uint16_t)(((value & 0x000fu) << 12) |
                               ((value & 0x00f0u) << 4) |
                               ((value & 0x0f00u) >> 4) |
                               ((value & 0xf000u) >> 12));
        (j ? d->ram1 : d->ram0)[ptr_read(d, index, m)] = value;
        break;
    }

    case DK_LD_A_RAM: {
        unsigned j = (op >> 8) & 1u;
        uint16_t value = (j ? d->ram1 : d->ram0)[op & 0xffu];

        d->a = (d->a & 0xffffu) | ((uint32_t)value << 16);
        break;
    }

    case DK_LDI_D_IMM: {
        uint16_t imm = prog_read(d, d->pc++, 0);

        set_dst(d, (op >> 4) & 0xfu, imm);
        break;
    }

    case DK_LD_D_II: {
        unsigned j = (op >> 8) & 1u;
        unsigned index = (j << 2) | (op & 3u);
        unsigned m = (op >> 2) & 3u;
        uint16_t *bank = j ? d->ram1 : d->ram0;
        uint8_t tmp = ptr_read(d, index, m);
        uint16_t value = prog_read(d, bank[tmp], 0);

        bank[tmp] = (uint16_t)(bank[tmp] + 1u);
        set_dst(d, (op >> 4) & 0xfu, value);
        break;
    }

    case DK_LDI_RI_IMM: {
        unsigned j = (op >> 8) & 1u;
        unsigned index = (j << 2) | (op & 3u);
        unsigned m = (op >> 2) & 3u;
        uint16_t imm = prog_read(d, d->pc++, 0);

        (j ? d->ram1 : d->ram0)[ptr_read(d, index, m)] = imm;
        break;
    }

    case DK_LD_RAM_A: {
        unsigned j = (op >> 8) & 1u;

        (j ? d->ram1 : d->ram0)[op & 0xffu] =
            (uint16_t)(d->a >> 16);
        break;
    }

    case DK_LD_D_R: {
        unsigned j = (op >> 8) & 1u;
        unsigned index = (j << 2) | (op & 3u);

        set_dst(d, (op >> 4) & 0xfu, d->r[index]);
        break;
    }

    case DK_LD_R_S: {
        unsigned j = (op >> 8) & 1u;
        unsigned index = (j << 2) | (op & 3u);

        d->r[index] = (uint8_t)get_src(d, (op >> 4) & 0xfu);
        break;
    }

    case DK_LDI_R_SIMM: {
        unsigned j = (op >> 10) & 1u;
        unsigned index = (j << 2) | ((op >> 8) & 3u);

        d->r[index] = (uint8_t)(op & 0xffu);
        break;
    }

    case DK_ALU_REG: {
        unsigned ooo = op >> 13;
        unsigned src = op & 0xfu;
        uint32_t rhs;

        if (src == 3u)
            rhs = d->a;
        else if (src == 7u)
            rhs = d->p;
        else
            rhs = (uint32_t)get_src(d, src) << 16;
        alu_op(d, ooo, rhs);
        break;
    }

    case DK_ALU_RI: {
        unsigned ooo = op >> 13;
        unsigned j = (op >> 8) & 1u;
        unsigned index = (j << 2) | (op & 3u);
        unsigned m = (op >> 2) & 3u;
        uint32_t rhs = alu_rhs(ooo,
                               (j ? d->ram1 : d->ram0)[ptr_read(d, index, m)]);

        alu_op(d, ooo, rhs);
        break;
    }

    case DK_ALU_RAM: {
        unsigned ooo = op >> 13;
        unsigned j = (op >> 8) & 1u;
        uint32_t rhs = alu_rhs(ooo, (j ? d->ram1 : d->ram0)[op & 0xffu]);

        alu_op(d, ooo, rhs);
        break;
    }

    case DK_ALU_IMM: {
        unsigned ooo = op >> 13;
        uint16_t imm = prog_read(d, d->pc++, 0);

        alu_op(d, ooo, (uint32_t)imm << 16);
        break;
    }

    case DK_ALU_II: {
        unsigned ooo = op >> 13;
        unsigned j = (op >> 8) & 1u;
        unsigned index = (j << 2) | (op & 3u);
        unsigned m = (op >> 2) & 3u;
        uint16_t *bank = j ? d->ram1 : d->ram0;
        uint8_t tmp = ptr_read(d, index, m);
        uint32_t rhs = alu_rhs(ooo, prog_read(d, bank[tmp], 0));

        bank[tmp] = (uint16_t)(bank[tmp] + 1u);
        alu_op(d, ooo, rhs);
        break;
    }

    case DK_ALU_R: {
        unsigned ooo = op >> 13;
        unsigned j = (op >> 8) & 1u;
        unsigned index = (j << 2) | (op & 3u);
        uint32_t rhs = (uint32_t)d->r[index] << 16;

        alu_op(d, ooo, rhs);
        break;
    }

    case DK_ALU_SIMM: {
        unsigned ooo = op >> 13;
        uint32_t rhs = (uint32_t)(op & 0xffu) << 16;

        alu_op(d, ooo, rhs);
        break;
    }

    default:
        break;
    }
}

/* Rebuild the IRAM kind table.  Also called lazily by run_loop when a state
 * load replaced IRAM without going through svp_dsp_set_state. */
static SVP_NOINLINE void refresh_decode(svp_dsp_t *d)
{
    unsigned i;

    for (i = 0; i < SVP_DSP_IRAM_WORDS; i++)
        d->iram_kind[i] = decode_kind(d->iram[i]);
    d->loaded_skippable = (uint8_t)(d->loaded_overlay == 0x1eb7u ||
                                    d->loaded_overlay == 0x229fu);
    d->decode_valid = 1;
}

void svp_dsp_reset(svp_dsp_t *d, const svp_bus_t *bus)
{
    memset(d, 0, sizeof(*d));
    d->bus = bus;
    d->pmc_phase = 0;
    d->halted = 0;
    d->op_count = 0;
    d->decode_valid = 0;
}

void svp_dsp_set_state(svp_dsp_t *d, const svp_arch_t *s)
{
    unsigned i;

    d->x = s->x;
    d->y = s->y;
    d->a = s->a;
    d->st = s->st;
    d->stack_ptr = s->stack_ptr;
    for (i = 0; i < 6; i++)
        d->stack[i] = s->stack[i];
    d->pc = s->pc;
    d->p = s->p;
    for (i = 0; i < 8; i++)
        d->r[i] = s->r[i];
    memcpy(d->ram0, s->ram0, sizeof(d->ram0));
    memcpy(d->ram1, s->ram1, sizeof(d->ram1));
    memcpy(d->iram, s->iram, sizeof(d->iram));
    refresh_decode(d);
    for (i = 0; i < 5; i++) {
        d->pmac_read[i] = s->pmac_read[i];
        d->pmac_write[i] = s->pmac_write[i];
        d->pm_raw[i] = s->pm_raw[i];
    }
    d->gr13 = s->gr13;
    d->pmc = s->pmc;
    d->pmc_phase = s->pmc_phase;
    d->xst = s->xst;
    d->al = s->al;
    d->a = (s->a & 0xffff0000u) | s->al;
    d->wait_state = s->wait_state;
    update_p(d);
    d->halted = 0;
    d->op_count = 0;
    d->stall_ops = 0;
    d->skip_measure = 0;
    d->skip_measure_wait = 0;
    d->ff_measuring = 0;
    d->ff_meas_count = 0;
}

void svp_dsp_get_state(const svp_dsp_t *d, svp_arch_t *s)
{
    unsigned i;

    memset(s, 0, sizeof(*s));
    s->x = d->x;
    s->y = d->y;
    s->a = d->a;
    s->st = d->st;
    s->stack_ptr = d->stack_ptr;
    for (i = 0; i < 6; i++)
        s->stack[i] = d->stack[i];
    s->pc = d->pc;
    s->p = d->p;
    for (i = 0; i < 8; i++)
        s->r[i] = d->r[i];
    memcpy(s->ram0, d->ram0, sizeof(d->ram0));
    memcpy(s->ram1, d->ram1, sizeof(s->ram1));
    memcpy(s->iram, d->iram, sizeof(s->iram));
    for (i = 0; i < 5; i++) {
        s->pmac_read[i] = d->pmac_read[i];
        s->pmac_write[i] = d->pmac_write[i];
        s->pm_raw[i] = d->pm_raw[i];
    }
    s->gr13 = d->gr13;
    s->pmc = d->pmc;
    s->pmc_phase = d->pmc_phase;
    s->xst = d->xst;
    s->al = (uint16_t)(d->a & 0xffffu);
    s->wait_state = d->wait_state;
}

static int skippable_header(uint16_t header)
{
    return header == 0x1eb7u || header == 0x229fu;
}

/* The command-2 sequencer reaches an overlay image through a ROM prologue
 * just before the image header.  The rasterizer has two: 0x1ea7 on the
 * normal path and 0x1e97 on the path taken when DRAM word 0x7f07 (IRAM word
 * 0x1c8) is nonzero.  Both set the image's PM registers and jump to the
 * image entry at IRAM word 0x037c, so either one means the skipped image is
 * about to run.  The blitter's prologue is resident code that returns to the
 * sequencer, which then enters the image at IRAM word 0. */
static int skip_entry_hit(uint16_t header, uint16_t pc)
{
    if (header == 0x1eb7u)
        return pc == 0x1ea7u || pc == 0x1e97u || pc == 0x1e7du ||
               pc == 0x1e90u || pc == 0x1e76u;
    if (header == 0x229fu)
        return pc == 0x0000u;
    return 0;
}

static int skipped_header(const svp_dsp_t *d, uint16_t header)
{
    if (!d->skip_mask || !skippable_header(header))
        return 0;
    if (header == 0x1eb7u)
        return (d->skip_mask & SVP_SKIP_RASTER) != 0;
    return (d->skip_mask & SVP_SKIP_BLIT) != 0;
}

/* The geometry overlays write a nonzero sequence marker in the first word of
 * each 16-word slot of their output list (DRAM words 0x8000-0xfd70) and read
 * that word at IRAM PCs 0x10a and 0x145 before reusing the slot.  The
 * rasterizer consumes the slot through PM4 and clears the marker to zero as
 * it goes (stores at IRAM word PC 0x388).  When the rasterizer is skipped,
 * clear every marker here: it is list bookkeeping, not pixel work, and the
 * zero is all the geometry reads back.  This is a direct DRAM store, not a
 * bus callback write: the skipped overlay's own writes are not part of the
 * kept sequence, so synthesizing them must not add to the replay's writes. */
static void skip_clear_geometry_list(svp_dsp_t *d)
{
    uint32_t word;

    if (!d->bus)
        return;
#ifdef SVP_PROFILE
    {
        uint8_t pf_prev = pf_enter(SVP_PROF_DRAM);
#endif
    for (word = 0x8000u; word <= 0xfd70u; word += 16u) {
#ifdef SVP_PROFILE
        s_pf_dw++;
#endif
        d->bus->dram[word] = 0u;
    }
#ifdef SVP_PROFILE
        pf_leave(pf_prev);
    }
#endif
}

/* Emulate the skipped overlay's tail at IRAM word 0x039e: read the software
 * return slot, pop the slot counter, and resume at the saved address.  If the
 * image being finished is the rasterizer, also keep the geometry list state
 * it would have cleared. */
static void skip_finish(svp_dsp_t *d)
{
    uint16_t counter = d->ram1[0xf0];
    uint8_t slot = (uint8_t)counter;
    uint16_t header = d->skip_pending ? d->skip_pending : d->loaded_overlay;

    if (header == 0x1eb7u && d->pc != 0x1e90u && d->pc != 0x1e76u)
        skip_clear_geometry_list(d);
    d->pc = d->ram1[slot];
    d->ram1[0xf0] = (uint16_t)(counter + 1u);
    d->skip_pending = 0;
}

void svp_dsp_set_xlat(svp_dsp_t *d, const svp_xlat_t *x)
{
    d->xlat = x;
}

void svp_dsp_set_skip(svp_dsp_t *d, uint32_t mask)
{
    d->skip_mask = mask & (SVP_SKIP_RASTER | SVP_SKIP_BLIT);
    d->skip_pending = 0;
    /* The live race enables the skip after the boot.  If a skippable image
     * loaded during the boot is still executing (or is at its ROM prologue),
     * finish it now instead of running it: a skipped overlay must never run.
     */
    if (skipped_header(d, d->loaded_overlay) &&
        (d->pc < SVP_DSP_IRAM_WORDS ||
         skip_entry_hit(d->loaded_overlay, d->pc)))
        skip_finish(d);
}

void svp_dsp_set_fastforward(svp_dsp_t *d, int on)
{
    d->fastforward = on ? 1u : 0u;
    if (!d->fastforward)
        d->ff_measuring = 0;
}

uint32_t svp_dsp_ops_interpreted(const svp_dsp_t *d)
{
    return d->ops_interpreted;
}

uint32_t svp_dsp_ops_skipped(const svp_dsp_t *d)
{
    return d->ops_skipped;
}

void svp_dsp_set_skip_event(svp_dsp_t *d,
                            void (*fn)(void *ctx, uint16_t header,
                                       uint32_t ops),
                            void *ctx)
{
    d->on_skip_event = fn;
    d->skip_event_ctx = ctx;
}

void svp_dsp_set_skip_charge(svp_dsp_t *d,
                             uint32_t (*fn)(void *ctx, uint16_t header),
                             void *ctx)
{
    d->on_skip_charge = fn;
    d->skip_charge_ctx = ctx;
}

void svp_dsp_add_stall(svp_dsp_t *d, uint32_t ops)
{
    d->stall_ops += ops;
}

uint32_t svp_dsp_skipped_ops(const svp_dsp_t *d)
{
    return d->skipped_ops;
}

#ifdef MD_PROFILE
/* Task 38 host accounting: zero the executed-op counters, not DSP state. */
void svp_dsp_profile_reset(svp_dsp_t *d)
{
    unsigned i;

    d->prof_ops = 0;
    for (i = 0; i < 5; i++)
        d->prof_by[i] = 0;
}

void svp_dsp_profile_get(const svp_dsp_t *d, uint32_t *ops, uint32_t by[5])
{
    unsigned i;

    if (ops)
        *ops = d->prof_ops;
    for (i = 0; i < 5; i++)
        by[i] = d->prof_by[i];
}

/* Task 41: cumulative DRAM-page and program-memory counters.  Cleared only
 * at the race start; svp_dsp_profile_reset() leaves them alone. */
void svp_dsp_dram_profile_reset(svp_dsp_t *d)
{
    memset(d->prof_dram_r, 0, sizeof(d->prof_dram_r));
    memset(d->prof_dram_w, 0, sizeof(d->prof_dram_w));
    d->prof_rom_fetch = 0;
    d->prof_rom_data = 0;
    d->prof_iram_fetch = 0;
    d->prof_iram_data = 0;
}

void svp_dsp_dram_profile_get(const svp_dsp_t *d,
                              uint32_t svp_r[SVP_DSP_DRAM_PAGES],
                              uint32_t svp_w[SVP_DSP_DRAM_PAGES])
{
    memcpy(svp_r, d->prof_dram_r, sizeof(d->prof_dram_r));
    memcpy(svp_w, d->prof_dram_w, sizeof(d->prof_dram_w));
}

void svp_dsp_prog_profile_get(const svp_dsp_t *d, uint32_t *rom_fetch,
                              uint32_t *rom_data, uint32_t *iram_fetch,
                              uint32_t *iram_data)
{
    *rom_fetch = d->prof_rom_fetch;
    *rom_data = d->prof_rom_data;
    *iram_fetch = d->prof_iram_fetch;
    *iram_data = d->prof_iram_data;
}

/* idle = the command dispatcher's wait loop at 0x0425-0x0437; overlays are
 * named by the loader header recorded in loaded_overlay; everything else
 * (the sequencer, the loaders, the resident wait loop and the transients)
 * is other. */
static unsigned profile_bucket(const svp_dsp_t *d, uint16_t pc)
{
    if (pc >= 0x0425u && pc <= 0x0437u)
        return 0;
    if (pc < 0x400u) {
        switch (d->loaded_overlay) {
        case 0x19b5u:
            return 1; /* geometry */
        case 0x1eb7u:
            return 2; /* rasterizer */
        case 0x229fu:
            return 3; /* blitter */
        default:
            return 4;
        }
    }
    return 4;
}

/* Task 48: clear the histogram and start counting interpreted ops. */
void svp_dsp_pc_hist_start(svp_dsp_t *d, svp_pc_hist_t *hist)
{
    memset(hist, 0, sizeof(*hist));
    hist->enabled = 1;
    d->hist = hist;
}
#endif

/* Task 39: the two side-effect-free wait loops named by the task-38 profile.
 * `lo` is the first PC, `hi` the first PC after the loop.  `poll_word` is the
 * DRAM word the loop reads through PM4; `loop_if_zero` says which value keeps
 * it spinning.  The exit path is inside the idle gamma (0x0425-0x0437) but
 * only reached on a nonzero word, so the word test selects it out. */
typedef struct {
    uint16_t lo;
    uint16_t hi;
    uint16_t poll_word;
    uint8_t loop_if_zero;
} svp_ff_loop_t;

static const svp_ff_loop_t g_ff_loop[2] = {
    {FF0_LO, FF0_HI, 0x7f04u, 1u}, /* dispatcher: spins while command word is 0 */
    {FF1_LO, FF1_HI, 0x7f03u, 1u}  /* resident sync: spins while sync word is 0 */
};

static int ff_loop_continues(const svp_dsp_t *d, const svp_ff_loop_t *l)
{
    uint16_t value = 0;

    if (d->bus) {
#ifdef SVP_PROFILE
        uint8_t pf_prev = pf_enter(SVP_PROF_DRAM);
        s_pf_dr++;
#endif
        value = d->bus->dram[l->poll_word];
#ifdef SVP_PROFILE
        pf_leave(pf_prev);
#endif
    }
    return l->loop_if_zero ? value == 0u : value != 0u;
}

/*
 * The interpreter loop.  IRAM fetches dispatch on the predecoded iram_kind
 * byte; resident ROM code (about 1% of the fetches) is decoded on the fly.
 * `slow` (with `ff` and `charge`) is computed once per call.  When it is
 * clear (a plain replay), the loop pays only the overlay-loader entry test
 * and the skipped-overlay accounting.  When it is set, the rare cases run in
 * the same loop: charged stalls, fast-forward wait loops, overlay skipping
 * and the skip-measurement hooks.  `skip_active` follows the two skip states
 * through the loop so the game's full and skip runs test one flag instead of
 * re-reading both fields on every op.  Both fast-forward loops are resident
 * ROM code, so their PC ranges are marked with DK_FF when their words are
 * decoded (about 1% of the fetches); an IRAM fetch never pays for the range
 * test.  The loader entry is still one compare per op, because the loader
 * updates the write-classification state even when no overlay is skipped.
 */
#ifdef SVP_BODYPROF
uint32_t svp_bodyprof_cyc, svp_bodyprof_blk;
#endif
static uint32_t run_loop(svp_dsp_t *d, uint32_t max_ops)
{
    const uint16_t *rom = d->bus ? d->bus->rom : NULL;
    uint32_t rom_words = d->bus ? d->bus->rom_words : 0;
    const int ff = d->fastforward != 0;
    const int skip_mask = d->skip_mask != 0;
    const int charge = d->stall_ops != 0 || d->on_skip_charge != NULL;
    const int slow = ff || d->skip_mask || d->stall_ops ||
                     d->on_skip_event || d->on_skip_charge ||
                     d->skip_measure || d->skip_pending;
    int skip_active = d->skip_pending || d->skip_measure;
    int boot_iter = 0;   /* the reset wait's last op just looped (FFB_LO) */
    uint32_t n = 0;

    if (!d->decode_valid)
        refresh_decode(d);

    while (n < max_ops && !d->halted) {
        uint16_t pc = d->pc;
        uint16_t op;
        uint8_t kind;

        /* Build-time translation.  The special PCs (overlay loader entry,
         * skip entries, wait loops, charged stalls) stay with the interpreter;
         * a block is entered only when its whole instruction count fits the
         * caller's remaining budget. */
        if (d->xlat && !d->stall_ops && !d->ff_measuring &&
            !d->skip_pending && !d->skip_measure) {
            const svp_xlat_block_t *b =
                d->xlat->lookup(d->xlat, d->loaded_overlay, pc);

#ifdef SVP_PROFILE
            if (b && b->ops > max_ops - n)
                s_pf_bref++;
#endif
            if (b && b->ops <= max_ops - n) {
#ifdef SVP_PROFILE
                uint8_t pf_prev = pf_enter(SVP_PROF_XB);

                s_pf_blk++;
#endif
                /* Chain: a block's successor is entered without the lookup
                 * while it starts at the PC the block left and fits the
                 * budget.  A block cannot change the conditions tested
                 * above or the loaded overlay (docs/research/svp-chain.md),
                 * so they are not tested again.  SVP_XLAT_CHAIN=0 returns
                 * to the lookup after every block. */
                for (;;) {
                    const svp_xlat_block_t *nb;
#ifdef SVP_BODYPROF
                    uint32_t c0 = *(volatile uint32_t *)0xE0001004u;
                    unsigned arm = b->fn(d);

                    svp_bodyprof_cyc += *(volatile uint32_t *)0xE0001004u - c0;
                    svp_bodyprof_blk++;
#else
                    unsigned arm = b->fn(d);
#endif
                    n += b->ops;
                    if (!SVP_XLAT_CHAIN)
                        break;
                    nb = b->succ[arm];
                    if (!nb || nb->pc != d->pc || nb->ops > max_ops - n)
                        break;
#ifdef SVP_PROFILE
                    s_pf_blk++;
#endif
                    b = nb;
                }
#ifdef SVP_PROFILE
                pf_leave(pf_prev);
#endif
                continue;
            }
        }

#ifdef SVP_PROFILE
        {
            uint8_t pf_prev = pf_enter(SVP_PROF_INT);

            s_pf_iops++;
#endif
        if (pc < SVP_DSP_IRAM_WORDS) {
            kind = d->iram_kind[pc];
            op = d->iram[pc];
#ifdef MD_PROFILE
            d->prof_iram_fetch++;
#endif
        } else {
            op = (rom && pc < rom_words) ? rom[pc] : 0;
            kind = decode_kind(op);
            if ((uint16_t)(pc - FF0_LO) < (uint16_t)(FF0_HI - FF0_LO) ||
                (uint16_t)(pc - FF1_LO) < (uint16_t)(FF1_HI - FF1_LO))
                kind |= DK_FF;
#ifdef MD_PROFILE
            d->prof_rom_fetch++;
#endif
        }

        if (ff && pc == FFB_LO && boot_iter && !(d->st & 0x60u) &&
            !(d->pm_raw[0] & 2u)) {
            /* One iteration has just run in this call and nothing it reads
             * has changed: drop the whole iterations that fit. */
            uint32_t skip = ((max_ops - n) / FFB_LEN) * FFB_LEN;

            boot_iter = 0;
            if (skip) {
                d->op_count += skip;
                d->ops_skipped += skip;
                n += skip;
#ifdef SVP_PROFILE
                pf_leave(pf_prev);
#endif
                continue;
            }
        }
        if (slow) {
            /* Charged timing: spend ops without executing; the PC stays put. */
            if (charge && d->stall_ops) {
                uint32_t take = d->stall_ops;

                if (take > max_ops - n)
                    take = max_ops - n;
                d->op_count += take;
                d->stall_ops -= take;
                n += take;
#ifdef SVP_PROFILE
                pf_leave(pf_prev);
#endif
                continue;
            }

            /* Fast-forward wait loops (task 39).  Time one complete iteration
             * first: after it the loop's A/flags/PMC/PMAC state repeats, so
             * the remaining complete iterations can be dropped and only the
             * slice remainder has to run.  The iteration length comes from
             * that timed pass; the two loops are 8 and 3 ops in this ROM but
             * nothing here assumes it.  DK_FF marks a PC inside one of them,
             * so no range is scanned here. */
            if (ff && (d->ff_measuring || (kind & DK_FF))) {
                if (d->ff_measuring) {
                    const svp_ff_loop_t *l = &g_ff_loop[d->ff_meas_loop];

                    if (pc < l->lo || pc >= l->hi ||
                        !ff_loop_continues(d, l)) {
                        d->ff_measuring = 0;
                    } else if (pc == d->ff_meas_start &&
                               d->ff_meas_count > 0) {
                        uint32_t len = d->ff_meas_count;
                        uint32_t available = max_ops - n;
                        uint32_t skip = (available / len) * len;

                        d->ff_iter_len[d->ff_meas_loop] = (uint16_t)len;
                        d->ff_measuring = 0;
                        if (skip) {
                            d->op_count += skip;
                            d->ops_skipped += skip;
                            n += skip;
                        }
#ifdef SVP_PROFILE
                        pf_leave(pf_prev);
#endif
                        continue;
                    } else {
                        /* This op executes as part of the timed iteration. */
                        d->ff_meas_count++;
                    }
                } else {
                    unsigned idx = (pc >= FF1_LO) ? 1u : 0u;

                    if (ff_loop_continues(d, &g_ff_loop[idx])) {
                        d->ff_measuring = 1;
                        d->ff_meas_loop = (uint8_t)idx;
                        d->ff_meas_start = pc;
                        /* This op executes and is the iteration's first one. */
                        d->ff_meas_count = 1;
                    }
                }
            }
        }

        if (pc == 0x0481u) {
            /* Overlay loader entry.  The sequencer leaves the two-word ROM
             * header address in RAM1 word 0x00 (IRAM word 0x100). */
            uint16_t header = d->ram1[0];

            d->loaded_overlay = header;
            d->loaded_skippable = (uint8_t)(header == 0x1eb7u ||
                                            header == 0x229fu);
#ifdef MD_PROFILE
            if (d->hist && d->hist->enabled) {
                int k = hist_find_key(d->hist, header);

                if (k >= 0)
                    memset(d->hist->key[k].seen, 0,
                           sizeof(d->hist->key[k].seen));
            }
#endif
            if (slow && skipped_header(d, header)) {
                /* Do not copy the image.  Emulate the loader's `ret`.  A
                 * charge callback supplies the ops the full run spent in the
                 * whole segment the skip drops. */
                if (d->on_skip_charge)
                    svp_dsp_add_stall(d,
                                      d->on_skip_charge(d->skip_charge_ctx,
                                                        header));
                d->skip_pending = header;
                skip_active = 1;
                d->pc = stack_pop(d);
#ifdef SVP_PROFILE
                pf_leave(pf_prev);
#endif
                continue;
            }
            if (slow && !skip_mask && d->on_skip_event &&
                skippable_header(header)) {
                /* Full run: remember the hook point and measure until the
                 * overlay returns to the sequencer. */
                d->skip_measure = 1;
                d->skip_measure_wait = 1;
                d->skip_measure_loader_done = 0;
                d->skip_measure_seq_ops = 0;
                d->skip_measure_header = header;
                d->skip_measure_start = d->op_count;
                skip_active = 1;
            }
        }

        if (skip_active) {
            if (d->skip_pending && skip_entry_hit(d->skip_pending, pc)) {
                /* The overlay's tail at IRAM word 0x039e loads the return
                 * address the sequencer pushed; resume there directly. */
                skip_finish(d);
                skip_active = d->skip_measure;
#ifdef SVP_PROFILE
                pf_leave(pf_prev);
#endif
                continue;
            }

            if (d->skip_measure) {
                if (d->skip_measure_wait) {
                    /* At the entry the overlay's return address is in the slot
                     * the sequencer pushed; the tail's `ld PC,(r5)` uses it. */
                    if (skip_entry_hit(d->skip_measure_header, pc)) {
                        uint8_t slot = (uint8_t)d->ram1[0xf0];
                        d->skip_measure_target = d->ram1[slot];
                        d->skip_measure_wait = 0;
                        if (d->skip_measure_loader_done)
                            d->skip_measure_seq_ops =
                                d->op_count - d->skip_measure_loader_end;
                    }
                } else if (pc == d->skip_measure_target) {
                    if (d->on_skip_event) {
                        uint32_t ops = d->op_count - d->skip_measure_start;

                        /* The skip run still executes the sequencer ops after
                         * the loader's ret; leave those out of the charge. */
                        if (ops >= d->skip_measure_seq_ops)
                            ops -= d->skip_measure_seq_ops;
                        else
                            ops = 0;
                        d->on_skip_event(d->skip_event_ctx,
                                         d->skip_measure_header, ops);
                    }
                    d->skip_measure = 0;
                    skip_active = d->skip_pending;
                }
            }
        }

        d->op_count++;
        d->pc = (uint16_t)(pc + 1u);
        exec_decoded(d, (uint8_t)(kind & ~DK_FF), op);
        d->ops_interpreted++;
        boot_iter = pc == FFB_LO + FFB_LEN - 1u && d->pc == FFB_LO &&
                    rom && rom[FFB_LO] == 0x0038u &&
                    rom[FFB_LO + 1u] == 0xb802u &&
                    rom[FFB_LO + 2u] == 0x4d50u;
#ifdef MD_PROFILE
        if (d->hist && d->hist->enabled &&
            indirect_pc_write((uint8_t)(kind & ~DK_FF), op)) {
            uint16_t hdr = (pc < SVP_DSP_IRAM_WORDS) ? d->loaded_overlay
                                                      : 0xffffu;

            hist_indirect(d->hist, hdr, pc, d->pc);
        }
        if (d->hist && d->hist->enabled) {
            svp_pc_hist_t *h = d->hist;

            h->ops_total++;
            if (pc < SVP_DSP_IRAM_WORDS) {
                int k = hist_key_for(h, d->loaded_overlay);

                if (k >= 0) {
                    h->key[k].ops[pc]++;
                    h->key[k].seen[pc >> 3] |=
                        (uint8_t)(1u << (pc & 7u));
                }
            } else {
                h->rom_ops[pc]++;
            }
        }
#endif
        if (skip_active && d->skip_measure && !d->skip_measure_loader_done &&
            d->last_pc == 0x0889u) {
            /* The generic loader's `ret` at ROM word 0x0889. */
            d->skip_measure_loader_end = d->op_count;
            d->skip_measure_loader_done = 1;
        }
        if (d->loaded_skippable && d->last_pc < 0x400u)
            d->skipped_ops++;
#ifdef MD_PROFILE
        d->prof_by[profile_bucket(d, d->last_pc)]++;
        d->prof_ops++;
#endif
#ifdef SVP_PROFILE
        pf_leave(pf_prev);
        }
#endif
        n++;
    }
    return n;
}

uint32_t svp_dsp_run(svp_dsp_t *d, uint32_t max_ops)
{
#ifdef SVP_PROFILE
    uint32_t start = pf_run_begin();
    uint32_t n = run_loop(d, max_ops);

    pf_run_end(start);
    return n;
#else
    return run_loop(d, max_ops);
#endif
}

uint16_t svp_xlat_prog_read(svp_dsp_t *d, uint16_t addr, int fetch)
{
    return prog_read(d, addr, fetch);
}

uint16_t svp_xlat_pm_read(svp_dsp_t *d, unsigned i)
{
    return pm_read(d, i);
}

void svp_xlat_pm_write(svp_dsp_t *d, unsigned i, uint16_t value)
{
    pm_write(d, i, value);
}

void svp_xlat_pm_blind(svp_dsp_t *d, unsigned i, int write_access)
{
    pm_blind(d, i, write_access);
}

uint16_t svp_xlat_pmc_read(svp_dsp_t *d)
{
    return pmc_read(d);
}

void svp_xlat_pmc_write(svp_dsp_t *d, uint16_t value)
{
    pmc_write(d, value);
}

uint16_t svp_dsp_m68k_read(svp_dsp_t *d, uint32_t addr)
{
    switch (addr & 0x0eu) {
    case 0x0u:
    case 0x2u:
        return d->xst;
    case 0x4u: {
        uint16_t value = d->pm_raw[0];
        d->pm_raw[0] &= (uint16_t)~1u;
        return value;
    }
    default:
        return 0;
    }
}

void svp_dsp_m68k_write(svp_dsp_t *d, uint32_t addr, uint16_t value)
{
    switch (addr & 0x0eu) {
    case 0x0u:
    case 0x2u:
        d->xst = value;
        d->pm_raw[0] |= 2u;
        d->wait_state &= (uint16_t)~0x2000u;
        break;
    default:
        break;
    }
}
