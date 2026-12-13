/*
 * svp_packets.h - collect the geometry overlays' polygon packets.
 *
 * The SVP's geometry overlays write each screen-space polygon as a run of
 * packet words: eight words (four x/y pairs) at program-memory word PCs
 * 0x11e-0x125, or six words (three pairs) at 0x159-0x15e.  This module
 * watches the SVP's DRAM writes, keeps those runs exactly as render_packets.py
 * defines them (the complete PC sequence, with no other DRAM write in
 * between, while header 0x19b5 is the loaded image), and stores finished
 * polygons in a fixed buffer.
 *
 * Two scene buffers are kept: the active scene being written and the most
 * recently completed scene.  Nothing is allocated and there are no OS calls,
 * so the type can live in the MD/SVP state on the RP2350.
 *
 * A packet is only started at 0x11e or 0x159 and every following word must be
 * the next word of that same sequence.  A DRAM write at any other PC clears
 * the pending run, matching the "consecutive log records" rule in
 * tools/svp/render_packets.py.
 *
 * Task 72: before each packet the geometry overlay files it in a depth table.
 * PC 0x118 (quads) or 0x153 (triangles) stores the record address at the
 * packet's slot address; that DRAM word is recorded per polygon and a
 * completed scene is handed out in descending slot order (ties stay in
 * emission order), which is the rasterizer's painting order.
 */
#ifndef SVP_PACKETS_H
#define SVP_PACKETS_H

#include <stddef.h>
#include <stdint.h>

/* Task 51 measured a 357-polygon peak in the race; 512 did not fit beside
 * more translated code (task 57), so the buffer is 384 (2 x 384 x 18 B
 * instead of 2 x 512 x 18 B) with room above the measured peak. */
#define SVP_PACKET_MAX_POLYS 384
#define SVP_PACKET_GEOMETRY_OVERLAY 0x19b5u

typedef struct {
    uint8_t n;       /* vertices: 3 or 4 */
    uint8_t colour;  /* fill colour byte, 0xff when unknown */
    int16_t x[4];
    int16_t y[4];
} md_poly_t;

typedef struct {
    md_poly_t scene[2][SVP_PACKET_MAX_POLYS]; /* active and completed scenes */
    /* Task 72: the DRAM word of each polygon's PC 0x118/0x153 store, outside
     * md_poly_t so a polygon record stays 18 bytes. */
    uint16_t slot[2][SVP_PACKET_MAX_POLYS];
    uint32_t count[2];  /* polygons collected (may exceed the buffer) */
    uint8_t active;     /* buffer being filled: 0 or 1 */
    uint8_t last;       /* buffer holding the most recently completed scene */
    uint8_t have_last;  /* a scene has completed */
    uint8_t started;    /* an active scene has begun */
    uint16_t words[8];  /* packet words collected so far */
    uint16_t next_pc;   /* expected next store PC, 0 when idle */
    uint8_t nwords;     /* words collected so far */
    uint32_t header_addr;  /* DRAM word of the last 0x11c/0x157 header store */
    uint16_t header_value; /* H of that store */
    uint8_t have_header;   /* header_addr/header_value are valid */
    uint8_t colour;        /* colour byte of the packet being collected */
    uint16_t packet_slot;  /* last 0x118/0x153 slot address (task 72) */
} svp_packets_t;

/* Zero the collector (no scene active). */
void svp_packets_reset(svp_packets_t *p);

/* Start a new active scene, discarding any unfinished one. */
void svp_packets_begin(svp_packets_t *p);

/* Complete the active scene and make it the last scene. */
void svp_packets_end(svp_packets_t *p);

/* Feed one SVP DRAM write.  pc is the writing instruction's program word PC,
 * overlay the header of the most recently loaded image. */
void svp_packets_write(svp_packets_t *p, uint16_t pc, uint16_t overlay,
                       uint32_t word_addr, uint16_t value);

/* Copy the most recently completed scene into out (at most max polygons).
 * Returns that scene's polygon count, or 0 if no scene has completed. */
uint32_t svp_packets_last(const svp_packets_t *p, md_poly_t *out,
                          uint32_t max);

/* The most recently completed scene's polygon count, or 0. */
uint32_t svp_packets_last_count(const svp_packets_t *p);

#endif
