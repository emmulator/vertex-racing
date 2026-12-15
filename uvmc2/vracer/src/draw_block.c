/*
 * draw_block.c - vracer's drawing, directly through the UVMC2 SDK.
 *
 * The converter gives a VRS1 block: a little-endian u16 polyline count, then
 * per polyline a u8 point count and (u8 x, u8 y) points.  The block and HUD
 * are drawn as chains: one intensity, one absolute jump to the first point,
 * then one delta per segment.  Bit 7 of a block chain's point count marks a
 * road edge, drawn at VR_Z_ROAD; the rest use VR_Z_OTHER.  That is
 * byte-identical to the old
 * vpy_draw_line_dev/vpy_flush path, where every segment queued a stroke and
 * v_directDraw32 called uvm2_draw_intensity, uvm2_draw_move_abs_q4 and
 * uvm2_draw_delta_q4.  A zero-distance move_abs emits nothing
 * (UVM2_PENUP_ZERO is 0) and a repeated intensity is elided by set_z(), so
 * the extra calls disappear in the SDK.
 *
 * The coordinate mapping is the old one exactly: VPy's PiTrex/device units
 * (clamped to +-32000, as sb_push_dev does), then uvm2_view_map() and VS_Q4,
 * the same arithmetic v_directDraw32 uses in sdk_rp2350.c.
 *
 * -DDRAW_VIA_VPY compiles the old per-segment equivalent instead, for
 * host/draw_check.c.  It is not used by a .um2.
 */
#include "draw_block.h"

#include <stddef.h>
#include <stdint.h>

#include "font_data.h"
#include "uvm2_draw.h"

#ifdef DRAW_VIA_VPY
#define DRAW_FN(name) name##_vpy
#else
#define DRAW_FN(name) name
#endif

/* The game's 256x224 picture on the screen.  Screen units are square on the
 * tube (uvm2_draw.c, "the tube when the console never said"), and a Genesis
 * pixel on a 4:3 television is 1.167 times as wide as it is tall.  So at the
 * full width (126 a pixel) the right height is 108 a pixel: 190 units, where
 * 126 drew everything 17% too tall.  The picture sits at the bottom of the
 * +-127 range (DRAW_Y_OFF puts its last line at -127 and its first at +63) and
 * the HUD has the 64 units above it. */
#define DRAW_SCALE 126
#define DRAW_SCALE_Y 108
#define DRAW_Y_OFF (-4141)
#define DRAW_CX 128
#define DRAW_CY 112

/* The block's intensities.  VR_Z_OTHER is today's DRAW_BRIGHT; a road chain
 * (bit 7 of its point count) is drawn at VR_Z_ROAD.  The Makefile passes both
 * as -D; the defaults keep a plain host build working.  VR_ROAD_BRIGHT=0
 * leaves bit 7 alone, because then a 255-point chain keeps its old count. */
#ifndef VR_Z_ROAD
#define VR_Z_ROAD 127
#endif
#ifndef VR_Z_OTHER
#define VR_Z_OTHER 90
#endif
#ifndef VR_ROAD_BRIGHT
#define VR_ROAD_BRIGHT 1
#endif
#define DRAW_BRIGHT VR_Z_OTHER

/* Font metrics from uvmc2-menu/src/font.h, and VPy's logical-unit scale. */
#define FONT_STEP 22
#define FONT_ADV 6
#define VPY_SCALE 127
#define VPY_DEV_MAX 32000

/* The exact conversion in sdk_rp2350.c's v_directDraw32. */
#define VS_Q4(v) ((int)(((v) < 0 ? (long)(v) * 16 - VPY_SCALE / 2 \
                                 : (long)(v) * 16 + VPY_SCALE / 2) / VPY_SCALE))

typedef struct {
    int32_t x, y;      /* device units, the pen's last point */
    int32_t qx, qy;    /* 1/16 units, the last point emitted */
    int started;       /* a direct chain has emitted its intensity and jump */
    uint8_t intensity; /* this chain's beam intensity */
} pen_t;

static int32_t dev_clamp(int32_t v)
{
    if (v > VPY_DEV_MAX)
        return VPY_DEV_MAX;
    if (v < -VPY_DEV_MAX)
        return -VPY_DEV_MAX;
    return v;
}

