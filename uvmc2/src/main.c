/*
 * vrreplay - play the captured Virtua Racing race from VRREPLAY/SCENES.BIN.
 *
 * The file is ROM-derived and never lives in the .um2: it is read from the SD
 * card into PSRAM in slices, then each scene is drawn as a set of chained
 * polylines.  Scene k is the race's frames 4k..4k+3, so it starts at
 * k*4/60 s and the 150 scenes loop every 10 s.  The race clock is
 * uvm2_now_us(), not the frame count: a frame that takes longer to draw must
 * not slow the race down.  If the SDK has no clock, the old 50 Hz frame
 * counting is the fallback.
 */
#include <stdint.h>
#include <stddef.h>

#include "vpy.h"
#include "uvm2_bus.h"
#include "uvm2_sd.h"
#include "uvm2_psram.h"
#include "scenes_format.h"

#define SCENES_PATH "VRREPLAY/SCENES.BIN"
#define SCENES_BASE ((const uint8_t *)(uintptr_t)UVM2_PSRAM_NO_CACHE)

/* A slice is one frame's SD read into PSRAM.  607,972 bytes / 65,536 = 10
 * slices, so playback starts well before the test's 150th frame. */
#define VRS_SLICE 65536u
/* The USB debug monitor owns the PSRAM from 0x117C0000, 0x7C0000 bytes in:
 * keep the scene file below that.  SCENES.BIN is 607,972 bytes. */
#define VRS_PSRAM_MAX 0x7C0000u

/* Deflection units per screen pixel.  The VPy drawing area is +/-16129
 * (127 logical units * 127); 126 puts the 256-pixel width at
 * 256*126 = 32256, i.e. +/-16128, and keeps the 256:224 aspect. */
#define VRS_SCALE 126
#define VRS_CX 128
#define VRS_CY 112
#define VRS_BRIGHTNESS 90

/* Fallback only: one scene is 4 race frames, and 60 race frames fill 50
 * Vectrex frames, so a scene is 200/300 s and every frame adds 60/300 s. */
#define RACE_HZ 60u
#define SCENE_RACE_FRAMES 4u
#define SCENE_SPAN (SCENE_RACE_FRAMES * 50u) /* in 1/300 s units */

/* Clock timing.  A scene is 4/60 s = 200000/3 us; 150 scenes are 10 s. */
#define RACE_LOOP_US 10000000u
#define SCENE_US_NUM 3u
#define SCENE_US_DEN 200000u

/* Whole-ms average of the frame time over the last 16 frames. */
#define FRAME_TIME_WINDOW 16

/* VRSTAT: once a second while playing, one line over the frames since the
 * window opened.  A cutoff change, a pause/resume and the start of playback
 * open a new window; loading and paused frames are not counted. */
#define STAT_PERIOD_US 1000000u

/* The cutoff at each s_cut index, and the value the log prints. */
static const uint8_t s_cuts[VRS_THRESHOLD_COUNT] = {
    (uint8_t)VRS_THRESHOLD_0, (uint8_t)VRS_THRESHOLD_4,
    (uint8_t)VRS_THRESHOLD_16, (uint8_t)VRS_THRESHOLD_64
};

/* Two info lines at the top, at twice the old text size (3 -> 6). */
#define INFO_TEXT_SIZE 6
#define INFO_Y1 116
#define INFO_Y2 99

/* uvm2_pico_main.c: set before the game's main().  With UVM2_USB_MONITOR it has
 * already reset the PSRAM and loaded MONITOR.BIN by then, so init only when it
 * did not run (an image built without the monitor or dual core). */
extern int uvm2_psram_ready;

static uvm2_sd_file s_file;
static int s_load_state; /* 0 = loading, 1 = ready, -1 = error */
static uint32_t s_file_len;
static uint32_t s_loaded;
static const char *s_error;

static int s_cut;      /* index into {0,4,16,64}, starts at 16 */
static int s_scene;
static int s_paused;
static int s_info;
static uint32_t s_acc; /* fallback accumulator: 60 per 50 Hz frame */
static int s_prev_btn;
static int s_joy_state;

/* Race clock and frame-time window.  s_clock is 1 only while uvm2_now_us()
 * returns a usable timestamp; when it returns 0 the loop uses s_acc. */
static int s_clock;
static uint32_t s_last_us;
static uint32_t s_race_us; /* elapsed race time, 0 .. RACE_LOOP_US */
static uint32_t s_ft_us[FRAME_TIME_WINDOW];
static uint32_t s_ft_sum;
static int s_ft_n;
static int s_ft_pos;

/* The current VRSTAT window: microseconds since it opened, sum and longest
 * frame time, and the number of frames counted. */
static uint32_t s_stat_start_us;
static uint32_t s_stat_sum_us;
static uint32_t s_stat_max_us;
static uint32_t s_stat_frames;

