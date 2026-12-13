/*
 * fmbench - run Virtua Racing's sound side on the cart and time it.
 *
 * Two modes, chosen by what is on the card:
 *
 *   VRACER/VR.MD + FMBENCH/CMD.BIN (a `vr_host --z80-cmd-log`): the 68000's
 *   sound-side byte writes are replayed into engine/snd/zsnd.c, which runs
 *   Virtua Racing's own Z80 driver 262 lines a game frame.  Its YM2612 writes
 *   go to engine/fm/fm.c, which renders to the jack.  A write made in the
 *   L-th line of the frame (lines run 225..224, as md.c) lands at sample
 *   L * spf / 262, so writes keep their line timing.
 *
 *   FMBENCH/YM.BIN (a `vr_host --ym-log`): the old mode, writes spread evenly
 *   over the frame's samples.  Used when CMD.BIN is absent.
 *
 * The log is 8-byte command records (u16 frame, u16 line, u32 addr << 8 |
 * data) or 5-byte YM records (u16 frame, u8 part, u8 reg, u8 data).  The game
 * frames are 32000/59.92 = 534.04 jack samples; the jack is kept ~50 ms
 * ahead, and without a jack (the emulator) frames are paced by
 * uvm2_now_us().
 *
 * Shown on screen and logged once a second (USB monitor and UART0):
 *   FMBENCH load=P z80=Z fm=F max_us=M frames=N part=menu|race jack=J mhz=C
 * P = Z + F, the percent of real time in zsnd and in engine/fm; M is the
 * slowest game frame's total in that second (real time per game frame is
 * 16,688 us).  After the first pass's race window (frames 1820-2419):
 *   FMBENCH keyons=a,b,c,d,e,f dac=N
 *
 * GPL-3.0-or-later.
 */
#include <stdint.h>
#include <stddef.h>

#include "vpy.h"
#include "uvm2_bus.h"
#include "uvm2_sd.h"
#include "uvm2_psram.h"
#include "uvm2_jack.h"
#include "fm.h"
#include "zsnd.h"

#define ROM_PATH  "VRACER/VR.MD"
#define CMD_PATH  "FMBENCH/CMD.BIN"
#define YM_PATH   "FMBENCH/YM.BIN"

#define ROM_BASE  ((const uint8_t *)(uintptr_t)UVM2_PSRAM_NO_CACHE)
#define ROM_MAX   0x300000u
#define CMD_BASE  (ROM_BASE + ROM_MAX)
#define CMD_MAX   0x100000u
#define YM_BASE   ((uint8_t *)(uintptr_t)UVM2_PSRAM_NO_CACHE)
#define YM_MAX    0x700000u

#define RACE_FRAME 1820u
#define RACE_END   2420u    /* one past the last race frame (1820 + 600) */
/* 896,040 master clocks per frame against 53,693,175 / 32000 per sample:
 * 534.04 samples a frame, kept as a Q16 accumulator. */
#define SPF_Q16 ((uint32_t)(534.0378 * 65536.0))
#define FRAME_US 16688u
#define GAIN_NUM 7          /* 1.4 = 7/5, as ym_render */
#define GAIN_DEN 5
#define WR_MAX 512

#ifndef UVM2_SYS_MHZ
#define SYS_MHZ 150u
#else
#define SYS_MHZ ((uint32_t)UVM2_SYS_MHZ)
#endif

typedef struct {
    uint16_t sample;
    uint8_t part, reg, data;
} ym_wr_t;

static fm_t s_fm;
static zsnd_t s_zsnd;
static int s_mode;          /* 1 = zsnd + CMD.BIN, 0 = YM.BIN fallback */
static uint32_t s_rom_bytes;
static uint32_t s_nrec, s_rec, s_frame, s_last_frame, s_acc;
static int s_jack, s_err;
static int16_t s_buf[600];

static uint32_t s_cmd_n, s_cmd_i;
static uint16_t s_cmd_frame, s_cmd_line;
static uint32_t s_cmd_ad;
static int s_cmd_have;
static uint32_t s_cur_sample;

static ym_wr_t s_wr[WR_MAX];
static uint32_t s_nwr;

static uint32_t s_keyon[6], s_dac;
static int s_keyons_printed;

