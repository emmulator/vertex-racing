/* fm.c - slim YM2612 FM core for the UVMC2 cart.
 *
 * The FM arithmetic, the sine/power/attenuation/detune tables, the envelope
 * generator, the phase generator, the eight 4-operator algorithms, the
 * feedback path and the DAC discontinuity/scaling are ported from Aaron
 * Giles' ymfm (engine/ymfm/ymfm_fm.h, ymfm_fm.ipp, ymfm_opn.h,
 * ymfm_opn.cpp).  LFO, SSG-EG, channel-3 special mode and timers are
 * omitted: Virtua Racing does not use them (docs/research/fm-features.md).
 * The surrounding engine, the integer resampler and the mono mix are ours.
 *
 * ymfm is BSD 3-Clause:
 *
 * Copyright (c) 2021, Aaron Giles
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice,
 *    this list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * 3. Neither the name of the copyright holder nor the names of its
 *    contributors may be used to endorse or promote products derived from
 *    this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 *
 * The parts that are ours are GPL-3.0-or-later.
 */
#include "fm.h"

#include <stdint.h>
#include <string.h>

#define FM_CHIP_NUM 53693175u
#define FM_CHIP_DEN 1008u
#define FM_EG_QUIET 0x380

enum {
    EG_ATTACK = 1,
    EG_DECAY = 2,
    EG_SUSTAIN = 3,
    EG_RELEASE = 4
};

/* Operator register offset for channel 0-5, slot 0-3.  This is ymfm's
 * operator_map for opna_registers: channel c uses operators c, c+6, c+3,
 * c+9 (the 0,2,1,3 order is intentional and matches the chip). */
static const uint16_t s_op_reg[6][4] = {
    { 0x000, 0x008, 0x004, 0x00c },
    { 0x001, 0x009, 0x005, 0x00d },
    { 0x002, 0x00a, 0x006, 0x00e },
    { 0x100, 0x108, 0x104, 0x10c },
    { 0x101, 0x109, 0x105, 0x10d },
    { 0x102, 0x10a, 0x106, 0x10e }
};

/* The tables below are copied from ymfm_fm.ipp (BSD 3-Clause, see above). */
static const uint16_t s_sin_table[256] = {
		0x859,0x6c3,0x607,0x58b,0x52e,0x4e4,0x4a6,0x471,0x443,0x41a,0x3f5,0x3d3,0x3b5,0x398,0x37e,0x365,
		0x34e,0x339,0x324,0x311,0x2ff,0x2ed,0x2dc,0x2cd,0x2bd,0x2af,0x2a0,0x293,0x286,0x279,0x26d,0x261,
		0x256,0x24b,0x240,0x236,0x22c,0x222,0x218,0x20f,0x206,0x1fd,0x1f5,0x1ec,0x1e4,0x1dc,0x1d4,0x1cd,
		0x1c5,0x1be,0x1b7,0x1b0,0x1a9,0x1a2,0x19b,0x195,0x18f,0x188,0x182,0x17c,0x177,0x171,0x16b,0x166,
		0x160,0x15b,0x155,0x150,0x14b,0x146,0x141,0x13c,0x137,0x133,0x12e,0x129,0x125,0x121,0x11c,0x118,
		0x114,0x10f,0x10b,0x107,0x103,0x0ff,0x0fb,0x0f8,0x0f4,0x0f0,0x0ec,0x0e9,0x0e5,0x0e2,0x0de,0x0db,
		0x0d7,0x0d4,0x0d1,0x0cd,0x0ca,0x0c7,0x0c4,0x0c1,0x0be,0x0bb,0x0b8,0x0b5,0x0b2,0x0af,0x0ac,0x0a9,
		0x0a7,0x0a4,0x0a1,0x09f,0x09c,0x099,0x097,0x094,0x092,0x08f,0x08d,0x08a,0x088,0x086,0x083,0x081,
		0x07f,0x07d,0x07a,0x078,0x076,0x074,0x072,0x070,0x06e,0x06c,0x06a,0x068,0x066,0x064,0x062,0x060,
		0x05e,0x05c,0x05b,0x059,0x057,0x055,0x053,0x052,0x050,0x04e,0x04d,0x04b,0x04a,0x048,0x046,0x045,
		0x043,0x042,0x040,0x03f,0x03e,0x03c,0x03b,0x039,0x038,0x037,0x035,0x034,0x033,0x031,0x030,0x02f,
		0x02e,0x02d,0x02b,0x02a,0x029,0x028,0x027,0x026,0x025,0x024,0x023,0x022,0x021,0x020,0x01f,0x01e,
		0x01d,0x01c,0x01b,0x01a,0x019,0x018,0x017,0x017,0x016,0x015,0x014,0x014,0x013,0x012,0x011,0x011,
		0x010,0x00f,0x00f,0x00e,0x00d,0x00d,0x00c,0x00c,0x00b,0x00a,0x00a,0x009,0x009,0x008,0x008,0x007,
		0x007,0x007,0x006,0x006,0x005,0x005,0x005,0x004,0x004,0x004,0x003,0x003,0x003,0x002,0x002,0x002,
		0x002,0x001,0x001,0x001,0x001,0x001,0x001,0x001,0x000,0x000,0x000,0x000,0x000,0x000,0x000,0x000
	};

