/*
 * vec_check.c - host harness for engine/vector/vec.c.
 *
 * Usage: vec_check POLYS.vrp OUT.bin [--dist T] [--scenery K] [--thin W]
 *        [--road-bright B] [--tidy N] [--step N] [--step-report]
 *
 * Reads a VRP1 or VRP2 polygon file (magic "VRP1"/"VRP2", u32 scene count,
 * then per scene u32 race frame, u16 polygon count and u8/i16 polygon
 * records; VRP2 adds a u8 colour after the vertex count), converts every
 * scene at cutoffs 0, 4, 16 and 64, and writes a VRS1 file with the same
 * header and offset table as local/replay/SCENES.BIN.  --dist T passes the
 * colour distance threshold T (default 0, the converter before the test) to
 * vec_convert.  --scenery K multiplies the area cutoff for green scenery
 * polygons (default 1, no change).  --thin W draws a thin strip as one centre
 * line (default 0, off; W is the strip width in quarter pixels).
 * --road-bright B marks road edges (default 0, off); with 1 the block reader
 * masks bit 7 of each point count, so the statistics count the road chains'
 * points and strokes correctly.  --step N converts with
 * vec_convert_begin/step/result, N units per step.
 * --step-report (with --step) also prints the largest step's share of each
 * scene's conversion at cutoff 16 as a median and 90th percentile.  Prints one
 * JSON object with the work-struct size and, per cutoff, the means and maxima
 * of strokes, lit length and blanked length (both as build_scenes.py defines
 * them), the mean road strokes and output chains, and the mean host conversion
 * time per scene.
 */
#define _POSIX_C_SOURCE 200809L

#include "vector/vec.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SCENE_COUNT 150u
#define CUTOFF_COUNT 4u
#define HEADER_BYTES 11u
#define BLOCK_MAX 65536u

typedef struct {
    uint32_t frame;
    uint32_t count;
    vec_poly_t *polys;
} scene_t;

static const uint8_t cutoffs[CUTOFF_COUNT] = {0, 4, 16, 64};

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static int read_vrp(const char *path, scene_t *scenes, uint32_t *out_count)
{
    FILE *f = fopen(path, "rb");
    uint8_t *data;
    long size;
    uint32_t count, i, off;
    int v2;

    if (!f) {
        fprintf(stderr, "vec_check: cannot open %s\n", path);
        return -1;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return -1;
    }
    size = ftell(f);
    if (size < 8 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        fprintf(stderr, "vec_check: %s is not a VRP1 file\n", path);
        return -1;
    }
    data = malloc((size_t)size);
    if (!data) {
        fclose(f);
        return -1;
    }
    if (fread(data, 1, (size_t)size, f) != (size_t)size) {
        free(data);
        fclose(f);
        return -1;
    }
    fclose(f);

    if (memcmp(data, "VRP1", 4) == 0) {
        v2 = 0;
    } else if (memcmp(data, "VRP2", 4) == 0) {
        v2 = 1;
    } else {
        free(data);
        fprintf(stderr, "vec_check: %s is not a VRP1/VRP2 file\n", path);
        return -1;
    }
    count = le32(data + 4);
    off = 8;
    if (count > SCENE_COUNT) {
        free(data);
        fprintf(stderr, "vec_check: too many scenes %u\n", count);
        return -1;
    }
    for (i = 0; i < count; i++) {
        uint32_t j;

        if ((size_t)off + 6 > (size_t)size) {
            free(data);
            fprintf(stderr, "vec_check: truncated scene header\n");
            return -1;
        }
        scenes[i].frame = le32(data + off);
        scenes[i].count = le16(data + off + 4);
        off += 6;
        scenes[i].polys = calloc(scenes[i].count ? scenes[i].count : 1,
                                 sizeof(vec_poly_t));
        if (!scenes[i].polys) {
            free(data);
            return -1;
        }
        for (j = 0; j < scenes[i].count; j++) {
            uint32_t v;
            uint8_t nv;

            if ((size_t)off >= (size_t)size) {
                free(data);
                fprintf(stderr, "vec_check: truncated polygon\n");
                return -1;
            }
            nv = data[off++];
            if (nv != 3 && nv != 4) {
                free(data);
                fprintf(stderr, "vec_check: bad vertex count %u\n", nv);
                return -1;
            }
            if (v2) {
                if ((size_t)off >= (size_t)size) {
                    free(data);
                    fprintf(stderr, "vec_check: truncated polygon\n");
                    return -1;
                }
                scenes[i].polys[j].colour = data[off++];
            } else {
                scenes[i].polys[j].colour = 0xffu;
            }
            if ((size_t)off + 4u * nv > (size_t)size) {
                free(data);
                fprintf(stderr, "vec_check: truncated vertices\n");
                return -1;
            }
            scenes[i].polys[j].n = nv;
            for (v = 0; v < nv; v++) {
                scenes[i].polys[j].x[v] =
                    (int16_t)le16(data + off + 4u * v);
                scenes[i].polys[j].y[v] =
                    (int16_t)le16(data + off + 4u * v + 2u);
            }
            off += 4u * nv;
        }
    }
    free(data);
    *out_count = count;
    return 0;
}

