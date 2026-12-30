/*
 * vec.c - the replay converter's v2 rules in plain C11.
 *
 * This is our own implementation of the rules in tools/replay/build_scenes.py
 * (task 25), with the visibility test changed on purpose: instead of testing
 * an edge sample against every later polygon, the converter keeps a 1-bit
 * coverage bitmap at full 256x224 resolution and tests the sample's pixel
 * through a small weighted coverage kernel.  A polygon is filled into the
 * bitmap after its edges have been tested.
 *
 * The map, clipping, sampling, area, chaining and ordering are the Python
 * rules; only the coverage test is quantized.  There is no allocation, no
 * heap use and no OS call.
 *
 * With dist_min nonzero a first pass also paints each non-degenerate clipped
 * polygon's colour byte into a byte-per-pixel buffer in packet order (a later,
 * nearer polygon overwrites an earlier one), and a visible run of edge samples
 * is kept only when the colour 1.5 pixels outside the run's midpoint is at
 * least dist_min away from the polygon's in RGB.  Both bytes are first
 * canonicalised through
 * vec_colour_canon[], so nearby bytes of one class (ground, road) do not draw
 * the stripe between them.  Outside the screen, or a pixel with no polygon, is
 * index 0's colour.  With the road-edge knob on, a kept run between the
 * canonical road byte 0x77 and ground byte 0xaa is marked as a road edge;
 * chains are then split at 127 points instead of 255, so bit 7 of a point
 * count can mark a road chain.
 *
 * All arithmetic is single precision float (hardware on the RP2350's
 * Cortex-M33); the unclipped packet area stays exact in int64_t.
 */
#include "vec.h"
#ifdef VEC_MARKS_DEBUG
#include <stdio.h>
#endif
#include "vec_rgb.h"

#include <math.h>
#include <string.h>

/* The area cutoff for green scenery polygons is multiplied by this.  It is a
 * file-static setting so a conversion stays a pure function of its arguments
 * plus this one knob; 1 is the converter without a separate scenery cut. */
static uint8_t s_scenery_mult = 1;

void vec_set_scenery_mult(uint8_t k)
{
    if (k < 1)
        k = 1;
    if (k > 8)
        k = 8;
    s_scenery_mult = k;
}

/* Draw a thin quad as one centre line instead of its four edges.  Off (0) by
 * default; the width is in quarter pixels. */
static uint8_t s_thin_q2 = 0;

void vec_set_thin_px(uint8_t w_q2)
{
    s_thin_q2 = w_q2;
}

/* Mark the runs between the road and the ground.  Off (0) by default, which
 * keeps the output byte-identical to the converter before this knob. */
static uint8_t s_road_bright = 0;

#ifndef VEC_ROAD_GROUND_MIN
#define VEC_ROAD_GROUND_MIN 256.0f
#endif
#ifndef VEC_ROAD_MIN_PX
#define VEC_ROAD_MIN_PX 8u
#endif

void vec_set_road_bright(uint8_t on)
{
    s_road_bright = on ? 1u : 0u;
}

/* Both nibbles are green palette indices 0xa..0xc. */
/* Tyre marks on the road (vec_set_no_marks): the game lays dark polygons of
 * the tyres' own colour byte, 0x66, on the road's surface.  In the game's
 * picture they read as marks on the asphalt; as outlines they are stray
 * lines across the road.  With the knob on such a polygon is painted as
 * road and gets no edges.  It is one when what it is painted over is road
 * wherever something is painted under it and it is no part of a car
 * (road_mark). */
static uint8_t s_no_marks = 0;

void vec_set_no_marks(uint8_t on)
{
    s_no_marks = on ? 1u : 0u;
}

#define MARK_BYTE 0x66u
#define MARK_AS   0x76u   /* a road byte no polygon of the game uses */
#define MARK_LOW_Y 140.0f /* of 224: the lower part of the screen */
#define MARK_NEAR  16u     /* how far in the packet a car's polygons are looked for */
#define MARK_FAR   64u     /* the same for a shared corner */
#define MARK_SMALL 150.0f  /* px^2: under this a polygon can be a car's small part */
#define MARK_SHORT2 576.0f /* and with no edge of 24 pixels or more */
#define MARK_CORNER_X 2     /* a shared corner counts up to this many times */
#define MARK_CORNER_SLACK 1 /* the other polygon's size, plus this (packet units) */

/* The colours a tyre's other faces have.  (The cars' other colours are the
 * track's too, and a mark shares corners with the road's own polygons.) */
static int car_colour(uint8_t c)
{
    return c == 0x11u || c == 0x16u;
}

/* The tidy rules (vec_set_tidy): bit 0 drops a chain shorter than
 * VEC_TIDY_MIN_PX in all, bit 1 merges runs of chain points that lie within a
 * pixel of one straight stroke, bit 2 welds a chain end to another chain end
 * one pixel away. */
#define VEC_TIDY_DROP 1u
#define VEC_TIDY_MERGE 2u
#define VEC_TIDY_WELD 4u
#define VEC_TIDY_MIN_PX 4.0f
static uint8_t s_tidy = 0;

void vec_set_tidy(uint8_t bits)
{
    s_tidy = (uint8_t)(bits & 7u);
}

static int scenery_colour(uint8_t colour)
{
    uint8_t hi = (uint8_t)(colour >> 4);
    uint8_t lo = (uint8_t)(colour & 0x0fu);

    return hi >= 0x0au && hi <= 0x0cu && lo >= 0x0au && lo <= 0x0cu;
}

#ifdef VEC_PROFILE
static vec_prof_t s_prof;
static uint32_t (*s_prof_clock)(void);

/* Out of line: inlining these at every phase boundary costs more SRAM than
 * the call overhead, and the conversion is measured in milliseconds. */
static __attribute__((noinline)) uint32_t prof_now(void)
{
    return s_prof_clock ? s_prof_clock() : 0u;
}

static __attribute__((noinline)) void prof_add(uint64_t *slot, uint32_t start)
{
    *slot += (uint64_t)(uint32_t)(prof_now() - start);
}

void vec_profile_reset(void)
{
    memset(&s_prof, 0, sizeof(s_prof));
}

void vec_profile_get(vec_prof_t *out)
{
    *out = s_prof;
}

void vec_profile_set_clock(uint32_t (*now_us)(void))
{
    s_prof_clock = now_us;
}
#endif /* VEC_PROFILE */

#define MAP_CX 128.0f
#define MAP_CY 107.0f
#define MAP_S 1.0f

#define FRAME_W 256.0f
#define FRAME_H 224.0f

/* Sutherland-Hodgman input: the packets are triangles or quads, and four
 * half-plane clips can add at most one vertex each. */
#define MAX_CLIPPED 16

/* The stepped conversion's phases, in the order vec_convert_step runs them. */
enum {
    VEC_PHASE_SETUP = 0,  /* used pass: one polygon per unit */
    VEC_PHASE_SHARED,     /* shared-edge table: one polygon per unit */
    VEC_PHASE_WALK,       /* edges and fill: one polygon per unit */
    VEC_PHASE_EP,         /* endpoint index: one edge per unit */
    VEC_PHASE_CHAINS,     /* build_chains: one chain per unit */
    VEC_PHASE_ORDER,      /* order_chains: one chain per unit */
    VEC_PHASE_COUNT,      /* block length: one chain per unit */
    VEC_PHASE_WRITE,      /* block write: one chain per unit */
    VEC_PHASE_DONE
};

/*
 * The bitmap is read through a 3x3 kernel: centre weight 3, orthogonal
 * neighbours 2, diagonals 1 (15 in all), and a sample counts as covered at 10.
 * The kernel is a sub-pixel correction for the reference's exact point-in-
 * polygon test at 4 samples per pixel; a plain single-pixel lookup leaves
 * shared mesh edges visible and fragments the runs.
 */
#define COV_THRESHOLD 10

/* Row contribution indexed by the three bits x-1, x, x+1. */
static const uint8_t cov_orth_w[8] = {0, 1, 2, 3, 1, 2, 3, 4};
static const uint8_t cov_centre_w[8] = {0, 2, 3, 5, 2, 4, 5, 7};

static uint16_t pack_pixel(int x, int y)
{
    return (uint16_t)((uint8_t)x | ((uint16_t)(uint8_t)y << 8));
}

static int pixel_x(uint16_t p) { return (int)(p & 0xffu); }
static int pixel_y(uint16_t p) { return (int)((p >> 8) & 0xffu); }

/* floor()/ceil() without a libm call; the arguments stay inside int range. */
static int ffloor(float v)
{
    int r = (int)v;

    return ((float)r > v) ? r - 1 : r;
}

static int fceil(float v)
{
    int r = (int)v;

    return ((float)r < v) ? r + 1 : r;
}

/* Clipped coordinates are never negative, so the lower clamp is dead and
 * the cast can replace ffloor(); only the upper edge (256/224) needs it. */
static int round_pixel(float v, int max_value)
{
    int r = (int)(v + 0.5f);

    if (r > max_value)
        r = max_value;
    return r;
}

/* Bits x-1, x, x+1 of one coverage row, packed as bit 0 = x-1, bit 1 = x,
 * bit 2 = x+1; out-of-screen bits are zero.  A row is eight 32-bit words, so
 * one word load usually holds all three bits; only the two word boundaries
 * need the neighbouring word. */
static __attribute__((always_inline)) inline uint32_t cov_bits3(const uint32_t *row, int x)
{
    uint32_t w0 = row[x >> 5];
    int o = x & 31;

    if (o == 0) {
        if ((x >> 5) == 0)
            return (w0 & 3u) << 1;
        return ((w0 & 3u) << 1) | (row[(x >> 5) - 1] >> 31);
    }
    if (o == 31) {
        if ((x >> 5) == 7)
            return (w0 >> 30) & 7u;
        return ((w0 >> 30) & 3u) | ((row[(x >> 5) + 1] & 1u) << 2);
    }
    return (w0 >> (o - 1)) & 7u;
}

/* Weighted 3x3 coverage; out-of-screen neighbours are simply absent.  The
 * three row reads use the same centre 3 / orthogonal 2 / diagonal 1 weights
 * and the same threshold as the per-pixel version. */
static int covered_sample(const vec_work_t *w, int x, int y)
{
    int sum;

    if (y > 0)
        sum = cov_orth_w[cov_bits3(w->cov_word[y - 1], x)];
    else
        sum = 0;
    sum += cov_centre_w[cov_bits3(w->cov_word[y], x)];
    if (y < VEC_SCREEN_HEIGHT - 1)
        sum += cov_orth_w[cov_bits3(w->cov_word[y + 1], x)];
    return sum >= COV_THRESHOLD;
}

/* Set every bit of a span, one byte (or a run of bytes) at a time. */
static __attribute__((always_inline)) inline void fill_span(uint8_t *row, int x_first, int x_last)
{
    int b0 = x_first >> 3;
    int b1 = x_last >> 3;

    if (b0 == b1) {
        unsigned lo = (unsigned)(x_first & 7);
        unsigned hi = (unsigned)(x_last & 7);

        row[b0] |= (uint8_t)((0xFFu << lo) & (0xFFu >> (7u - hi)));
    } else {
        row[b0] |= (uint8_t)(0xFFu << (x_first & 7));
        if (b1 > b0 + 1)
            memset(row + b0 + 1, 0xFF, (size_t)(b1 - b0 - 1));
        row[b1] |= (uint8_t)(0xFFu >> (7 - (x_last & 7)));
    }
}