#ifndef DRAW_VIA_VPY
/* VPy's sb_push_dev() clamp, then v_directDraw32's view_map and VS_Q4. */
static void dev_to_q4(int32_t x, int32_t y, int32_t *qx, int32_t *qy)
{
    int32_t mx = dev_clamp(x);
    int32_t my = dev_clamp(y);

    uvm2_view_map(&mx, &my);
    *qx = VS_Q4(mx);
    *qy = VS_Q4(my);
}
#else
/* One segment exactly as v_directDraw32() in sdk_rp2350.c draws it. */
static void draw_segment_vpy(int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                             uint8_t intensity)
{
    int32_t ax = dev_clamp(x0);
    int32_t ay = dev_clamp(y0);
    int32_t bx = dev_clamp(x1);
    int32_t by = dev_clamp(y1);

    if (intensity == 0)
        return;   /* v_directDraw32's b == 0 guard */
    uvm2_view_map(&ax, &ay);
    uvm2_view_map(&bx, &by);
    uvm2_draw_intensity(intensity);
    uvm2_draw_move_abs_q4(VS_Q4(ax), VS_Q4(ay));
    uvm2_draw_delta_q4(VS_Q4(bx) - VS_Q4(ax), VS_Q4(by) - VS_Q4(ay));
}
#endif

static void pen_begin(pen_t *pen, int32_t x, int32_t y)
{
    pen->x = x;
    pen->y = y;
    pen->qx = 0;
    pen->qy = 0;
    pen->started = 0;
    pen->intensity = VR_Z_OTHER;
}

static void pen_line(pen_t *pen, int32_t x, int32_t y)
{
#ifdef DRAW_VIA_VPY
    draw_segment_vpy(pen->x, pen->y, x, y, pen->intensity);
#else
    int32_t qx, qy;

    dev_to_q4(x, y, &qx, &qy);
    if (!pen->started) {
        int32_t sx, sy;

        dev_to_q4(pen->x, pen->y, &sx, &sy);
        uvm2_draw_intensity(pen->intensity);
        uvm2_draw_move_abs_q4((int)sx, (int)sy);
        pen->qx = sx;
        pen->qy = sy;
        pen->started = 1;
    }
    uvm2_draw_delta_q4((int)(qx - pen->qx), (int)(qy - pen->qy));
    pen->qx = qx;
    pen->qy = qy;
#endif
    pen->x = x;
    pen->y = y;
}

static void font_path(const char *g, int32_t ox, int32_t oy, int32_t step)
{
    pen_t pen;
    int32_t px = ox + (g[0] - '0') * step;
    int32_t py = oy + (g[1] - '0') * step;

    g += 2;
    pen_begin(&pen, px, py);
    while (*g && *g != ' ') {
        int32_t nx = ox + (g[0] - '0') * step;
        int32_t ny = oy + (g[1] - '0') * step;

        pen_line(&pen, nx, ny);
        g += 2;
    }
}

/* x, y in VPy units, the same convention as vpy_print_text. */
static void font_text(int x, int y, const char *s, int size)
{
    const int32_t step = (int32_t)size * FONT_STEP;
    int32_t ox = (int32_t)x * VPY_SCALE;
    int32_t oy = ((int32_t)y - 8) * VPY_SCALE;

    for (; *s; s++, ox += FONT_ADV * step) {
        const char *g;
        unsigned c = (unsigned char)*s;

        if (c >= 'a' && c <= 'z')
            c -= 32;
        if (c < FONT_FIRST || c > FONT_LAST)
            continue;
        g = font_glyphs[c - FONT_FIRST];
        while (*g) {
            font_path(g, ox, oy, step);
            while (*g && *g != ' ')
                g += 2;
            if (*g == ' ')
                g++;
        }
    }
}

/* One short stroke at the centre with the beam's brightness at zero: a list
 * that shows nothing and leaves nothing bright behind (draw_view's settle). */
void DRAW_FN(draw_dark)(void)
{
    pen_t pen;

    pen_begin(&pen, 0, 0);
    pen.intensity = 0;
    pen_line(&pen, VPY_SCALE, 0);
}

void DRAW_FN(draw_text_centered)(const char *s, int y, int size)
{
    int len = 0;

    while (s[len])
        len++;
    font_text(-(len * FONT_ADV * FONT_STEP * size) / (2 * VPY_SCALE),
              y, s, size);
}

void DRAW_FN(draw_text_cx)(const char *s, int cx, int y, int size)
{
    int len = 0;

    while (s[len])
        len++;
    font_text(cx - (len * FONT_ADV * FONT_STEP * size) / (2 * VPY_SCALE),
              y, s, size);
}

void DRAW_FN(draw_text_left)(const char *s, int x, int y, int size)
{
    font_text(x, y, s, size);
}