static void free_vrp(scene_t *scenes, uint32_t count)
{
    uint32_t i;

    for (i = 0; i < count; i++)
        free(scenes[i].polys);
}

/* build_scenes.py block_lengths(): lit strokes and blanked moves.  With the
 * road-bright encoding on, bit 7 of a point count is the road flag. */
static void block_lengths(const uint8_t *block, int road_bright,
                          double *lit, double *blank)
{
    uint32_t count = le16(block);
    const uint8_t *p = block + 2;
    double pos_x = 128.0, pos_y = 112.0;
    double lit_sum = 0.0, blank_sum = 0.0;
    uint32_t i;

    for (i = 0; i < count; i++) {
        uint32_t points = *p++;
        uint32_t k;
        double first_x = 0.0, first_y = 0.0;
        double last_x = 0.0, last_y = 0.0;

        if (road_bright)
            points &= 0x7fu;
        for (k = 0; k < points; k++) {
            double x = (double)p[2 * k];
            double y = (double)p[2 * k + 1];

            if (k == 0) {
                first_x = x;
                first_y = y;
            } else {
                lit_sum += hypot(x - last_x, y - last_y);
            }
            last_x = x;
            last_y = y;
        }
        blank_sum += hypot(first_x - pos_x, first_y - pos_y);
        pos_x = last_x;
        pos_y = last_y;
        p += 2 * points;
    }
    *lit = lit_sum;
    *blank = blank_sum;
}