static void cover(vec_work_t *w, int x, int y)
{
    w->cov[y][x >> 3] =
        (uint8_t)(w->cov[y][x >> 3] | (uint8_t)(1u << (x & 7)));
}

/* True when every bitmap pixel in [x0, x1] x [y0, y1] is already covered.
 * A coverage row is eight 32-bit words, so the scan reads one word at a time
 * and masks the partial words at the two ends.  Out-of-screen pixels are
 * absent, so the rectangle is clamped first. */
static int box_covered(const vec_work_t *w, int x0, int x1, int y0, int y1)
{
    int y;

    if (x0 < 0)
        x0 = 0;
    if (y0 < 0)
        y0 = 0;
    if (x1 > VEC_SCREEN_WIDTH - 1)
        x1 = VEC_SCREEN_WIDTH - 1;
    if (y1 > VEC_SCREEN_HEIGHT - 1)
        y1 = VEC_SCREEN_HEIGHT - 1;
    if (x0 > x1 || y0 > y1)
        return 1;
    for (y = y0; y <= y1; y++) {
        const uint32_t *row = w->cov_word[y];
        int word_first = x0 >> 5;
        int word_last = x1 >> 5;
        int word;

        for (word = word_first; word <= word_last; word++) {
            uint32_t v = row[word];
            uint32_t mask = 0xffffffffu;

            if (word == word_first)
                mask &= 0xffffffffu << (unsigned)(x0 & 31);
            if (word == word_last)
                mask &= 0xffffffffu >> (unsigned)(31 - (x1 & 31));
            if ((v & mask) != mask)
                return 0;
        }
    }
    return 1;
}

/* True when all in-screen pixels of the 3x3 block around (x, y) are set. */
static __attribute__((always_inline)) inline int kernel_covered(const vec_work_t *w, int x, int y)
{
    uint32_t need = 7u;
    uint32_t bits;

    if (x == 0)
        need &= ~1u;
    if (x == VEC_SCREEN_WIDTH - 1)
        need &= ~4u;
    if (y > 0) {
        bits = cov_bits3(w->cov_word[y - 1], x);
        if ((bits & need) != need)
            return 0;
    }
    bits = cov_bits3(w->cov_word[y], x);
    if ((bits & need) != need)
        return 0;
    if (y < VEC_SCREEN_HEIGHT - 1) {
        bits = cov_bits3(w->cov_word[y + 1], x);
        if ((bits & need) != need)
            return 0;
    }
    return 1;
}

/* True when every pixel within one pixel of a clipped segment is already
 * covered.  The segment is walked with Bresenham and the 3x3 block around
 * each walked pixel is checked; a sample's rounded pixel is on or next to
 * that walk, so its kernel is covered too. */
static int edge_covered(const vec_work_t *w, float ax, float ay,
                        float bx, float by)
{
    int x0 = round_pixel(ax, VEC_SCREEN_WIDTH - 1);
    int y0 = round_pixel(ay, VEC_SCREEN_HEIGHT - 1);
    int x1 = round_pixel(bx, VEC_SCREEN_WIDTH - 1);
    int y1 = round_pixel(by, VEC_SCREEN_HEIGHT - 1);
    int dx = (x1 > x0) ? x1 - x0 : x0 - x1;
    int dy = (y1 > y0) ? y1 - y0 : y0 - y1;
    int sx = (x0 < x1) ? 1 : -1;
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx - dy;

    for (;;) {
        if (!kernel_covered(w, x0, y0))
            return 0;
        if (x0 == x1 && y0 == y1)
            break;
        {
            int e2 = 2 * err;

            if (e2 > -dy) {
                err -= dy;
                x0 += sx;
            }
            if (e2 < dx) {
                err += dx;
                y0 += sy;
            }
        }
    }
    return 1;
}

/* Shoelace area * 2 of a clipped polygon, no absolute value. */
static float area2(const float *x, const float *y, int n)
{
    float acc = 0.0f;
    int i;

    for (i = 0; i < n; i++) {
        int j = (i + 1 == n) ? 0 : i + 1;

        acc += x[i] * y[j] - x[j] * y[i];
    }
    return acc;
}

/* Shoelace area * 2 of the mapped (unclipped) packet, exactly: the map is
 * x = 128 + x_word, y = 107 - y_word, and both terms fit in int64_t. */
static int64_t area2_packet(const int16_t *px, const int16_t *py, int n)
{
    int64_t acc = 0;
    int i;

    for (i = 0; i < n; i++) {
        int j = (i + 1 == n) ? 0 : i + 1;
        int64_t xi = 128 + (int64_t)px[i];
        int64_t yi = 107 - (int64_t)py[i];
        int64_t xj = 128 + (int64_t)px[j];
        int64_t yj = 107 - (int64_t)py[j];

        acc += xi * yj - xj * yi;
    }
    return acc;
}

/* Reference _intersect_axis: the crossing of a-b with axis=bound. */
static void intersect_axis(float ax, float ay, float bx, float by,
                           int axis, float bound, float *ox, float *oy)
{
    if (axis == 0) {
        float denom = bx - ax;

        if (denom == 0.0f) {
            *ox = bound;
            *oy = ay;
        } else {
            float t = (bound - ax) / denom;

            *ox = bound;
            *oy = ay + t * (by - ay);
        }
    } else {
        float denom = by - ay;

        if (denom == 0.0f) {
            *ox = ax;
            *oy = bound;
        } else {
            float t = (bound - ay) / denom;

            *ox = ax + t * (bx - ax);
            *oy = bound;
        }
    }
}

/* Sutherland-Hodgman clip to the screen rectangle.  Returns the vertex count. */
static int clip_polygon(const float *in_x, const float *in_y, int n,
                        float *out_x, float *out_y)
{
    float ax[MAX_CLIPPED], ay[MAX_CLIPPED];
    float bx[MAX_CLIPPED], by[MAX_CLIPPED];
    static const int axis_of[4] = {0, 0, 1, 1};
    static const float bound_of[4] = {0.0f, FRAME_W, 0.0f, FRAME_H};
    static const int keep_ge[4] = {1, 0, 1, 0};
    int m = n;
    int c;
    int i;

    if (n > MAX_CLIPPED)
        return 0;
    for (i = 0; i < n; i++) {
        ax[i] = in_x[i];
        ay[i] = in_y[i];
    }
    for (c = 0; c < 4 && m > 0; c++) {
        int axis = axis_of[c];
        float bound = bound_of[c];
        int k = 0;
        int prev_in;
        float prevx = ax[m - 1];
        float prevy = ay[m - 1];
        float prev_v = (axis == 0) ? prevx : prevy;

        prev_in = keep_ge[c] ? (prev_v >= bound) : (prev_v <= bound);
        for (i = 0; i < m; i++) {
            float curx = ax[i];
            float cury = ay[i];
            float cur_v = (axis == 0) ? curx : cury;
            int cur_in = keep_ge[c] ? (cur_v >= bound) : (cur_v <= bound);

            if (cur_in) {
                if (!prev_in) {
                    float ix, iy;

                    intersect_axis(prevx, prevy, curx, cury, axis, bound,
                                   &ix, &iy);
                    if (k < MAX_CLIPPED) {
                        bx[k] = ix;
                        by[k] = iy;
                        k++;
                    }
                }
                if (k < MAX_CLIPPED) {
                    bx[k] = curx;
                    by[k] = cury;
                    k++;
                }
            } else if (prev_in) {
                float ix, iy;

                intersect_axis(prevx, prevy, curx, cury, axis, bound,
                               &ix, &iy);
                if (k < MAX_CLIPPED) {
                    bx[k] = ix;
                    by[k] = iy;
                    k++;
                }
            }
            prevx = curx;
            prevy = cury;
            prev_in = cur_in;
        }
        m = k;
        for (i = 0; i < m; i++) {
            ax[i] = bx[i];
            ay[i] = by[i];
        }
    }
    for (i = 0; i < m; i++) {
        out_x[i] = ax[i];
        out_y[i] = ay[i];
    }
    return m;
}

/* Liang-Barsky clip of a segment; returns 0 when it is fully outside. */
static int clip_segment(float ax, float ay, float bx, float by,
                        float *x0, float *y0, float *x1, float *y1)
{
    float dx = bx - ax;
    float dy = by - ay;
    float t0 = 0.0f, t1 = 1.0f;
    int i;

    for (i = 0; i < 4; i++) {
        float p, q, r;

        if (i == 0) {
            p = -dx;
            q = ax;
        } else if (i == 1) {
            p = dx;
            q = FRAME_W - ax;
        } else if (i == 2) {
            p = -dy;
            q = ay;
        } else {
            p = dy;
            q = FRAME_H - ay;
        }
        if (p == 0.0f) {
            if (q < 0.0f)
                return 0;
            continue;
        }
        r = q / p;
        if (p < 0.0f) {
            if (r > t1)
                return 0;
            if (r > t0)
                t0 = r;
        } else {
            if (r < t0)
                return 0;
            if (r < t1)
                t1 = r;
        }
    }
    if (t1 - t0 <= 1e-9f)
        return 0;
    *x0 = ax + t0 * dx;
    *y0 = ay + t0 * dy;
    *x1 = ax + t1 * dx;
    *y1 = ay + t1 * dy;
    return 1;
}

#define FILL_EDGE(idx, jdx) do { \
    float ay_ = vy[(idx)]; \
    float by_ = vy[(jdx)]; \
    if ((ay_ <= cy && by_ > cy) || (by_ <= cy && ay_ > cy)) { \
        float t_ = (cy - ay_) / (by_ - ay_); \
        xs[m] = vx[(idx)] + t_ * (vx[(jdx)] - vx[(idx)]); \
        m++; \
    } \
} while (0)

