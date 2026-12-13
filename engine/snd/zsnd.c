/*
 * zsnd.c - the Genesis sound side without the 68000.
 *
 * The sound model is md.c's MD_Z80 code (task 94), moved here so the cart
 * can run Virtua Racing's own Z80 driver from a recorded 68000 command log.
 * The 68000's byte writes are applied by zsnd_m68k_write(); zsnd_run_line()
 * gives the Z80 its 228 T-states and raises the IM 1 interrupt at line 224.
 */
#include "zsnd.h"

#include <string.h>

#if defined(__GNUC__)
#define ZSND_NOINLINE __attribute__((noinline))
#else
#define ZSND_NOINLINE
#endif

#define ZSND_TSTATES_PER_LINE 228u
/* The Z80's frame interrupt.  On the console it comes with the vertical
 * blank, line 224, and the game's sample feeder (68000, in its own blank
 * handler) runs some lines after the Z80's handler has started the next
 * 60-byte half of the stream, so it reads which half the Z80 is in.  Here
 * the 68000's handler reaches the feeder two lines after the blank (the
 * VDP's DMA takes no time in md.c), before the Z80 has moved on: it then
 * fills the wrong half and the stream stops after 360 samples (the sound
 * test's S.E. and VOICE rows, local/vrpace-1211a.log).  Raising the
 * interrupt 64 lines early puts the feeder well inside the half again;
 * the music's tick moves 4 ms with it.  docs/research/menus.md. */
#define ZSND_INT_LINE         160u
#define ZSND_INT_DATA         0xFFu

/* The DAC loop's code in sound RAM: caller loop 0x00D3-0x00E4 and the
 * sample routine 0x0A0D-0x0AB3.  A write there clears z->dac_ok. */
#define ZSND_DAC_CODE(a) ((uint32_t)(a) - 0xD3u < 0x12u || \
                          (uint32_t)(a) - 0xA0Du < 0xA7u)
/* The driver's main loop from 0x00A3 to the JP at 0x00E8 (zsnd_skip_idle's
 * fourth loop).  A write there clears z->poll_ok. */
#define ZSND_POLL_LO 0xA3u
#define ZSND_POLL_HI 0xEBu
#define ZSND_POLL_CODE(a) ((uint32_t)(a) - ZSND_POLL_LO < \
                           ZSND_POLL_HI - ZSND_POLL_LO)
#ifndef ZSND_DAC_FAST
#define ZSND_DAC_FAST 1
#endif

/* The YM timer clock is 7,670,453 Hz, the Z80's is 3,579,545 Hz, so one
 * Z80 T-state is 15/7 timer ticks.  Countdowns are kept in 1/15-tick units
 * (7 units per T-state) to keep both periods integral, as in md.c. */
static void zsnd_ym_update_periods(zsnd_t *z)
{
    z->ym_a_period = (uint32_t)(1024u - z->ym_na) * 144u * 15u;
    z->ym_b_period = (uint32_t)(256u - z->ym_nb) * 2304u * 15u;
}

static void zsnd_ym_advance(zsnd_t *z, uint32_t tstates)
{
    uint32_t units = tstates * 7u;

    if (z->ym_a_en) {
        if (units >= z->ym_a_rem) {
            z->ym_status |= 1u;
            z->ym_a_rem = z->ym_a_period;
        } else {
            z->ym_a_rem -= units;
        }
    }
    if (z->ym_b_en) {
        if (units >= z->ym_b_rem) {
            z->ym_status |= 2u;
            z->ym_b_rem = z->ym_b_period;
        } else {
            z->ym_b_rem -= units;
        }
    }
}

static uint8_t zsnd_ym_status(const zsnd_t *z)
{
    return (uint8_t)(z->ym_status & 0x03u); /* busy (bit 7) is always 0 */
}

static void zsnd_ym_reg_write(zsnd_t *z, uint8_t reg, uint8_t data)
{
    switch (reg) {
    case 0x24u:
        z->ym_na = (uint16_t)((z->ym_na & 0x300u) | data);
        zsnd_ym_update_periods(z);
        break;
    case 0x25u:
        z->ym_na = (uint16_t)((z->ym_na & 0xFFu) |
                              ((uint16_t)(data & 3u) << 8));
        zsnd_ym_update_periods(z);
        break;
    case 0x26u:
        z->ym_nb = data;
        zsnd_ym_update_periods(z);
        break;
    case 0x27u:
        if (data & 0x10u)
            z->ym_status &= (uint8_t)~1u;
        if (data & 0x20u)
            z->ym_status &= (uint8_t)~2u;
        if (data & 0x01u)
            z->ym_a_rem = z->ym_a_period;
        if (data & 0x02u)
            z->ym_b_rem = z->ym_b_period;
        z->ym_a_en = (uint8_t)((data & 0x04u) != 0u);
        z->ym_b_en = (uint8_t)((data & 0x08u) != 0u);
        break;
    default:
        break;
    }
}

static void zsnd_ym_write(zsnd_t *z, uint8_t port, uint8_t data)
{
    uint8_t part = (uint8_t)((port >> 1) & 1u);
    uint8_t reg;

    if ((port & 1u) == 0u) {
        z->ym_addr[part] = data;
        return;
    }
    reg = z->ym_addr[part];
    if (z->ym)
        z->ym(z->ctx, part, reg, data);
    zsnd_ym_reg_write(z, reg, data);
}

