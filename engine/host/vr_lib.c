/*
 * vr_lib.c - the PC host engine behind the playable front end.
 *
 * This is a thin shared-library wrapper around engine/genesis/md.c and
 * engine/vector/vec.c.  It owns one md_t, loads the ROM once, replays
 * tools/svp/race.py's start_race() schedule frame by frame, and converts the
 * newest completed scene to a VRS1 block on request.  No SDL, no window and no
 * per-frame allocation: tools/engine/vr_play.py drives it through ctypes.
 *
 * The auto-start schedule is race.py's, with one addition: for --manual the
 * seventh START press (the one that lands on the course-select screen) also
 * holds pad A, which selects the game's manual gearbox.
 */
#define _POSIX_C_SOURCE 200809L

#include "vr_lib.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "md.h"
#include "vector/vec.h"

#define BOOT_FRAMES 700u
#define START_COUNT 10u
#define START_IDLE 55u
#define START_HELD 5u
#define WAIT_FRAMES 400u
#define GAS_FRAMES 120u
#define START_PERIOD (START_IDLE + START_HELD)
#define RACE_FIRST_FRAME \
    (BOOT_FRAMES + START_COUNT * START_PERIOD + WAIT_FRAMES + GAS_FRAMES)

/* The START press that is on the course-select screen in this model (the
 * schedule's seventh).  Holding pad A with it picks the manual gearbox. */
#define MANUAL_START_INDEX 6u

/* HUD work-RAM addresses, measured on the recorded race (hud-ram.md). */
#define RAM_SPEED 0x9004u   /* u16 big-endian; the byte at 0x9005 is the low one */
#define RAM_POSITION 0x9029u
#define RAM_TIME 0xD055u
#define RAM_GEAR 0x907Du    /* 0-based gear index in manual mode */
#define RAM_GEARBOX 0xD87Au /* 1 with the manual gearbox, 0 for automatic */

#define STROKES_MAX 65536u

static md_t g_md;
static uint8_t *g_rom;
static int g_manual;
static int g_skip;
static int g_race;
static uint32_t g_boot_frame;
static uint32_t g_scene_base;

static vec_work_t g_work;
static md_poly_t g_md_polys[SVP_PACKET_MAX_POLYS];
static vec_poly_t g_polys[SVP_PACKET_MAX_POLYS];
static uint8_t g_block[STROKES_MAX];
static uint32_t g_cache_scene;
static uint8_t g_cache_cutoff;
static uint32_t g_cache_len;

static void release_rom(void)
{
    free(g_rom);
    g_rom = NULL;
}

int vr_open(const char *rom_path, int manual_gearbox)
{
    FILE *f;
    long size;
    uint8_t *buf;

    vr_close();
    g_manual = manual_gearbox ? 1 : 0;
    g_skip = 0;
    g_race = 0;
    g_boot_frame = 0;
    g_scene_base = 0;
    g_cache_scene = 0xffffffffu;
    g_cache_cutoff = 0xffu;
    g_cache_len = 0;

    if (!rom_path) {
        fprintf(stderr, "vr_lib: no ROM path\n");
        return -1;
    }
    f = fopen(rom_path, "rb");
    if (!f) {
        fprintf(stderr, "vr_lib: cannot open %s: %s\n", rom_path,
                strerror(errno));
        return -1;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) <= 0 ||
        (size & 1) != 0 || (unsigned long)size > MD_ROM_MAX_BYTES) {
        fprintf(stderr, "vr_lib: %s is not a usable ROM image\n", rom_path);
        fclose(f);
        return -1;
    }
    rewind(f);
    buf = malloc((size_t)size);
    if (!buf) {
        fclose(f);
        return -1;
    }
    if (fread(buf, 1, (size_t)size, f) != (size_t)size) {
        free(buf);
        fclose(f);
        return -1;
    }
    fclose(f);

    g_rom = buf;
    md_init(&g_md, g_rom, (uint32_t)size);
    return 0;
}

/* Enter the race at race frame 0: apply the skip, drop the boot/menu scene
 * and make scene counts relative to this point.  Also the tail of a state
 * load, so both paths agree. */
static void start_race(void)
{
    if (g_skip)
        md_set_svp_skip(&g_md, SVP_SKIP_RASTER | SVP_SKIP_BLIT);
    md_discard_scene(&g_md);
    g_scene_base = md_scene_count(&g_md);
    g_boot_frame = RACE_FIRST_FRAME;
    g_race = 1;
    g_cache_scene = 0xffffffffu;
    g_cache_cutoff = 0xffu;
    g_cache_len = 0;
}

int vr_autostart_step(void)
{
    uint32_t f;
    uint8_t pad = 0;
    uint32_t start_end;

    if (g_race || g_boot_frame >= RACE_FIRST_FRAME)
        return 0;

    f = g_boot_frame;
    start_end = BOOT_FRAMES + START_COUNT * START_PERIOD;
    if (f >= BOOT_FRAMES && f < start_end) {
        uint32_t rel = f - BOOT_FRAMES;
        uint32_t index = rel / START_PERIOD;
        uint32_t pos = rel % START_PERIOD;

        if (pos >= START_IDLE) {
            pad = MD_START;
            if (g_manual && index == MANUAL_START_INDEX)
                pad = (uint8_t)(pad | MD_A);
        }
    } else if (f >= start_end + WAIT_FRAMES) {
        pad = MD_B;
    }

    md_set_pad(&g_md, pad);
    md_run_frame(&g_md);
    g_boot_frame++;

    if (g_boot_frame == RACE_FIRST_FRAME) {
        start_race();
        return 0;
    }
    return 1;
}