#define X(a) (((a) | 0x400) << 2)
static const uint16_t s_power_table[256] = {
		X(0x3fa),X(0x3f5),X(0x3ef),X(0x3ea),X(0x3e4),X(0x3df),X(0x3da),X(0x3d4),
		X(0x3cf),X(0x3c9),X(0x3c4),X(0x3bf),X(0x3b9),X(0x3b4),X(0x3ae),X(0x3a9),
		X(0x3a4),X(0x39f),X(0x399),X(0x394),X(0x38f),X(0x38a),X(0x384),X(0x37f),
		X(0x37a),X(0x375),X(0x370),X(0x36a),X(0x365),X(0x360),X(0x35b),X(0x356),
		X(0x351),X(0x34c),X(0x347),X(0x342),X(0x33d),X(0x338),X(0x333),X(0x32e),
		X(0x329),X(0x324),X(0x31f),X(0x31a),X(0x315),X(0x310),X(0x30b),X(0x306),
		X(0x302),X(0x2fd),X(0x2f8),X(0x2f3),X(0x2ee),X(0x2e9),X(0x2e5),X(0x2e0),
		X(0x2db),X(0x2d6),X(0x2d2),X(0x2cd),X(0x2c8),X(0x2c4),X(0x2bf),X(0x2ba),
		X(0x2b5),X(0x2b1),X(0x2ac),X(0x2a8),X(0x2a3),X(0x29e),X(0x29a),X(0x295),
		X(0x291),X(0x28c),X(0x288),X(0x283),X(0x27f),X(0x27a),X(0x276),X(0x271),
		X(0x26d),X(0x268),X(0x264),X(0x25f),X(0x25b),X(0x257),X(0x252),X(0x24e),
		X(0x249),X(0x245),X(0x241),X(0x23c),X(0x238),X(0x234),X(0x230),X(0x22b),
		X(0x227),X(0x223),X(0x21e),X(0x21a),X(0x216),X(0x212),X(0x20e),X(0x209),
		X(0x205),X(0x201),X(0x1fd),X(0x1f9),X(0x1f5),X(0x1f0),X(0x1ec),X(0x1e8),
		X(0x1e4),X(0x1e0),X(0x1dc),X(0x1d8),X(0x1d4),X(0x1d0),X(0x1cc),X(0x1c8),
		X(0x1c4),X(0x1c0),X(0x1bc),X(0x1b8),X(0x1b4),X(0x1b0),X(0x1ac),X(0x1a8),
		X(0x1a4),X(0x1a0),X(0x19c),X(0x199),X(0x195),X(0x191),X(0x18d),X(0x189),
		X(0x185),X(0x181),X(0x17e),X(0x17a),X(0x176),X(0x172),X(0x16f),X(0x16b),
		X(0x167),X(0x163),X(0x160),X(0x15c),X(0x158),X(0x154),X(0x151),X(0x14d),
		X(0x149),X(0x146),X(0x142),X(0x13e),X(0x13b),X(0x137),X(0x134),X(0x130),
		X(0x12c),X(0x129),X(0x125),X(0x122),X(0x11e),X(0x11b),X(0x117),X(0x114),
		X(0x110),X(0x10c),X(0x109),X(0x106),X(0x102),X(0x0ff),X(0x0fb),X(0x0f8),
		X(0x0f4),X(0x0f1),X(0x0ed),X(0x0ea),X(0x0e7),X(0x0e3),X(0x0e0),X(0x0dc),
		X(0x0d9),X(0x0d6),X(0x0d2),X(0x0cf),X(0x0cc),X(0x0c8),X(0x0c5),X(0x0c2),
		X(0x0be),X(0x0bb),X(0x0b8),X(0x0b5),X(0x0b1),X(0x0ae),X(0x0ab),X(0x0a8),
		X(0x0a4),X(0x0a1),X(0x09e),X(0x09b),X(0x098),X(0x094),X(0x091),X(0x08e),
		X(0x08b),X(0x088),X(0x085),X(0x082),X(0x07e),X(0x07b),X(0x078),X(0x075),
		X(0x072),X(0x06f),X(0x06c),X(0x069),X(0x066),X(0x063),X(0x060),X(0x05d),
		X(0x05a),X(0x057),X(0x054),X(0x051),X(0x04e),X(0x04b),X(0x048),X(0x045),
		X(0x042),X(0x03f),X(0x03c),X(0x039),X(0x036),X(0x033),X(0x030),X(0x02d),
		X(0x02a),X(0x028),X(0x025),X(0x022),X(0x01f),X(0x01c),X(0x019),X(0x016),
		X(0x014),X(0x011),X(0x00e),X(0x00b),X(0x008),X(0x006),X(0x003),X(0x000)
	};
#undef X

