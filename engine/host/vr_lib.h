/*
 * vr_lib.h - a small C API of the host engine for a front end.
 *
 * The engine runs the user's Virtua Racing ROM (68000 with Musashi, the SVP
 * on our own interpreter) and turns the newest geometry scene into a VRS1
 * block with engine/vector.  Nothing here opens a window, allocates per frame
 * or calls the OS; the front end does that.
 *
 * Usage: vr_open(rom, manual); while (vr_autostart_step()) show the boot
 * progress; then per 60 Hz frame vr_frame(pad), vr_strokes(...) and vr_hud(...).
 */
#ifndef VR_LIB_H
#define VR_LIB_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Load ROM_PATH and reset the machine.  0 = ok, nonzero = error.  With
 * MANUAL_GEARBOX nonzero the auto-start holds pad A at the course-select
 * confirmation, which selects the game's manual transmission. */
int vr_open(const char *rom_path, int manual_gearbox);

/* Run one frame of tools/svp/race.py's start_race() schedule.  Returns 1
 * while the boot/menu schedule runs and 0 on the frame after it ends, when the
 * race is on.  Call repeatedly; later calls after 0 return 0. */
int vr_autostart_step(void);

/* One emulated 60 Hz frame with MD_* pad bits from md.h.  No pad delay. */
void vr_frame(uint8_t md_pad);

/* VRS1 block of the newest completed race scene, converted at CUTOFF_PX2
 * (0/4/16/64).  Copies at most OUT_MAX bytes to OUT and returns the block
 * length, or 0 when no scene has completed or the block does not fit. */
uint32_t vr_strokes(uint8_t cutoff_px2, uint8_t *out, uint32_t out_max);

/* Scenes completed since the race started. */
uint32_t vr_scene_count(void);

/* HUD values from work RAM.  SPEED is km/h, POSITION and TIME are the
 * displayed integers, GEAR is 1..7 in manual and 0 for automatic/unknown. */
void vr_hud(uint16_t *speed, uint8_t *position, uint8_t *time, uint8_t *gear);

/* Ask for the rasterizer and blitter to be skipped from the race start on
 * (the menu still runs the full SVP).  Call before the first vr_frame. */
void vr_set_skip(int skip);

/* Race-start state file (engine/genesis/md_state.c).  vr_save_state() writes
 * the machine as it is (the front end calls it at the race start);
 * vr_load_state() restores a machine saved from the same ROM, makes the race
 * live and makes vr_autostart_step() return 0.  0 = ok, nonzero = error
 * (-1 wrong magic/version/size or I/O, -2 another ROM).  Call after vr_open. */
int vr_save_state(const char *path);
int vr_load_state(const char *path);

/* Release the ROM and reset the API state. */
void vr_close(void);

#ifdef __cplusplus
}
#endif

#endif /* VR_LIB_H */
