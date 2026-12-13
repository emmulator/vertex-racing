/*
 * svp_replay.c - replay the recorded SVP scenes on our interpreter.
 *
 * For every local/engine/svpscenes/scene_NNN.bin, load the recorded start
 * state and DRAM, run our SSP1601 interpreter to each 68000 event's op stamp,
 * apply the event (DRAM writes into the shared DRAM, port accesses through
 * svp_dsp_m68k_*), then compare every recorded SVP DRAM write (op, address,
 * value) and the end architecture state.  Prints one line per mismatching
 * scene and a final "match M/N  ops_per_sec X".
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "svp_dsp.h"
#include "svp_packets.h"
#include "svp_scene.h"
#include "svp_trace.h"
#ifdef SVP_XLAT
#include "svp_xlat.h"
#define XLAT_ENABLE(d) svp_dsp_set_xlat((d), &svp_xlat)
#else
#define XLAT_ENABLE(d) ((void)0)
#endif

#define ROM_MAX_WORDS (2u * 1024u * 1024u / 2u)

static void run_ops(svp_dsp_t *d, uint32_t n)
{
    svp_dsp_run(d, n);
}

typedef struct {
    svp_dsp_t *dsp;
    svp_write_t *writes;
    size_t count;
    size_t capacity;
    uint32_t keep_mask; /* overlays whose running writes are dropped */
} replay_ctx_t;

/*
 * A write is "kept" unless it was made while a skipped overlay's image was
 * executing.  The interpreter records the program word PC of the writing
 * instruction and the header of the most recently loaded image; overlays run
 * from IRAM (PC below 0x400), resident code and the loader from cart ROM (PC
 * 0x400 and above).  A skipped overlay is identified by the header address
 * the command-2 sequencer passed to the loader (0x1eb7 rasterizer, 0x229f
 * blitter).
 */
static int write_is_kept(const replay_ctx_t *ctx)
{
    const svp_dsp_t *d = ctx->dsp;

    if (d->last_pc >= 0x400u)
        return 1;
    if ((ctx->keep_mask & SVP_SKIP_RASTER) && d->loaded_overlay == 0x1eb7u)
        return 0;
    if ((ctx->keep_mask & SVP_SKIP_BLIT) && d->loaded_overlay == 0x229fu)
        return 0;
    return 1;
}

static void record_write(void *opaque, uint32_t word_addr, uint16_t value)
{
    replay_ctx_t *ctx = opaque;

    if (!write_is_kept(ctx))
        return;
    if (ctx->count >= ctx->capacity) {
        ctx->capacity = ctx->capacity ? ctx->capacity * 2u : 1024u;
        ctx->writes = realloc(ctx->writes, ctx->capacity * sizeof(*ctx->writes));
        if (!ctx->writes) {
            fprintf(stderr, "svp_replay: out of memory\n");
            exit(2);
        }
    }
    ctx->writes[ctx->count].op = ctx->dsp->op_count;
    ctx->writes[ctx->count].word_addr = word_addr;
    ctx->writes[ctx->count].value = value;
    ctx->count++;
}

static int load_rom(const char *path, uint16_t **out, uint32_t *out_words)
{
    FILE *f = fopen(path, "rb");
    long size;
    uint8_t *bytes;
    uint16_t *words;
    size_t i;

    *out = NULL;
    *out_words = 0;
    if (!f)
        return -1;
    if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) <= 0 || (size & 1) != 0 ||
        (unsigned long)size > ROM_MAX_WORDS * 2u) {
        fclose(f);
        return -1;
    }
    rewind(f);
    bytes = malloc((size_t)size);
    if (!bytes) {
        fclose(f);
        return -1;
    }
    if (fread(bytes, 1, (size_t)size, f) != (size_t)size) {
        free(bytes);
        fclose(f);
        return -1;
    }
    fclose(f);

    words = malloc((size_t)size);
    if (!words) {
        free(bytes);
        return -1;
    }
    /* Genesis ROMs are big-endian byte pairs; the DSP and host use words. */
    for (i = 0; i < (size_t)size / 2u; i++)
        words[i] = (uint16_t)(((uint16_t)bytes[2 * i] << 8) | bytes[2 * i + 1]);
    free(bytes);
    *out = words;
    *out_words = (uint32_t)((size_t)size / 2u);
    return 0;
}