static uint32_t s_z80_busy, s_fm_busy, s_busy, s_max, s_frames;
static uint32_t s_win_start, s_next_us;
static uint32_t s_load_pct, s_z80_pct, s_fm_pct, s_max_shown, s_frames_shown;
static char s_line1[40], s_line2[40];

static int put_u(char *d, uint32_t v)
{
    char t[12];
    int n = 0, k = 0;
    do { t[n++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (n) d[k++] = t[--n];
    return k;
}

static int app(char *d, int n, const char *s)
{
    while (*s) d[n++] = *s++;
    return n;
}

static void log_line(const char *line)
{
    vpy_log("%s\n", line);
    {
        const char *p = line;
        volatile uint32_t *dr = (volatile uint32_t *)(uintptr_t)0x40070000u;
        while (*p) *dr = (uint8_t)*p++;
        *dr = '\n';
    }
}

static const uint8_t *rec(uint32_t i) { return YM_BASE + i * 5u; }
static uint32_t rec_frame(uint32_t i) { const uint8_t *r = rec(i); return r[0] | ((uint32_t)r[1] << 8); }

/* The command log is sorted by frame position, not by line number: md.c runs
 * line 225 through 224, so line 90 is position 127. */
static uint32_t rec_pos(uint16_t frame, uint16_t line)
{
    return (uint32_t)frame * 262u + ((uint32_t)line + 262u - 225u) % 262u;
}

static int read_cmd(uint32_t i, uint16_t *frame, uint16_t *line, uint32_t *ad)
{
    const uint8_t *p;

    if (i >= s_cmd_n) return 0;
    p = CMD_BASE + i * 8u;
    *frame = (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
    *line = (uint16_t)(p[2] | ((uint16_t)p[3] << 8));
    *ad = (uint32_t)p[4] | ((uint32_t)p[5] << 8) |
          ((uint32_t)p[6] << 16) | ((uint32_t)p[7] << 24);
    return 1;
}

/* zsnd's YM writes: keep them for fm, and count the race window's key-ons
 * and DAC writes exactly as the gate counts them in the host's --ym-log. */
static void ym_cb(void *ctx, uint8_t part, uint8_t reg, uint8_t data)
{
    (void)ctx;
    if (s_nwr < WR_MAX) {
        s_wr[s_nwr].sample = (uint16_t)s_cur_sample;
        s_wr[s_nwr].part = part;
        s_wr[s_nwr].reg = reg;
        s_wr[s_nwr].data = data;
        s_nwr++;
    }
    if (part == 0u && s_frame >= RACE_FRAME && s_frame < RACE_END) {
        if (reg == 0x28u && (data & 0xF0u) != 0u) {
            uint8_t ch = (uint8_t)((data & 4u) ? ((data & 3u) + 3u)
                                               : (data & 3u));
            if (ch < 6u) s_keyon[ch]++;
        }
        if (reg == 0x2Au) s_dac++;
    }
}

static void print_keyons(void)
{
    char line[80];
    int n = 0;
    int i;

    n = app(line, 0, "FMBENCH keyons=");
    for (i = 0; i < 6; i++) {
        if (i) line[n++] = ',';
        n += put_u(line + n, s_keyon[i]);
    }
    n = app(line, n, " dac=");
    n += put_u(line + n, s_dac);
    line[n] = 0;
    log_line(line);
}

static void restart(void)
{
    fm_init(&s_fm, UVM2_JACK_RATE);
    s_rec = 0;
    s_frame = 0;
    s_acc = 0;
    s_nwr = 0;
    s_keyon[0] = s_keyon[1] = s_keyon[2] = 0;
    s_keyon[3] = s_keyon[4] = s_keyon[5] = 0;
    s_dac = 0;
    if (s_mode) {
        zsnd_init(&s_zsnd, ROM_BASE, s_rom_bytes, ym_cb, NULL);
        s_cmd_i = 0;
        s_cmd_have = read_cmd(0, &s_cmd_frame, &s_cmd_line, &s_cmd_ad);
    }
}

/* The old YM.BIN mode: writes spread evenly over the frame. */
static void play_frame_ym(void)
{
    uint32_t r0 = s_rec, r1 = s_rec, ns, s, w, t0, dt;

    while (r1 < s_nrec && rec_frame(r1) == s_frame) r1++;
    s_acc += SPF_Q16;
    ns = s_acc >> 16;
    s_acc &= 0xFFFFu;

    t0 = uvm2_now_us();
    w = r0;
    s = 0;
    while (s < ns) {
        uint32_t nw = r1 - r0, until = ns;
        if (w < r1) {
            until = (uint32_t)(((w - r0) * ns + nw - 1u) / nw);
            if (until <= s) {
                const uint8_t *r = rec(w++);
                fm_write(&s_fm, r[2], r[3], r[4]);
                continue;
            }
        }
        fm_render(&s_fm, s_buf + s, until - s);
        s = until;
    }
    while (w < r1) {
        const uint8_t *r = rec(w++);
        fm_write(&s_fm, r[2], r[3], r[4]);
    }
    dt = uvm2_now_us() - t0;
    s_busy += dt;
    s_fm_busy += dt;
    if (dt > s_max) s_max = dt;
    s_frames++;

    for (s = 0; s < ns; s++) {
        int32_t v = (int32_t)s_buf[s] * GAIN_NUM / GAIN_DEN;
        if (v > 32767) v = 32767;
        if (v < -32768) v = -32768;
        s_buf[s] = (int16_t)v;
    }
    if (s_jack) uvm2_jack_write(s_buf, (int)ns);

    s_rec = r1;
    if (++s_frame > s_last_frame) restart();
}

/* zsnd + engine/fm: run the 262 lines, then render with the writes at their
 * line positions.  The two halves are timed separately. */
static void play_frame_cmd(void)
{
    uint32_t ns, i, t0, t1, t2, z_us, f_us, total;

    s_acc += SPF_Q16;
    ns = s_acc >> 16;
    s_acc &= 0xFFFFu;

    s_nwr = 0;
    t0 = uvm2_now_us();
    for (i = 0; i < 262u; i++) {
        uint16_t line = (uint16_t)((i + 225u) % 262u);
        uint32_t now_pos = (uint32_t)s_frame * 262u + i;

        s_cur_sample = (uint32_t)(((uint64_t)i * ns) / 262u);
        while (s_cmd_have &&
               rec_pos(s_cmd_frame, s_cmd_line) <= now_pos) {
            zsnd_m68k_write(&s_zsnd, s_cmd_ad >> 8,
                            (uint8_t)(s_cmd_ad & 0xFFu));
            s_cmd_i++;
            s_cmd_have = read_cmd(s_cmd_i, &s_cmd_frame, &s_cmd_line,
                                  &s_cmd_ad);
        }
        zsnd_run_line(&s_zsnd, line);
    }
    t1 = uvm2_now_us();

    {
        uint32_t pos = 0;

        for (i = 0; i < s_nwr; i++) {
            uint32_t at = s_wr[i].sample;

            if (at > ns) at = ns;
            if (at > pos) {
                fm_render(&s_fm, s_buf + pos, at - pos);
                pos = at;
            }
            fm_write(&s_fm, s_wr[i].part, s_wr[i].reg, s_wr[i].data);
        }
        if (pos < ns) fm_render(&s_fm, s_buf + pos, ns - pos);
    }
    t2 = uvm2_now_us();

    z_us = t1 - t0;
    f_us = t2 - t1;
    total = t2 - t0;
    s_z80_busy += z_us;
    s_fm_busy += f_us;
    s_busy += total;
    if (total > s_max) s_max = total;
    s_frames++;

    for (i = 0; i < ns; i++) {
        int32_t v = (int32_t)s_buf[i] * GAIN_NUM / GAIN_DEN;
        if (v > 32767) v = 32767;
        if (v < -32768) v = -32768;
        s_buf[i] = (int16_t)v;
    }
    if (s_jack) uvm2_jack_write(s_buf, (int)ns);

    s_frame++;
    if (s_frame == RACE_END && !s_keyons_printed) {
        print_keyons();
        s_keyons_printed = 1;
    }
    if (s_frame > s_last_frame) restart();
}

static void play_frame(void)
{
    if (s_mode) play_frame_cmd();
    else play_frame_ym();
}

static void stats(uint32_t now)
{
    uint32_t el = now - s_win_start;
    int n;
    char line[112];

    if (el < 1000000u) return;
    s_z80_pct = (uint32_t)(((uint64_t)s_z80_busy * 100u + el / 2u) / el);
    s_fm_pct = (uint32_t)(((uint64_t)s_fm_busy * 100u + el / 2u) / el);
    s_load_pct = s_z80_pct + s_fm_pct;
    s_max_shown = s_max;
    s_frames_shown = s_frames;

    n = app(line, 0, "FMBENCH load=");
    n += put_u(line + n, s_load_pct);
    n = app(line, n, " z80=");
    n += put_u(line + n, s_z80_pct);
    n = app(line, n, " fm=");
    n += put_u(line + n, s_fm_pct);
    n = app(line, n, " max_us=");
    n += put_u(line + n, s_max_shown);
    n = app(line, n, " frames=");
    n += put_u(line + n, s_frames_shown);
    n = app(line, n, s_frame >= RACE_FRAME ? " part=race" : " part=menu");
    n = app(line, n, s_jack ? " jack=1" : " jack=0");
    n = app(line, n, " mhz=");
    n += put_u(line + n, SYS_MHZ);
    line[n] = 0;
    log_line(line);

    n = app(s_line1, 0, "LOAD ");
    n += put_u(s_line1 + n, s_load_pct);
    n = app(s_line1, n, " Z80 ");
    n += put_u(s_line1 + n, s_z80_pct);
    n = app(s_line1, n, " FM ");
    n += put_u(s_line1 + n, s_fm_pct);
    s_line1[n] = 0;
    n = app(s_line2, 0, "MAX ");
    n += put_u(s_line2 + n, s_max_shown);
    n = app(s_line2, n, " US ");
    n += put_u(s_line2 + n, SYS_MHZ);
    n = app(s_line2, n, "MHZ");
    s_line2[n] = 0;

    s_z80_busy = s_fm_busy = s_busy = 0;
    s_max = 0;
    s_frames = 0;
    s_win_start = now;
}

static void text(const char *s, int y)
{
    int len = 0;
    while (s[len]) len++;
    vpy_set_text_size(4);
    vpy_print_text(-(len * 135 * 4 / 254), y, s);
}

static void setup(void)
{
    uint32_t rom, cmd = 0, n;

    s_keyons_printed = 0;
    rom = uvm2_sd_read(ROM_PATH, (unsigned char *)ROM_BASE, ROM_MAX);
    if (rom > 0u)
        cmd = uvm2_sd_read(CMD_PATH, (unsigned char *)CMD_BASE, CMD_MAX);
    if (rom > 0u && cmd >= 8u) {
        uint16_t f, l;
        uint32_t ad;

        s_mode = 1;
        s_rom_bytes = rom;
        s_cmd_n = cmd / 8u;
        s_cmd_i = 0;
        s_cmd_have = read_cmd(0, &s_cmd_frame, &s_cmd_line, &s_cmd_ad);
        if (read_cmd(s_cmd_n - 1u, &f, &l, &ad)) s_last_frame = f;
        else s_last_frame = RACE_END - 1u;
    } else {
        s_mode = 0;
        n = uvm2_sd_read(YM_PATH, YM_BASE, YM_MAX);
        if (n < 5u) { s_err = 1; return; }
        s_nrec = n / 5u;
        s_last_frame = rec_frame(s_nrec - 1u);
    }
    s_jack = uvm2_jack_init();
    restart();
    s_win_start = s_next_us = uvm2_now_us();
    s_line1[0] = s_line2[0] = 0;
}

static void loop(void)
{
    uint32_t now = uvm2_now_us();

    if (s_err) {
        text(s_mode ? "NO VRACER/VR.MD" : "NO FMBENCH/YM.BIN", 0);
        return;
    }
    if (s_jack) {
        int guard = 8;
        while (guard-- > 0 && uvm2_jack_space() >= 540) play_frame();
    } else {
        int guard = 8;
        while (guard-- > 0 && (int32_t)(now - s_next_us) >= 0) {
            play_frame();
            s_next_us += FRAME_US;
        }
        if ((int32_t)(now - s_next_us) > 200000) s_next_us = now;
    }
    stats(uvm2_now_us());
    text(s_line1, 20);
    text(s_line2, -20);
}

int main(void)
{
    vpy_run(setup, loop);
    return 0;
}