/* Fill the clipped polygon into the bitmap at pixel centres (scanline). */
static void fill_polygon(vec_work_t *w, const float *vx, const float *vy,
                         int n)
{
    float miny = vy[0], maxy = vy[0];
    float xs[MAX_CLIPPED];
    int y_first, y_last;
    int i, y;

    if (n < 3)
        return;
    for (i = 1; i < n; i++) {
        if (vy[i] < miny)
            miny = vy[i];
        if (vy[i] > maxy)
            maxy = vy[i];
    }
    y_first = fceil(miny - 0.5f);
    y_last = ffloor(maxy - 0.5f);
    if (y_first < 0)
        y_first = 0;
    if (y_last > VEC_SCREEN_HEIGHT - 1)
        y_last = VEC_SCREEN_HEIGHT - 1;
    for (y = y_first; y <= y_last; y++) {
        float cy = (float)y + 0.5f;
        int m = 0;

        if (n == 3) {
            FILL_EDGE(0, 1);
            FILL_EDGE(1, 2);
            FILL_EDGE(2, 0);
        } else if (n == 4) {
            FILL_EDGE(0, 1);
            FILL_EDGE(1, 2);
            FILL_EDGE(2, 3);
            FILL_EDGE(3, 0);
        } else {
            for (i = 0; i < n; i++) {
                int j = (i + 1 == n) ? 0 : i + 1;
                float ay = vy[i];
                float by = vy[j];

                if ((ay <= cy && by > cy) || (by <= cy && ay > cy)) {
                    float t = (cy - ay) / (by - ay);

                    xs[m] = vx[i] + t * (vx[j] - vx[i]);
                    m++;
                }
            }
        }
        /* Insertion sort: m is at most MAX_CLIPPED. */
        for (i = 1; i < m; i++) {
            float key = xs[i];
            int k = i - 1;

            while (k >= 0 && xs[k] > key) {
                xs[k + 1] = xs[k];
                k--;
            }
            xs[k + 1] = key;
        }
        for (i = 0; i + 1 < m; i += 2) {
            int x_first = fceil(xs[i] - 0.5f);
            int x_last = ffloor(xs[i + 1] - 0.5f);

            if (x_first < 0)
                x_first = 0;
            if (x_last > VEC_SCREEN_WIDTH - 1)
                x_last = VEC_SCREEN_WIDTH - 1;
            if (x_first <= x_last)
                fill_span(w->cov[y], x_first, x_last);
        }
    }
}

#undef FILL_EDGE

/* Paint the clipped polygon's colour byte into the colour buffer at pixel
 * centres (scanline), the same spans fill_polygon covers.  The caller paints
 * in packet order, so a later (nearer) polygon overwrites an earlier one. */
#define PAINT_EDGE(idx, jdx) do { \
    float ay_ = vy[(idx)]; \
    float by_ = vy[(jdx)]; \
    if ((ay_ <= cy && by_ > cy) || (by_ <= cy && ay_ > cy)) { \
        xs[m] = vx[(idx)] + (cy - ay_) * invdy[(idx)] * edx[(idx)]; \
        m++; \
    } \
} while (0)

static void paint_polygon(vec_work_t *w, const float *vx, const float *vy,
                          int n, uint8_t colour)
{
    float miny = vy[0], maxy = vy[0];
    float xs[MAX_CLIPPED];
    float invdy[MAX_CLIPPED], edx[MAX_CLIPPED];
    int y_first, y_last;
    int i, y;

    if (n < 3)
        return;
    for (i = 1; i < n; i++) {
        if (vy[i] < miny)
            miny = vy[i];
        if (vy[i] > maxy)
            maxy = vy[i];
    }
    /* The edge slopes do not depend on the row: divide once per edge, not
     * once per edge per row. */
    for (i = 0; i < n; i++) {
        int j = (i + 1 == n) ? 0 : i + 1;
        float dy = vy[j] - vy[i];

        invdy[i] = (dy != 0.0f) ? 1.0f / dy : 0.0f;
        edx[i] = vx[j] - vx[i];
    }
    y_first = fceil(miny - 0.5f);
    y_last = ffloor(maxy - 0.5f);
    if (y_first < 0)
        y_first = 0;
    if (y_last > VEC_SCREEN_HEIGHT - 1)
        y_last = VEC_SCREEN_HEIGHT - 1;
    for (y = y_first; y <= y_last; y++) {
        float cy = (float)y + 0.5f;
        int m = 0;

        if (n == 3) {
            PAINT_EDGE(0, 1);
            PAINT_EDGE(1, 2);
            PAINT_EDGE(2, 0);
        } else if (n == 4) {
            PAINT_EDGE(0, 1);
            PAINT_EDGE(1, 2);
            PAINT_EDGE(2, 3);
            PAINT_EDGE(3, 0);
        } else {
            for (i = 0; i < n; i++) {
                int j = (i + 1 == n) ? 0 : i + 1;
                float ay = vy[i];
                float by = vy[j];

                if ((ay <= cy && by > cy) || (by <= cy && ay > cy)) {
                    xs[m] = vx[i] + (cy - ay) * invdy[i] * edx[i];
                    m++;
                }
            }
        }
        /* A convex clipped polygon has at most two crossings per row; keep
         * the insertion sort as the general fallback. */
        if (m == 2) {
            if (xs[0] > xs[1]) {
                float t = xs[0];

                xs[0] = xs[1];
                xs[1] = t;
            }
        } else {
            for (i = 1; i < m; i++) {
                float key = xs[i];
                int k = i - 1;

                while (k >= 0 && xs[k] > key) {
                    xs[k + 1] = xs[k];
                    k--;
                }
                xs[k + 1] = key;
            }
        }
        for (i = 0; i + 1 < m; i += 2) {
            int x_first = fceil(xs[i] - 0.5f);
            int x_last = ffloor(xs[i + 1] - 0.5f);

            if (x_first < 0)
                x_first = 0;
            if (x_last > VEC_SCREEN_WIDTH - 1)
                x_last = VEC_SCREEN_WIDTH - 1;
            if (x_first <= x_last) {
                int width = x_last - x_first + 1;

                if (width < 12) {
                    int x;

                    for (x = x_first; x <= x_last; x++) {
                        w->colour[y][x] = colour;
                        w->painted[y][x >> 3] =
                            (uint8_t)(w->painted[y][x >> 3] |
                                      (uint8_t)(1u << (x & 7)));
                    }
                } else {
                    memset(&w->colour[y][x_first], colour, (size_t)width);
                    fill_span(w->painted[y], x_first, x_last);
                }
            }
        }
    }
}

#undef PAINT_EDGE

/* Front-most colour byte 1.5 pixels along the unit normal (nx, ny) from
 * (sx, sy).  Outside the screen, or a pixel no polygon covers, is index 0. */
static uint8_t outside_colour(const vec_work_t *w, float sx, float sy,
                              float nx, float ny)
{
    int opx = ffloor(sx + 1.5f * nx + 0.5f);
    int opy = ffloor(sy + 1.5f * ny + 0.5f);

    if (opx < 0 || opx >= VEC_SCREEN_WIDTH ||
        opy < 0 || opy >= VEC_SCREEN_HEIGHT)
        return 0;
    if (!(w->painted[opy][opx >> 3] & (uint8_t)(1u << (opx & 7u))))
        return 0;
    return w->colour[opy][opx];
}

/* Squared colour distance between two colour bytes, scaled by four: each RGB
 * component is the sum of its two indices' entries, so it is twice the mean.
 * A byte's true squared distance is this value over four.  Both bytes are
 * canonicalised first, so the distance between two bytes of one class is 0. */
static int colour_dist2(uint8_t a, uint8_t b)
{
    int dr, dg, db;

    a = vec_colour_canon[a];
    b = vec_colour_canon[b];
    dr = (vec_rgb[a >> 4][0] + vec_rgb[a & 15][0]) -
         (vec_rgb[b >> 4][0] + vec_rgb[b & 15][0]);
    dg = (vec_rgb[a >> 4][1] + vec_rgb[a & 15][1]) -
         (vec_rgb[b >> 4][1] + vec_rgb[b & 15][1]);
    db = (vec_rgb[a >> 4][2] + vec_rgb[a & 15][2]) -
         (vec_rgb[b >> 4][2] + vec_rgb[b & 15][2]);

    return dr * dr + dg * dg + db * db;
}

/* True when the polygon is road surface and the colour outside it is grass or
 * sand.  Only the road's own edges count: a ground polygon's edge against the
 * road (grass flecks on the verge) does not, nor do 0x67 (the car's wing
 * uprights share the road's class) or the bank's blues 0x44/0x49 (the car
 * uses 0x44 too).  The thin-strip centre line never calls this. */
static int road_surface(uint8_t c)
{
    return c == 0x77u || c == 0x79u || c == 0x97u || c == 0x99u || c == 0x76u;
}

static int grass_or_sand(uint8_t c)
{
    return c != 0x44u && c != 0x49u && vec_colour_canon[c] == 0xaau;
}

/* The walked polygon's clipped area, px^2 (set by walk_one). */
static float s_walk_area;

static int road_pair(uint8_t colour, uint8_t outside)
{
    if (road_surface(colour))
        return grass_or_sand(outside);
    /* Where the game paints grass over the road's edge, the visible edge is
     * the grass polygon's; a large one counts, small flecks do not. */
    return grass_or_sand(colour) && road_surface(outside) &&
           s_walk_area >= VEC_ROAD_GROUND_MIN;
}

/* True when the colour just outside the middle of one visible run is at least
 * dist_min away from the polygon's in RGB.  The squared comparison is exact in
 * integers: distance >= dist_min means scaled distance squared >= 4 T^2. */
static int run_dist_ok(const vec_work_t *w, float x0, float y0,
                       float x1, float y1, float nx, float ny,
                       uint8_t colour, uint8_t dist_min)
{
    uint8_t oc = outside_colour(w, (x0 + x1) * 0.5f, (y0 + y1) * 0.5f,
                                nx, ny);

    return colour_dist2(colour, oc) >= 4 * (int)dist_min * (int)dist_min;
}

/* True when (px, py) lies within tol pixels of the infinite line through a
 * and b.  Squared distances keep the comparison in one float. */
static int near_line(float px, float py, float ax, float ay,
                     float bx, float by, float tol)
{
    float dx = bx - ax;
    float dy = by - ay;
    float l2 = dx * dx + dy * dy;
    float cross;

    if (l2 <= 0.0f)
        return 0;
    cross = dx * (py - ay) - dy * (px - ax);
    return cross * cross <= tol * tol * l2;
}

static float edge_len2(const float *mx, const float *my, int i, int j)
{
    float dx = mx[j] - mx[i];
    float dy = my[j] - my[i];

    return dx * dx + dy * dy;
}

/*
 * Classify a mapped quad as a thin strip.  One pair of opposite edges must be
 * at least 4x longer than the other pair (squared: 16x), and every endpoint
 * of each long edge must lie within w_q2 / 4 pixels of the other long edge's
 * line.  On success the centre line's endpoints (the midpoints of the two
 * short edges) go to (ax, ay) and (bx, by).
 */
static int thin_strip_center(const float *mx, const float *my, uint8_t w_q2,
                             float *ax, float *ay, float *bx, float *by)
{
    float len01 = edge_len2(mx, my, 0, 1);
    float len12 = edge_len2(mx, my, 1, 2);
    float len23 = edge_len2(mx, my, 2, 3);
    float len30 = edge_len2(mx, my, 3, 0);
    float tol = (float)w_q2 * 0.25f;

    if (len01 >= 16.0f * len12 && len01 >= 16.0f * len30 &&
        len23 >= 16.0f * len12 && len23 >= 16.0f * len30) {
        /* Long edges (0,1) and (2,3); short edges (1,2) and (3,0). */
        if (!near_line(mx[2], my[2], mx[0], my[0], mx[1], my[1], tol) ||
            !near_line(mx[3], my[3], mx[0], my[0], mx[1], my[1], tol) ||
            !near_line(mx[0], my[0], mx[2], my[2], mx[3], my[3], tol) ||
            !near_line(mx[1], my[1], mx[2], my[2], mx[3], my[3], tol))
            return 0;
        *ax = (mx[1] + mx[2]) * 0.5f;
        *ay = (my[1] + my[2]) * 0.5f;
        *bx = (mx[3] + mx[0]) * 0.5f;
        *by = (my[3] + my[0]) * 0.5f;
        return 1;
    }
    if (len12 >= 16.0f * len01 && len12 >= 16.0f * len23 &&
        len30 >= 16.0f * len01 && len30 >= 16.0f * len23) {
        /* Long edges (1,2) and (3,0); short edges (2,3) and (0,1). */
        if (!near_line(mx[1], my[1], mx[3], my[3], mx[0], my[0], tol) ||
            !near_line(mx[2], my[2], mx[3], my[3], mx[0], my[0], tol) ||
            !near_line(mx[3], my[3], mx[1], my[1], mx[2], my[2], tol) ||
            !near_line(mx[0], my[0], mx[1], my[1], mx[2], my[2], tol))
            return 0;
        *ax = (mx[2] + mx[3]) * 0.5f;
        *ay = (my[2] + my[3]) * 0.5f;
        *bx = (mx[0] + mx[1]) * 0.5f;
        *by = (my[0] + my[1]) * 0.5f;
        return 1;
    }
    return 0;
}

