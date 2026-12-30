/*
 * vec.h - SVP polygon packets to VRS1 vector blocks (v2 rules, in C).
 *
 * Plain C11 with no allocation and no OS calls.  The converter maps packet
 * words to the 256x224 frame with x = 128 + x_word, y = 107 - y_word (the map
 * the replay's SCENES.BIN uses), clips, drops degenerate (zero-area) polygons
 * and small ones, cuts each edge into the runs that the polygons walked so far
 * do not cover,
 * chains the visible pixel segments, orders the chains from (128, 112), and
 * splits long chains at 255 points (127 with the road-edge knob on, so bit 7
 * of the point count can mark a road chain).
 *
 * Visibility uses a 1-bit coverage bitmap at full frame resolution:
 * VEC_SCREEN_HEIGHT x (VEC_SCREEN_WIDTH / 8) = 224 x 32 = 7,168 bytes,
 * one bit per screen pixel.  An edge sample reads its rounded pixel through a
 * 3x3 weighted kernel (centre 3, orthogonal 2, diagonal 1, covered at 10 of
 * 15); a used polygon is filled into the bitmap after its edges are tested.
 * The kernel is the sub-pixel correction for the reference's exact test.
 *
 * The work struct also holds the edge and chain buffers and the converter's
 * per-call state, so a conversion can be done in slices with
 * vec_convert_begin/vec_convert_step/vec_convert_result.  Its capacities are
 * VEC_MAX_EDGES = 896 visible pixel segments, VEC_MAX_CHAINS = 448 chains and
 * VEC_MAX_CHAIN_POINTS = 1,344 chain points; a scene that needs more, or has
 * more than VEC_MAX_POLYS = 1,024 polygons, fails with a 0 return.  With the
 * colour-distance test on it also holds a byte-per-pixel front-most colour
 * buffer and the 1-bit mask of pixels that have a polygon.  The mask is
 * cleared per call; the colour buffer is not, because stale bytes under a
 * clear mask bit are never read.  The chain-building scratch shares the
 * colour buffer's union, so stepping costs only the state fields.  The full
 * struct is 80,376 bytes on the host, and the colour buffers are untouched
 * when dist_min is 0.  One bit per edge and one per chain record whether the
 * edge is a road edge, so a chain only joins edges of one kind.
 */
#ifndef ENGINE_VECTOR_VEC_H
#define ENGINE_VECTOR_VEC_H

#include <stdint.h>

/* Raw packet words, the same layout as the engine's md_poly_t. */
typedef struct {
    uint8_t n;         /* vertex count, 3 or 4 */
    uint8_t colour;    /* SVP fill colour byte, 0xff when unknown */
    int16_t x[4];      /* packet x words */
    int16_t y[4];      /* packet y words */
} vec_poly_t;

#define VEC_SCREEN_WIDTH 256
#define VEC_SCREEN_HEIGHT 224
#define VEC_COV_STRIDE (VEC_SCREEN_WIDTH / 8) /* 32 bytes per row */

#define VEC_MAX_POLYS 1024u
#define VEC_MAX_EDGES 896
#define VEC_MAX_CHAINS 448
#define VEC_MAX_CHAIN_POINTS (VEC_MAX_EDGES + VEC_MAX_CHAINS)

/* Hash capacities.  The shared-edge hash holds one entry per distinct used
 * polygon edge (at most 1024; a scene that needs more fails like an edge
 * overflow).  The add-edge hash holds one entry per visible edge, so it can
 * never fill while edge_count <= VEC_MAX_EDGES.  The endpoint index holds one
 * entry per distinct chain endpoint. */
#define VEC_SHARED_HASH 1024
#define VEC_ADDEDGE_HASH 1024
#define VEC_ENDPOINT_HASH 896

/* One conversion's resumable state.  The phase indices are private to vec.c;
 * the caller only passes the struct back to the three step functions. */
typedef struct vec_conv {
    const vec_poly_t *polys;
    uint8_t *out;
    uint32_t n;
    uint32_t out_max;
    uint32_t result;
    uint32_t setup_i;      /* used pass: next polygon */
    uint32_t shared_q;     /* build_shared: next polygon */
    uint32_t walk_p;       /* walk: polygons left, nearest first */
    uint32_t ep_e;         /* endpoint index: edges left */
    uint32_t bc_start;     /* build_chains: next edge */
    uint32_t chain_count;
    uint32_t point_count;
    uint32_t edge_count;
    uint32_t order_placed;
    uint32_t count_chain;
    uint32_t total;
    uint32_t pieces;
    uint32_t write_chain;
    uint32_t out_off;
    uint16_t order_head;
    uint16_t order_pos;
    uint8_t cutoff_px2;
    uint8_t dist_min;
    uint8_t phase;
    uint8_t done;
    uint8_t used[(VEC_MAX_POLYS + 7u) / 8u];
    uint8_t edge_poly[(VEC_MAX_POLYS + 7u) / 8u];
} vec_conv_t;

