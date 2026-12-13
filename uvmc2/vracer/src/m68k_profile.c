/*
 * m68k_profile.c - the console-only profile counters (tasks 62 and 73).
 *
 * The counters are ordinary .bss in the profile builds only: a profile build
 * has its own CODE150.DAT/CODE300.DAT, so moving m68ki_cpu (the SDK's linker
 * sorts .bss by alignment and name) no longer breaks the default build's
 * cold code.  The old fixed .m68kprof section at 0x2007F580 sat inside the
 * SDK's VPy runtime RAM (0x2007C000-0x2007FFFF) and corrupted the race when
 * written, so it is gone.  The default build compiles neither block and its
 * .bss is unchanged.
 */
#include <stdint.h>

#include "hardware/structs/xip.h"

#include "md.h"
#include "xip_profile.h"

/* Task 64: per-phase XIP accesses and hits in the current stats window.  The
 * default build never updates them (xip_window_begin zeroes them); the
 * profile build does. */
#ifdef XIP_PROFILE
static uint32_t s_xip_phase_hit[XIP_PHASE_N];
static uint32_t s_xip_phase_acc[XIP_PHASE_N];
static uint32_t s_xip_enter_hit;
static uint32_t s_xip_enter_acc;
#endif

void xip_counter_read(uint32_t *hit, uint32_t *acc)
{
    *hit = xip_ctrl_hw->ctr_hit;
    *acc = xip_ctrl_hw->ctr_acc;
}

void xip_counter_clear(void)
{
    xip_ctrl_hw->ctr_hit = 0;
    xip_ctrl_hw->ctr_acc = 0;
}

void xip_window_begin(void)
{
#ifdef XIP_PROFILE
    unsigned i;
#endif

    xip_counter_clear();
#ifdef XIP_PROFILE
    for (i = 0; i < XIP_PHASE_N; i++) {
        s_xip_phase_hit[i] = 0;
        s_xip_phase_acc[i] = 0;
    }
    s_xip_enter_hit = 0;
    s_xip_enter_acc = 0;
#endif
}

void xip_window_get(xip_window_t *out)
{
    unsigned i;

    xip_counter_read(&out->hit, &out->acc);
    for (i = 0; i < XIP_PHASE_N; i++) {
#ifdef XIP_PROFILE
        out->phase_hit[i] = s_xip_phase_hit[i];
        out->phase_acc[i] = s_xip_phase_acc[i];
#else
        out->phase_hit[i] = 0;
        out->phase_acc[i] = 0;
#endif
    }
}

#ifdef XIP_PROFILE
void xip_phase_enter(int phase)
{
    (void)phase;
    xip_counter_read(&s_xip_enter_hit, &s_xip_enter_acc);
}

void xip_phase_exit(int phase)
{
    uint32_t hit, acc;

    if (phase < 0 || phase >= XIP_PHASE_N)
        return;
    xip_counter_read(&hit, &acc);
    s_xip_phase_hit[phase] += hit - s_xip_enter_hit;
    s_xip_phase_acc[phase] += acc - s_xip_enter_acc;
}
#endif

#ifdef M68K_PROFILE
/* Cumulative counters, read by md.c's hook and callbacks. */
uint64_t m68k_prof_instr;
uint32_t m68k_prof_cb_us;
uint32_t m68k_prof_cb[MD_CB_KINDS];

/* The last snapshot and the current one-second window. */
static uint64_t s_seen_instr;
static uint32_t s_seen_cb_us;
static uint32_t s_seen_cb[MD_CB_KINDS];
static uint64_t s_win_instr;
static uint32_t s_win_cb_us;
static uint32_t s_win_cb[MD_CB_KINDS];

void md_m68k_profile_init(void)
{
    unsigned i;

    m68k_prof_instr = 0;
    m68k_prof_cb_us = 0;
    s_seen_instr = 0;
    s_seen_cb_us = 0;
    s_win_instr = 0;
    s_win_cb_us = 0;
    for (i = 0; i < MD_CB_KINDS; i++) {
        m68k_prof_cb[i] = 0;
        s_seen_cb[i] = 0;
        s_win_cb[i] = 0;
    }
}

void md_m68k_profile_get(const md_t *m, md_m68k_profile_t *out)
{
    unsigned i;

    (void)m;
    out->instr = m68k_prof_instr;
    out->cb_us = m68k_prof_cb_us;
    for (i = 0; i < MD_CB_KINDS; i++)
        out->cb[i] = m68k_prof_cb[i];
}

void md_m68k_window_reset(const md_t *m)
{
    unsigned i;

    (void)m;
    s_seen_instr = m68k_prof_instr;
    s_seen_cb_us = m68k_prof_cb_us;
    for (i = 0; i < MD_CB_KINDS; i++)
        s_seen_cb[i] = m68k_prof_cb[i];
    s_win_instr = 0;
    s_win_cb_us = 0;
    for (i = 0; i < MD_CB_KINDS; i++)
        s_win_cb[i] = 0;
}

void md_m68k_window_account(const md_t *m)
{
    unsigned i;

    (void)m;
    s_win_instr += m68k_prof_instr - s_seen_instr;
    s_win_cb_us += m68k_prof_cb_us - s_seen_cb_us;
    s_seen_instr = m68k_prof_instr;
    s_seen_cb_us = m68k_prof_cb_us;
    for (i = 0; i < MD_CB_KINDS; i++) {
        s_win_cb[i] += m68k_prof_cb[i] - s_seen_cb[i];
        s_seen_cb[i] = m68k_prof_cb[i];
    }
}

void md_m68k_window_get(md_m68k_window_t *out)
{
    unsigned i;

    out->instr = s_win_instr;
    out->cb_us = s_win_cb_us;
    for (i = 0; i < MD_CB_KINDS; i++)
        out->cb[i] = s_win_cb[i];
}
#endif
