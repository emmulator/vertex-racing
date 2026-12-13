/* ym_render: play a `vr_host --ym-log` YM2612 register stream through ymfm
 * and write a 44.1 kHz stereo 16-bit WAV (task 95).
 *
 *   ym_render [--rate HZ] [--only CH] LOG OUT.wav [FIRST_FRAME [NFRAMES]]
 *
 * --rate sets the output rate (default 44100).  --only CH (1-6) plays one
 * channel: key-on writes (0x28) for the other channels are sent with no
 * operators, and unless CH is 6 the DAC enable (0x2B) is written as 0.
 *
 * The log holds 5-byte records (u16 frame, u8 part, u8 reg, u8 data) but no
 * time inside a frame, so each frame's writes are spread evenly over that
 * frame's samples.  Writes before FIRST_FRAME are applied without output, so
 * the chip state at FIRST_FRAME is the game's.  NTSC timing: 896,040 master
 * clocks per frame, one YM sample per 1,008 (7 x 144) master clocks.
 *
 * GPL-3.0-or-later (this file); ymfm is BSD 3-Clause (engine/ymfm/LICENSE). */
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <vector>
#include "ymfm_opn.h"

static const double MASTER = 53693175.0;
static const double YM_RATE = MASTER / 1008.0;      /* 53,267 Hz */
static const double YM_PER_FRAME = 896040.0 / 1008.0;  /* 888.93 */
static int OUT_RATE = 44100;
static int g_only = 0;

static const double GAIN = 1.4; /* matches the GPGX recordings' RMS level */

struct rec_s { uint16_t frame; uint8_t part, reg, data; };
typedef rec_s rec;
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
        fprintf(stderr, "usage: ym_render [--rate HZ] [--only CH] LOG OUT.wav [FIRST_FRAME [NFRAMES]]\n");
        return 2;
    }
    long first = argc > 3 ? atol(argv[3]) : 0;
    long nframes = argc > 4 ? atol(argv[4]) : -1;

    FILE *in = fopen(argv[1], "rb");
    if (!in) { perror(argv[1]); return 1; }
    std::vector<rec> recs;
    uint8_t b[5];
    while (fread(b, 1, 5, in) == 5)
        recs.push_back({(uint16_t)(b[0] | (b[1] << 8)), b[2], b[3], b[4]});
    fclose(in);
    if (recs.empty()) { fprintf(stderr, "ym_render: empty log\n"); return 1; }
    long last = recs.back().frame;
    if (nframes < 0) nframes = last + 1 - first;

    ymfm::ymfm_interface intf;
    ymfm::ym2612 chip(intf);
    chip.reset();
    ymfm::ym2612::output_data od;

    std::vector<int16_t> pcm;   /* interleaved L R at OUT_RATE */
    double ym_pos = 0.0;        /* YM samples generated in output frames */
    double out_step = YM_RATE / OUT_RATE;
    double next_out = 0.0;
    int32_t prev[2] = {0, 0}, cur[2] = {0, 0};
    size_t r = 0;
    double frame_acc = 0.0;

    for (long fr = 0; fr < first + nframes; fr++) {
        size_t r0 = r;
        while (r < recs.size() && recs[r].frame == fr) r++;
        size_t nw = r - r0;
        bool out = fr >= first;
        frame_acc += YM_PER_FRAME;
        long ns = (long)frame_acc;
        frame_acc -= ns;
        size_t w = r0;
        for (long s = 0; s < ns; s++) {
            /* writes due by sample s of this frame */
            size_t due = r0 + (nw * (size_t)(s + 1) + ns - 1) / ns;
            if (s == ns - 1) due = r;
            for (; w < due && w < r; w++) {
                chip.write(recs[w].part ? 2 : 0, recs[w].reg);
                chip.write(recs[w].part ? 3 : 1, filt(&recs[w]));
            }
            chip.generate(&od);
            if (!out) continue;
            prev[0] = cur[0]; prev[1] = cur[1];
            cur[0] = od.data[0]; cur[1] = od.data[1];
            ym_pos += 1.0;
            while (next_out <= ym_pos - 1.0 + 1e-9) {
                double t = next_out - (ym_pos - 2.0);  /* 0..1 between prev and cur */
                for (int c = 0; c < 2; c++) {
                    double v = (prev[c] + (cur[c] - prev[c]) * t) * GAIN;
                    if (v > 32767) v = 32767;
                    if (v < -32768) v = -32768;
                    pcm.push_back((int16_t)v);
                }
                next_out += out_step;
            }
        }
        for (; w < r; w++) {
            chip.write(recs[w].part ? 2 : 0, recs[w].reg);
            chip.write(recs[w].part ? 3 : 1, filt(&recs[w]));
        }
    }

    FILE *o = fopen(argv[2], "wb");
    if (!o) { perror(argv[2]); return 1; }
    uint32_t bytes = (uint32_t)(pcm.size() * 2);
    fwrite("RIFF", 1, 4, o); put32(o, 36 + bytes); fwrite("WAVEfmt ", 1, 8, o);
    put32(o, 16); put16(o, 1); put16(o, 2); put32(o, OUT_RATE);
    put32(o, OUT_RATE * 4); put16(o, 4); put16(o, 16);
    fwrite("data", 1, 4, o); put32(o, bytes);
    for (int16_t v : pcm) put16(o, (uint16_t)v);
    if (fclose(o) != 0) { perror(argv[2]); return 1; }
    fprintf(stderr, "ym_render: %zu records, frames %ld..%ld, %.3f s\n",
            recs.size(), first, first + nframes - 1,
            pcm.size() / 2.0 / OUT_RATE);
    return 0;
}