typedef struct vec_work {
    union {
        /* 1 bit per pixel: covered[y][x / 8] bit (x % 8). */
        uint8_t cov[VEC_SCREEN_HEIGHT][VEC_COV_STRIDE];
        /* The same bits as 32-bit words: covered_word[y][x / 32] bit (x % 32). */
        uint32_t cov_word[VEC_SCREEN_HEIGHT][VEC_COV_STRIDE / 4];
        /* Endpoint index for build_chains, built after the bitmap is dead. */
        struct {
            uint16_t head[VEC_ENDPOINT_HASH];
            uint16_t key[VEC_ENDPOINT_HASH];
            uint16_t next[2 * VEC_MAX_EDGES];
        } ep;
        /* Remaining-chain list for order_chains, after the endpoint index. */
        struct {
            uint16_t next[VEC_MAX_CHAINS];
            uint16_t prev[VEC_MAX_CHAINS];
        } order;
    };
    /* Visible pixel segments: low 16 bits are (x0, y0), high are (x1, y1). */
    uint32_t edge[VEC_MAX_EDGES];
    uint8_t edge_used[(VEC_MAX_EDGES + 7) / 8];
    uint8_t edge_road[(VEC_MAX_EDGES + 7) / 8];
    union {
        /* A chain is chain_len[i] packed pixels at chain_pt[chain_off[i]]. */
        struct {
            uint16_t chain_off[VEC_MAX_CHAINS];
            uint16_t chain_len[VEC_MAX_CHAINS];
            uint16_t chain_pt[VEC_MAX_CHAIN_POINTS];
        };
        /* Walk scratch, overwritten by build_chains. */
        struct {
            uint16_t shared[VEC_SHARED_HASH];
            uint16_t addedge[VEC_ADDEDGE_HASH];
        } walk;
    };
    uint8_t chain_road[(VEC_MAX_CHAINS + 7) / 8];
    union {
        /* Front-most polygon colour per pixel, and the mask of pixels that
         * have one.  Only used when dist_min is nonzero. */
        struct {
            uint8_t colour[VEC_SCREEN_HEIGHT][VEC_SCREEN_WIDTH];
            uint8_t painted[VEC_SCREEN_HEIGHT][VEC_COV_STRIDE];
        };
        /* Chain-building and output scratch.  The colour buffers are dead
         * once the walk has finished, so the later phases use their bytes
         * instead of growing the struct. */
        struct {
            uint16_t tmp[VEC_MAX_EDGES + 1];
            uint16_t before[VEC_MAX_EDGES + 1];
            uint16_t order[VEC_MAX_CHAINS];
            uint8_t reverse[VEC_MAX_CHAINS];
        } scratch;
    };
    vec_conv_t conv;
} vec_work_t;

/*
 * Convert one scene's polygons to one VRS1 block in out (little-endian u16
 * polyline count, then per polyline u8 point count and (u8 x, u8 y) points).
 * Returns the block's byte length, or 0 when the block would exceed out_max or
 * the fixed edge/chain buffers overflow.  The bitmap and buffers in w are
 * cleared at the start; the caller owns w and out.
 *
 * dist_min is the colour distance (0..255, Euclidean in RGB) a visible edge
 * run needs between its polygon and the front-most colour 1.5 pixels outside
 * the run's midpoint; 0 keeps every covered edge sample, exactly as before
 * the test existed.
 */
uint32_t vec_convert(vec_work_t *w, const vec_poly_t *polys, uint32_t n,
                     uint8_t cutoff_px2, uint8_t dist_min,
                     uint8_t *out, uint32_t out_max);

/*
 * Multiply the area cutoff for scenery polygons by k (clamped to 1..8).
 * A polygon is scenery when both nibbles of its colour byte are in 0xa..0xc
 * (the green palette indices); its area test becomes
 * min(255, cutoff_px2 * k) and every other rule is unchanged.  The default is
 * 1, which is exactly the converter without the separate scenery cut.
 */
void vec_set_scenery_mult(uint8_t k);

