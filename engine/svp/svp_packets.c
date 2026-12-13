/*
 * svp_packets.c - the geometry overlays' packet collector.
 *
 * See svp_packets.h for the rule.  The collector runs on the RP2350 too, so
 * this file uses only <stdint.h> and <string.h> and never allocates.
 */
#include "svp_packets.h"

#include <string.h>

void svp_packets_reset(svp_packets_t *p)
{
    memset(p, 0, sizeof(*p));
}

void svp_packets_begin(svp_packets_t *p)
{
    /* Alternate buffers so the previous completed scene survives until the
     * next one finishes (md_last_scene reads it meanwhile). */
    if (p->have_last)
        p->active = (uint8_t)(1u - p->last);
    else
        p->active = (uint8_t)(1u - p->active);
    p->count[p->active] = 0;
    p->nwords = 0;
    p->next_pc = 0;
    p->have_header = 0;
    p->colour = 0xffu;
    p->started = 1;
}

/* Task 72: descending slot address, stable for equal slots (emission order).
 * Insertion sort; n is at most the buffer size. */
static void sort_scene(svp_packets_t *p, uint8_t buf, uint32_t n)
{
    uint32_t i;

    if (n > SVP_PACKET_MAX_POLYS)
        n = SVP_PACKET_MAX_POLYS;
    for (i = 1; i < n; i++) {
        md_poly_t q = p->scene[buf][i];
        uint16_t s = p->slot[buf][i];
        uint32_t j = i;

        while (j > 0 && p->slot[buf][j - 1u] < s) {
            p->scene[buf][j] = p->scene[buf][j - 1u];
            p->slot[buf][j] = p->slot[buf][j - 1u];
            j--;
        }
        p->scene[buf][j] = q;
        p->slot[buf][j] = s;
    }
}

void svp_packets_end(svp_packets_t *p)
{
    if (!p->started)
        return;
    p->last = p->active;
    sort_scene(p, p->last, p->count[p->last]);
    p->have_last = 1;
    p->started = 0;
    p->nwords = 0;
    p->next_pc = 0;
    p->have_header = 0;
    p->colour = 0xffu;
}

static void store_polygon(svp_packets_t *p, uint8_t n)
{
    uint32_t idx = p->count[p->active];
    md_poly_t *q;
    unsigned i;

    p->count[p->active] = idx + 1u;
    if (idx >= SVP_PACKET_MAX_POLYS)
        return; /* count keeps going; the buffer is full */
    q = &p->scene[p->active][idx];
    q->n = n;
    q->colour = p->colour;
    p->slot[p->active][idx] = p->packet_slot;
    for (i = 0; i < n; i++) {
        q->x[i] = (int16_t)p->words[2u * i];
        q->y[i] = (int16_t)p->words[2u * i + 1u];
    }
}

void svp_packets_write(svp_packets_t *p, uint16_t pc, uint16_t overlay,
                       uint32_t word_addr, uint16_t value)
{
    /* Packets only come from the geometry image; any other image's write
     * interrupts a run that is still pending. */
    if (overlay != SVP_PACKET_GEOMETRY_OVERLAY) {
        p->nwords = 0;
        p->next_pc = 0;
        p->have_header = 0;
        return;
    }

    /* Task 72: the packet's depth-table slot address is stored at PC 0x118
     * (quads) or 0x153 (triangles), just before its header. */
    if (pc == 0x118u || pc == 0x153u)
        p->packet_slot = (uint16_t)word_addr;

    /* The header word H goes to record slot R at PC 0x11c (quads) or 0x157
     * (triangles); the packet's first store to R+1 follows immediately.  Its
     * high byte is the fill colour the rasterizer uses. */
    if (pc == 0x11cu || pc == 0x157u) {
        p->header_addr = word_addr;
        p->header_value = value;
        p->have_header = 1;
    }

    if (p->nwords == 0) {
        if (pc == 0x11eu) {
            p->colour = p->have_header &&
                                p->header_addr + 1u == word_addr
                            ? (uint8_t)(p->header_value >> 8)
                            : 0xffu;
            p->words[0] = value;
            p->nwords = 1;
            p->next_pc = 0x11fu;
        } else if (pc == 0x159u) {
            p->colour = p->have_header &&
                                p->header_addr + 1u == word_addr
                            ? (uint8_t)(p->header_value >> 8)
                            : 0xffu;
            p->words[0] = value;
            p->nwords = 1;
            p->next_pc = 0x15au;
        }
        return;
    }

    if (pc != p->next_pc) {
        p->nwords = 0;
        p->next_pc = 0;
        return;
    }

    p->words[p->nwords++] = value;
    p->next_pc++;
    if (p->next_pc == 0x126u) {
        store_polygon(p, 4);
        p->nwords = 0;
        p->next_pc = 0;
    } else if (p->next_pc == 0x15fu) {
        store_polygon(p, 3);
        p->nwords = 0;
        p->next_pc = 0;
    }
}

uint32_t svp_packets_last_count(const svp_packets_t *p)
{
    return p->have_last ? p->count[p->last] : 0u;
}

uint32_t svp_packets_last(const svp_packets_t *p, md_poly_t *out, uint32_t max)
{
    uint32_t n, i;

    if (!p->have_last)
        return 0;
    n = p->count[p->last];
    if (!out)
        return n;
    if (n > max)
        n = max;
    for (i = 0; i < n; i++)
        out[i] = p->scene[p->last][i];
    return p->count[p->last];
}