/* Mark the pixel outline of one clipped segment (4 samples per pixel). */
static void mark_segment_pixels(vec_work_t *w, float ax, float ay,
                                float bx, float by)
{
    float dx = bx - ax;
    float dy = by - ay;
    float length = sqrtf(dx * dx + dy * dy);
    int samples = fceil(length * 4.0f);
    int last = -1;

    if (samples < 1)
        samples = 1;
    /* As in the walk, compute a block of pixel positions first so the float
     * divisions overlap; the dedup/cover pass then runs in sample order. */
    {
        int block_start;

        for (block_start = 0; block_start <= samples;
             block_start += 64) {
            int px[64], py[64];
            int n = samples - block_start + 1;
            int i;

            if (n > 64)
                n = 64;
#pragma GCC unroll 4
            for (i = 0; i < n; i++) {
                int si = block_start + i;
                float t = (float)si / (float)samples;

                px[i] = round_pixel(ax + t * dx, VEC_SCREEN_WIDTH - 1);
                py[i] = round_pixel(ay + t * dy, VEC_SCREEN_HEIGHT - 1);
            }
            for (i = 0; i < n; i++) {
                int p = px[i] | (py[i] << 8);

                if (p != last) {
                    cover(w, px[i], py[i]);
                    last = p;
                }
            }
        }
    }
}

/* A packet vertex as (uint16)x | ((uint16)y << 16). */
static uint32_t vertex_key(const vec_poly_t *p, int i)
{
    return (uint32_t)(uint16_t)p->x[i] |
           ((uint32_t)(uint16_t)p->y[i] << 16);
}

/* Mix an unordered pair of 32-bit keys; the table then verifies the exact
 * pair against the polygons the entry names. */
static uint32_t pair_hash(uint32_t a, uint32_t b)
{
    uint32_t t, h;

    if (a > b) {
        t = a;
        a = b;
        b = t;
    }
    h = (a * 2654435761u) ^ (b * 2246822519u);
    return h ^ (h >> 16);
}

static int packet_edge_eq(const vec_poly_t *a, int i, int j,
                          const vec_poly_t *b, int u, int v)
{
    return (a->x[i] == b->x[u] && a->y[i] == b->y[u] &&
            a->x[j] == b->x[v] && a->y[j] == b->y[v]) ||
           (a->x[i] == b->x[v] && a->y[i] == b->y[v] &&
            a->x[j] == b->x[u] && a->y[j] == b->y[u]);
}

/* Insert one used polygon edge.  Returns 0 when inserted, 1 when an earlier
 * used polygon already has it, 2 when the same polygon does (a degenerate
 * repeated edge, not a shared outline), and -1 when the table is full.  The
 * caller records the 1 case in the shared-edge bitmap, so the walk does not
 * have to search the table again. */
static __attribute__((noinline)) int shared_insert(vec_work_t *w, const vec_poly_t *polys,
                         const vec_poly_t *p, uint32_t q, int i, int j)
{
    uint32_t s = pair_hash(vertex_key(p, i), vertex_key(p, j)) &
                 (VEC_SHARED_HASH - 1u);
    uint32_t start = s;

    for (;;) {
        uint16_t e = w->walk.shared[s];

        if (e == 0xffffu) {
            w->walk.shared[s] = (uint16_t)((q << 2) | (uint32_t)i);
            return 0;
        }
        {
            const vec_poly_t *o = &polys[e >> 2];
            int u = e & 3;
            int v = (u + 1 == o->n) ? 0 : u + 1;

            if (packet_edge_eq(p, i, j, o, u, v))
                return ((e >> 2) < q) ? 1 : 2;
        }
        s = (s + 1u) & (VEC_SHARED_HASH - 1u);
        if (s == start)
            return -1;
    }
}

/* Insert the edges of one used polygon; the caller has cleared the table and
 * steps q from 0 to n-1 in packet order.  A polygon edge whose pair an
 * earlier used polygon already has is marked in the shared-edge bitmap. */
static void shared_one(vec_work_t *w)
{
    vec_conv_t *c = &w->conv;
    uint32_t q = c->shared_q++;
    const vec_poly_t *p = &c->polys[q];
    uint8_t *bits = (uint8_t *)w->walk.addedge;
    int vn = (int)p->n;
    int i;

    if (!(c->used[q >> 3] & (uint8_t)(1u << (q & 7u))))
        return;
    if (vn < 3 || vn > 4)
        return;
    for (i = 0; i < vn; i++) {
        int j = (i + 1 == vn) ? 0 : i + 1;
        int r = shared_insert(w, c->polys, p, q, i, j);

        if (r < 0) {
            c->result = 0;
            c->done = 1;
            c->phase = VEC_PHASE_DONE;
            return;
        }
        if (r == 1) {
            uint32_t bi = q * 4u + (uint32_t)i;

            bits[bi >> 3] = (uint8_t)(bits[bi >> 3] |
                                      (uint8_t)(1u << (bi & 7u)));
        }
    }
}

/* The same unordered pixel pair as the Python set: first orientation kept.
 * A duplicate keeps the kind recorded for the first run. */
static __attribute__((noinline)) int add_edge(vec_work_t *w, uint32_t *count, uint16_t p0, uint16_t p1, int road)
{
    uint32_t s = pair_hash((uint32_t)p0, (uint32_t)p1) &
                 (VEC_ADDEDGE_HASH - 1u);

    for (;;) {
        uint16_t e = w->walk.addedge[s];

        if (e == 0xffffu)
            break;
        {
            uint16_t a = (uint16_t)(w->edge[e] & 0xffffu);
            uint16_t b = (uint16_t)(w->edge[e] >> 16);

            if ((a == p0 && b == p1) || (a == p1 && b == p0))
                return 0;
        }
        s = (s + 1u) & (VEC_ADDEDGE_HASH - 1u);
    }
    if (*count >= VEC_MAX_EDGES)
        return -1;
    w->edge[*count] = (uint32_t)p0 | ((uint32_t)p1 << 16);
    if (road)
        w->edge_road[*count >> 3] =
            (uint8_t)(w->edge_road[*count >> 3] |
                      (uint8_t)(1u << (*count & 7u)));
    w->walk.addedge[s] = (uint16_t)*count;
    (*count)++;
    return 0;
}

/*
 * Keep a visible run when the outside colour on at least one side is far
 * enough from the polygon's colour.  An ordinary edge reads only its outward
 * normal; a thin strip's centre line has no outward side, so it reads both.
 */
static int run_ok(const vec_work_t *w, float x0, float y0, float x1, float y1,
                  float nx, float ny, uint8_t colour, uint8_t dist_min,
                  int two_sided)
{
    if (dist_min == 0)
        return 1;
    if (run_dist_ok(w, x0, y0, x1, y1, nx, ny, colour, dist_min))
        return 1;
    if (two_sided &&
        run_dist_ok(w, x0, y0, x1, y1, -nx, -ny, colour, dist_min))
        return 1;
    return 0;
}

/* True when a kept run is a road edge: the canonicalised polygon colour and
 * the outside colour are road 0x77 and ground 0xaa.  A thin strip's centre
 * line is never one, and with the knob off or dist_min 0 nothing is. */
static int run_is_road(const vec_work_t *w, float x0, float y0,
                       float x1, float y1, float nx, float ny,
                       uint8_t colour, uint8_t dist_min, int two_sided)
{
    uint8_t oc;

    if (!s_road_bright || dist_min == 0 || two_sided)
        return 0;
    oc = outside_colour(w, (x0 + x1) * 0.5f, (y0 + y1) * 0.5f, nx, ny);
    return road_pair(colour, oc);
}

/*
 * Finish one visible run given its first and last sample indices.  The exact
 * sample positions use the same expression the walk always used, so the run's
 * midpoint, normal test and endpoint pixels are unchanged.
 */
static int emit_run(vec_work_t *w, float x0, float y0, float dx, float dy,
                    int samples, int s_first, int s_last, float nx, float ny,
                    uint8_t pc, int two_sided)
{
    vec_conv_t *c = &w->conv;
    float t0 = (float)s_first / (float)samples;
    float t1 = (float)s_last / (float)samples;
    float rx0 = x0 + t0 * dx;
    float ry0 = y0 + t0 * dy;
    float rx1 = x0 + t1 * dx;
    float ry1 = y0 + t1 * dy;

    if (run_ok(w, rx0, ry0, rx1, ry1, nx, ny, pc,
               c->dist_min, two_sided)) {
        uint16_t a = pack_pixel(round_pixel(rx0, 255),
                                round_pixel(ry0, 223));
        uint16_t b = pack_pixel(round_pixel(rx1, 255),
                                round_pixel(ry1, 223));
        int road = run_is_road(w, rx0, ry0, rx1, ry1, nx, ny, pc,
                               c->dist_min, two_sided);

        if (a != b && add_edge(w, &c->edge_count, a, b, road) < 0)
            return -1;
    }
    return 0;
}

/*
 * Sample one clipped segment at four samples per pixel, and add each visible
 * run as an edge.  The normal is only used with a nonzero colour distance.
 * Returns 0, or -1 when the edge buffer is full.
 */
