/*
 * fm_state_test - round-trip the cart's fm_t through its saved byte stream.
 *
 *   fm_state_test LOG
 *
 * LOG is a `vr_host --ym-log` stream (5-byte records: u16 frame, u8 part,
 * u8 reg, u8 data).  The race frames 1820..2419 are rendered at 32 kHz in two
 * halves: frames 1820..2119, then frames 2120..2419.  After the first half
 * the fm_t is saved; the engine is then re-initialised and fm_load()ed from
 * that save, and the second half is rendered again.  The two second halves
 * must match sample for sample.
 *
 * The in-frame write spreading, chip sample count and resampler are the same
 * as fm_render.c (and the console's sound_frame_end): a frame's writes are
 * spread evenly over its chip samples, and the Q24 output phase produces
 * samples at OUT_RATE.  Frames before 1820 are applied without output so the
 * chip state at the race start is the game's.
 *
 * GPL-3.0-or-later (this file); engine/fm/fm.c carries its own notice.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fm.h"

#define OUT_RATE 32000u
#define RACE_FIRST 1820L
#define RACE_MID   2120L
#define RACE_LAST  2420L

static const double YM_PER_FRAME = 896040.0 / 1008.0;

typedef struct {
    uint16_t frame;
    uint8_t part, reg, data;
} rec_t;

/* Render frames [f0, f1) with the writes spread over their chip samples.
 * *acc is the frame's chip-sample accumulator (kept across calls so the
 * second half sees exactly the first half's per-frame sample counts).  When
 * out is nonzero and pcm is non-NULL, samples are stored; *npcm is advanced
 * either way.  When reset is nonzero the resampler phase starts fresh. */
static size_t run_frames(fm_t *f, const rec_t *recs, size_t nrec,
                         long f0, long f1, int out, int reset,
                         double *acc, int16_t *pcm, size_t cap,
                         size_t *npcm)
{
    uint32_t step = (uint32_t)(((uint64_t)53693175 << 24) /
                               ((uint64_t)1008 * OUT_RATE));
    size_t r = 0;
    int started = 0;
    long fr;

    while (r < nrec && recs[r].frame < (uint16_t)f0)
        r++;
    for (fr = f0; fr < f1; fr++) {
        size_t r0 = r;
        size_t nw;
        size_t w;
        long ns;
        long s;

        while (r < nrec && recs[r].frame == (uint16_t)fr)
            r++;
        nw = r - r0;
        if (out && !started) {
            if (reset) {
                f->frac = (uint32_t)(FM_FIR_DELAY + 1) << 24;
                f->prev = f->cur = 0;
            }
            started = 1;
        }
        *acc += YM_PER_FRAME;
        ns = (long)*acc;
        *acc -= (double)ns;
        w = r0;
        for (s = 0; s < ns; s++) {
            size_t due = r0 + (nw * (size_t)(s + 1) + (size_t)ns - 1) /
                              (size_t)ns;

            if (s == ns - 1)
                due = r;
            for (; w < due && w < r; w++)
                fm_write(f, recs[w].part, recs[w].reg, recs[w].data);
            {
                int16_t y = fm_filter(f, fm_step(f));

                if (!out)
                    continue;
                f->prev = f->cur;
                f->cur = y;
                while (f->frac < (1u << 24)) {
                    if (pcm && *npcm < cap) {
                        int32_t d = (int32_t)f->cur - (int32_t)f->prev;
                        int32_t t = (int32_t)(f->frac >> 9);
                        int32_t v = (int32_t)f->prev + ((d * t) >> 15);

                        pcm[*npcm] = (int16_t)v;
                    }
                    (*npcm)++;
                    f->frac += step;
                }
                f->frac -= (1u << 24);
            }
        }
        for (; w < r; w++)
            fm_write(f, recs[w].part, recs[w].reg, recs[w].data);
    }
    return *npcm;
}