int vr_save_state(const char *path)
{
    uint32_t n;
    uint8_t *buf;
    FILE *f;

    if (!g_rom || !path)
        return -1;
    n = md_state_size();
    buf = malloc(n);
    if (!buf)
        return -1;
    md_save_state(&g_md, buf);
    f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "vr_lib: cannot write %s: %s\n", path,
                strerror(errno));
        free(buf);
        return -1;
    }
    if (fwrite(buf, 1, n, f) != n || fclose(f) != 0) {
        fprintf(stderr, "vr_lib: state write failed: %s\n", path);
        free(buf);
        return -1;
    }
    free(buf);
    return 0;
}

int vr_load_state(const char *path)
{
    uint32_t n;
    uint8_t *buf;
    FILE *f;
    long size;
    int rc;

    if (!g_rom || !path)
        return -1;
    n = md_state_size();
    buf = malloc(n);
    if (!buf)
        return -1;
    f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "vr_lib: cannot read %s: %s\n", path,
                strerror(errno));
        free(buf);
        return -1;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) < 0 ||
        (unsigned long)size != n) {
        fprintf(stderr, "vr_lib: %s is not a version 1 state file\n", path);
        fclose(f);
        free(buf);
        return -1;
    }
    rewind(f);
    if (fread(buf, 1, n, f) != n) {
        fprintf(stderr, "vr_lib: state read failed: %s\n", path);
        fclose(f);
        free(buf);
        return -1;
    }
    fclose(f);
    rc = md_load_state(&g_md, buf, n);
    free(buf);
    if (rc != 0)
        return rc;
    start_race();
    return 0;
}

void vr_frame(uint8_t md_pad)
{
    if (!g_rom)
        return;
    md_set_pad(&g_md, md_pad);
    md_run_frame(&g_md);
}

uint32_t vr_scene_count(void)
{
    uint32_t done;

    if (!g_rom || !g_race)
        return 0;
    done = md_scene_count(&g_md);
    return done > g_scene_base ? done - g_scene_base : 0;
}

uint32_t vr_strokes(uint8_t cutoff_px2, uint8_t *out, uint32_t out_max)
{
    uint32_t n;
    uint32_t i;
    uint32_t id;

    if (!g_rom || !out || out_max < 2u)
        return 0;
    id = vr_scene_count();
    if (id == g_cache_scene && cutoff_px2 == g_cache_cutoff) {
        if (g_cache_len == 0 || g_cache_len > out_max)
            return 0;
        memcpy(out, g_block, g_cache_len);
        return g_cache_len;
    }

    n = md_last_scene(&g_md, g_md_polys, SVP_PACKET_MAX_POLYS);
    if (n > SVP_PACKET_MAX_POLYS)
        n = SVP_PACKET_MAX_POLYS;
    for (i = 0; i < n; i++) {
        unsigned j;
        unsigned vn = g_md_polys[i].n;

        g_polys[i].n = (uint8_t)vn;
        for (j = 0; j < 4u; j++) {
            g_polys[i].x[j] = g_md_polys[i].x[j];
            g_polys[i].y[j] = g_md_polys[i].y[j];
        }
    }
    g_cache_len = vec_convert(&g_work, g_polys, n, cutoff_px2, 0u, g_block,
                              STROKES_MAX);
    g_cache_scene = id;
    g_cache_cutoff = cutoff_px2;
    if (g_cache_len == 0 || g_cache_len > out_max)
        return 0;
    memcpy(out, g_block, g_cache_len);
    return g_cache_len;
}

void vr_hud(uint16_t *speed, uint8_t *position, uint8_t *time, uint8_t *gear)
{
    uint8_t g = 0;

    if (!g_rom)
        return;
    if (speed)
        *speed = (uint16_t)(((uint16_t)md_ram8(&g_md, RAM_SPEED) << 8) |
                            md_ram8(&g_md, RAM_SPEED + 1u));
    if (position)
        *position = md_ram8(&g_md, RAM_POSITION);
    if (time)
        *time = md_ram8(&g_md, RAM_TIME);
    if (gear) {
        if (g_manual && md_ram8(&g_md, RAM_GEARBOX) != 0) {
            g = (uint8_t)(md_ram8(&g_md, RAM_GEAR) + 1u);
            if (g > 7u)
                g = 0;
        }
        *gear = g;
    }
}

void vr_set_skip(int skip)
{
    g_skip = skip ? 1 : 0;
}

void vr_close(void)
{
    release_rom();
    memset(&g_md, 0, sizeof(g_md));
    g_manual = 0;
    g_skip = 0;
    g_race = 0;
    g_boot_frame = 0;
    g_scene_base = 0;
    g_cache_scene = 0xffffffffu;
    g_cache_cutoff = 0xffu;
    g_cache_len = 0;
}