/* A frame starts from the screen's centre, re-zeroed.  The SDK re-zeroes by
 * itself only before a jump of UVM2_ZERO_JUMP units or more: a frame drawn
 * straight after another one close by started from where the first one's
 * last stroke really ended, not from where it should have, and sat beside
 * it on the console (the mode screen's two frames, photos of 12-11). */
static void pen_zero(void)
{
#ifndef DRAW_VIA_VPY
    uvm2_draw_reset();
#endif
}

void DRAW_FN(draw_path)(const int8_t *pts, int n, int ox, int oy, int bright)
{
    pen_t pen;
    int i;

    if (n < 2)
        return;
    pen_zero();
    pen_begin(&pen, (ox + pts[0]) * VPY_SCALE, (oy + pts[1]) * VPY_SCALE);
    if (bright)
        pen.intensity = (uint8_t)bright;
    for (i = 1; i <= n; i++) {
        int k = i == n ? 0 : i;

        pen_line(&pen, (ox + pts[2 * k]) * VPY_SCALE,
                 (oy + pts[2 * k + 1]) * VPY_SCALE);
    }
}

void DRAW_FN(draw_rect)(int x0, int y0, int x1, int y1, int bright)
{
    pen_t pen;
    int half;

    /* Two halves from the bottom left corner, each from a fresh zero: right
     * then up, and up then right.  As one loop the last stroke missed the
     * first one's start (what a stroke really covers depends on its
     * direction and its tail, the console's calibration); here every stroke
     * goes the same way as the one opposite it, so both halves end at the
     * same place. */
    for (half = 0; half < 2; half++) {
        pen_zero();
        pen_begin(&pen, x0 * VPY_SCALE, y0 * VPY_SCALE);
        if (bright)
            pen.intensity = (uint8_t)bright;
        if (half == 0)
            pen_line(&pen, x1 * VPY_SCALE, y0 * VPY_SCALE);
        else
            pen_line(&pen, x0 * VPY_SCALE, y1 * VPY_SCALE);
        pen_line(&pen, x1 * VPY_SCALE, y1 * VPY_SCALE);
    }
}

/* The HUD's layout, in screen units.  Everything stays inside +-122, the
 * square every console shows; the game's picture ends at y = 63.  The map is
 * on the left, the readouts and the engine-speed bar to its right. */
#define HUD_MAP_X   (-104)    /* the map's centre */
#define HUD_MAP_Y   95
#define HUD_TEXT_X  (-78)     /* left edge of the readouts */
#define HUD_ROW1_Y  121
#define HUD_ROW2_Y  105
#define HUD_TEXT_SIZE 6
#define HUD_GEAR_COL 9      /* the second row's column of the gear's G */
#define HUD_RPM_X   (-78)
#define HUD_RPM_W   190
#define HUD_RPM_Y   86
#define HUD_CUT_Y   78

static int put_u32(char *dst, uint32_t v)
{
    char tmp[10];
    int n = 0, k = 0;

    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u);
    while (n > 0)
        dst[k++] = tmp[--n];
    return k;
}

/* The same, right-aligned in `width` columns (more if it needs them). */
static int put_u32w(char *dst, uint32_t v, int width)
{
    char tmp[10];
    int n = put_u32(tmp, v), k = 0, i;

    while (k + n < width)
        dst[k++] = ' ';
    for (i = 0; i < n; i++)
        dst[k++] = tmp[i];
    return k;
}

static int put_str(char *dst, const char *s)
{
    int n = 0;

    while (s[n]) {
        dst[n] = s[n];
        n++;
    }
    return n;
}

/* The course: one closed chain through at most 32 of the lap's segments; then
 * a short stroke for each rival and a diamond for the player. */
/* VR_MAP_MODE (a test switch): 1 the full map; 0 no map; 2 a cheaper one,
 * with 16 outline points and half of the rivals in each picture. */
#ifndef VR_ZERO_ALL
#define VR_ZERO_ALL 0
#endif
#ifndef VR_HUD_LEAN
#define VR_HUD_LEAN 0
#endif
#ifndef VR_MAP_MODE
#define VR_MAP_MODE 1
#endif
#if VR_MAP_MODE == 2
#define MAP_POINTS 16u
#else
#define MAP_POINTS 32u
#endif