static const uint32_t s_increment_table[64] = {
		0x00000000, 0x00000000, 0x10101010, 0x10101010,  // 0-3    (0x00-0x03)
		0x10101010, 0x10101010, 0x11101110, 0x11101110,  // 4-7    (0x04-0x07)
		0x10101010, 0x10111010, 0x11101110, 0x11111110,  // 8-11   (0x08-0x0B)
		0x10101010, 0x10111010, 0x11101110, 0x11111110,  // 12-15  (0x0C-0x0F)
		0x10101010, 0x10111010, 0x11101110, 0x11111110,  // 16-19  (0x10-0x13)
		0x10101010, 0x10111010, 0x11101110, 0x11111110,  // 20-23  (0x14-0x17)
		0x10101010, 0x10111010, 0x11101110, 0x11111110,  // 24-27  (0x18-0x1B)
		0x10101010, 0x10111010, 0x11101110, 0x11111110,  // 28-31  (0x1C-0x1F)
		0x10101010, 0x10111010, 0x11101110, 0x11111110,  // 32-35  (0x20-0x23)
		0x10101010, 0x10111010, 0x11101110, 0x11111110,  // 36-39  (0x24-0x27)
		0x10101010, 0x10111010, 0x11101110, 0x11111110,  // 40-43  (0x28-0x2B)
		0x10101010, 0x10111010, 0x11101110, 0x11111110,  // 44-47  (0x2C-0x2F)
		0x11111111, 0x21112111, 0x21212121, 0x22212221,  // 48-51  (0x30-0x33)
		0x22222222, 0x42224222, 0x42424242, 0x44424442,  // 52-55  (0x34-0x37)
		0x44444444, 0x84448444, 0x84848484, 0x88848884,  // 56-59  (0x38-0x3B)
		0x88888888, 0x88888888, 0x88888888, 0x88888888   // 60-63  (0x3C-0x3F)
	};

static const uint8_t s_detune_adjustment[32][4] = {
		{ 0,  0,  1,  2 },  { 0,  0,  1,  2 },  { 0,  0,  1,  2 },  { 0,  0,  1,  2 },
		{ 0,  1,  2,  2 },  { 0,  1,  2,  3 },  { 0,  1,  2,  3 },  { 0,  1,  2,  3 },
		{ 0,  1,  2,  4 },  { 0,  1,  3,  4 },  { 0,  1,  3,  4 },  { 0,  1,  3,  5 },
		{ 0,  2,  4,  5 },  { 0,  2,  4,  6 },  { 0,  2,  4,  6 },  { 0,  2,  5,  7 },
		{ 0,  2,  5,  8 },  { 0,  3,  6,  8 },  { 0,  3,  6,  9 },  { 0,  3,  7, 10 },
		{ 0,  4,  8, 11 },  { 0,  4,  8, 12 },  { 0,  4,  9, 13 },  { 0,  5, 10, 14 },
		{ 0,  5, 11, 16 },  { 0,  6, 12, 17 },  { 0,  6, 13, 19 },  { 0,  7, 14, 20 },
		{ 0,  8, 16, 22 },  { 0,  8, 16, 22 },  { 0,  8, 16, 22 },  { 0,  8, 16, 22 }
	};

/* 15-tap bandstop, 16-20 kHz at the 53,267 Hz chip rate, Blackman
 * window, Q15 (sum 32768).  It removes the band that folds into
 * 10-16 kHz when the 53,267 Hz output is sampled at 32 kHz. */
static const int16_t s_fir[FM_FIR_TAPS] = {
    0, -66, 129, 596, -2068, 1522, 2352, 27838,
    2352, 1522, -2068, 596, 129, -66, 0
};

static inline uint32_t abs_sin_attenuation(uint32_t input)
{
    if (input & 0x100)
        input = ~input;
    return s_sin_table[input & 0xff];
}

static inline uint32_t attenuation_to_volume(uint32_t input)
{
    return s_power_table[input & 0xff] >> (input >> 8);
}

static inline uint32_t attenuation_increment(uint32_t rate, uint32_t index)
{
    return (s_increment_table[rate] >> (4 * index)) & 0xf;
}

static inline int32_t detune_adjustment(uint32_t detune, uint32_t keycode)
{
    int32_t result = s_detune_adjustment[keycode][detune & 3];
    return (detune & 4) ? -result : result;
}

static inline int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
    if (v < lo)
        return lo;
    if (v > hi)
        return hi;
    return v;
}

static inline uint32_t effective_rate(uint32_t raw, uint32_t ksr)
{
    if (raw == 0)
        return 0;
    raw += ksr;
    return raw > 63 ? 63 : raw;
}

