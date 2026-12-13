/*
 * scenes_format.h - on-disk layout of local/replay/SCENES.BIN.
 *
 * The file is little-endian and has no padding.  It holds the 150 captured
 * race scenes at four polygon-area cutoffs.  The player reads it from the SD
 * card (8.3 name SCENES.BIN) into PSRAM and must not include this data in the
 * .um2 image: it is ROM-derived and lives only on the card.
 *
 * Header (11 bytes):
 *   0..3   magic "VRS1"
 *   4..5   u16 scene count (150)
 *   6      u8 threshold count (4)
 *   7..10  u8 thresholds {0, 4, 16, 64}
 *
 * Offset table (150 * 4 * u32, starting at byte 11):
 *   offset[scene][threshold] is the absolute byte offset of that block.
 *
 * Block:
 *   u16 polyline_count
 *   then polyline_count polylines:
 *     u8 point_count (2..255)
 *     point_count pairs of (u8 x, u8 y)
 *
 * A polyline is a greedy chain of visible pixel segments.  Polygons whose
 * packet signed area is exactly 0 (degenerate) are dropped; every other
 * winding is eligible, since the SVP's geometry overlays have already culled
 * in 3D and flat double-sided parts come out with either winding.  Each clipped
 * edge is cut into the runs of samples that no later used polygon covers, and
 * only those runs are chained, on rounded pixel endpoints.  The chains are
 * ordered by nearest end from (128, 112).  The
 * first point of a polyline is the blanked move; every later point is one
 * stroke, so a polyline with N points draws N-1 strokes.  x is 0..255 and y is
 * 0..223 with y increasing downward.  Chains longer than 255 points are split
 * into overlapping pieces that repeat the split point, so no stroke is lost.
 */
#ifndef VRS_SCENES_FORMAT_H
#define VRS_SCENES_FORMAT_H

#include <stdint.h>

#define VRS_MAGIC_BYTES "VRS1"
#define VRS_MAGIC 0x31535256u /* little-endian u32 of the bytes 56 52 53 31 */

#define VRS_SCENE_COUNT 150u
#define VRS_THRESHOLD_COUNT 4u

#define VRS_THRESHOLD_0 0u
#define VRS_THRESHOLD_4 4u
#define VRS_THRESHOLD_16 16u
#define VRS_THRESHOLD_64 64u

#define VRS_MIN_POINTS 2u
#define VRS_MAX_POINTS 255u
#define VRS_SCREEN_WIDTH 256u
#define VRS_SCREEN_HEIGHT 224u
#define VRS_MAX_X 255u
#define VRS_MAX_Y 223u

/* Header: 4-byte magic + u16 count + u8 count + four u8 thresholds. */
#define VRS_HEADER_BYTES 11u
/* 150 scenes * 4 cutoffs * u32. */
#define VRS_OFFSET_TABLE_BYTES (VRS_SCENE_COUNT * VRS_THRESHOLD_COUNT * 4u)
/* First block starts after the header and the offset table (byte 2411). */
#define VRS_DATA_START (VRS_HEADER_BYTES + VRS_OFFSET_TABLE_BYTES)

typedef struct __attribute__((packed)) {
    uint8_t  magic[4];       /* "VRS1" */
    uint16_t scene_count;    /* 150 */
    uint8_t  threshold_count; /* 4 */
    uint8_t  thresholds[VRS_THRESHOLD_COUNT]; /* 0, 4, 16, 64 */
} vrs_header_t;

/* Every block begins with this u16; the polylines follow immediately. */
typedef struct __attribute__((packed)) {
    uint16_t polyline_count;
} vrs_block_header_t;

/* Every polyline begins with this u8; point_count vrs_point_t follow. */
typedef struct __attribute__((packed)) {
    uint8_t point_count; /* 2..255 */
} vrs_polyline_header_t;

/* One screen pixel.  Points are stored interleaved, x then y. */
typedef struct __attribute__((packed)) {
    uint8_t x; /* 0..255 */
    uint8_t y; /* 0..223, downward */
} vrs_point_t;

/* Little-endian readers; the file is unaligned, so read byte by byte. */
static inline uint16_t vrs_get_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t vrs_get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* True when p points at the four magic bytes. */
static inline int vrs_has_magic(const uint8_t *p)
{
    return p[0] == 'V' && p[1] == 'R' && p[2] == 'S' && p[3] == '1';
}

/* Absolute block offset: file is the start of the header.  scene is 0..149,
 * threshold is 0..3 (not the pixel area itself). */
static inline uint32_t vrs_block_offset(const uint8_t *file, uint16_t scene,
                                        uint8_t threshold)
{
    uint32_t index = (uint32_t)scene * VRS_THRESHOLD_COUNT + threshold;
    return vrs_get_u32(file + VRS_HEADER_BYTES + index * 4u);
}

#endif /* VRS_SCENES_FORMAT_H */
