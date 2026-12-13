/*
 * draw_check.c - host check that the direct drawing path emits the same command
 * list as the old VPy stroke-buffer path.
 *
 * Usage: draw_check VRS1.bin
 *
 * The input is vec_check's OUT: "VRS1", u16 scene count, u8 cutoff count,
 * that many cutoff bytes, then one u32 offset per (scene, cutoff) block, then
 * the blocks.  This uses cutoff 16, the race's cutoff.  For every scene it
 * draws the same fixed HUD and the scene's block twice, once through
 * draw_block.c built with -DDRAW_VIA_VPY and once through the direct build,
 * then compares the command-list bytes and prints JSON.
 *
 * It links the SDK's real emitter (uvm2_draw.c) and the Rust cabi library that
 * the .um2 uses.  The prologue from uvm2_frame_begin() is included in both
 * lists: the comparison starts before the first drawing call and ends after
 * the last one, so it covers exactly one display pass's list build.
 */
#define _POSIX_C_SOURCE 200809L

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "draw_block.h"
#include "uvm2_draw.h"

#ifndef UVM2_CMD_CAPACITY
#define UVM2_CMD_CAPACITY 65536u
#endif

#define LIST_BYTES (UVM2_CMD_CAPACITY * 3u)
#define HEADER_BYTES 11u

/* The fixed HUD used for every scene. */
#define HUD_SPEED 123u
#define HUD_POS   4u
#define HUD_TIME  56u
#define HUD_CUT   16u

typedef void (*hud_fn_t)(uint16_t speed, uint8_t pos, uint8_t time, int manual,
                         uint8_t gearbox, uint8_t gear, uint8_t cut,
                         uint16_t rpm, const vr_map_t *map);
typedef void (*block_fn_t)(const uint8_t *block, uint32_t len);

/* The -DDRAW_VIA_VPY build of draw_block.c renames its three exports. */
void draw_text_centered_vpy(const char *s, int y, int size);
void draw_hud_vpy(uint16_t speed, uint8_t pos, uint8_t time, int manual,
                  uint8_t gearbox, uint8_t gear, uint8_t cut, uint16_t rpm,
                  const vr_map_t *map);