static uint8_t zsnd_z80_read(void *ctx, uint16_t addr)
{
    zsnd_t *z = (zsnd_t *)ctx;

    if (addr < 0x4000u)
        return z->zram[addr & 0x1FFFu];
    if (addr < 0x6000u)
        return zsnd_ym_status(z);
    if (addr < 0x6100u)
        return 0xFFu;
    if (addr == 0x7F11u)
        return 0xFFu;
    if (addr >= 0x8000u) {
        uint32_t a24 = ((uint32_t)z->z80_bank << 15) |
                       (uint32_t)(addr & 0x7FFFu);

        if (a24 < z->rom_bytes)
            return z->rom[a24];
        return 0xFFu;
    }
    return 0xFFu;
}

static void zsnd_z80_write(void *ctx, uint16_t addr, uint8_t value)
{
    zsnd_t *z = (zsnd_t *)ctx;

    if (addr < 0x4000u) {
        z->zram[addr & 0x1FFFu] = value;
        if (ZSND_DAC_CODE(addr & 0x1FFFu))
            z->dac_ok = 0;
        if (ZSND_POLL_CODE(addr & 0x1FFFu))
            z->poll_ok = 0;
        return;
    }
    if (addr < 0x6000u) {
        zsnd_ym_write(z, (uint8_t)(addr & 3u), value);
        return;
    }
    if (addr < 0x6100u) {
        z->z80_bank = (uint16_t)(((z->z80_bank << 1) |
                                  (uint16_t)(value & 1u)) & 0x1FFu);
        return;
    }
    if (addr == 0x7F11u)
        return; /* PSG write: counted by the host, not synthesised here */
}

static uint8_t zsnd_z80_port_in(z80 *zz, uint8_t port)
{
    (void)zz;
    (void)port;
    return 0xFFu;
}

static void zsnd_z80_port_out(z80 *zz, uint8_t port, uint8_t value)
{
    (void)zz;
    (void)port;
    (void)value;
}

static void zsnd_z80_reset_cpu(zsnd_t *z)
{
    z80_init(&z->z80);
    z->z80.read_byte = zsnd_z80_read;
    z->z80.write_byte = zsnd_z80_write;
    z->z80.port_in = zsnd_z80_port_in;
    z->z80.port_out = zsnd_z80_port_out;
    z->z80.userdata = z;
    z->z80_ts = 0;
}

void zsnd_init(zsnd_t *z, const uint8_t *rom, uint32_t rom_bytes,
               void (*ym)(void *ctx, uint8_t part, uint8_t reg,
                          uint8_t data),
               void *ctx)
{
    memset(z, 0, sizeof(*z));
    z->rom = rom;
    z->rom_bytes = rom_bytes > ZSND_ROM_MAX_BYTES ? ZSND_ROM_MAX_BYTES
                                                  : rom_bytes;
    z->ym = ym;
    z->ctx = ctx;

    zsnd_z80_reset_cpu(z);
    z->z80_reset = 1; /* power-up: the 68000 holds the Z80 in reset */
    z->z80_busreq = 0;
    z->z80_bank = 0;
    z->ym_na = 0;
    z->ym_nb = 0;
    z->ym_status = 0;
    z->ym_a_en = 0;
    z->ym_b_en = 0;
    z->ym_addr[0] = 0;
    z->ym_addr[1] = 0;
    zsnd_ym_update_periods(z);
    z->ym_a_rem = z->ym_a_period;
    z->ym_b_rem = z->ym_b_period;
}

static void zsnd_control_write(zsnd_t *z, uint32_t a, uint16_t value)
{
    if (a == 0xA11100u) {
        z->z80_busreq = (uint8_t)((value & 0x100u) != 0u);
        return;
    }
    if (a == 0xA11200u) {
        if (value & 0x100u) {
            if (z->z80_reset) {
                z->z80_reset = 0;
                zsnd_z80_reset_cpu(z);
            }
        } else {
            z->z80_reset = 1;
        }
    }
}

/* A 16-bit control write is logged as two byte records, high byte first.
 * md.c applies the 16-bit value once, and only bit 8 (the high byte's bit 0)
 * matters, so the second record of a pair must not be applied again.  A lone
 * byte write to the low address still takes md.c's byte-write path. */
static void zsnd_control_byte(zsnd_t *z, uint32_t a, uint8_t data)
{
    uint8_t which = (a == 0xA11200u || a == 0xA11201u) ? 1u : 0u;
    uint32_t base = which ? 0xA11200u : 0xA11100u;

    if (a == base + 1u) {
        if (z->ctl_pending && z->ctl_which == which) {
            z->ctl_pending = 0;
            return;
        }
        z->ctl_pending = 0;
        zsnd_control_write(z, base, (uint16_t)((uint16_t)data << 8));
        return;
    }
    z->ctl_pending = 1;
    z->ctl_which = which;
    zsnd_control_write(z, base, (uint16_t)((uint16_t)data << 8));
}

void zsnd_m68k_write(zsnd_t *z, uint32_t addr, uint8_t data)
{
    uint32_t a = addr & 0xFFFFFFu;

    if (z->def_n != 0u) {
        /* The put-off lines come before this write; z->line is the
         * caller's, the line of the write. */
        uint16_t line = z->line;

        zsnd_sync(z);
        z->line = line;
    }

    if (a >= 0xA04000u && a <= 0xA04003u) {
        z->ctl_pending = 0;
        zsnd_ym_write(z, (uint8_t)(a & 3u), data);
        return;
    }
    if (a >= 0xA00000u && a < 0xA10000u) {
        z->ctl_pending = 0;
        z->zram[a & 0x1FFFu] = data;
        if (ZSND_DAC_CODE(a & 0x1FFFu))
            z->dac_ok = 0;
        if (ZSND_POLL_CODE(a & 0x1FFFu))
            z->poll_ok = 0;
        return;
    }
    if (a == 0xA11100u || a == 0xA11101u ||
        a == 0xA11200u || a == 0xA11201u) {
        zsnd_control_byte(z, a, data);
    }
}