static void cache_operator_data(fm_t *f, fm_op *op)
{
    uint32_t reg_off = op->reg_off;
    uint32_t choff = (reg_off & 0x100) | (reg_off & 3);
    uint32_t block_freq = ((f->reg[0xa4 + choff] & 0x3f) << 8) |
                          f->reg[0xa0 + choff];
    uint32_t keycode = ((block_freq >> 10) & 0xf) << 1;
    keycode |= (0xfe80u >> ((block_freq >> 7) & 0xf)) & 1;

    uint32_t detune = (f->reg[0x30 + reg_off] >> 4) & 7;
    uint32_t multiple = (f->reg[0x30 + reg_off] & 0xf) * 2;
    if (multiple == 0)
        multiple = 1;

    uint32_t fnum = (block_freq & 0x7ff) << 1;
    uint32_t block = (block_freq >> 11) & 7;
    uint32_t phase_step = (fnum << block) >> 2;
    phase_step += (uint32_t)detune_adjustment(detune, keycode);
    phase_step &= 0x1ffff;
    op->phase_step = (phase_step * multiple) >> 1;

    op->total_level4 = (f->reg[0x40 + reg_off] & 0x7f) << 5;
    op->env_total4 = (uint16_t)(op->env_att4 + op->total_level4);

    uint32_t sus = (f->reg[0x80 + reg_off] >> 4) & 0xf;
    sus |= (sus + 1) & 0x10;
    op->eg_sustain = (uint16_t)(sus << 5);

    uint32_t ksr = keycode >> (((f->reg[0x50 + reg_off] >> 6) & 3) ^ 3);
    op->eg_rate[EG_ATTACK] =
        (uint8_t)effective_rate((f->reg[0x50 + reg_off] & 0x1f) * 2, ksr);
    op->eg_rate[EG_DECAY] =
        (uint8_t)effective_rate((f->reg[0x60 + reg_off] & 0x1f) * 2, ksr);
    op->eg_rate[EG_SUSTAIN] =
        (uint8_t)effective_rate((f->reg[0x70 + reg_off] & 0x1f) * 2, ksr);
    op->eg_rate[EG_RELEASE] =
        (uint8_t)effective_rate((f->reg[0x80 + reg_off] & 0xf) * 4 + 2, ksr);
}

static void start_attack(fm_op *op)
{
    if (op->env_state == EG_ATTACK)
        return;
    op->env_state = EG_ATTACK;
    op->phase = 0;
    if (op->eg_rate[EG_ATTACK] >= 62) {
        op->env_att = 0;
        op->env_att4 = 0;
        op->env_total4 = (uint16_t)op->total_level4;
    }
}

static void start_release(fm_op *op)
{
    if (op->env_state >= EG_RELEASE)
        return;
    op->env_state = EG_RELEASE;
}

static void clock_keystate(fm_op *op, uint32_t keystate)
{
    if ((keystate ^ op->key_state) != 0) {
        op->key_state = (uint8_t)keystate;
        if (keystate)
            start_attack(op);
        else
            start_release(op);
    }
}

static inline __attribute__((always_inline)) void clock_envelope(fm_op *op, uint32_t env_counter)
{
    if (op->env_state == EG_ATTACK && op->env_att == 0)
        op->env_state = EG_DECAY;
    if (op->env_state == EG_DECAY && op->env_att >= op->eg_sustain)
        op->env_state = EG_SUSTAIN;

    uint32_t rate = op->eg_rate[op->env_state];
    uint32_t rate_shift = rate >> 2;
    env_counter <<= rate_shift;
    if ((env_counter & 0x7ff) != 0)
        return;

    uint32_t relevant =
        (env_counter >> ((rate_shift <= 11) ? 11 : rate_shift)) & 7;
    uint32_t inc = attenuation_increment(rate, relevant);

    if (op->env_state == EG_ATTACK) {
        if (rate < 62) {
            int32_t inv = ~(int32_t)op->env_att;
            op->env_att =
                (uint16_t)(op->env_att + ((inv * (int32_t)inc) >> 4));
        }
    } else {
        op->env_att = (uint16_t)(op->env_att + inc);
        if (op->env_att >= 0x400)
            op->env_att = 0x3ff;
    }
    op->env_att4 = (uint16_t)(op->env_att << 2);
    op->env_total4 = (uint16_t)(op->env_att4 + op->total_level4);
}

static void prepare(fm_t *f)
{
    uint32_t active = 0;
    for (uint32_t ch = 0; ch < FM_CHANNELS; ch++) {
        uint32_t amask = 0;
        for (uint32_t slot = 0; slot < 4; slot++) {
            fm_op *op = &f->op[ch * 4 + slot];
            cache_operator_data(f, op);
            clock_keystate(op, op->keyon_live != 0);
            op->keyon_live &= (uint8_t)~4u;
            if (op->env_state != EG_RELEASE || op->env_att < FM_EG_QUIET)
                amask = 1;
        }
        uint32_t choff = (ch < 3) ? ch : (0x100u + ch - 3);
        uint32_t b0 = f->reg[0xb0 + choff];
        uint32_t b4 = f->reg[0xb4 + choff];
        fm_ch *c = &f->ch[ch];
        c->algo = (uint8_t)(b0 & 7);
        uint32_t fb = (b0 >> 3) & 7;
        c->fb_shift = (uint8_t)(fb ? (10 - fb) : 0);
        c->out_bits = (uint8_t)(b4 & 0xc0);
        c->op_mask = (uint8_t)((b4 >> 6) & 3);
        if (amask)
            active |= 1u << ch;
    }
    f->active = active;
    f->modified = 0;
    f->prepare_count = 0;
}

static inline int32_t compute_volume(const fm_t *f, const fm_op *op,
                                     uint32_t phase)
{
    /* Attenuations at or past the 0x380 quiet cutoff fall out of the power
     * table as zero, so the clamp and the quiet branch are not needed: the
     * table shift handles them. */
    uint32_t sin_att = f->wave[phase & 1023];
    uint32_t input = (sin_att & 0x7fff) + op->env_total4;
    if (input > 0xfff)
        input = 0xfff;
    int32_t result = (int32_t)attenuation_to_volume(input);
    return (sin_att & 0x8000) ? -result : result;
}

