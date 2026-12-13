/*
 * draw_stubs.c - SDK symbols uvm2_draw.c expects from uvm2_config.c, for the
 * host draw check.  The view fit is never enabled by vracer, so these values
 * only satisfy the linker; uvm2_view_map() returns without using them.
 */
#include <stdint.h>

#include "uvm2_bus.h"
#include "uvm2_draw.h"

volatile int32_t uvm2_screen_aspect_q8 = 256;
volatile int32_t uvm2_screen_win_x = 15500;
volatile int32_t uvm2_screen_win_y = 15500;

/* uvm2_draw.c's neighbours that the bus layer normally provides. */
uvm2_stats_t uvm2_stats;
uint32_t uvm2_exec(const uint8_t *cmds, uint32_t count)
{
    (void)cmds;
    (void)count;
    return 0;
}