/* Idle skipping (exact).  Within one line nothing outside the Z80 changes
 * its RAM: the 68000's writes and the interrupt arrive between lines.  So
 * two busy loops can run whole iterations at once, up to the line budget:
 *   LD A,(nn) / OR A / JP Z,self   with (nn) = 0 in sound RAM (polling)
 *   DJNZ self                       with B > 1 (delay)
 * The skipped iterations change only cyc, R and (for DJNZ) B; the last
 * iteration always runs normally.  Only with no interrupt pending, no EI
 * delay and both YM timers off (the timer model registers one overflow per
 * step, so a bulk advance could differ). */
#ifndef ZSND_IDLE_SKIP
#define ZSND_IDLE_SKIP 1
#endif

#if ZSND_IDLE_SKIP
static void zsnd_add_r(z80 *c, uint32_t n)
{
    c->r = (uint8_t)((c->r & 0x80u) | ((c->r + n) & 0x7Fu));
}

/* The main loop's bytes are checked by hash, once until something writes
 * there, so that no driver code is in this file. */
#define ZSND_POLL_HASH 0xFB10A7AA26B6434Full
static int zsnd_poll_code_ok(zsnd_t *z)
{
    uint64_t h = 14695981039346656037ull;
    uint32_t a;

    if (z->poll_ok)
        return z->poll_ok == 1u;
    for (a = ZSND_POLL_LO; a < ZSND_POLL_HI; a++)
        h = (h ^ z->zram[a]) * 1099511628211ull;
    z->poll_ok = (h == ZSND_POLL_HASH) ? 1u : 2u;
    return z->poll_ok == 1u;
}

static ZSND_NOINLINE int zsnd_skip_idle(zsnd_t *z, uint64_t end)
{
    z80 *c = &z->z80;
    uint16_t pc = c->pc;
    uint8_t op;
    uint64_t cyc = (uint64_t)c->cyc;

    if (c->int_pending || c->nmi_pending || c->iff_delay || c->halted ||
        z->ym_a_en || z->ym_b_en || pc >= 0x2000u - 8u)
        return 0;
    op = z->zram[pc];
    /* The driver's main loop while it has a sound going but nothing to do:
     * from 0x00A3 it reads 0x1F83 (not 0: stay in this loop), 0x1F96 (0: no
     * sample to play), HL from 0x1F85 and, by L against 0xBC, 0x1FA9 or
     * 0x1FAA (0: nothing yet), then jumps back through 0x00E8.  Fourteen
     * instructions, 128 T-states, no write: only the interrupt or the 68000
     * can end it.  After a whole pass A is 0 with OR A's flags, HL is the
     * word at 0x1F85 and WZ is the last jump's target. */
    if (pc == ZSND_POLL_LO && zsnd_poll_code_ok(z)) {
        const uint64_t per = 128u;
        uint8_t l = z->zram[0x1F85u];
        uint64_t k;

        if (z->zram[0x1F83u] == 0u || z->zram[0x1F96u] != 0u ||
            z->zram[l >= 0xBCu ? 0x1FAAu : 0x1FA9u] != 0u || end <= cyc)
            return 0;
        k = (end - cyc - 1u) / per;
        if (k < 1u)
            return 0;
        c->cyc = (unsigned long)(cyc + k * per);
        zsnd_add_r(c, (uint32_t)(14u * k));
        c->a = 0u;
        c->l = l;
        c->h = z->zram[0x1F86u];
        c->mem_ptr = ZSND_POLL_LO;
        c->sf = 0; c->zf = 1; c->yf = 0; c->hf = 0; c->xf = 0; c->pf = 1;
        c->nf = 0; c->cf = 0;
        return 1;
    }
    if (op == 0x3Au && z->zram[pc + 3u] == 0xB7u && z->zram[pc + 4u] == 0xCAu &&
        (uint16_t)(z->zram[pc + 5u] | (z->zram[pc + 6u] << 8)) == pc) {
        uint16_t a = (uint16_t)(z->zram[pc + 1u] | (z->zram[pc + 2u] << 8));
        const uint64_t per = 13u + 4u + 10u;
        uint64_t k;

        if (a >= 0x4000u || z->zram[a & 0x1FFFu] != 0u || end <= cyc)
            return 0;
        /* Skip every whole pass that ends before the slice does (end > cyc
         * here): after k passes cyc + k * per <= end - 1, so the normal loop
         * would have started and finished each of them too. */
        k = (end - cyc - 1u) / per;
        if (k < 1u)
            return 0;
        c->cyc = (unsigned long)(cyc + k * per);
        zsnd_add_r(c, (uint32_t)(3u * k));
        c->a = 0u;
        c->mem_ptr = pc;
        c->sf = 0; c->zf = 1; c->yf = 0; c->hf = 0; c->xf = 0; c->pf = 1;
        c->nf = 0; c->cf = 0;
        zsnd_ym_advance(z, (uint32_t)(k * per));
        return 1;
    }
    if (op == 0x10u && z->zram[pc + 1u] == 0xFEu && c->b > 2u) {
        const uint64_t per = 13u;
        uint64_t k = (end > cyc) ? (end - cyc) / per : 0u;

        if (k > (uint64_t)c->b - 2u)
            k = (uint64_t)c->b - 2u;
        if (k < 1u)
            return 0;
        c->cyc = (unsigned long)(cyc + k * per);
        c->b = (uint8_t)(c->b - k);
        c->mem_ptr = pc;
        zsnd_add_r(c, (uint32_t)k);
        zsnd_ym_advance(z, (uint32_t)(k * per));
        return 1;
    }
    /* LD (HL),A / INC HL / DJNZ -4 (fill), HL and the bytes it fills in
     * sound RAM and clear of the loop itself. */
    if (op == 0x77u && z->zram[pc + 1u] == 0x23u && z->zram[pc + 2u] == 0x10u &&
        z->zram[pc + 3u] == 0xFCu && c->b > 2u) {
        const uint64_t per = 7u + 6u + 13u;
        uint16_t hl = (uint16_t)((c->h << 8) | c->l);
        uint64_t k = (end > cyc) ? (end - cyc) / per : 0u;
        uint32_t i;

        if (k > (uint64_t)c->b - 2u)
            k = (uint64_t)c->b - 2u;
        if (k < 1u || (uint32_t)hl + k > 0x2000u ||
            ((uint32_t)hl < (uint32_t)pc + 4u && (uint32_t)hl + k > pc))
            return 0;
        for (i = 0; i < k; i++)
            z->zram[hl + i] = c->a;
        z->dac_ok = 0;   /* the fill may have written checked code */
        z->poll_ok = 0;
        hl = (uint16_t)(hl + k);
        c->h = (uint8_t)(hl >> 8);
        c->l = (uint8_t)hl;
        c->cyc = (unsigned long)(cyc + k * per);
        c->b = (uint8_t)(c->b - k);
        c->mem_ptr = pc;
        zsnd_add_r(c, (uint32_t)(3u * k));
        zsnd_ym_advance(z, (uint32_t)(k * per));
        return 1;
    }
    return 0;
}
#endif /* ZSND_IDLE_SKIP */