static int compare_state(const svp_dsp_t *d, const svp_arch_t *want, char *why,
                         size_t why_len)
{
    svp_arch_t got;
    unsigned i;
    uint32_t p;

    svp_dsp_get_state(d, &got);
    p = (uint32_t)((int32_t)(int16_t)want->x * (int32_t)(int16_t)want->y * 2);
    (void)p;

#define DIFF(name, a, b) do { \
        if ((a) != (b)) { \
            snprintf(why, why_len, "%s (replay %08x, recording %08x)", name, \
                     (unsigned)(a), (unsigned)(b)); \
            return 1; \
        } \
    } while (0)

    DIFF("X", got.x, want->x);
    DIFF("Y", got.y, want->y);
    DIFF("A", got.a, want->a);
    DIFF("ST", got.st, want->st);
    DIFF("STACK pointer", got.stack_ptr, want->stack_ptr);
    for (i = 0; i < 6; i++) {
        if (got.stack[i] != want->stack[i]) {
            snprintf(why, why_len, "stack[%u] (replay %04x, recording %04x)",
                     i, got.stack[i], want->stack[i]);
            return 1;
        }
    }
    DIFF("PC", got.pc, want->pc);
    DIFF("P", got.p, want->p);
    for (i = 0; i < 8; i++) {
        if (got.r[i] != want->r[i]) {
            snprintf(why, why_len, "r%u (replay %02x, recording %02x)",
                     i, got.r[i], want->r[i]);
            return 1;
        }
    }
    for (i = 0; i < 256; i++) {
        if (got.ram0[i] != want->ram0[i]) {
            snprintf(why, why_len, "RAM0[%02x] (replay %04x, recording %04x)",
                     i, got.ram0[i], want->ram0[i]);
            return 1;
        }
        if (got.ram1[i] != want->ram1[i]) {
            snprintf(why, why_len, "RAM1[%02x] (replay %04x, recording %04x)",
                     i, got.ram1[i], want->ram1[i]);
            return 1;
        }
    }
    for (i = 0; i < SVP_DSP_IRAM_WORDS; i++) {
        if (got.iram[i] != want->iram[i]) {
            snprintf(why, why_len, "IRAM[%03x] (replay %04x, recording %04x)",
                     i, got.iram[i], want->iram[i]);
            return 1;
        }
    }
    for (i = 0; i < 5; i++) {
        if (got.pmac_read[i] != want->pmac_read[i]) {
            snprintf(why, why_len,
                     "PM%u read PMAC (replay %08x, recording %08x)", i,
                     got.pmac_read[i], want->pmac_read[i]);
            return 1;
        }
        if (got.pmac_write[i] != want->pmac_write[i]) {
            snprintf(why, why_len,
                     "PM%u write PMAC (replay %08x, recording %08x)", i,
                     got.pmac_write[i], want->pmac_write[i]);
            return 1;
        }
        if (got.pm_raw[i] != want->pm_raw[i]) {
            snprintf(why, why_len, "PM%u raw (replay %04x, recording %04x)",
                     i, got.pm_raw[i], want->pm_raw[i]);
            return 1;
        }
    }
    DIFF("gr13", got.gr13, want->gr13);
    DIFF("PMC", got.pmc, want->pmc);
    DIFF("PMC phase", got.pmc_phase, want->pmc_phase);
    DIFF("XST", got.xst, want->xst);
    DIFF("AL", got.al, want->al);
    /* wait_state is the reference emulator's polling bookkeeping (see
     * svp_scene.h), not SSP1601 architectural state; the interpreter does
     * not poll the 68000-side words, so it is not compared. */
#undef DIFF
    return 0;
}

static void apply_event(svp_dsp_t *dsp, const svp_event_t *e, uint16_t *dram)
{
    if (e->kind == SVP_EV_DRAM_WRITE) {
        dram[e->addr & 0xffffu] = e->value;
    } else if (e->kind == SVP_EV_PORT_WRITE) {
        svp_dsp_m68k_write(dsp, e->addr, e->value);
    } else if (e->kind == SVP_EV_PORT_READ) {
        (void)svp_dsp_m68k_read(dsp, e->addr);
    }
}

