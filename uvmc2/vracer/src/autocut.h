/*
 * autocut.h - the console build's auto-cut rule, in plain C.
 *
 * The cutoff (px^2) follows the cost of the command list a picture draws and
 * whether that picture's scene was late because of core 0 or because of the
 * converter.  The rule raises at once but lowers only after sustained
 * headroom, and only along a short ladder of values.  There are no SDK
 * includes here, so the rule also builds on the PC and is checked by
 * tools/engine/autocut_test.c.
 */
#ifndef VR_AUTOCUT_H
#define VR_AUTOCUT_H

#include <stdint.h>

/* Task 85: auto-cut bounds, px^2, and the list costs that move it. */
#define VR_AUTOCUT_START 16
#define VR_AUTOCUT_MIN 0
#define VR_AUTOCUT_MAX 64
/* The defaults suit a 60 Hz pass (25,000 bus cycles); a 50 Hz build has
 * 30,000 and may pass larger ones (VR_AUTOCUT_HI=25200 VR_AUTOCUT_LO=22800). */
#ifndef VR_AUTOCUT_HI
#define VR_AUTOCUT_HI 21000u
#endif
#ifndef VR_AUTOCUT_LO
#define VR_AUTOCUT_LO 19000u
#endif

/* Task 107: the state behind the cut.  `low` is the sustained headroom that
 * the cut has earned, `need` how much it takes to lower, and `since_down` the
 * pictures since the last lower step (255 means none). */
typedef struct { int cut; int low; int need; int since_down; } vr_autocut_t;

/* Start a race at cut 16, low 0, need 8, since_down 255. */
void vr_autocut_reset(vr_autocut_t *a);

/* After a picture with list cost `cost` is drawn, return the new cut.
 * `conv_us` is how long that picture's conversion took, `beat_us` the beat
 * period (VR_BEAT x the display period), and `on_beat` says whether the
 * picture was drawn on its beat. */
int vr_autocut_picture(vr_autocut_t *a, uint32_t cost, int on_beat,
                       uint32_t conv_us, uint32_t beat_us);

/* A beat found core 1 still converting, `conv_elapsed_us` after that
 * conversion began.  Return the new cut. */
int vr_autocut_missed(vr_autocut_t *a, uint32_t conv_elapsed_us,
                      uint32_t beat_us);

#endif /* VR_AUTOCUT_H */