static int walk_segment(vec_work_t *w, float x0, float y0, float x1, float y1,
                        int osign, uint8_t pc, int two_sided)
{
    vec_conv_t *c = &w->conv;
    float dx = x1 - x0;
    float dy = y1 - y0;
    float length = sqrtf(dx * dx + dy * dy);
    int samples = fceil(length * 4.0f);
    float nx = 0.0f, ny = 0.0f;
    int run = 0;
    int run_first = 0, run_last = 0;
    /* Four samples per pixel along the segment often round to the same pixel;
     * covered_sample() depends only on the rounded pixel, so reuse its result
     * for a repeated pixel instead of reading the 3x3 kernel again. */
    int last_px = -1, last_py = -1, last_cov = 0;
    int s;

    if (samples < 1)
        samples = 1;
    /* An ordinary edge keeps the exact expression it always had; the centre
     * line only needs a normal when its clipped length is nonzero. */
    if (c->dist_min != 0 && (!two_sided || length > 0.0f)) {
        nx = osign * dy / length;
        ny = -osign * dx / length;
    }
    /* The pixel positions are independent of the coverage/run state, so do
     * them in a branch-free block first: the divisions then overlap instead
     * of sitting in the dependent branch chain.  The coverage pass below is
     * exactly the old per-sample sequence, in the same order. */
    {
        int block_start;

        for (block_start = 0; block_start <= samples;
             block_start += 32) {
            int px[32], py[32];
            int n = samples - block_start + 1;
            int i;

            if (n > 32)
                n = 32;
#pragma GCC unroll 4
            for (i = 0; i < n; i++) {
                int si = block_start + i;
                float t = (float)si / (float)samples;
                float sx = x0 + t * dx;
                float sy = y0 + t * dy;

                px[i] = round_pixel(sx, 255);
                py[i] = round_pixel(sy, 223);
            }
            for (i = 0; i < n; i++) {
                int cov;

                s = block_start + i;
#ifdef VEC_PROFILE
                s_prof.samples++;
#endif
                if (px[i] == last_px && py[i] == last_py) {
                    cov = last_cov;
                } else {
                    cov = covered_sample(w, px[i], py[i]);
                    last_px = px[i];
                    last_py = py[i];
                    last_cov = cov;
                }
                if (!cov) {
                    if (!run) {
                        run = 1;
                        run_first = s;
                    }
                    run_last = s;
                } else if (run) {
                    if (emit_run(w, x0, y0, dx, dy, samples, run_first,
                                 run_last, nx, ny, pc, two_sided) < 0)
                        return -1;
                    run = 0;
                }
            }
        }
    }
    if (run) {
        if (emit_run(w, x0, y0, dx, dy, samples, run_first, run_last,
                     nx, ny, pc, two_sided) < 0)
            return -1;
    }
    return 0;
}

static int edge_is_used(const vec_work_t *w, uint32_t i)
{
    return (w->edge_used[i >> 3] >> (i & 7)) & 1;
}

static int edge_is_road(const vec_work_t *w, uint32_t i)
{
    return (w->edge_road[i >> 3] >> (i & 7)) & 1;
}

static void edge_mark_used(vec_work_t *w, uint32_t i)
{
    w->edge_used[i >> 3] =
        (uint8_t)(w->edge_used[i >> 3] | (uint8_t)(1u << (i & 7)));
}

static uint32_t dist2(uint16_t a, uint16_t b)
{
    int ax = pixel_x(a), ay = pixel_y(a);
    int bx = pixel_x(b), by = pixel_y(b);
    int dx = ax - bx;
    int dy = ay - by;

    return (uint32_t)(dx * dx + dy * dy);
}

/* Endpoint index: edges per endpoint, in ascending edge order. */
static uint32_t endpoint_hash(uint16_t ep)
{
    uint32_t h = (uint32_t)ep * 2654435761u;

    h ^= h >> 16;
    return h % VEC_ENDPOINT_HASH;
}

static __attribute__((noinline)) int endpoint_insert(vec_work_t *w, uint16_t ep, uint16_t edge, int side)
{
    uint32_t s = endpoint_hash(ep);
    uint32_t start = s;

    for (;;) {
        uint16_t head = w->ep.head[s];

        if (head == 0xffffu) {
            w->ep.head[s] = edge;
            w->ep.key[s] = ep;
            w->ep.next[2 * edge + side] = 0xffffu;
            return 0;
        }
        if (w->ep.key[s] == ep) {
            w->ep.next[2 * edge + side] = head;
            w->ep.head[s] = edge;
            return 0;
        }
        if (++s == VEC_ENDPOINT_HASH)
            s = 0;
        if (s == start)
            return -1;
    }
}

static int endpoint_known(const vec_work_t *w, uint16_t ep)
{
    uint32_t s = endpoint_hash(ep);
    uint32_t start = s;

    for (;;) {
        if (w->ep.head[s] == 0xffffu)
            return 0;
        if (w->ep.key[s] == ep)
            return 1;
        if (++s == VEC_ENDPOINT_HASH)
            s = 0;
        if (s == start)
            return 0;
    }
}

/* Weld: an endpoint that is not in the index yet but has one a pixel away
 * (the four sides first, then the corners) becomes that one.  An endpoint in
 * the index never moves, so no point moves more than one pixel. */
static uint16_t endpoint_weld(const vec_work_t *w, uint16_t ep)
{
    static const int8_t off[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1},
                                     {1, 1}, {-1, 1}, {1, -1}, {-1, -1}};
    int x = pixel_x(ep), y = pixel_y(ep);
    int k;

    if (endpoint_known(w, ep))
        return ep;
    for (k = 0; k < 8; k++) {
        int nx = x + off[k][0], ny = y + off[k][1];

        if (nx < 0 || nx > 255 || ny < 0 || ny > 255)
            continue;
        if (endpoint_known(w, pack_pixel(nx, ny)))
            return pack_pixel(nx, ny);
    }
    return ep;
}

/* Add one edge's two endpoints; the caller clears the index first and steps e
 * from edge_count-1 down to 0 (the order the one-call build used). */
static int build_endpoint_one(vec_work_t *w, uint32_t e)
{
    uint16_t a = (uint16_t)(w->edge[e] & 0xffffu);
    uint16_t b = (uint16_t)(w->edge[e] >> 16);

    if (s_tidy & VEC_TIDY_WELD) {
        a = endpoint_weld(w, a);
        if (endpoint_insert(w, a, (uint16_t)e, 0) < 0)
            return -1;
        b = endpoint_weld(w, b);
        w->edge[e] = (uint32_t)a | ((uint32_t)b << 16);
        if (a == b) {
            /* Both ends became one point: nothing left to draw. */
            w->ep.next[2 * e + 1] = 0xffffu;
            edge_mark_used(w, e);
            return 0;
        }
        return endpoint_insert(w, b, (uint16_t)e, 1);
    }
    if (endpoint_insert(w, a, (uint16_t)e, 0) < 0 ||
        endpoint_insert(w, b, (uint16_t)e, 1) < 0)
        return -1;
    return 0;
}

static __attribute__((noinline)) int find_next_edge(const vec_work_t *w, uint16_t ep, int road, uint32_t *out)
{
    uint32_t s = endpoint_hash(ep);
    uint32_t start = s;
    uint16_t edge;

    for (;;) {
        edge = w->ep.head[s];
        if (edge == 0xffffu)
            return 0;
        if (w->ep.key[s] == ep)
            break;
        if (++s == VEC_ENDPOINT_HASH)
            s = 0;
        if (s == start)
            return 0;
    }
    while (edge != 0xffffu) {
        uint16_t a = (uint16_t)(w->edge[edge] & 0xffffu);

        if (!edge_is_used(w, edge) && edge_is_road(w, edge) == road) {
            *out = edge;
            return 1;
        }
        edge = w->ep.next[2 * edge + (ep == a ? 0 : 1)];
    }
    return 0;
}

/* Whether every point strictly between chain points i and j lies within one
 * pixel of the stroke from i to j. */
static int tidy_straight(const uint16_t *pt, uint32_t i, uint32_t j)
{
    float ax = (float)pixel_x(pt[i]), ay = (float)pixel_y(pt[i]);
    float dx = (float)pixel_x(pt[j]) - ax, dy = (float)pixel_y(pt[j]) - ay;
    float l2 = dx * dx + dy * dy;
    uint32_t k;

    for (k = i + 1; k < j; k++) {
        float px = (float)pixel_x(pt[k]) - ax, py = (float)pixel_y(pt[k]) - ay;
        float t = px * dx + py * dy;

        if (l2 <= 0.0f || t < 0.0f) {
            if (px * px + py * py > 1.0f)
                return 0;
        } else if (t > l2) {
            float qx = px - dx, qy = py - dy;

            if (qx * qx + qy * qy > 1.0f)
                return 0;
        } else {
            float cr = dx * py - dy * px;

            if (cr * cr > l2)
                return 0;
        }
    }
    return 1;
}

/* Merge: keep a chain's first point, then from each kept point the farthest
 * later point that the points between allow.  Returns the new length. */
static uint32_t tidy_merge(uint16_t *pt, uint32_t len)
{
    uint32_t i = 0, n = 1;

    while (i + 1 < len) {
        uint32_t j = i + 1;

        while (j + 1 < len && tidy_straight(pt, i, j + 1))
            j++;
        pt[n++] = pt[j];
        i = j;
    }
    return n;
}

/* A chain's length in pixels. */
static float tidy_length(const uint16_t *pt, uint32_t len)
{
    float sum = 0.0f;
    uint32_t k;

    for (k = 0; k + 1 < len; k++)
        sum += sqrtf((float)dist2(pt[k], pt[k + 1]));
    return sum;
}

/*
 * Greedy chain decomposition of the pixel segments.  The first unused edge in
 * ascending edge order at an endpoint is taken (the Python adjacency-list
 * order); a chain grows from its right end, then from its left end.
 */
/* Build one chain that starts at the unused edge `start`.  The scratch arrays
 * live in the work struct (they share the colour buffer's union), because the
 * console stack is about 2 KB and they are ~5 KB together. */
static int build_one_chain(vec_work_t *w, uint32_t start,
                           uint32_t *chain_count, uint32_t *point_count)
{
    uint16_t left, right;
    uint32_t temp_len = 0;
    uint32_t before_len = 0;
    uint32_t e;
    uint32_t len;
    int road = edge_is_road(w, start);

    edge_mark_used(w, start);
    left = (uint16_t)(w->edge[start] & 0xffffu);
    right = (uint16_t)(w->edge[start] >> 16);
    w->scratch.tmp[temp_len++] = left;
    w->scratch.tmp[temp_len++] = right;

    for (;;) {
        uint32_t found;

        if (!find_next_edge(w, right, road, &found))
            break;
        edge_mark_used(w, found);
        {
            uint16_t a = (uint16_t)(w->edge[found] & 0xffffu);
            uint16_t b = (uint16_t)(w->edge[found] >> 16);
            uint16_t other = (uint16_t)(right ^ a ^ b);

            w->scratch.tmp[temp_len++] = other;
            right = other;
        }
    }
    for (;;) {
        uint32_t found;

        if (!find_next_edge(w, left, road, &found))
            break;
        edge_mark_used(w, found);
        {
            uint16_t a = (uint16_t)(w->edge[found] & 0xffffu);
            uint16_t b = (uint16_t)(w->edge[found] >> 16);
            uint16_t other = (uint16_t)(left ^ a ^ b);

            w->scratch.before[before_len++] = other;
            left = other;
        }
    }

    len = before_len + temp_len;
    if (*chain_count >= VEC_MAX_CHAINS ||
        *point_count + len > VEC_MAX_CHAIN_POINTS)
        return -1;
    w->chain_off[*chain_count] = (uint16_t)*point_count;
    w->chain_len[*chain_count] = (uint16_t)len;
    if (road)
        w->chain_road[*chain_count >> 3] =
            (uint8_t)(w->chain_road[*chain_count >> 3] |
                      (uint8_t)(1u << (*chain_count & 7u)));
    for (e = before_len; e > 0; e--)
        w->chain_pt[(*point_count)++] = w->scratch.before[e - 1];
    for (e = 0; e < temp_len; e++)
        w->chain_pt[(*point_count)++] = w->scratch.tmp[e];
    if (s_tidy & (VEC_TIDY_MERGE | VEC_TIDY_DROP)) {
        uint16_t *pt = &w->chain_pt[*point_count - len];
        uint32_t kept = len;

        if (s_tidy & VEC_TIDY_MERGE)
            kept = tidy_merge(pt, len);
        if ((s_tidy & VEC_TIDY_DROP) &&
            tidy_length(pt, kept) < VEC_TIDY_MIN_PX)
            kept = 0;
        *point_count -= len - kept;
        if (kept == 0) {
            /* Dropped: its edges stay used and the chain slot is free. */
            if (road)
                w->chain_road[*chain_count >> 3] =
                    (uint8_t)(w->chain_road[*chain_count >> 3] &
                              (uint8_t)~(1u << (*chain_count & 7u)));
            return 0;
        }
        w->chain_len[*chain_count] = (uint16_t)kept;
    }
    (*chain_count)++;
    return 0;
}