static void apply_events_at(svp_dsp_t *dsp, const svp_scene_t *scene,
                            size_t *ei, uint16_t *dram)
{
    while (*ei < scene->event_count && scene->events[*ei].op == dsp->op_count) {
        apply_event(dsp, &scene->events[*ei], dram);
        (*ei)++;
    }
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

typedef struct {
    svp_packets_t *packets;
    svp_dsp_t *dsp;
} packet_ctx_t;

static void packet_write(void *opaque, uint32_t word_addr, uint16_t value)
{
    packet_ctx_t *c = opaque;

    svp_packets_write(c->packets, c->dsp->last_pc, c->dsp->loaded_overlay,
                      word_addr, value);
}

/*
 * Replay one recorded scene and collect its geometry packets.  This is the
 * same event schedule as replay_scene(), without the per-write comparison;
 * --polys uses it to write one VRP1 scene per recording.
 */
static int replay_packets(const svp_scene_t *scene, const svp_bus_t *base_bus,
                          svp_packets_t *packets, uint32_t *out_ops)
{
    svp_bus_t bus = *base_bus;
    svp_dsp_t dsp;
    packet_ctx_t ctx;
    uint16_t *dram;
    size_t ei = 0;

    dram = malloc((size_t)SVP_SCENE_DRAM_WORDS * sizeof(uint16_t));
    if (!dram)
        return -1;
    memcpy(dram, scene->dram, (size_t)SVP_SCENE_DRAM_WORDS * 2u);

    ctx.packets = packets;
    ctx.dsp = &dsp;
    bus.dram = dram;
    bus.on_dram_write = packet_write;
    bus.ctx = &ctx;

    svp_packets_begin(packets);
    svp_dsp_reset(&dsp, &bus);
    svp_dsp_set_state(&dsp, &scene->start);
    XLAT_ENABLE(&dsp);

    while (ei < scene->event_count) {
        uint32_t target = scene->events[ei].op;

        if (dsp.op_count < target) {
            run_ops(&dsp, target - dsp.op_count);
            if (dsp.op_count < target) {
                *out_ops = dsp.op_count;
                free(dram);
                return 1;
            }
        }
        while (ei < scene->event_count && scene->events[ei].op == target) {
            apply_event(&dsp, &scene->events[ei], dram);
            ei++;
        }
    }
    if (dsp.op_count < scene->end_ops)
        run_ops(&dsp, scene->end_ops - dsp.op_count);
    svp_packets_end(packets);
    *out_ops = dsp.op_count;
    free(dram);
    return dsp.op_count == scene->end_ops ? 0 : 1;
}

/* Write one VRP1 scene: u32 race frame, u16 polygon count, then per polygon
 * u8 vertex count and that many little-endian i16 (x, y) pairs. */
static int vrp_write_scene(FILE *f, uint32_t race_frame,
                           const md_poly_t *polys, uint32_t count)
{
    uint8_t hdr[6];
    uint32_t i;
    unsigned j;

    put_le32(hdr, race_frame);
    put_le16(hdr + 4, (uint16_t)count);
    if (fwrite(hdr, 1, sizeof(hdr), f) != sizeof(hdr))
        return -1;
    for (i = 0; i < count; i++) {
        uint8_t rec[17];
        uint8_t n = polys[i].n;

        if (n != 3 && n != 4)
            n = 4;
        rec[0] = n;
        for (j = 0; j < n; j++) {
            put_le16(rec + 1u + 4u * j, (uint16_t)polys[i].x[j]);
            put_le16(rec + 3u + 4u * j, (uint16_t)polys[i].y[j]);
        }
        if (fwrite(rec, 1, 1u + 4u * n, f) != 1u + 4u * n)
            return -1;
    }
    return 0;
}

/* Write COUNT per-op state records starting at op FROM + 1. */
static int trace_scene(const char *path, uint32_t from, uint32_t count,
                       const char *out_path, const svp_bus_t *base_bus)
{
    svp_scene_t scene;
    svp_bus_t bus;
    svp_dsp_t dsp;
    uint16_t *dram;
    uint8_t hdr[SVP_TRACE_HEADER_SIZE];
    size_t ei = 0;
    uint32_t i;
    FILE *f;
    int rc = 1;

    if (svp_scene_load(path, &scene) != 0)
        return 1;
    dram = malloc((size_t)SVP_SCENE_DRAM_WORDS * sizeof(uint16_t));
    if (!dram) {
        svp_scene_free(&scene);
        return 1;
    }
    memcpy(dram, scene.dram, (size_t)SVP_SCENE_DRAM_WORDS * 2u);

    bus = *base_bus;
    bus.dram = dram;
    bus.on_dram_write = NULL;
    bus.ctx = NULL;
    svp_dsp_reset(&dsp, &bus);
    svp_dsp_set_state(&dsp, &scene.start);
    XLAT_ENABLE(&dsp);

    while (dsp.op_count < from && !dsp.halted) {
        apply_events_at(&dsp, &scene, &ei, dram);
        svp_dsp_run(&dsp, 1);
    }
    apply_events_at(&dsp, &scene, &ei, dram);

    f = fopen(out_path, "wb");
    if (!f) {
        free(dram);
        svp_scene_free(&scene);
        return 1;
    }
    memcpy(hdr, SVP_TRACE_MAGIC, 4);
    put_le32(hdr + 4, SVP_TRACE_VERSION);
    put_le32(hdr + 8, (uint32_t)sizeof(svp_trace_rec_t));
    if (fwrite(hdr, 1, sizeof(hdr), f) != sizeof(hdr))
        goto done;

    for (i = 0; i < count; i++) {
        svp_trace_rec_t rec;
        svp_arch_t st;

        if (dsp.halted || dsp.op_count >= scene.end_ops)
            break;
        svp_dsp_run(&dsp, 1);
        svp_dsp_get_state(&dsp, &st);
        svp_trace_fill(&rec, dsp.op_count, &st);
        if (fwrite(&rec, 1, sizeof(rec), f) != sizeof(rec))
            goto done;
        apply_events_at(&dsp, &scene, &ei, dram);
    }
    rc = 0;

done:
    if (fclose(f) != 0)
        rc = 1;
    free(dram);
    svp_scene_free(&scene);
    return rc;
}

static int replay_scene(const svp_scene_t *scene, const svp_bus_t *base_bus,
                        char *why, size_t why_len, uint32_t *first_op)
{
    svp_bus_t bus = *base_bus;
    svp_dsp_t dsp;
    replay_ctx_t ctx;
    uint16_t *dram;
    size_t ei = 0, wi, i;

    dram = malloc((size_t)SVP_SCENE_DRAM_WORDS * sizeof(uint16_t));
    if (!dram)
        return -1;
    memcpy(dram, scene->dram, (size_t)SVP_SCENE_DRAM_WORDS * 2u);

    memset(&ctx, 0, sizeof(ctx));
    ctx.writes = malloc((scene->write_count ? scene->write_count : 1u) *
                        sizeof(*ctx.writes));
    if (!ctx.writes) {
        free(dram);
        return -1;
    }
    ctx.capacity = scene->write_count ? scene->write_count : 1u;
    ctx.dsp = &dsp;

    bus.dram = dram;
    bus.on_dram_write = record_write;
    bus.ctx = &ctx;

    svp_dsp_reset(&dsp, &bus);
    svp_dsp_set_state(&dsp, &scene->start);
    XLAT_ENABLE(&dsp);

    while (ei < scene->event_count) {
        uint32_t target = scene->events[ei].op;
        if (dsp.op_count < target) {
            run_ops(&dsp, target - dsp.op_count);
            if (dsp.op_count < target) {
                *first_op = dsp.op_count;
                snprintf(why, why_len,
                         "stopped at op %u before event at op %u",
                         dsp.op_count, target);
                goto fail;
            }
        }
        if (dsp.op_count > target) {
            *first_op = target;
            snprintf(why, why_len, "event op %u is behind replay op %u",
                     target, dsp.op_count);
            goto fail;
        }
        while (ei < scene->event_count && scene->events[ei].op == target) {
            const svp_event_t *e = &scene->events[ei];
            if (e->kind == SVP_EV_DRAM_WRITE) {
                dram[e->addr & 0xffffu] = e->value;
            } else if (e->kind == SVP_EV_PORT_WRITE) {
                svp_dsp_m68k_write(&dsp, e->addr, e->value);
            } else if (e->kind == SVP_EV_PORT_READ) {
                (void)svp_dsp_m68k_read(&dsp, e->addr);
            }
            ei++;
        }
    }

    if (dsp.op_count < scene->end_ops)
        run_ops(&dsp, scene->end_ops - dsp.op_count);
    if (dsp.op_count != scene->end_ops) {
        *first_op = dsp.op_count;
        snprintf(why, why_len, "end op %u, replay reached %u",
                 scene->end_ops, dsp.op_count);
        goto fail;
    }

    for (wi = 0; wi < ctx.count && wi < scene->write_count; wi++) {
        if (ctx.writes[wi].op != scene->writes[wi].op ||
            ctx.writes[wi].word_addr != scene->writes[wi].word_addr ||
            ctx.writes[wi].value != scene->writes[wi].value) {
            *first_op = ctx.writes[wi].op;
            snprintf(why, why_len,
                     "DRAM write %u: replay op %u addr %04x val %04x, "
                     "recording op %u addr %04x val %04x",
                     (unsigned)wi, ctx.writes[wi].op, ctx.writes[wi].word_addr,
                     ctx.writes[wi].value, scene->writes[wi].op,
                     scene->writes[wi].word_addr, scene->writes[wi].value);
            goto fail;
        }
    }
    if (ctx.count != scene->write_count) {
        *first_op = ctx.count < scene->write_count
                        ? scene->writes[ctx.count].op
                        : scene->writes[scene->write_count - 1].op;
        snprintf(why, why_len, "SVP DRAM writes: replay %u, recording %u",
                 (unsigned)ctx.count, (unsigned)scene->write_count);
        goto fail;
    }
    *first_op = scene->end_ops;
    if (compare_state(&dsp, &scene->end, why, why_len))
        goto fail;

    free(ctx.writes);
    free(dram);
    return 0;

fail:
    (void)i;
    free(ctx.writes);
    free(dram);
    return 1;
}

/*
 * Run one scene at full speed (no skip) and keep every SVP DRAM write except
 * those made while the rasterizer or blitter image is executing.  Used by
 * --skip as the definition of the sequence a skip run must reproduce.
 */
static int collect_kept(const svp_scene_t *scene, const svp_bus_t *base_bus,
                        svp_write_t **out, size_t *out_count)
{
    svp_bus_t bus = *base_bus;
    svp_dsp_t dsp;
    replay_ctx_t ctx;
    uint16_t *dram;
    size_t ei = 0;

    *out = NULL;
    *out_count = 0;
    dram = malloc((size_t)SVP_SCENE_DRAM_WORDS * sizeof(uint16_t));
    if (!dram)
        return -1;
    memcpy(dram, scene->dram, (size_t)SVP_SCENE_DRAM_WORDS * 2u);

    memset(&ctx, 0, sizeof(ctx));
    ctx.writes = malloc((scene->write_count ? scene->write_count : 1u) *
                        sizeof(*ctx.writes));
    if (!ctx.writes) {
        free(dram);
        return -1;
    }
    ctx.capacity = scene->write_count ? scene->write_count : 1u;
    ctx.dsp = &dsp;
    ctx.keep_mask = SVP_SKIP_RASTER | SVP_SKIP_BLIT;

    bus.dram = dram;
    bus.on_dram_write = record_write;
    bus.ctx = &ctx;
    svp_dsp_reset(&dsp, &bus);
    svp_dsp_set_state(&dsp, &scene->start);
    XLAT_ENABLE(&dsp);

    while (ei < scene->event_count) {
        uint32_t target = scene->events[ei].op;
        if (dsp.op_count < target) {
            run_ops(&dsp, target - dsp.op_count);
            if (dsp.op_count < target) {
                free(ctx.writes);
                free(dram);
                return 1;
            }
        }
        while (ei < scene->event_count && scene->events[ei].op == target) {
            apply_event(&dsp, &scene->events[ei], dram);
            ei++;
        }
    }
    if (dsp.op_count < scene->end_ops)
        run_ops(&dsp, scene->end_ops - dsp.op_count);
    if (dsp.op_count != scene->end_ops) {
        free(ctx.writes);
        free(dram);
        return 1;
    }

    *out = ctx.writes;
    *out_count = ctx.count;
    free(dram);
    return 0;
}

/*
 * Run one scene with the rasterizer and blitter skipped.  Starting from
 * start_state when non-NULL (the chain mode's carried state), or the scene's
 * recorded start otherwise.  Stops when execution is back at the dispatcher
 * (word PC 0x042a); events whose recorded op stamp lies beyond that shorter
 * run are applied in order at the end.  Returns the writes the run made (all
 * are kept: the skipped images never execute) and the end architecture state.
 */
static int run_skip(const svp_scene_t *scene, const svp_bus_t *base_bus,
                    const svp_arch_t *start_state, svp_write_t **out,
                    size_t *out_count, svp_arch_t *end_state, uint32_t *out_ops,
                    int *had_tail_events, int *reached_dispatcher)
{
    svp_bus_t bus = *base_bus;
    svp_dsp_t dsp;
    replay_ctx_t ctx;
    uint16_t *dram;
    size_t ei = 0;
    int stopped = 0;
    int left = 0;

    *out = NULL;
    *out_count = 0;
    *had_tail_events = 0;
    *reached_dispatcher = 0;
    dram = malloc((size_t)SVP_SCENE_DRAM_WORDS * sizeof(uint16_t));
    if (!dram)
        return -1;
    memcpy(dram, scene->dram, (size_t)SVP_SCENE_DRAM_WORDS * 2u);

    memset(&ctx, 0, sizeof(ctx));
    ctx.writes = malloc((scene->write_count ? scene->write_count : 1u) *
                        sizeof(*ctx.writes));
    if (!ctx.writes) {
        free(dram);
        return -1;
    }
    ctx.capacity = scene->write_count ? scene->write_count : 1u;
    ctx.dsp = &dsp;

    bus.dram = dram;
    bus.on_dram_write = record_write;
    bus.ctx = &ctx;
    svp_dsp_reset(&dsp, &bus);
    svp_dsp_set_state(&dsp, start_state ? start_state : &scene->start);
    XLAT_ENABLE(&dsp);
    svp_dsp_set_skip(&dsp, SVP_SKIP_RASTER | SVP_SKIP_BLIT);

    while (!dsp.halted && dsp.op_count < scene->end_ops) {
        apply_events_at(&dsp, scene, &ei, dram);
        if (left && dsp.pc == 0x042au) {
            stopped = 1;
            break;
        }
        if (dsp.pc != 0x042au)
            left = 1;
        svp_dsp_run(&dsp, 1);
    }
    apply_events_at(&dsp, scene, &ei, dram);
    while (ei < scene->event_count) {
        apply_event(&dsp, &scene->events[ei], dram);
        ei++;
        *had_tail_events = 1;
    }

    *out = ctx.writes;
    *out_count = ctx.count;
    *out_ops = dsp.op_count;
    *reached_dispatcher = stopped;
    svp_dsp_get_state(&dsp, end_state);
    free(dram);
    return stopped ? 0 : 1;
}

int main(int argc, char **argv)
{
    const char *dir = "local/engine/svpscenes";
    const char *rom_path = getenv("ROM");
    const char *polys_path = NULL;
    char rom_default[4096];
    char pattern[4096];
    uint16_t *rom = NULL;
    uint32_t rom_words = 0;
    svp_bus_t bus;
    glob_t files;
    struct timespec t0, t1;
    unsigned long long total_ops = 0;
    int total = 0, matched = 0;
    int skip_mode = 0, chain_mode = 0;
    int argi;
    size_t i;

    if (!rom_path) {
        const char *home = getenv("HOME");
        snprintf(rom_default, sizeof(rom_default),
                 "%s/ROMs/genesis/Virtua Racing (USA).md", home ? home : "");
        rom_path = rom_default;
    }
    if (load_rom(rom_path, &rom, &rom_words) != 0) {
        fprintf(stderr, "svp_replay: cannot read ROM %s\n", rom_path);
        return 2;
    }

    if (argc == 6 && strcmp(argv[1], "--trace") == 0) {
        svp_bus_t trace_base;
        int rc;

        memset(&trace_base, 0, sizeof(trace_base));
        trace_base.rom = rom;
        trace_base.rom_words = rom_words;
        rc = trace_scene(argv[2], (uint32_t)strtoul(argv[3], NULL, 0),
                         (uint32_t)strtoul(argv[4], NULL, 0), argv[5],
                         &trace_base);
        free(rom);
        return rc;
    }

    for (argi = 1; argi < argc; argi++) {
        if (strcmp(argv[argi], "--skip") == 0) {
            skip_mode = 1;
        } else if (strcmp(argv[argi], "--chain") == 0) {
            chain_mode = 1;
        } else if (strcmp(argv[argi], "--polys") == 0) {
            if (++argi >= argc) {
                fprintf(stderr, "svp_replay: --polys needs a file name\n");
                free(rom);
                return 2;
            }
            polys_path = argv[argi];
        } else {
            dir = argv[argi];
        }
    }

    snprintf(pattern, sizeof(pattern), "%s/scene_*.bin", dir);
    memset(&files, 0, sizeof(files));
    if (glob(pattern, 0, NULL, &files) != 0) {
        fprintf(stderr, "svp_replay: no scene files in %s\n", dir);
        free(rom);
        return 2;
    }

    memset(&bus, 0, sizeof(bus));
    bus.rom = rom;
    bus.rom_words = rom_words;

    if (polys_path && !skip_mode) {
        static svp_packets_t packets;
        static md_poly_t polys[SVP_PACKET_MAX_POLYS];
        unsigned long long total_polys = 0;
        uint32_t written = 0;
        uint8_t hdr[8];
        FILE *pf;

        pf = fopen(polys_path, "wb");
        if (!pf) {
            fprintf(stderr, "svp_replay: cannot write %s\n", polys_path);
            globfree(&files);
            free(rom);
            return 2;
        }
        memcpy(hdr, "VRP1", 4);
        put_le32(hdr + 4, 0);
        if (fwrite(hdr, 1, sizeof(hdr), pf) != sizeof(hdr)) {
            fprintf(stderr, "svp_replay: write failed\n");
            fclose(pf);
            globfree(&files);
            free(rom);
            return 2;
        }

        svp_packets_reset(&packets);
        for (i = 0; i < files.gl_pathc; i++) {
            svp_scene_t scene;
            uint32_t ops = 0;
            uint32_t n;
            int rc;

            if (svp_scene_load(files.gl_pathv[i], &scene) != 0) {
                fprintf(stderr, "svp_replay: cannot load %s\n",
                        files.gl_pathv[i]);
                continue;
            }
            rc = replay_packets(&scene, &bus, &packets, &ops);
            if (rc != 0)
                fprintf(stderr, "svp_replay: %s did not reach end op (got %u)\n",
                        files.gl_pathv[i], (unsigned)ops);
            n = svp_packets_last(&packets, polys, SVP_PACKET_MAX_POLYS);
            if (n > SVP_PACKET_MAX_POLYS)
                n = SVP_PACKET_MAX_POLYS;
            if (vrp_write_scene(pf, scene.start_frame, polys, n) != 0) {
                svp_scene_free(&scene);
                fprintf(stderr, "svp_replay: write failed\n");
                fclose(pf);
                globfree(&files);
                free(rom);
                return 2;
            }
            total_polys += n;
            written++;
            svp_scene_free(&scene);
        }
        if (fseek(pf, 4, SEEK_SET) != 0) {
            fclose(pf);
            globfree(&files);
            free(rom);
            return 2;
        }
        put_le32(hdr, written);
        if (fwrite(hdr, 1, 4, pf) != 4 || fclose(pf) != 0) {
            fprintf(stderr, "svp_replay: write failed\n");
            globfree(&files);
            free(rom);
            return 2;
        }
        printf("wrote %u scenes, %llu polygons\n", (unsigned)written,
               total_polys);
        globfree(&files);
        free(rom);
        return 0;
    }

    clock_gettime(CLOCK_MONOTONIC, &t0);

    if (skip_mode) {
        unsigned long long kept_total = 0, ops_total = 0, full_total = 0;
        int tail_scenes = 0;
        svp_arch_t carry;
        int have_carry = 0;

        memset(&carry, 0, sizeof(carry));
        for (i = 0; i < files.gl_pathc; i++) {
            svp_scene_t scene;
            svp_write_t *kept = NULL, *skipw = NULL;
            size_t kept_count = 0, skip_count = 0, k;
            svp_arch_t end_state;
            uint32_t skip_ops = 0;
            int tail = 0, reached = 0;
            int rc1, rc2, same = 0;
            const char *base;

            total++;
            if (svp_scene_load(files.gl_pathv[i], &scene) != 0) {
                printf("%s: cannot load\n", files.gl_pathv[i]);
                continue;
            }
            memset(&end_state, 0, sizeof(end_state));
            rc1 = collect_kept(&scene, &bus, &kept, &kept_count);
            rc2 = run_skip(&scene, &bus,
                           (chain_mode && have_carry) ? &carry : NULL,
                           &skipw, &skip_count, &end_state, &skip_ops, &tail,
                           &reached);
            if (rc2 == 0 && chain_mode) {
                carry = end_state;
                have_carry = 1;
            }

            base = strrchr(files.gl_pathv[i], '/');
            if (!base)
                base = files.gl_pathv[i];
            else
                base++;

            if (rc1 == 0 && rc2 == 0 && reached && kept_count == skip_count) {
                same = 1;
                for (k = 0; k < kept_count; k++) {
                    if (kept[k].word_addr != skipw[k].word_addr ||
                        kept[k].value != skipw[k].value) {
                        same = 0;
                        printf("%s: first kept-write difference at %u: skip "
                               "addr %04x val %04x, kept addr %04x val %04x\n",
                               base, (unsigned)k, skipw[k].word_addr,
                               skipw[k].value, kept[k].word_addr,
                               kept[k].value);
                        break;
                    }
                }
            }
            if (same)
                matched++;
            else if (rc1 != 0 || rc2 != 0 || !reached)
                printf("%s: skip run %s (kept %u, skip %u, ops %u)\n", base,
                       rc2 != 0 ? "did not reach the dispatcher" : "failed",
                       (unsigned)kept_count, (unsigned)skip_count,
                       (unsigned)skip_ops);
            else
                printf("%s: kept sequence differs (kept %u, skip %u)\n", base,
                       (unsigned)kept_count, (unsigned)skip_count);

            kept_total += kept_count;
            full_total += scene.end_ops;
            ops_total += skip_ops;
            if (tail)
                tail_scenes++;
            free(kept);
            free(skipw);
            svp_scene_free(&scene);
        }

        printf("tail events applied at end in %d/%d scenes\n", tail_scenes,
               total);
        if (chain_mode) {
            printf("chain kept match %d/%d\n", matched, total);
        } else {
            double n = total ? (double)total : 1.0;
            printf("kept match %d/%d  kept_writes_mean %.4f  ops_mean %.4f  "
                   "full_ops_mean %.4f\n", matched, total,
                   (double)kept_total / n, (double)ops_total / n,
                   (double)full_total / n);
        }
    } else {
        for (i = 0; i < files.gl_pathc; i++) {
            svp_scene_t scene;
            char why[320];
            uint32_t first_op = 0;
            int rc;

            total++;
            if (svp_scene_load(files.gl_pathv[i], &scene) != 0) {
                printf("%s: cannot load\n", files.gl_pathv[i]);
                continue;
            }
            why[0] = '\0';
            rc = replay_scene(&scene, &bus, why, sizeof(why), &first_op);
            total_ops += scene.end_ops;
            if (rc == 0) {
                matched++;
            } else if (rc == 1) {
                const char *base = strrchr(files.gl_pathv[i], '/');
                printf("%s: first difference at op %u: %s\n",
                       base ? base + 1 : files.gl_pathv[i], first_op, why);
            } else {
                printf("%s: replay error\n", files.gl_pathv[i]);
            }
            svp_scene_free(&scene);
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);

    if (!skip_mode) {
        double secs = (double)(t1.tv_sec - t0.tv_sec) +
                      (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
        double rate = secs > 0.0 ? (double)total_ops / secs : 0.0;
        printf("match %d/%d  ops_per_sec %.0f\n", matched, total, rate);
    }

    globfree(&files);
    free(rom);
    return matched == total ? 0 : 1;
}