static void output_channel(fm_t *f, uint32_t ch, int32_t *out)
{
    fm_op *ops = &f->op[ch * 4];
    fm_ch *c = &f->ch[ch];
    int32_t opmod = 0;
    if (c->fb_shift != 0)
        opmod = (c->feedback[0] + c->feedback[1]) >> c->fb_shift;

    int32_t op1 = compute_volume(f, &ops[0],
        (uint32_t)((int32_t)(ops[0].phase >> 10) + opmod));
    c->feedback_in = (int16_t)op1;
    if (c->op_mask == 0)
        return;

    int32_t op2, op3, op4, result;
    switch (c->algo) {
    case 0:
        op2 = compute_volume(f, &ops[1],
            (uint32_t)((int32_t)(ops[1].phase >> 10) + (op1 >> 1)));
        op3 = compute_volume(f, &ops[2],
            (uint32_t)((int32_t)(ops[2].phase >> 10) + (op2 >> 1)));
        op4 = compute_volume(f, &ops[3],
            (uint32_t)((int32_t)(ops[3].phase >> 10) + (op3 >> 1)));
        result = op4 >> 5;
        break;
    case 1:
        op2 = compute_volume(f, &ops[1], ops[1].phase >> 10);
        op3 = compute_volume(f, &ops[2],
            (uint32_t)((int32_t)(ops[2].phase >> 10) +
                       ((int16_t)(op1 + op2) >> 1)));
        op4 = compute_volume(f, &ops[3],
            (uint32_t)((int32_t)(ops[3].phase >> 10) + (op3 >> 1)));
        result = op4 >> 5;
        break;
    case 2:
        op2 = compute_volume(f, &ops[1], ops[1].phase >> 10);
        op3 = compute_volume(f, &ops[2],
            (uint32_t)((int32_t)(ops[2].phase >> 10) + (op2 >> 1)));
        op4 = compute_volume(f, &ops[3],
            (uint32_t)((int32_t)(ops[3].phase >> 10) +
                       ((int16_t)(op1 + op3) >> 1)));
        result = op4 >> 5;
        break;
    case 3:
        op2 = compute_volume(f, &ops[1],
            (uint32_t)((int32_t)(ops[1].phase >> 10) + (op1 >> 1)));
        op3 = compute_volume(f, &ops[2], ops[2].phase >> 10);
        op4 = compute_volume(f, &ops[3],
            (uint32_t)((int32_t)(ops[3].phase >> 10) +
                       ((int16_t)(op2 + op3) >> 1)));
        result = op4 >> 5;
        break;
    case 4:
        op2 = compute_volume(f, &ops[1],
            (uint32_t)((int32_t)(ops[1].phase >> 10) + (op1 >> 1)));
        op3 = compute_volume(f, &ops[2], ops[2].phase >> 10);
        op4 = compute_volume(f, &ops[3],
            (uint32_t)((int32_t)(ops[3].phase >> 10) + (op3 >> 1)));
        result = clamp_i32((op4 >> 5) + (op2 >> 5), -257, 256);
        break;
    case 5:
        op2 = compute_volume(f, &ops[1],
            (uint32_t)((int32_t)(ops[1].phase >> 10) + (op1 >> 1)));
        op3 = compute_volume(f, &ops[2],
            (uint32_t)((int32_t)(ops[2].phase >> 10) + (op1 >> 1)));
        op4 = compute_volume(f, &ops[3],
            (uint32_t)((int32_t)(ops[3].phase >> 10) + (op1 >> 1)));
        result = clamp_i32((op4 >> 5) + (op2 >> 5), -257, 256);
        result = clamp_i32(result + (op3 >> 5), -257, 256);
        break;
    case 6:
        op2 = compute_volume(f, &ops[1],
            (uint32_t)((int32_t)(ops[1].phase >> 10) + (op1 >> 1)));
        op3 = compute_volume(f, &ops[2], ops[2].phase >> 10);
        op4 = compute_volume(f, &ops[3], ops[3].phase >> 10);
        result = clamp_i32((op4 >> 5) + (op2 >> 5), -257, 256);
        result = clamp_i32(result + (op3 >> 5), -257, 256);
        break;
    default:
        op2 = compute_volume(f, &ops[1], ops[1].phase >> 10);
        op3 = compute_volume(f, &ops[2], ops[2].phase >> 10);
        op4 = compute_volume(f, &ops[3], ops[3].phase >> 10);
        result = clamp_i32((op4 >> 5) + (op1 >> 5), -257, 256);
        result = clamp_i32(result + (op2 >> 5), -257, 256);
        result = clamp_i32(result + (op3 >> 5), -257, 256);
        break;
    }

    if (c->out_bits & 0x80)
        out[0] += result;
    if (c->out_bits & 0x40)
        out[1] += result;
}

static inline int32_t dac_discontinuity(int32_t v)
{
    return (v < 0) ? (v - 3) : (v + 4);
}