/* The remaining-chain list, nearest-end position and placed count. */
static void order_init(vec_work_t *w)
{
    vec_conv_t *c = &w->conv;
    uint32_t i;

    for (i = 0; i < c->chain_count; i++) {
        w->order.next[i] = (uint16_t)(i + 1);
        w->order.prev[i] = (uint16_t)(i - 1);
    }
    if (c->chain_count) {
        w->order.prev[0] = 0xffffu;
        w->order.next[c->chain_count - 1] = 0xffffu;
    }
    c->order_head = c->chain_count ? 0 : 0xffffu;
    c->order_pos = pack_pixel(128, 112);
    c->order_placed = 0;
}

/* Place the next chain: nearest end from the current position, reversing a
 * chain whose last point is nearer; equal distances keep the earlier
 * remaining chain. */
static void order_one(vec_work_t *w)
{
    vec_conv_t *c = &w->conv;
    uint32_t best = 0xffffu;
    uint32_t best_d = 0;
    uint32_t i = c->order_head;
    uint32_t placed = c->order_placed;

    while (i != 0xffffu) {
        uint16_t first, last;
        uint32_t d_first, d_last, d;
        uint16_t off;

        off = w->chain_off[i];
        first = w->chain_pt[off];
        last = w->chain_pt[off + w->chain_len[i] - 1];
        d_first = dist2(first, c->order_pos);
        d_last = dist2(last, c->order_pos);
        d = (d_last < d_first) ? d_last : d_first;
        if (best == 0xffffu || d < best_d) {
            best = i;
            best_d = d;
            w->scratch.reverse[placed] = (uint8_t)(d_last < d_first);
        }
        i = w->order.next[i];
    }
    {
        uint32_t prev = w->order.prev[best];
        uint32_t next = w->order.next[best];

        if (prev != 0xffffu)
            w->order.next[prev] = (uint16_t)next;
        else
            c->order_head = (uint16_t)next;
        if (next != 0xffffu)
            w->order.prev[next] = (uint16_t)prev;
    }
    w->scratch.order[placed] = (uint16_t)best;
    {
        uint16_t off = w->chain_off[best];
        uint16_t len = w->chain_len[best];

        c->order_pos = w->scratch.reverse[placed]
                           ? w->chain_pt[off]
                           : w->chain_pt[off + len - 1];
    }
    c->order_placed++;
}

static int road_under(const vec_work_t *w, float x, float y)
{
    int px = ffloor(x), py = ffloor(y);
    uint8_t c;

    if (px < 0 || px >= VEC_SCREEN_WIDTH || py < 0 || py >= VEC_SCREEN_HEIGHT)
        return -1;                       /* off the screen: no evidence */
    /* Nothing painted there yet is no evidence either: a long mark runs on
     * over the next stretch of road, which comes later in the packet (the
     * marks nearest the car, console 2026-12-28). */
    if (!(w->painted[py][px >> 3] & (uint8_t)(1u << (px & 7u))))
        return -1;
    c = w->colour[py][px];
    /* a white line, another dark polygon or a car's shadow (0x01: the
     * track's nearest stretch can come after the player's car's) under it
     * says nothing */
    if (c == 0x22u || c == MARK_BYTE || c == 0x01u)
        return -2;
    /* the road's class and the far road's lighter mix; not 0x88, which
     * the cars' wings are too */
    return vec_colour_canon[c] == 0x77u || c == 0x78u || c == 0x87u;
}

static void poly_box(const vec_poly_t *p, int16_t *x0, int16_t *x1,
                     int16_t *y0, int16_t *y1)
{
    unsigned a;

    *x0 = *x1 = p->x[0];
    *y0 = *y1 = p->y[0];
    for (a = 1; a < p->n; a++) {
        if (p->x[a] < *x0) *x0 = p->x[a];
        if (p->x[a] > *x1) *x1 = p->x[a];
        if (p->y[a] < *y0) *y0 = p->y[a];
        if (p->y[a] > *y1) *y1 = p->y[a];
    }
}

/* Do p and o share a corner, with p not much the larger?  A tyre's faces
 * are of a like size; the trail a car leaves starts at a corner of its tyre and is many
 * times as long (the demo's scenes, 2026-12-29). */
static int like_corner(const vec_poly_t *p, const vec_poly_t *o)
{
    int16_t px0, px1, py0, py1, ox0, ox1, oy0, oy1;
    int pe, oe;
    unsigned a, b;

    /* the corners first: few pairs share one, and the boxes cost more */
    for (b = 0; b < o->n; b++)
        for (a = 0; a < p->n; a++)
            if (p->x[a] == o->x[b] && p->y[a] == o->y[b])
                goto shared;
    return 0;
shared:
    poly_box(p, &px0, &px1, &py0, &py1);
    poly_box(o, &ox0, &ox1, &oy0, &oy1);
    pe = px1 - px0 > py1 - py0 ? px1 - px0 : py1 - py0;
    oe = ox1 - ox0 > oy1 - oy0 ? ox1 - ox0 : oy1 - oy0;
    return pe <= MARK_CORNER_X * oe + MARK_CORNER_SLACK;
}

/* A colour of something that stands on the ground or floats: not the road's
 * (a mark lies on it), a white line's, another dark polygon's or a shadow's.
 * A dark polygon that shares a corner with a polygon of such a colour and of
 * a like size is a face of the same thing: a car, or the title's letters,
 * whose dark faces lie on road-coloured ones (the demo recordings compared,
 * 2026-12-29). */
static int solid_colour(uint8_t c)
{
    return !(vec_colour_canon[c] == 0x77u || c == 0x78u || c == 0x87u ||
             c == 0x22u || c == MARK_BYTE || c == 0x01u);
}

/* Does polygon i share such a corner with a polygon of such a colour near it
 * in the packet? */
static int car_corner(const vec_conv_t *c, uint32_t i)
{
    uint32_t lo = i > MARK_FAR ? i - MARK_FAR : 0u;
    uint32_t hi = i + MARK_FAR < c->n ? i + MARK_FAR : c->n - 1u;
    uint32_t k;

    for (k = lo; k <= hi; k++)
        if (k != i && solid_colour(c->polys[k].colour) &&
            like_corner(&c->polys[i], &c->polys[k]))
            return 1;
    return 0;
}

/* Is polygon i (colour MARK_BYTE, clipped to cx/cy, `area` px^2) a mark on
 * the road?  Not if it is part of a car (below).  Then it must lie on road
 * wherever something is painted under it (white lines, other dark polygons
 * and a car's shadow apart: they say nothing); with nothing at all painted
 * under any sample (a long mark runs on over road that comes later in the
 * packet) it is a mark if it reaches the lower part of the screen: a pole
 * against the sky does not. */
static int road_mark(const vec_work_t *w, uint32_t i, const float *cx,
                     const float *cy, int n, float area)
{
    const vec_conv_t *c = &w->conv;
    uint32_t k;
    float mx = 0.0f, my = 0.0f, longest2 = 0.0f, low = 0.0f;
    float x0 = cx[0], x1 = cx[0], y0 = cy[0], y1 = cy[0];
    int q, seen = 0, covered = 0;

    for (q = 0; q < n; q++) {
        int r = q + 1 == n ? 0 : q + 1;
        float dx = cx[r] - cx[q], dy = cy[r] - cy[q];
        float d2 = dx * dx + dy * dy;

        if (d2 > longest2)
            longest2 = d2;
        if (cy[q] > low)
            low = cy[q];
        if (cx[q] < x0) x0 = cx[q];
        if (cx[q] > x1) x1 = cx[q];
        if (cy[q] < y0) y0 = cy[q];
        if (cy[q] > y1) y1 = cy[q];
        mx += cx[q];
        my += cy[q];
    }
    /* Part of a car?  One of a tyre's other colours and of a like size that
     * shares a corner with it says so, and so does another dark polygon that
     * shares a corner with it and has such a neighbour itself (the fronts of
     * the front tyres in the cockpit view touch only the tyres' other dark
     * faces, console 2026-12-29).  A small polygon (the tops of the tyres
     * seen edge-on, the mirrors) is one if it merely overlaps such a
     * polygon's box on the screen; a mark that runs under a car is too
     * large for that. */
    {
        const vec_poly_t *p = &c->polys[i];
        uint32_t lo = i > MARK_NEAR ? i - MARK_NEAR : 0u;
        uint32_t hi = i + MARK_NEAR < c->n ? i + MARK_NEAR : c->n - 1u;
        int16_t px0, px1, py0, py1;

        if (car_corner(c, i)) {
#ifdef VEC_MARKS_DEBUG
            fprintf(stderr, "WHY %u corner 11\n", (unsigned)i);
#endif
            return 0;
        }
        lo = i > MARK_FAR ? i - MARK_FAR : 0u;
        hi = i + MARK_FAR < c->n ? i + MARK_FAR : c->n - 1u;
        for (k = lo; k <= hi; k++) {
            uint32_t m;

            if (k == i || c->polys[k].colour != MARK_BYTE ||
                !like_corner(p, &c->polys[k]))
                continue;
            if (car_corner(c, k)) {
#ifdef VEC_MARKS_DEBUG
                fprintf(stderr, "WHY %u corner via%+d\n", (unsigned)i,
                        (int)k - (int)i);
#endif
                return 0;
            }
            /* and through one more dark polygon: in the cockpit view a
             * front tyre's front face touches only a face that itself
             * touches only dark ones (the C-shaped tyres, 2026-12-29) */
            for (m = lo; m <= hi; m++)
                if (m != i && m != k && c->polys[m].colour == MARK_BYTE &&
                    like_corner(&c->polys[k], &c->polys[m]) &&
                    car_corner(c, m)) {
#ifdef VEC_MARKS_DEBUG
                    fprintf(stderr, "WHY %u corner via2%+d\n", (unsigned)i,
                            (int)m - (int)i);
#endif
                    return 0;
                }
        }
        poly_box(p, &px0, &px1, &py0, &py1);
        lo = i > MARK_NEAR ? i - MARK_NEAR : 0u;
        hi = i + MARK_NEAR < c->n ? i + MARK_NEAR : c->n - 1u;
        for (k = lo; k <= hi; k++) {
            const vec_poly_t *o = &c->polys[k];
            int16_t ox0, ox1, oy0, oy1;

            if (k == i || !car_colour(o->colour))
                continue;
            poly_box(o, &ox0, &ox1, &oy0, &oy1);
            /* (of a like size here too: a short piece of a trail beside a
             * far car is small, and several times its tyre's size; the
             * new demo recording, console 2026-12-29) */
            if (area < MARK_SMALL && longest2 < MARK_SHORT2 &&
                (px1 - px0 > py1 - py0 ? px1 - px0 : py1 - py0) <=
                    MARK_CORNER_X *
                    (ox1 - ox0 > oy1 - oy0 ? ox1 - ox0 : oy1 - oy0) +
                    MARK_CORNER_SLACK &&
                /* (and its middle on the other's box, within a unit: a
                 * tyre's top lies on the tyre, a piece of a trail beside a
                 * far car only touches it.  With the slack at 1, was 3:
                 * strays beside far cars, console 2026-12-29) */
                px0 + px1 >= 2 * ox0 - 2 && px0 + px1 <= 2 * ox1 + 2 &&
                py0 + py1 >= 2 * oy0 - 2 && py0 + py1 <= 2 * oy1 + 2 &&
                px0 <= ox1 && px1 >= ox0 &&
                py0 <= oy1 && py1 >= oy0) {
#ifdef VEC_MARKS_DEBUG
                fprintf(stderr, "WHY %u box %02x\n", (unsigned)i, o->colour);
#endif
                return 0;
            }
        }
    }
    mx /= (float)n;
    my /= (float)n;
    for (q = -1; q < n; q++) {
        int r = q < 0 ? road_under(w, mx, my)
                      : road_under(w, 0.5f * (mx + cx[q]), 0.5f * (my + cy[q]));

        if (r == 0) {
#ifdef VEC_MARKS_DEBUG
            float sx = q < 0 ? mx : 0.5f * (mx + cx[q]);
            float sy = q < 0 ? my : 0.5f * (my + cy[q]);
            int px = ffloor(sx), py = ffloor(sy);
            int painted = w->painted[py][px >> 3] & (1u << (px & 7u));
            fprintf(stderr, "WHY %u under %s %02x at %d,%d\n", (unsigned)i,
                    painted ? "colour" : "unpainted", w->colour[py][px], px, py);
#endif
            return 0;
        }
        if (r > 0)
            seen = 1;
        if (r == -2)
            covered = 1;
    }
#ifdef VEC_MARKS_DEBUG
    if (!(seen || (!covered && low > MARK_LOW_Y)))
        fprintf(stderr, "WHY %u noevidence x\n", (unsigned)i);
#endif
    return seen || (!covered && low > MARK_LOW_Y);
}

