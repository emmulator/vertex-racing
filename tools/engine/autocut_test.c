/*
 * autocut_test.c - checks the task-107 auto-cut rule against the reference.
 *
 * Build (the gate does this):
 *   cc -std=c99 -Wall -Wextra -O2 -Iuvmc2/vracer/src \
 *      -o autocut_test tools/engine/autocut_test.c uvmc2/vracer/src/autocut.c
 *
 * Prints the same scenario and summary lines as tools/engine/autocut_ref.py
 * (scenarios A-I) and ends with "autocut test pass".
 */
#include <stdint.h>
#include <stdio.h>

#include "autocut.h"

/* Python's // floors; C's / truncates.  The cost model needs floor. */
static int floordiv(int a, int b)
{
    if (a >= 0)
        return a / b;
    return -((-a + b - 1) / b);
}

/* Cost model: mean strokes per scene at cuts 0/4/16/64 (docs/research/
 * engine-vector.md), times 4, scaled so that cut 8 costs `at8`. */
static const struct { int cut, strokes; } PTS[] = {
    {0, 1848}, {4, 1604}, {16, 1240}, {64, 704}
};
#define NPTS ((int)(sizeof PTS / sizeof PTS[0]))

static int strokes4(int c)
{
    int i;

    for (i = 0; i + 1 < NPTS; i++) {
        int a = PTS[i].cut, sa = PTS[i].strokes;
        int b = PTS[i + 1].cut, sb = PTS[i + 1].strokes;

        if (a <= c && c <= b)
            return sa + floordiv((sb - sa) * (c - a), b - a);
    }
    return -1; /* not reachable for 0..64 */
}

static int cost_at(int c, int at8)
{
    return floordiv(at8 * strokes4(c), strokes4(8));
}

/* Integer triangle wave, -amp..amp. */
static int tri(int i, int period, int amp)
{
    int h = period / 2;
    int k = i % period;

    if (k < h)
        return floordiv(amp * (2 * k - h), h);
    return floordiv(amp * (3 * h - 2 * k), h);
}

static int noise(int i, int span)
{
    return (i * 7919) % (2 * span + 1) - span;
}

typedef int (*cost_fn)(int i, int cut);
typedef int (*beat_fn)(int i);
typedef uint32_t (*conv_fn)(int i);

static int cost_a(int i, int c) { (void)c; return i % 2 == 0 ? 18500 : 21500; }
static int cost_b(int i, int c) { (void)i; (void)c; return 15000; }
static int cost_c(int i, int c) { (void)i; (void)c; return 30000; }
static int cost_d(int i, int c) { (void)i; return cost_at(c, 20000); }
static int cost_e(int i, int c) { return cost_at(c, 19500) + noise(i, 400); }
static int cost_f(int i, int c) { (void)i; (void)c; return 18000; }
static int cost_g(int i, int c)
{
    return cost_at(c, 19000 + tri(i, 144, 3500) + noise(i, 1500));
}
static int cost_h(int i, int c) { (void)i; (void)c; return 15000; }

static int beat_yes(int i) { (void)i; return 1; }
static int beat_no(int i) { (void)i; return 0; }
static uint32_t conv_zero(int i) { (void)i; return 0u; }
static uint32_t conv_h(int i) { return i < 12 ? 15000u : 60000u; }

typedef struct {
    const char *name;
    int start;
    int steps;
    cost_fn cost;
    beat_fn on_beat;
    conv_fn conv_us;
} scen_t;

static const scen_t SCEN[] = {
    /* name, start cut, steps, cost(i, cut), on_beat(i), conv_us(i) */
    {"A", 16, 100, cost_a, beat_yes, conv_zero},
    {"B", 64, 100, cost_b, beat_yes, conv_zero},
    {"C", 4, 4, cost_c, beat_yes, conv_zero},
    {"D", 16, 200, cost_d, beat_yes, conv_zero},
    {"E", 16, 300, cost_e, beat_yes, conv_zero},
    {"F", 16, 40, cost_f, beat_yes, conv_zero},
    {"G", 16, 600, cost_g, beat_yes, conv_zero},
    /* late pictures: cheap conversion lowers, slow conversion does not */
    {"H", 64, 60, cost_h, beat_no, conv_h},
};
#define NSCEN ((int)(sizeof SCEN / sizeof SCEN[0]))

int main(void)
{
    const uint32_t beat = 66667u;
    char summary[NSCEN][128];
    char summary_i[64];
    int s, i, cur = 0, at20 = 0;

    for (s = 0; s < NSCEN; s++) {
        vr_autocut_t a;
        int prev, ch = 0, mn = 0, mx = 0;

        vr_autocut_reset(&a);
        a.cut = SCEN[s].start;
        prev = a.cut;
        printf("%s:", SCEN[s].name);
        for (i = 0; i < SCEN[s].steps; i++) {
            uint32_t cost = (uint32_t)SCEN[s].cost(i, a.cut);

            cur = vr_autocut_picture(&a, cost, SCEN[s].on_beat(i),
                                     SCEN[s].conv_us(i), beat);
            printf(" %d", cur);
            if (cur != prev)
                ch++;
            if (i == 0 || cur < mn)
                mn = cur;
            if (i == 0 || cur > mx)
                mx = cur;
            prev = cur;
        }
        printf("\n");
        snprintf(summary[s], sizeof summary[s],
                 "summary %s: changes %d final %d min %d max %d",
                 SCEN[s].name, ch, cur, mn, mx);
    }

    /* I: missed beats.  20 with a conversion a whole beat old, then 20
     * young. */
    {
        vr_autocut_t a;

        vr_autocut_reset(&a);
        printf("I:");
        for (i = 0; i < 40; i++) {
            cur = vr_autocut_missed(&a, i < 20 ? 70000u : 20000u, beat);
            printf(" %d", cur);
            if (i == 19)
                at20 = cur;
        }
        printf("\n");
        snprintf(summary_i, sizeof summary_i,
                 "summary I: final %d at20 %d", cur, at20);
    }

    for (s = 0; s < NSCEN; s++)
        printf("%s\n", summary[s]);
    printf("%s\n", summary_i);

    printf("autocut test pass\n");
    return 0;
}