/* The compiler cannot see the length from the pointer arithmetic above, so
 * return it explicitly. */
static int put_dec2(char *dst, uint32_t v, int width)
{
    char tmp[10];
    int len = 0, n = 0;
    do {
        tmp[len++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u);
    while (len < width) tmp[len++] = '0';
    while (len > 0) dst[n++] = tmp[--len];
    return n;
}

/* Start of scene k: k*4/60 s = k*200000/3 us, rounded up so that
 * scene_from_us(scene_start_us(k)) is exactly k. */
static uint32_t scene_start_us(int scene)
{
    return ((uint32_t)scene * SCENE_US_DEN + (SCENE_US_NUM - 1u)) / SCENE_US_NUM;
}

static int scene_from_us(uint32_t us)
{
    uint32_t scene = (us * SCENE_US_NUM) / SCENE_US_DEN;
    return (int)(scene % VRS_SCENE_COUNT);
}

/* Ring of the last FRAME_TIME_WINDOW frame intervals, in microseconds. */
static void add_frame_time(uint32_t dt)
{
    if (s_ft_n < FRAME_TIME_WINDOW) {
        s_ft_us[s_ft_pos] = dt;
        s_ft_sum += dt;
        s_ft_n++;
    } else {
        s_ft_sum -= s_ft_us[s_ft_pos];
        s_ft_us[s_ft_pos] = dt;
        s_ft_sum += dt;
    }
    s_ft_pos = (s_ft_pos + 1) % FRAME_TIME_WINDOW;
}

/* Rounded whole-ms average, or -1 when there is no clock / no sample yet. */
static int frame_time_ms(void)
{
    if (!s_clock || s_ft_n == 0) return -1;
    uint32_t count = (uint32_t)s_ft_n;
    uint32_t avg_us = (s_ft_sum + count / 2u) / count;
    return (int)((avg_us + 500u) / 1000u);
}

/* Open a new VRSTAT window at `now`: a cutoff change, a pause/resume, the
 * start of playback or the return of the clock discards the partial second. */
static void stats_reset(uint32_t now)
{
    s_stat_start_us = now;
    s_stat_sum_us = 0;
    s_stat_max_us = 0;
    s_stat_frames = 0;
}

/* Stroke count of a block, without drawing it: the VRSTAT line's `strokes`
 * must belong to the scene and cutoff it reports. */
static uint32_t scene_strokes(uint16_t scene, uint8_t threshold)
{
    uint32_t off = vrs_block_offset(SCENES_BASE, scene, threshold);
    const uint8_t *p = SCENES_BASE + off;
    uint16_t npl = vrs_get_u16(p);
    uint32_t strokes = 0;
    p += 2;
    for (uint16_t i = 0; i < npl; i++) {
        uint8_t n = *p++;
        p += (uint32_t)n * 2u;
        if (n >= (uint8_t)VRS_MIN_POINTS) strokes += (uint32_t)(n - 1u);
    }
    return strokes;
}

/* One line a second over the frames in this window.  Rounded whole ms, like
 * the info line: 28 means the frames averaged 28 ms, i.e. 1000/28 Hz. */
static void stats_log(void)
{
    uint32_t avg_us = (s_stat_sum_us + s_stat_frames / 2u) / s_stat_frames;
    vpy_log("VRSTAT cut=%u scene=%u strokes=%u ms_avg=%u ms_max=%u frames=%u\n",
            (unsigned)s_cuts[s_cut], (unsigned)s_scene,
            (unsigned)scene_strokes((uint16_t)s_scene, s_cuts[s_cut]),
            (unsigned)((avg_us + 500u) / 1000u),
            (unsigned)((s_stat_max_us + 500u) / 1000u),
            (unsigned)s_stat_frames);
}

static void draw_text_centered(const char *s, int y, int size)
{
    int len = 0;
    while (s[len]) len++;
    int w = len * 135 * size; /* font advance: 90 grid units * size * 1.5, deflection */
    int x = -(w / 254);       /* half the width, in VPy logical units */
    vpy_set_text_size(size);
    vpy_print_text(x, y, s);
}

static void draw_line_centered(const char *s, int y, int size)
{
    draw_text_centered(s, y, size);
}

static int header_ok(void)
{
    if (!vrs_has_magic(SCENES_BASE)) return 0;
    if (vrs_get_u16(SCENES_BASE + 4) != (uint16_t)VRS_SCENE_COUNT) return 0;
    if (SCENES_BASE[6] != (uint8_t)VRS_THRESHOLD_COUNT) return 0;
    if (SCENES_BASE[7] != (uint8_t)VRS_THRESHOLD_0 ||
        SCENES_BASE[8] != (uint8_t)VRS_THRESHOLD_4 ||
        SCENES_BASE[9] != (uint8_t)VRS_THRESHOLD_16 ||
        SCENES_BASE[10] != (uint8_t)VRS_THRESHOLD_64) return 0;
    for (uint16_t scene = 0; scene < VRS_SCENE_COUNT; scene++) {
        for (uint8_t t = 0; t < VRS_THRESHOLD_COUNT; t++) {
            uint32_t off = vrs_block_offset(SCENES_BASE, scene, t);
            if (off < VRS_DATA_START || off + 2u > s_file_len) return 0;
        }
    }
    return 1;
}

/* Read one slice, or finish/validate.  Called once per frame while loading. */
static void load_slice(void)
{
    if (s_load_state != 0) return;
    uint32_t n = uvm2_sd_next(&s_file, (unsigned char *)(uintptr_t)(SCENES_BASE + s_loaded), VRS_SLICE);
    if (n == 0u && s_loaded < s_file_len) {
        s_load_state = -1;
        s_error = "BAD VRREPLAY/SCENES.BIN";
        uvm2_sd_close(&s_file);
        return;
    }
    s_loaded += n;
    if (s_loaded < s_file_len) return;
    uvm2_sd_close(&s_file);
    if (!header_ok()) {
        s_load_state = -1;
        s_error = "BAD VRREPLAY/SCENES.BIN";
    } else {
        s_load_state = 1;
        /* Start the race clock and the frame-time window with the first
         * playable frame, so loading does not count as race time. */
        s_scene = 0;
        s_race_us = 0;
        s_acc = 0;
        s_ft_n = 0;
        s_ft_sum = 0;
        s_ft_pos = 0;
        stats_reset(s_last_us);
    }
}

/* One block: the first point is the blanked move, each later point a stroke.
 * Because each stroke starts where the previous one ended, the SDK chains them
 * and a polyline costs exactly one jump. */
static uint32_t draw_scene(uint16_t scene, uint8_t threshold)
{
    uint32_t off = vrs_block_offset(SCENES_BASE, scene, threshold);
    const uint8_t *p = SCENES_BASE + off;
    uint16_t npl = vrs_get_u16(p);
    p += 2;
    uint32_t strokes = 0;
    for (uint16_t i = 0; i < npl; i++) {
        uint8_t n = *p++;
        if (n < (uint8_t)VRS_MIN_POINTS) {
            p += (uint32_t)n * 2u;
            continue;
        }
        int32_t px = ((int32_t)p[0] - VRS_CX) * VRS_SCALE;
        int32_t py = (VRS_CY - (int32_t)p[1]) * VRS_SCALE;
        p += 2;
        for (uint8_t j = 1; j < n; j++) {
            int32_t nx = ((int32_t)p[0] - VRS_CX) * VRS_SCALE;
            int32_t ny = (VRS_CY - (int32_t)p[1]) * VRS_SCALE;
            p += 2;
            vpy_draw_line_dev(px, py, nx, ny, VRS_BRIGHTNESS);
            px = nx;
            py = ny;
            strokes++;
        }
    }
    return strokes;
}

static void draw_info(int scene, uint32_t strokes)
{
    char buf[32];

    /* Line 1: CUT 16  28 MS */
    int n = 0;
    buf[n++] = 'C'; buf[n++] = 'U'; buf[n++] = 'T'; buf[n++] = ' ';
    n += put_dec2(buf + n, s_cuts[s_cut], 0);
    buf[n++] = ' '; buf[n++] = ' ';
    int ms = frame_time_ms();
    if (ms < 0) {
        buf[n++] = '-'; buf[n++] = '-';
    } else {
        n += put_dec2(buf + n, (uint32_t)ms, 0);
    }
    buf[n++] = ' '; buf[n++] = 'M'; buf[n++] = 'S';
    buf[n] = 0;
    draw_text_centered(buf, INFO_Y1, INFO_TEXT_SIZE);

    /* Line 2: SCENE 025  STROKES 301 */
    n = 0;
    buf[n++] = 'S'; buf[n++] = 'C'; buf[n++] = 'E'; buf[n++] = 'N'; buf[n++] = 'E';
    buf[n++] = ' ';
    n += put_dec2(buf + n, (uint32_t)scene, 3);
    buf[n++] = ' '; buf[n++] = ' ';
    buf[n++] = 'S'; buf[n++] = 'T'; buf[n++] = 'R'; buf[n++] = 'O';
    buf[n++] = 'K'; buf[n++] = 'E'; buf[n++] = 'S'; buf[n++] = ' ';
    n += put_dec2(buf + n, strokes, 0);
    buf[n] = 0;
    draw_text_centered(buf, INFO_Y2, INFO_TEXT_SIZE);
}

static void draw(void)
{
    if (s_load_state < 0) {
        draw_line_centered(s_error, 0, 5);
        return;
    }
    if (s_load_state == 0) {
        draw_line_centered("LOADING", 0, 5);
        return;
    }

    uint32_t strokes = draw_scene((uint16_t)s_scene, (uint8_t)s_cut);
    if (s_info) draw_info(s_scene, strokes);
}

static void setup(void)
{
    s_cut = 2; /* 16 */
    s_scene = 0;
    s_paused = 0;
    s_info = 1;
    s_acc = 0;
    s_prev_btn = 0;
    s_joy_state = 0;
    s_race_us = 0;
    s_ft_n = 0;
    s_ft_sum = 0;
    s_ft_pos = 0;
    {
        uint32_t now = uvm2_now_us();
        s_clock = (now != 0u);
        s_last_us = now;
        stats_reset(now);
    }

    if (uvm2_psram_ready != 1) {
        uvm2_qmi_bring_up();
        if (!uvm2_psram_init()) {
            s_load_state = -1;
            s_error = "NO PSRAM";
            return;
        }
    }
    if (!uvm2_sd_open(SCENES_PATH, &s_file)) {
        s_load_state = -1;
        s_error = "NO VRREPLAY/SCENES.BIN";
        return;
    }
    s_file_len = s_file.len;
    if (s_file_len < VRS_DATA_START || s_file_len > VRS_PSRAM_MAX) {
        s_load_state = -1;
        s_error = "BAD VRREPLAY/SCENES.BIN";
        uvm2_sd_close(&s_file);
        return;
    }
    s_load_state = 0;
    s_loaded = 0;
}

static void loop(void)
{
    uint32_t now = uvm2_now_us();

    if (now == 0u) {
        /* No clock: fall back to counting 50 Hz frames, starting from the
         * scene that is on screen. */
        if (s_clock) {
            s_clock = 0;
            s_acc = 0;
            stats_reset(0);
        }
    } else if (!s_clock) {
        /* First usable timestamp: continue from the scene on screen. */
        s_clock = 1;
        s_last_us = now;
        s_race_us = scene_start_us(s_scene);
        s_ft_n = 0;
        s_ft_sum = 0;
        s_ft_pos = 0;
        stats_reset(now);
    } else {
        uint32_t dt = now - s_last_us;
        s_last_us = now;
        if (s_load_state == 1) {
            add_frame_time(dt);
            if (!s_paused) {
                s_race_us += dt;
                if (s_race_us >= RACE_LOOP_US) s_race_us %= RACE_LOOP_US;
                s_scene = scene_from_us(s_race_us);

                /* Paused and loading frames never reach this window. */
                s_stat_sum_us += dt;
                if (dt > s_stat_max_us) s_stat_max_us = dt;
                s_stat_frames++;
                if (now - s_stat_start_us >= STAT_PERIOD_US) {
                    stats_log();
                    stats_reset(now);
                }
            }
        }
    }

    load_slice();

    int b = 0;
    for (int i = 1; i <= 4; i++) b |= vpy_j1_button(i) << (i - 1);
    int pressed = b & ~s_prev_btn;
    s_prev_btn = b;

    if (pressed & 0x1) { if (s_cut > 0) { s_cut--; if (s_clock) stats_reset(s_last_us); } }
    if (pressed & 0x2) { if (s_cut < 3) { s_cut++; if (s_clock) stats_reset(s_last_us); } }
    if (pressed & 0x4) { s_paused = !s_paused; if (s_clock) stats_reset(s_last_us); }
    if (pressed & 0x8) s_info = !s_info;

    if (s_paused && s_load_state == 1) {
        int x = vpy_j1_x();
        if (s_joy_state == 0) {
            if (x > 64) {
                s_scene = (s_scene + 1) % (int)VRS_SCENE_COUNT;
                if (s_clock) s_race_us = scene_start_us(s_scene);
                s_acc = 0;
                s_joy_state = 2;
            } else if (x < -64) {
                s_scene = (s_scene + (int)VRS_SCENE_COUNT - 1) % (int)VRS_SCENE_COUNT;
                if (s_clock) s_race_us = scene_start_us(s_scene);
                s_acc = 0;
                s_joy_state = 1;
            }
        } else if (s_joy_state == 2 && x < 32) {
            s_joy_state = 0;
        } else if (s_joy_state == 1 && x > -32) {
            s_joy_state = 0;
        }
    } else {
        s_joy_state = 0;
    }

    /* Fallback only: when there is no clock, the race still advances one
     * scene per 200/300 s of 50 Hz frames. */
    if (s_load_state == 1 && !s_paused && !s_clock) {
        s_acc += RACE_HZ;
        while (s_acc >= SCENE_SPAN) {
            s_acc -= SCENE_SPAN;
            s_scene = (s_scene + 1) % (int)VRS_SCENE_COUNT;
        }
    }

    draw();
}

int main(void)
{
    vpy_run(setup, loop);
    return 0;
}