int main(int argc, char **argv)
{
    FILE *in;
    rec_t *recs = NULL;
    size_t nrec = 0;
    size_t cap = 0;
    uint8_t b[5];
    fm_t f;
    uint8_t *saved;
    uint32_t sn;
    int16_t *second_first = NULL;
    int16_t *second_again = NULL;
    size_t cap_pcm = 200000u;
    size_t dummy = 0;
    size_t n_b1 = 0;
    size_t n_b2 = 0;
    double acc;
    double acc_at_mid;
    int ok = 0;

    if (argc != 2) {
        fprintf(stderr, "usage: fm_state_test LOG\n");
        return 2;
    }
    in = fopen(argv[1], "rb");
    if (!in) {
        perror(argv[1]);
        return 1;
    }
    while (fread(b, 1, sizeof(b), in) == sizeof(b)) {
        if (nrec == cap) {
            size_t ncap = cap ? cap * 2u : 4096u;
            rec_t *n = realloc(recs, ncap * sizeof(*n));

            if (!n) {
                fprintf(stderr, "fm_state_test: out of memory\n");
                free(recs);
                fclose(in);
                return 1;
            }
            recs = n;
            cap = ncap;
        }
        recs[nrec].frame = (uint16_t)((uint16_t)b[0] | ((uint16_t)b[1] << 8));
        recs[nrec].part = b[2];
        recs[nrec].reg = b[3];
        recs[nrec].data = b[4];
        nrec++;
    }
    fclose(in);
    if (nrec == 0) {
        fprintf(stderr, "fm_state_test: empty log\n");
        free(recs);
        return 1;
    }

    sn = fm_state_bytes();
    saved = malloc(sn);
    second_first = malloc(cap_pcm * sizeof(*second_first));
    second_again = malloc(cap_pcm * sizeof(*second_again));
    if (!saved || !second_first || !second_again) {
        fprintf(stderr, "fm_state_test: out of memory\n");
        free(saved);
        free(second_first);
        free(second_again);
        free(recs);
        return 1;
    }

    /* First run: boot state, then the first half (saved), then the second
     * half's samples.  The first half's samples are discarded. */
    fm_init(&f, OUT_RATE);
    acc = 0.0;
    (void)run_frames(&f, recs, nrec, 0, RACE_FIRST, 0, 0, &acc,
                     NULL, 0, &dummy);
    dummy = 0;
    (void)run_frames(&f, recs, nrec, RACE_FIRST, RACE_MID, 1, 1, &acc,
                     NULL, 0, &dummy);
    fm_save(&f, saved);
    acc_at_mid = acc;
    (void)run_frames(&f, recs, nrec, RACE_MID, RACE_LAST, 1, 0, &acc,
                     second_first, cap_pcm, &n_b1);

    /* Second run: reload the save and render only the second half. */
    fm_init(&f, OUT_RATE);
    if (fm_load(&f, saved, sn) != 0) {
        fprintf(stderr, "fm_state_test: fm_load failed\n");
        goto done;
    }
    acc = acc_at_mid;
    (void)run_frames(&f, recs, nrec, RACE_MID, RACE_LAST, 1, 0, &acc,
                     second_again, cap_pcm, &n_b2);

    if (n_b1 != n_b2) {
        fprintf(stderr, "fm_state_test: second half lengths differ (%zu/%zu)\n",
                n_b1, n_b2);
        goto done;
    }
    if (n_b1 == 0) {
        fprintf(stderr, "fm_state_test: no samples in the second half\n");
        goto done;
    }
    if (memcmp(second_first, second_again,
               n_b1 * sizeof(*second_first)) != 0) {
        fprintf(stderr, "fm_state_test: second halves differ\n");
        goto done;
    }
    ok = 1;

done:
    free(saved);
    free(second_first);
    free(second_again);
    free(recs);
    if (!ok)
        return 1;
    printf("fm state round trip identical (%zu samples)\n", n_b1);
    return 0;
}