/*
 * Draw a thin quad as one centre line instead of its four edges.  A used quad
 * is thin when one pair of opposite edges is at least 4x longer than the
 * other pair and every endpoint of each long edge lies within w_q2 / 4 pixels
 * of the other long edge's line.  The centre line runs between the midpoints
 * of the short edges, uses the ordinary sampling and colour test (reading the
 * outside colour on both sides and keeping a run when either side passes),
 * and the quad's fill is unchanged.  0 (the default) is off; w_q2 is the
 * strip width in quarter pixels.
 */
void vec_set_thin_px(uint8_t w_q2);

/*
 * Mark road edges when on (the default is 0, off).  With a nonzero colour
 * distance, an edge run is a road edge when the canonicalised polygon colour
 * and the outside colour are the road byte 0x77 and the ground byte 0xaa in
 * either order; a thin strip's centre line is never a road edge.  Chains only
 * join edges of one kind.  With the knob on, chains are split at 127 points
 * (so bit 7 is free) and a road chain's point count carries bit 7.  With 0,
 * or with dist_min 0, the output is byte-identical to the converter before
 * this knob.
 */
void vec_set_road_bright(uint8_t on);

/*
 * Leave out the tyre marks on the road when on (the default is 0, off): a
 * polygon of the tyres' colour byte 0x66 that lies on road surface and is
 * not among a car's polygons is painted as road and gets no edges.
 */
void vec_set_no_marks(uint8_t on);

/*
 * Tidy rules that spend fewer strokes on the same picture; a bit each, all
 * off by default (0 is exactly the converter without them).
 *   1  drop a chain whose whole length is under 4 pixels;
 *   2  merge chain points that lie within a pixel of one straight stroke;
 *   4  weld a chain end to another chain end one pixel away, so the two
 *      chains join.
 */
void vec_set_tidy(uint8_t bits);

/*
 * The same conversion in slices.  begin() records the inputs and clears the
 * per-scene buffers; step() does at most units units of work and returns 1
 * when the scene is finished; result() is the value vec_convert() would
 * return (the block length, or 0 on failure).  A unit is one polygon in the
 * used pass, the shared-edge pass and the walk, one edge in the endpoint
 * index, one chain in build_chains, order_chains and the output, and one
 * chain in the block-length count.  All state lives in w.
 */
void vec_convert_begin(vec_work_t *w, const vec_poly_t *polys, uint32_t n,
                       uint8_t cutoff_px2, uint8_t dist_min,
                       uint8_t *out, uint32_t out_max);
int vec_convert_step(vec_work_t *w, uint32_t units);
uint32_t vec_convert_result(const vec_work_t *w);

/*
 * Optional per-phase profiling, compiled in only with -DVEC_PROFILE.  The
 * default build has none of this and stays the same converter.  Times are
 * microseconds from the clock set with vec_profile_set_clock(); a call with
 * no clock set records zero time but the same counts.
 */
#ifdef VEC_PROFILE
typedef struct vec_prof {
    uint64_t setup_us;     /* work-struct clear and used-polygon pass */
    uint64_t edges_us;     /* clipping, sampling and add_edge */
    uint64_t shared_us;    /* shared-edge search and mark_segment_pixels */
    uint64_t fill_us;      /* fill_polygon */
    uint64_t chains_us;    /* build_chains */
    uint64_t order_us;     /* order_chains */
    uint64_t out_us;       /* block count and write */
    uint64_t total_us;     /* whole vec_convert call */
    uint32_t calls;
    uint32_t polys;
    uint32_t used;
    uint32_t samples;          /* edge samples tested with covered_sample */
    uint32_t kernel_reads;     /* bitmap bit reads by covered_sample */
    uint32_t skipped_polys;    /* edge polygons skipped by the covered-box test */
    uint32_t add_edge_compares;
    uint32_t shared_compares;  /* polygon-edge vs earlier-edge tests */
    uint32_t marked_px;        /* cover() calls in mark_segment_pixels */
    uint32_t filled_px;        /* cover() calls in fill_polygon */
    uint32_t chain_scans;      /* edge visits in build_chains */
    uint32_t order_compares;   /* chain candidates in order_chains */
    uint32_t edges;
    uint32_t chains;
    uint32_t out_bytes;
    uint32_t thin_strips;      /* used quads drawn as one centre line */
} vec_prof_t;

void vec_profile_reset(void);
void vec_profile_get(vec_prof_t *out);
void vec_profile_set_clock(uint32_t (*now_us)(void));
#endif /* VEC_PROFILE */

#endif /* ENGINE_VECTOR_VEC_H */
