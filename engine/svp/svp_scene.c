/*
 * svp_scene.c - loader for the recorded SVP scene files (see svp_scene.h).
 *
 * Plain C11, no OS calls beyond stdio, no third-party code.
 */
#include "svp_scene.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(svp_arch_t) == SVP_SCENE_ARCH_SIZE,
               "svp_arch_t must be packed as documented");

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int read_exact(FILE *f, void *buf, size_t n)
{
    return n == 0 || fread(buf, 1, n, f) == n;
}

int svp_scene_load(const char *path, svp_scene_t *out)
{
    FILE *f;
    uint8_t hdr[SVP_SCENE_HEADER_SIZE];
    uint32_t end_ops, event_count, write_count, arch_size, dram_words;
    size_t i;

    if (!path || !out)
        return -1;
    memset(out, 0, sizeof(*out));

    f = fopen(path, "rb");
    if (!f)
        return -1;

    if (!read_exact(f, hdr, sizeof(hdr)))
        goto fail;
    if (memcmp(hdr, SVP_SCENE_MAGIC, 4) != 0 || le16(hdr + 4) != SVP_SCENE_VERSION ||
        le16(hdr + 6) != SVP_SCENE_HEADER_SIZE)
        goto fail;
    out->start_frame = le16(hdr + 8);
    end_ops = le32(hdr + 12);
    event_count = le32(hdr + 16);
    write_count = le32(hdr + 20);
    arch_size = le32(hdr + 24);
    dram_words = le32(hdr + 28);
    if (arch_size != SVP_SCENE_ARCH_SIZE || dram_words != SVP_SCENE_DRAM_WORDS)
        goto fail;

    if (!read_exact(f, &out->start, sizeof(out->start)) ||
        !read_exact(f, &out->end, sizeof(out->end)))
        goto fail;

    out->dram = malloc((size_t)SVP_SCENE_DRAM_WORDS * sizeof(uint16_t));
    if (!out->dram)
        goto fail;
    /* The file stores little-endian u16 words; the loader runs on the same
     * little-endian hosts as the engine, so copy them directly. */
    if (!read_exact(f, out->dram, (size_t)SVP_SCENE_DRAM_WORDS * 2))
        goto fail;

    out->event_count = event_count;
    if (event_count) {
        uint8_t rec[11];
        out->events = calloc(event_count, sizeof(*out->events));
        if (!out->events)
            goto fail;
        for (i = 0; i < event_count; i++) {
            if (!read_exact(f, rec, sizeof(rec)))
                goto fail;
            out->events[i].op = le32(rec);
            out->events[i].kind = rec[4];
            out->events[i].addr = le32(rec + 5);
            out->events[i].value = le16(rec + 9);
        }
    }

    out->write_count = write_count;
    if (write_count) {
        uint8_t rec[10];
        out->writes = calloc(write_count, sizeof(*out->writes));
        if (!out->writes)
            goto fail;
        for (i = 0; i < write_count; i++) {
            if (!read_exact(f, rec, sizeof(rec)))
                goto fail;
            out->writes[i].op = le32(rec);
            out->writes[i].word_addr = le32(rec + 4);
            out->writes[i].value = le16(rec + 8);
        }
    }

    out->end_ops = end_ops;
    fclose(f);
    return 0;

fail:
    fclose(f);
    svp_scene_free(out);
    return -1;
}

void svp_scene_free(svp_scene_t *scene)
{
    if (!scene)
        return;
    free(scene->dram);
    free(scene->events);
    free(scene->writes);
    memset(scene, 0, sizeof(*scene));
}