#if ZSND_DAC_FAST
/* DAC loop fast path (exact).  Virtua Racing's sound driver plays DAC samples
 * with a call loop at 0x00D3 and a routine at 0x0A0D (two YM 0x2A writes,
 * two DJNZ delays).  When those bytes are the known ones, run instructions in
 * that range here instead of through z80_step: the same instructions, the
 * same flags/MEMPTR/R/cycles, memory and YM access through the same
 * zsnd_z80_read/write, stopping exactly where the interpreter would (before
 * the first instruction that starts at or after `end`).  Anything not
 * listed ends the run and is left to the interpreter. */
#define ZSND_DAC_HASH 0x3A299453EFA05362ull

static int zsnd_dac_code_ok(zsnd_t *z)
{
    uint64_t h = 14695981039346656037ull;
    uint32_t a;

    if (z->dac_ok)
        return z->dac_ok == 1u;
    for (a = 0xD3u; a <= 0xE4u; a++)
        h = (h ^ z->zram[a]) * 1099511628211ull;
    for (a = 0xA0Du; a <= 0xAB3u; a++)
        h = (h ^ z->zram[a]) * 1099511628211ull;
    z->dac_ok = (h == ZSND_DAC_HASH) ? 1u : 2u;
    return z->dac_ok == 1u;
}

static void zf_logic(z80 *c, uint8_t r, uint8_t h)
{
    uint8_t p = r ^ (r >> 4);

    p ^= p >> 2;
    p ^= p >> 1;
    c->sf = r >> 7; c->zf = r == 0; c->hf = h; c->pf = !(p & 1u);
    c->nf = 0; c->cf = 0; c->xf = (r >> 3) & 1u; c->yf = (r >> 5) & 1u;
    c->a = r;
}

/* z80.c addb() for a + b, and subb() for a - b (flags only differ in H/C/N) */
static uint8_t zf_add(z80 *c, uint8_t a, uint8_t b, int sub)
{
    unsigned s = (unsigned)a + (sub ? (uint8_t)~b : b) + (sub ? 1u : 0u);
    uint8_t r = (uint8_t)s;
    uint8_t x = (uint8_t)(r ^ a ^ (sub ? (uint8_t)~b : b));

    c->sf = r >> 7; c->zf = r == 0;
    c->hf = ((x >> 4) & 1u) ^ (sub ? 1u : 0u);
    c->pf = ((x >> 7) & 1u) != ((s >> 8) & 1u);
    c->cf = ((s >> 8) & 1u) ^ (sub ? 1u : 0u);
    c->nf = sub ? 1 : 0;
    c->xf = (r >> 3) & 1u; c->yf = (r >> 5) & 1u;
    return r;
}