void fm_init(fm_t *f, uint32_t out_rate)
{
    memset(f, 0, sizeof(*f));
    f->out_rate = out_rate;

    for (uint32_t i = 0; i < 1024; i++)
        f->wave[i] =
            (uint16_t)(abs_sin_attenuation(i) | (((i >> 9) & 1) << 15));

    /* ymfm opn_registers_base<true>::reset() enables both outputs. */
    f->reg[0xb4] = f->reg[0xb5] = f->reg[0xb6] = 0xc0;
    f->reg[0x1b4] = f->reg[0x1b5] = f->reg[0x1b6] = 0xc0;

    for (uint32_t i = 0; i < FM_OPS; i++) {
        f->op[i].env_att = 0x3ff;
        f->op[i].env_att4 = 0x3ff << 2;
        f->op[i].env_total4 = (uint16_t)((0x3ff << 2) + f->op[i].total_level4);
        f->op[i].env_state = EG_RELEASE;
        f->op[i].reg_off = s_op_reg[i / 4][i % 4];
    }

#if FM_HALF_RATE
    f->frac = 1u << 24;
#else
    f->frac = (uint32_t)(FM_FIR_DELAY + 1) << 24;
#endif
    f->prev = f->cur = 0;
    f->fir_pos = 0;
    for (uint32_t i = 0; i < 16; i++)
        f->fir_hist[i] = 0;
}

static void fm_reg_write(fm_t *f, uint16_t index, uint8_t data)
{
    f->modified = 1;

    /* 0xA0-0xAF / 0x1A0-0x1AF are latched pairs; ymfm borrows 0xB8-0xBF
     * as the holding locations. */
    if ((index & 0xf0) == 0xa0) {
        if ((index & 3) == 3)
            return;
        uint16_t latch = (uint16_t)(0xb8 | ((index >> 3) & 1));
        if (index & 4) {
            f->reg[latch] = data & 0x3f;
        } else {
            f->reg[index] = data;
            f->reg[index | 4] = f->reg[latch];
        }
        return;
    }
    if ((index & 0xf8) == 0xb8)
        return;

    f->reg[index] = data;

    if (index == 0x28) {
        uint32_t ch = data & 3;
        if (ch == 3)
            return;
        ch += ((data >> 2) & 1) * 3;
        uint32_t mask = (data >> 4) & 0xf;
        for (uint32_t slot = 0; slot < 4; slot++) {
            fm_op *op = &f->op[ch * 4 + slot];
            op->keyon_live =
                (uint8_t)((op->keyon_live & ~1u) | ((mask >> slot) & 1));
        }
    }
}

void fm_write(fm_t *f, uint8_t part, uint8_t reg, uint8_t data)
{
    if (part == 0) {
        if (reg == 0x2a) {
            f->dac_data = (uint16_t)((f->dac_data & ~0x1feu) |
                                     ((uint32_t)(data ^ 0x80) << 1));
            return;
        }
        if (reg == 0x2b) {
            f->dac_enable = (data >> 7) & 1;
            return;
        }
        if (reg == 0x2c) {
            f->dac_data =
                (uint16_t)((f->dac_data & ~1u) | ((data >> 3) & 1));
            return;
        }
    }
    fm_reg_write(f, (uint16_t)((part ? 0x100 : 0) | reg), data);
}

int16_t fm_filter(fm_t *f, int16_t x)
{
    f->fir_hist[f->fir_pos] = x;
    int32_t acc = 0;
    uint32_t p = f->fir_pos;
    for (uint32_t k = 0; k < FM_FIR_TAPS; k++) {
        acc += (int32_t)s_fir[k] * (int32_t)f->fir_hist[p];
        p = (p + 15u) & 15u;
    }
    f->fir_pos = (f->fir_pos + 1u) & 15u;
    return (int16_t)((acc + 16384) >> 15);
}

int16_t fm_step(fm_t *f)
{
    if (f->modified)
        prepare(f);
    else if (++f->prepare_count >= 4096)
        prepare(f);

#if FM_HALF_RATE
    /* One step spans two native chip samples.  The envelope counter still
     * advances once per native sample, so its three-sample cadence and the
     * rate arithmetic are exact; at most one of two consecutive samples is
     * an envelope tick, and the envelope is clocked with that tick's count. */
    uint32_t env_due = 0, env_cnt = 0;
    for (uint32_t t = 0; t < 2u; t++) {
        f->env_counter++;
        if ((f->env_counter & 3) == 3)
            f->env_counter++;
        if ((f->env_counter & 3) == 0) {
            env_due = 1;
            env_cnt = f->env_counter >> 2;
        }
    }
#else
    f->env_counter++;
    if ((f->env_counter & 3) == 3)
        f->env_counter++;

    uint32_t env_due = (f->env_counter & 3) == 0;
    uint32_t env_cnt = f->env_counter >> 2;
#endif

    for (uint32_t ch = 0; ch < FM_CHANNELS; ch++) {
        fm_ch *c = &f->ch[ch];
        c->feedback[0] = c->feedback[1];
        c->feedback[1] = c->feedback_in;
        fm_op *ops = &f->op[ch * 4];
        if (env_due) {
            clock_envelope(&ops[0], env_cnt);
            clock_envelope(&ops[1], env_cnt);
            clock_envelope(&ops[2], env_cnt);
            clock_envelope(&ops[3], env_cnt);
        }
        if (f->active & (1u << ch)) {
            ops[0].phase += ops[0].phase_step * FM_STEP_SAMPLES;
            ops[1].phase += ops[1].phase_step * FM_STEP_SAMPLES;
            ops[2].phase += ops[2].phase_step * FM_STEP_SAMPLES;
            ops[3].phase += ops[3].phase_step * FM_STEP_SAMPLES;
        }
    }

    int32_t out[2] = { 0, 0 };
    uint32_t last = f->dac_enable ? 5 : 6;
    for (uint32_t ch = 0; ch < last; ch++) {
        int32_t tmp[2] = { 0, 0 };
        if (f->active & (1u << ch))
            output_channel(f, ch, tmp);
        out[0] += dac_discontinuity(tmp[0]);
        out[1] += dac_discontinuity(tmp[1]);
    }
    if (f->dac_enable) {
        int32_t dacval = (f->dac_data & 0x100)
                             ? (int32_t)f->dac_data - 0x200
                             : (int32_t)f->dac_data;
        dacval = dac_discontinuity(dacval);
        uint32_t pan = f->reg[0x1b6];
        out[0] += (pan & 0x80) ? dacval : dac_discontinuity(0);
        out[1] += (pan & 0x40) ? dacval : dac_discontinuity(0);
    }

    out[0] = (out[0] * 128) * 64 / (6 * 65);
    out[1] = (out[1] * 128) * 64 / (6 * 65);
    return (int16_t)((out[0] + out[1]) >> 1);
}

