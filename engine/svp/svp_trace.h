/*
 * svp_trace.h - per-op state records for comparing SVP replays.
 *
 * A trace file is:
 *   0  4  magic "SVPT"
 *   4  4  u32 version = 1
 *   8  4  u32 record size (sizeof(svp_trace_rec_t))
 *  12     records, one per executed op, packed little-endian
 *
 * Each record holds the architectural state AFTER the op, plus CRC-32 hashes
 * of the two internal RAM banks and IRAM so a full-memory difference is still
 * reported as one field.  The record starts with the op count since the
 * scene's start; a trace started at FROM has its first record at FROM + 1.
 *
 * This is our own format; see svp_scene.h for the state fields.
 */
#ifndef SVP_TRACE_H
#define SVP_TRACE_H

#include <stddef.h>
#include <stdint.h>

#include "svp_scene.h"

#define SVP_TRACE_MAGIC "SVPT"
#define SVP_TRACE_VERSION 1u
#define SVP_TRACE_HEADER_SIZE 12u

#if defined(__GNUC__) || defined(__clang__)
#define SVP_TRACE_PACKED __attribute__((packed))
#elif defined(_MSC_VER)
#define SVP_TRACE_PACKED
#pragma pack(push, 1)
#else
#define SVP_TRACE_PACKED
#endif

typedef struct SVP_TRACE_PACKED {
    uint32_t op;            /* ops since scene start, first record = FROM + 1 */
    uint16_t pc;
    uint16_t x;
    uint16_t y;
    uint32_t a;
    uint16_t st;
    uint16_t stack_ptr;
    uint16_t stack[6];
    uint32_t p;
    uint8_t r[8];
    uint32_t pmac_read[5];
    uint32_t pmac_write[5];
    uint16_t pm_raw[5];
    uint32_t pmc;
    uint16_t pmc_phase;
    uint16_t xst;
    uint16_t al;
    uint32_t crc_ram;       /* CRC-32/ISO-HDLC of ram0 then ram1, LE bytes */
    uint32_t crc_iram;      /* CRC-32/ISO-HDLC of iram, LE bytes */
} svp_trace_rec_t;

#if defined(_MSC_VER) && !defined(__GNUC__) && !defined(__clang__)
#pragma pack(pop)
#endif

_Static_assert(sizeof(svp_trace_rec_t) == 110,
               "svp_trace_rec_t must be the packed on-disk record");

/* One reflected CRC-32/ISO-HDLC step (polynomial 0xedb88320). */
static inline uint32_t svp_trace_crc32_byte(uint32_t crc, uint8_t byte)
{
    int i;

    crc ^= byte;
    for (i = 0; i < 8; i++)
        crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    return crc;
}

/* Update a CRC with `count` words fed low byte first (little-endian bytes). */
static inline uint32_t svp_trace_crc32_words(uint32_t crc, const uint16_t *words,
                                             size_t count)
{
    size_t i;

    for (i = 0; i < count; i++) {
        crc = svp_trace_crc32_byte(crc, (uint8_t)(words[i] & 0xffu));
        crc = svp_trace_crc32_byte(crc, (uint8_t)(words[i] >> 8));
    }
    return crc;
}

/* CRC-32/ISO-HDLC of `len` bytes. */
static inline uint32_t svp_trace_crc32(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xffffffffu;
    size_t i;

    for (i = 0; i < len; i++)
        crc = svp_trace_crc32_byte(crc, p[i]);
    return crc ^ 0xffffffffu;
}

/* Fill one record from architectural state. */
static inline void svp_trace_fill(svp_trace_rec_t *r, uint32_t op,
                                  const svp_arch_t *s)
{
    uint32_t crc;
    int i;

    r->op = op;
    r->pc = s->pc;
    r->x = s->x;
    r->y = s->y;
    r->a = s->a;
    r->st = s->st;
    r->stack_ptr = s->stack_ptr;
    for (i = 0; i < 6; i++)
        r->stack[i] = s->stack[i];
    r->p = s->p;
    for (i = 0; i < 8; i++)
        r->r[i] = s->r[i];
    for (i = 0; i < 5; i++) {
        r->pmac_read[i] = s->pmac_read[i];
        r->pmac_write[i] = s->pmac_write[i];
        r->pm_raw[i] = s->pm_raw[i];
    }
    r->pmc = s->pmc;
    r->pmc_phase = s->pmc_phase;
    r->xst = s->xst;
    r->al = s->al;

    crc = svp_trace_crc32_words(0xffffffffu, s->ram0, 256);
    crc = svp_trace_crc32_words(crc, s->ram1, 256);
    r->crc_ram = crc ^ 0xffffffffu;

    crc = svp_trace_crc32_words(0xffffffffu, s->iram, 1024);
    r->crc_iram = crc ^ 0xffffffffu;
}

#endif /* SVP_TRACE_H */
