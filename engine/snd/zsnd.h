/*
 * zsnd.h - the Genesis sound side on its own: Z80, sound RAM, YM2612
 * register interface and timers.
 *
 * This is the same model as md.c's MD_Z80 code (task 94), lifted into a
 * module that can run without the 68000: the caller feeds it the 68000's
 * sound-side byte writes and advances it one scanline at a time.  No OS
 * calls, no allocation and no floating point; the Z80 core is engine/z80/.
 */
#ifndef ZSND_H
#define ZSND_H

#include <stdint.h>

#include "z80/z80.h"

#define ZSND_ZRAM_BYTES   0x2000u
#define ZSND_ROM_MAX_BYTES (2u * 1024u * 1024u)

typedef struct zsnd {
    const uint8_t *rom;   /* big-endian file bytes, as md_t.rom */
    uint32_t rom_bytes;

    uint8_t zram[ZSND_ZRAM_BYTES]; /* 0xA00000-0xA0FFFF / Z80 0x0000-0x3FFF */

    z80 z80;
    uint8_t z80_reset;    /* 1 = Z80 held in reset */
    uint8_t z80_busreq;   /* 1 = 68000 owns the Z80 bus */
    uint16_t z80_bank;    /* 9-bit 0x6000 ROM bank register */
    uint64_t z80_ts;      /* T-states the Z80 may have run so far */

    uint8_t ym_addr[2];   /* latched register, part I / part II */
    uint8_t ym_status;    /* timer overflow flags (busy is always 0) */
    uint8_t dac_ok;       /* DAC-loop code check: 0 = unknown, 1 = ok, 2 = no
                           * (here, in the gap before ym_na, to add no bytes) */
    uint16_t ym_na;       /* timer A period register (10 bits) */
    uint8_t ym_nb;        /* timer B period register (8 bits) */
    uint32_t ym_a_rem;    /* timer A countdown, 1/15 YM tick units */
    uint32_t ym_b_rem;
    uint32_t ym_a_period;
    uint32_t ym_b_period;
    uint8_t ym_a_en;
    uint8_t ym_b_en;

    void (*ym)(void *ctx, uint8_t part, uint8_t reg, uint8_t data);
    void *ctx;

    /* A 16-bit write to a bus-request/reset register is logged as its high
     * byte then its low byte.  md.c applies only the high byte of such a
     * write, so the low byte of a pair is not applied again. */
    uint8_t ctl_pending;
    uint8_t ctl_which;    /* 0 = 0xA11100, 1 = 0xA11200 */

    /* Not saved: the scanline being run (for the YM callback's time stamp),
     * and the lines zsnd_defer_line() has put off. */
    uint16_t line;
    uint16_t def_first;
    uint16_t def_n;
    uint8_t poll_ok;      /* main-loop code check, as dac_ok */
} zsnd_t;

void zsnd_init(zsnd_t *z, const uint8_t *rom, uint32_t rom_bytes,
               void (*ym)(void *ctx, uint8_t part, uint8_t reg,
                          uint8_t data),
               void *ctx);
/* One 68000 byte write to 0xA00000-0xA0FFFF, 0xA04000-0xA04003,
 * 0xA11100/1 or 0xA11200/1. */
void zsnd_m68k_write(zsnd_t *z, uint32_t addr, uint8_t data);
/* One scanline: 228 Z80 T-states; at ZSND_INT_LINE (zsnd.c) the IM 1
 * interrupt is raised first, as md.c's run_line does. */
void zsnd_run_line(zsnd_t *z, uint16_t line);
/* The same line, later: it runs at the next zsnd_sync(), which
 * zsnd_m68k_write() and the interrupt line do themselves.  A run of
 * put-off lines in which the driver only waits is then skipped in one step
 * instead of line by line; the result is the same as zsnd_run_line() on each
 * line.  The caller syncs before it reads zram or ym_status, before
 * zsnd_save(), and at the end of a frame.  Inside the YM callback, z->line
 * is the line the write belongs to; set z->line before zsnd_m68k_write(). */
void zsnd_defer_line(zsnd_t *z, uint16_t line);
void zsnd_sync(zsnd_t *z);

/* Save/load the whole sound side at a frame boundary: every Z80 register,
 * flag, IFF/IM and pending bit, the cycle count, sound RAM, the bank, reset
 * and bus-request lines, the T-state count and the YM latches/timers.  The
 * stream is explicit little-endian, field by field (never a struct copy), so
 * the PC and the cartridge read each other's files.  zsnd_load() keeps the
 * ROM pointer and callbacks given to zsnd_init().  It returns 0 on success,
 * -1 for a bad size. */
uint32_t zsnd_state_bytes(void);
void     zsnd_save(const zsnd_t *z, uint8_t *out);
int      zsnd_load(zsnd_t *z, const uint8_t *in, uint32_t n);

#endif