static void setup_one(vec_work_t *w)
{
    vec_conv_t *c = &w->conv;
    uint32_t i = c->setup_i++;
    const vec_poly_t *poly = &c->polys[i];
    int vn = (int)poly->n;
    float fx[4], fy[4], area = 0.0f;
    float cx[MAX_CLIPPED], cy[MAX_CLIPPED];
    int clipped_n;
    uint32_t q;
    uint32_t cut = c->cutoff_px2;

#ifdef VEC_MARKS_DEBUG
    if (i == 0u)
        fprintf(stderr, "SCENE %u\n", (unsigned)c->cutoff_px2);
#endif
    if (vn < 3 || vn > 4)
        return;
    for (q = 0; q < (uint32_t)vn; q++) {
        fx[q] = MAP_CX + MAP_S * (float)poly->x[q];
        fy[q] = MAP_CY - MAP_S * (float)poly->y[q];
    }
    if (area2_packet(poly->x, poly->y, vn) == 0)
        return;
    clipped_n = clip_polygon(fx, fy, vn, cx, cy);
    if (clipped_n >= 3) {
        float acc = area2(cx, cy, clipped_n);

        area = (acc < 0.0f ? -acc : acc) * 0.5f;
    }
    if (scenery_colour(poly->colour)) {
        uint32_t scaled = (uint32_t)c->cutoff_px2 * s_scenery_mult;

        cut = scaled > 255u ? 255u : scaled;
    }
#ifdef VEC_MARKS_DEBUG
    if (clipped_n >= 3 && area > 0.0f) {
        int q3;
        fprintf(stderr, "POLY %u %02x", (unsigned)i, poly->colour);
        for (q3 = 0; q3 < clipped_n; q3++)
            fprintf(stderr, " %.1f,%.1f", cx[q3], cy[q3]);
        fprintf(stderr, "\n");
    }
#endif
    if (s_no_marks && poly->colour == MARK_BYTE && c->dist_min != 0 &&
        clipped_n >= 3 && area > 0.0f) {
        int mark = road_mark(w, i, cx, cy, clipped_n, area);
#ifdef VEC_MARKS_DEBUG
        {
            int q2;
            fprintf(stderr, "MARK %u %d %02x %02x %.0f", (unsigned)i, mark,
                    i ? c->polys[i - 1u].colour : 0,
                    i + 1u < c->n ? c->polys[i + 1u].colour : 0, area);
            for (q2 = 0; q2 < clipped_n; q2++)
                fprintf(stderr, " %.1f,%.1f", cx[q2], cy[q2]);
            fprintf(stderr, "\n");
        }
#endif
        if (mark) {
            paint_polygon(w, cx, cy, clipped_n, MARK_AS);
            return;
        }
    }
    /* Mark the polygons at or above the cutoff for edge work. */
    if (area >= (float)cut) {
        c->edge_poly[i >> 3] =
            (uint8_t)(c->edge_poly[i >> 3] | (uint8_t)(1u << (i & 7u)));
        if (area > 1e-9f && clipped_n >= 3) {
            c->used[i >> 3] =
                (uint8_t)(c->used[i >> 3] | (uint8_t)(1u << (i & 7u)));
#ifdef VEC_PROFILE
            s_prof.used++;
#endif
        }
    }
    /* Paint every non-degenerate clipped polygon, below the cutoff too, in
     * packet order: the last (nearest) one covering a pixel owns its colour.
     * Leaving a below-cut polygon out would let its neighbours read the sky
     * through the hole and keep an edge the game does not draw. */
    if (c->dist_min != 0 && clipped_n >= 3 && area > 0.0f)
        paint_polygon(w, cx, cy, clipped_n, poly->colour);
}

static void walk_one(vec_work_t *w)
{
    vec_conv_t *c = &w->conv;
    uint32_t idx = c->walk_p - 1;
    const vec_poly_t *poly = &c->polys[idx];
    int vn = (int)poly->n;
    int clipped_n;
    uint8_t pc = 0;
    int osign = 1;
    float mx[4], my[4];
    float cx[MAX_CLIPPED], cy[MAX_CLIPPED];
    int thin = 0;
    float tx0 = 0.0f, ty0 = 0.0f, tx1 = 0.0f, ty1 = 0.0f;
    int i;
#ifdef VEC_PROFILE
    uint32_t t_phase;
#endif

    c->walk_p = idx;
    if (!(c->edge_poly[idx >> 3] & (uint8_t)(1u << (idx & 7u))))
        return;
#ifdef VEC_PROFILE
    t_phase = prof_now();
#endif
    for (i = 0; i < vn; i++) {
        mx[i] = MAP_CX + MAP_S * (float)poly->x[i];
        my[i] = MAP_CY - MAP_S * (float)poly->y[i];
    }
    clipped_n = clip_polygon(mx, my, vn, cx, cy);

    /* A polygon whose clipped box grown by one pixel (the 3x3 kernel's reach)
     * is already fully covered cannot add an edge, a shared mark or a filled
     * pixel: its edge samples round inside the box, and both marks and fill
     * stay inside it too.  Skip it before sampling. */
    if (clipped_n >= 3) {
        float minx = cx[0], maxx = cx[0];
        float miny = cy[0], maxy = cy[0];
        int x0, x1, y0, y1;

        for (i = 1; i < clipped_n; i++) {
            if (cx[i] < minx)
                minx = cx[i];
            if (cx[i] > maxx)
                maxx = cx[i];
            if (cy[i] < miny)
                miny = cy[i];
            if (cy[i] > maxy)
                maxy = cy[i];
        }
        x0 = ffloor(minx) - 1;
        x1 = fceil(maxx) + 1;
        y0 = ffloor(miny) - 1;
        y1 = fceil(maxy) + 1;
        if (box_covered(w, x0, x0, y0, y0) &&
            box_covered(w, x1, x1, y0, y0) &&
            box_covered(w, x0, x0, y1, y1) &&
            box_covered(w, x1, x1, y1, y1) &&
            box_covered(w, x0, x1, y0, y1)) {
#ifdef VEC_PROFILE
            s_prof.skipped_polys++;
            prof_add(&s_prof.edges_us, t_phase);
#endif
            return;
        }
    }

    if (c->dist_min != 0) {
        pc = poly->colour;
        /* The clipped polygon keeps the packet's winding; positive signed
         * area means the outward normal is (dy, -dx). */
        {
            float a2 = area2(cx, cy, clipped_n);

            osign = (a2 >= 0.0f) ? 1 : -1;
            s_walk_area = (a2 < 0.0f ? -a2 : a2) * 0.5f;
        }
    }

    /* A used thin quad draws one line down its middle instead of four edges. */
    if (s_thin_q2 != 0 && vn == 4 &&
        (c->used[idx >> 3] & (uint8_t)(1u << (idx & 7u))) &&
        thin_strip_center(mx, my, s_thin_q2, &tx0, &ty0, &tx1, &ty1)) {
        thin = 1;
#ifdef VEC_PROFILE
        s_prof.thin_strips++;
#endif
    }

    if (thin) {
        float x0, y0, x1, y1;

        if (clip_segment(tx0, ty0, tx1, ty1, &x0, &y0, &x1, &y1) &&
            !edge_covered(w, x0, y0, x1, y1)) {
            if (walk_segment(w, x0, y0, x1, y1, osign, pc, 1) < 0)
                goto walk_fail;
        }
    } else {
        for (i = 0; i < vn; i++) {
            int j = (i + 1 == vn) ? 0 : i + 1;
            float x0, y0, x1, y1;

            if (!clip_segment(mx[i], my[i], mx[j], my[j],
                              &x0, &y0, &x1, &y1))
                continue;
            if (edge_covered(w, x0, y0, x1, y1))
                continue;
            if (walk_segment(w, x0, y0, x1, y1, osign, pc, 0) < 0)
                goto walk_fail;
        }
    }
#ifdef VEC_PROFILE
    prof_add(&s_prof.edges_us, t_phase);
    t_phase = prof_now();
#endif
    if (c->used[idx >> 3] & (uint8_t)(1u << (idx & 7u))) {
        /* An earlier used polygon shares this edge: this (nearer) polygon's
         * boundary covers the same samples, so mark the shared outline after
         * its own edges have been tested.  The shared pass recorded the
         * answer in the bitmap that now lives in walk.shared. */
        const uint8_t *bits = (const uint8_t *)w->walk.shared;

        for (i = 0; i < vn; i++) {
            uint32_t bi = idx * 4u + (uint32_t)i;

            if (bits[bi >> 3] & (uint8_t)(1u << (bi & 7u))) {
                int j = (i + 1 == vn) ? 0 : i + 1;
                float x0, y0, x1, y1;

                if (clip_segment(mx[i], my[i], mx[j], my[j],
                                 &x0, &y0, &x1, &y1))
                    mark_segment_pixels(w, x0, y0, x1, y1);
            }
        }
#ifdef VEC_PROFILE
        prof_add(&s_prof.shared_us, t_phase);
        t_phase = prof_now();
#endif
        fill_polygon(w, cx, cy, clipped_n);
#ifdef VEC_PROFILE
        prof_add(&s_prof.fill_us, t_phase);
#endif
    } else {
#ifdef VEC_PROFILE
        prof_add(&s_prof.shared_us, t_phase);
#endif
    }
    return;

walk_fail:
    c->result = 0;
    c->done = 1;
    c->phase = VEC_PHASE_DONE;
}