static void draw_map(const vr_map_t *m)
{
#if VR_MAP_MODE == 2
    static uint32_t half;
#endif
    const int32_t cx = HUD_MAP_X, cy = HUD_MAP_Y;
    uint32_t nseg = m->nseg, step, s;
    int32_t fx = 0, fy = 0;
    pen_t pen;
    uint32_t i;

    if (nseg > VR_MAP_SEGS)
        nseg = VR_MAP_SEGS;
    step = (nseg + MAP_POINTS - 1u) / MAP_POINTS;
    if (step == 0u)
        step = 1u;
    for (s = 0; s < nseg; s += step) {
        int32_t x = (cx + m->seg[s][0]) * VPY_SCALE;
        int32_t y = (cy + m->seg[s][1]) * VPY_SCALE;

        if (s == 0u) {
            fx = x;
            fy = y;
            pen_begin(&pen, x, y);
        } else {
            pen_line(&pen, x, y);
        }
    }
    if (nseg != 0u)
        pen_line(&pen, fx, fy);
#if VR_MAP_MODE == 2
    half ^= 1u;
    for (i = 1u + half; i < m->ncars && i < VR_MAP_CARS; i += 2u) {
#else
    for (i = 1; i < m->ncars && i < VR_MAP_CARS; i++) {
#endif
        int32_t x = (cx + m->car[i][0]) * VPY_SCALE;
        int32_t y = (cy + m->car[i][1]) * VPY_SCALE;

        if (m->car[i][0] == VR_MAP_NO_CAR)
            continue;
        pen_begin(&pen, x - VPY_SCALE, y);
        pen_line(&pen, x + VPY_SCALE, y);
    }
    if (m->ncars > 0u) {
        int32_t x = (cx + m->car[0][0]) * VPY_SCALE;
        int32_t y = (cy + m->car[0][1]) * VPY_SCALE;
        const int32_t r = 3 * VPY_SCALE;

        pen_begin(&pen, x - r, y);
        pen.intensity = VR_Z_ROAD;
        pen_line(&pen, x, y + r);
        pen_line(&pen, x + r, y);
        pen_line(&pen, x, y - r);
        pen_line(&pen, x - r, y);
    }
}

void DRAW_FN(draw_hud)(uint16_t speed, uint8_t pos, uint8_t time, int manual,
                       uint8_t gearbox, uint8_t gear, uint8_t cut,
                       uint16_t rpm, const vr_map_t *map, int level)
{
    char line[48];
    int n;

    /* VR_HUD_LEAN (a test switch): text is the HUD's largest cost, about 200
     * bus cycles a character, so the lean HUD drops the words: the speed and
     * the time as bare numbers, P and G for the position and the gear, and
     * no cut readout. */
#if VR_HUD_LEAN
    /* `level` is the options' HUD: 0 MINIMAL, 1 MEDIUM, 2 FULL.  FULL names
     * the two numbers.  Every readout has one place at all three levels and
     * whatever its value (for a printed overlay): the speed ends in the
     * row's column 6, the time in column 15, the names are in the columns
     * before them or those are blank (a blank costs nothing). */
    n = put_str(line, level >= 2 ? "SPD " : "    ");
    n += put_u32w(line + n, speed, 3);
    if (time < 0xF0u) {   /* Free Run (0xF0 + its laps' index) has no clock */
        n += put_str(line + n, level >= 2 ? "  TIME " : "       ");
        n += put_u32w(line + n, time, 2);
    }
#else
    (void)level;
    n = put_str(line, "SPEED ");
    n += put_u32(line + n, speed);
    if (time < 0xF0u) {   /* Free Run (0xF0 + its laps' index) has no clock */
        n += put_str(line + n, "  TIME ");
        n += put_u32(line + n, time);
    }
#endif
    line[n] = 0;
    font_text(HUD_TEXT_X, HUD_ROW1_Y, line, HUD_TEXT_SIZE);

#if VR_HUD_LEAN
    n = put_str(line, time >= 0xF0u ? "L" : "P");
#else
    n = put_str(line, time >= 0xF0u ? "LAP " : "POS ");
#endif
    n += put_u32(line + n, pos);
    if (time >= 0xF0u) {
        n += put_str(line + n, "/");
        n += put_u32(line + n, 5u * ((time & 3u) + 1u));
    }
    if (manual && gearbox != 0u) {
        uint8_t g = (uint8_t)(gear + 1u);

        if (g > 7u)
            g = 0;
#if VR_HUD_LEAN
        while (n < HUD_GEAR_COL)   /* the gear's one place (as above) */
            line[n++] = ' ';
        n += put_str(line + n, "G");
#else
        n += put_str(line + n, "  GEAR ");
#endif
        n += put_u32(line + n, g);
    }
    line[n] = 0;
    font_text(HUD_TEXT_X, HUD_ROW2_Y, line, HUD_TEXT_SIZE);

    /* The engine-speed bar: 6,000..17,000 over HUD_RPM_W units, as the game's
     * own dial; a tick at 15,000, where the automatic gearbox shifts up, and
     * one at the 17,000 limit; at MEDIUM and FULL a short one at 14,000.
     * From the shift point on the bar is drawn twice, so it is brighter. */
    {
        const int32_t x0 = HUD_RPM_X, y = HUD_RPM_Y;
        int32_t r = (int32_t)rpm - 6000;
        int32_t xs = x0 + (int32_t)(9000 * HUD_RPM_W / 11000);
        int32_t xy = x0 + (int32_t)(8000 * HUD_RPM_W / 11000);
        int32_t xe;
        pen_t pen;

        if (r < 0)
            r = 0;
        if (r > 11000)
            r = 11000;
        xe = x0 + (r * HUD_RPM_W) / 11000;
        if (xe > x0) {
            pen_begin(&pen, x0 * VPY_SCALE, y * VPY_SCALE);
            pen_line(&pen, xe * VPY_SCALE, y * VPY_SCALE);
            if (r >= 9000) {
                pen_begin(&pen, xe * VPY_SCALE, (y - 1) * VPY_SCALE);
                pen_line(&pen, x0 * VPY_SCALE, (y - 1) * VPY_SCALE);
            }
        }
        /* The game's dial is grey to 14,000, yellow to 15,000 and red from
         * there (read off its picture): a short tick where the yellow
         * starts (MEDIUM and FULL), the full one where the red does. */
        if (level >= 1) {
            pen_begin(&pen, xy * VPY_SCALE, (y + 2) * VPY_SCALE);
            pen_line(&pen, xy * VPY_SCALE, (y - 2) * VPY_SCALE);
        }
        pen_begin(&pen, xs * VPY_SCALE, (y - 4) * VPY_SCALE);
        pen_line(&pen, xs * VPY_SCALE, (y + 4) * VPY_SCALE);
        pen_begin(&pen, (x0 + HUD_RPM_W) * VPY_SCALE, (y - 4) * VPY_SCALE);
        pen_line(&pen, (x0 + HUD_RPM_W) * VPY_SCALE, (y + 4) * VPY_SCALE);
    }

#if VR_HUD_LEAN
    (void)cut;
#else
    n = put_str(line, "CUT ");
    n += put_u32(line + n, cut);
    line[n] = 0;
    font_text(HUD_TEXT_X, HUD_CUT_Y, line, 3);
#endif

#if VR_MAP_MODE
    if (map != 0 && map->ncars != 0u)
        draw_map(map);
#endif
}

void DRAW_FN(draw_block)(const uint8_t *block, uint32_t len)
{
    const uint8_t *p = block;
    const uint8_t *end = block + len;
    uint16_t npl;
    uint16_t i;

    if (len < 2u)
        return;
    npl = (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
    p += 2;
    for (i = 0; i < npl; i++) {
        uint8_t n;
        int road;

        if (p >= end)
            break;
        n = *p++;
#if VR_ROAD_BRIGHT
        road = (n & 0x80u) != 0u;
        n &= 0x7fu;
#else
        road = 0;
#endif
        if (n < 2u) {
            p += (uint32_t)n * 2u;
            continue;
        }
        if ((uint32_t)(end - p) < (uint32_t)n * 2u)
            break;
        {
            pen_t pen;
            int32_t px = ((int32_t)p[0] - DRAW_CX) * DRAW_SCALE;
            int32_t py = (DRAW_CY - (int32_t)p[1]) * DRAW_SCALE_Y + DRAW_Y_OFF;
            uint8_t j;

            p += 2;
#if VR_ZERO_ALL && !defined(DRAW_VIA_VPY)
            /* Every VR_ZERO_ALL-th chain starts from a fresh zero (1: every
             * chain), so a chain's place depends on at most VR_ZERO_ALL - 1
             * chains drawn before it and the scenery holds still when cars
             * come and go.  About 190 bus cycles a zero. */
            if (i % VR_ZERO_ALL == 0u)
                uvm2_draw_reset();
#endif
            pen_begin(&pen, px, py);
            pen.intensity = (uint8_t)(road ? VR_Z_ROAD : VR_Z_OTHER);
            for (j = 1; j < n; j++) {
                int32_t nx = ((int32_t)p[0] - DRAW_CX) * DRAW_SCALE;
                int32_t ny = (DRAW_CY - (int32_t)p[1]) * DRAW_SCALE_Y + DRAW_Y_OFF;

                pen_line(&pen, nx, ny);
                p += 2;
            }
        }
    }
}