static double now_seconds(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static int cmp_double(const void *a, const void *b)
{
    double da = *(const double *)a;
    double db = *(const double *)b;

    return (da > db) - (da < db);
}

#ifdef VEC_PROFILE
/* Microseconds on the same monotonic clock; the conversion takes far less
 * than one 32-bit wrap, so unsigned subtraction is exact. */
static uint32_t now_us(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(((uint64_t)ts.tv_sec * 1000000u +
                       (uint64_t)ts.tv_nsec / 1000u) & 0xffffffffu);
}
#endif

int main(int argc, char **argv)
{
    scene_t scenes[SCENE_COUNT];
    uint32_t scene_count = 0;
    const uint32_t blocks = SCENE_COUNT * CUTOFF_COUNT;
    uint8_t *payload;
    uint32_t offsets[SCENE_COUNT * CUTOFF_COUNT];
    uint32_t lengths[SCENE_COUNT * CUTOFF_COUNT];
    vec_work_t work;
    double lit_sum[CUTOFF_COUNT], blank_sum[CUTOFF_COUNT];
    double lit_max[CUTOFF_COUNT], blank_max[CUTOFF_COUNT];
    uint32_t strokes_sum[CUTOFF_COUNT], strokes_max[CUTOFF_COUNT];
    uint32_t road_strokes_sum[CUTOFF_COUNT];
    uint32_t chains_sum[CUTOFF_COUNT];
    double seconds[CUTOFF_COUNT];
    uint32_t cursor, scene, c, i;
    uint8_t dist_min = 0;
    uint8_t scenery = 1;
    uint8_t thin_q2 = 0;
    uint8_t road_bright = 0;
    uint8_t tidy = 0;
    uint32_t step_units = 0;
    int stepped = 0;
    int step_report = 0;
    uint8_t no_marks = 0;
    double max_share[SCENE_COUNT];
    double share_median = 0.0, share_p90 = 0.0;
    FILE *out;
    int failed = 0;

    if (argc < 3) {
        fprintf(stderr,
                "usage: vec_check POLYS.vrp OUT.bin [--dist T] [--scenery K]"
                " [--thin W] [--road-bright B] [--tidy N] [--step N]"
                " [--step-report]\n");
        return 2;
    }
    for (i = 3; i < (uint32_t)argc; i++) {
        if (strcmp(argv[i], "--dist") == 0 && i + 1 < (uint32_t)argc) {
            long v = strtol(argv[++i], NULL, 10);

            if (v < 0 || v > 255) {
                fprintf(stderr, "vec_check: bad distance threshold %s\n",
                        argv[i]);
                return 2;
            }
            dist_min = (uint8_t)v;
        } else if (strcmp(argv[i], "--scenery") == 0 &&
                   i + 1 < (uint32_t)argc) {
            long v = strtol(argv[++i], NULL, 10);

            if (v < 1 || v > 8) {
                fprintf(stderr, "vec_check: bad scenery multiplier %s\n",
                        argv[i]);
                return 2;
            }
            scenery = (uint8_t)v;
        } else if (strcmp(argv[i], "--thin") == 0 &&
                   i + 1 < (uint32_t)argc) {
            long v = strtol(argv[++i], NULL, 10);

            if (v < 0 || v > 255) {
                fprintf(stderr, "vec_check: bad thin width %s\n", argv[i]);
                return 2;
            }
            thin_q2 = (uint8_t)v;
        } else if (strcmp(argv[i], "--road-bright") == 0 &&
                   i + 1 < (uint32_t)argc) {
            long v = strtol(argv[++i], NULL, 10);

            if (v < 0 || v > 255) {
                fprintf(stderr, "vec_check: bad road-bright flag %s\n",
                        argv[i]);
                return 2;
            }
            road_bright = v ? 1u : 0u;
        } else if (strcmp(argv[i], "--tidy") == 0 &&
                   i + 1 < (uint32_t)argc) {
            long v = strtol(argv[++i], NULL, 10);

            if (v < 0 || v > 7) {
                fprintf(stderr, "vec_check: bad tidy bits %s\n", argv[i]);
                return 2;
            }
            tidy = (uint8_t)v;
        } else if (strcmp(argv[i], "--step") == 0 &&
                   i + 1 < (uint32_t)argc) {
            unsigned long v = strtoul(argv[++i], NULL, 10);

            if (v < 1 || v > 0xfffffffful) {
                fprintf(stderr, "vec_check: bad step size %s\n", argv[i]);
                return 2;
            }
            step_units = (uint32_t)v;
            stepped = 1;
        } else if (strcmp(argv[i], "--step-report") == 0) {
            step_report = 1;
        } else if (strcmp(argv[i], "--no-marks") == 0) {
            no_marks = 1;
        } else {
            fprintf(stderr, "vec_check: bad argument %s\n", argv[i]);
            return 2;
        }
    }
    if (step_report && !stepped) {
        fprintf(stderr, "vec_check: --step-report needs --step N\n");
        return 2;
    }
    vec_set_scenery_mult(scenery);
    vec_set_thin_px(thin_q2);
    vec_set_road_bright(road_bright);
    vec_set_tidy(tidy);
    vec_set_no_marks(no_marks);
    memset(scenes, 0, sizeof(scenes));
    if (read_vrp(argv[1], scenes, &scene_count) != 0) {
        free_vrp(scenes, SCENE_COUNT);
        return 1;
    }
    if (scene_count != SCENE_COUNT) {
        fprintf(stderr, "vec_check: expected %u scenes, got %u\n",
                SCENE_COUNT, scene_count);
        free_vrp(scenes, scene_count);
        return 1;
    }

    payload = malloc((size_t)blocks * BLOCK_MAX);
    if (!payload) {
        free_vrp(scenes, scene_count);
        fprintf(stderr, "vec_check: out of memory\n");
        return 1;
    }
    memset(strokes_sum, 0, sizeof(strokes_sum));
    memset(strokes_max, 0, sizeof(strokes_max));
    memset(road_strokes_sum, 0, sizeof(road_strokes_sum));
    memset(chains_sum, 0, sizeof(chains_sum));
    memset(lit_sum, 0, sizeof(lit_sum));
    memset(lit_max, 0, sizeof(lit_max));
    memset(blank_sum, 0, sizeof(blank_sum));
    memset(blank_max, 0, sizeof(blank_max));
    memset(seconds, 0, sizeof(seconds));
    memset(max_share, 0, sizeof(max_share));
#ifdef VEC_PROFILE
    vec_profile_set_clock(now_us);
#endif

    cursor = 0;
    for (scene = 0; scene < scene_count; scene++) {
        for (c = 0; c < CUTOFF_COUNT; c++) {
            uint32_t index = scene * CUTOFF_COUNT + c;
            uint8_t *block = payload + (size_t)index * BLOCK_MAX;
            double t0 = now_seconds();
            uint32_t len;
            double max_step = 0.0;
            double dt, lit, blank;
            uint32_t strokes = 0;
            uint32_t road_strokes = 0;
            uint32_t chains = 0;

            if (stepped) {
                vec_convert_begin(&work, scenes[scene].polys,
                                  scenes[scene].count, cutoffs[c], dist_min,
                                  block, BLOCK_MAX);
                for (;;) {
                    double step0 = now_seconds();
                    int done = vec_convert_step(&work, step_units);
                    double step_dt = now_seconds() - step0;

                    if (step_dt > max_step)
                        max_step = step_dt;
                    if (done)
                        break;
                }
                len = vec_convert_result(&work);
            } else {
                len = vec_convert(&work, scenes[scene].polys,
                                  scenes[scene].count, cutoffs[c], dist_min,
                                  block, BLOCK_MAX);
            }
            dt = now_seconds() - t0;
            if (c == 2u && step_report)
                max_share[scene] = (dt > 0.0) ? max_step / dt : 0.0;

            if (len == 0) {
                fprintf(stderr, "vec_check: scene %u cutoff %u failed\n",
                        scene, cutoffs[c]);
                failed = 1;
                break;
            }
            lengths[index] = len;
            offsets[index] = (uint32_t)(HEADER_BYTES + blocks * 4u + cursor);
            cursor += len;
            seconds[c] += dt;

            {
                uint32_t count = le16(block);
                const uint8_t *p = block + 2;
                uint32_t k;

                chains = count;
                for (k = 0; k < count; k++) {
                    uint32_t points = (uint32_t)p[0];
                    int road = 0;

                    if (road_bright) {
                        road = (int)(points & 0x80u);
                        points &= 0x7fu;
                    }
                    strokes += points - 1u;
                    if (road)
                        road_strokes += points - 1u;
                    p += 1u + 2u * points;
                }
            }
            block_lengths(block, road_bright, &lit, &blank);
            strokes_sum[c] += strokes;
            road_strokes_sum[c] += road_strokes;
            chains_sum[c] += chains;
            if (strokes > strokes_max[c])
                strokes_max[c] = strokes;
            lit_sum[c] += lit;
            if (lit > lit_max[c])
                lit_max[c] = lit;
            blank_sum[c] += blank;
            if (blank > blank_max[c])
                blank_max[c] = blank;
        }
        if (failed)
            break;
    }
    if (failed) {
        free(payload);
        free_vrp(scenes, scene_count);
        return 1;
    }

    out = fopen(argv[2], "wb");
    if (!out) {
        fprintf(stderr, "vec_check: cannot write %s\n", argv[2]);
        free(payload);
        free_vrp(scenes, scene_count);
        return 1;
    }
    {
        uint8_t header[HEADER_BYTES];
        uint8_t table[SCENE_COUNT * CUTOFF_COUNT * 4u];

        memcpy(header, "VRS1", 4);
        put_le16(header + 4, (uint16_t)scene_count);
        header[6] = CUTOFF_COUNT;
        memcpy(header + 7, cutoffs, CUTOFF_COUNT);
        for (i = 0; i < blocks; i++)
            put_le32(table + 4u * i, offsets[i]);
        if (fwrite(header, 1, sizeof(header), out) != sizeof(header) ||
            fwrite(table, 1, sizeof(table), out) != sizeof(table)) {
            fprintf(stderr, "vec_check: header write failed\n");
            fclose(out);
            free(payload);
            free_vrp(scenes, scene_count);
            return 1;
        }
    }
    for (i = 0; i < blocks; i++) {
        if (fwrite(payload + (size_t)i * BLOCK_MAX, 1, lengths[i], out) !=
            lengths[i]) {
            fprintf(stderr, "vec_check: block write failed\n");
            fclose(out);
            free(payload);
            free_vrp(scenes, scene_count);
            return 1;
        }
    }
    if (fclose(out) != 0) {
        fprintf(stderr, "vec_check: close failed\n");
        free(payload);
        free_vrp(scenes, scene_count);
        return 1;
    }

#ifdef VEC_PROFILE
    /* Profile only the cutoff-16 conversion, summed over all 150 scenes.  The
     * output file is already written, so reusing its cutoff-16 slots for the
     * second pass is harmless. */
    vec_prof_t prof;

    vec_profile_reset();
    for (scene = 0; scene < scene_count; scene++) {
        uint8_t *block = payload + (size_t)(scene * CUTOFF_COUNT + 2u) *
                                       BLOCK_MAX;

        if (vec_convert(&work, scenes[scene].polys, scenes[scene].count, 16,
                        dist_min, block, BLOCK_MAX) == 0) {
            fprintf(stderr, "vec_check: profile scene %u failed\n", scene);
            free(payload);
            free_vrp(scenes, scene_count);
            return 1;
        }
    }
    vec_profile_get(&prof);
#endif

    if (step_report) {
        double sorted[SCENE_COUNT];
        size_t rank;

        memcpy(sorted, max_share, sizeof(sorted));
        qsort(sorted, scene_count, sizeof(double), cmp_double);
        if (scene_count % 2u == 0)
            share_median = 0.5 * (sorted[scene_count / 2u - 1u] +
                                  sorted[scene_count / 2u]);
        else
            share_median = sorted[scene_count / 2u];
        rank = ((size_t)scene_count * 9u + 9u) / 10u;
        if (rank < 1)
            rank = 1;
        if (rank > scene_count)
            rank = scene_count;
        share_p90 = sorted[rank - 1u];
    }

    printf("{\"work_bytes\": %lu, \"per_cutoff\": [",
           (unsigned long)sizeof(vec_work_t));
    for (c = 0; c < CUTOFF_COUNT; c++) {
        printf("%s{\"cutoff\": %u, \"strokes\": {\"mean\": %.4f, \"max\": %u},"
               " \"road_strokes\": {\"mean\": %.4f},"
               " \"chains\": {\"mean\": %.4f},"
               " \"lit_px\": {\"mean\": %.4f, \"max\": %.4f},"
               " \"blank_px\": {\"mean\": %.4f, \"max\": %.4f},"
               " \"us_per_scene\": %.4f}",
               c ? ", " : "", cutoffs[c],
               (double)strokes_sum[c] / (double)scene_count, strokes_max[c],
               (double)road_strokes_sum[c] / (double)scene_count,
               (double)chains_sum[c] / (double)scene_count,
               lit_sum[c] / (double)scene_count, lit_max[c],
               blank_sum[c] / (double)scene_count, blank_max[c],
               seconds[c] / (double)scene_count * 1e6);
    }
    printf("]");
#ifdef VEC_PROFILE
    printf(", \"profile\": {\"calls\": %lu, \"polys\": %lu, \"used\": %lu, "
           "\"skipped_polys\": %lu, \"samples\": %lu, \"kernel_reads\": %lu, "
           "\"add_edge_compares\": %lu, \"shared_compares\": %lu, "
           "\"marked_px\": %lu, \"filled_px\": %lu, \"chain_scans\": %lu, "
           "\"order_compares\": %lu, \"edges\": %lu, \"chains\": %lu, "
           "\"out_bytes\": %lu, \"thin_strips\": %lu, "
           "\"us\": {\"setup\": %.4f, \"edges\": %.4f, "
           "\"shared\": %.4f, \"fill\": %.4f, \"chains\": %.4f, "
           "\"order\": %.4f, \"out\": %.4f}, \"total_us\": %.4f}",
           (unsigned long)prof.calls, (unsigned long)prof.polys,
           (unsigned long)prof.used, (unsigned long)prof.skipped_polys,
           (unsigned long)prof.samples,
           (unsigned long)prof.kernel_reads,
           (unsigned long)prof.add_edge_compares,
           (unsigned long)prof.shared_compares,
           (unsigned long)prof.marked_px, (unsigned long)prof.filled_px,
           (unsigned long)prof.chain_scans,
           (unsigned long)prof.order_compares, (unsigned long)prof.edges,
           (unsigned long)prof.chains, (unsigned long)prof.out_bytes,
           (unsigned long)prof.thin_strips,
           (double)prof.setup_us, (double)prof.edges_us,
           (double)prof.shared_us, (double)prof.fill_us,
           (double)prof.chains_us, (double)prof.order_us,
           (double)prof.out_us, (double)prof.total_us);
#endif
    if (step_report)
        printf(", \"max_step_share_median\": %.4f, "
               "\"max_step_share_p90\": %.4f", share_median, share_p90);
    printf("}\n");

    free(payload);
    free_vrp(scenes, scene_count);
    return 0;
}