static void count_one(vec_work_t *w)
{
    vec_conv_t *c = &w->conv;
    uint32_t idx = w->scratch.order[c->count_chain++];
    uint32_t len = w->chain_len[idx];
    uint32_t start = 0;
    uint32_t cap = s_road_bright ? 127u : 255u;

    while (start < len - 1) {
        uint32_t piece_len = len - start;

        if (piece_len > cap)
            piece_len = cap;
        c->total += 1 + 2 * piece_len;
        c->pieces++;
        if (piece_len < cap)
            break;
        start += cap - 1;
    }
}

static void write_one(vec_work_t *w)
{
    vec_conv_t *c = &w->conv;
    uint32_t placed = c->write_chain++;
    uint32_t idx = w->scratch.order[placed];
    uint32_t len = w->chain_len[idx];
    uint32_t base = w->chain_off[idx];
    uint32_t start = 0;
    int road = (int)((w->chain_road[idx >> 3] >> (idx & 7u)) & 1u);
    uint32_t cap = s_road_bright ? 127u : 255u;

    /* A road chain shorter than VEC_ROAD_MIN_PX (sum of Chebyshev segment
     * lengths) stays at the normal intensity: distant road-boundary
     * fragments near the horizon read as jagged bright specks. */
    if (road) {
        uint32_t k, px = 0;

        for (k = 0; k + 1 < len; k++) {
            uint16_t a = w->chain_pt[base + k], b = w->chain_pt[base + k + 1];
            int dx = pixel_x(a) - pixel_x(b), dy = (int)(a >> 8) - (int)(b >> 8);

            if (dx < 0)
                dx = -dx;
            if (dy < 0)
                dy = -dy;
            px += (uint32_t)(dx > dy ? dx : dy);
        }
        if (px < VEC_ROAD_MIN_PX)
            road = 0;
    }

    while (start < len - 1) {
        uint32_t piece_len = len - start;
        uint32_t k;

        if (piece_len > cap)
            piece_len = cap;
        c->out[c->out_off++] =
            (uint8_t)(piece_len | (road ? 0x80u : 0u));
        for (k = 0; k < piece_len; k++) {
            uint32_t src = w->scratch.reverse[placed]
                               ? base + len - 1 - (start + k)
                               : base + start + k;
            uint16_t point = w->chain_pt[src];

            c->out[c->out_off++] = (uint8_t)pixel_x(point);
            c->out[c->out_off++] = (uint8_t)pixel_y(point);
        }
        if (piece_len < cap)
            break;
        start += cap - 1;
    }
}

/* One unit of the current phase.  Returns 0 when it consumed a unit, 1 when
 * it only moved to the next phase, and sets done on failure or completion. */
static int conv_step_one(vec_work_t *w)
{
    vec_conv_t *c = &w->conv;

    switch (c->phase) {
    case VEC_PHASE_SETUP:
        if (c->setup_i >= c->n) {
            c->phase = VEC_PHASE_SHARED;
            memset(w->walk.shared, 0xff, sizeof(w->walk.shared));
            /* The shared-edge bitmap is built in the then-unused add-edge
             * table; clear it before the shared pass sets its bits. */
            memset(w->walk.addedge, 0,
                   (VEC_MAX_POLYS * 4u + 7u) / 8u);
            c->shared_q = 0;
            return 1;
        }
        setup_one(w);
        return 0;
    case VEC_PHASE_SHARED:
        if (c->shared_q >= c->n) {
            c->phase = VEC_PHASE_WALK;
            /* Move the shared-edge bitmap out of the add-edge table (which
             * the walk reuses for its edge hash) into the dead shared table. */
            memcpy(w->walk.shared, w->walk.addedge,
                   (VEC_MAX_POLYS * 4u + 7u) / 8u);
            memset(w->walk.addedge, 0xff, sizeof(w->walk.addedge));
            c->walk_p = c->n;
            return 1;
        }
        shared_one(w);
        return 0;
    case VEC_PHASE_WALK:
        if (c->walk_p == 0) {
            c->phase = VEC_PHASE_EP;
            memset(w->ep.head, 0xff, sizeof(w->ep.head));
            memset(w->ep.key, 0xff, sizeof(w->ep.key));
            c->ep_e = c->edge_count;
            return 1;
        }
        walk_one(w);
        return 0;
    case VEC_PHASE_EP:
        if (c->ep_e == 0) {
            c->phase = VEC_PHASE_CHAINS;
            c->bc_start = 0;
            c->chain_count = 0;
            c->point_count = 0;
            return 1;
        }
        {
            uint32_t e = --c->ep_e;

            if (build_endpoint_one(w, e) < 0) {
                c->result = 0;
                c->done = 1;
                c->phase = VEC_PHASE_DONE;
            }
        }
        return 0;
    case VEC_PHASE_CHAINS:
        while (c->bc_start < c->edge_count && edge_is_used(w, c->bc_start))
            c->bc_start++;
        if (c->bc_start >= c->edge_count) {
            c->phase = VEC_PHASE_ORDER;
            order_init(w);
            return 1;
        }
        {
            uint32_t start = c->bc_start;

            if (build_one_chain(w, start, &c->chain_count,
                                &c->point_count) < 0) {
                c->result = 0;
                c->done = 1;
                c->phase = VEC_PHASE_DONE;
                return 0;
            }
            c->bc_start = start + 1;
        }
        return 0;
    case VEC_PHASE_ORDER:
        if (c->order_placed >= c->chain_count) {
            c->phase = VEC_PHASE_COUNT;
            c->count_chain = 0;
            c->total = 2;
            c->pieces = 0;
            return 1;
        }
        order_one(w);
        return 0;
    case VEC_PHASE_COUNT:
        if (c->count_chain >= c->chain_count) {
            if (c->pieces > 0xffffu || c->total > c->out_max) {
                c->result = 0;
                c->done = 1;
                c->phase = VEC_PHASE_DONE;
                return 1;
            }
            c->phase = VEC_PHASE_WRITE;
            c->out[0] = (uint8_t)(c->pieces & 0xffu);
            c->out[1] = (uint8_t)((c->pieces >> 8) & 0xffu);
            c->out_off = 2;
            c->write_chain = 0;
            return 1;
        }
        count_one(w);
        return 0;
    case VEC_PHASE_WRITE:
        if (c->write_chain >= c->chain_count) {
#ifdef VEC_PROFILE
            s_prof.edges += c->edge_count;
            s_prof.chains += c->chain_count;
            s_prof.out_bytes += c->total;
#endif
            c->result = c->total;
            c->done = 1;
            c->phase = VEC_PHASE_DONE;
            return 1;
        }
        write_one(w);
        return 0;
    case VEC_PHASE_DONE:
    default:
        c->done = 1;
        return 1;
    }
}

void vec_convert_begin(vec_work_t *w, const vec_poly_t *polys, uint32_t n,
                       uint8_t cutoff_px2, uint8_t dist_min,
                       uint8_t *out, uint32_t out_max)
{
    vec_conv_t *c = &w->conv;

#ifdef VEC_PROFILE
    s_prof.calls++;
    s_prof.polys += n;
#endif
    memset(w->cov, 0, sizeof(w->cov));
    memset(w->edge_used, 0, sizeof(w->edge_used));
    memset(w->edge_road, 0, sizeof(w->edge_road));
    memset(w->chain_road, 0, sizeof(w->chain_road));
    if (dist_min != 0)
        memset(w->painted, 0, sizeof(w->painted));
    memset(c->used, 0, sizeof(c->used));
    memset(c->edge_poly, 0, sizeof(c->edge_poly));
    c->polys = polys;
    c->out = out;
    c->n = n;
    c->out_max = out_max;
    c->result = 0;
    c->setup_i = 0;
    c->shared_q = 0;
    c->walk_p = n;
    c->ep_e = 0;
    c->bc_start = 0;
    c->chain_count = 0;
    c->point_count = 0;
    c->edge_count = 0;
    c->order_placed = 0;
    c->count_chain = 0;
    c->total = 2;
    c->pieces = 0;
    c->write_chain = 0;
    c->out_off = 2;
    c->order_head = 0xffffu;
    c->order_pos = pack_pixel(128, 112);
    c->cutoff_px2 = cutoff_px2;
    c->dist_min = dist_min;
    c->done = 0;
    c->phase = VEC_PHASE_SETUP;
    if (n > VEC_MAX_POLYS || (n > 0 && polys == NULL)) {
        c->done = 1;
        c->phase = VEC_PHASE_DONE;
    }
}

int vec_convert_step(vec_work_t *w, uint32_t units)
{
    vec_conv_t *c = &w->conv;

    if (c->done)
        return 1;
    while (units > 0 && !c->done) {
#ifdef VEC_PROFILE
        uint8_t ph = c->phase;
        uint32_t t0 = prof_now();
#endif
        int r = conv_step_one(w);

#ifdef VEC_PROFILE
        if (ph != VEC_PHASE_WALK) {
            uint32_t dt = prof_now() - t0;

            switch (ph) {
            case VEC_PHASE_SETUP:
            case VEC_PHASE_SHARED:
                s_prof.setup_us += dt;
                break;
            case VEC_PHASE_EP:
            case VEC_PHASE_CHAINS:
                s_prof.chains_us += dt;
                break;
            case VEC_PHASE_ORDER:
                s_prof.order_us += dt;
                break;
            case VEC_PHASE_COUNT:
            case VEC_PHASE_WRITE:
                s_prof.out_us += dt;
                break;
            default:
                break;
            }
        }
#endif
        if (r == 0)
            units--;
    }
    return c->done;
}

uint32_t vec_convert_result(const vec_work_t *w)
{
    return w->conv.result;
}

uint32_t vec_convert(vec_work_t *w, const vec_poly_t *polys, uint32_t n,
                     uint8_t cutoff_px2, uint8_t dist_min,
                     uint8_t *out, uint32_t out_max)
{
#ifdef VEC_PROFILE
    uint32_t t_call = prof_now();
#endif
    uint32_t result;

    vec_convert_begin(w, polys, n, cutoff_px2, dist_min, out, out_max);
    while (!vec_convert_step(w, 0xffffffffu))
        ;
    result = vec_convert_result(w);
#ifdef VEC_PROFILE
    prof_add(&s_prof.total_us, t_call);
#endif
    return result;
}
