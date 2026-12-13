/*
 * xip_profile.h - the RP2350 XIP cache counters for the console build
 * (task 64).
 *
 * A window is one stats period.  stats_reset() clears XIP_CTR_HIT and
 * XIP_CTR_ACC, stats_log() reads them; the default build only does that.
 * -DXIP_PROFILE=1 adds the phase hooks: md.c brackets m68k_execute and
 * svp_dsp_run, main.c brackets vec_convert, and the difference from the
 * window total is "else".  The counters are global to the XIP block, and
 * XIP_CTR_ACC includes noncacheable accesses (the uncached PSRAM alias), so
 * a phase's hit percentage is a lower bound on its cached-read hit rate.
 */
#ifndef VRACER_XIP_PROFILE_H
#define VRACER_XIP_PROFILE_H

#include <stdint.h>

#define XIP_PHASE_M68K 0
#define XIP_PHASE_SVP  1
#define XIP_PHASE_VEC  2
#define XIP_PHASE_N    3

typedef struct {
    uint32_t hit;                    /* XIP_CTR_HIT since the window began */
    uint32_t acc;                    /* XIP_CTR_ACC since the window began */
    uint32_t phase_hit[XIP_PHASE_N]; /* per-phase deltas, profile build only */
    uint32_t phase_acc[XIP_PHASE_N];
} xip_window_t;

void xip_window_begin(void);
void xip_window_get(xip_window_t *out);
void xip_counter_read(uint32_t *hit, uint32_t *acc);
void xip_counter_clear(void);

#ifdef XIP_PROFILE
void xip_phase_enter(int phase);
void xip_phase_exit(int phase);
#endif

#endif /* VRACER_XIP_PROFILE_H */