void draw_block_vpy(const uint8_t *block, uint32_t len);

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint8_t *read_file(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    uint8_t *data;
    long n;

    if (!f) {
        fprintf(stderr, "draw_check: cannot open %s\n", path);
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    n = ftell(f);
    if (n < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    data = malloc((size_t)n ? (size_t)n : 1u);
    if (!data) {
        fclose(f);
        return NULL;
    }
    if (fread(data, 1, (size_t)n, f) != (size_t)n) {
        free(data);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *size = (size_t)n;
    return data;
}

static void build_frame(hud_fn_t hud, block_fn_t blockfn, const uint8_t *blk,
                        uint32_t len, uint8_t *out, uint32_t *cmds,
                        uint32_t *cycles)
{
    uint32_t n;

    /* Put both builds in the same state: init() reprograms the VIA and
     * primes the holds, then frame_begin() opens the list. */
    uvm2_draw_init();
    uvm2_frame_begin();
    hud((uint16_t)HUD_SPEED, (uint8_t)HUD_POS, (uint8_t)HUD_TIME, 0,
        0u, 0u, (uint8_t)HUD_CUT, (uint16_t)12000, (const vr_map_t *)0);
    blockfn(blk, len);
    n = uvm2_list_commands();
    *cmds = n;
    *cycles = uvm2_list_cycles();
    if ((uint64_t)n * 3u > LIST_BYTES) {
        fprintf(stderr, "draw_check: frame list %u commands over capacity\n", n);
        exit(1);
    }
    memcpy(out, uvm2_list_buffer(), (size_t)n * 3u);
}

int main(int argc, char **argv)
{
    uint8_t *file;
    size_t size;
    uint32_t scenes, cutoffs, blocks, cutoff_index = 0;
    uint8_t *vpy_buf, *direct_buf;
    uint64_t tot_vpy = 0, tot_direct = 0;
    uint64_t cyc_vpy = 0, cyc_direct = 0;
    uint32_t identical_scenes = 0, i;

    if (argc != 2) {
        fprintf(stderr, "usage: draw_check VRS1.bin\n");
        return 2;
    }
    file = read_file(argv[1], &size);
    if (!file) {
        fprintf(stderr, "draw_check: read failed\n");
        return 1;
    }
    if (size < HEADER_BYTES || memcmp(file, "VRS1", 4) != 0) {
        fprintf(stderr, "draw_check: not a VRS1 file\n");
        free(file);
        return 1;
    }
    scenes = le16(file + 4);
    cutoffs = file[6];
    blocks = scenes * cutoffs;
    if (cutoffs == 0u || size < HEADER_BYTES + (size_t)blocks * 4u) {
        fprintf(stderr, "draw_check: truncated VRS1 file\n");
        free(file);
        return 1;
    }
    for (i = 0; i < cutoffs; i++) {
        if (file[7u + i] == HUD_CUT) {
            cutoff_index = i;
            break;
        }
    }
    if (cutoff_index >= cutoffs || file[7u + cutoff_index] != HUD_CUT) {
        fprintf(stderr, "draw_check: cutoff %u not in the file\n", HUD_CUT);
        free(file);
        return 1;
    }

    vpy_buf = malloc(LIST_BYTES);
    direct_buf = malloc(LIST_BYTES);
    if (!vpy_buf || !direct_buf) {
        fprintf(stderr, "draw_check: out of memory\n");
        free(vpy_buf);
        free(direct_buf);
        free(file);
        return 1;
    }

    uvm2_draw_init();

    printf("{\"scenes\":[");
    for (i = 0; i < scenes; i++) {
        uint32_t index = i * cutoffs + cutoff_index;
        uint32_t off = le32(file + HEADER_BYTES + (size_t)index * 4u);
        uint32_t next = (index + 1u < blocks)
                            ? le32(file + HEADER_BYTES + (size_t)(index + 1u) * 4u)
                            : (uint32_t)size;
        uint32_t len;
        uint32_t cmds_vpy, cmds_direct, cycles_vpy, cycles_direct;
        int identical;

        if (off > size || next < off || next > size) {
            fprintf(stderr, "draw_check: bad offset in scene %u\n", i);
            free(vpy_buf);
            free(direct_buf);
            free(file);
            return 1;
        }
        len = next - off;
        build_frame(draw_hud_vpy, draw_block_vpy, file + off, len,
                    vpy_buf, &cmds_vpy, &cycles_vpy);
        build_frame(draw_hud, draw_block, file + off, len,
                    direct_buf, &cmds_direct, &cycles_direct);
        identical = (cmds_vpy == cmds_direct) &&
                    memcmp(vpy_buf, direct_buf,
                           (size_t)cmds_vpy * 3u) == 0;

        printf("%s{\"scene\":%u,\"cmds_vpy\":%u,\"cmds_direct\":%u,"
               "\"cycles_vpy\":%u,\"cycles_direct\":%u,\"identical\":%s}",
               i ? "," : "", i, cmds_vpy, cmds_direct,
               cycles_vpy, cycles_direct, identical ? "true" : "false");
        tot_vpy += cmds_vpy;
        tot_direct += cmds_direct;
        cyc_vpy += cycles_vpy;
        cyc_direct += cycles_direct;
        if (identical)
            identical_scenes++;
    }
    printf("],\"cmds_vpy\":%llu,\"cmds_direct\":%llu,"
           "\"cycles_vpy\":%llu,\"cycles_direct\":%llu,"
           "\"identical_scenes\":%u,\"scene_count\":%u}\n",
           (unsigned long long)tot_vpy, (unsigned long long)tot_direct,
           (unsigned long long)cyc_vpy, (unsigned long long)cyc_direct,
           identical_scenes, scenes);

    free(vpy_buf);
    free(direct_buf);
    free(file);
    return 0;
}