static ZSND_NOINLINE int zsnd_fast_dac(zsnd_t *z, uint64_t end)
{
    z80 *c = &z->z80;
    uint64_t cyc = (uint64_t)c->cyc;
    uint16_t pc = c->pc;
    uint32_t n = 0;
    uint16_t sp;

    if (c->int_pending || c->nmi_pending || c->iff_delay || c->halted ||
        z->ym_a_en || z->ym_b_en || cyc >= end || !ZSND_DAC_CODE(pc) ||
        !zsnd_dac_code_ok(z))
        return 0;
    while (cyc < end && ZSND_DAC_CODE(pc)) {
        const uint8_t *m = z->zram + pc;
        uint16_t nn = (uint16_t)(m[1] | (m[2] << 8));
        uint16_t hl = (uint16_t)((c->h << 8) | c->l);
        uint8_t t;

        switch (m[0]) {
        case 0x00: cyc += 4; pc += 1; break;                      /* NOP */
        case 0x3A: c->a = zsnd_z80_read(z, nn); c->mem_ptr = (uint16_t)(nn + 1u);
                   cyc += 13; pc += 3; break;                     /* LD A,(nn) */
        case 0x32: zsnd_z80_write(z, nn, c->a);
                   c->mem_ptr = (uint16_t)((c->a << 8) | ((nn + 1u) & 0xFFu));
                   cyc += 13; pc += 3; break;                     /* LD (nn),A */
        case 0x2A: c->l = zsnd_z80_read(z, nn);
                   c->h = zsnd_z80_read(z, (uint16_t)(nn + 1u));
                   c->mem_ptr = (uint16_t)(nn + 1u); cyc += 16; pc += 3; break;
        case 0x22: zsnd_z80_write(z, nn, c->l);
                   zsnd_z80_write(z, (uint16_t)(nn + 1u), c->h);
                   c->mem_ptr = (uint16_t)(nn + 1u); cyc += 16; pc += 3; break;
        case 0x47: c->b = c->a; cyc += 4; pc += 1; break;         /* LD B,A */
        case 0x4F: c->c = c->a; cyc += 4; pc += 1; break;         /* LD C,A */
        case 0x6F: c->l = c->a; cyc += 4; pc += 1; break;         /* LD L,A */
        case 0x7D: c->a = c->l; cyc += 4; pc += 1; break;         /* LD A,L */
        case 0x7C: c->a = c->h; cyc += 4; pc += 1; break;         /* LD A,H */
        case 0x79: c->a = c->c; cyc += 4; pc += 1; break;         /* LD A,C */
        case 0x7E: c->a = zsnd_z80_read(z, hl); cyc += 7; pc += 1; break;
        case 0x26: c->h = m[1]; cyc += 7; pc += 2; break;         /* LD H,n */
        case 0x3E: c->a = m[1]; cyc += 7; pc += 2; break;         /* LD A,n */
        case 0xE6: zf_logic(c, c->a & m[1], 1); cyc += 7; pc += 2; break;
        case 0xB7: zf_logic(c, c->a, 0); cyc += 4; pc += 1; break;   /* OR A */
        case 0xB4: zf_logic(c, c->a | c->h, 0); cyc += 4; pc += 1; break;
        case 0xD6: c->a = zf_add(c, c->a, m[1], 1); cyc += 7; pc += 2; break;
        case 0xFE: zf_add(c, c->a, m[1], 1);                      /* CP n */
                   c->yf = (m[1] >> 5) & 1u; c->xf = (m[1] >> 3) & 1u;
                   cyc += 7; pc += 2; break;
        case 0x86: c->a = zf_add(c, c->a, zsnd_z80_read(z, hl), 0);
                   cyc += 7; pc += 1; break;                      /* ADD A,(HL) */
        case 0x3C: t = c->cf;                                     /* INC A */
                   c->a = zf_add(c, c->a, 1, 0); c->cf = t;
                   cyc += 4; pc += 1; break;
        case 0x0F: c->cf = c->a & 1u; c->a = (uint8_t)((c->a >> 1) | (c->cf << 7));
                   c->nf = 0; c->hf = 0; c->xf = (c->a >> 3) & 1u;
                   c->yf = (c->a >> 5) & 1u; cyc += 4; pc += 1; break;
        case 0x2B: hl--; c->h = (uint8_t)(hl >> 8); c->l = (uint8_t)hl;
                   cyc += 6; pc += 1; break;
        case 0x23: hl++; c->h = (uint8_t)(hl >> 8); c->l = (uint8_t)hl;
                   cyc += 6; pc += 1; break;
        case 0xF3: c->iff1 = 0; c->iff2 = 0; cyc += 4; pc += 1; break;
        case 0xFB: c->iff1 = 1; c->iff2 = 1; cyc += 4; pc += 1; break; /* EI */
        case 0xCA: c->mem_ptr = nn; pc = c->zf ? nn : (uint16_t)(pc + 3u);
                   cyc += 10; break;
        case 0xC2: c->mem_ptr = nn; pc = !c->zf ? nn : (uint16_t)(pc + 3u);
                   cyc += 10; break;
        case 0xD2: c->mem_ptr = nn; pc = !c->cf ? nn : (uint16_t)(pc + 3u);
                   cyc += 10; break;
        case 0xDA: c->mem_ptr = nn; pc = c->cf ? nn : (uint16_t)(pc + 3u);
                   cyc += 10; break;
        case 0xC3: c->mem_ptr = nn; pc = nn; cyc += 10; break;
        case 0xCD: sp = (uint16_t)(c->sp - 2u); c->sp = sp;
                   zsnd_z80_write(z, sp, (uint8_t)((pc + 3u) & 0xFFu));
                   zsnd_z80_write(z, (uint16_t)(sp + 1u), (uint8_t)((pc + 3u) >> 8));
                   c->mem_ptr = nn; pc = nn; cyc += 17; break;
        case 0xC9: sp = c->sp; c->sp = (uint16_t)(sp + 2u);
                   pc = (uint16_t)(zsnd_z80_read(z, sp) |
                                   (zsnd_z80_read(z, (uint16_t)(sp + 1u)) << 8));
                   c->mem_ptr = pc; cyc += 10; break;
        case 0x10: {                                              /* DJNZ self */
            uint64_t rem = c->b ? c->b : 256u;

            if (m[1] != 0xFEu)
                goto out;
            if (cyc + 13u * (rem - 1u) < end) { /* the last pass starts in time */
                cyc += 13u * (rem - 1u) + 8u;
                n += (uint32_t)rem;
                c->b = 0;
                if (rem > 1u)
                    c->mem_ptr = pc;
                pc += 2;
            } else {                            /* slice ends inside the delay */
                uint64_t p = (end - cyc + 12u) / 13u;

                cyc += 13u * p;
                n += (uint32_t)p;
                c->b = (uint8_t)(rem - p);
                c->mem_ptr = pc;
            }
            continue;
        }
        default:
            goto out;
        }
        n++;
    }
out:
    if (n == 0)
        return 0;
    c->pc = pc;
    c->cyc = (unsigned long)cyc;
    c->r = (uint8_t)((c->r & 0x80u) | ((c->r + n) & 0x7Fu));
    return 1;
}
#endif /* ZSND_DAC_FAST */

