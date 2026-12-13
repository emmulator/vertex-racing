/* fm_render: play a `vr_host --ym-log` YM2612 register stream through the
 * cart's slim C engine (engine/fm/fm.c) and write a 16-bit mono WAV.
 *
 *   fm_render [--rate HZ] [--only CH] LOG OUT.wav [FIRST_FRAME [NFRAMES]]
 *
 * This is the same command line, log format, in-frame write spreading and
 * gain as tools/ym/ym_render.cpp, so the two tools can be compared sample
 * for sample.  The log holds 5-byte records (u16 frame, u8 part, u8 reg,
 * u8 data) but no time inside a frame, so each frame's writes are spread
 * evenly over that frame's chip samples.  Writes before FIRST_FRAME are
 * applied without output, so the chip state at FIRST_FRAME is the game's.
 * NTSC timing: 896,040 master clocks per frame, one YM sample per 1,008
 * (7 x 144) master clocks.
 *
 * GPL-3.0-or-later (this file); the FM core in engine/fm/fm.c is ported
 * from ymfm (BSD 3-Clause, see its header). */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "fm.h"

static const double MASTER = 53693175.0;
static const double YM_RATE = MASTER / 1008.0;          /* 53,267 Hz */
static const double YM_PER_FRAME = 896040.0 / 1008.0;   /* 888.93 */
static int OUT_RATE = 44100;
static int g_only = 0;

static const double GAIN = 1.4; /* matches the GPGX recordings' RMS level */

struct rec_s { uint16_t frame; uint8_t part, reg, data; };
typedef struct rec_s rec;

static uint8_t filt(const rec *r)
{
    if (!g_only || r->part) return r->data;
    if (r->reg == 0x28) {
        int ch = (r->data & 4) ? (r->data & 3) + 4 : (r->data & 3) + 1;
        return ch == g_only ? r->data : (uint8_t)(r->data & 0x0F);
    }
    if (r->reg == 0x2B && g_only != 6) return 0;
    return r->data;
}

static void put16(FILE *f, uint16_t v) { fputc(v & 255, f); fputc(v >> 8, f); }
static void put32(FILE *f, uint32_t v) { put16(f, v & 0xFFFF); put16(f, v >> 16); }

int main(int argc, char **argv)
{
    while (argc > 2 && argv[1][0] == '-' && argv[1][1] == '-') {
        if (!strcmp(argv[1], "--rate")) OUT_RATE = atoi(argv[2]);
        else if (!strcmp(argv[1], "--only")) g_only = atoi(argv[2]);
        else break;
        argv += 2; argc -= 2;
    }
    if (argc < 3 || OUT_RATE < 8000 || OUT_RATE > 96000 || g_only < 0 || g_only > 6) {
        fprintf(stderr, "usage: fm_render [--rate HZ] [--only CH] LOG OUT.wav [FIRST_FRAME [NFRAMES]]\n");
        return 2;
    }
    long first = argc > 3 ? atol(argv[3]) : 0;
    long nframes = argc > 4 ? atol(argv[4]) : -1;

    FILE *in = fopen(argv[1], "rb");
    if (!in) { perror(argv[1]); return 1; }
    rec *recs = NULL;
    size_t nrec = 0, cap = 0;
    uint8_t b[5];
    while (fread(b, 1, 5, in) == 5) {
        if (nrec == cap) {
            size_t ncap = cap ? cap * 2 : 4096;
            rec *n = realloc(recs, ncap * sizeof(*n));
            if (!n) { fprintf(stderr, "fm_render: out of memory\n"); free(recs); fclose(in); return 1; }
            recs = n; cap = ncap;
        }
        recs[nrec].frame = (uint16_t)(b[0] | (b[1] << 8));
        recs[nrec].part = b[2];
        recs[nrec].reg = b[3];
        recs[nrec].data = b[4];
        nrec++;
    }
    fclose(in);
    if (nrec == 0) { fprintf(stderr, "fm_render: empty log\n"); free(recs); return 1; }
    long last = recs[nrec - 1].frame;
    if (nframes < 0) nframes = last + 1 - first;

    fm_t f;
    fm_init(&f, (uint32_t)OUT_RATE);

    size_t pcm_cap = (size_t)((double)nframes * YM_PER_FRAME / YM_RATE * OUT_RATE + 64.0);
    int16_t *pcm = malloc(pcm_cap * sizeof(*pcm));
    if (!pcm) { fprintf(stderr, "fm_render: out of memory\n"); free(recs); return 1; }
    size_t npcm = 0;

    /* Q24 chip-sample step; the Q15 interpolation fraction keeps the
     * multiply inside 32 bits, and the filter delay is compensated by
     * starting the output phase one delay later. */
    uint32_t step = (uint32_t)(((uint64_t)53693175 << 24) /
                               ((uint64_t)1008 * OUT_RATE));
    int out_started = 0;
    size_t r = 0;
    double frame_acc = 0.0;

    for (long fr = 0; fr < first + nframes; fr++) {
        size_t r0 = r;
        while (r < nrec && recs[r].frame == fr) r++;
        size_t nw = r - r0;
        int out = fr >= first;
        if (out && !out_started) {
            f.frac = (uint32_t)(FM_FIR_DELAY + 1) << 24;
            f.prev = f.cur = 0;
            out_started = 1;
        }
        frame_acc += YM_PER_FRAME;
        long ns = (long)frame_acc;
        frame_acc -= ns;
        size_t w = r0;
        for (long s = 0; s < ns; s++) {
            /* writes due by chip sample s of this frame */
            size_t due = r0 + (nw * (size_t)(s + 1) + ns - 1) / ns;
            if (s == ns - 1) due = r;
            for (; w < due && w < r; w++)
                fm_write(&f, recs[w].part, recs[w].reg, filt(&recs[w]));
            int16_t y = fm_filter(&f, fm_step(&f));
            if (!out) continue;
            f.prev = f.cur;
            f.cur = y;
            while (f.frac < (1u << 24) && npcm < pcm_cap) {
                int32_t d = (int32_t)f.cur - (int32_t)f.prev;
                int32_t t = (int32_t)(f.frac >> 9);
                int32_t v = (int32_t)f.prev + ((d * t) >> 15);
                double gv = v * GAIN;
                if (gv > 32767) gv = 32767;
                if (gv < -32768) gv = -32768;
                pcm[npcm++] = (int16_t)gv;
                f.frac += step;
            }
            f.frac -= (1u << 24);
        }
        for (; w < r; w++)
            fm_write(&f, recs[w].part, recs[w].reg, filt(&recs[w]));
    }

    FILE *o = fopen(argv[2], "wb");
    if (!o) { perror(argv[2]); free(pcm); free(recs); return 1; }
    uint32_t bytes = (uint32_t)(npcm * 2);
    fwrite("RIFF", 1, 4, o); put32(o, 36 + bytes); fwrite("WAVEfmt ", 1, 8, o);
    put32(o, 16); put16(o, 1); put16(o, 1); put32(o, OUT_RATE);
    put32(o, OUT_RATE * 2); put16(o, 2); put16(o, 16);
    fwrite("data", 1, 4, o); put32(o, bytes);
    for (size_t i = 0; i < npcm; i++) put16(o, (uint16_t)pcm[i]);
    if (fclose(o) != 0) { perror(argv[2]); free(pcm); free(recs); return 1; }
    fprintf(stderr, "fm_render: %zu records, frames %ld..%ld, %.3f s\n",
            nrec, first, first + nframes - 1,
            npcm / (double)OUT_RATE);
    free(pcm);
    free(recs);
    return 0;
}
