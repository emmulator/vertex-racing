/*
 * draw_block.h - the vracer drawing path.
 *
 * The converter's VRS1 block, the HUD and the status text all go through these
 * three calls.  The normal build emits into the SDK's command list directly;
 * -DDRAW_VIA_VPY keeps the old per-segment v_directDraw32-equivalent path for
 * host/draw_check.c.
 */
#ifndef VRACER_DRAW_BLOCK_H
#define VRACER_DRAW_BLOCK_H

#include <stdint.h>

/* The course map (main.c, map_update): the course's outline, one point per
 * segment of the lap, read once from the game's own table, and where the 16
 * cars are now.  Both in map units: screen units from the map's centre
 * (screen units are square, so one scale serves both axes).
 * Core 0 writes it and core 1 reads it without a lock: the outline is written
 * once a course and the cars are bytes, so a torn read moves one point for
 * one picture. */
#define VR_MAP_SEGS 256
#define VR_MAP_CARS 16
#define VR_MAP_NO_CAR (-128)   /* car[i][0]: nothing to draw */
typedef struct {
    int8_t seg[VR_MAP_SEGS][2];      /* x, y of each segment */
    uint16_t nseg;                   /* segments in the lap; 0: no outline */
    int8_t car[VR_MAP_CARS][2];      /* x, y; car 0 is the player */
    uint8_t ncars;                   /* 0: no map to draw */
    uint32_t line;                   /* the table the outline came from */
    int16_t cx, cz;                  /* world centre of the outline */
    uint16_t k;                      /* map units per world unit, << 16 */
} vr_map_t;

void draw_dark(void);
void draw_text_centered(const char *s, int y, int size);
/* The same, centred on x = cx. */
void draw_text_cx(const char *s, int cx, int y, int size);
/* The same, from x on: for columns. */
void draw_text_left(const char *s, int x, int y, int size);
/* A closed outline of n points (x, y pairs in screen units) moved by ox, oy;
 * bright 0 is the usual brightness. */
void draw_path(const int8_t *pts, int n, int ox, int oy, int bright);
/* A rectangle's outline. */
void draw_rect(int x0, int y0, int x1, int y1, int bright);
void draw_hud(uint16_t speed, uint8_t pos, uint8_t time, int manual,
              uint8_t gearbox, uint8_t gear, uint8_t cut, uint16_t rpm,
              const vr_map_t *map, int level);
void draw_block(const uint8_t *block, uint32_t len);

#endif /* VRACER_DRAW_BLOCK_H */