void zsnd_run_line(zsnd_t *z, uint16_t line)
{
    uint32_t budget = ZSND_TSTATES_PER_LINE;
    uint64_t before;
    uint64_t used;

    z->line = line;
    if (line == ZSND_INT_LINE && !z->z80_reset)
        z80_gen_int(&z->z80, ZSND_INT_DATA);

    if (z->z80_reset || z->z80_busreq) {
        zsnd_ym_advance(z, budget);
        return;
    }
    z->z80_ts += budget;
    /* Where the Z80's own counter is 32 bits (the cartridge), it would wrap
     * after 2^32 T-states, twenty minutes of sound, while z80_ts went on:
     * the loop below would then run the Z80 for 2^32 T-states in one line.
     * Move both back together long before that; only their difference is
     * used. */
    if (sizeof(z->z80.cyc) < sizeof(uint64_t) &&
        z->z80_ts >= 0xC0000000u && z->z80.cyc >= 0x80000000ul) {
        z->z80_ts -= 0x80000000u;
        z->z80.cyc -= 0x80000000ul;
    }
    before = (uint64_t)z->z80.cyc;
    while ((uint64_t)z->z80.cyc < z->z80_ts) {
        uint64_t step_before;

        /* Both shortcuts need the YM timers off, and each needs the PC at
         * its own code; testing that here keeps the two calls, and their
         * longer tests, out of the ordinary instruction's path.  The tests
         * repeat conditions the functions make themselves. */
        if (!(z->ym_a_en | z->ym_b_en)) {
            uint16_t pc = z->z80.pc;

#if ZSND_DAC_FAST
            if (ZSND_DAC_CODE(pc) && zsnd_fast_dac(z, z->z80_ts))
                continue;
#endif
#if ZSND_IDLE_SKIP
            if (pc < 0x2000u - 8u) {
                uint8_t op = z->zram[pc];

                if ((op == 0x3Au || op == 0x10u || op == 0x77u) &&
                    zsnd_skip_idle(z, z->z80_ts))
                    continue;
            }
#endif
        }
        step_before = (uint64_t)z->z80.cyc;
        z80_step(&z->z80);
        zsnd_ym_advance(z,
                        (uint32_t)((uint64_t)z->z80.cyc - step_before));
    }
    used = (uint64_t)z->z80.cyc - before;
    if (used < budget)
        zsnd_ym_advance(z, (uint32_t)(budget - used));
}

void zsnd_defer_line(zsnd_t *z, uint16_t line)
{
    if (line == ZSND_INT_LINE) {
        zsnd_sync(z);
        zsnd_run_line(z, line);
        return;
    }
    if (z->def_n == 0u)
        z->def_first = line;
    z->def_n++;
}

void zsnd_sync(zsnd_t *z)
{
    while (z->def_n != 0u) {
#if ZSND_IDLE_SKIP
        /* With the timers off nothing happens at a line's end, so a wait
         * loop can be skipped up to the end of the last put-off line (the
         * skip is exact for any end).  Lines that finished inside the skip
         * are done; the one it stopped in runs normally below.  cyc >=
         * z80_ts here: the previous line ran until that was so. */
        if (z->def_n >= 2u && !z->z80_reset && !z->z80_busreq &&
            !(z->ym_a_en | z->ym_b_en) &&
            z->z80_ts < 0xC0000000u - 262u * ZSND_TSTATES_PER_LINE &&
            (uint64_t)z->z80.cyc >= z->z80_ts &&
            zsnd_skip_idle(z, z->z80_ts +
                              (uint64_t)z->def_n * ZSND_TSTATES_PER_LINE)) {
            uint32_t done = (uint32_t)(((uint64_t)z->z80.cyc - z->z80_ts) /
                                       ZSND_TSTATES_PER_LINE);

            if (done >= z->def_n)
                done = z->def_n - 1u;
            z->z80_ts += (uint64_t)done * ZSND_TSTATES_PER_LINE;
            z->def_first = (uint16_t)((z->def_first + done) % 262u);
            z->def_n = (uint16_t)(z->def_n - done);
        }
#endif
        {
            uint16_t line = z->def_first;

            z->def_first = (uint16_t)((line + 1u) % 262u);
            z->def_n--;
            zsnd_run_line(z, line);
        }
    }
}

/* ------------------------------------------------------------------ */
/* sound-side state (task 103)                                        */
/* ------------------------------------------------------------------ */

/* Every saved field, in order.  cyc and z80_ts are 64-bit on the PC's
 * 64-bit unsigned long/uint64_t and on the cartridge's 32-bit long, so the
 * stream does not depend on the host's word size. */
#define ZSND_STATE_BYTES \
    (8u + 5u * 2u + 7u + 8u + 2u + 1u + 1u + 1u + 1u + 5u + \
     ZSND_ZRAM_BYTES + 2u + 1u + 1u + 8u + 2u + 1u + 2u + 1u + \
     4u * 4u + 1u + 1u + 1u + 1u)

