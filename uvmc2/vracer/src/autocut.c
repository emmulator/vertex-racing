/*
 * autocut.c - the console build's auto-cut rule.
 *
 * Task 105 moved the steps here from main.c so the PC test can run the same
 * rule; task 107 made the down side steadier.  The up step grows with the
 * list's overshoot and is applied at once, rounded up to the ladder.  The
 * down side accumulates headroom (3 per far-below-threshold picture, 1 per
 * just-below one) and only takes one ladder step when it reaches `need`.
 * A late picture or a missed beat only moves the cut when the converter, not
 * core 0, was what made it late.
 */
#include "autocut.h"

/* The list cost the cut aims for; the up step grows with the overshoot. */
#define VR_AUTOCUT_TARGET 20000u
/* Below this a cheap picture earns 3 headroom instead of 1. */
#define VR_AUTOCUT_FAR 16000u

/* The cut only ever takes one of these values. */
static const uint8_t s_ladder[] = {0, 2, 4, 6, 8, 12, 16, 24, 32, 48, 64};
#define LADDER_N ((int)(sizeof s_ladder / sizeof s_ladder[0]))

static int cut_up(int c, uint32_t cost)
{
    int step = c / 4;

    if (cost > VR_AUTOCUT_TARGET) {
        int p = (int)(((uint32_t)c * (cost - VR_AUTOCUT_TARGET) * 5u) /
                      (2u * VR_AUTOCUT_TARGET));
        /* At a low cut the cost changes fastest per px^2, and a fraction
         * of a small cut is too small a step: also step at least the same
         * proportion of 16 px^2. */
        int q = (int)((16u * (cost - VR_AUTOCUT_TARGET) * 5u) /
                      (2u * VR_AUTOCUT_TARGET));

        if (p > step)
            step = p;
        if (q > step)
            step = q;
    }
    if (step < 2)
        step = 2;
    c += step;
    if (c > VR_AUTOCUT_MAX)
        c = VR_AUTOCUT_MAX;
    return c;
}

/* The lowest ladder value at or above c. */
static int ladder_up(int c)
{
    int i;

    for (i = 0; i < LADDER_N; i++) {
        if (s_ladder[i] >= c)
            return s_ladder[i];
    }
    return s_ladder[LADDER_N - 1];
}

/* The next ladder value below c (only called with c > 0). */
static int ladder_down(int c)
{
    int i, r = s_ladder[0];

    for (i = 0; i < LADDER_N; i++) {
        if (s_ladder[i] < c)
            r = s_ladder[i];
    }
    return r;
}

/* Raise at once: the old up step, rounded up to the ladder.  A lower step
 * that comes soon after an up step doubles what the next lower step needs. */
static void up_step(vr_autocut_t *a, uint32_t cost)
{
    int c = cut_up(a->cut, cost);

    a->cut = ladder_up(c);
    if (a->since_down <= 4)
        a->need = a->need * 2 > 64 ? 64 : a->need * 2;
    a->low = 0;
    a->since_down = 255;
}

void vr_autocut_reset(vr_autocut_t *a)
{
    a->cut = VR_AUTOCUT_START;
    a->low = 0;
    a->need = 8;
    a->since_down = 255;
}

int vr_autocut_picture(vr_autocut_t *a, uint32_t cost, int on_beat,
                       uint32_t conv_us, uint32_t beat_us)
{
    if (a->since_down < 255)
        a->since_down++;
    if (a->since_down == 16)
        a->need = 8;

    if (cost > VR_AUTOCUT_HI) {
        up_step(a, cost);
    } else if (cost < VR_AUTOCUT_LO &&
               (on_beat ||
                conv_us <= (uint32_t)((3u * (uint64_t)beat_us) / 4u))) {
        /* A late picture may still earn more detail when its own conversion
         * was not what made it late: core 0 delivered the scene late. */
        a->low += cost < VR_AUTOCUT_FAR ? 3 : 1;
        if (a->low >= a->need && a->cut > 0) {
            a->cut = ladder_down(a->cut);
            a->low = 0;
            a->since_down = 0;
        }
    } else {
        a->low = 0;
    }
    return a->cut;
}

int vr_autocut_missed(vr_autocut_t *a, uint32_t conv_elapsed_us,
                      uint32_t beat_us)
{
    /* Only a conversion that has already run for a whole beat is late
     * because of the converter; one that started late leaves the cut
     * alone. */
    if (conv_elapsed_us >= beat_us)
        up_step(a, 0u);
    return a->cut;
}
