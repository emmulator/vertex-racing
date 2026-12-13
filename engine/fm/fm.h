/* fm.h - a small YM2612 FM core for the UVMC2 cart.
 *
 * GPL-3.0-or-later.  The FM arithmetic is ported from Aaron Giles' ymfm
 * (engine/ymfm/, BSD 3-Clause); fm.c carries the copyright notice and
 * lists what was ported.
 *
 * The whole state is in fm_t so a caller can allocate it statically (the
 * cart has no heap); sizeof(fm_t) is checked by the task gate.
 */
#ifndef FM_H
#define FM_H

#include <stdint.h>

#define FM_CHANNELS 6
#define FM_OPS 24
#define FM_REGS 0x200
/* FM_HALF_RATE=1: one fm_step() spans two native chip samples (26,634 Hz),
 * and fm_render() interpolates that stream to the output rate without the
 * FIR.  It costs about 43% less than the native rate (PC measurement,
 * 2026-11-28).  Pitch and tempo are unchanged; the timbre of patches with
 * operator feedback changes (the feedback taps are two and four native
 * samples old instead of one and two) and anything the chip generates above
 * 13.3 kHz aliases.  The default 0 is the exact engine, which the tools and
 * gates compare against ymfm.  The saved state has the same layout in both. */
#ifndef FM_HALF_RATE
#define FM_HALF_RATE 0
#endif
#define FM_STEP_SAMPLES (FM_HALF_RATE ? 2u : 1u)

#define FM_FIR_TAPS 15
#define FM_FIR_DELAY 7

/* Per-operator state and register cache. */
typedef struct {
    uint32_t phase;          /* 10.10 phase accumulator */
    uint32_t phase_step;     /* cached phase increment */
    uint32_t total_level4;   /* total level * 32, for the volume lookup */
    uint16_t eg_sustain;     /* sustain level, shifted up to envelope units */
    uint16_t env_att;        /* envelope attenuation, 4.6 format */
    uint16_t env_att4;       /* env_att * 4, for the volume lookup */
    uint16_t env_total4;     /* env_att4 + total_level4 */
    uint8_t eg_rate[5];      /* attack/decay/sustain/release rates */
    uint8_t env_state;       /* EG_ATTACK..EG_RELEASE */
    uint8_t key_state;       /* current key state */
    uint8_t keyon_live;      /* live key-on request */
    uint16_t reg_off;        /* operator register offset, 0x00-0x10E */
} fm_op;

/* Per-channel feedback state. */
typedef struct {
    int16_t feedback[2];
    int16_t feedback_in;
    uint8_t algo;            /* cached 0xB0 algorithm bits */
    uint8_t fb_shift;        /* 10 - feedback shift, 0 when no feedback */
    uint8_t out_bits;        /* cached 0xB4 L/R enable bits */
    uint8_t op_mask;         /* cached 0xB4 operator-output enable bits */
} fm_ch;

struct fm_s {
    uint8_t reg[FM_REGS];    /* YM2612 register file */
    fm_op op[FM_OPS];        /* 6 channels x 4 operators, channel-major */
    fm_ch ch[FM_CHANNELS];
    uint32_t env_counter;    /* envelope counter, low 2 bits are a sub-counter */
    uint32_t out_rate;       /* output sample rate in Hz */
    uint32_t active;         /* bitmask of channels with an active operator */
    uint32_t prepare_count;  /* chip samples since the last prepare */
    uint16_t dac_data;       /* 9-bit DAC value */
    uint8_t dac_enable;      /* 0x2B bit 7 */
    uint8_t modified;        /* a register changed; prepare on the next step */
    uint16_t wave[1024];     /* sine waveform, built once by fm_init */
    int16_t fir_hist[16];    /* chip-rate decimation filter history */
    uint8_t fir_pos;         /* next history slot */
    uint32_t frac;           /* Q24 output phase, for fm_render */
    int16_t prev;            /* previous chip sample, for fm_render */
    int16_t cur;             /* current chip sample, for fm_render */
};

typedef struct fm_s fm_t;

/* Reset the engine and set the output sample rate (Hz). */
void fm_init(fm_t *f, uint32_t out_rate);

/* One YM2612 register write: part 0 is port 0 (channels 1-3, 0x2A-0x2C),
 * part 1 is port 1 (channels 4-6, registers 0x100-0x1FF). */
void fm_write(fm_t *f, uint8_t part, uint8_t reg, uint8_t data);

/* Render n mono samples at out_rate: (L+R)/2 of the chip output, before
 * any gain. */
void fm_render(fm_t *f, int16_t *mono, uint32_t n);

/* Advance one chip-rate sample (53,267 Hz) and return its (L+R)/2.  This
 * lets fm_render.c spread writes over chip samples exactly as the ymfm
 * reference tool does. */
int16_t fm_step(fm_t *f);

/* Push one chip-rate sample through the decimation filter and return the
 * filtered value.  The filter is a 15-tap bandstop at 16-20 kHz, the band
 * that would fold into 10-16 kHz at 32 kHz. */
int16_t fm_filter(fm_t *f, int16_t x);

/* Save/load every operator, channel and resampler field (and the register
 * file and sine table) as an explicit little-endian stream, field by field.
 * fm_load() is called after fm_init(); it restores the saved output rate and
 * phase so a later fm_render() continues sample for sample.  It returns 0 on
 * success, -1 for a bad size. */
uint32_t fm_state_bytes(void);
void     fm_save(const fm_t *f, uint8_t *out);
int      fm_load(fm_t *f, const uint8_t *in, uint32_t n);

#endif