static void zsnd_sw8(uint8_t *p, uint32_t *o, uint8_t v)
{
    p[(*o)++] = v;
}

static void zsnd_sw16(uint8_t *p, uint32_t *o, uint16_t v)
{
    zsnd_sw8(p, o, (uint8_t)(v & 0xFFu));
    zsnd_sw8(p, o, (uint8_t)(v >> 8));
}

static void zsnd_sw32(uint8_t *p, uint32_t *o, uint32_t v)
{
    zsnd_sw8(p, o, (uint8_t)(v & 0xFFu));
    zsnd_sw8(p, o, (uint8_t)((v >> 8) & 0xFFu));
    zsnd_sw8(p, o, (uint8_t)((v >> 16) & 0xFFu));
    zsnd_sw8(p, o, (uint8_t)((v >> 24) & 0xFFu));
}

static void zsnd_sw64(uint8_t *p, uint32_t *o, uint64_t v)
{
    zsnd_sw8(p, o, (uint8_t)(v & 0xFFu));
    zsnd_sw8(p, o, (uint8_t)((v >> 8) & 0xFFu));
    zsnd_sw8(p, o, (uint8_t)((v >> 16) & 0xFFu));
    zsnd_sw8(p, o, (uint8_t)((v >> 24) & 0xFFu));
    zsnd_sw8(p, o, (uint8_t)((v >> 32) & 0xFFu));
    zsnd_sw8(p, o, (uint8_t)((v >> 40) & 0xFFu));
    zsnd_sw8(p, o, (uint8_t)((v >> 48) & 0xFFu));
    zsnd_sw8(p, o, (uint8_t)((v >> 56) & 0xFFu));
}

typedef struct {
    const uint8_t *p;
    uint32_t off;
} zsnd_sr_t;

static uint8_t zsnd_sr8(zsnd_sr_t *r)
{
    return r->p[r->off++];
}

static uint16_t zsnd_sr16(zsnd_sr_t *r)
{
    uint16_t v = (uint16_t)zsnd_sr8(r);

    v = (uint16_t)(v | (uint16_t)((uint16_t)zsnd_sr8(r) << 8));
    return v;
}

static uint32_t zsnd_sr32(zsnd_sr_t *r)
{
    uint32_t v = (uint32_t)zsnd_sr8(r);

    v |= (uint32_t)zsnd_sr8(r) << 8;
    v |= (uint32_t)zsnd_sr8(r) << 16;
    v |= (uint32_t)zsnd_sr8(r) << 24;
    return v;
}

static uint64_t zsnd_sr64(zsnd_sr_t *r)
{
    uint64_t v = (uint64_t)zsnd_sr8(r);

    v |= (uint64_t)zsnd_sr8(r) << 8;
    v |= (uint64_t)zsnd_sr8(r) << 16;
    v |= (uint64_t)zsnd_sr8(r) << 24;
    v |= (uint64_t)zsnd_sr8(r) << 32;
    v |= (uint64_t)zsnd_sr8(r) << 40;
    v |= (uint64_t)zsnd_sr8(r) << 48;
    v |= (uint64_t)zsnd_sr8(r) << 56;
    return v;
}

uint32_t zsnd_state_bytes(void)
{
    return (uint32_t)ZSND_STATE_BYTES;
}

void zsnd_save(const zsnd_t *z, uint8_t *out)
{
    uint32_t o = 0;
    uint8_t flags;
    uint32_t i;

    if (!z || !out)
        return;
    zsnd_sw64(out, &o, (uint64_t)z->z80.cyc);
    zsnd_sw16(out, &o, z->z80.pc);
    zsnd_sw16(out, &o, z->z80.sp);
    zsnd_sw16(out, &o, z->z80.ix);
    zsnd_sw16(out, &o, z->z80.iy);
    zsnd_sw16(out, &o, z->z80.mem_ptr);
    zsnd_sw8(out, &o, z->z80.a);
    zsnd_sw8(out, &o, z->z80.b);
    zsnd_sw8(out, &o, z->z80.c);
    zsnd_sw8(out, &o, z->z80.d);
    zsnd_sw8(out, &o, z->z80.e);
    zsnd_sw8(out, &o, z->z80.h);
    zsnd_sw8(out, &o, z->z80.l);
    zsnd_sw8(out, &o, z->z80.a_);
    zsnd_sw8(out, &o, z->z80.b_);
    zsnd_sw8(out, &o, z->z80.c_);
    zsnd_sw8(out, &o, z->z80.d_);
    zsnd_sw8(out, &o, z->z80.e_);
    zsnd_sw8(out, &o, z->z80.h_);
    zsnd_sw8(out, &o, z->z80.l_);
    zsnd_sw8(out, &o, z->z80.f_);
    zsnd_sw8(out, &o, z->z80.i);
    zsnd_sw8(out, &o, z->z80.r);
    flags = (uint8_t)((z->z80.sf ? 0x01u : 0u) |
                      (z->z80.zf ? 0x02u : 0u) |
                      (z->z80.yf ? 0x04u : 0u) |
                      (z->z80.hf ? 0x08u : 0u) |
                      (z->z80.xf ? 0x10u : 0u) |
                      (z->z80.pf ? 0x20u : 0u) |
                      (z->z80.nf ? 0x40u : 0u) |
                      (z->z80.cf ? 0x80u : 0u));
    zsnd_sw8(out, &o, flags);
    zsnd_sw8(out, &o, z->z80.iff_delay);
    zsnd_sw8(out, &o, z->z80.interrupt_mode);
    zsnd_sw8(out, &o, z->z80.int_data);
    zsnd_sw8(out, &o, z->z80.iff1 ? 1u : 0u);
    zsnd_sw8(out, &o, z->z80.iff2 ? 1u : 0u);
    zsnd_sw8(out, &o, z->z80.halted ? 1u : 0u);
    zsnd_sw8(out, &o, z->z80.int_pending ? 1u : 0u);
    zsnd_sw8(out, &o, z->z80.nmi_pending ? 1u : 0u);
    for (i = 0; i < ZSND_ZRAM_BYTES; i++)
        zsnd_sw8(out, &o, z->zram[i]);
    zsnd_sw16(out, &o, z->z80_bank);
    zsnd_sw8(out, &o, z->z80_reset);
    zsnd_sw8(out, &o, z->z80_busreq);
    zsnd_sw64(out, &o, z->z80_ts);
    zsnd_sw8(out, &o, z->ym_addr[0]);
    zsnd_sw8(out, &o, z->ym_addr[1]);
    zsnd_sw8(out, &o, z->ym_status);
    zsnd_sw16(out, &o, z->ym_na);
    zsnd_sw8(out, &o, z->ym_nb);
    zsnd_sw32(out, &o, z->ym_a_rem);
    zsnd_sw32(out, &o, z->ym_b_rem);
    zsnd_sw32(out, &o, z->ym_a_period);
    zsnd_sw32(out, &o, z->ym_b_period);
    zsnd_sw8(out, &o, z->ym_a_en);
    zsnd_sw8(out, &o, z->ym_b_en);
    zsnd_sw8(out, &o, z->ctl_pending);
    zsnd_sw8(out, &o, z->ctl_which);
}