void fm_render(fm_t *f, int16_t *mono, uint32_t n)
{
    if (f->out_rate == 0)
        return;

    /* Q24 chip-sample step; the Q15 interpolation fraction keeps the
     * multiply inside 32 bits. */
    uint32_t step = (uint32_t)(((uint64_t)FM_CHIP_NUM << 24) /
                               ((uint64_t)FM_CHIP_DEN * FM_STEP_SAMPLES *
                                f->out_rate));
    uint32_t frac = f->frac;
    uint32_t produced = 0;

#if FM_HALF_RATE
    /* 26.6 kHz in, 32 kHz out: interpolation only (the FIR is a 16-20 kHz
     * stop band for the 53 kHz stream and has nothing to do below this
     * stream's 13.3 kHz limit).  The output step is shorter than a chip
     * step here, so frac is the position between prev and cur, and a chip
     * step is taken only when it passes cur. */
    while (produced < n) {
        if (frac >= (1u << 24)) {
            f->prev = f->cur;
            f->cur = fm_step(f);
            frac -= (1u << 24);
            continue;
        }
        int32_t d = (int32_t)f->cur - (int32_t)f->prev;
        int32_t t = (int32_t)(frac >> 9);
        int32_t v = (int32_t)f->prev + ((d * t) >> 15);
        mono[produced++] = (int16_t)v;
        frac += step;
    }
#else
    while (produced < n) {
        f->prev = f->cur;
        f->cur = fm_filter(f, fm_step(f));
        while (frac < (1u << 24) && produced < n) {
            int32_t d = (int32_t)f->cur - (int32_t)f->prev;
            int32_t t = (int32_t)(frac >> 9);
            int32_t v = (int32_t)f->prev + ((d * t) >> 15);
            mono[produced++] = (int16_t)v;
            frac += step;
        }
        frac -= (1u << 24);
    }
#endif
    f->frac = frac;
}

/* ------------------------------------------------------------------ */
/* FM state (task 103)                                                */
/* ------------------------------------------------------------------ */

/* Every saved field, in order: 24 operators x 30 B, 6 channels x 10 B, the
 * 0x200-byte register file, the engine scalars, the sine table and the
 * resampler (history, phase, previous/current chip sample). */
#define FM_STATE_BYTES \
    (FM_OPS * 30u + FM_CHANNELS * 10u + FM_REGS + 20u + \
     1024u * 2u + 16u * 2u + 9u)

static void fm_sw8(uint8_t *p, uint32_t *o, uint8_t v)
{
    p[(*o)++] = v;
}

static void fm_sw16(uint8_t *p, uint32_t *o, uint16_t v)
{
    fm_sw8(p, o, (uint8_t)(v & 0xFFu));
    fm_sw8(p, o, (uint8_t)(v >> 8));
}

static void fm_sw32(uint8_t *p, uint32_t *o, uint32_t v)
{
    fm_sw8(p, o, (uint8_t)(v & 0xFFu));
    fm_sw8(p, o, (uint8_t)((v >> 8) & 0xFFu));
    fm_sw8(p, o, (uint8_t)((v >> 16) & 0xFFu));
    fm_sw8(p, o, (uint8_t)((v >> 24) & 0xFFu));
}

typedef struct {
    const uint8_t *p;
    uint32_t off;
} fm_sr_t;

static uint8_t fm_sr8(fm_sr_t *r)
{
    return r->p[r->off++];
}

static uint16_t fm_sr16(fm_sr_t *r)
{
    uint16_t v = (uint16_t)fm_sr8(r);

    v = (uint16_t)(v | (uint16_t)((uint16_t)fm_sr8(r) << 8));
    return v;
}

static uint32_t fm_sr32(fm_sr_t *r)
{
    uint32_t v = (uint32_t)fm_sr8(r);

    v |= (uint32_t)fm_sr8(r) << 8;
    v |= (uint32_t)fm_sr8(r) << 16;
    v |= (uint32_t)fm_sr8(r) << 24;
    return v;
}

uint32_t fm_state_bytes(void)
{
    return (uint32_t)FM_STATE_BYTES;
}

void fm_save(const fm_t *f, uint8_t *out)
{
    uint32_t o = 0;
    uint32_t i;
    uint32_t j;

    if (!f || !out)
        return;
    for (i = 0; i < FM_OPS; i++) {
        const fm_op *op = &f->op[i];

        fm_sw32(out, &o, op->phase);
        fm_sw32(out, &o, op->phase_step);
        fm_sw32(out, &o, op->total_level4);
        fm_sw16(out, &o, op->eg_sustain);
        fm_sw16(out, &o, op->env_att);
        fm_sw16(out, &o, op->env_att4);
        fm_sw16(out, &o, op->env_total4);
        for (j = 0; j < 5u; j++)
            fm_sw8(out, &o, op->eg_rate[j]);
        fm_sw8(out, &o, op->env_state);
        fm_sw8(out, &o, op->key_state);
        fm_sw8(out, &o, op->keyon_live);
        fm_sw16(out, &o, op->reg_off);
    }
    for (i = 0; i < FM_CHANNELS; i++) {
        const fm_ch *c = &f->ch[i];

        fm_sw16(out, &o, (uint16_t)c->feedback[0]);
        fm_sw16(out, &o, (uint16_t)c->feedback[1]);
        fm_sw16(out, &o, (uint16_t)c->feedback_in);
        fm_sw8(out, &o, c->algo);
        fm_sw8(out, &o, c->fb_shift);
        fm_sw8(out, &o, c->out_bits);
        fm_sw8(out, &o, c->op_mask);
    }
    for (i = 0; i < FM_REGS; i++)
        fm_sw8(out, &o, f->reg[i]);
    fm_sw32(out, &o, f->env_counter);
    fm_sw32(out, &o, f->out_rate);
    fm_sw32(out, &o, f->active);
    fm_sw32(out, &o, f->prepare_count);
    fm_sw16(out, &o, f->dac_data);
    fm_sw8(out, &o, f->dac_enable);
    fm_sw8(out, &o, f->modified);
    for (i = 0; i < 1024u; i++)
        fm_sw16(out, &o, f->wave[i]);
    for (i = 0; i < 16u; i++)
        fm_sw16(out, &o, (uint16_t)f->fir_hist[i]);
    fm_sw8(out, &o, f->fir_pos);
    fm_sw32(out, &o, f->frac);
    fm_sw16(out, &o, (uint16_t)f->prev);
    fm_sw16(out, &o, (uint16_t)f->cur);
}

int fm_load(fm_t *f, const uint8_t *in, uint32_t n)
{
    fm_sr_t r;
    uint32_t i;
    uint32_t j;

    if (!f || !in || n != fm_state_bytes())
        return -1;
    r.p = in;
    r.off = 0;
    for (i = 0; i < FM_OPS; i++) {
        fm_op *op = &f->op[i];

        op->phase = fm_sr32(&r);
        op->phase_step = fm_sr32(&r);
        op->total_level4 = fm_sr32(&r);
        op->eg_sustain = fm_sr16(&r);
        op->env_att = fm_sr16(&r);
        op->env_att4 = fm_sr16(&r);
        op->env_total4 = fm_sr16(&r);
        for (j = 0; j < 5u; j++)
            op->eg_rate[j] = fm_sr8(&r);
        op->env_state = fm_sr8(&r);
        op->key_state = fm_sr8(&r);
        op->keyon_live = fm_sr8(&r);
        op->reg_off = fm_sr16(&r);
    }
    for (i = 0; i < FM_CHANNELS; i++) {
        fm_ch *c = &f->ch[i];

        c->feedback[0] = (int16_t)fm_sr16(&r);
        c->feedback[1] = (int16_t)fm_sr16(&r);
        c->feedback_in = (int16_t)fm_sr16(&r);
        c->algo = fm_sr8(&r);
        c->fb_shift = fm_sr8(&r);
        c->out_bits = fm_sr8(&r);
        c->op_mask = fm_sr8(&r);
    }
    for (i = 0; i < FM_REGS; i++)
        f->reg[i] = fm_sr8(&r);
    f->env_counter = fm_sr32(&r);
    f->out_rate = fm_sr32(&r);
    f->active = fm_sr32(&r);
    f->prepare_count = fm_sr32(&r);
    f->dac_data = fm_sr16(&r);
    f->dac_enable = fm_sr8(&r);
    f->modified = fm_sr8(&r);
    for (i = 0; i < 1024u; i++)
        f->wave[i] = fm_sr16(&r);
    for (i = 0; i < 16u; i++)
        f->fir_hist[i] = (int16_t)fm_sr16(&r);
    f->fir_pos = fm_sr8(&r);
    f->frac = fm_sr32(&r);
    f->prev = (int16_t)fm_sr16(&r);
    f->cur = (int16_t)fm_sr16(&r);
    return 0;
}