int zsnd_load(zsnd_t *z, const uint8_t *in, uint32_t n)
{
    zsnd_sr_t r;
    uint8_t flags;
    uint32_t i;

    if (z)
        z->def_n = 0;
    if (!z || !in || n != zsnd_state_bytes())
        return -1;
    r.p = in;
    r.off = 0;
    z->z80.cyc = (unsigned long)zsnd_sr64(&r);
    z->z80.pc = zsnd_sr16(&r);
    z->z80.sp = zsnd_sr16(&r);
    z->z80.ix = zsnd_sr16(&r);
    z->z80.iy = zsnd_sr16(&r);
    z->z80.mem_ptr = zsnd_sr16(&r);
    z->z80.a = zsnd_sr8(&r);
    z->z80.b = zsnd_sr8(&r);
    z->z80.c = zsnd_sr8(&r);
    z->z80.d = zsnd_sr8(&r);
    z->z80.e = zsnd_sr8(&r);
    z->z80.h = zsnd_sr8(&r);
    z->z80.l = zsnd_sr8(&r);
    z->z80.a_ = zsnd_sr8(&r);
    z->z80.b_ = zsnd_sr8(&r);
    z->z80.c_ = zsnd_sr8(&r);
    z->z80.d_ = zsnd_sr8(&r);
    z->z80.e_ = zsnd_sr8(&r);
    z->z80.h_ = zsnd_sr8(&r);
    z->z80.l_ = zsnd_sr8(&r);
    z->z80.f_ = zsnd_sr8(&r);
    z->z80.i = zsnd_sr8(&r);
    z->z80.r = zsnd_sr8(&r);
    flags = zsnd_sr8(&r);
    z->z80.sf = (flags & 0x01u) != 0u;
    z->z80.zf = (flags & 0x02u) != 0u;
    z->z80.yf = (flags & 0x04u) != 0u;
    z->z80.hf = (flags & 0x08u) != 0u;
    z->z80.xf = (flags & 0x10u) != 0u;
    z->z80.pf = (flags & 0x20u) != 0u;
    z->z80.nf = (flags & 0x40u) != 0u;
    z->z80.cf = (flags & 0x80u) != 0u;
    z->z80.iff_delay = zsnd_sr8(&r);
    z->z80.interrupt_mode = zsnd_sr8(&r);
    z->z80.int_data = zsnd_sr8(&r);
    z->z80.iff1 = zsnd_sr8(&r) != 0u;
    z->z80.iff2 = zsnd_sr8(&r) != 0u;
    z->z80.halted = zsnd_sr8(&r) != 0u;
    z->z80.int_pending = zsnd_sr8(&r) != 0u;
    z->z80.nmi_pending = zsnd_sr8(&r) != 0u;
    for (i = 0; i < ZSND_ZRAM_BYTES; i++)
        z->zram[i] = zsnd_sr8(&r);
    z->z80_bank = zsnd_sr16(&r);
    z->z80_reset = zsnd_sr8(&r);
    z->z80_busreq = zsnd_sr8(&r);
    z->z80_ts = zsnd_sr64(&r);
    z->ym_addr[0] = zsnd_sr8(&r);
    z->ym_addr[1] = zsnd_sr8(&r);
    z->ym_status = zsnd_sr8(&r);
    z->ym_na = zsnd_sr16(&r);
    z->ym_nb = zsnd_sr8(&r);
    z->ym_a_rem = zsnd_sr32(&r);
    z->ym_b_rem = zsnd_sr32(&r);
    z->ym_a_period = zsnd_sr32(&r);
    z->ym_b_period = zsnd_sr32(&r);
    z->ym_a_en = zsnd_sr8(&r);
    z->ym_b_en = zsnd_sr8(&r);
    z->ctl_pending = zsnd_sr8(&r);
    z->ctl_which = zsnd_sr8(&r);
    z->dac_ok = 0;
    z->poll_ok = 0;
    return 0;
}
