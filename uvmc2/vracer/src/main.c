/*
 * vracer - Virtua Racing's 68000 and SVP running live on the UVMC2.
 *
 * This is the console front end of engine/: the user's own vertex-racing/VR.MD is
 * read from the card into PSRAM, the race is auto-started with race.py's
 * schedule, and each emulated frame runs the game's own 68000 (Musashi) and
 * SVP (engine/svp).  A completed geometry scene is converted with
 * engine/vector's vec_convert and the newest one is drawn every refresh.
 *
 * First build: correctness, not speed.  The emulated game advances one NTSC
 * frame per display refresh, so a frame that takes longer than the display
 * period (1/50 s at 50 Hz, 1/60 s at 60 Hz) runs in slow motion; the VRCORE
 * line reports what the console actually does.
 *
 * Memory: all code is in SRAM.  PSRAM holds the ROM (big-endian bytes and a
 * host-order word image), the 64K-word SVP DRAM, and Musashi's dispatch and
 * cycle tables (see the Makefile).  The optimizer is core 1, which owns the
 * bus; this core only builds command lists.
 */
#include <stddef.h>
#include <stdint.h>

#include "vpy.h"
#include "uvm2_bus.h"
#include "uvm2_draw.h"
#include "uvm2_config.h"
#include "uvm2_led.h"
#include "uvm2_sd.h"
#include "uvm2_psram.h"
#include "hardware/flash.h"
#include "hardware/structs/qmi.h"
#include "hardware/xip_cache.h"

#include "md.h"
#include "m68k.h"
#include "vector/vec.h"
#include "version.h"
#include "draw_block.h"
#include "autocut.h"
#include "xip_profile.h"
#ifdef SVP_XLAT
#include "svp_xlat.h"
#endif

#ifndef UVM2_SYS_MHZ
#define UVM2_SYS_MHZ 150
#endif

#ifndef VR_SKIP
#define VR_SKIP 1
#endif

/* Task 100: live Genesis sound on core 0.  Off by default; the Makefile's
 * snd300 target builds with VR_SOUND=1. */
#ifndef VR_SOUND
#define VR_SOUND 0
#endif

#if VR_SOUND
#include "uvm2_jack.h"
#include "fm.h"
#include "zsnd.h"
#endif

/* Task 77: the two-core pipeline.  1 (the default) moves the vector
 * conversion and the drawing to core 1; 0 keeps today's single-core path,
 * for bisecting on the console.  The Makefile defines this. */
#ifndef VR_DUAL
#define VR_DUAL 0
#endif

/* Task 81: one new picture every VR_BEAT display passes (one pass is 20 ms at
 * 50 Hz, 16.7 ms at 60 Hz).  The Makefile defaults it to 4 at 300 MHz (4
 * passes at 60 Hz = 66.7 ms, 15 pictures/s, 60 emulated frames/s) and 6 at
 * 150 MHz (120 ms); VR_BEAT=N overrides both. */
#ifndef VR_BEAT
#define VR_BEAT 6
#endif
#if VR_BEAT < 1
#undef VR_BEAT
#define VR_BEAT 1
#endif
/* Task 105: one beat's wall time, for the auto-cut rule. */
#define VR_BEAT_US ((uint32_t)VR_BEAT * (1000000u / UVM2_HZ))

/* Task 85: automatic detail.  VR_CUT_START=-1 (the Makefile's `auto`) starts
 * a race in auto; VR_CUT_START=N starts at fixed N px^2.  Buttons 3+4 cycle
 * auto/0/4/16/32/64 from there.  In auto core 1 owns g_auto_cut, in 0..64
 * px^2, starting at 16, and moves it from each picture's list cost. */
#ifndef VR_CUT_START
#define VR_CUT_START (-1)
#endif
#define VR_CUT_START_INDEX \
    ((VR_CUT_START) < 0 ? 0 : (VR_CUT_START) == 0 ? 1 : \
     (VR_CUT_START) == 4 ? 2 : (VR_CUT_START) == 16 ? 3 : \
     (VR_CUT_START) == 32 ? 4 : (VR_CUT_START) == 64 ? 5 : 0)

/* Task 85: auto-cut bounds, px^2, and the list costs that move it (in
 * autocut.h).  A 60 Hz pass leaves 22,000 bus cycles after the worker's
 * filler margin. */
#define VR_CUT_AUTO 0

/* Task 81: the longest a worker call may spend converting, in microseconds.
 * The SDK calls the worker after starting the current list's stream and waits
 * for that stream before the pacer closes the pass, so a call that outlasts
 * the list makes the pass overrun.  A margin below the list's own duration is
 * subtracted from this budget. */
/* Task 82: VR_FREE=1 lets core 0 run as fast as it can instead of waiting
 * for the beat, to measure its unthrottled speed (emu_fps); scenes core 1
 * has no slot for are dropped (pace skip=).  A measuring build only. */
#ifndef VR_FREE
#define VR_FREE 0
#endif

/* Task 83: VR_C0PROF=1 adds one VRCORE c0 line per stats window, splitting
 * core 0's time between the top of one race frame and the top of the next.
 * A measuring build only; the default build compiles none of it. */
#ifndef VR_SCORE_TEST
#define VR_SCORE_TEST 0   /* 1: a test build for the name entry (Makefile) */
#endif
#ifndef VR_C0PROF
#define VR_C0PROF 0
#endif

#ifndef VR_WORKER_BUDGET_US
#define VR_WORKER_BUDGET_US 15000u
#endif
#define VR_WORKER_MARGIN_US 2000u

/* Task 79: the pacing log, off by default.  With VR_PACE_LOG=1 core 0 stamps
 * every scene it hands to core 1 and core 1 records when the list with it is
 * taken, published and first replayed; stats_log() then prints one VRCORE
 * pace line per window.  The default build compiles none of it. */
#ifndef VR_PACE_LOG
#define VR_PACE_LOG 0
#endif

/* Task 77: with the conversion and drawing on core 1, core 0 would otherwise
 * free-run the race at 90+ emulated frames/s at 300 MHz and reach TIME UP
 * before a 60 s run has shown the race.  At 50 Hz, cap it at one frame per
 * 16,667 us (60 frames/s, the NTSC Genesis rate).  Both builds now run at
 * 60 Hz, where the beat already paces core 0 to exactly 60 frames/s, so this
 * spin is compiled only when UVM2_HZ < 60. */
#ifndef VR_FRAME_MIN_US
#define VR_FRAME_MIN_US 16667u
#endif

/* Task 58: test hook for the start-up ROM check.  Off by default; a build
 * with VR_ROMCHECK_FAULT=1 corrupts one PSRAM byte after the card read, and
 * VR_ROMCHECK_FAULT=2 flips one byte after a few seconds of race so that the
 * running check (task 59) must see it. */
#ifndef VR_ROMCHECK_FAULT
#define VR_ROMCHECK_FAULT 0
#endif

/* Task 59: the SDK's PSRAM init leaves MIN_DESELECT and RXDELAY in system
 * clock cycles, so at 300 MHz they are half the nanoseconds they are at
 * 150 MHz.  Off by default: qmi_retime() scales both by UVM2_SYS_MHZ / 150.
 * VR_QMI_SDK=1 leaves the SDK's register untouched, to compare the two. */
#ifndef VR_QMI_SDK
#define VR_QMI_SDK 0
#endif

/* How long one loop() pass spends emulating race frames (us).  The pass
 * publishes one display list and then runs frames while core 1 redraws it;
 * several emulated frames share one SDK list build.  At least one frame
 * always runs; the boot keeps one frame per pass. */
#ifndef VR_EMU_BUDGET_US
#define VR_EMU_BUDGET_US 40000u
#endif

/* The game's folder on the card: the ROM, the code file and everything the
 * game writes.  It has the program's name. */
#define VR_DIR      "vertex-racing/"
#define VR_DIR_LEN  (sizeof(VR_DIR) - 1u)
#define VR_ROM_PATH VR_DIR "VR.MD"
#define VR_NO_ROM   "NO VERTEX-RACING/VR.MD"
#define VR_ROM_BYTES (2u * 1024u * 1024u)
#define ROM_CHUNK    4096u
#define ROM_BLOCK    65536u
#define ROM_BLOCKS   (VR_ROM_BYTES / ROM_BLOCK)   /* 32 */
#define ROM_CHUNKS   (VR_ROM_BYTES / ROM_CHUNK)   /* 512 */

/* PSRAM map, in bytes from the XIP windows.  Uncached (0x15000000) is used
 * for everything written after boot; read-only data is read through the
 * cached window after flash_flush_cache().  All of it stays below the USB
 * monitor's 0x117C0000 window. */
#define PSRAM_CACHED   0x11000000u
#define PSRAM_UNCACHED 0x15000000u

/* Drop the XIP cache's lines, so that what was just written through the
 * uncached alias is read back through the cached window.  flash_flush_cache
 * alone throws away the lines that were WRITTEN through the cached window
 * and not yet stored, and the SDK's USB monitor keeps its variables there
 * (0x117C0000): when the monitor was already up (it starts with the first
 * pictures drawn, so after the calibration screen) the start-up's loads put
 * its variables back to what the PSRAM last held, and its next call or USB
 * interrupt faulted (the red LED: pc in the monitor on a wild pointer after
 * leaving the calibration screen, 2026-12-28; its handler pointer read 0,
 * 2026-12-14).  So the written lines are stored first. */
static void psram_flush(void)
{
    xip_cache_clean_all();
    flash_flush_cache();
}
#define VR_ROM_OFF     0x000000u   /* 2 MB, big-endian bytes */
#define VR_ROMW_OFF    0x200000u   /* 2 MB, host-order words */
#define VR_DRAM_OFF    0x400000u   /* 128 KB, 65536 words */
#define VR_JUMP_OFF    0x420000u   /* 256 KB, 65536 function pointers */
#define VR_CYC_OFF     0x460000u   /* 320 KB, 5 CPU cycle tables */
#define VR_BLOCK_OFF   0x4C0000u   /* 4 KB, VRS1 block A (task 77) */
#define VR_POLYS_OFF   0x4C1000u   /* 8 KB, scene slot 0's polygons */
#define VR_POLYS2_OFF  0x4C4000u   /* 8 KB, scene slot 1's polygons (task 77) */
#define VR_SLOT_BYTES  0x2000u     /* 384 x 18 B rounded up to a cache page */
#define VR_STATE_OFF   0x4D0000u   /* race-start state file (221,418 bytes) */
#define VR_STATE_MAX   0x130000u   /* fits before the command lists at 6 MB */
#if PSRAM_CODE_TEST
#define VR_CODE_OFF    0x600000u   /* copied test function, 4 KB */
#define VR_DATA_OFF    0x602000u   /* its 4 KB checksum input */
#define VR_TEST_BYTES  4096u
#endif
#if VR_SOUND
/* Task 102: the sound build's YM write log and rendered-sample buffer are
 * touched once per write / once per sample, not per Z80 instruction, so they
 * live in the free PSRAM window at 0x600000..0x610000.  The Z80's 8 KB sound
 * RAM stays in SRAM (g_zsnd.zram) because every Z80 instruction reads or
 * writes it.  These offsets are not used when PSRAM_CODE_TEST is also set. */
#define VR_SND_WR_OFF  0x600000u   /* SND_WR_MAX x 6 B = 3,072 B */
#define VR_SND_BUF_OFF 0x601000u   /* 536 x 2 B = 1,072 B */
#endif

/* The race-start files: RACEA/RACEM.STA for the first course with the
 * automatic and the manual gearbox, RAC2A/RAC2M and RAC3A/RAC3M for the
 * second and third.  One name, patched in place: state_path(). */
#define VR_STATE_NAME   VR_DIR "RACEA.STA"
#define VR_STATE_COURSE (VR_DIR_LEN + 3u)   /* 'E', '2' or '3' */
#define VR_STATE_BOX    (VR_DIR_LEN + 4u)   /* 'A' or 'M' */

/* Task 60: the cold code (never-run Musashi handlers and the run-once SDK
 * objects) is linked at PSRAM offset 0x610000, 0x610000..0x7C0000 being the
 * free window below the USB monitor.  It arrives as a card file, so the
 * image only holds its hash. */
#define VR_COLD_OFF    0x610000u
#define VR_COLD_MAX    0x040000u   /* 0x610000 .. 0x650000 */
/* The recorded demo (docs/research/attract.md): its state, its events (a
 * 32-byte file header first) and its pictures, in the rest of that window.
 * All of it through the uncached alias. */
#define VR_REC_OFF     0x650000u
#define VR_REC_S_OFF   0x660000u   /* header + 8-byte events */
#define VR_REC_S_MAX   0x040000u
#define VR_REC_P_OFF   0x6A0000u   /* pictures: frame, length, block */
#define VR_REC_P_MAX   0x120000u   /* to 0x7C0000 */
/* VR_CODE_ALT=1 (the default in VR_PACE_LOG builds) reads CODE300P.DAT or
 * CODE150P.DAT instead (2, the default with VR_FREE=1: CODE300F.DAT or
 * CODE150F.DAT; 3, the snd300 build: CODE300S.DAT or CODE150S.DAT), so a test
 * build and the normal one can sit on the same card: each image needs its own
 * CODE file. */
/* Code in main.c that runs rarely and never before the CODE file is loaded
 * goes in the cold section (main.c is compiled -mlong-calls, cold.cmake).
 * The profile build has no cold code and keeps it in SRAM. */
#ifdef M68K_PROFILE
#define VR_COLD_FN
#else
#define VR_COLD_FN __attribute__((section(".coldcode.main"), noinline))
#endif

/* How many times a start-up card read is tried before giving up. */
#ifndef VR_READ_TRIES
#define VR_READ_TRIES 5
#endif

#ifndef VR_MENU_SETTLE
#define VR_MENU_SETTLE 12
#endif
#ifndef VR_CODE_ALT
#define VR_CODE_ALT 0
#endif
#if UVM2_SYS_MHZ >= 300 && VR_CODE_ALT == 5
#define VR_CODE_NAME   "CODE300B.DAT"   /* test builds A and B (make sndvar) */
#elif UVM2_SYS_MHZ >= 300 && VR_CODE_ALT == 4
#define VR_CODE_NAME   "CODE300A.DAT"
#elif UVM2_SYS_MHZ >= 300 && VR_CODE_ALT == 3
#define VR_CODE_NAME   "CODE300S.DAT"
#elif UVM2_SYS_MHZ >= 300 && VR_CODE_ALT == 2
#define VR_CODE_NAME   "CODE300F.DAT"
#elif UVM2_SYS_MHZ >= 300 && VR_CODE_ALT
#define VR_CODE_NAME   "CODE300P.DAT"
#elif UVM2_SYS_MHZ >= 300
#define VR_CODE_NAME   "CODE300.DAT"
#elif VR_CODE_ALT == 3
#define VR_CODE_NAME   "CODE150S.DAT"
#elif VR_CODE_ALT == 2
#define VR_CODE_NAME   "CODE150F.DAT"
#elif VR_CODE_ALT
#define VR_CODE_NAME   "CODE150P.DAT"
#else
#define VR_CODE_NAME   "CODE150.DAT"
#endif
#define VR_CODE_PATH   VR_DIR VR_CODE_NAME
#define VR_CODE_MISSING "NO " VR_CODE_PATH

extern const uint32_t vr_code_hash;

#define VR_JUMP_BYTES  (65536u * 4u)
#define VR_CYC_BYTES   (5u * 65536u)

extern int uvm2_psram_ready;
extern void m68k_relocate_tables(void *jump, void *cycles);
/* Task 74: uvm2_draw.c exports this in dual core with UVM2_REPLAY_LAST (the
 * USB monitor turns that on), but no header declares it. */
extern int uvm2_frame_can_begin(void);
/* Task 81: uvm2_draw.c exports this in dual core but no header declares it.
 * The SDK's filler aims at exactly the period, which leaves no room for the
 * stream's final park and the controller read; the worker keeps 2 ms back
 * (3000 bus cycles) so the pacer does not count a real overrun. */
extern volatile uint32_t uvm2_filler_cap;
#define VR_FILLER_MARGIN_CYCLES 3000u

/* ------------------------------------------------------------------ */
/* race schedule (tools/svp/race.py start_race())                     */
/* ------------------------------------------------------------------ */

#define BOOT_FRAMES   700u
#define START_COUNT   10u
#define START_IDLE    55u
#define START_HELD    5u
#define START_PERIOD  (START_IDLE + START_HELD)
/* Race frame 0 is the frame after the last START press: the cars are on
 * the grid and the game's own start sequence (about 420 frames) is still to
 * come, so the player does the launch.  vr_host --grid saves the same frame. */
#define RACE_FIRST_FRAME (BOOT_FRAMES + START_COUNT * START_PERIOD)
#define MANUAL_START_INDEX 6u

/* HUD work-RAM addresses (docs/research/hud-ram.md). */
#define RAM_SPEED    0x9004u
#define RAM_POSITION 0x9029u
#define RAM_TIME     0xD055u
#define RAM_GEAR     0x907Du
#define RAM_GEARBOX  0xD87Au
/* The engine speed the game's own tachometer reads: u16, 0..17000, the
 * master value 0xFF9076 limited to 1,024 a tick (docs/research/hud-ram.md). */
#define RAM_RPM      0x9080u

/* Stick thresholds in VPy units (0..127), hardware-tested constants. */
/* The console's own button n (1..4), whatever the player's map says: the
 * menus keep "button 4 chooses, button 1 goes back".  vpy_j1_button() is
 * answered with the map applied (uvm2_svc.c). */
extern volatile uint8_t uvm2_cached_buttons;   /* core 1's copy, active low */
static inline int phys_button(int n)
{
    return ((uint8_t)~uvm2_cached_buttons >> (n - 1)) & 1;
}

#define STICK_ON  40
#define STICK_OFF 20

/* Font metrics from uvmc2-menu/src/font.h. */
#define FONT_STEP 22
#define FONT_ADV  6

/* The VRS1 block buffer.  The replay's worst scene block is 1,766 bytes; 4 KB
 * leaves room for a busier live scene. */
#define BLOCK_MAX 4096u

#define STAT_PERIOD_US 1000000u

static md_t g_md;
/* The converter work area stays in SRAM: its coverage bitmap is written for
 * every covered pixel, and in uncached PSRAM a full scene took ~1 s to convert
 * (console, 2026-11-17).  The polygon array, read once per scene, lives in
 * PSRAM so SRAM can hold the SDK's command lists, which collapse the picture
 * into a diagonal when they are in PSRAM (uvm2_draw.c, uvm2_pico_main.c). */
static vec_work_t g_work;
/* md_poly_t and vec_poly_t have the same layout; one union array lets the
 * packet collector fill it and vec_convert read it without a second copy
 * (which the 496 KB SRAM budget does not have). */
typedef union {
    md_poly_t md;
    vec_poly_t vec;
} vr_poly_u;
#if !VR_DUAL
static vr_poly_u *const g_polys =
    (vr_poly_u *)(uintptr_t)(PSRAM_UNCACHED + VR_POLYS_OFF);
#endif
_Static_assert(sizeof(md_poly_t) == sizeof(vec_poly_t),
               "md_poly_t and vec_poly_t must have one layout");
static uint8_t *const g_block =
    (uint8_t *)(uintptr_t)(PSRAM_UNCACHED + VR_BLOCK_OFF);
static uint32_t g_block_len;
static int g_have_block;

static int g_rom_ok;
/* Bytes, not ints: SRAM is full to the word. */
static uint8_t g_code_tried;   /* task 60: the CODE file was looked for */
static uint8_t g_code_ok;      /* it was found and its hash matched */
static const char *g_error;
static uint32_t g_boot_frame;
static int g_race;
static uint8_t g_manual;     /* the menu's gearbox choice */
typedef struct {
    /* written by one core, read by the other */
    volatile uint32_t ok;          /* recording: nothing has failed */
    volatile uint32_t p_used;      /* picture bytes (core 1 while recording) */
    volatile uint32_t slot_frame[2];   /* the frame of each scene slot */
    volatile uint32_t show;        /* playing: (offset / 4) << 13 | length */
    volatile uint32_t rank;        /* playing: the ranking page, 0 none */
    /* core 0 only */
    uint32_t s_used, chunk, first_frame, end_frame, last;
    uint32_t s_pos, p_pos, empties, rank_last;
} vr_rec_t;
#define g_rec ((vr_rec_t *)(uintptr_t)(PSRAM_UNCACHED + VR_REC_OFF))
#define g_rec_s ((uint8_t *)(uintptr_t)(PSRAM_UNCACHED + VR_REC_S_OFF))
#define g_rec_p ((uint8_t *)(uintptr_t)(PSRAM_UNCACHED + VR_REC_P_OFF))
#define VR_REC_CUT 4u  /* px^2: the recording's cut (2.85 MB a cycle) */
#define DEMO_PLAY 4u   /* g_demo from here on: the recording is playing */
static uint8_t g_demo;       /* the game's attract mode: 1 waiting for the
                              * buttons to be released, 2 running, 3 a button
                              * was pressed (back to the menu) */
static uint8_t g_course;     /* the menu's course, 0..2 */
static uint8_t g_menu_prev;  /* stick and button 4 on the previous menu pass */
static int g_prev_btn;
static int g_stick_x;
static int g_stick_y;
static int g_cut; /* mode index: 0 auto, then fixed 0/4/16/32/64 in s_cuts */
static vr_autocut_t g_autocut = {VR_AUTOCUT_START, 0, 8, 255}; /* core 1 owns the rule in auto */
static volatile int g_auto_cut = VR_AUTOCUT_START; /* core 1 publishes the cut */
/* The cut each conversion started with, this stats window (core 1 writes,
 * core 0 reads and clears in stats_log; a race only blurs one window). */
static volatile uint32_t g_cutw_sum, g_cutw_n, g_cutw_min = 0xFFFFFFFFu,
                         g_cutw_max;
static int g_state_loaded; /* the race started from vertex-racing/RA*.STA */
static int g_need_save;    /* race frame 0: write the state file once */
static uint32_t g_save_error_until; /* VRCORE-visible message deadline (us) */
static uint32_t g_race_frames;      /* emulated frames since race frame 0 */
static int g_over;          /* a screen of ours is up: 1 TIME UP, 2 the race's
                             * choices, 3 FINISH (the same screen), and SCR_* */
#define SCR_TITLE   4       /* our title and credit pages, once at the start */
#define SCR_MODE    5       /* the game's modes */
#define SCR_RECORDS 6
#define SCR_OPTIONS 7
#define SCR_RESULT  8   /* a finished Free Run: its laps */
static uint8_t g_mode;      /* 0 Virtua Racing, 1 Free Run */
static uint8_t g_laps;      /* Free Run: 0..3 for 5, 10, 15, 20 laps */
static uint8_t g_level = 1; /* Virtua Racing: 0 easy, 1 normal, 2 hard */
/* The game's own level byte: the timer starts at 80, 75 or 65 with it, and
 * the options screen writes it (docs/research/menus.md). */
#define RAM_LEVEL 0xFDC9u
static uint8_t g_sel;       /* the mode screen's line */
static uint8_t g_page;      /* title page; records: course * 2 + half */
static uint32_t g_scr_us;   /* when the screen or its page came up */
static int g_restart_failed;/* the last reload failed; stay over */
static int g_restart_press; /* the press that restarted is not sent as START */
#ifdef VR_TIMEUP_TEST
static int g_timeup_poked;  /* the test poke is for the first race only */
#endif

static uint32_t g_last_scene_done;

/* ------------------------------------------------------------------ */
/* task 100: live Genesis sound (VR_SOUND=1)                          */
/* ------------------------------------------------------------------ */
#if VR_SOUND
/* 534.0378 samples a game frame at 32 kHz, kept as a Q16 accumulator so the
 * frame's count alternates 534/535, as fmbench does. */
#define SND_SPF_Q16 34998701u
#define SND_WR_MAX  512u
#define SND_GAIN_NUM 7
#define SND_GAIN_DEN 5

typedef struct {
    uint16_t sample;
    uint8_t part, reg, data;
} snd_wr_t;

zsnd_t g_zsnd;
fm_t g_fm;
static void rec_sound(uint16_t line, uint32_t addr, uint8_t data);
static int g_snd_jack;
/* The pad schedule that reaches a race runs the game's menus as fast as it
 * can: their sounds are rendered (the chip's state must be right when the
 * race starts) and sent out as silence. */
static volatile uint8_t g_snd_mute;
/* Core 0 is reading a state from the card and makes no frames for a few
 * tenths of a second: core 1 plays silence and leaves the chip alone.
 * Left to play on "as it stands" the chip droned whatever it held, then
 * jumped to the state's sound (heard on leaving a race and on starting
 * one; fill=24352 and 32024 in local/vracer-1211f.log). */
static volatile uint8_t g_snd_pause;
static uint16_t g_snd_line;       /* numeric md scanline, 0..261 */
static uint32_t g_snd_spf;        /* samples in the frame being run */
static uint32_t g_snd_acc;
#ifndef VR_SND_LPF
#define VR_SND_LPF 0
#endif
#if VR_SND_LPF
static int32_t g_snd_lpf;
#endif
static int32_t g_snd_trim;        /* samples added to the next frame */
/* uvm2_jack_space() is SND_AHEAD less the samples queued (uvm2_jack.c's
 * AHEAD: three quarters of the ring, at most 1,600). */
#ifndef UVM2_JACK_RING_LOG2
#define UVM2_JACK_RING_LOG2 11u
#endif
#define SND_RING  (1u << UVM2_JACK_RING_LOG2)
#define SND_AHEAD (SND_RING * 3u / 4u < 1600u ? SND_RING * 3u / 4u : 1600u)
/* VR_SND_C1=1 (two-core builds): core 0 only logs the frame's YM writes;
 * core 1's worker runs the FM chip and feeds the jack, once a display pass
 * (docs/research/sound-queue.md).  Four frames of writes wait in PSRAM. */
#ifndef VR_SND_C1
#define VR_SND_C1 VR_DUAL
#endif
#if VR_SND_C1
#define SND_QUEUE 450   /* before a pass's write: it swings 430 with the beat
                         * of 60 frames against 50 passes */
#define SND_SLOTS 4u
/* The window at 0x600000..0x610000 also holds the course map (0x604000),
 * the ROM and code hashes (0x605000) and the ranking tables (0x60F000). */
#define VR_SND_Q_OFF    0x603000u   /* head, tail */
#define VR_SND_SLOT_OFF 0x606000u   /* 4 x 4 KB: ns, nwr, the writes */
typedef struct {
    volatile uint32_t head;   /* frames logged (core 0) */
    volatile uint32_t tail;   /* frames played (core 1) */
} snd_q_t;
#define g_snd_q ((snd_q_t *)(uintptr_t)(PSRAM_UNCACHED + VR_SND_Q_OFF))
#define SND_SLOT(i) ((volatile uint32_t *)(uintptr_t)(PSRAM_UNCACHED + \
                     VR_SND_SLOT_OFF + ((i) % SND_SLOTS) * 0x1000u))
static snd_wr_t *g_snd_wr;
static int32_t g_snd_qavg = SND_QUEUE;   /* core 1 */
#else
#define SND_QUEUE 220   /* before a frame's write: 7 ms of slack either way */
static snd_wr_t *const g_snd_wr =
    (snd_wr_t *)(uintptr_t)(PSRAM_UNCACHED + VR_SND_WR_OFF);
#endif
static uint32_t g_snd_nwr;
static int16_t *const g_snd_buf =
    (int16_t *)(uintptr_t)(PSRAM_UNCACHED + VR_SND_BUF_OFF);
static uint32_t g_snd_keyon[6], g_snd_dac; /* since start */
static uint32_t g_snd_z80_us, g_snd_fm_us, g_snd_underruns; /* window */

/* md.c runs line 225 through 224; a write in the L-th line of that order is
 * at sample L * spf / 262, as fmbench's play_frame_cmd does. */
static uint32_t snd_pos(uint16_t line)
{
    return ((uint32_t)line + 262u - 225u) % 262u;
}

void snd_ym_write(void *ctx, uint8_t part, uint8_t reg, uint8_t data)
{
    (void)ctx;
    if (g_snd_nwr < SND_WR_MAX) {
        uint32_t at = (uint32_t)(((uint64_t)snd_pos(g_zsnd.line) *
                                  g_snd_spf) / 262u);

        g_snd_wr[g_snd_nwr].sample = (uint16_t)at;
        g_snd_wr[g_snd_nwr].part = part;
        g_snd_wr[g_snd_nwr].reg = reg;
        g_snd_wr[g_snd_nwr].data = data;
        g_snd_nwr++;
    }
    if (part == 0u) {
        if (reg == 0x28u && (data & 0xF0u) != 0u) {
            uint8_t ch = (uint8_t)((data & 4u) ? ((data & 3u) + 3u)
                                               : (data & 3u));

            if (ch < 6u)
                g_snd_keyon[ch]++;
        }
        if (reg == 0x2Au)
            g_snd_dac++;
    }
}

static void snd_m68k_write(void *ctx, uint16_t frame, uint16_t line,
                           uint32_t addr, uint8_t data)
{
    uint32_t t0;

    (void)ctx;
    (void)frame;
    g_snd_line = line;
    g_zsnd.line = line;
    if (g_demo != 0u && g_demo < DEMO_PLAY)
        rec_sound(line, addr, data);
    t0 = uvm2_now_us();
    zsnd_m68k_write(&g_zsnd, addr, data);
    g_snd_z80_us += uvm2_now_us() - t0;
}

static void snd_line(void *ctx, uint16_t line)
{
    uint32_t t0;

    (void)ctx;
    g_snd_line = line;
    t0 = uvm2_now_us();
    /* Put off: the Z80 catches up at its interrupt line, at the 68000's next write or
     * read, and at the end of the frame (zsnd_sync). */
    zsnd_defer_line(&g_zsnd, line);
    g_snd_z80_us += uvm2_now_us() - t0;
}

/* The 68000 reads the Z80's RAM and the YM/control status; without MD_Z80
 * those come from the module that owns them. */
static uint8_t snd_read(void *ctx, uint32_t addr)
{
    (void)ctx;
    if (g_zsnd.def_n != 0u) {
        uint32_t t0 = uvm2_now_us();

        zsnd_sync(&g_zsnd);
        g_snd_z80_us += uvm2_now_us() - t0;
    }
    if (addr >= 0xA04000u && addr <= 0xA04003u)
        return (uint8_t)(g_zsnd.ym_status & 0x03u);
    if (addr >= 0xA00000u && addr < 0xA10000u)
        return g_zsnd.zram[addr & 0x1FFFu];
    if (addr == 0xA11100u)
        return (uint8_t)(g_zsnd.z80_busreq ? 0u : 1u);
    if (addr == 0xA11101u)
        return 0u;
    if (addr == 0xA11200u || addr == 0xA11201u)
        return (uint8_t)(g_zsnd.z80_reset ? 0u : 1u);
    return 0u;
}

static void sound_frame_begin(void)
{
    g_snd_acc += SND_SPF_Q16;
    g_snd_spf = (uint32_t)((int32_t)(g_snd_acc >> 16) + g_snd_trim);
    g_snd_acc &= 0xFFFFu;
#if VR_SND_C1
    {
        /* Room for this frame's writes: core 1 plays a frame or two every
         * pass, so this waits only when it is behind. */
        uint32_t t0 = uvm2_now_us();

        while (g_snd_q->head - g_snd_q->tail >= SND_SLOTS &&
               uvm2_now_us() - t0 < 100000u)
            __asm volatile ("dmb" ::: "memory");
        g_snd_wr = (snd_wr_t *)(uintptr_t)(SND_SLOT(g_snd_q->head) + 2);
    }
#endif
    g_snd_nwr = 0;
}

/* Render one frame's samples with the writes at their line positions and
 * give them to the jack. */
static void sound_render(const snd_wr_t *wr, uint32_t nwr, uint32_t ns,
                         int measure)
{
    uint32_t i, pos, t0;

    t0 = uvm2_now_us();
    pos = 0;
    for (i = 0; i < nwr; i++) {
        uint32_t at = wr[i].sample;

        if (at > ns)
            at = ns;
        if (at > pos) {
            fm_render(&g_fm, g_snd_buf + pos, at - pos);
            pos = at;
        }
        fm_write(&g_fm, wr[i].part, wr[i].reg, wr[i].data);
    }
    if (pos < ns)
        fm_render(&g_fm, g_snd_buf + pos, ns - pos);
    for (i = 0; i < ns; i++) {
        int32_t v = (int32_t)g_snd_buf[i] * SND_GAIN_NUM / SND_GAIN_DEN;

        if (v > 32767)
            v = 32767;
        if (v < -32768)
            v = -32768;
#if VR_SND_LPF
        /* One pole at 3.39 kHz, about what the console's output stage does
         * to the chip (a test: docs/research/sound-queue.md). */
        g_snd_lpf += ((v - g_snd_lpf) * 15925) >> 15;
        v = g_snd_lpf;
#endif
        g_snd_buf[i] = (int16_t)v;
    }
    {
        /* Keep the jack's queue near SND_QUEUE samples.  A frame makes
         * 534.04 samples and 60 frames a second make 42 more than the DAC
         * plays, so without this the writer lapped the reader every 19 s
         * and five seconds of that were scratchy (phone recording,
         * 2026-12-07: docs/research/sound-queue.md).  The next frame is two
         * or three samples shorter or longer instead: under 0.6%. */
        if (measure) {
            int32_t queued = (int32_t)SND_AHEAD - uvm2_jack_space();
            int32_t trim;

            if (queued >= (int32_t)SND_AHEAD || queued <= 0)
                g_snd_underruns++;   /* over the top, or run dry */
#if VR_SND_C1
            /* Once a pass, smoothed: the queue swings with the beat. */
            g_snd_qavg += (queued - g_snd_qavg) / 8;
            queued = g_snd_qavg;
#endif
            trim = (SND_QUEUE - queued) / 32;
            g_snd_trim = trim > 2 ? 2 : trim < -3 ? -3 : trim;
        }
    }
    {
        static uint8_t was;

        if (g_snd_mute) {
            uint32_t i;

            for (i = 0; i < ns; i++)
                g_snd_buf[i] = 0;
            if (!was) {
                /* Key every channel off, so that nothing held sounds when
                 * the silence ends. */
                static const uint8_t ch[6] = { 0, 1, 2, 4, 5, 6 };

                for (i = 0; i < 6u; i++)
                    fm_write(&g_fm, 0, 0x28, ch[i]);
            }
        }
        was = g_snd_mute;
    }
    uvm2_jack_write(g_snd_buf, (int)ns);
    g_snd_fm_us += uvm2_now_us() - t0;
}

#if VR_SND_C1
/* Core 1, once a display pass, after the picture is published and before
 * the converter: play the frames core 0 has logged.  The first always; a
 * second only while a whole frame of FM (6 ms at the worst) still fits the
 * pass's budget.  A frame left over waits a pass; core 0 waits when four do. */
static volatile uint32_t g_snd_qmax;   /* deepest queue in the log window */
static volatile uint32_t g_snd_fill;   /* samples played without a frame */
#define SND_PASS_MIN 700

static void snd_c1_service(uint32_t t_start, uint32_t budget_us)
{
    int first = 1;

    for (;;) {
        uint32_t tail = g_snd_q->tail;
        uint32_t depth;
        volatile uint32_t *slot;

        __asm volatile ("dmb" ::: "memory");
        depth = g_snd_q->head - tail;
        if (depth == 0u)
            break;
        if (depth > g_snd_qmax)
            g_snd_qmax = depth;
        if (!first && (uvm2_now_us() - t_start) + 6000u >= budget_us)
            break;
        slot = SND_SLOT(tail);
        sound_render((const snd_wr_t *)(uintptr_t)(slot + 2), slot[1],
                     slot[0], first);
        first = 0;
        __asm volatile ("dmb" ::: "memory");
        g_snd_q->tail = tail + 1u;
    }
    {
        /* The DAC plays 640 samples before the next pass.  When core 0 is
         * under 60 frames a second there are not that many: the chip then
         * plays on as it stands, which stretches the music a few percent
         * instead of leaving a gap (29 seconds of a 153 s race had gaps,
         * local/vrfull-12-8.log). */
        int32_t queued = (int32_t)SND_AHEAD - uvm2_jack_space();

        if (g_snd_jack && queued < SND_PASS_MIN) {
            uint32_t fill = (uint32_t)(SND_PASS_MIN - queued);

            if (g_snd_pause) {
                uint32_t i, ns = fill > 536u ? 536u : fill;

                for (i = 0; i < ns; i++)
                    g_snd_buf[i] = 0;
                uvm2_jack_write(g_snd_buf, (int)ns);
            } else {
                sound_render(NULL, 0, fill > 536u ? 536u : fill, 0);
            }
            g_snd_fill += fill;
        }
    }
}
#endif

/* Core 0: nothing of the FM chip may be touched while core 1 still has
 * frames to play (machine_init, the .SND state in cold.c). */
void snd_c1_drain(void)
{
#if VR_SND_C1
    uint32_t t0 = uvm2_now_us();

    while (g_snd_q->tail != g_snd_q->head && uvm2_now_us() - t0 < 100000u)
        __asm volatile ("dmb" ::: "memory");
#endif
}

static void sound_frame_end(void)
{
    uint32_t ns;

    zsnd_sync(&g_zsnd);   /* the lines after the Z80's interrupt line */
    if (!g_snd_jack)
        return;
    ns = g_snd_spf;
    if (ns > 536u)
        ns = 536u;
#if VR_SND_C1
    {
        volatile uint32_t *slot = SND_SLOT(g_snd_q->head);

        slot[0] = ns;
        slot[1] = g_snd_nwr;
        __asm volatile ("dmb" ::: "memory");
        g_snd_q->head = g_snd_q->head + 1u;
    }
#else
    sound_render(g_snd_wr, g_snd_nwr, ns, 1);
#endif
}
#else
#define sound_frame_begin() ((void)0)
#define sound_frame_end() ((void)0)
#endif /* VR_SOUND */


/* ------------------------------------------------------------------ */
/* task 77: the core-0 -> core-1 mailbox                              */
/* ------------------------------------------------------------------ */
/* Core 0 writes every field here, then a dmb, then seq++.  Core 1 reads
 * seq, a dmb, then the fields, so it never takes a half-written view.  A
 * completed scene is copied into a free polygon slot (0 or 1) and stamped
 * with its generation in slot_gen; slot_gen 0 means the slot is free.  Core 1
 * clears slot_gen when it has converted that scene, and writes shown_gen
 * when a picture with it reaches the screen.  reset_gen is bumped by a race
 * restart so core 1 drops everything it still holds. */
#if VR_DUAL
static struct {
    volatile uint32_t seq;
    volatile uint32_t scene_gen;
    volatile uint32_t scene_ack;
    volatile uint32_t shown_gen;
    volatile uint32_t slot_gen[2];
    volatile uint32_t slot_n[2];
    volatile uint32_t reset_gen;
#if VR_PACE_LOG
    /* Task 79: the race frame and the time at which each slot's scene
     * completed. */
    volatile uint32_t slot_done_frame[2];
    volatile uint32_t slot_done_us[2];
#endif
    volatile uint32_t rom_ok, race, manual, over, restart_failed, need_save,
                      state_loaded, cut, speed, pos, time, gear, gearbox;
    volatile uint32_t save_error_until;
    volatile uintptr_t error;
} g_mail;
#endif /* VR_DUAL */

/* What draw() needs, in one value: core 0 fills it from g_md (single core)
 * or from the mailbox (core 1). */
typedef struct {
    uint32_t rom_ok, race, manual, over, restart_failed, need_save,
             state_loaded, cut, speed, pos, time, gear, gearbox;
    uint32_t save_error_until;
    const char *error;
} vr_view_t;

#if VR_DUAL
/* Task 83: VR_FREE=1 is the unthrottled measuring build, so the 60 Hz spin
 * (the only pacing left once vr_wait_for_room() is gone) is compiled out.
 * Task 84: a 60 Hz build has no spin either; the beat paces core 0 there. */
#if !VR_FREE && UVM2_HZ < 60
static uint32_t g_last_frame_us;   /* core 0's pacing, race frames only */
#endif
/* VR_ROOM_LIMIT_US: the longest core 0 waits for core 1 to have room for a
 * scene, in microseconds after the last frame's time; 0 waits for ever (the
 * game then slows down with the screen). */
#ifndef VR_ROOM_LIMIT_US
#define VR_ROOM_LIMIT_US 0
#endif
static uint32_t g_room_giveups, g_scene_drops;
/* Core 1's counters, read (never written) by core 0's VRCORE line. */
static volatile uint32_t g_c1_vec_us, g_c1_draw_us, g_c1_scenes, g_c1_draws;
static uint32_t g_seen_c1_vec_us, g_seen_c1_draw_us, g_seen_c1_scenes,
                g_seen_c1_draws;
static uint32_t g_c1_seq, g_c1_reset_gen;
/* Task 81: the beat and the two conversion buffers.  g_c1_pass counts display
 * passes since the last picture; g_c1_ready is the converted scene waiting
 * for its beat, g_c1_conv the one being converted. */
static uint32_t g_c1_pass;
static int g_c1_have_shown;
static int g_c1_ready;
static uint32_t g_c1_ready_gen, g_c1_ready_len;
static uint8_t *g_c1_ready_block;
static int g_c1_conv;
static uint32_t g_c1_conv_gen, g_c1_conv_slot;
static uint32_t g_c1_conv_time_us;   /* start while converting, then duration */
static uint8_t *g_c1_conv_block;
static vr_view_t g_c1_view;
static void vr_worker(void);
static void vr_worker_probe(void);
static void c1f_draw(uint32_t cost);
extern void (*volatile uvm2_worker)(void);
#endif

#if VR_DUAL && VR_PACE_LOG
/* Task 79: the pacing log.  Core 1 appends one record per picture it puts on
 * screen: the worker call that first replays the list (screen_us), plus the
 * scene's completion, take and publish times.  Core 0 reads the ring after
 * each stats window and keeps a read cursor, so an event is counted once.
 * The seqlock lets core 0 skip a record core 1 is writing. */
#define VR_PACE_RING 32
typedef struct {
    volatile uint32_t seq;
    volatile uint32_t screen_us;
    volatile uint32_t done_us;
    volatile uint32_t done_frame;
    volatile uint32_t take_us;
    volatile uint32_t pub_us;
} vr_pace_rec_t;

static vr_pace_rec_t g_pace_ring[VR_PACE_RING];
static volatile uint32_t g_pace_head;  /* records written, core 1 */
static uint32_t g_pace_scan;           /* records consumed, core 0 */
static uint32_t g_pace_skipped;        /* scenes dropped at publish, core 0 */
static uint32_t g_pace_skip_seen;      /* the same, at the previous log */
static uint32_t g_pace_ovr_seen;       /* uvm2_stats.overrun at the last log */
/* Task 82: the bus cost of each new picture's list (uvm2_list_cycles()
 * before uvm2_frame_end adds the close and the filler), sampled on core 1:
 * the sum, the count, the largest, and how many would not fit a 60 Hz pass
 * (25000 bus cycles less the worker's 3000-cycle filler margin).  Core 0 reads and
 * clears them in stats_log_pace; a pass lost to that race only blurs one
 * window. */
static volatile uint32_t g_lst_sum, g_lst_n, g_lst_max, g_lst_o60;
#define VR_LST_60HZ_LIMIT 22000u
static uint32_t g_pace_prev_screen;    /* the last picture before the window */
static uint32_t g_pace_prev_frame;
static int g_pace_prev_valid;

/* Core 1: a published list waiting for its first replay, and the scene it
 * carries. */
static uint32_t g_pace_pending;
static uint32_t g_pace_p_done_us, g_pace_p_done_frame;
static uint32_t g_pace_p_take_us, g_pace_p_pub_us;
/* The metadata of the scene being converted and of the one waiting. */
static uint32_t g_c1_conv_done_us, g_c1_conv_done_frame, g_c1_conv_take_us;
static uint32_t g_c1_ready_done_us, g_c1_ready_done_frame, g_c1_ready_take_us;
#endif

/* One-second VRCORE window.  Times are microseconds and divided by the
 * emulated frames the window saw. */
static uint32_t g_win_start_us;
static uint32_t g_win_frames;
static uint32_t g_win_scenes;
static uint32_t g_win_m68k_us;
static uint32_t g_win_svp_us;
static uint32_t g_win_svp_interpreted;
static uint32_t g_win_svp_skipped;
static uint32_t g_seen_svp_interpreted;
static uint32_t g_seen_svp_skipped;
static uint32_t g_win_vec_us;
static uint32_t g_win_draw_us;
static uint32_t g_win_build_us;
static uint32_t g_win_build_n;  /* core 1's drawn passes in the window */
static uint32_t g_win_passes;   /* loop() passes in the window */
static uint32_t g_win_out_us;   /* time between passes, in the window */
#if PSRAM_CODE_TEST
static uint32_t g_win_strokes_peak;
#endif
static uint32_t g_pass_end_us;  /* end of the previous loop() pass */
static uint32_t g_total_frames;

#if VR_C0PROF
/* Task 83: one race frame's interval, from the top of its loop iteration to
 * the top of the next race frame's.  `open` is set once a race frame has
 * started; `nonrace` marks a boot/save/TIME UP/restart pass in between, which
 * drops the interval instead of counting it. */
static uint32_t g_c0_start_us;
static uint32_t g_c0_open;
static uint32_t g_c0_nonrace;
static uint32_t g_c0_wait_us;
static uint32_t g_c0_m68k_us;
static uint32_t g_c0_svp_us;
static uint32_t g_c0_mdrest_us;
static uint32_t g_c0_acct_us;
static uint32_t g_c0_scene_us;
static uint32_t g_c0_view_us;
static uint32_t g_c0_chk_us;
static uint32_t g_c0_scene_max_us;

/* The window's counted intervals. */
static uint32_t g_c0_win_n;
static uint32_t g_c0_win_frame_us;
static uint32_t g_c0_win_wait_us;
static uint32_t g_c0_win_m68k_us;
static uint32_t g_c0_win_svp_us;
static uint32_t g_c0_win_mdrest_us;
static uint32_t g_c0_win_acct_us;
static uint32_t g_c0_win_scene_us;
static uint32_t g_c0_win_view_us;
static uint32_t g_c0_win_chk_us;
static uint32_t g_c0_win_rest_us;
static uint32_t g_c0_win_scmax_us;
#endif

#ifdef XIP_PROFILE
/* Task 73: one pass's phases, committed at the start of the next loop() when
 * its duration and the gap after it are both known.  They are ordinary .bss
 * in the profile build only; the default build compiles none of this. */
static uint32_t g_pass_start_us;   /* start of the previous loop() */
static int g_pass_valid;
static uint32_t g_c_emu_us;        /* md_run_frame wall time, this pass */
static uint32_t g_c_m68k_us;       /* g_md.m68k_us delta, this pass */
static uint32_t g_c_svp_us;        /* g_md.svp_us delta, this pass */
static uint32_t g_c_vec_us;        /* convert_new_scene(), this pass */
static uint32_t g_c_chk_us;        /* rom_check_step + code_check_step */
static uint32_t g_c_draw_us;       /* draw() + vpy_flush() */
static uint32_t g_c_frames;        /* emulated frames, this pass */
static int g_c_race;               /* this pass emulated race frames */

/* The window's committed passes. */
static uint32_t g_t_pass_us;
static uint32_t g_t_emu_us;
static uint32_t g_t_m68k_us;
static uint32_t g_t_svp_us;
static uint32_t g_t_vec_us;
static uint32_t g_t_chk_us;
static uint32_t g_t_draw_us;
static uint32_t g_t_out_us;
static uint32_t g_t_frames;
static uint32_t g_t_passes;
#endif

/* Task 62: the window counters live in src/m68k_profile.c, which the Makefile
 * links after m68kops.c.  Task 73 moved them from .m68kprof to ordinary .bss
 * in the profile builds only, so the default build's layout is unchanged. */

/* Task 59: running ROM check.  load_rom() records one FNV-1a-32 per 64 KB
 * block, for the bytes (uncached alias) and for the host-order word image
 * (cached window).  Each display pass re-reads the next 4 KB and, when a
 * block completes, compares its two running hashes with the recorded pair.
 * romerr counts failed block completions. */
/* The three hash tables (1,984 bytes) are in uncached PSRAM, in the free
 * window at 0x600000..0x610000: SRAM has no room for them since SDK v1.4.19.
 * They are written once after each load and read one entry a display pass. */
#define VR_HASH_OFF  0x605000u
#define s_rom_block  ((uint32_t *)(uintptr_t)(PSRAM_UNCACHED + VR_HASH_OFF))
#define s_word_block (s_rom_block + ROM_BLOCKS)
static uint32_t s_rom_scan;         /* next 4 KB chunk, 0 .. ROM_CHUNKS-1 */
static uint32_t s_rom_scan_bytes;   /* FNV of the block read so far */
static uint32_t s_rom_scan_words;
static uint32_t s_romerr;
/* Running check of the cold code in PSRAM (diagnostic): per 4 KB chunk
 * hashes recorded after load_code(), re-read through the uncached alias one
 * chunk per display pass; codeerr counts mismatching chunks. */
#define CODE_CHUNKS (VR_COLD_MAX / ROM_CHUNK)
#define s_code_chunk (s_word_block + ROM_BLOCKS)
static uint32_t s_code_chunks;      /* chunks in use */
static uint32_t s_code_scan;
static uint32_t s_code_len;
static uint32_t s_codeerr;
static uint32_t s_codeerr_first = 0xFFFFFFFFu;  /* first bad offset */
#if VR_ROMCHECK_FAULT == 2
static int s_rom_faulted;
#endif

#define VR_NCUTS 6u
/* Index 0 is auto (the value comes from g_auto_cut); 1..5 are the fixed
 * cutoffs the buttons cycle through. */
static const uint8_t s_cuts[VR_NCUTS] = {0u, 0u, 4u, 16u, 32u, 64u};

/* Task 85: the cutoff a mode index asks for.  Auto uses core 1's value. */
static uint32_t cut_value(int mode)
{
    if (mode == VR_CUT_AUTO)
        return (uint32_t)g_auto_cut;
    return s_cuts[(unsigned)mode % VR_NCUTS];
}

/* Task 105: the auto-cut steps live in src/autocut.c so the PC test can run
 * the same rule; core 1 only decides which call a beat makes. */

/* ------------------------------------------------------------------ */
/* small helpers                                                      */
/* ------------------------------------------------------------------ */

static uint32_t now_us(void *ctx)
{
    (void)ctx;
    return uvm2_now_us();
}

static int put_u32(char *dst, uint32_t v)
{
    char tmp[10];
    int n = 0, k = 0;

    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u);
    while (n > 0)
        dst[k++] = tmp[--n];
    return k;
}

/* Eight lowercase hex digits, for the QMI M1 timing register. */
static int put_hex32(char *dst, uint32_t v)
{
    static const char hex[] = "0123456789abcdef";
    int k;

    for (k = 0; k < 8; k++)
        dst[k] = hex[(v >> (28 - 4 * k)) & 0xfu];
    return 8;
}

/* ------------------------------------------------------------------ */
/* ROM and machine setup                                              */
/* ------------------------------------------------------------------ */

static uint32_t fnv1a32(uint32_t h, const uint8_t *p, uint32_t n)
{
    while (n-- != 0u) {
        h ^= *p++;
        h *= 16777619u;
    }
    return h;
}

/* FNV-1a-32 over one 16-bit word, low byte then high byte.  The running
 * check hashes the word copy itself, not bytes rebuilt from the ROM, so a
 * bad word is visible even when the byte copy is fine. */
static uint32_t fnv1a32_word(uint32_t h, uint16_t w)
{
    h ^= (uint8_t)w;
    h *= 16777619u;
    h ^= (uint8_t)(w >> 8);
    h *= 16777619u;
    return h;
}

/* Read the ROM through an SRAM bounce buffer and verify all three copies:
 * the bytes as the card delivered them, the bytes read back through the
 * uncached alias, and the host-order word image read through the cached
 * window.  The converter work area is idle until the first scene, so its
 * first 4 KB is the bounce buffer: the check adds no __bss_end__ bytes.
 * The same pass records one FNV-1a-32 per 64 KB block for each copy; the
 * running check re-reads them one 4 KB chunk per display pass. */
static int load_rom(void)
{
    uvm2_sd_file f;
    uint8_t *bytes = (uint8_t *)(uintptr_t)(PSRAM_UNCACHED + VR_ROM_OFF);
    uint16_t *words = (uint16_t *)(uintptr_t)(PSRAM_UNCACHED + VR_ROMW_OFF);
    const uint16_t *word_cached =
        (const uint16_t *)(uintptr_t)(PSRAM_CACHED + VR_ROMW_OFF);
    uint8_t *chunk = (uint8_t *)(void *)&g_work;
    uint32_t got = 0;
    uint32_t card_hash = 2166136261u;
    uint32_t psram_hash = 2166136261u;
    uint32_t block_bytes = 2166136261u;
    uint32_t block_words = 2166136261u;
    uint32_t i;

    _Static_assert(sizeof(g_work) >= ROM_CHUNK, "ROM bounce buffer too small");

    if (!uvm2_sd_open(VR_ROM_PATH, &f)) {
        g_error = VR_NO_ROM;
        return -1;
    }
    if (f.len != VR_ROM_BYTES) {
        uvm2_sd_close(&f);
        g_error = VR_NO_ROM;
        return -1;
    }
    while (got < VR_ROM_BYTES) {
        uint32_t want = VR_ROM_BYTES - got;
        uint32_t n;
        uint32_t k;

        if (want > ROM_CHUNK)
            want = ROM_CHUNK;
        n = uvm2_sd_next(&f, chunk, want);
        if (n == 0u)
            break;
        card_hash = fnv1a32(card_hash, chunk, n);
        for (k = 0; k < n; k++)
            bytes[got + k] = chunk[k];
        for (k = 0; k + 1u < n; k += 2u)
            words[(got + k) / 2u] = (uint16_t)((uint16_t)chunk[k] << 8 |
                                              chunk[k + 1u]);
        got += n;
    }
    uvm2_sd_close(&f);
    if (got != VR_ROM_BYTES) {
        g_error = VR_NO_ROM;
        return -1;
    }
#if VR_ROMCHECK_FAULT == 1
    /* Test hook: corrupt the PSRAM copy after the card read and before the
     * check, so this boot must refuse it. */
    bytes[0x1234] ^= 0x5Au;
#endif
    psram_flush();

    s_rom_scan = 0;
    s_rom_scan_bytes = 2166136261u;
    s_rom_scan_words = 2166136261u;
    s_romerr = 0;
#if VR_ROMCHECK_FAULT == 2
    s_rom_faulted = 0;
#endif

    /* Read the bytes back through the uncached alias and check the cached
     * word image against them, one 4 KB chunk at a time. */
    for (i = 0; i < VR_ROM_BYTES; i += ROM_CHUNK) {
        uint32_t n = VR_ROM_BYTES - i;
        uint32_t k;

        if (n > ROM_CHUNK)
            n = ROM_CHUNK;
        for (k = 0; k < n; k++)
            chunk[k] = bytes[i + k];
        psram_hash = fnv1a32(psram_hash, chunk, n);
        block_bytes = fnv1a32(block_bytes, chunk, n);
        for (k = 0; k + 1u < n; k += 2u) {
            uint16_t w = word_cached[(i + k) / 2u];
            uint16_t b = (uint16_t)((uint16_t)chunk[k] << 8 |
                                    chunk[k + 1u]);

            if (w != b) {
                g_error = "ROM CHECK FAILED";
                return -1;
            }
            block_words = fnv1a32_word(block_words, w);
        }
        if (((i + n) % ROM_BLOCK) == 0u) {
            uint32_t blk = (i + n) / ROM_BLOCK - 1u;

            s_rom_block[blk] = block_bytes;
            s_word_block[blk] = block_words;
            block_bytes = 2166136261u;
            block_words = 2166136261u;
        }
    }
    if (card_hash != psram_hash) {
        g_error = "ROM CHECK FAILED";
        return -1;
    }
    return 0;
}

/* Task 60: read the cold code off the card into PSRAM through the uncached
 * alias, check its FNV-1a-32 against the word compiled into the image, flush
 * the cache and only then let anything call it.  The converter work area is
 * still idle, so its first 4 KB is the bounce buffer. */
static int load_code(void)
{
    uvm2_sd_file f;
    uint8_t *dst = (uint8_t *)(uintptr_t)(PSRAM_UNCACHED + VR_COLD_OFF);
    const uint8_t *cached =
        (const uint8_t *)(uintptr_t)(PSRAM_CACHED + VR_COLD_OFF);
    uint8_t *chunk = (uint8_t *)(void *)&g_work;
    uint32_t got = 0;
    uint32_t card_hash = 2166136261u;
    uint32_t psram_hash = 2166136261u;
    uint32_t len;
    uint32_t i;

    _Static_assert(sizeof(g_work) >= ROM_CHUNK, "code bounce buffer too small");

    if (uvm2_psram_ready != 1 || !uvm2_sd_open(VR_CODE_PATH, &f)) {
        g_error = VR_CODE_MISSING;
        return -1;
    }
    len = f.len;
    if (len == 0u || len > VR_COLD_MAX) {
        uvm2_sd_close(&f);
        g_error = VR_CODE_MISSING;
        return -1;
    }
    while (got < len) {
        uint32_t want = len - got;
        uint32_t n;
        uint32_t k;

        if (want > ROM_CHUNK)
            want = ROM_CHUNK;
        n = uvm2_sd_next(&f, chunk, want);
        if (n == 0u)
            break;
        card_hash = fnv1a32(card_hash, chunk, n);
        for (k = 0; k < n; k++)
            dst[got + k] = chunk[k];
        got += n;
    }
    uvm2_sd_close(&f);
    if (got != len) {
        g_error = VR_CODE_MISSING;
        return -1;
    }
    psram_flush();
    /* The code runs through the cached window; hash it there, not just the
     * bytes the card delivered, so a bad PSRAM write cannot slip through. */
    for (i = 0; i < len; i += ROM_CHUNK) {
        uint32_t n = len - i;

        if (n > ROM_CHUNK)
            n = ROM_CHUNK;
        psram_hash = fnv1a32(psram_hash, cached + i, n);
    }
    if (card_hash != vr_code_hash || psram_hash != vr_code_hash) {
        g_error = VR_CODE_MISSING;
        return -1;
    }
    {
        const uint8_t *unc =
            (const uint8_t *)(uintptr_t)(PSRAM_UNCACHED + VR_COLD_OFF);

        s_code_chunks = 0;
        for (i = 0; i < len && s_code_chunks < CODE_CHUNKS; i += ROM_CHUNK) {
            uint32_t n = len - i;

            if (n > ROM_CHUNK)
                n = ROM_CHUNK;
            s_code_chunk[s_code_chunks++] = fnv1a32(2166136261u, unc + i, n);
        }
        s_code_len = len;
        s_code_scan = 0;
        s_codeerr = 0;
        s_codeerr_first = 0xFFFFFFFFu;
    }
    return 0;
}

static int ensure_code(void)
{
#ifdef M68K_PROFILE
    /* Task 62: the profile build starts from the race-start state, and
     * md_state.c is in SRAM now.  The race executes only the 240 handlers in
     * SRAM (task 51's histogram); no cold handler and no boot menu runs, so
     * the profile build does not need CODE150.DAT.  It also must not use the
     * default image's file: the profile code moves the BSS, so that file's
     * embedded addresses are wrong.  Leave the cold section unloaded but let
     * setup continue (return success).  The volatile read keeps vr_code_hash
     * in the image for code_section.py. */
    const volatile uint32_t *hash = &vr_code_hash;

    (void)*hash;
    g_code_tried = 1;
    g_code_ok = 0;
    return 1;
#else
    if (!g_code_tried) {
        g_code_tried = 1;
        g_code_ok = load_code() == 0;
    }
    return g_code_ok;
#endif
}

/* The same, reading the file again when its check fails: a card read during
 * start-up can come back corrupt (see load_state_file), and the code file is
 * hashed.  Up to VR_READ_TRIES reads in all. */
static int ensure_code_retry(void)
{
#ifndef M68K_PROFILE
    int t;

    for (t = 1; !ensure_code() && t < VR_READ_TRIES; t++)
        g_code_ok = load_code() == 0;
#endif
    return ensure_code();
}

/* The SDK's boot path calls these before uvm2_game_main(), and both live in
 * the cold section, so the wrappers load the CODE file first.  The Makefile
 * passes --wrap for the two names.  The profile build has no cold code and
 * skips them. */
void __real_uvm2_config_boot_combo(void);
void __real_uvm2_options_boot(void);

/* The player's own map of the race's controls: the SDK keeps it (in
 * .conf/VRACER.CFG) and applies it (uvm2_pad_actions); the page that changes
 * it is this program's (controls_page), because the SDK's own does not fit
 * this program's command lists.  The SDK calls this before the game's main. */
/* What the calibration screen draws while a STAGE row is selected: where
 * this game's picture and HUD are, so the picture can be fitted under a
 * printed overlay.  The edge of the +-127 field, the line between the HUD
 * and the race's picture, the map's box, the boxes of the readouts (the top
 * row: SPD, the speed, TIME, the time, the lap's clock; under it the place,
 * the gear, the finished lap), the engine-speed bar with its marks at
 * 14,000, 15,000 and 17,000 (draw_hud's places; README, the HUD) and the
 * player's car.  Polylines
 * { n, x, y, ... } in screen units times 127, a 0 at the end. */
#define SR(v) ((int16_t)((v) * 127))
#define SR_BOX(x0, x1, y0, y1) 5, SR(x0), SR(y0), SR(x1), SR(y0), SR(x1), SR(y1), SR(x0), SR(y1), SR(x0), SR(y0)
static const int16_t g_stage_ref[] = {
    SR_BOX(-127, 127, -127, 127),
    2, SR(-127), SR(63), SR(127), SR(63),
    SR_BOX(-122, -86, 64, 126),
    SR_BOX(-79, -60, 112, 120), SR_BOX(-54, -35, 112, 120),
    SR_BOX(-23, 2, 112, 120),   SR_BOX(8, 21, 112, 120),
    SR_BOX(35, 85, 112, 120),
    SR_BOX(-79, -60, 96, 104),  SR_BOX(-23, -10, 96, 104),
    SR_BOX(35, 85, 96, 104),
    2, SR(-78), SR(86), SR(112), SR(86),
    2, SR(60), SR(84), SR(60), SR(88),
    2, SR(77), SR(82), SR(77), SR(90),
    2, SR(112), SR(82), SR(112), SR(90),
    /* the player's car in the view the race starts in, on a straight: the
     * two rear tyres, the body between them and the wing's top edge (the
     * game's picture at 126 by 108 units a pixel, draw_block.c; centred
     * and its tyres 4 units taller after photographs of the tube under an
     * overlay, 2026-12-28) */
    SR_BOX(-41, -21, -78, -50), SR_BOX(21, 41, -78, -50),
    SR_BOX(-21, 21, -70, -50),
    2, SR(-21), SR(-46), SR(21), SR(-46),
    0 };

/* The game's settings file read at start-up: how many reads it took before
 * the card answered (0 none did, or there is no file), and what the first
 * failed one said (FatFs's result and the SDK's step), for the log.
 *
 * On the console (2026-12-28, SDK 1.5.1) a plain start left the controls and
 * the stage at their defaults while the console-wide settings were applied,
 * and opening the calibration screen brought both back: the game's file was
 * not read here, right after the code file's long read, and was read later.
 * So the file is read first until the card answers, then loaded. */
static uint8_t g_cfg_tries;
static uint8_t g_cfg_fres, g_cfg_step;
static uint16_t g_cfg_bytes;    /* what that read returned */
static uint16_t g_cfg_after;    /* stage width right after the load: was it applied then? */
extern volatile int32_t uvm2_boot_combo;

void uvm2_game_settings(void)
{
    unsigned char probe[1024];   /* a file larger than the buffer reads as 0 */
    uint32_t t;

    uvm2_config_stage_ref(g_stage_ref);
    uvm2_config_title("VERTEX RACING");
    uvm2_config_game("VRACER", UVM2_SETTING_BUTTONS | UVM2_SETTING_STAGE);
    uvm2_config_buttons("SHIFT DOWN", "SHIFT UP", "VIEW", "PAUSE");
    uvm2_config_stick("STEER", "GAS", "BRAKE");
    for (t = 1; t <= 8u; t++) {
        uint64_t until;

        uint32_t got = uvm2_sd_read(".conf/VRACER.CFG", probe, sizeof probe);

        if (got != 0u) {
            g_cfg_tries = (uint8_t)t;
            g_cfg_bytes = (uint16_t)got;
            break;
        }
        if (t == 1u) {
            g_cfg_fres = (uint8_t)uvm2_sd_diag.fresult;
            g_cfg_step = (uint8_t)uvm2_sd_diag.step;
        }
        for (until = uvm2_now_us() + 20000u; uvm2_now_us() < until; )
            ;
    }
    uvm2_config_load();
    g_cfg_after = (uint16_t)uvm2_stage[0][0];
}

/* The controls page, opened from the options' CONTROLS row (live_step).
 * Six lines, the race's controls, each with the button or stick end it is
 * on.  The stick up and down picks a line; there a button pressed is given
 * to that control, and the stick sideways steps it through the six inputs.
 * The control that had the input takes this one's old one, so each keeps
 * one.  Any button on DEFAULTS puts them back, on BACK returns to the
 * options and saves the map.  The menus are not changed by any of this
 * (phys_button).  Core 0 runs it a game frame at a time (controls_step);
 * core 1 draws it (draw_controls). */
#define CTL_ROWS   8
static volatile uint8_t g_ctl_open;   /* the page is up, over the options */
static volatile uint8_t g_ctl_sel;
static uint8_t g_ctl_prev;            /* the buttons, last frame */
static uint8_t g_ctl_armed;           /* the stick has been back to rest */
static int32_t g_ctl_start;           /* the map when the page opened */

static void VR_COLD_FN controls_give(int e, int p)
{
    int phys[6], i;
    int32_t m = 0;

    for (i = 0; i < 6; i++)
        phys[i] = uvm2_buttons_phys(i);
    for (i = 0; i < 6; i++)
        if (i != e && phys[i] == p)
            phys[i] = phys[e];
    phys[e] = p;
    for (i = 0; i < 6; i++)
        m = m * 10 + phys[i] + 1;
    uvm2_buttons_set(m);
}

static void VR_COLD_FN controls_open(void)
{
    g_ctl_sel = 0;
    g_ctl_prev = 0x0F;   /* the press that opened it is not one for it */
    g_ctl_armed = 0;
    g_ctl_start = uvm2_setting_buttons;
    g_ctl_open = 1;
}

/* One game frame of the page; x and y are the stick. */
static void VR_COLD_FN controls_step(int x, int y)
{
    uint8_t b = (uint8_t)((phys_button(1) ? 1 : 0) | (phys_button(2) ? 2 : 0) |
                          (phys_button(3) ? 4 : 0) | (phys_button(4) ? 8 : 0));
    uint8_t pressed = (uint8_t)(b & ~g_ctl_prev);
    int sel = g_ctl_sel, sx = 0, sy = 0, i;

    g_ctl_prev = b;
    if (x > -STICK_OFF && x < STICK_OFF && y > -STICK_OFF && y < STICK_OFF) {
        g_ctl_armed = 1;
    } else if (g_ctl_armed && (y > STICK_ON || y < -STICK_ON)) {
        g_ctl_armed = 0;
        sy = y > STICK_ON ? -1 : 1;
    } else if (g_ctl_armed && (x > STICK_ON || x < -STICK_ON)) {
        g_ctl_armed = 0;
        sx = x > STICK_ON ? 1 : -1;
    }
    if (sy) {
        sel = (sel + CTL_ROWS + sy) % CTL_ROWS;
        g_ctl_sel = (uint8_t)sel;
    }
    if (sel < 6 && sx) {
        controls_give(sel, (uvm2_buttons_phys(sel) + 6 + sx) % 6);
        return;
    }
    if (!pressed)
        return;
    if (sel == 7) {
        if (uvm2_setting_buttons != g_ctl_start)
            (void)uvm2_config_save();
        g_ctl_open = 0;
        return;
    }
    if (sel == 6) {
        uvm2_buttons_set(123456);
        return;
    }
    for (i = 0; !(pressed & (1u << i)); i++)
        ;
    controls_give(sel, i);
}

/* This game has no romset zip.  The SDK's loader would return at once, but
 * linking it keeps its card search in SRAM (about 800 bytes), so it is
 * wrapped away (Makefile, --wrap). */
void __wrap_uvm2_romzip_load(void);
void __wrap_uvm2_romzip_load(void)
{
}

/* A CPU fault leaves a record on the card, vertex-racing/FAULT.BIN: 32
 * words (little-endian; layout in fault_record).  The SDK's handler only lights the LED
 * red; this one is put in its place in the vector table (both cores share
 * it), writes the record and then lights the LED the same way.  It runs in
 * SRAM, on a stack of its own choosing (the fault may be the stack's). */
int __real_uvm2_sd_write(const char *path, const unsigned char *data,
                         uint32_t n) __attribute__((weak));
extern uint32_t __StackTop[];
static uint32_t g_fault[32];

static void __attribute__((noreturn, used)) fault_record(uint32_t *sp,
                                                         uint32_t exc_lr)
{
    uint32_t i;

    g_fault[0] = 0x464C5431u;                          /* 'FLT1' */
    g_fault[1] = *(volatile uint32_t *)0xD0000000u;    /* which core */
    g_fault[2] = (uint32_t)sp;
    g_fault[3] = exc_lr;
    g_fault[4] = *(volatile uint32_t *)0xE000ED28u;    /* CFSR */
    g_fault[5] = *(volatile uint32_t *)0xE000ED2Cu;    /* HFSR */
    g_fault[6] = *(volatile uint32_t *)0xE000ED34u;    /* MMFAR */
    g_fault[7] = *(volatile uint32_t *)0xE000ED38u;    /* BFAR */
    /* r0-r3, r12, lr, pc, xpsr as stacked, then what was above them */
    for (i = 0; i < 24u; i++)
        g_fault[8u + i] = ((uint32_t)(sp + i) >= 0x20000000u &&
                           (uint32_t)(sp + i) < 0x20082000u) ? sp[i] : 0;
    if (__real_uvm2_sd_write)
        (void)__real_uvm2_sd_write(VR_DIR "FAULT.BIN",
                                   (const unsigned char *)g_fault,
                                   sizeof g_fault);
    else
        (void)uvm2_sd_write(VR_DIR "FAULT.BIN",
                            (const unsigned char *)g_fault, sizeof g_fault);
    for (;;)
        uvm2_led_rgb(255, 0, 0);
}

static void __attribute__((naked)) fault_entry(void)
{
    __asm volatile(
        "tst lr, #4\n"
        "ite eq\n"
        "mrseq r0, msp\n"
        "mrsne r0, psp\n"
        "mov r1, lr\n"
        "ldr r2, =__StackTop\n"
        "msr msp, r2\n"
        "b fault_record\n");
}

void __wrap_uvm2_config_boot_combo(void)
{
#ifdef M68K_PROFILE
    return;
#else
    /* the vector table is in RAM (VTOR); entry 3 is the hard fault */
    (*(uint32_t **)0xE000ED08u)[3] = (uint32_t)fault_entry | 1u;
    /* With one read only, a start whose first read of the code file failed
     * its check skipped this call, and with it the game's settings (controls
     * and stage at their defaults) and the 2+3 check; the game then read the
     * file again and ran (console 2026-12-29: combo never checked, the
     * settings hook never run).  So the file is read again here.  Should
     * every read fail, the settings are still loaded: that hook is not in
     * the cold section. */
    if (ensure_code_retry())
        __real_uvm2_config_boot_combo();
    else
        uvm2_game_settings();
#endif
}

void __wrap_uvm2_options_boot(void)
{
#ifdef M68K_PROFILE
    return;
#else
    /* Nothing is drawn here: the SDK's USB monitor comes up a step at each
     * frame drawn, and brought up before the game's own start-up it was
     * left with a zeroed handler; the first USB interrupt then faulted
     * (FAULT.BIN of 12-14: the monitor's counted_irq calling address 0). */
    (void)ensure_code_retry();
#endif
}

/* Task 59: put the SDK's PSRAM timing back into nanoseconds at a faster
 * system clock.  RP2350 QMI M1_TIMING (pico-sdk hardware/regs/qmi.h): the
 * extra MIN_DESELECT is in system clock cycles and RXDELAY in half system
 * clock cycles.  The APS6404L datasheet specifies its AC timing in ns (the
 * SDK cites tCEM = 8 us), so the SDK's 4 and 1 are only right at 150 MHz:
 * 4 cycles is 26.7 ns at 150 MHz and 13.3 ns at 300 MHz.  Scale both by
 * UVM2_SYS_MHZ / 150 and leave PAGEBREAK, MAX_SELECT, COOLDOWN and CLKDIV as
 * the SDK set them.  At 150 MHz this is a compile-time no-op. */
static void qmi_retime(void)
{
#if !VR_QMI_SDK && (UVM2_SYS_MHZ > 150)
    const uint32_t scale = (uint32_t)UVM2_SYS_MHZ / 150u;
    uint32_t t = qmi_hw->m[1].timing;
    uint32_t min_deselect =
        (t & QMI_M1_TIMING_MIN_DESELECT_BITS) >> QMI_M1_TIMING_MIN_DESELECT_LSB;
    uint32_t rxdelay =
        (t & QMI_M1_TIMING_RXDELAY_BITS) >> QMI_M1_TIMING_RXDELAY_LSB;

    min_deselect *= scale;
    rxdelay *= scale;
    t &= ~(QMI_M1_TIMING_MIN_DESELECT_BITS | QMI_M1_TIMING_RXDELAY_BITS);
    t |= (min_deselect << QMI_M1_TIMING_MIN_DESELECT_LSB) &
         QMI_M1_TIMING_MIN_DESELECT_BITS;
    t |= (rxdelay << QMI_M1_TIMING_RXDELAY_LSB) & QMI_M1_TIMING_RXDELAY_BITS;
    qmi_hw->m[1].timing = t;
#endif
}

#ifndef VR_CHECK_EVERY
#define VR_CHECK_EVERY 4u
#endif
static uint32_t s_chk_div;

/* One 4 KB step of the running ROM check, on every VR_CHECK_EVERY-th pass.  The bytes
 * come through the uncached alias and the word copy through the cached
 * window; at each 64 KB boundary the two running hashes must equal the pair
 * load_rom() recorded. */
static void rom_check_step(void)
{
    const uint8_t *bytes =
        (const uint8_t *)(uintptr_t)(PSRAM_UNCACHED + VR_ROM_OFF);
    const uint16_t *words =
        (const uint16_t *)(uintptr_t)(PSRAM_CACHED + VR_ROMW_OFF);
    uint32_t i = s_rom_scan * ROM_CHUNK;
    uint32_t k;

    s_rom_scan_bytes = fnv1a32(s_rom_scan_bytes, bytes + i, ROM_CHUNK);
    for (k = 0; k < ROM_CHUNK / 2u; k++)
        s_rom_scan_words = fnv1a32_word(s_rom_scan_words, words[i / 2u + k]);

    s_rom_scan++;
    if ((s_rom_scan % (ROM_BLOCK / ROM_CHUNK)) == 0u) {
        uint32_t blk = s_rom_scan / (ROM_BLOCK / ROM_CHUNK) - 1u;

        if (s_rom_scan_bytes != s_rom_block[blk] ||
            s_rom_scan_words != s_word_block[blk])
            s_romerr++;
        s_rom_scan_bytes = 2166136261u;
        s_rom_scan_words = 2166136261u;
    }
    if (s_rom_scan == ROM_CHUNKS)
        s_rom_scan = 0;
}

static void code_check_step(void)
{
    const uint8_t *unc =
        (const uint8_t *)(uintptr_t)(PSRAM_UNCACHED + VR_COLD_OFF);
    uint32_t off, n;

    if (s_code_chunks == 0u)
        return;
    off = s_code_scan * ROM_CHUNK;
    n = s_code_len - off;
    if (n > ROM_CHUNK)
        n = ROM_CHUNK;
    if (fnv1a32(2166136261u, unc + off, n) != s_code_chunk[s_code_scan]) {
        s_codeerr++;
        if (s_codeerr_first == 0xFFFFFFFFu)
            s_codeerr_first = off;
    }
    if (++s_code_scan == s_code_chunks)
        s_code_scan = 0;
}

#if VR_ROMCHECK_FAULT == 2
/* Test hook: after three seconds of race, flip one byte in the chunk the
 * scanner reads next, so a block completion must report it. */
static void rom_check_fault(void)
{
    if (!s_rom_faulted && g_race_frames >= 180u) {
        volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)
            (PSRAM_UNCACHED + VR_ROM_OFF + s_rom_scan * ROM_CHUNK);

        *p ^= 0x5Au;
        s_rom_faulted = 1;
    }
}
#endif

static void machine_init(void)
{
    m68k_relocate_tables((void *)(uintptr_t)(PSRAM_UNCACHED + VR_JUMP_OFF),
                         (void *)(uintptr_t)(PSRAM_UNCACHED + VR_CYC_OFF));
    md_init_mem(&g_md,
                (const uint8_t *)(uintptr_t)(PSRAM_CACHED + VR_ROM_OFF),
                VR_ROM_BYTES,
                (const uint16_t *)(uintptr_t)(PSRAM_CACHED + VR_ROMW_OFF),
                (uint16_t *)(uintptr_t)(PSRAM_UNCACHED + VR_DRAM_OFF));
    psram_flush();
    /* The tables were written through the uncached alias; read them cached. */
    m68k_relocate_tables((void *)(uintptr_t)(PSRAM_CACHED + VR_JUMP_OFF),
                         (void *)(uintptr_t)(PSRAM_CACHED + VR_CYC_OFF));
    m68k_set_cpu_type(M68K_CPU_TYPE_68000);
#ifdef SVP_XLAT
    /* The build-time geometry translation is part of this image only when
     * make was given ROM=...; the interpreter keeps every other PC. */
    svp_dsp_set_xlat(&g_md.svp, &svp_xlat);
#endif
    md_set_clock(&g_md, now_us, NULL);
    md_set_svp_batch(&g_md, VR_SVP_BATCH);
#if VR_SOUND
    /* zsnd runs the game's own Z80 driver from md's ROM bytes; the callbacks
     * feed it the 68000's sound-side bytes and reads. */
    zsnd_init(&g_zsnd, g_md.rom, g_md.rom_bytes, snd_ym_write, NULL);
    md_set_sound_write_callback(&g_md, snd_m68k_write, NULL);
    md_set_sound_line_callback(&g_md, snd_line, NULL);
    md_set_sound_read_callback(&g_md, snd_read, NULL);
    snd_c1_drain();
    fm_init(&g_fm, UVM2_JACK_RATE);
#endif
}

/* ------------------------------------------------------------------ */
/* race-start state file (engine/genesis/md_state.c)                  */
/* ------------------------------------------------------------------ */

static uint8_t g_state_live;   /* state_path() names the live menus' file */

const char *state_path(void)
{
    /* RACEA.STA as ever for Virtua Racing at the normal level; an E or an H
     * after it for easy and hard; F and the laps' index for Free Run. */
    static char name[] = VR_STATE_NAME "\0\0";
    uint32_t n = VR_STATE_BOX + 1u;

    if (g_state_live)
        return VR_DIR "MODESEL.STA";   /* the game at its mode screen */

    name[VR_STATE_COURSE] = g_course ? (char)('1' + g_course) : 'E';
    name[VR_STATE_BOX] = g_manual ? 'M' : 'A';
    if (g_mode) {
        name[n++] = 'F';
        name[n++] = (char)('0' + g_laps);
    } else if (g_level != 1u) {
        name[n++] = g_level ? 'H' : 'E';
    }
    name[n++] = '.';
    name[n++] = 'S';
    name[n++] = 'T';
    name[n++] = 'A';
    name[n] = 0;
    return name;
}

/* The card's state file, if present and made from this ROM, into DRAM state. */
/* One read of the state file into buf; *hash gets its FNV-1a-32.  Returns 0
 * when the whole file (exactly n bytes) was read. */
static int read_state_pass(uint8_t *buf, uint32_t n, uint32_t *hash)
{
    uvm2_sd_file f;
    uint32_t got = 0;
    uint32_t h = 2166136261u;

    if (!uvm2_sd_open(state_path(), &f))
        return -1;
    if (f.len != n) {
        uvm2_sd_close(&f);
        return -1;
    }
    while (got < n) {
        uint32_t chunk = n - got;
        uint32_t r;

        if (chunk > 4096u)
            chunk = 4096u;
        r = uvm2_sd_next(&f, buf + got, chunk);
        if (r == 0u)
            break;
        h = fnv1a32(h, buf + got, r);
        got += r;
    }
    uvm2_sd_close(&f);
    *hash = h;
    return got == n ? 0 : -1;
}

/* The .STA has no checksum of its own, and a card read during start-up can
 * come back corrupt (seen on the console, 2026-11-28: the cold-code file's
 * hash failed about one start in two in the sound build).  So the file is
 * read twice and used only when both reads agree; up to VR_READ_TRIES pairs. */
static int load_state_file_1(void)
{
    uint8_t *buf = (uint8_t *)(uintptr_t)(PSRAM_UNCACHED + VR_STATE_OFF);
    uint32_t n = md_state_size();
    int t;

    if (n > VR_STATE_MAX)
        return -1;
    for (t = 0; t < VR_READ_TRIES; t++) {
        uint32_t h1, h2;

        if (read_state_pass(buf, n, &h1) != 0)
            return -1;          /* missing or wrong size: not a bad read */
        if (read_state_pass(buf, n, &h2) == 0 && h1 == h2)
            return md_load_state(&g_md, buf, n) == 0 ? 0 : -1;
    }
    return -1;
}

static int load_state_file(void)
{
    int r;
#if VR_SOUND
    uint32_t t0;

    /* Silence for as long as it takes (g_snd_pause); a display pass for
     * core 1 to be out of the chip before the state's sound goes into it. */
    snd_c1_drain();
    g_snd_pause = 1;
    t0 = uvm2_now_us();
    while (uvm2_now_us() - t0 < 25000u)
        ;
#endif
    r = load_state_file_1();
#if VR_SOUND
    g_snd_pause = 0;
#endif
    return r;
}

/* Write race frame 0 to the card.  Returns 0 on success. */
static int VR_COLD_FN save_state_file(void)
{
    uint8_t *buf = (uint8_t *)(uintptr_t)(PSRAM_UNCACHED + VR_STATE_OFF);
    uint32_t n = md_state_size();

    if (n > VR_STATE_MAX)
        return -1;
    md_save_state(&g_md, buf);
    return uvm2_sd_write(state_path(), buf, n) ? 0 : -1;
}

/* The race-start steps after the machine is at race frame 0 or reset. */
/* The game's lap times (docs/research/menus.md): four bytes a lap from
 * 0xFFD204, a zero and the minutes, seconds and hundredths in BCD, written
 * as each lap is finished.  The HUD shows a new one for four seconds; a
 * finished Free Run lists them. */
#define RAM_LAP_TIMES 0xD204u
#define LAPS_MAX      20u
#define PHASE_FREE    124u   /* a Free Run on the track */
static volatile uint32_t g_lap_flash;   /* 0x00mmsshh, 0: nothing to show */
static uint32_t g_lap_flash_end;
static uint32_t g_laps_seen;

/* The options' HUD row.  MINIMAL is the HUD of 1.0.2, its readouts moved to
 * the places they have at every level (draw_hud).  MEDIUM adds the lap's
 * running time in the upper right corner (with the finished lap's time
 * under it for four seconds) and the tachometer's 14,000 tick.  FULL also
 * names the speed and the time.  The game's lap clock is three bytes at
 * 0xFFD866: the minutes, then the seconds and the frames, each counting up
 * from -60 to 0 (the game copies them to the lap table at 0x2B5F8, frames
 * as hundredths). */
#define RAM_LAP_CLOCK 0xD866u
#define LAP_NOW_VALID 0x80000000u
#define HUD_FILE      VR_DIR "HUD.DAT"
#define HUD_MINIMAL 0u
#define HUD_MEDIUM  1u
#define HUD_FULL    2u
static volatile uint8_t g_hud;                 /* HUD_MINIMAL .. HUD_FULL */
static uint8_t g_hud_saved;
static volatile uint32_t g_lap_now;            /* LAP_NOW_VALID | 0x00mmsshh */
static volatile uint32_t g_hud_cyc;           /* the lap times' bus cycles: the
                                                * window's largest (the log) */

static uint32_t to_bcd(uint32_t v)
{
    return (v / 10u) << 4 | v % 10u;
}

static void VR_COLD_FN hud_load(void)
{
    uvm2_sd_file f;
    uint8_t b = 0;

    if (uvm2_sd_open(HUD_FILE, &f) && f.len == 1u &&
        uvm2_sd_next(&f, &b, 1u) == 1u)
        g_hud = b <= HUD_FULL ? b : HUD_MINIMAL;
    g_hud_saved = g_hud;
}

static void VR_COLD_FN hud_save(void)
{
    uint8_t b = g_hud;

    if (b != g_hud_saved && uvm2_sd_write(HUD_FILE, &b, 1u))
        g_hud_saved = b;
}
static volatile uint8_t g_res_lap[LAPS_MAX][3];
static volatile uint8_t g_res_n, g_res_course;

static void lap_watch(void)
{
    if (g_lap_flash != 0u && g_race_frames >= g_lap_flash_end)
        g_lap_flash = 0;
    if (g_laps_seen < LAPS_MAX) {
        uint32_t a = RAM_LAP_TIMES + 4u * g_laps_seen;
        uint32_t t = (uint32_t)md_ram8(&g_md, a + 1u) << 16 |
                     (uint32_t)md_ram8(&g_md, a + 2u) << 8 |
                     md_ram8(&g_md, a + 3u);

        if (t != 0u) {
            g_laps_seen++;
            g_lap_flash = t;
            g_lap_flash_end = g_race_frames + 240u;
        }
    }
    {
        uint32_t m = md_ram8(&g_md, RAM_LAP_CLOCK);
        uint32_t sec = (uint8_t)(md_ram8(&g_md, RAM_LAP_CLOCK + 1u) + 60u);
        uint32_t fr = (uint8_t)(md_ram8(&g_md, RAM_LAP_CLOCK + 2u) + 60u);

        if (m > 9u)
            m = 9;
        if (sec > 59u)
            sec = 59;
        if (fr > 59u)
            fr = 59;
        g_lap_now = LAP_NOW_VALID | m << 16 | to_bcd(sec) << 8 |
                    to_bcd(fr * 5u / 3u);
    }
}

static void VR_COLD_FN race_reset(void)
{
    g_lap_flash = 0;
    g_laps_seen = 0;
    g_lap_now = 0;
    md_discard_scene(&g_md);
    g_last_scene_done = md_scene_count(&g_md);
    g_race_frames = 0;
    /* Task 85: every race starts in auto (or at VR_CUT_START's fixed value);
     * core 1 resets the auto cut to 16 when it sees the reset below. */
    g_cut = VR_CUT_START_INDEX;
#if VR_DUAL
    /* Task 81: clear the scene pipeline before the reset flag, so core 1
     * sees a zeroed scene_gen with the new generation. */
    g_mail.scene_gen = 0;
    g_mail.shown_gen = 0;
    g_mail.slot_gen[0] = 0;
    g_mail.slot_gen[1] = 0;
    __asm volatile ("dmb" ::: "memory");
    g_mail.reset_gen++;   /* core 1 drops the block it still shows */
#else
    g_have_block = 0;
    g_block_len = 0;
#endif
}

/* Load the menu's race-start file.  Returns 0 when the race is at frame 0. */
/* ------------------------------------------------------------------ */
/* the ranking tables on the card (docs/research/attract.md)          */
/* ------------------------------------------------------------------ */

/* The game's three course tables and its best laps are 0x258 bytes of work
 * RAM that it fills from the ROM at reset; a race-start state file carries
 * that copy too.  The cart keeps its own copy in vertex-racing/SCORES.DAT: read at
 * start-up, written back into work RAM whenever a race or the demo starts,
 * and saved when the game has changed the table (a finished race). */
#define RAM_SCORES    0xFA08u
#define SCORES_BYTES  0x258u
#define SCORES_ROWS   (SCORES_BYTES / 8u)
#define VR_SCORES_OFF 0x60F000u
#define g_scores ((uint8_t *)(uintptr_t)(PSRAM_UNCACHED + VR_SCORES_OFF))
/* The game's screen bytes: phase 1 in a race, 0 from the end of the goal
 * sequence, 11 once the result is over; screen 13 with phase 0 is the name
 * entry. */
#define RAM_PHASE     0xFFB9u
#define RAM_SCREEN    0xFFBCu
#define PHASE_RACE    1u
#define PHASE_OVER    11u
#define SCREEN_NAME   13u
/* The name entry's own bytes. */
#define RAM_NAME_BUF  0x2E9Eu   /* three characters, spaces until chosen */
#define RAM_NAME_CUR  0x2EA3u   /* 0-25 A-Z, 26 '.', 27 delete, 28 end */
#define RAM_NAME_HOLD 0x2EA9u   /* 120 during the entry, counts down after END */
#define RAM_NAME_SECS 0x2EAAu   /* BCD seconds left, from 30 */

static uint8_t g_scores_have;   /* g_scores holds a table */

static const char *scores_path(void)
{
    return VR_SCORE_TEST ? VR_DIR "SCORETST.DAT" : VR_DIR "SCORES.DAT";
}

static void VR_COLD_FN scores_load(void)
{
    uvm2_sd_file f;
    uint32_t got = 0;

    g_scores_have = 0;
    if (!uvm2_sd_open(scores_path(), &f))
        return;
    if (f.len == SCORES_BYTES) {
        while (got < SCORES_BYTES) {
            uint32_t r = uvm2_sd_next(&f, g_scores + got, SCORES_BYTES - got);

            if (r == 0u)
                break;
            got += r;
        }
    }
    uvm2_sd_close(&f);
    g_scores_have = got == SCORES_BYTES;
}

/* Put the card's table into the machine (after a reset's own fill or a state
 * load). */
static void VR_COLD_FN scores_apply(void)
{
    uint32_t k;

    if (g_scores_have)
        for (k = 0; k < SCORES_BYTES; k++)
            g_md.ram[RAM_SCORES + k] = g_scores[k];
#if VR_SCORE_TEST
    {
        /* Test build: every stored time is 9 minutes or more, so any
         * finished race enters the table. */
        uint32_t i;

        for (i = 0; i < SCORES_ROWS; i++)
            g_md.ram[RAM_SCORES + 8u * i + 5u] = 9u;
    }
#endif
}

/* Save the machine's table if the game changed it. */
static void VR_COLD_FN scores_keep(void)
{
    uint32_t k, same = g_scores_have;

    for (k = 0; k < SCORES_BYTES; k++) {
        if (g_scores[k] != g_md.ram[RAM_SCORES + k])
            same = 0;
        g_scores[k] = g_md.ram[RAM_SCORES + k];
    }
    if (same)
        return;
    g_scores_have = 1;
    (void)uvm2_sd_write(scores_path(), g_scores, SCORES_BYTES);
}

static int name_entry_active(void)
{
    return md_ram8(&g_md, RAM_SCREEN) == SCREEN_NAME &&
           md_ram8(&g_md, RAM_PHASE) == 0u;
}

/* ------------------------------------------------------------------ */
/* the recorded demo                                                  */
/* ------------------------------------------------------------------ */
/* The attract mode costs more than a race, so the first DEMO is recorded as
 * the game runs it and later ones are played from the card: the converted
 * pictures with their frame numbers, the 68000's writes to the sound side
 * (the Z80 driver and the FM run as always) and the ranking page.  The
 * recording is ROM-derived: it lives on the user's card only.
 *
 *   vertex-racing/DEMOn.REC   32-byte header, events, pictures (one chunk fits the
 *                      PSRAM window; chunks end in the game's 2D screens)
 *   vertex-racing/DEMO.IDX    magic and the number of chunks, written last
 *
 * Event, 8 bytes: frame u16, line u16 (bit 15: address 0xA1xxxx), address
 * u16, data u8, kind u8 (0 sound write, 1 ranking page in data).
 * Picture: frame u16, length u16, the block, padded to 4 bytes. */
#define VR_REC_MAGIC  0x32445256u   /* "VRD2" */
#define ROM_SCORES    0x363F6u      /* the table the game's reset copies */
#define VR_REC_FRAMES 10193u   /* the fourth title starts: one whole cycle */
#define VR_REC_HDR    32u
#define VR_REC_SPLIT  (300u * 1024u)   /* one title and flyover a chunk */
#ifndef VR_REC_END
#define VR_REC_END VR_REC_FRAMES   /* a shorter recording, for tests */
#endif

static uint32_t ranking_code(void);

static const char *VR_COLD_FN rec_path(uint32_t chunk)
{
    static char path[] = VR_DIR "DEMO0.REC";

    path[VR_DIR_LEN + 4u] = (char)('0' + chunk % 10u);
    return path;
}

static void rec_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint32_t rec_get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
           (uint32_t)p[3] << 24;
}

static void VR_COLD_FN rec_begin(void)
{
    g_rec->ok = 1;
    g_rec->p_used = 0;
    g_rec->s_used = 0;
    g_rec->chunk = 0;
    g_rec->first_frame = 0;
    g_rec->empties = 0;
    g_rec->rank_last = 0;
    g_rec->show = 0;
    g_rec->rank = 0;
}

static void VR_COLD_FN rec_event(uint32_t frame, uint32_t line, uint32_t addr,
                                 uint32_t data, uint32_t kind)
{
    uint8_t *e;

    if (g_rec->s_used + 8u > VR_REC_S_MAX - VR_REC_HDR) {
        g_rec->ok = 0;
        return;
    }
    e = g_rec_s + VR_REC_HDR + g_rec->s_used;
    e[0] = (uint8_t)frame; e[1] = (uint8_t)(frame >> 8);
    e[2] = (uint8_t)line; e[3] = (uint8_t)(line >> 8);
    e[4] = (uint8_t)addr; e[5] = (uint8_t)(addr >> 8);
    e[6] = (uint8_t)data; e[7] = (uint8_t)kind;
    g_rec->s_used += 8u;
}

#if VR_SOUND
/* One 68000 byte for the sound side, before zsnd takes it.  A byte for the
 * driver's data area that is there already changes nothing and is left out
 * (the game rewrites its 60-byte command area every frame). */
static void VR_COLD_FN rec_sound(uint16_t line, uint32_t addr, uint8_t data)
{
    uint32_t a = addr & 0xFFFFFFu;

    if (!g_rec->ok)
        return;
    if (a >= 0xA00000u && a < 0xA10000u && (a & 0x1FFFu) >= 0x1000u &&
        !(a >= 0xA04000u && a <= 0xA04003u)) {
        if (g_zsnd.def_n != 0u) {
            zsnd_sync(&g_zsnd);
            g_zsnd.line = line;
        }
        if (g_zsnd.zram[a & 0x1FFFu] == data)
            return;
    }
    rec_event(g_race_frames, (uint32_t)line | ((a >> 16) & 1u) << 15, a,
              data, 0u);
}
#endif

/* Core 0: a scene went to a slot. */
static void VR_COLD_FN rec_scene(uint32_t slot, uint32_t n)
{
    g_rec->slot_frame[slot & 1u] = g_race_frames;
    g_rec->empties = n == 0u ? g_rec->empties + 1u : 0u;
}

/* Core 1: the slot's picture is converted. */
static void VR_COLD_FN rec_picture(const uint8_t *block, uint32_t len,
                                   uint32_t slot)
{
    uint32_t used = g_rec->p_used;
    uint32_t frame = g_rec->slot_frame[slot & 1u];
    uint8_t *p = g_rec_p + used;
    uint32_t i;

    if (!g_rec->ok || len > BLOCK_MAX)
        return;
    if (used + 4u + len + 4u > VR_REC_P_MAX)
        return;   /* core 0 closes the chunk before this happens */
    p[0] = (uint8_t)frame; p[1] = (uint8_t)(frame >> 8);
    p[2] = (uint8_t)len; p[3] = (uint8_t)(len >> 8);
    for (i = 0; i < len; i++)
        p[4u + i] = block[i];
    __asm volatile ("dmb" ::: "memory");
    g_rec->p_used = used + 4u + ((len + 3u) & ~3u);
}

/* Write the chunk.  Core 1 has converted everything first, so the picture
 * bytes are whole. */
static void VR_COLD_FN rec_close(uint32_t last)
{
    uint8_t *h = g_rec_s;
    uint32_t t0 = uvm2_now_us();

#if VR_DUAL
    while ((g_mail.slot_gen[0] != 0u || g_mail.slot_gen[1] != 0u) &&
           uvm2_now_us() - t0 < 2000000u)
        __asm volatile ("dmb" ::: "memory");
#endif
    rec_put32(h, VR_REC_MAGIC);
    rec_put32(h + 4u, g_rec->chunk);
    rec_put32(h + 8u, g_rec->s_used);
    rec_put32(h + 12u, g_rec->p_used);
    rec_put32(h + 16u, g_rec->first_frame);
    rec_put32(h + 20u, g_race_frames);
    rec_put32(h + 24u, last);
    rec_put32(h + 28u, 0u);
    if (!uvm2_sd_write2(rec_path(g_rec->chunk), g_rec_s,
                        VR_REC_HDR + g_rec->s_used, g_rec_p, g_rec->p_used)) {
        g_rec->ok = 0;
        return;
    }
    g_rec->chunk++;
    g_rec->s_used = 0;
    g_rec->p_used = 0;
    g_rec->first_frame = g_race_frames;
    g_rec->empties = 0;
    if (last) {
        rec_put32(h, VR_REC_MAGIC);
        rec_put32(h + 4u, g_rec->chunk);
        if (!uvm2_sd_write(VR_DIR "DEMO.IDX", h, 8u))
            g_rec->ok = 0;
    }
    g_last_frame_us = 0;
}

/* Core 0, after every demo frame.  1 when the recording is complete. */
static int VR_COLD_FN rec_frame(void)
{
    uint32_t code;

    if (!g_rec->ok)
        return 0;
    code = ranking_code();
    if (code != g_rec->rank_last) {
        g_rec->rank_last = code;
        rec_event(g_race_frames, 225u, 0u, code, 1u);
    }
    if (g_race_frames >= VR_REC_END) {
        rec_close(1u);
        return g_rec->ok ? 1 : 0;
    }
    if ((g_rec->p_used >= VR_REC_SPLIT && g_rec->empties >= 20u) ||
        g_rec->p_used > VR_REC_P_MAX - 4u * (BLOCK_MAX + 8u) ||
        g_rec->s_used > VR_REC_S_MAX - VR_REC_HDR - 8192u ||
        g_rec->chunk >= 9u)
        rec_close(g_rec->chunk >= 9u ? 1u : 0u);
    return 0;
}

static int VR_COLD_FN play_read(uvm2_sd_file *f, uint8_t *dst, uint32_t n)
{
    uint32_t got = 0;

    while (got < n) {
        uint32_t chunk = n - got;
        uint32_t r;

        if (chunk > 4096u)
            chunk = 4096u;
        r = uvm2_sd_next(f, dst + got, chunk);
        if (r == 0u)
            return -1;
        got += r;
    }
    return 0;
}

/* Where a picture that is still up is kept while the next chunk is read
 * over the one it came from: the top of the pictures' area, which no chunk
 * reaches (play_load refuses one that would). */
#define VR_REC_HOLD_OFF (VR_REC_P_MAX - BLOCK_MAX)

static uint32_t demo_sega(uint32_t f);

static int VR_COLD_FN play_load(uint32_t chunk)
{
    uvm2_sd_file f;
    uint32_t s_bytes, p_bytes;
    uint32_t held = 0;
    int ok = -1;

    /* The SEGA logo's last polygons stay up through its 2D seconds
     * (play_pass).  The third logo of the cycle straddles two chunks: its
     * held picture went with the first and "SEGA" in the menu font stood in
     * for it (seen on the console, 12-12). */
    if (chunk != 0u && demo_sega(g_race_frames) == 1u) {
        uint32_t w = g_rec->show, len = w & 0x1FFFu, k;
        const uint8_t *b = g_rec_p + ((w >> 13) << 2);

        if (len > 2u && len <= BLOCK_MAX) {
            for (k = 0; k < len; k++)
                g_rec_p[VR_REC_HOLD_OFF + k] = b[k];
            held = (VR_REC_HOLD_OFF >> 2) << 13 | len;
        }
    }
    g_rec->show = held;
    if (!uvm2_sd_open(rec_path(chunk), &f))
        return -1;
    if (play_read(&f, g_rec_s, VR_REC_HDR) == 0 &&
        rec_get32(g_rec_s) == VR_REC_MAGIC &&
        rec_get32(g_rec_s + 4u) == chunk) {
        s_bytes = rec_get32(g_rec_s + 8u);
        p_bytes = rec_get32(g_rec_s + 12u);
        if (s_bytes <= VR_REC_S_MAX - VR_REC_HDR &&
            p_bytes <= VR_REC_HOLD_OFF &&
            f.len == VR_REC_HDR + s_bytes + p_bytes &&
            play_read(&f, g_rec_s + VR_REC_HDR, s_bytes) == 0 &&
            play_read(&f, g_rec_p, p_bytes) == 0) {
            g_rec->s_used = s_bytes;
            g_rec->p_used = p_bytes;
            g_rec->first_frame = rec_get32(g_rec_s + 16u);
            g_rec->end_frame = rec_get32(g_rec_s + 20u);
            g_rec->last = rec_get32(g_rec_s + 24u);
            g_rec->chunk = chunk;
            g_rec->s_pos = 0;
            g_rec->p_pos = 0;
            ok = 0;
        }
    }
    uvm2_sd_close(&f);
    g_last_frame_us = 0;
    return ok;
}

/* 0 when the card has a whole recording and its first chunk is loaded. */
static int VR_COLD_FN play_begin(void)
{
    uvm2_sd_file f;
    uint8_t h[8];
    uint32_t k;
    int have = 0;

    g_rec->ok = 0;
    g_rec->show = 0;
    g_rec->rank = 0;
    if (!uvm2_sd_open(VR_DIR "DEMO.IDX", &f))
        return -1;
    if (f.len == 8u && play_read(&f, h, 8u) == 0 &&
        rec_get32(h) == VR_REC_MAGIC && rec_get32(h + 4u) != 0u)
        have = 1;
    uvm2_sd_close(&f);
    if (!have || play_load(0u) != 0)
        return -1;
    if (!g_scores_have) {
        /* No table on the card yet: the game's own, from the ROM. */
        for (k = 0; k < SCORES_BYTES; k++)
            g_scores[k] = g_md.rom[ROM_SCORES + k];
    }
    return 0;
}

/* The demo runs the SEGA logo, a flyover, "V.R." and the title three times
 * in 10,193 frames; the logo starts at these frames (the picture command 5,
 * docs/research/attract.md) and the flyover's first picture comes within
 * 800.  Between pictures the screen is 2D: the logo then, "V.R." later. */
static uint32_t demo_sega(uint32_t f)
{
    if (f < 31u)
        return 2u;   /* before the first logo: nothing */
    return f < 831u || (f >= 3413u && f < 4213u) ||
           (f >= 6798u && f < 7598u);
}

/* One frame of the recording: its sound bytes line by line, then the
 * picture that is due.  Core 1 draws what g_rec->show points at. */
static void VR_COLD_FN play_pass(void)
{
    int held = phys_button(1) || phys_button(2) ||
               phys_button(3) || phys_button(4);
    uint32_t f = g_race_frames;
    uint32_t i, show;

    if (g_demo == DEMO_PLAY && !held) {
        g_demo = DEMO_PLAY + 1u;
    } else if (g_demo == DEMO_PLAY + 1u && held) {
        g_rec->show = 0;
        g_demo = 0;
        g_over = SCR_MODE;
        g_menu_prev = 0xFF;
        return;
    }
    g_snd_mute = 0;
    sound_frame_begin();
    for (i = 0; i < 262u; i++) {
        uint32_t line = (225u + i) % 262u;

        while (g_rec->s_pos < g_rec->s_used) {
            const uint8_t *e = g_rec_s + VR_REC_HDR + g_rec->s_pos;
            uint32_t ef = (uint32_t)e[0] | (uint32_t)e[1] << 8;
            uint32_t el = (uint32_t)e[2] | (uint32_t)e[3] << 8;

            if (ef > f || (ef == f && ((el & 0x7FFFu) + 262u - 225u) % 262u > i))
                break;
            if (e[7] == 1u) {
                g_rec->rank = e[6];
            }
#if VR_SOUND
            else {
                snd_m68k_write(NULL, (uint16_t)f, (uint16_t)line,
                               ((el & 0x8000u) ? 0xA10000u : 0xA00000u) |
                               (uint32_t)e[4] | (uint32_t)e[5] << 8, e[6]);
            }
#endif
            g_rec->s_pos += 8u;
        }
#if VR_SOUND
        snd_line(NULL, (uint16_t)line);
#endif
    }
    sound_frame_end();
    show = g_rec->show;
    while (g_rec->p_pos + 4u <= g_rec->p_used) {
        const uint8_t *p = g_rec_p + g_rec->p_pos;
        uint32_t pf = (uint32_t)p[0] | (uint32_t)p[1] << 8;
        uint32_t len = (uint32_t)p[2] | (uint32_t)p[3] << 8;

        if (pf > f + 1u)
            break;
        /* The game's SEGA logo is polygons that come together and then a
         * 2D picture: the last of the polygons stays up through that. */
        if (!(demo_sega(f) && (len <= 2u || (p[4] | p[5]) == 0u)))
            show = ((g_rec->p_pos + 4u) >> 2) << 13 | len;
        g_rec->p_pos += 4u + ((len + 3u) & ~3u);
    }
    if (show != g_rec->show)
        g_rec->show = show;
    g_page = (uint8_t)demo_sega(f);
    g_race_frames++;
    if (g_race_frames >= g_rec->end_frame) {
        uint32_t next = g_rec->last ? 0u : g_rec->chunk + 1u;

        if (next == 0u) {
            /* Round again: the sound side from reset, as it was recorded. */
            machine_init();
            g_race_frames = 0;
        }
        if (play_load(next) != 0) {
            g_demo = 0;
            g_over = SCR_MODE;
            g_menu_prev = 0xFF;
            return;
        }
    }
    {
        uint32_t t = uvm2_now_us();

        if (g_last_frame_us != 0u) {
            uint32_t due = g_last_frame_us + VR_FRAME_MIN_US;

            while ((int32_t)(uvm2_now_us() - due) < 0) { }
            t = uvm2_now_us();
            if (t - due <= 2u * VR_FRAME_MIN_US)
                t = due;
        }
        g_last_frame_us = t;
    }
}

static int VR_COLD_FN restart_race(void)
{
    if (load_state_file() != 0)
        return -1;
    scores_apply();
    if (VR_SKIP)
{
        /* The race's skips, set again by every picture command: the goal
         * sequence and the result after a finished race use other commands
         * and stall with the race's mask (docs/research/attract.md). */
        md_set_svp_skip(&g_md, SVP_SKIP_RASTER | SVP_SKIP_BLIT);
        md_set_svp_autoskip(&g_md, 1);
    }
    race_reset();
    return 0;
}

/* ------------------------------------------------------------------ */
/* drawing                                                            */
/* ------------------------------------------------------------------ */

static uint16_t ram_speed(void)
{
    return (uint16_t)((uint16_t)md_ram8(&g_md, RAM_SPEED) << 8 |
                      md_ram8(&g_md, RAM_SPEED + 1u));
}

static uint16_t ram_rpm(void)
{
    return (uint16_t)((uint16_t)md_ram8(&g_md, RAM_RPM) << 8 |
                      md_ram8(&g_md, RAM_RPM + 1u));
}

/* The course map (draw_block.h).  The game keeps 16 car records of 0x100
 * bytes from 0xFF9000, the player first; each has its world X and Z (+0x2E
 * and +0x32, s16, the same units for every car) and a pointer to the line the
 * car follows (+0x18, u32): a ROM table with one record of four s16 (X, Z and
 * two more) for each segment of the lap, followed by its first 16 records
 * again (docs/research/hud-ram.md).  The player's line is the outline, so the
 * whole course is on the map from the first frame of a race, on any course;
 * its bounding box gives the map's centre and scale. */
#define RAM_CARS     0x9000u
#define CAR_LINE     0x18u
#define CAR_X        0x2Eu
#define CAR_Z        0x32u
#define MAP_HALF_W   18
#define MAP_HALF_H   31
#define MAP_WRAP     16u

/* The map does not fit in SRAM: uncached PSRAM, in the free window at
 * 0x600000..0x610000.  Core 0 writes 32 bytes a frame and core 1 reads about
 * 100 a picture. */
#define VR_MAP_OFF   0x604000u
#define g_map (*(vr_map_t *)(uintptr_t)(PSRAM_UNCACHED + VR_MAP_OFF))

static int ram_s16(uint32_t a)
{
    return (int16_t)((uint16_t)md_ram8(&g_md, a) << 8 | md_ram8(&g_md, a + 1u));
}

static int8_t map_clamp(int v, int lim)
{
    if (v > lim)
        v = lim;
    if (v < -lim)
        v = -lim;
    return (int8_t)v;
}

static void map_reset(void)
{
    g_map.ncars = 0;
    g_map.nseg = 0;
    g_map.line = 0;
    g_map.cx = g_map.cz = 0;
    g_map.k = 0;
}

static int rom_s16(uint32_t a)
{
    const uint8_t *p = (const uint8_t *)(uintptr_t)(PSRAM_UNCACHED + VR_ROM_OFF);

    return (int16_t)((uint16_t)p[a] << 8 | p[a + 1u]);
}

/* Read the outline from the line table at `line`.  The lap's length is where
 * the table starts again.  A pointer that is not such a table leaves the map
 * without an outline. */
static void VR_COLD_FN map_load(uint32_t line)
{
    uint32_t n, i, k;
    int x0, x1, z0, z1, hw, hh;

    g_map.nseg = 0;
    g_map.line = line;
    if ((line & 1u) || line == 0u ||
        line > VR_ROM_BYTES - (VR_MAP_SEGS + MAP_WRAP) * 8u)
        return;
    for (n = 32u; n < VR_MAP_SEGS; n++) {
        for (i = 0; i < MAP_WRAP * 8u; i += 8u)
            if (rom_s16(line + i) != rom_s16(line + n * 8u + i) ||
                rom_s16(line + i + 2u) != rom_s16(line + n * 8u + i + 2u))
                break;
        if (i == MAP_WRAP * 8u)
            break;
    }
    if (n == VR_MAP_SEGS)
        return;
    x0 = x1 = rom_s16(line);
    z0 = z1 = rom_s16(line + 2u);
    for (i = 1; i < n; i++) {
        int x = rom_s16(line + i * 8u), z = rom_s16(line + i * 8u + 2u);

        if (x < x0) x0 = x;
        if (x > x1) x1 = x;
        if (z < z0) z0 = z;
        if (z > z1) z1 = z;
    }
    hw = (x1 - x0) / 2 + 1;
    hh = (z1 - z0) / 2 + 1;
    k = (uint32_t)(MAP_HALF_W << 16) / (uint32_t)hw;
    if (k > (uint32_t)(MAP_HALF_H << 16) / (uint32_t)hh)
        k = (uint32_t)(MAP_HALF_H << 16) / (uint32_t)hh;
    if (k > 0xFFFFu)
        k = 0xFFFFu;
    g_map.cx = (int16_t)((x0 + x1) / 2);
    g_map.cz = (int16_t)((z0 + z1) / 2);
    g_map.k = (uint16_t)k;
    for (i = 0; i < n; i++) {
        g_map.seg[i][0] = map_clamp(
            ((rom_s16(line + i * 8u) - g_map.cx) * (int)k) >> 16, MAP_HALF_W);
        g_map.seg[i][1] = map_clamp(
            ((rom_s16(line + i * 8u + 2u) - g_map.cz) * (int)k) >> 16,
            MAP_HALF_H);
    }
    g_map.nseg = (uint16_t)n;
}

static void map_update(void)
{
    uint32_t line = (uint32_t)(uint16_t)ram_s16(RAM_CARS + CAR_LINE) << 16 |
                    (uint16_t)ram_s16(RAM_CARS + CAR_LINE + 2u);
    int cx, cz, k;
    unsigned i;

    if (line != g_map.line && g_code_ok)
        map_load(line);
    cx = g_map.cx;
    cz = g_map.cz;
    k = g_map.k;
    for (i = 0; i < VR_MAP_CARS; i++) {
        uint32_t rec = RAM_CARS + i * 0x100u;

        if (i != 0u && ram_s16(rec + CAR_X) == 0 && ram_s16(rec + CAR_Z) == 0) {
            /* No car in this record (a Free Run has only the player): the
             * fifteen of them drawn on one spot made a bright dot. */
            g_map.car[i][0] = VR_MAP_NO_CAR;
            g_map.car[i][1] = 0;
            continue;
        }
        g_map.car[i][0] = map_clamp(
            ((ram_s16(rec + CAR_X) - cx) * k) >> 16, MAP_HALF_W);
        g_map.car[i][1] = map_clamp(
            ((ram_s16(rec + CAR_Z) - cz) * k) >> 16, MAP_HALF_H);
    }
    g_map.ncars = VR_MAP_CARS;
}

#if VR_DUAL
/* Task 77: the two PSRAM polygon slots.  Core 0 writes through the uncached
 * alias; core 1 drops that range from the XIP cache and reads it cached. */
static uint32_t slot_off(uint32_t slot)
{
    return slot ? VR_POLYS2_OFF : VR_POLYS_OFF;
}

static uint8_t *slot_uncached(uint32_t slot)
{
    return (uint8_t *)(uintptr_t)(PSRAM_UNCACHED + slot_off(slot));
}

static const vec_poly_t *slot_cached(uint32_t slot)
{
    return (const vec_poly_t *)(uintptr_t)(PSRAM_CACHED + slot_off(slot));
}
#endif /* VR_DUAL */

/* The HUD's second number: the position, or in Free Run the lap being
 * driven (the player's lap counter at 0xFF902C counts finished laps, -1
 * before the line is first crossed). */
static uint32_t hud_pos(void)
{
    int lap;

    if (!g_mode)
        return md_ram8(&g_md, RAM_POSITION);
    lap = (int8_t)md_ram8(&g_md, 0x902Du) + 1;
    return (uint32_t)(lap < 1 ? 1 : lap);
}

/* Manual gearbox?  The game's byte is only set in a Virtua Racing race; a
 * Free Run has the cart's own choice. */
static uint32_t hud_gearbox(void)
{
    return g_mode ? g_manual : md_ram8(&g_md, RAM_GEARBOX);
}

/* The choices a picture needs, in the view's `manual` word: bit 0 the
 * gearbox, 1-2 the course, 3-5 a screen's line, 6-10 its page, 11 Free Run,
 * 12-13 its laps, 14-15 the level. */
static uint32_t view_bits(void)
{
    return (uint32_t)g_manual | (uint32_t)g_course << 1 |
           (uint32_t)g_sel << 3 | (uint32_t)g_page << 6 |
           (uint32_t)g_mode << 11 | (uint32_t)g_laps << 12 |
           (uint32_t)g_level << 14;
}

/* Single core: what draw() reads, from the machine and the globals. */
static void fill_view(vr_view_t *v)
{
    v->rom_ok = g_rom_ok ? 1u : 0u;
    v->race = !g_race ? 0u : g_demo >= DEMO_PLAY ? 4u : g_demo ? 2u
                 : name_entry_active() && g_race_frames > 300u ? 3u : 1u;
    v->manual = view_bits();
    v->over = (uint32_t)g_over;
    v->restart_failed = g_restart_failed ? 1u : 0u;
    v->need_save = g_need_save ? 1u : 0u;
    v->state_loaded = g_state_loaded ? 1u : 0u;
    v->cut = cut_value(g_cut);
    v->save_error_until = g_save_error_until;
    v->error = g_error;
    v->speed = 0;
    v->pos = v->time = v->gear = v->gearbox = 0;
    if (g_rom_ok && g_race && !g_demo) {
        v->speed = ram_speed();
        v->pos = hud_pos();
        v->time = md_ram8(&g_md, RAM_TIME);
        v->gearbox = hud_gearbox();
        /* gear in bits 0-7, the engine speed in bits 8-23: SRAM has no
         * room for another field. */
        v->gear = md_ram8(&g_md, RAM_GEAR) | ((uint32_t)ram_rpm() << 8);
        map_update();
    }
}

/* The attract mode's ranking table (docs/research/attract.md).  The game
 * keeps 3 courses x 24 records of 8 bytes from 0xFFFA08 (name[3], V.R. mode,
 * 0, then minutes, seconds and hundredths in BCD); the word at 0xFFD0B0 is
 * the offset just past the six rows on screen (0 before the first page) and
 * the byte at 0xFFD0A2 is nonzero once the table has gone.  Read on the
 * drawing core without a lock: the table is constant during the attract mode
 * and a torn offset fails the range test or shows a neighbouring page for one
 * list. */
#define RAM_RANK_TABLE 0xFA08u
#define RAM_RANK_END   0xD0B0u
#define RAM_RANK_GONE  0xD0A2u
#define RANK_ROW       8u
#define RANK_PAGE      (6u * RANK_ROW)
#define RANK_COURSE    (24u * RANK_ROW)
#define RANK_SHOWN     3u

/* The ranking page the game is showing: 0 none, else 1..12 (the offset just
 * past its six rows, in pages). */
static uint32_t ranking_code(void)
{
    uint32_t end = (uint32_t)md_ram8(&g_md, RAM_RANK_END) << 8 |
                   md_ram8(&g_md, RAM_RANK_END + 1u);

    if (md_ram8(&g_md, RAM_RANK_GONE) != 0u || end < RANK_PAGE ||
        end > 3u * RANK_COURSE || end % RANK_PAGE != 0u)
        return 0;
    return end / RANK_PAGE;
}

/* tab: the 3 x 24 records, from the machine or from the card's copy. */
static void draw_ranking(const uint8_t *tab, uint32_t code, uint32_t shown)
{
    static const char *const title[3] = {
        "BEGINNER", "MEDIUM", "EXPERT"
    };
    uint32_t end = code * RANK_PAGE;
    uint32_t first, course, page, i;

    if (code == 0u || code > 12u)
        return;
    /* Text is about 200 bus cycles a character, and the game's six rows with
     * a header took more than half a pass (the auto cut sat at 64).  So only
     * the course's best six are shown, three at a time: 1-3 during the
     * game's first two pages, 4-6 during its last two. */
    course = (end - RANK_PAGE) / RANK_COURSE;
    page = ((end - RANK_PAGE) % RANK_COURSE) / RANK_PAGE;   /* 0..3 */
    first = shown == 6u ? end - RANK_PAGE
            : course * RANK_COURSE + (page / 2u) * RANK_SHOWN * RANK_ROW;
    draw_text_centered(title[course], 106, 5);
    for (i = 0; i < shown; i++) {
        const uint8_t *a = tab + first + i * RANK_ROW;
        uint32_t rank = (first % RANK_COURSE) / RANK_ROW + i + 1u;
        uint8_t min = a[5], sec = a[6], hun = a[7];
        char row[15];
        char *r = row;
        unsigned k;

        /* Thirteen characters at size 5, fourteen from rank 10. */
        if (rank > 9u)
            *r++ = (char)('0' + rank / 10u);
        r[0] = (char)('0' + rank % 10u);
        r[1] = ' ';
        for (k = 0; k < 3u; k++) {
            uint8_t c = a[k];

            if (c >= 'a' && c <= 'z')
                c = (uint8_t)(c - 'a' + 'A');   /* the font has capitals */
            r[2u + k] = (c >= 33u && c <= 95u) ? (char)c : ' ';
        }
        r[5] = ' ';
        r[6] = (char)('0' + (min & 15u));
        r[7] = '\'';
        r[8] = (char)('0' + (sec >> 4));
        r[9] = (char)('0' + (sec & 15u));
        r[10] = '"';
        r[11] = (char)('0' + (hun >> 4));
        r[12] = (char)('0' + (hun & 15u));
        r[13] = 0;
        draw_text_centered(row, 80 - 22 * (int)i, 5);
    }
}

/* The game's name entry after a race that made the table, in the menu font.
 * The game runs it; this only shows its bytes.  The new row is in the table
 * already, with a blank name until the entry ends. */
static void draw_name_entry(uint32_t course)
{
    char line[24];
    uint32_t cur = md_ram8(&g_md, RAM_NAME_CUR);
    uint32_t i, n = 0;
    int k;

    draw_text_centered("NEW RECORD", 96, 5);
    for (i = 0; i < 24u; i++) {
        uint32_t a = RAM_SCORES + (course % 3u) * RANK_COURSE + i * RANK_ROW;

        if (md_ram8(&g_md, a) == ' ' && md_ram8(&g_md, a + 1u) == ' ' &&
            md_ram8(&g_md, a + 2u) == ' ') {
            uint8_t sec = md_ram8(&g_md, a + 6u);
            uint8_t hun = md_ram8(&g_md, a + 7u);

            n = 0;
            line[n++] = 'R'; line[n++] = 'A'; line[n++] = 'N'; line[n++] = 'K';
            line[n++] = ' ';
            if (i + 1u >= 10u)
                line[n++] = (char)('0' + (i + 1u) / 10u);
            line[n++] = (char)('0' + (i + 1u) % 10u);
            line[n++] = ' '; line[n++] = ' ';
            line[n++] = (char)('0' + (md_ram8(&g_md, a + 5u) & 15u));
            line[n++] = '\'';
            line[n++] = (char)('0' + (sec >> 4));
            line[n++] = (char)('0' + (sec & 15u));
            line[n++] = '"';
            line[n++] = (char)('0' + (hun >> 4));
            line[n++] = (char)('0' + (hun & 15u));
            line[n] = 0;
            draw_text_centered(line, 66, 4);
            break;
        }
    }
    n = 0;
    for (i = 0; i < 3u; i++) {
        uint8_t c = md_ram8(&g_md, RAM_NAME_BUF + i);

        line[n++] = (c > 32u && c <= 95u) ? (char)c : '_';
        line[n++] = ' ';
    }
    line[n - 1u] = 0;
    draw_text_centered(line, 28, 7);
    /* Two neighbours each side of the letter under the cursor. */
    n = 0;
    for (k = -2; k <= 2; k++) {
        uint32_t c = (cur + 29u + (uint32_t)(k + 29)) % 29u;

        if (k == 0)
            line[n++] = '<';
        if (c < 26u) {
            line[n++] = (char)('A' + c);
        } else if (c == 26u) {
            line[n++] = '.';
        } else {
            const char *w = c == 27u ? "DEL" : "END";

            line[n++] = w[0]; line[n++] = w[1]; line[n++] = w[2];
        }
        if (k == 0)
            line[n++] = '>';
        line[n++] = ' ';
    }
    line[n - 1u] = 0;
    draw_text_centered(line, -14, 5);
    draw_text_centered("LEFT RIGHT  LETTER", -84, 4);
    draw_text_centered("BUTTON 3  SELECT", -102, 4);
}

/* Our own pages before the game: the title, the controls and the credits.
 * One page at a time, turned by the clock or the stick (menu_frame). */
#define TITLE_PAGES 7u
#define TITLE_PAGE_US  9000000u   /* the title and the controls stay this long */
#define CREDIT_PAGE_US 5000000u   /* each page of credits */
#define TITLE_LINES 6u
#define TITLE_SIZE  8     /* every line but the name; 20 characters fit */
static const char *const g_title_page[TITLE_PAGES][TITLE_LINES] = {
    { "VERTEX RACING", "GENESIS / MEGADRIVE", "EDITION", "FOR THE UVMC2", "(JACK SOUND ONLY)",
      "V" VR_VERSION },
    { "STICK - STEER", "UP - GAS", "DOWN - BRAKE", "1 - SHIFT DOWN", "2 - SHIFT UP",
      "3 - VIEW  4 - PAUSE" },
    { "VIRTUA RACING", "VECTORIZED BY", "JOHN EMMER", "WITH CLAUDE AND DEEPSEEK",
      "GITHUB.COM/EMMULATOR/VERTEX-RACING", NULL },
    { "UVMC2 SDK AND KIT", "BY DANI FERRER", "GITHUB.COM/TULLULAH", NULL, NULL, NULL },
    { "MUSASHI 68000", "BY KARL STENERUD", "Z80 EMULATOR", "BY NICOLAS ALLEMAND", "YMFM FM SOUND",
      "BY AARON GILES" },
    { "SVP DOCUMENTED BY", "NOTAZ AND", "TASCO DELUXE", "PICO SDK", "BY RASPBERRY PI", NULL },
    { "VIRTUA RACING", "(C) 1994 SEGA", NULL, NULL, NULL, NULL },
};

/* One size for every line; a line too long for it (two on the "vectorized
 * by" page) is drawn as large as fits the page's frame. */
static int title_size(const char *t)
{
    int len = 0;

    while (t[len] != 0)
        len++;
    return len <= 166 / TITLE_SIZE ? TITLE_SIZE : 166 / len;
}

/* The menus' sections: a frame round what a screen is about (BOX_DIM, under
 * the text's own brightness) and one round the lines that say what the
 * stick and the buttons do.  A line of text at y, size s, covers about y
 * down to y - 1.1 s. */
#define BOX_DIM 60

static void draw_title_page(uint32_t page)
{
    uint32_t i, n = 0;
    int y;

    if (page >= TITLE_PAGES)
        page = 0;
    while (n < TITLE_LINES && g_title_page[page][n] != NULL)
        n++;
    if (page == 0u) {
        /* The title page: the name as large as fits, then its lines (the
         * second and third are one sentence), the version last. */
        static const int8_t ty[TITLE_LINES] = { 88, 46, 30, 0, -30, -66 };

        for (i = 0; i < n; i++) {
            const char *t = g_title_page[0][i];
            int len = 0, size;

            while (t[len] != 0)
                len++;
            size = i == 0u ? 166 / (len ? len : 1) : title_size(t);
            if (i == 0u && size > 20)
                size = 20;
            draw_text_centered(t, ty[i], size);
        }
    } else {
        /* Centred on y 26; six lines stand a little closer. */
        int step = n > 5u ? 30 : 34;

        y = 26 + step * (int)(n - 1u) / 2;
        for (i = 0; i < n; i++) {
            const char *t = g_title_page[page][i];

            draw_text_centered(t, y, title_size(t));
            y -= step;
        }
    }
    draw_rect(-95, -90, 95, 121, BOX_DIM);
    draw_text_centered("1 NEXT    4 START", -101, 8);
    draw_rect(-84, -118, 84, -95, BOX_DIM);
}

/* The game's mode screen without its 2Players card: four cards, the chosen
 * one with a second, brighter frame. */
static void draw_mode(uint32_t sel)
{
    static const char *const item[4][2] = {
        { "VIRTUA", "RACING" }, { "FREE", "RUN" },
        { "RECORDS", NULL }, { "OPTIONS", NULL }
    };
    uint32_t i;

    draw_text_centered("MODE SELECT", 112, 9);
    for (i = 0; i < 4u; i++) {
        int cx = (i & 1u) ? 49 : -49;   /* the screen is +-98 wide */
        int cy = (i & 2u) ? -62 : 30;

        /* The chosen card has a second frame round the first (each one
         * from its own zero, draw_rect). */
        draw_rect(cx - 41, cy - 38, cx + 41, cy + 38, i == sel ? 127 : 0);
        if (i == sel)
            draw_rect(cx - 46, cy - 43, cx + 46, cy + 43, 127);
        if (item[i][1] != NULL) {
            draw_text_cx(item[i][0], cx, cy + 16, 7);
            draw_text_cx(item[i][1], cx, cy - 8, 7);
        } else {
            draw_text_cx(item[i][0], cx, cy + 4, 7);
        }
    }
}

/* "V.R." as the game shows it between demos: block letters. */
static void draw_vr(void)
{
    static const int8_t v[] = {
        0, 70, 19, 70, 34, -14, 49, 70, 68, 70, 44, -70, 24, -70
    };
    static const int8_t r[] = {
        0, -70, 0, 70, 47, 70, 64, 56, 68, 35, 68, 14, 61, -3, 51, -11,
        68, -70, 48, -70, 34, -14, 19, -14, 19, -70
    };
    static const int8_t hole[] = {
        19, 42, 42, 42, 48, 35, 48, 21, 42, 14, 19, 14
    };

    draw_path(v, 7, -89, 10, 127);
    draw_rect(-17, -60, -5, -48, 127);
    draw_path(r, 13, 5, 10, 127);
    draw_path(hole, 6, 5, 10, 127);
    draw_rect(77, -60, 89, -48, 127);
}

/* The game's own options screen is running behind this one (live_step):
 * core 0 copies its cursor row, the level and the three sound-test entries
 * with their names (read from the ROM's tables) here. */
#define OPT_NAME_MAX 20u
static int put_str_m(char *d, const char *s);
static volatile uint8_t g_optv[5];   /* row, level, B.G.M., S.E., VOICE */
static volatile char g_optname[3][OPT_NAME_MAX];

static void draw_controls(void)
{
    static const char *const name[CTL_ROWS] = {
        "SHIFT DOWN", "SHIFT UP", "VIEW", "PAUSE", "GAS", "BRAKE",
        "DEFAULTS", "BACK" };
    static const char *const input[6] = {
        "BUTTON 1", "BUTTON 2", "BUTTON 3", "BUTTON 4", "STICK UP",
        "STICK DOWN" };
    int sel = g_ctl_sel, i;

    draw_text_centered("CONTROLS", 116, 9);
    for (i = 0; i < CTL_ROWS; i++) {
        int y = 84 - 21 * i - (i >= 6 ? 8 : 0);

        draw_text_left(name[i], -92, y, 6);
        if (i < 6)
            draw_text_left(input[uvm2_buttons_phys(i) % 6], 14, y, 6);
        if (i == sel)
            draw_rect(-100, y - 16, 100, y + 5, 127);
    }
    draw_text_centered(sel < 6 ? "BUTTON OR STICK SIDEWAYS" : "ANY BUTTON",
                       -104, 5);
}

static void draw_options(uint32_t level)
{
    static const char *const lname[3] = { "EASY", "NORMAL", "HARD" };
    static const char *const label[6] = { "LEVEL", "HUD", "BGM", "SE", "VOICE",
                                          "CONTROLS" };
    static const char *const hname[3] = { "MINIMAL", "MEDIUM", "FULL" };
    uint32_t row = g_optv[0], r;
    char line[OPT_NAME_MAX + 1u];

    (void)level;
    if (g_ctl_open) {
        draw_controls();
        return;
    }
    draw_text_centered("OPTIONS", 116, 9);
    /* The game's rows are LEVEL, B.G.M., S.E., VOICE, CONTROL, EXIT: the
     * last two are not shown and not reached.  The second row here and
     * the last, HUD and CONTROLS, are the cart's own (live_step).  Two
     * columns, each from its left edge. */
    for (r = 0; r < 6u; r++) {
        int y = 78 - 27 * (int)r;
        uint32_t n = 0, k;
        int size;

        if (r == 0u) {
            n = (uint32_t)put_str_m(line, lname[g_optv[1] < 3u ? g_optv[1] : 1u]);
        } else if (r == 1u) {
            n = (uint32_t)put_str_m(line, hname[g_hud < 3u ? g_hud : 0u]);
        } else if (r == 5u) {
            line[0] = 0;   /* CONTROLS: button 4 opens its page */
        } else {
            for (k = 0; k < OPT_NAME_MAX - 1u; k++) {
                char c = g_optname[r - 2u][k];

                if (c == 0)
                    break;
                line[n++] = c;
            }
            line[n] = 0;
        }
        size = n > 17u ? (int)(126u / n) : 7;
        draw_text_left(label[r], -88, y, 7);
        draw_text_left(line, -40, y, size);
        if (r == row)
            draw_rect(-96, y - 18, 96, y + 8, 127);
    }
    draw_text_left("STICK", -44, -92, 6);
    draw_text_left("CHOOSE", 6, -92, 6);
    draw_text_left("4 PLAY", -44, -105, 6);
    draw_text_left("1 BACK", 6, -105, 6);
    draw_rect(-56, -121, 56, -86, BOX_DIM);
}

/* The game's own game-over screen (time ran out): the place, the total time
 * and the best lap.  Core 0 copies them here as the game writes them
 * (0xFFD265 the total, set when the game's screen comes up; 0xFFD259 the
 * best lap, minutes 0x61 before a lap is finished; all BCD). */
static volatile uint8_t g_result[7];
#define RAM_TOTAL_TIME 0xD265u
#define RAM_BEST_LAP   0xD259u

static int put_str_m(char *d, const char *s)
{
    int n = 0;

    while (s[n]) {
        d[n] = s[n];
        n++;
    }
    d[n] = 0;
    return n;
}

static int put_time(char *d, const volatile uint8_t *t)
{
    d[0] = (char)('0' + (t[0] & 15u));
    d[1] = '\'';
    d[2] = (char)('0' + (t[1] >> 4));
    d[3] = (char)('0' + (t[1] & 15u));
    d[4] = '"';
    d[5] = (char)('0' + (t[2] >> 4));
    d[6] = (char)('0' + (t[2] & 15u));
    d[7] = 0;
    return 7;
}

/* A lap time (0x00mmsshh, BCD) centred on cx. */
#define HUD_CLOCK_X 60
#define HUD_CLOCK_Y 121
#define HUD_ROW2_Y  105   /* the HUD's second text row (draw_block.c) */
static void draw_lap_time(uint32_t lap, int cx, int y, int size)
{
    char line[8];
    uint8_t t[3];

    t[0] = (uint8_t)(lap >> 16);
    t[1] = (uint8_t)(lap >> 8);
    t[2] = (uint8_t)lap;
    put_time(line, t);
    draw_text_cx(line, cx, y, size);
}

static void draw_gameover(void)
{
    static const char *const th[4] = { "TH", "ST", "ND", "RD" };
    char line[12];
    uint32_t pos = g_result[0], n = 0;

    draw_text_centered("RESULT", 116, 8);
    if (pos >= 10u)
        line[n++] = (char)('0' + pos / 10u);
    line[n++] = (char)('0' + pos % 10u);
    line[n++] = th[pos % 10u < 4u && pos / 10u != 1u ? pos % 10u : 0][0];
    line[n++] = th[pos % 10u < 4u && pos / 10u != 1u ? pos % 10u : 0][1];
    line[n] = 0;
    draw_text_centered(line, 72, 22);
    draw_text_centered("GAME OVER", 10, 19);
    draw_text_cx("TOTAL TIME", -49, -40, 5);
    put_time(line, g_result + 1);
    draw_text_cx(line, -49, -58, 7);
    draw_rect(-94, -74, -4, -32, BOX_DIM);
    draw_text_cx("BEST LAP", 49, -40, 5);
    if (g_result[4] < 0x10u) {
        put_time(line, g_result + 4);
        draw_text_cx(line, 49, -58, 7);
    }
    draw_rect(4, -74, 94, -32, BOX_DIM);
    draw_text_centered("4 CONTINUE", -100, 6);
    draw_rect(-45, -113, 45, -94, BOX_DIM);
}

/* A finished Free Run, as the game's own RESULT screen: the course, the
 * total and the laps, ten to a page, the best one marked. */
static void draw_result(uint32_t page)
{
    static const char *const name[3] = {
        "BIG FOREST", "BAY BRIDGE", "ACROPOLIS"
    };
    char line[24];
    uint32_t n = g_res_n, i, best = 0, first;

    if (n > LAPS_MAX)
        n = LAPS_MAX;
    for (i = 1; i < n; i++) {
        uint32_t a = (uint32_t)g_res_lap[i][0] << 16 |
                     (uint32_t)g_res_lap[i][1] << 8 | g_res_lap[i][2];
        uint32_t b = (uint32_t)g_res_lap[best][0] << 16 |
                     (uint32_t)g_res_lap[best][1] << 8 | g_res_lap[best][2];

        if (a != 0u && (a < b || b == 0u))
            best = i;
    }
    draw_text_centered("RESULT", 116, 10);
    draw_text_centered(name[g_res_course < 3u ? g_res_course : 0u], 92, 7);
    i = (uint32_t)put_str_m(line, "TOTAL ");
    put_time(line + i, g_result + 1);
    draw_text_centered(line, 70, 8);
    first = page * 10u < n ? page * 10u : 0u;
    /* Three columns, each from its left edge: the lap, its time, and BEST
     * beside the best one; the frame ends under the last row. */
    for (i = first; i < n && i < first + 10u; i++) {
        int y = 44 - 14 * (int)(i - first);
        uint32_t k = 0;

        if (i + 1u >= 10u)
            line[k++] = (char)('0' + (i + 1u) / 10u);
        else
            line[k++] = ' ';
        line[k++] = (char)('0' + (i + 1u) % 10u);
        line[k] = 0;
        draw_text_left(line, -52, y, 6);
        put_time(line, g_res_lap[i]);
        draw_text_left(line, -27, y, 6);
        if (i == best)
            draw_text_left("BEST", 30, y, 6);
    }
    draw_rect(-66, 44 - 14 * (int)(i - first) + 2, 66, 52, BOX_DIM);
    draw_text_centered(n > 10u ? "STICK MORE   4 CONTINUE" : "4 CONTINUE",
                       -103, 6);
    draw_rect(n > 10u ? -84 : -45, -116, n > 10u ? 84 : 45, -97, BOX_DIM);
}

/* The three courses' outlines for the race's screen, from the game's line
 * tables (map_load; the tables' addresses are the three the race reads its
 * own from, docs/research/menus.md).  48 points each, within +-26 by +-40. */
#define MENU_MAP_PTS 48u
#define VR_MENU_MAP_OFF 0x60A000u
typedef struct {
    uint32_t ok;
    int8_t pt[3][MENU_MAP_PTS * 2u];
} vr_menu_map_t;
#define g_menu_map (*(vr_menu_map_t *)(uintptr_t)(PSRAM_UNCACHED + VR_MENU_MAP_OFF))

static void VR_COLD_FN menu_map_load(void)
{
    static const uint32_t table[3] = { 0x764ACu, 0xB2166u, 0x1C0170u };
    static const uint16_t segs[3] = { 125u, 165u, 166u };
    uint32_t c, i;

    for (c = 0; c < 3u; c++) {
        int x0 = 32767, x1 = -32768, z0 = 32767, z1 = -32768;
        int w, h, k;

        for (i = 0; i < segs[c]; i++) {
            int x = rom_s16(table[c] + i * 8u);
            int z = rom_s16(table[c] + i * 8u + 2u);

            if (x < x0) x0 = x;
            if (x > x1) x1 = x;
            if (z < z0) z0 = z;
            if (z > z1) z1 = z;
        }
        w = (x1 - x0) / 2 + 1;
        h = (z1 - z0) / 2 + 1;
        k = (26 << 12) / w;
        if (k > (40 << 12) / h)
            k = (40 << 12) / h;
        for (i = 0; i < MENU_MAP_PTS; i++) {
            uint32_t sg = i * segs[c] / MENU_MAP_PTS;
            int x = rom_s16(table[c] + sg * 8u) - (x0 + x1) / 2;
            int z = rom_s16(table[c] + sg * 8u + 2u) - (z0 + z1) / 2;

            g_menu_map.pt[c][2u * i] = (int8_t)((x * k) >> 12);
            g_menu_map.pt[c][2u * i + 1u] = (int8_t)((z * k) >> 12);
        }
    }
    g_menu_map.ok = 0x4D415054u;
}

/* The race's choices, laid out like the game's course screen: the three
 * courses side by side, the chosen one framed and bright, the gearbox under
 * each name; in Free Run the laps below. */
static void draw_setup(const vr_view_t *v)
{
    static const char *const course[3] = { "BEGINNER", "MEDIUM", "EXPERT" };
    static const char *const laps[4] = { "5", "10", "15", "20" };
    uint32_t sel = (v->manual >> 1) & 3u;
    uint32_t free_run = (v->manual >> 11) & 1u;
    uint32_t c;

    if (sel > 2u)
        sel = 2;
    draw_text_centered(v->over == 1u ? "TIME UP" : v->over == 3u ? "FINISH"
                           : free_run ? "FREE RUN" : "SELECT A COURSE", 118, 7);
    for (c = 0; c < 3u; c++) {
        int cx = -64 + 64 * (int)c;
        int on = c == sel;

        if (g_menu_map.ok == 0x4D415054u)
            draw_path(g_menu_map.pt[c], (int)MENU_MAP_PTS, cx, 52,
                      on ? 127 : 50);
        if (on)
            draw_rect(cx - 31, 6, cx + 31, 98, 127);
        draw_text_cx(course[c], cx, 0, on ? 6 : 5);
        if (on)
            draw_text_cx((v->manual & 1u) ? "MANUAL" : "AUTOMATIC", cx, -18, 5);
    }
    if (free_run) {
        uint32_t l = (v->manual >> 12) & 3u;

        draw_text_cx("LAPS", -66, -40, 6);
        for (c = 0; c < 4u; c++) {
            int cx = -22 + 33 * (int)c;

            draw_text_cx(laps[c], cx, -40, c == l ? 9 : 6);
        }
        draw_rect(-94, -55, 94, -34, BOX_DIM);
        draw_text_left("BUTTON 3", -52, -67, 5);
        draw_text_left("LAPS", 12, -67, 5);
    }
    /* Two columns, each from its left edge. */
    draw_text_left("LEFT RIGHT", -52, free_run ? -80 : -72, 5);
    draw_text_left("COURSE", 12, free_run ? -80 : -72, 5);
    draw_text_left("UP DOWN", -52, free_run ? -93 : -89, 5);
    draw_text_left("GEARBOX", 12, free_run ? -93 : -89, 5);
    draw_text_left("4 START", -52, -106, 5);
    draw_text_left("1 BACK", 12, -106, 5);
    draw_rect(-64, -121, 64, free_run ? -61 : -65, BOX_DIM);
}

/* The card's tables: a course's 24 ranks, six at a time, and its lap. */
static void draw_records(uint32_t page)
{
    uint32_t course = (page >> 2) % 3u;
    const uint8_t *a = g_scores + 3u * RANK_COURSE + course * RANK_ROW;
    char row[] = "LAP NAM 0'00\"00";
    unsigned k;

    draw_ranking(g_scores, course * 4u + (page & 3u) + 1u, 6u);
    for (k = 0; k < 3u; k++) {
        uint8_t c = a[k];

        if (c >= 'a' && c <= 'z')
            c = (uint8_t)(c - 'a' + 'A');
        row[4u + k] = (c >= 33u && c <= 95u) ? (char)c : ' ';
    }
    row[8] = (char)('0' + (a[5] & 15u));
    row[10] = (char)('0' + (a[6] >> 4));
    row[11] = (char)('0' + (a[6] & 15u));
    row[13] = (char)('0' + (a[7] >> 4));
    row[14] = (char)('0' + (a[7] & 15u));
    draw_rect(-58, -44, 58, 88, BOX_DIM);
    draw_text_centered(row, -52, 4);
    draw_rect(-58, -64, 58, -47, BOX_DIM);
    draw_text_left("LEFT RIGHT", -37, -76, 4);
    draw_text_left("COURSE", 15, -76, 4);
    draw_text_left("UP DOWN", -37, -89, 4);
    draw_text_left("RANKS", 15, -89, 4);
    draw_text_left("1 BACK", -37, -102, 4);
    draw_rect(-58, -118, 58, -70, BOX_DIM);
}

/* The picture, from a view and a block.  Core 0 (single core) or core 1. */
static void draw_view(const vr_view_t *v, const uint8_t *block,
                      uint32_t block_len, int have_block)
{
    if (!v->rom_ok) {
        draw_text_centered(v->error ? v->error : VR_NO_ROM, 0, 5);
        return;
    }
    if (v->over) {
        /* The menu (menu_frame): the course and the gearbox. */
        static const char *const course[4] = {
            "BEGINNER", "MEDIUM", "EXPERT", "EXPERT"
        };

        /* Start-up settle.  About a quarter of a second after the first
         * list, for a few passes, the console shows the beam lit between
         * lists (a bright dot at the centre and lines to the first and from
         * the last stroke), whatever the list holds: seen with the menu and
         * with a single dot, 2026-12-04; list contents and pass timing were
         * identical across it.  So the first VR_MENU_SETTLE lists (three
         * passes each) draw one stroke at zero brightness, then the menu. */
        {
            static uint32_t lists;

            if (lists < (uint32_t)VR_MENU_SETTLE) {
                lists++;
                draw_dark();
                return;
            }
        }
        if (v->over == SCR_TITLE) {
            draw_title_page((v->manual >> 6) & 31u);
            return;
        }
        if (v->over == SCR_MODE) {
            draw_mode((v->manual >> 3) & 7u);
            return;
        }
        if (v->over == SCR_RECORDS) {
            draw_records((v->manual >> 6) & 31u);
            return;
        }
        if (v->over == SCR_OPTIONS) {
            draw_options((v->manual >> 14) & 3u);
            return;
        }
        if (v->over == SCR_RESULT) {
            draw_result((v->manual >> 6) & 31u);
            return;
        }
        if (v->over == 1u)
            draw_gameover();
        else
            draw_setup(v);
        return;
    }
    if (!v->race) {
        /* The game's own menus are being run through to the race's start
         * (the first time for these choices; later starts load it). */
        draw_text_centered("STARTING RACE", 20, 12);
        draw_text_centered("FIRST TIME  PLEASE WAIT", -20, 7);
        return;
    }
    if (v->race == 3u) {
        draw_name_entry((v->manual >> 1) & 3u);
        return;
    }
    if (v->race == 2u) {
        /* The attract mode (menu_frame): the game's pictures alone.  A
         * picture without polygons (the game's 2D screens) gets a caption,
         * so the list is never empty. */
        if (have_block && block_len > 2u && (block[0] | block[1]) != 0u) {
            /* The table first, like the HUD: when the list fills, the SDK
             * drops what comes last. */
            draw_ranking(g_md.ram + RAM_RANK_TABLE, ranking_code(),
                         RANK_SHOWN);
            draw_block(block, block_len);
            if (ranking_code() == 0u && !g_rec->ok)
                draw_text_centered("PRESS 4", -122, 3);
        } else if ((v->manual >> 6) & 2u) {
            draw_dark();
        } else if ((v->manual >> 6) & 1u) {
            draw_text_centered("SEGA", 20, 12);   /* the logo's 2D seconds */
        } else {
            draw_vr();
        }
        if (g_rec->ok)
            draw_text_centered("RECORDING DEMO", -122, 3);
        return;
    }
    if (v->race == 4u) {
        /* The recorded demo: the picture core 0 points at. */
        uint32_t w = g_rec->show;
        uint32_t len = w & 0x1FFFu;
        const uint8_t *b = g_rec_p + ((w >> 13) << 2);

        if (len > 2u && len <= BLOCK_MAX && (b[0] | b[1]) != 0u) {
            draw_ranking(g_scores, g_rec->rank, 6u);
            draw_block(b, len);
            if (g_rec->rank == 0u)
                draw_text_centered("PRESS 4", -122, 3);
        } else if ((v->manual >> 6) & 2u) {
            draw_dark();
        } else if ((v->manual >> 6) & 1u) {
            /* The polygons' last picture went with the chunk before. */
            draw_text_centered("SEGA", 20, 12);
        } else {
            draw_vr();
        }
        return;
    }
    if (v->need_save) {
        draw_text_centered("SAVING RACE START", 0, 4);
        return;
    }
    if (v->save_error_until != 0u && uvm2_now_us() < v->save_error_until) {
        draw_text_centered("STATE SAVE FAILED", 0, 4);
        return;
    }
    if (v->state_loaded && !have_block) {
        draw_text_centered("STARTING RACE", 20, 12);
        return;
    }
    /* The HUD first: when a busy scene fills the command list, the SDK drops
     * the strokes that come last, and those should be scenery, not the HUD. */
    uint32_t hud_c0 = uvm2_list_cycles();

    {
        /* MEDIUM and FULL: the lap's clock in the corner.  At every level
         * the lap just finished shows for four seconds in the row under
         * it: one place for each, whatever the level. */
        uint32_t now = g_lap_now, lap = g_lap_flash;

        if (g_hud != HUD_MINIMAL && (now & LAP_NOW_VALID))
            draw_lap_time(now, HUD_CLOCK_X, HUD_CLOCK_Y, 6);
        if (lap != 0u)
            draw_lap_time(lap, HUD_CLOCK_X, HUD_ROW2_Y, 6);
    }
    {   /* what the lap times cost this picture, for the log */
        uint32_t d = uvm2_list_cycles() - hud_c0;

        if (d > g_hud_cyc)
            g_hud_cyc = d;
    }
    draw_hud((uint16_t)v->speed, (uint8_t)v->pos,
             (v->manual >> 11) & 1u ? (uint8_t)(0xF0u | ((v->manual >> 12) & 3u))
                 : (uint8_t)v->time,
             (int)(v->manual & 1u), (uint8_t)v->gearbox, (uint8_t)(v->gear & 0xFFu),
             (uint8_t)v->cut, (uint16_t)(v->gear >> 8), &g_map,
             (int)g_hud);
    if (have_block)
        draw_block(block, block_len);
}

#if !VR_DUAL
static void draw(void)
{
    vr_view_t v;

    fill_view(&v);
    draw_view(&v, g_block, g_block_len, g_have_block);
}
#endif

#if VR_DUAL
/* ------------------------------------------------------------------ */
/* task 77: core 0 publishes, core 1 converts and draws               */
/* ------------------------------------------------------------------ */

/* Write the view fields, then publish them with a barrier and the sequence
 * number.  Called from core 0 only. */
static void mail_fill_view(void)
{
    g_mail.rom_ok = g_rom_ok ? 1u : 0u;
    g_mail.race = !g_race ? 0u : g_demo >= DEMO_PLAY ? 4u : g_demo ? 2u
                 : name_entry_active() && g_race_frames > 300u ? 3u : 1u;
    g_mail.manual = view_bits();
    g_mail.over = (uint32_t)g_over;
    g_mail.restart_failed = g_restart_failed ? 1u : 0u;
    g_mail.need_save = g_need_save ? 1u : 0u;
    g_mail.state_loaded = g_state_loaded ? 1u : 0u;
    g_mail.cut = (uint32_t)g_cut;
    g_mail.save_error_until = g_save_error_until;
    g_mail.error = (uintptr_t)g_error;
    if (g_rom_ok && g_race && !g_demo) {
        g_mail.speed = ram_speed();
        g_mail.pos = hud_pos();
        g_mail.time = md_ram8(&g_md, RAM_TIME);
        g_mail.gearbox = hud_gearbox();
        g_mail.gear = md_ram8(&g_md, RAM_GEAR) | ((uint32_t)ram_rpm() << 8);
        map_update();
    } else {
        g_mail.speed = g_mail.pos = g_mail.time = 0;
        g_mail.gearbox = g_mail.gear = 0;
    }
}

static void mail_publish(void)
{
    __asm volatile ("dmb" ::: "memory");
    g_mail.seq++;
}

/* A completed scene goes to a free PSRAM slot.  Core 0 waits before starting
 * a frame without one (vr_wait_for_room), so this normally finds a slot; the
 * check is a safety net. */
static void mail_publish_scene(void)
{
    uint32_t done = md_scene_count(&g_md);
    uint32_t slot, n, gen;

    if (done == g_last_scene_done)
        return;
    __asm volatile ("dmb" ::: "memory");
    g_last_scene_done = done;
    if (g_mail.slot_gen[0] == 0u)
        slot = 0;
    else if (g_mail.slot_gen[1] == 0u)
        slot = 1;
    else {
#if VR_PACE_LOG
        g_pace_skipped++;
#endif
        g_scene_drops++;
        return;
    }
    gen = g_mail.scene_gen + 1u;
#if VR_PACE_LOG
    /* Task 79: the race frame and the time this scene completed. */
    g_mail.slot_done_frame[slot] = g_race_frames;
    g_mail.slot_done_us[slot] = uvm2_now_us();
#endif
    n = md_last_scene(&g_md, (md_poly_t *)slot_uncached(slot),
                      SVP_PACKET_MAX_POLYS);
    if (n > SVP_PACKET_MAX_POLYS)
        n = SVP_PACKET_MAX_POLYS;
    if (g_demo != 0u)
        rec_scene(slot, n);
    __asm volatile ("dmb" ::: "memory");   /* the polygons before slot_gen */
    g_mail.slot_n[slot] = n;
    __asm volatile ("dmb" ::: "memory");   /* n before slot_gen */
    g_mail.slot_gen[slot] = gen;
    __asm volatile ("dmb" ::: "memory");   /* slot_gen before scene_gen */
    g_mail.scene_gen = gen;
}

static void mail_copy_view(vr_view_t *v)
{
    v->rom_ok = g_mail.rom_ok;
    v->race = g_mail.race;
    v->manual = g_mail.manual;
    v->over = g_mail.over;
    v->restart_failed = g_mail.restart_failed;
    v->need_save = g_mail.need_save;
    v->state_loaded = g_mail.state_loaded;
    v->cut = cut_value((int)(g_mail.cut % VR_NCUTS));
    v->save_error_until = g_mail.save_error_until;
    v->error = (const char *)(uintptr_t)g_mail.error;
    v->speed = g_mail.speed;
    v->pos = g_mail.pos;
    v->time = g_mail.time;
    v->gear = g_mail.gear;
    v->gearbox = g_mail.gearbox;
}

/* Core 0 waits before starting a frame that would complete a scene it has no
 * room for: at most one converted scene ahead of the screen, and one free
 * polygon slot for the next scene. */
static void vr_wait_for_room(void)
{
    for (;;) {
#if VR_ROOM_LIMIT_US && !VR_FREE && UVM2_HZ < 60
        /* The game's speed comes first: past this long after the last
         * frame's time the frame runs anyway, and its scene, if it finishes
         * one and there is still no room, is not shown
         * (mail_publish_scene). */
        if (g_last_frame_us != 0u &&
            (int32_t)(uvm2_now_us() - g_last_frame_us) >=
                (int32_t)VR_ROOM_LIMIT_US) {
            g_room_giveups++;
            return;
        }
#endif
        uint32_t gen = g_mail.scene_gen;
        uint32_t shown = g_mail.shown_gen;
        uint32_t s0 = g_mail.slot_gen[0];
        uint32_t s1 = g_mail.slot_gen[1];

        if ((s0 == 0u || s1 == 0u) &&
            (gen < shown || gen - shown < 2u))
            return;
        __asm volatile ("dmb" ::: "memory");
    }
}

/* A view that must be redrawn even when no scene is waiting: boot, TIME UP,
 * save messages, and the state-load start screen before the first picture. */
static int vr_view_needs_draw(const vr_view_t *v)
{
    if (!v->rom_ok || !v->race || v->over || v->need_save)
        return 1;
    if (v->race >= 3u)
        return 1;   /* the name entry and the recorded demo: no scenes */
    if (v->save_error_until != 0u && uvm2_now_us() < v->save_error_until)
        return 1;
    if (v->state_loaded && !g_c1_have_shown)
        return 1;
    return 0;
}

/* The oldest scene in a slot that is not already being converted.  With the
 * two slots and core 0's gate there are at most two: the one being converted
 * and the one after it. */
static int vr_next_scene(uint32_t *gen, uint32_t *slot, uint32_t *n)
{
    uint32_t best = 0, best_slot = 2, best_n = 0;
    uint32_t s;

    for (s = 0; s < 2; s++) {
        uint32_t g = g_mail.slot_gen[s];

        if (g != 0u && g != g_c1_conv_gen) {
            if (best == 0u || g < best) {
                best = g;
                best_slot = s;
                best_n = g_mail.slot_n[s];
            }
        }
    }
    if (best_slot == 2u)
        return 0;
    *gen = best;
    *slot = best_slot;
    *n = best_n;
    return 1;
}

/* Core 1's worker, one call per display pass (20 ms at 50 Hz, 16.7 ms at
 * 60 Hz).  It publishes a converted scene only on the beat, keeps the old
 * picture when the next one is not ready (a late beat, counted from the late
 * picture), and spends the rest of the call converting in slices, always
 * returning before the pass's stream ends. */
static void vr_worker(void)
{
    uint32_t seq = g_mail.seq;
    uint32_t t_start = uvm2_now_us();
    uint32_t list_cycles = uvm2_list_cycles();

    uint32_t list_us;
    uint32_t budget_us;

    /* Keep room in the pass for the stream's final park and the controller
     * read; the filler cap the SDK measures aims at the whole period. */
    if (uvm2_pacer_cycles > VR_FILLER_MARGIN_CYCLES)
        uvm2_filler_cap = uvm2_pacer_cycles - VR_FILLER_MARGIN_CYCLES;

    /* The list being streamed is the one the previous call built (or the one
     * already on screen); uvm2_list_cycles() still holds its length until the
     * next uvm2_frame_begin().  Fall back to the last pass's stream count on
     * the first call. */
    if (list_cycles == 0u)
        list_cycles = uvm2_stats.bus_cycles;
    list_us = (list_cycles * 2u) / 3u;
    if (list_us < 4000u)
        list_us = 1000000u / UVM2_HZ;      /* first pass: one display period */
    budget_us = list_us > VR_WORKER_MARGIN_US
        ? list_us - VR_WORKER_MARGIN_US : 0u;
    if (budget_us > VR_WORKER_BUDGET_US)
        budget_us = VR_WORKER_BUDGET_US;

#if VR_PACE_LOG
    /* Task 79: the list published in the previous call is being replayed by
     * now, so this call is when it started on screen. */
    if (g_pace_pending) {
        uint32_t t = uvm2_now_us();
        uint32_t idx = g_pace_head % VR_PACE_RING;
        vr_pace_rec_t *r = &g_pace_ring[idx];

        r->seq++;
        __asm volatile ("dmb" ::: "memory");
        r->screen_us = t;
        r->done_us = g_pace_p_done_us;
        r->done_frame = g_pace_p_done_frame;
        r->take_us = g_pace_p_take_us;
        r->pub_us = g_pace_p_pub_us;
        __asm volatile ("dmb" ::: "memory");
        r->seq++;
        g_pace_head++;
        g_pace_pending = 0;
    }
#endif
    __asm volatile ("dmb" ::: "memory");
    if (seq != g_c1_seq) {
        mail_copy_view(&g_c1_view);
        g_c1_seq = seq;
    }
    if (g_mail.reset_gen != g_c1_reset_gen) {
        g_c1_reset_gen = g_mail.reset_gen;
        g_c1_pass = 0;
        g_c1_have_shown = 0;
        g_c1_ready = 0;
        g_c1_conv = 0;
        g_c1_conv_gen = 0;
        g_c1_conv_time_us = 0;
        g_have_block = 0;
        g_block_len = 0;
        /* Task 85/107: a new race starts auto at 16 px^2. */
        vr_autocut_reset(&g_autocut);
        g_auto_cut = g_autocut.cut;
    }

    g_c1_pass++;
    if (g_c1_pass >= VR_BEAT) {
        int have = g_c1_ready;
        int on_beat = (g_c1_pass == VR_BEAT);
        const uint8_t *blk = have ? g_c1_ready_block : NULL;
        uint32_t len = have ? g_c1_ready_len : 0u;
        int special = vr_view_needs_draw(&g_c1_view);

        if (have || special) {
            uint32_t t0 = uvm2_now_us();

            uvm2_frame_begin();
            draw_view(&g_c1_view, blk, len, have);
            vpy_flush();
            {
                /* Task 82/85: the list's own cost, before uvm2_frame_end adds
                 * the close and the filler that pads it to the period. */
                uint32_t c = uvm2_list_cycles();

                c1f_draw(c);
#if VR_PACE_LOG
                g_lst_sum += c;
                g_lst_n++;
                if (c > g_lst_max)
                    g_lst_max = c;
                if (c > VR_LST_60HZ_LIMIT)
                    g_lst_o60++;
#endif
                /* Task 85/105: a new picture's cost moves the next
                 * conversion's cut.  A late picture may still earn more
                 * detail when core 0, not the converter, made it late. */
                if (have && g_mail.cut == VR_CUT_AUTO)
                    g_auto_cut = vr_autocut_picture(&g_autocut, c, on_beat,
                                                    g_c1_conv_time_us,
                                                    VR_BEAT_US);
            }
            uvm2_frame_end();
            g_c1_draw_us += uvm2_now_us() - t0;
            g_c1_draws++;
            g_c1_pass = 0;
            if (have) {
                uint32_t gen = g_c1_ready_gen;

                g_c1_ready = 0;
                g_c1_have_shown = 1;
                __asm volatile ("dmb" ::: "memory");
                g_mail.shown_gen = gen;
#if VR_PACE_LOG
                g_pace_p_done_us = g_c1_ready_done_us;
                g_pace_p_done_frame = g_c1_ready_done_frame;
                g_pace_p_take_us = g_c1_ready_take_us;
                g_pace_p_pub_us = uvm2_now_us();
                g_pace_pending = 1;
#endif
            }
        } else if (g_mail.cut == VR_CUT_AUTO && on_beat && g_c1_conv) {
            /* Task 85/105: the beat came while core 1 was still converting
             * the next scene, so the old picture stays.  Only a conversion
             * that has already run for a whole beat is late because of the
             * converter; one that started late (core 0 delivered the scene
             * late) leaves the cut alone.  A beat with no scene to convert
             * at all is not the cut's fault either. */
            g_auto_cut = vr_autocut_missed(&g_autocut,
                                           uvm2_now_us() - g_c1_conv_time_us,
                                           VR_BEAT_US);
        }
    }

#if VR_SOUND && VR_SND_C1
    snd_c1_service(t_start, budget_us);
#endif
    if (!g_c1_conv && !g_c1_ready && budget_us > 3000u &&
        (uvm2_now_us() - t_start) + 3000u < budget_us) {
        uint32_t gen, slot, n;

        if (vr_next_scene(&gen, &slot, &n)) {
            uint32_t bytes = (n * (uint32_t)sizeof(vec_poly_t) + 7u) & ~7u;
            uint32_t t0;

            g_c1_conv_block = g_block;
            t0 = uvm2_now_us();
            xip_cache_invalidate_range((PSRAM_CACHED - 0x10000000u) +
                                       slot_off(slot), bytes);
            {
                uint32_t cv = cut_value((int)g_mail.cut);

                if (g_demo != 0u && g_demo < DEMO_PLAY)
                    cv = VR_REC_CUT;   /* one cut for the whole recording */
                vec_convert_begin(&g_work, slot_cached(slot), n, (uint8_t)cv,
                                  45u, g_c1_conv_block, BLOCK_MAX);
                g_cutw_sum += cv;
                g_cutw_n++;
                if (cv < g_cutw_min)
                    g_cutw_min = cv;
                if (cv > g_cutw_max)
                    g_cutw_max = cv;
            }
            g_c1_vec_us += uvm2_now_us() - t0;
            g_c1_conv_gen = gen;
            g_c1_conv_slot = slot;
            g_c1_conv = 1;
            g_c1_conv_time_us = t0;
#if VR_PACE_LOG
            g_c1_conv_done_us = g_mail.slot_done_us[slot];
            g_c1_conv_done_frame = g_mail.slot_done_frame[slot];
            g_c1_conv_take_us = t0;
#endif
        }
    }
    while (g_c1_conv) {
        uint32_t t = uvm2_now_us();

        if (t - t_start >= budget_us)
            break;
        {
            int done = vec_convert_step(&g_work, 1);

            g_c1_vec_us += uvm2_now_us() - t;
            if (done) {
                g_c1_ready_len = vec_convert_result(&g_work);
                if (g_demo != 0u && g_demo < DEMO_PLAY)
                    rec_picture(g_c1_conv_block, g_c1_ready_len,
                                g_c1_conv_slot);
                g_c1_ready_gen = g_c1_conv_gen;
                g_c1_ready_block = g_c1_conv_block;
                g_c1_ready = 1;
                g_c1_conv_time_us = uvm2_now_us() - g_c1_conv_time_us;
                g_c1_conv = 0;
#if VR_PACE_LOG
                g_c1_ready_done_us = g_c1_conv_done_us;
                g_c1_ready_done_frame = g_c1_conv_done_frame;
                g_c1_ready_take_us = g_c1_conv_take_us;
#endif
                if (g_mail.slot_gen[g_c1_conv_slot] == g_c1_conv_gen)
                    g_mail.slot_gen[g_c1_conv_slot] = 0;
                __asm volatile ("dmb" ::: "memory");
                g_mail.scene_ack = g_c1_conv_gen;
                g_c1_conv_gen = 0;
                g_c1_scenes++;
                break;
            }
        }
    }
}
#endif /* VR_DUAL */

/* ------------------------------------------------------------------ */
/* input                                                              */
/* ------------------------------------------------------------------ */

static uint16_t g_win_btn[4]; /* frames each button read pressed, this window */

static uint32_t g_quit_hold;   /* when buttons 1 and 2 both went down; 0: up */
static uint32_t g_over_wait;   /* frames the clock has been at 0 */
/* The game's own game-over sound is a sample of 5.6 seconds that the 68000
 * feeds to the sound driver from the frame the game over comes up (338
 * frames of it, host 2026-12-29); 424 frames after, the game is back at its
 * title and starts that music.  So the game runs on behind the cart's
 * game-over screen for this many frames, heard and not drawn. */
#define OVER_TAIL_FRAMES 350u
static uint16_t g_over_tail;   /* frames of it left */
static uint32_t g_over_tail_us;

static uint8_t race_pad(void)
{
    uint8_t pad = 0;
    /* The race's six controls go through the player's map (the SDK's
     * CONTROLS screen): its four buttons, and gas and brake, each on any
     * button or on the stick's up or down. */
    uint8_t act = uvm2_pad_actions();
    int b1 = act & 1;
    int b2 = act & 2;
    int b3 = act & 4;
    int b4 = act & 8;
    int x = vpy_j1_x();
    int y = vpy_j1_y();
    int btns;
    int pressed;

    /* The button 4 press that restarted the race is not also a START for the
     * game; hold it out until it is released. */
    if (g_restart_press) {
        if (!b4)
            g_restart_press = 0;
        b4 = 0;
    }
    btns = (b1 ? 1 : 0) | (b2 ? 2 : 0) | (b3 ? 4 : 0) | (b4 ? 8 : 0);
    pressed = btns & ~g_prev_btn;

    if (x > STICK_ON)
        g_stick_x = 1;
    else if (x < -STICK_ON)
        g_stick_x = -1;
    else if (x > -STICK_OFF && x < STICK_OFF)
        g_stick_x = 0;

    if (y > STICK_ON)
        g_stick_y = 1;
    else if (y < -STICK_ON)
        g_stick_y = -1;
    else if (y > -STICK_OFF && y < STICK_OFF)
        g_stick_y = 0;

    if (g_stick_x < 0)
        pad |= MD_LEFT;
    else if (g_stick_x > 0)
        pad |= MD_RIGHT;
    /* Gas and brake as wired keep this program's own stick thresholds (the
     * SDK's "down" wants the stick pushed fully); moved to a button, or to
     * the other end of the stick, they are the map's. */
    if (uvm2_buttons_phys(4) == 4 ? g_stick_y > 0 : (act & UVM2_ACT_UP) != 0)
        pad |= MD_B; /* gas */
    if (uvm2_buttons_phys(5) == 5 ? g_stick_y < 0 : (act & UVM2_ACT_DOWN) != 0)
        pad |= MD_A; /* brake */

    /* The cut is always the automatic one: the most detail that keeps the
     * game at full speed. */
    (void)pressed;
    if (b1)
        pad |= MD_UP; /* shift down */
    if (b2)
        pad |= MD_DOWN; /* shift up */
    if (b3)
        pad |= MD_C;
    if (b4)
        pad |= MD_START;
    g_prev_btn = btns;
    /* Leaving the race is the console's buttons 1 and 2, whatever is on
     * them: a map can put shift down and shift up on the stick's two ends,
     * which cannot be held together. */
    if (!(phys_button(1) && phys_button(2)))
        g_quit_hold = 0;
    else if (g_quit_hold == 0u)
        g_quit_hold = uvm2_now_us() | 1u;
    if (b1) g_win_btn[0]++;
    if (b2) g_win_btn[1]++;
    if (b3) g_win_btn[2]++;
    if (b4) g_win_btn[3]++;
    return pad;
}

/* ------------------------------------------------------------------ */
/* one boot-schedule frame                                            */
/* ------------------------------------------------------------------ */

#define COURSE_PULSE_AT     40u
#define COURSE_PULSE_ON     4u
#define COURSE_PULSE_PERIOD 7u

/* One pass of the menu (g_over != 0): the stick picks the course and the
 * gearbox, button 4 starts the race.  The race comes from the choice's
 * race-start file; without one the game is booted and started by the
 * schedule, which then writes that file. */
/* ------------------------------------------------------------------ */
/* the game's own menus, live                                         */
/* ------------------------------------------------------------------ */
/* Behind the cart's mode, records and options screens the game itself is
 * running on its mode-select and options screens (docs/research/menus.md):
 * its music and effects are heard, the cart's cursor is the game's, and the
 * options are the game's own, sound test included.  The game is brought to
 * its mode screen once (two STARTs from reset, about 950 frames, silent) and
 * kept on the card as MODESEL.STA. */
#define RAM_MODE_CURSOR 0x2209u   /* 0 VR, 1 Free Run, 2 2Players, 3 Records, 4 Options */
#define RAM_MENU_SCREEN 0xFFB6u   /* 0x23: the options screen */
#define RAM_OPT_ROW     0x1E4Du   /* 0 LEVEL .. 4 CONTROL, 5 EXIT */
#define RAM_OPT_LEVEL   0x1E48u   /* the level as the options show it; the
                                   * game copies it to RAM_LEVEL on leaving */
#define RAM_OPT_BGM     0x1E49u   /* then S.E. and VOICE */
/* The game's course screen (Virtua Racing's and Free Run's). */
#define RAM_COURSE_SCREEN 0xFFBCu   /* 0x0D while it is up */
#define RAM_VR_COURSE     0x1889u   /* Virtua Racing: the course, 0..2, no wrap */
#define RAM_FR_COURSE     0x1BD6u   /* Free Run: the course (then laps, gearbox;
                                     * 0x1BDC the line the cursor is on) */
#define RAM_COURSE_CLOCK  0x1000u   /* seconds left, BCD: at 0 the game starts
                                     * the race by itself (code at 0x2D0C6) */
#define LIVE_BOOT_FRAMES 960u
static uint8_t g_live;         /* 0 off, 1 on the way to the mode screen, 2 on */
static uint8_t g_live_hudrow;  /* the options' cursor is on the cart's HUD row */
static uint8_t g_live_side;    /* stick sideways, last frame */
static uint8_t g_live_vert;    /* stick up or down, last frame */
static uint8_t g_live_thru;    /* left the HUD row downwards: DOWN goes on */
static uint8_t g_live_ctlrow;  /* the options' cursor is on the cart's CONTROLS */
static uint8_t g_live_hold;    /* left that row upwards: UP waits for a release */
static uint8_t g_live_b4;      /* button 4, last frame */
static uint8_t g_live_opt;     /* 0 mode screen, 1 opening the options, 2 in
                                * them, 3 leaving them, 4 opening the course
                                * screen, 5 on it, 6 leaving it */
static uint8_t g_live_again;   /* button 4 on Options while still leaving */
static uint8_t g_live_b1;      /* button 1, the pass before */
static uint8_t g_live_faded;   /* SFX_SELECT was asked: no music now */
static uint8_t g_live_optn;    /* frames the game's options have been up */
/* The game's options screen is up (RAM_MENU_SCREEN) 32 frames before it has
 * set its rows: until then its level byte holds whatever was there. */
#define LIVE_OPT_READY 40u
static uint8_t g_live_dir;     /* the pulse being sent */
static uint8_t g_live_pulse;   /* its frames left (pressed for the first 4) */
static uint8_t g_live_len;     /* its length */
static uint16_t g_live_wait;
static uint32_t g_live_us;

static void live_log(const char *line);
static uint32_t g_live_n;        /* live-menu frames since the last log line */
static uint32_t g_live_run_us;   /* and the time they took */
static uint32_t g_live_max_us;   /* the longest of them */

static void live_frame(uint8_t pad, int silent)
{
    uint32_t t0 = uvm2_now_us();

    md_set_pad(&g_md, pad);
#if VR_SOUND
    g_snd_mute = (uint8_t)silent;
    sound_frame_begin();
#endif
    md_run_frame(&g_md);
#if VR_SOUND
    sound_frame_end();
#endif
    md_discard_scene(&g_md);
    g_live_n++;
    t0 = uvm2_now_us() - t0;
    g_live_run_us += t0;
    if (t0 > g_live_max_us)
        g_live_max_us = t0;
}

static void VR_COLD_FN live_start(void)
{
    int r;

    g_live_opt = 0;
    g_live_again = 0;
    g_live_pulse = 0;
    g_live_wait = 0;
    g_live_faded = 0;
    g_state_live = 1;
    r = load_state_file();
    g_state_live = 0;
    live_log(r == 0 ? "VRCORE live load=ok" : "VRCORE live load=FAILED");
    /* Nothing of the game's picture is shown: no rasterizer, no blitter,
     * whatever picture command the menus send (the title car alone cost
     * more than a frame's time on the console, local/vrpace-1211a.log). */
    md_set_svp_autoskip(&g_md, 0);
    if (r == 0) {
        md_set_svp_skip(&g_md, SVP_SKIP_RASTER | SVP_SKIP_BLIT);
        g_live = 2;
        g_live_us = uvm2_now_us();
        return;
    }
    machine_init();
    md_set_svp_skip(&g_md, SVP_SKIP_RASTER | SVP_SKIP_BLIT);
    map_reset();
    race_reset();
    g_boot_frame = 0;
    g_live = 1;
}

/* One of the game's menu sounds, asked of its sound driver the way the game
 * asks (its request byte in the Z80's memory, which the driver takes and
 * clears): for what the cart's screens do without the game. */
#define SFX_MOVE   0xA2u   /* the mode screen's cursor */
#define SFX_SELECT 0xA1u   /* START on a card: it also fades the music out */
#define SFX_MUSIC  0x81u   /* the mode screen's music, from its start */
static void live_sfx(uint8_t cmd)
{
#if VR_SOUND
    if (g_live == 2u) {
        g_zsnd.zram[0x1C09] = cmd;
        if (cmd == SFX_SELECT)
            g_live_faded = 1;
        else if (cmd == SFX_MUSIC)
            g_live_faded = 0;
    }
#else
    (void)cmd;
#endif
}

/* The pulse that moves the game's mode cursor from c towards the cart's
 * card: the top row is a ring of three, the bottom row two. */
static uint8_t live_mode_dir(uint32_t c, uint32_t want)
{
    int top = c <= 2u, wtop = want <= 1u;

    if (top && wtop)
        return c == 0u ? MD_RIGHT : c == 1u ? MD_LEFT
               : want == 1u ? MD_LEFT : MD_RIGHT;
    if (top)
        return MD_DOWN;
    if (wtop)
        return MD_UP;
    return c == 3u ? MD_RIGHT : MD_LEFT;
}

static void live_names(void)
{
    static const uint32_t table[3] = { 0x1DB96Au, 0x1DBAF8u, 0x1DBBF6u };
    static const uint8_t count[3] = { 23, 16, 11 };
    const uint8_t *rom = (const uint8_t *)(uintptr_t)(PSRAM_UNCACHED + VR_ROM_OFF);
    uint32_t k, i;

    for (k = 0; k < 3u; k++) {
        uint32_t idx = md_ram8(&g_md, RAM_OPT_BGM + k);
        uint32_t n = 0;

        g_optv[2u + k] = (uint8_t)idx;
        if (idx < count[k]) {
            const uint8_t *q = rom + table[k] + 4u * idx;
            uint32_t a = (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 |
                         (uint32_t)q[2] << 8 | q[3];

            if (a < VR_ROM_BYTES - OPT_NAME_MAX) {
                for (i = 0; i < OPT_NAME_MAX - 1u; i++) {
                    uint8_t c = rom[a + i];

                    if (c < 32u || c > 95u)
                        break;
                    g_optname[k][n++] = (char)c;
                }
            }
        }
        g_optname[k][n] = 0;
    }
}

/* One display pass of the live menus: the frames that are due, with the pad
 * the screen in front calls for.  `start` is the cart's button 4 on the
 * Options card. */
static void VR_COLD_FN live_step(int start)
{
    uint32_t t = uvm2_now_us();
    uint32_t n = 0;
    int b1;

    if (g_live == 1u) {
        /* Reset to the mode screen, as fast as it goes. */
        while (uvm2_now_us() - t < 14000u && g_boot_frame < LIVE_BOOT_FRAMES) {
            uint32_t f = g_boot_frame;

            live_frame((f >= 755u && f < 760u) || (f >= 815u && f < 820u)
                           ? MD_START : 0, 1);
            g_boot_frame++;
        }
        if (g_boot_frame >= LIVE_BOOT_FRAMES) {
            g_state_live = 1;
            live_log(save_state_file() == 0 ? "VRCORE live save=ok"
                                            : "VRCORE live save=FAILED");
            g_state_live = 0;
            g_live = 2;
            g_live_us = uvm2_now_us();
        }
        return;
    }
    /* The cart's screen changes at once; the game behind takes about a
     * second to open its options and most of one to leave them (its own
     * fades), and the pad waits for it. */
    if (start && g_live_opt >= 3u)
        g_live_again = 1;
    if (g_live_opt == 0u && g_over == 2u && !g_live_again) {
        /* The race's choices are up: the game's course screen behind. */
        g_live_opt = 4;
        g_live_wait = 0;
        g_live_pulse = 0;
    }
    if ((start && g_live_opt == 0u) || (g_live_again && g_live_opt == 0u)) {
        g_live_again = 0;
        g_live_opt = 1;
        g_live_wait = 0;
        g_live_pulse = 0;
        g_over = SCR_OPTIONS;
    }
    b1 = phys_button(1) != 0;
    if (g_live_opt == 2u && b1 && !g_live_b1 && !g_ctl_open) {
        /* Button 1 leaves (the game's START). */
        uint32_t lv = md_ram8(&g_md, RAM_OPT_LEVEL);

        if (lv < 3u)
            g_level = (uint8_t)lv;
        hud_save();
        g_live_opt = 3;
        g_live_pulse = 0;
        g_over = SCR_MODE;
        g_sel = 3;
        g_scr_us = 0;
        g_menu_prev = 0xFF;
    }
    g_live_b1 = (uint8_t)b1;
    if (t - g_live_us > 200000u)
        g_live_us = t - 16667u;   /* a long gap: do not run to catch up */
    while ((int32_t)(t - g_live_us) >= 16667 && n < 3u) {
        uint8_t pad = 0;
        uint32_t cur = md_ram8(&g_md, RAM_MODE_CURSOR);
        int in_opt = md_ram8(&g_md, RAM_MENU_SCREEN) == 0x23u;
        int in_course = md_ram8(&g_md, RAM_COURSE_SCREEN) == 0x0Du;

        if (g_live_opt >= 5u) {
            if (!in_course) {
                g_live_opt = 0;   /* the mode screen again */
                g_live_pulse = 0;
                live_log("VRCORE live course=off");
            } else {
                /* The game's 20-second clock never runs out here. */
                g_md.ram[RAM_COURSE_CLOCK] = 0x20;
                if (g_live_opt == 5u && g_over != 2u) {
                    g_live_opt = 6;
                    g_live_pulse = 0;
                }
                if (g_live_opt == 6u) {
                    /* B goes back: four frames, again every two seconds. */
                    if (g_live_pulse == 0u)
                        g_live_pulse = 120;
                    if (g_live_pulse > 116u)
                        pad = MD_B;
                    g_live_pulse--;
                } else {
                    if (g_live_pulse == 0u) {
                        uint32_t c = md_ram8(&g_md, g_mode ? RAM_FR_COURSE
                                                           : RAM_VR_COURSE);

                        if (c < 3u && c != g_course) {
                            g_live_dir = c < g_course ? MD_RIGHT : MD_LEFT;
                            g_live_pulse = 12;
                        }
                    }
                    if (g_live_pulse) {
                        if (g_live_pulse > 8u)
                            pad = g_live_dir;
                        g_live_pulse--;
                    }
                }
            }
        } else if (g_live_opt == 3u) {
            if (!in_opt) {
                uint32_t lv = md_ram8(&g_md, RAM_LEVEL);

                if (lv < 3u)
                    g_level = (uint8_t)lv;
                g_live_opt = 0;
                g_live_pulse = 0;
            } else {
                /* START for four frames, again every two seconds. */
                if (g_live_pulse == 0u)
                    g_live_pulse = 120;
                if (g_live_pulse > 116u)
                    pad = MD_START;
                g_live_pulse--;
            }
        } else if (g_live_opt == 2u) {
            int x = vpy_j1_x(), y = vpy_j1_y();
            uint32_t orow = md_ram8(&g_md, RAM_OPT_ROW);

            if (!in_opt) {
                /* The game left its options by itself. */
                uint32_t lv = md_ram8(&g_md, RAM_LEVEL);

                if (lv < 3u)
                    g_level = (uint8_t)lv;
                g_live_opt = 0;
                g_live_pulse = 0;
                g_over = SCR_MODE;
                g_sel = 3;
                g_scr_us = 0;
                g_menu_prev = 0xFF;
            } else {
                if (g_live_optn < 255u)
                    g_live_optn++;
                {
                    int up = y > STICK_ON, down = y < -STICK_ON;
                    int side = x > STICK_ON ? 1 : x < -STICK_ON ? -1 : 0;
                    int ready = g_live_optn >= LIVE_OPT_READY;

                    if (!down)
                        g_live_thru = 0;
                    if (!up)
                        g_live_hold = 0;
                    if (g_ctl_open) {
                        /* The controls page is up: the pad is its own. */
                        controls_step(x, y);
                        up = down = 1;   /* held on coming back */
                        side = 1;
                        g_live_b4 = 1;
                    } else if (g_live_ctlrow) {
                        /* The cart's CONTROLS row, under VOICE: button 4
                         * opens the page; nothing reaches the game. */
                        if (up && !g_live_vert) {
                            g_live_ctlrow = 0;
                            g_live_hold = 1;   /* not on up past VOICE */
                        } else if (phys_button(4) && !g_live_b4 && ready) {
                            controls_open();
                        }
                    } else if (g_live_hudrow) {
                        /* The cart's own HUD row, shown between the game's
                         * LEVEL and B.G.M.: the game's cursor waits on
                         * LEVEL and nothing here reaches the game.  The
                         * stick sideways changes the HUD, as it does the
                         * other rows; button 4, which plays their entry,
                         * has nothing to play here. */
                        if (side && !g_live_side && ready)
                            g_hud = (uint8_t)((g_hud + 3u + (uint32_t)side) % 3u);
                        if (up && !g_live_vert) {
                            g_live_hudrow = 0;
                        } else if (down && !g_live_vert) {
                            g_live_hudrow = 0;
                            g_live_thru = 1;   /* on to B.G.M. */
                        } else if (orow != 0u && pad == 0u) {
                            if (g_live_pulse == 0u)
                                g_live_pulse = 12;
                            if (g_live_pulse > 8u)
                                pad = MD_UP;
                        }
                    } else {
                        if (x > STICK_ON) pad |= MD_RIGHT;
                        if (x < -STICK_ON) pad |= MD_LEFT;
                        /* Button 4 chooses (the game plays the entry on A,
                         * B or C). */
                        if (phys_button(4)) pad |= MD_A;
                        if (phys_button(2)) pad |= MD_B;
                        if (phys_button(3)) pad |= MD_C;
                        if (orow == 0u) {
                            /* LEVEL: down is the HUD row, then B.G.M. */
                            if (g_live_thru)
                                pad |= MD_DOWN;
                            else if (down && !g_live_vert && ready)
                                g_live_hudrow = 1;
                        } else if (orow == 1u) {
                            /* B.G.M.: up is the HUD row (the game's cursor
                             * is then sent up to LEVEL). */
                            if (up && !g_live_vert && ready)
                                g_live_hudrow = 1;
                            if (down) pad |= MD_DOWN;
                        } else {
                            if (up && !g_live_hold) pad |= MD_UP;
                            /* VOICE is the game's last row here (its
                             * CONTROL has nothing for this pad and its EXIT
                             * is button 1); under it the cart's CONTROLS. */
                            if (down && orow < 3u) pad |= MD_DOWN;
                            if (down && !g_live_vert && orow == 3u && ready)
                                g_live_ctlrow = 1;
                        }
                        /* Should the game's cursor be below VOICE: back
                         * up. */
                        if (orow >= 4u && pad == 0u) {
                            if (g_live_pulse == 0u)
                                g_live_pulse = 12;
                            if (g_live_pulse > 8u)
                                pad = MD_UP;
                        }
                    }
                    g_live_side = (uint8_t)(side != 0);
                    g_live_vert = (uint8_t)(up || down);
                    g_live_b4 = (uint8_t)(g_ctl_open || phys_button(4));
                }
                if (g_live_optn < LIVE_OPT_READY)
                    pad = 0;
                if (g_live_pulse)
                    g_live_pulse--;
            }
        } else {
            static const uint8_t card[4] = { 0, 1, 3, 4 };
            /* Behind the race's choices the cursor stays on the race's
             * card. */
            uint32_t want = g_live_opt == 1u ? 4u
                            : g_live_opt == 4u || g_over == 2u
                                  ? (uint32_t)(g_mode & 1u)
                            : card[g_sel & 3u];

            if (g_live_opt == 1u && in_opt) {
                g_live_opt = 2;
                g_live_optn = 0;
                g_live_hudrow = 0;
                g_live_ctlrow = 0;
                g_ctl_open = 0;
                g_live_vert = 1;
                g_live_side = 1;
                g_live_b4 = 1;
                g_live_pulse = 0;
            } else if (g_live_opt == 4u && in_course) {
                g_live_opt = 5;
                g_live_pulse = 0;
                live_log("VRCORE live course=on");
            } else if (g_live_pulse == 0u) {
                if (cur != want) {
                    g_live_dir = live_mode_dir(cur, want);
                    g_live_len = 12;
                    g_live_pulse = 12;
                } else if (g_live_opt != 0u) {
                    /* The card is under the cursor: two STARTs ten frames
                     * apart open it, 50 frames after the second (measured
                     * on the PC, docs/research/menus.md).  Then nothing
                     * until it is open: a START there would leave it. */
                    g_live_dir = MD_START;
                    g_live_len = (g_live_wait & 1u) ? 110 : 10;
                    g_live_pulse = g_live_len;
                    if (++g_live_wait > 8u) {
                        g_live_pulse = 0;
                        if (g_live_opt == 1u) {
                            g_over = SCR_MODE;   /* it did not open: give up */
                            g_sel = 3;
                        }
                        g_live_opt = 0;   /* (the course screen: again) */
                    }
                }
            }
            if (g_live_pulse) {
                if ((uint32_t)g_live_len - g_live_pulse < 4u)
                    pad = g_live_dir;
                g_live_pulse--;
            }
        }
        live_frame(pad, 0);
        g_live_us += 16667u;
        n++;
    }
    {   /* the row as drawn: LEVEL, HUD, then the game's B.G.M., S.E., VOICE */
        uint32_t orow = md_ram8(&g_md, RAM_OPT_ROW);

        g_optv[0] = (uint8_t)(g_live_ctlrow ? 5u : g_live_hudrow ? 1u
                              : orow == 0u ? 0u : orow + 1u);
    }
    g_optv[1] = md_ram8(&g_md, g_live_opt == 2u &&
                                   g_live_optn >= LIVE_OPT_READY
                                   ? RAM_OPT_LEVEL : RAM_LEVEL);
    live_names();
}

static void over_tail_step(void)
{
    uint32_t t = uvm2_now_us();
    unsigned n = 0;

    if (g_over_tail == 0u)
        return;
    if (g_over_tail_us == 0u) {
        /* nothing of its picture is wanted any more */
        md_set_svp_autoskip(&g_md, 0);
        md_set_svp_skip(&g_md, SVP_SKIP_RASTER | SVP_SKIP_BLIT);
        g_over_tail_us = (t - 16667u) | 1u;
    }
    if (t - g_over_tail_us > 200000u)
        g_over_tail_us = t - 16667u;   /* a long gap: do not run to catch up */
    while (g_over_tail && (int32_t)(t - g_over_tail_us) >= 16667 && n < 3u) {
        live_frame(0, 0);
        g_over_tail_us += 16667u;
        g_over_tail--;
        n++;
    }
#if VR_SOUND
    if (g_over_tail == 0u)
        g_snd_mute = 1;
#endif
}

static void VR_COLD_FN menu_frame(void)
{
    int x = vpy_j1_x(), y = vpy_j1_y();
    uint8_t now = (uint8_t)((x > STICK_ON ? 1 : x < -STICK_ON ? 2 : 0) |
                            (y > STICK_ON || y < -STICK_ON ? 4 : 0) |
                            (phys_button(4) ? 8 : 0) |
                            (phys_button(1) ? 16 : 0) |
                            (y > STICK_ON ? 32 : y < -STICK_ON ? 64 : 0) |
                            (phys_button(3) ? 128 : 0));
    uint8_t pressed = (uint8_t)(now & ~g_menu_prev);
    uint32_t t = uvm2_now_us();
    int demo = 0;

    /* The race's choices too: going there and back does not load the mode
     * screen's state again (a pause, local/vracer-1211f.log). */
    int live_want = g_over == SCR_MODE || g_over == SCR_RECORDS ||
                    g_over == SCR_OPTIONS || g_over == 2u;

#if VR_SOUND
    /* No game is running behind the other screens: the chip would hold its
     * last notes for as long as they are up. */
    if (!live_want && !(g_over == 1u && g_over_tail))
        g_snd_mute = 1;
#endif
    if (!live_want)
        g_live = 0;
    else if (g_live == 0u)
        live_start();
    g_menu_prev = now;
    if (g_scr_us == 0u || pressed)
        g_scr_us = (t - 1u) | 1u;   /* never ahead of t, never 0 */
    if (g_over == SCR_TITLE) {
        /* Our pages: five seconds each, or the stick; button 4 goes into
         * the game, which opens with its demo.  There is no way back. */
        if (pressed & 17u)
            g_page = (uint8_t)((g_page + 1u) % TITLE_PAGES);
        else if (pressed & 2u)
            g_page = (uint8_t)((g_page + TITLE_PAGES - 1u) % TITLE_PAGES);
        else if (t - g_scr_us > (g_page < 2u ? TITLE_PAGE_US : CREDIT_PAGE_US)) {
            g_page = (uint8_t)((g_page + 1u) % TITLE_PAGES);
            g_scr_us = (t - 1u) | 1u;
        }
        if (!(pressed & 8u))
            return;
        g_page = 0;
        demo = 1;
    } else if (g_over == SCR_MODE) {
        if (pressed & 3u)
            g_sel ^= 1u;   /* a 2 x 2 grid */
        if (pressed & 96u)
            g_sel ^= 2u;
        g_sel &= 3u;
        if (pressed & 8u) {
            g_scr_us = 0;
            if (g_sel < 2u) {
                /* (the game's own select sound: live_step opens its
                 * course screen) */
                g_mode = g_sel;
                g_over = 2;
                g_sel = 0;
            } else if (g_sel == 2u) {
                live_sfx(SFX_SELECT);
                g_over = SCR_RECORDS;
                g_page = (uint8_t)(g_course << 2);
            } else {
                live_step(1);   /* the game opens its options (live_step) */
                return;
            }
            live_step(0);
            return;
        }
        live_step(0);
        if (g_live_opt != 0u || t - g_scr_us <= 30000000u)
            return;
        g_live = 0;
        demo = 1;   /* left alone: the demo again, as the game does */
    } else if (g_over == SCR_RECORDS) {
        uint32_t course = g_page >> 2, pg = g_page & 3u;

        if (pressed & 1u)
            course = (course + 1u) % 3u;
        if (pressed & 2u)
            course = (course + 2u) % 3u;
        if (pressed & 64u)
            pg = (pg + 1u) & 3u;
        if (pressed & 32u)
            pg = (pg + 3u) & 3u;
        if (g_page != (uint8_t)(course << 2 | pg))
            live_sfx(SFX_MOVE);
        g_page = (uint8_t)(course << 2 | pg);
        if (pressed & 16u) {   /* button 1 leaves, everywhere */
            if (g_live_faded)
                live_sfx(SFX_MUSIC);   /* as the game does from its options */
            g_over = SCR_MODE;
            g_sel = 2;
            g_page = 0;
            g_scr_us = 0;
        }
        live_step(0);
        return;
    } else if (g_over == SCR_RESULT) {
        if ((pressed & 7u) && g_res_n > 10u)
            g_page ^= 1u;
        if (pressed & (8u | 16u)) {
            g_page = 0;
            g_over = 2;
        }
        return;
    } else if (g_over == SCR_OPTIONS) {
        live_step(0);   /* the pad goes to the game's own options */
        return;
    } else if (pressed & 16u) {
        g_over = SCR_MODE;
        g_sel = g_mode;
        g_scr_us = 0;
        if (g_live)
            live_step(0);
        return;
    }
    if (demo) {
        /* The demo: the game from reset with no pad, so it runs its title
         * and attract mode.  The SVP skips follow the game's picture
         * command (md_set_svp_autoskip, docs/research/attract.md). */
        g_scr_us = 0;
        machine_init();
        md_set_svp_skip(&g_md, 0);
        md_set_svp_autoskip(&g_md, 1);
        map_reset();
        race_reset();
        g_state_loaded = 0;
        g_need_save = 0;
        g_boot_frame = 0;
        g_race = 1;
        g_over = 0;
        /* The recording when the card has one; else the game itself, which
         * is recorded as it runs. */
        if (play_begin() == 0) {
            g_demo = DEMO_PLAY;
        } else {
            rec_begin();
            g_demo = 1;
        }
        return;
    }
    if (g_over == 1u) {   /* game over: any button goes on to the choices */
        if (pressed & (8u | 16u)) {
            g_over = 2;
            g_over_tail = 0;
        } else {
            over_tail_step();   /* the game's game-over sound plays out */
        }
        return;
    }
    /* The race's choices: left and right the course, up or down the
     * gearbox, button 3 Free Run's laps. */
    if (g_menu_map.ok != 0x4D415054u && g_code_ok)
        menu_map_load();
    if (pressed & 1u)
        g_course = (uint8_t)((g_course + 1u) % 3u);
    if (pressed & 2u)
        g_course = (uint8_t)((g_course + 2u) % 3u);
    if (pressed & 4u)
        g_manual ^= 1u;
    if (g_mode && (pressed & 128u))
        g_laps = (uint8_t)((g_laps + 1u) & 3u);
    /* The course's sound is the game's own (its cursor follows); the
     * gearbox and the laps are the cart's alone. */
    if ((pressed & 4u) || (g_mode && (pressed & 128u)))
        live_sfx(SFX_MOVE);
    live_step(0);   /* the mode screen goes on behind */
    if (!(pressed & 8u))
        return;
    g_live = 0;   /* the race takes the machine */
    if (restart_race() == 0) {
        g_state_loaded = 1;
        g_boot_frame = RACE_FIRST_FRAME;
        g_race = 1;
    } else {
        machine_init();
        map_reset();
        race_reset();
        g_state_loaded = 0;
        g_need_save = 0;
        g_boot_frame = 0;
        g_race = 0;
    }
    g_over = 0;
    g_restart_press = 1;
}

static void autostart_frame(void)
{
    uint32_t f = g_boot_frame;
    uint32_t start_end = BOOT_FRAMES + START_COUNT * START_PERIOD;
    uint8_t pad = 0;

    if (g_mode && f >= BOOT_FRAMES && f < start_end) {
        /* Free Run (docs/research/menus.md): START to the title and to the
         * mode screen, RIGHT to Free Run, three STARTs to its course screen,
         * then that screen's lines in the ninth period: RIGHT for the
         * course, DOWN, RIGHT for the laps, DOWN, RIGHT for the manual
         * gearbox; the last START goes to the track. */
        uint32_t rel = f - BOOT_FRAMES;
        uint32_t index = rel / START_PERIOD;
        uint32_t pos = rel % START_PERIOD;

        if (pos >= START_IDLE) {
            if (index != 2u && index != 3u && index != 7u && index != 8u)
                pad = MD_START;
        } else if (index == 4u && pos < 5u) {
            pad = MD_RIGHT;   /* frames 940-944: the mode screen is up */
        } else if (index == 8u && pos % COURSE_PULSE_PERIOD < COURSE_PULSE_ON) {
            uint32_t k = pos / COURSE_PULSE_PERIOD;
            uint32_t c = g_course, l = g_laps;

            if (k < c)
                pad = MD_RIGHT;
            else if (k == c)
                pad = MD_DOWN;
            else if (k < c + 1u + l)
                pad = MD_RIGHT;
            else if (k == c + 1u + l)
                pad = MD_DOWN;
            else if (k == c + 2u + l && g_manual)
                pad = MD_RIGHT;
        }
    } else if (f >= BOOT_FRAMES && f < start_end) {
        uint32_t rel = f - BOOT_FRAMES;
        uint32_t index = rel / START_PERIOD;
        uint32_t pos = rel % START_PERIOD;

        /* The level, while the mode screen is up and before the course
         * screen reads it. */
        if (f == 940u)
            g_md.ram[RAM_LEVEL] = g_level;
        if (pos >= START_IDLE) {
            pad = MD_START;
            if (g_manual && index == MANUAL_START_INDEX)
                pad = (uint8_t)(pad | MD_A);
        } else if (index == MANUAL_START_INDEX && pos >= COURSE_PULSE_AT &&
                   pos < COURSE_PULSE_AT + g_course * COURSE_PULSE_PERIOD &&
                   (pos - COURSE_PULSE_AT) % COURSE_PULSE_PERIOD <
                       COURSE_PULSE_ON) {
            /* The menu's course: that many RIGHT presses on the game's
             * course-select screen (engine/host/vr_host.c --course). */
            pad = MD_RIGHT;
        }
    }

    md_set_pad(&g_md, pad);
#if VR_SOUND
    g_snd_mute = 1;
    sound_frame_begin();
#endif
#ifdef XIP_PROFILE
    {
        uint32_t e0 = uvm2_now_us();
        uint32_t m0 = g_md.m68k_us, s0 = g_md.svp_us;

        md_run_frame(&g_md);
        g_c_emu_us += uvm2_now_us() - e0;
        g_c_m68k_us += g_md.m68k_us - m0;
        g_c_svp_us += g_md.svp_us - s0;
    }
#else
    md_run_frame(&g_md);
#endif
#if VR_SOUND
    sound_frame_end();
#endif
    g_boot_frame++;

    if (g_boot_frame == RACE_FIRST_FRAME) {
        if (VR_SKIP)
    {
        /* The race's skips, set again by every picture command: the goal
         * sequence and the result after a finished race use other commands
         * and stall with the race's mask (docs/research/attract.md). */
        md_set_svp_skip(&g_md, SVP_SKIP_RASTER | SVP_SKIP_BLIT);
        md_set_svp_autoskip(&g_md, 1);
    }
        md_discard_scene(&g_md);
        g_last_scene_done = md_scene_count(&g_md);
        g_race = 1;
        /* Race frame 0 is now: save it before the first race frame runs. */
        g_need_save = 1;
        scores_apply();
    }
}

/* ------------------------------------------------------------------ */
/* scenes and statistics                                              */
/* ------------------------------------------------------------------ */

#if !VR_DUAL
static void convert_new_scene(void)
{
#ifdef XIP_PROFILE
    uint32_t t_ent = uvm2_now_us();
#endif
    uint32_t done = md_scene_count(&g_md);
    uint32_t n;
    uint32_t t0, t1;

    if (done == g_last_scene_done)
        return;
    g_last_scene_done = done;
    n = md_last_scene(&g_md, &g_polys[0].md, SVP_PACKET_MAX_POLYS);
    if (n > SVP_PACKET_MAX_POLYS)
        n = SVP_PACKET_MAX_POLYS;
    t0 = uvm2_now_us();
    /* The polygons were written through the uncached alias; vec_convert reads
     * them many times over (its shared-edge search is quadratic), so it reads
     * them through the cache after the stale lines are dropped.  Uncached, a
     * full scene took ~200 ms to convert on the console (2026-11-17). */
    xip_cache_invalidate_range((PSRAM_CACHED - 0x10000000u) + VR_POLYS_OFF,
                               (uintptr_t)n * sizeof(vr_poly_u));
#ifdef XIP_PROFILE
    xip_phase_enter(XIP_PHASE_VEC);
#endif
    /* Colour-distance threshold 45: keep an edge only where the front-most
     * colour 1.5 pixels outside the polygon is at least this far away in
     * RGB. */
    g_block_len = vec_convert(&g_work,
                              &((const vr_poly_u *)(uintptr_t)(PSRAM_CACHED + VR_POLYS_OFF))[0].vec,
                              n, cut_value(g_cut), 45u, g_block, BLOCK_MAX);
#ifdef XIP_PROFILE
    xip_phase_exit(XIP_PHASE_VEC);
#endif
    t1 = uvm2_now_us();
    g_win_vec_us += t1 - t0;
#ifdef XIP_PROFILE
    /* Task 73: vec is the whole convert_new_scene(), including the packet
     * copy and the cache invalidate, not just vec_convert(). */
    g_c_vec_us += uvm2_now_us() - t_ent;
#endif
    if (g_block_len > 0u) {
        g_have_block = 1;
        g_win_scenes++;
    }
}
#endif /* !VR_DUAL */

static void stats_reset(uint32_t now)
{
    g_win_btn[0] = g_win_btn[1] = g_win_btn[2] = g_win_btn[3] = 0;
    g_win_start_us = now;
    g_win_frames = 0;
    g_win_scenes = 0;
    g_win_m68k_us = 0;
    g_win_svp_us = 0;
    g_win_svp_interpreted = 0;
    g_win_svp_skipped = 0;
    g_seen_svp_interpreted = md_ops_interpreted(&g_md);
    g_seen_svp_skipped = md_ops_skipped(&g_md);
#ifdef M68K_PROFILE
    md_m68k_window_reset(&g_md);
#endif
#ifdef SVP_PROFILE
    svp_profile_reset();
#endif
    g_win_vec_us = 0;
    g_win_draw_us = 0;
    g_win_build_us = 0;
    g_win_build_n = 0;
    g_win_passes = 0;
    g_win_out_us = 0;
#if VR_SOUND
    g_snd_z80_us = 0;
    g_snd_fm_us = 0;
    g_snd_underruns = 0;
#endif
#if VR_C0PROF
    /* Task 83: the window's counted intervals.  An interval still open keeps
     * its parts; it is counted in the next window when it closes. */
    g_c0_win_n = 0;
    g_c0_win_frame_us = 0;
    g_c0_win_wait_us = 0;
    g_c0_win_m68k_us = 0;
    g_c0_win_svp_us = 0;
    g_c0_win_mdrest_us = 0;
    g_c0_win_acct_us = 0;
    g_c0_win_scene_us = 0;
    g_c0_win_view_us = 0;
    g_c0_win_chk_us = 0;
    g_c0_win_rest_us = 0;
    g_c0_win_scmax_us = 0;
#endif
#if VR_DUAL
    /* Task 77: the counters core 1 advances are read as deltas. */
    g_seen_c1_vec_us = g_c1_vec_us;
    g_seen_c1_draw_us = g_c1_draw_us;
    g_seen_c1_scenes = g_c1_scenes;
    g_seen_c1_draws = g_c1_draws;
#endif
#ifdef XIP_PROFILE
    /* Task 73: the committed-pass totals.  The current pass's g_c_* values
     * are not reset here: they are committed at the start of the next loop(),
     * which belongs to the new window. */
    g_t_pass_us = 0;
    g_t_emu_us = 0;
    g_t_m68k_us = 0;
    g_t_svp_us = 0;
    g_t_vec_us = 0;
    g_t_chk_us = 0;
    g_t_draw_us = 0;
    g_t_out_us = 0;
    g_t_frames = 0;
    g_t_passes = 0;
#endif
    xip_window_begin();
#if PSRAM_CODE_TEST
    g_win_strokes_peak = 0;
#endif
#ifdef VEC_PROFILE
    vec_profile_reset();
#endif
}

static int app_str(char *d, int n, const char *s)
{
    while (*s)
        d[n++] = *s++;
    return n;
}

#ifdef XIP_PROFILE
/* One phase of the VRCORE xip line: accesses per emulated frame and the hit
 * percentage. */
static int put_xip_phase(char *dst, int n, const char *name,
                         uint32_t hit, uint32_t acc, uint32_t frames)
{
    uint32_t per_frame = frames ? acc / frames : 0u;
    uint32_t pct = acc
        ? (uint32_t)(((uint64_t)hit * 100u + acc / 2u) / acc)
        : 0u;

    n = app_str(dst, n, name);
    n += put_u32(dst + n, per_frame);
    dst[n++] = '/';
    n += put_u32(dst + n, pct);
    dst[n++] = '%';
    return n;
}
#endif

#if PSRAM_CODE_TEST
extern const uint8_t psram_test_start[];
extern const uint8_t psram_test_end[];

/* A leaf checksum loop, copied into PSRAM at start.  Naked and with no
 * external references, so the bytes are position independent. */
__attribute__((naked, noinline, used))
static uint32_t psram_test_sum(const uint8_t *p, uint32_t n)
{
    __asm volatile(
        ".global psram_test_start\n"
        "psram_test_start:\n"
        "movs r2, #0\n"
        "1:\n"
        "cbz r1, 2f\n"
        "ldrb r3, [r0], #1\n"
        "add r2, r2, r3\n"
        "subs r1, r1, #1\n"
        "bne 1b\n"
        "2:\n"
        "mov r0, r2\n"
        "bx lr\n"
        ".global psram_test_end\n"
        "psram_test_end:\n");
}

static void psram_log(const char *s)
{
    const char *p = s;

    vpy_log("%s\n", s);
    volatile uint32_t *dr = (volatile uint32_t *)(uintptr_t)0x40070000u;

    while (*p)
        *dr = (uint8_t)*p++;
    *dr = '\n';
}

/* The result again with every VRCORE line: the start-up line is gone before
 * anyone connects the USB monitor. */
static char g_psram_line[64];

static void psram_code_test(void)
{
    uint8_t *code = (uint8_t *)(uintptr_t)(PSRAM_UNCACHED + VR_CODE_OFF);
    volatile uint8_t *data_u =
        (volatile uint8_t *)(uintptr_t)(PSRAM_UNCACHED + VR_DATA_OFF);
    const uint8_t *data_c =
        (const uint8_t *)(uintptr_t)(PSRAM_CACHED + VR_DATA_OFF);
    uint32_t size = (uint32_t)((uintptr_t)psram_test_end -
                               (uintptr_t)psram_test_start);
    uint32_t i, a = 0, b = 0, t0, t1, sram_us = 0, psram_us = 0;
    char line[96];
    int n = 0;

    if (uvm2_psram_ready != 1 || size == 0u || size > VR_TEST_BYTES) {
        n = app_str(line, n, "VRCORE psram ok=0 sram_us=0 psram_us=0");
        line[n] = 0;
        psram_log(line);
        return;
    }
    for (i = 0; i < VR_TEST_BYTES; i++)
        data_u[i] = (uint8_t)(i * 29u + 7u);
    for (i = 0; i < size; i++)
        code[i] = ((const uint8_t *)(uintptr_t)psram_test_start)[i];
    flash_flush_cache();

    t0 = uvm2_now_us();
    a = psram_test_sum(data_c, VR_TEST_BYTES);
    t1 = uvm2_now_us();
    sram_us = t1 - t0;

    t0 = uvm2_now_us();
    b = ((uint32_t (*)(const uint8_t *, uint32_t))
         ((uintptr_t)(PSRAM_CACHED + VR_CODE_OFF) | 1u))(data_c,
                                                        VR_TEST_BYTES);
    t1 = uvm2_now_us();
    psram_us = t1 - t0;

    n = app_str(line, n, "VRCORE psram ok=");
    line[n++] = (a == b) ? '1' : '0';
    n = app_str(line, n, " sram_us=");
    n += put_u32(line + n, sram_us);
    n = app_str(line, n, " psram_us=");
    n += put_u32(line + n, psram_us);
    line[n] = 0;
    psram_log(line);
    for (i = 0; i < (uint32_t)n && i + 1u < sizeof g_psram_line; i++)
        g_psram_line[i] = line[i];
    g_psram_line[i] = 0;
}
#endif

#ifdef VEC_PROFILE
/* put_u32 is small but GCC unrolls it at every inlined call, which costs
 * several KB of SRAM in the profile build.  Keep this wrapper out of line. */
static __attribute__((noinline)) int prof_u32(char *dst, uint32_t v)
{
    return put_u32(dst, v);
}

/* One line after the VRCORE line, sent the same two ways (USB monitor and
 * UART0, which Vectrex_EMU prints).  Times are per-call means over the last
 * second; counts are totals over the same second. */
static void stats_log_vec(void)
{
    vec_prof_t prof;
    uint32_t calls;
    char line[320];
    int n = 0;

    vec_profile_get(&prof);
    calls = prof.calls ? prof.calls : 1u;
    n = app_str(line, n, "VRCORE vec calls=");
    n += prof_u32(line + n, prof.calls);
    n = app_str(line, n, " total=");
    n += prof_u32(line + n, (uint32_t)(prof.total_us / calls));
    n = app_str(line, n, " setup=");
    n += prof_u32(line + n, (uint32_t)(prof.setup_us / calls));
    n = app_str(line, n, " edges=");
    n += prof_u32(line + n, (uint32_t)(prof.edges_us / calls));
    n = app_str(line, n, " shared=");
    n += prof_u32(line + n, (uint32_t)(prof.shared_us / calls));
    n = app_str(line, n, " fill=");
    n += prof_u32(line + n, (uint32_t)(prof.fill_us / calls));
    n = app_str(line, n, " chains=");
    n += prof_u32(line + n, (uint32_t)(prof.chains_us / calls));
    n = app_str(line, n, " order=");
    n += prof_u32(line + n, (uint32_t)(prof.order_us / calls));
    n = app_str(line, n, " out=");
    n += prof_u32(line + n, (uint32_t)(prof.out_us / calls));
    n = app_str(line, n, " polys=");
    n += prof_u32(line + n, prof.polys);
    n = app_str(line, n, " skipped_polys=");
    n += prof_u32(line + n, prof.skipped_polys);
    n = app_str(line, n, " samples=");
    n += prof_u32(line + n, prof.samples);
    n = app_str(line, n, " shared_compares=");
    n += prof_u32(line + n, prof.shared_compares);
    n = app_str(line, n, " filled_px=");
    n += prof_u32(line + n, prof.filled_px);
    line[n] = 0;

    vpy_log("%s\n", line);
    {
        const char *p = line;
        volatile uint32_t *dr = (volatile uint32_t *)(uintptr_t)0x40070000u;

        while (*p)
            *dr = (uint8_t)*p++;
        *dr = '\n';
    }
}
#endif

static void vcore_log(const char *line)
{
    vpy_log("%s\n", line);
    /* Vectrex_EMU has no USB monitor, so mirror the line on UART0, which the
     * emulator prints as "uvm2: ..." on stderr.  On the console it is a
     * harmless write to an uninitialised UART; the USB monitor has the line. */
    {
        const char *p = line;
        volatile uint32_t *dr = (volatile uint32_t *)(uintptr_t)0x40070000u;
        while (*p)
            *dr = (uint8_t)*p++;
        *dr = '\n';
    }
}

static void live_log(const char *line)
{
    vcore_log(line);
}

#ifdef XIP_PROFILE
/* Task 64: one run at start.  A 4 KB walk fits in the 16 KB XIP cache; a
 * 1 MB walk with a 64-byte stride does not, so each read is a new line.  The
 * counters give hits and accesses for each walk, and the two equations give
 * nanoseconds per hit and per miss.  When the counters read zero (the
 * emulator has no XIP model) the ns figures come from the loop counts and
 * src=0 says so. */
#define XIP_BENCH_SMALL  4096u
#define XIP_BENCH_BIG    (1024u * 1024u)
#define XIP_BENCH_STRIDE 64u
#define XIP_BENCH_REPS   8u

static void xip_walk(const volatile uint8_t *base, uint32_t bytes,
                     uint32_t stride, uint32_t reps)
{
    uint32_t i, r;

    for (r = 0; r < reps; r++)
        for (i = 0; i < bytes; i += stride)
            (void)*(const volatile uint32_t *)(base + i);
}

/* Task 73: the memory-latency walks.  2,048 words x 8 rounds is 16,384
 * 16-bit accesses each, well above the 4,096 minimum.  The PSRAM range is the
 * SVP's DRAM (uncached alias, PSRAM offset 0x400000): the race rewrites it
 * every frame.  Its first 2,048 words are saved in the idle converter work
 * area and put back afterwards, so the boot path is unchanged. */
#define BENCH_WORDS  2048u
#define BENCH_ROUNDS 8u
#define BENCH_ACCS   (BENCH_WORDS * BENCH_ROUNDS)

static uint32_t bench_wr(volatile uint16_t *p)
{
    uint32_t t0, t1, i, r;

    t0 = uvm2_now_us();
    for (r = 0; r < BENCH_ROUNDS; r++)
        for (i = 0; i < BENCH_WORDS; i++)
            p[i] = (uint16_t)(0xA55Au + r);
    t1 = uvm2_now_us();
    return t1 - t0;
}

static uint32_t bench_rd(const volatile uint16_t *p, uint32_t *sum)
{
    uint32_t t0, t1, i, r, acc = 0;

    t0 = uvm2_now_us();
    for (r = 0; r < BENCH_ROUNDS; r++)
        for (i = 0; i < BENCH_WORDS; i++)
            acc += p[i];
    t1 = uvm2_now_us();
    *sum = acc;
    return t1 - t0;
}

static void xip_benchmark(void)
{
    const volatile uint8_t *small = (const volatile uint8_t *)(uintptr_t)
        (PSRAM_CACHED + VR_BLOCK_OFF);
    const volatile uint8_t *big = (const volatile uint8_t *)(uintptr_t)
        (PSRAM_CACHED + VR_ROMW_OFF);
    uint32_t t0, t1, small_us, big_us;
    uint32_t small_hit, small_acc, big_hit, big_acc;
    uint32_t small_reads = (XIP_BENCH_SMALL / 4u) * XIP_BENCH_REPS;
    uint32_t big_reads = XIP_BENCH_BIG / XIP_BENCH_STRIDE;
    uint32_t hit_ns = 0, miss_ns = 0, src = 0;
    uint32_t unc_rd_us, unc_wr_us, sram_rd_us, sink;
    uint32_t unc_rd_ns, unc_wr_ns, sram_rd_ns;
    char line[128];
    int n = 0;

    xip_walk(small, XIP_BENCH_SMALL, 4u, 1u); /* warm: 4 KB fits */
    xip_counter_clear();
    t0 = uvm2_now_us();
    xip_walk(small, XIP_BENCH_SMALL, 4u, XIP_BENCH_REPS);
    t1 = uvm2_now_us();
    small_us = t1 - t0;
    xip_counter_read(&small_hit, &small_acc);

    flash_flush_cache(); /* drop every line before the cold walk */
    xip_counter_clear();
    t0 = uvm2_now_us();
    xip_walk(big, XIP_BENCH_BIG, XIP_BENCH_STRIDE, 1u);
    t1 = uvm2_now_us();
    big_us = t1 - t0;
    xip_counter_read(&big_hit, &big_acc);

    if (small_acc && big_acc) {
        int64_t det = (int64_t)small_hit * big_acc -
                      (int64_t)big_hit * small_acc;

        if (det > 0) {
            int64_t h = ((int64_t)small_us * 1000 *
                             ((int64_t)big_acc - big_hit) -
                         (int64_t)big_us * 1000 *
                             ((int64_t)small_acc - small_hit)) / det;
            int64_t m = ((int64_t)small_hit * big_us * 1000 -
                         (int64_t)big_hit * small_us * 1000) / det;

            if (h >= 0 && m >= 0) {
                hit_ns = (uint32_t)h;
                miss_ns = (uint32_t)m;
                src = 1;
            }
        }
    }
    if (!src) {
        hit_ns = small_reads
            ? (uint32_t)(((uint64_t)small_us * 1000u) / small_reads) : 0u;
        miss_ns = big_reads
            ? (uint32_t)(((uint64_t)big_us * 1000u) / big_reads) : 0u;
    }

    /* Task 73: the uncached PSRAM and SRAM 16-bit walks.  The DRAM words are
     * saved first and restored afterwards; the same saved array then serves
     * the SRAM read walk. */
    {
        volatile uint16_t *dr = (volatile uint16_t *)(uintptr_t)
            (PSRAM_UNCACHED + VR_DRAM_OFF);
        uint16_t *save = (uint16_t *)(void *)&g_work;
        uint32_t i;

        for (i = 0; i < BENCH_WORDS; i++)
            save[i] = dr[i];
        unc_wr_us = bench_wr(dr);
        unc_rd_us = bench_rd(dr, &sink);
        for (i = 0; i < BENCH_WORDS; i++)
            dr[i] = save[i];
        sram_rd_us = bench_rd(save, &sink);
    }
    unc_rd_ns = (uint32_t)(((uint64_t)unc_rd_us * 1000u) / BENCH_ACCS);
    unc_wr_ns = (uint32_t)(((uint64_t)unc_wr_us * 1000u) / BENCH_ACCS);
    sram_rd_ns = (uint32_t)(((uint64_t)sram_rd_us * 1000u) / BENCH_ACCS);

    n = app_str(line, n, "VRCORE bench hit_ns=");
    n += put_u32(line + n, hit_ns);
    n = app_str(line, n, " miss_ns=");
    n += put_u32(line + n, miss_ns);
    n = app_str(line, n, " unc_rd_ns=");
    n += put_u32(line + n, unc_rd_ns);
    n = app_str(line, n, " unc_wr_ns=");
    n += put_u32(line + n, unc_wr_ns);
    n = app_str(line, n, " sram_rd_ns=");
    n += put_u32(line + n, sram_rd_ns);
    n = app_str(line, n, " src=");
    n += put_u32(line + n, src);
    line[n] = 0;
    vcore_log(line);
    xip_window_begin();
}
#endif

#if VR_DUAL && VR_PACE_LOG
/* Integer square root, for the interval standard deviation. */
static uint32_t isqrt64(uint64_t v)
{
    uint64_t r = 0, bit = 1ull << 62;

    while (bit > v)
        bit >>= 2;
    while (bit != 0u) {
        if (v >= r + bit) {
            v -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return (uint32_t)r;
}

/* Task 79: one VRCORE pace line per stats window.  Core 1's records are read
 * with a read cursor, so each shown picture is counted once; the interval to
 * the previous window's last picture is included, making n intervals for n
 * pictures.  skip is the scenes core 0 dropped because core 1 was busy. */
static void stats_log_pace(void)
{
    uint32_t head = g_pace_head;
    uint32_t scan = g_pace_scan;
    uint32_t n = 0, lat_n = 0, intervals = 0, frames = 0;
    uint32_t ivmax = 0, latmax = 0;
    uint64_t iv_sum = 0, iv_sq = 0, lat_sum = 0, frame_sum = 0;
    uint32_t prev_screen = g_pace_prev_screen;
    uint32_t prev_frame = g_pace_prev_frame;
    int have_prev = g_pace_prev_valid;
    uint32_t skip = g_pace_skipped - g_pace_skip_seen;
    uint32_t ovr = uvm2_stats.overrun - g_pace_ovr_seen;
    uint32_t iv = 0, ivsd = 0, lat = 0, step = 0;
    char line[160];
    int k;

    uint32_t lst_sum = g_lst_sum, lst_n = g_lst_n, lst_max = g_lst_max,
             lst_o60 = g_lst_o60;

    g_pace_ovr_seen = uvm2_stats.overrun;
    g_lst_sum = 0;
    g_lst_n = 0;
    g_lst_max = 0;
    g_lst_o60 = 0;

    if (head - scan > VR_PACE_RING)
        scan = head - VR_PACE_RING;   /* the oldest records were overwritten */
    while (scan != head) {
        vr_pace_rec_t *r = &g_pace_ring[scan % VR_PACE_RING];
        uint32_t s1 = r->seq;
        uint32_t screen, done_us, done_frame;

        if (s1 & 1u)
            break;                    /* core 1 is writing it; retry next log */
        __asm volatile ("dmb" ::: "memory");
        screen = r->screen_us;
        done_us = r->done_us;
        done_frame = r->done_frame;
        __asm volatile ("dmb" ::: "memory");
        if (r->seq != s1)
            break;
        n++;
        if (screen >= done_us) {
            uint32_t l = screen - done_us;

            lat_sum += l;
            lat_n++;
            if (l > latmax)
                latmax = l;
        }
        if (have_prev) {
            if (screen >= prev_screen) {
                uint32_t d = screen - prev_screen;

                iv_sum += d;
                iv_sq += (uint64_t)d * d;
                if (d > ivmax)
                    ivmax = d;
                intervals++;
            }
            if (done_frame >= prev_frame) {
                frame_sum += done_frame - prev_frame;
                frames++;
            }
        }
        prev_screen = screen;
        prev_frame = done_frame;
        have_prev = 1;
        scan++;
    }
    g_pace_scan = scan;
    g_pace_prev_screen = prev_screen;
    g_pace_prev_frame = prev_frame;
    g_pace_prev_valid = have_prev;
    g_pace_skip_seen = g_pace_skipped;

    if (lat_n != 0u)
        lat = (uint32_t)(lat_sum / lat_n / 1000u);
    latmax /= 1000u;
    if (intervals != 0u) {
        uint64_t mean = iv_sum / intervals;
        uint64_t num = iv_sq * intervals - iv_sum * iv_sum;
        uint64_t den = (uint64_t)intervals * intervals;

        iv = (uint32_t)(mean / 1000u);
        ivsd = isqrt64(num / den) / 1000u;
        ivmax /= 1000u;
    }
    if (frames != 0u)
        step = (uint32_t)(frame_sum * 10u / frames);

    k = app_str(line, 0, "VRCORE pace n=");
    k += put_u32(line + k, n);
    k = app_str(line, k, " iv=");
    k += put_u32(line + k, iv);
    k = app_str(line, k, " ivsd=");
    k += put_u32(line + k, ivsd);
    k = app_str(line, k, " ivmax=");
    k += put_u32(line + k, ivmax);
    k = app_str(line, k, " lat=");
    k += put_u32(line + k, lat);
    k = app_str(line, k, " latmax=");
    k += put_u32(line + k, latmax);
    k = app_str(line, k, " step=");
    k += put_u32(line + k, step);
    k = app_str(line, k, " skip=");
    k += put_u32(line + k, skip);
    k = app_str(line, k, " ovr=");
    k += put_u32(line + k, ovr);
    /* Task 82: bus cycles per new picture's list (1500 per ms, before the
     * filler): mean, largest, and those over the 60 Hz limit, of lstn. */
    k = app_str(line, k, " lst=");
    k += put_u32(line + k, lst_n ? lst_sum / lst_n : 0u);
    k = app_str(line, k, " lstmax=");
    k += put_u32(line + k, lst_max);
    k = app_str(line, k, " o60=");
    k += put_u32(line + k, lst_o60);
    k = app_str(line, k, " lstn=");
    k += put_u32(line + k, lst_n);
    line[k] = 0;
    vcore_log(line);
}
#endif

/* The once-a-second VRCORE lines: 4 KB of code that runs once a second, so it
 * lives in the cold section (main.c is compiled -mlong-calls, cold.cmake).
 * It must not run before the CODE file is loaded; the profile build has no
 * cold code and keeps it in SRAM. */
static void VR_COLD_FN stats_log_body(void);
static void stats_log(void)
{
#ifndef M68K_PROFILE
    if (!g_code_ok)
        return;
#endif
    stats_log_body();
}

/* Start-up probe (the flash when the menu first appears).  The lists were
 * found identical across it, so this records the timing of the first
 * C1F_PASSES display passes, one sample per worker call: the time since the
 * previous call (per, 0.1 ms), the SDK's list time (exe, 0.1 ms) and input
 * time (inp, 0.01 ms) of the pass before, and its overrun count (ovr).
 * Logged once, 16 passes a line. */
#define C1F_PASSES 48
static uint8_t g_c1f_per[C1F_PASSES], g_c1f_exe[C1F_PASSES];
static uint8_t g_c1f_inp[C1F_PASSES], g_c1f_ovr[C1F_PASSES];
static volatile uint8_t g_c1f_n;
static uint8_t g_c1f_logged;

static uint8_t c1f_u8(uint32_t v)
{
    return v > 255u ? 255u : (uint8_t)v;
}

static void vr_worker_probe(void)
{
    static uint32_t last;
    uint32_t now = uvm2_now_us();
    uint8_t i = g_c1f_n;

    if (i < C1F_PASSES) {
        g_c1f_per[i] = c1f_u8(last ? (now - last) / 100u : 0u);
        g_c1f_exe[i] = c1f_u8(uvm2_stats.us_exec / 100u);
        g_c1f_inp[i] = c1f_u8(uvm2_stats.us_input / 10u);
        g_c1f_ovr[i] = (uint8_t)uvm2_stats.overrun;
        g_c1f_n = (uint8_t)(i + 1u);
    }
    last = now;
    vr_worker();
}

static void c1f_draw(uint32_t cost)
{
    (void)cost;
}

static void VR_COLD_FN c1f_line(const char *head, const uint8_t *v, int n)
{
    char l[160];
    int k = app_str(l, 0, head), i;

    for (i = 0; i < n; i++) {
        if (i)
            l[k++] = ',';
        k += put_u32(l + k, v[i]);
    }
    l[k] = 0;
    vcore_log(l);
}

static void VR_COLD_FN stats_log_c1first(void)
{
    int i;

    if (g_c1f_logged || g_c1f_n < C1F_PASSES)
        return;
    g_c1f_logged = 1;
    for (i = 0; i < C1F_PASSES; i += 16) {
        c1f_line("VRCORE c1 per=", g_c1f_per + i, 16);
        c1f_line("VRCORE c1 exe=", g_c1f_exe + i, 16);
        c1f_line("VRCORE c1 inp=", g_c1f_inp + i, 16);
        c1f_line("VRCORE c1 ovr=", g_c1f_ovr + i, 16);
    }
}

static void VR_COLD_FN stats_log_body(void)
{
    stats_log_c1first();
#if VR_DUAL
    /* Task 77: vec/draw/scenes happened on core 1; take this window's deltas. */
    g_win_vec_us = g_c1_vec_us - g_seen_c1_vec_us;
    g_win_draw_us = g_c1_draw_us - g_seen_c1_draw_us;
    g_win_scenes = g_c1_scenes - g_seen_c1_scenes;
    g_win_build_n = g_c1_draws - g_seen_c1_draws;
#endif
    uint32_t elapsed = uvm2_now_us() - g_win_start_us;
    uint32_t frames = g_win_frames;
    uint32_t fps10 = 0, sps10 = 0;
    uint32_t m68k_ms = 0, svp_ms = 0, vec_ms = 0;
    uint32_t fpl10 = 0, out_ms = 0, build_ms = 0, wait_ms = 0;
    uint32_t ffpct = 0;
    uint32_t svp_window = g_win_svp_interpreted + g_win_svp_skipped;
    char line[192];
    char mem[160];
    int n = 0;
    int mn;
    xip_window_t xw;
    uint32_t xip_pct;

    if (elapsed == 0u)
        elapsed = 1u;
    xip_window_get(&xw);
    if (xw.hit > xw.acc)
        xw.hit = xw.acc;
    xip_pct = xw.acc
        ? (uint32_t)(((uint64_t)xw.hit * 100u + xw.acc / 2u) / xw.acc)
        : 0u;
    fps10 = (uint32_t)(((uint64_t)frames * 10000000u) / elapsed);
    sps10 = (uint32_t)(((uint64_t)g_win_scenes * 10000000u) / elapsed);
    if (frames != 0u) {
        m68k_ms = g_win_m68k_us / frames / 1000u;
        svp_ms = g_win_svp_us / frames / 1000u;
#if !VR_DUAL
        vec_ms = g_win_vec_us / frames / 1000u;
#endif
    }
#if VR_DUAL
    /* Task 77: vec_ms is core 1's mean per converted scene, build_ms its
     * mean per drawn pass; see docs/research/frame-time.md. */
    if (g_win_scenes != 0u)
        vec_ms = g_win_vec_us / g_win_scenes / 1000u;
#endif
    if (g_win_passes != 0u) {
        fpl10 = (uint32_t)(((uint64_t)frames * 10u) / g_win_passes);
        out_ms = g_win_out_us / g_win_passes / 1000u;
#if VR_DUAL
        build_ms = g_win_build_n != 0u
            ? g_win_draw_us / g_win_build_n / 1000u : 0u;
#else
        build_ms = g_win_build_us / g_win_passes / 1000u;
#endif
        wait_ms = out_ms >= build_ms ? out_ms - build_ms : 0u;
    }
    if (svp_window)
        ffpct = (uint32_t)(((uint64_t)g_win_svp_skipped * 100u) / svp_window);
    n = app_str(line, n, "VRCORE mhz=");
    n += put_u32(line + n, UVM2_SYS_MHZ);
    n = app_str(line, n, " emu_fps=");
    n += put_u32(line + n, fps10 / 10u);
    line[n++] = '.';
    n += put_u32(line + n, fps10 % 10u);
    n = app_str(line, n, " scenes_s=");
    n += put_u32(line + n, sps10 / 10u);
    line[n++] = '.';
    n += put_u32(line + n, sps10 % 10u);
    n = app_str(line, n, " m68k_ms=");
    n += put_u32(line + n, m68k_ms);
    n = app_str(line, n, " svp_ms=");
    n += put_u32(line + n, svp_ms);
    n = app_str(line, n, " xlat=");
    n += put_u32(line + n, g_md.svp.xlat != NULL ? 1u : 0u);
    n = app_str(line, n, " ffpct=");
    n += put_u32(line + n, ffpct);
    n = app_str(line, n, " vec_ms=");
    n += put_u32(line + n, vec_ms);
    n = app_str(line, n, " fpl=");
    n += put_u32(line + n, fpl10 / 10u);
    line[n++] = '.';
    n += put_u32(line + n, fpl10 % 10u);
    n = app_str(line, n, " out_ms=");
    n += put_u32(line + n, out_ms);
    n = app_str(line, n, " build_ms=");
    n += put_u32(line + n, build_ms);
#if !VR_DUAL
    /* Two-core builds leave it out: it is always 0 there, and without it the
     * line stays clear of the length at which the log loses its newline
     * (149 characters ran into the next line on the console). */
    n = app_str(line, n, " wait_ms=");
    n += put_u32(line + n, wait_ms);
#endif
    n = app_str(line, n, " cut=");
    n += put_u32(line + n, cut_value(g_cut));
    n = app_str(line, n, " auto=");
    line[n++] = (g_cut == VR_CUT_AUTO) ? '1' : '0';
    n = app_str(line, n, " race=");
    n += put_u32(line + n, g_race_frames);
    /* vpy_log cuts a line at 158 characters, newline included, and the USB
     * monitor then shows nothing at all: keep this line well under that. */
    line[n] = 0;

    vcore_log(line);
#if VR_SOUND
    /* Task 100: sound work per second of wall time, the jack's underruns, and
     * the key-on/DAC counts since start. */
    {
        uint32_t zms = (uint32_t)(((uint64_t)g_snd_z80_us * 1000u) / elapsed);
        uint32_t fms = (uint32_t)(((uint64_t)g_snd_fm_us * 1000u) / elapsed);
        uint32_t tms = (uint32_t)(((uint64_t)(g_snd_z80_us + g_snd_fm_us) *
                                   1000u) / elapsed);
        char sline[208];
        int sl = 0;
        int si;

        sl = app_str(sline, sl, "VRCORE snd ms=");
        sl += put_u32(sline + sl, tms);
        sl = app_str(sline, sl, " z80_ms=");
        sl += put_u32(sline + sl, zms);
        sl = app_str(sline, sl, " fm_ms=");
        sl += put_u32(sline + sl, fms);
        sl = app_str(sline, sl, " under=");
        sl += put_u32(sline + sl, g_snd_underruns);
        sl = app_str(sline, sl, " keyons=");
        for (si = 0; si < 6; si++) {
            if (si)
                sline[sl++] = ',';
            sl += put_u32(sline + sl, g_snd_keyon[si]);
        }
#if VR_SND_C1
        /* The queue to core 1 at its deepest, core 1's late passes, and the
         * two stacks' deepest bytes with the SDK's overflow bits. */
        sl = app_str(sline, sl, " q=");
        sl += put_u32(sline + sl, g_snd_qmax);
        g_snd_qmax = 0;
        sl = app_str(sline, sl, " fill=");
        sl += put_u32(sline + sl, g_snd_fill);
        g_snd_fill = 0;
        sl = app_str(sline, sl, " ovr=");
        sl += put_u32(sline + sl, uvm2_stats.overrun);
        sl = app_str(sline, sl, " stk=");
        sl += put_u32(sline + sl, uvm2_stats.stack0_peak);
        sline[sl++] = ',';
        sl += put_u32(sline + sl, uvm2_stats.stack1_peak);
        sline[sl++] = ',';
        sl += put_u32(sline + sl, uvm2_stats.stack_overflow);
#endif
        sl = app_str(sline, sl, " dac=");
        sl += put_u32(sline + sl, g_snd_dac);
        /* The live menus: the game's frames in the window, their time and
         * the longest one (ms). */
        sl = app_str(sline, sl, " live=");
        sl += put_u32(sline + sl, g_live_n);
        sline[sl++] = ',';
        sl += put_u32(sline + sl, g_live_run_us / 1000u);
        sline[sl++] = ',';
        sl += put_u32(sline + sl, g_live_max_us / 1000u);
        g_live_n = 0;
        g_live_run_us = 0;
        g_live_max_us = 0;
        sline[sl] = 0;
        vcore_log(sline);
    }
#endif
#if VR_DUAL
    /* The cut the window's conversions used: their mean, smallest, largest
     * and count, and whether the cut is automatic. */
    {
        uint32_t cs = g_cutw_sum, cn = g_cutw_n, cmin = g_cutw_min,
                 cmax = g_cutw_max;
        char kline[128];
        int kl = 0;

        g_cutw_sum = 0;
        g_cutw_n = 0;
        g_cutw_min = 0xFFFFFFFFu;
        g_cutw_max = 0;
        kl = app_str(kline, kl, "VRCORE cut auto=");
        kl += put_u32(kline + kl, g_cut == VR_CUT_AUTO ? 1u : 0u);
        kl = app_str(kline, kl, " avg=");
        kl += put_u32(kline + kl, cn ? (cs + cn / 2u) / cn : 0u);
        kl = app_str(kline, kl, " min=");
        kl += put_u32(kline + kl, cn ? cmin : 0u);
        kl = app_str(kline, kl, " max=");
        kl += put_u32(kline + kl, cmax);
        kl = app_str(kline, kl, " n=");
        kl += put_u32(kline + kl, cn);
        kl = app_str(kline, kl, " giveup=");
        kl += put_u32(kline + kl, g_room_giveups);
        kl = app_str(kline, kl, " drop=");
        kl += put_u32(kline + kl, g_scene_drops);
        /* The HUD option and the bus cycles its lap times took (the
         * largest picture of the window). */
        kl = app_str(kline, kl, " hud=");
        kl += put_u32(kline + kl, g_hud);
        kl = app_str(kline, kl, " lapcyc=");
        kl += put_u32(kline + kl, g_hud_cyc);
        g_hud_cyc = 0;
        kline[kl] = 0;
        vcore_log(kline);
    }
#endif
#if VR_C0PROF
    /* Task 83: where core 0's time goes per race frame, microseconds.  `n` is
     * the counted intervals, `frame` their mean wall time, every other field
     * a window total divided by `n`; `scmax` is the largest single
     * mail_publish_scene() call. */
    {
        uint32_t cn = g_c0_win_n;
        uint32_t cd = cn ? cn : 1u;
        char cline[240];
        int cl = 0;

        cl = app_str(cline, cl, "VRCORE c0 n=");
        cl += put_u32(cline + cl, cn);
        cl = app_str(cline, cl, " frame=");
        cl += put_u32(cline + cl, g_c0_win_frame_us / cd);
        cl = app_str(cline, cl, " wait=");
        cl += put_u32(cline + cl, g_c0_win_wait_us / cd);
        cl = app_str(cline, cl, " m68k=");
        cl += put_u32(cline + cl, g_c0_win_m68k_us / cd);
        cl = app_str(cline, cl, " svp=");
        cl += put_u32(cline + cl, g_c0_win_svp_us / cd);
        cl = app_str(cline, cl, " mdrest=");
        cl += put_u32(cline + cl, g_c0_win_mdrest_us / cd);
#ifdef MD_SPLITPROF
        {
            extern uint32_t md_split_exec_cyc, md_split_hook_cyc,
                            md_split_instr;
            static uint32_t on;

            if (!on) {
                *(volatile uint32_t *)0xE000EDFCu |= 1u << 24;
                *(volatile uint32_t *)0xE0001000u |= 1u;
                on = 1;
            }
            cl = app_str(cline, cl, " exec=");
            cl += put_u32(cline + cl, md_split_exec_cyc / UVM2_SYS_MHZ / cd);
            cl = app_str(cline, cl, " hook=");
            cl += put_u32(cline + cl, md_split_hook_cyc / UVM2_SYS_MHZ / cd);
            cl = app_str(cline, cl, " ins=");
            cl += put_u32(cline + cl, md_split_instr / cd);
            md_split_exec_cyc = 0;
            md_split_hook_cyc = 0;
            md_split_instr = 0;
        }
#endif
#ifdef SVP_BODYPROF
        {
            extern uint32_t svp_bodyprof_cyc, svp_bodyprof_blk;
            static uint32_t on;

            if (!on) {
                *(volatile uint32_t *)0xE000EDFCu |= 1u << 24;
                *(volatile uint32_t *)0xE0001000u |= 1u;
                on = 1;
            }
            cl = app_str(cline, cl, " body=");
            cl += put_u32(cline + cl, svp_bodyprof_cyc / UVM2_SYS_MHZ / cd);
            cl = app_str(cline, cl, " blk=");
            cl += put_u32(cline + cl, svp_bodyprof_blk / cd);
            svp_bodyprof_cyc = 0;
            svp_bodyprof_blk = 0;
        }
#endif
        cl = app_str(cline, cl, " acct=");
        cl += put_u32(cline + cl, g_c0_win_acct_us / cd);
        cl = app_str(cline, cl, " scene=");
        cl += put_u32(cline + cl, g_c0_win_scene_us / cd);
        cl = app_str(cline, cl, " view=");
        cl += put_u32(cline + cl, g_c0_win_view_us / cd);
        cl = app_str(cline, cl, " chk=");
        cl += put_u32(cline + cl, g_c0_win_chk_us / cd);
        cl = app_str(cline, cl, " rest=");
        cl += put_u32(cline + cl, g_c0_win_rest_us / cd);
        cl = app_str(cline, cl, " scmax=");
        cl += put_u32(cline + cl, g_c0_win_scmax_us);
        cline[cl] = 0;
        vcore_log(cline);
    }
#endif
    /* New fields go on a second line: the main one is already near the cut. */
    mn = app_str(mem, 0, "VRCORE mem rom=");
    mn += put_u32(mem + mn, g_rom_ok ? 1u : 0u);
    mn = app_str(mem, mn, " romerr=");
    mn += put_u32(mem + mn, s_romerr);
    mn = app_str(mem, mn, " qmi=0x");
    mn += put_hex32(mem + mn, qmi_hw->m[1].timing);
    mn = app_str(mem, mn, " code=");
    mn += put_u32(mem + mn, g_code_ok ? 1u : 0u);
    mn = app_str(mem, mn, " xip=");
    mn += put_u32(mem + mn, xip_pct);
    mn = app_str(mem, mn, " codeerr=");
    mn += put_u32(mem + mn, s_codeerr);
    if (s_codeerr) {
        mn = app_str(mem, mn, "@0x");
        mn += put_hex32(mem + mn, s_codeerr_first);
    }
    mn = app_str(mem, mn, " pc=0x");
    mn += put_hex32(mem + mn, m68k_get_reg(NULL, M68K_REG_PC));
    mn = app_str(mem, mn, " sr=0x");
    mn += put_hex32(mem + mn, m68k_get_reg(NULL, M68K_REG_SR));
    mn = app_str(mem, mn, " spc=0x");
    mn += put_hex32(mem + mn, g_md.svp.pc);
    mn = app_str(mem, mn, " over=");
    mn += put_u32(mem + mn, g_over ? 1u : 0u);
    mem[mn] = 0;
    vcore_log(mem);
    /* The settings, for the start-up that does not apply them (2026-12-28):
     * the reads the game's file took, the first failure's codes, the button
     * map and the stage in force now, and the card's counters. */
    mn = app_str(mem, 0, "VRCORE cfg tries=");
    mn += put_u32(mem + mn, g_cfg_tries);
    mn = app_str(mem, mn, " fres=");
    mn += put_u32(mem + mn, g_cfg_fres);
    mn = app_str(mem, mn, " step=");
    mn += put_u32(mem + mn, g_cfg_step);
    mn = app_str(mem, mn, " bytes=");
    mn += put_u32(mem + mn, g_cfg_bytes);
    mn = app_str(mem, mn, " after=");
    mn += put_u32(mem + mn, g_cfg_after);
    mn = app_str(mem, mn, " btn=");
    mn += put_u32(mem + mn, (uint32_t)uvm2_setting_buttons);
    mn = app_str(mem, mn, " stage=");
    mn += put_u32(mem + mn, (uint32_t)uvm2_stage[0][0]);
    mn = app_str(mem, mn, ",");
    mn += put_u32(mem + mn, (uint32_t)uvm2_stage[0][1]);
    mn = app_str(mem, mn, " multi=");
    mn += put_u32(mem + mn, uvm2_sd_diag.multi);
    mn = app_str(mem, mn, " combo=");
    mn += put_u32(mem + mn, (uint32_t)(uvm2_boot_combo + 1));
    mem[mn] = 0;
    vcore_log(mem);
#ifdef XIP_PROFILE
    /* Task 73: where one race pass's time goes, microseconds per pass,
     * averaged over the window's committed race passes.  Every part comes
     * from the same pass set, so they add up to pass. */
    {
        uint32_t passes = g_t_passes ? g_t_passes : 1u;
        uint32_t pass_us = g_t_pass_us / passes;
        uint32_t emu_us = g_t_emu_us / passes;
        uint32_t m68k_us_t = g_t_m68k_us / passes;
        uint32_t svp_us_t = g_t_svp_us / passes;
        uint32_t vec_us_t = g_t_vec_us / passes;
        uint32_t chk_us_t = g_t_chk_us / passes;
        uint32_t draw_us_t = g_t_draw_us / passes;
        uint32_t out_us_t = g_t_out_us / passes;
        uint32_t frest_us = (emu_us > m68k_us_t + svp_us_t)
            ? emu_us - m68k_us_t - svp_us_t : 0u;
        uint32_t used = emu_us + vec_us_t + chk_us_t + draw_us_t + out_us_t;
        uint32_t rest_us = pass_us > used ? pass_us - used : 0u;
        uint32_t tfpl10 = g_t_passes
            ? (uint32_t)(((uint64_t)g_t_frames * 10u) / g_t_passes) : 0u;
        char tline[160];
        int tl = 0;

        tl = app_str(tline, tl, "VRCORE time pass=");
        tl += put_u32(tline + tl, pass_us);
        tl = app_str(tline, tl, " emu=");
        tl += put_u32(tline + tl, emu_us);
        tl = app_str(tline, tl, " m68k=");
        tl += put_u32(tline + tl, m68k_us_t);
        tl = app_str(tline, tl, " svp=");
        tl += put_u32(tline + tl, svp_us_t);
        tl = app_str(tline, tl, " frest=");
        tl += put_u32(tline + tl, frest_us);
        tl = app_str(tline, tl, " vec=");
        tl += put_u32(tline + tl, vec_us_t);
        tl = app_str(tline, tl, " chk=");
        tl += put_u32(tline + tl, chk_us_t);
        tl = app_str(tline, tl, " draw=");
        tl += put_u32(tline + tl, draw_us_t);
        tl = app_str(tline, tl, " out=");
        tl += put_u32(tline + tl, out_us_t);
        tl = app_str(tline, tl, " rest=");
        tl += put_u32(tline + tl, rest_us);
        tl = app_str(tline, tl, " fpl=");
        tl += put_u32(tline + tl, tfpl10);
        tline[tl] = 0;
        vcore_log(tline);
    }
#endif
#ifdef XIP_PROFILE
    {
        uint32_t i, sum_hit = 0, sum_acc = 0;
        uint32_t else_hit, else_acc;
        char xline[128];
        int xl = 0;

        for (i = 0; i < XIP_PHASE_N; i++) {
            sum_hit += xw.phase_hit[i];
            sum_acc += xw.phase_acc[i];
        }
        if (sum_hit > xw.hit)
            sum_hit = xw.hit;
        if (sum_acc > xw.acc)
            sum_acc = xw.acc;
        else_hit = xw.hit - sum_hit;
        else_acc = xw.acc - sum_acc;
        xl = app_str(xline, xl, "VRCORE xip ");
        xl = put_xip_phase(xline, xl, "m68k=", xw.phase_hit[0],
                           xw.phase_acc[0], frames);
        xline[xl++] = ' ';
        xl = put_xip_phase(xline, xl, "svp=", xw.phase_hit[1],
                           xw.phase_acc[1], frames);
        xline[xl++] = ' ';
        xl = put_xip_phase(xline, xl, "vec=", xw.phase_hit[2],
                           xw.phase_acc[2], frames);
        xline[xl++] = ' ';
        xl = put_xip_phase(xline, xl, "else=", else_hit, else_acc, frames);
        xline[xl] = 0;
        vcore_log(xline);
    }
#endif
#ifdef M68K_PROFILE
    /* Task 62: the 68000 line.  ipf is instructions per emulated frame,
     * us1k is m68k microseconds per 1,000 instructions, cb is the share of
     * m68k_us spent inside the memory callbacks, and the four counts are
     * callbacks per emulated frame by kind. */
    if (frames != 0u) {
        md_m68k_window_t win;
        uint32_t ipf;
        uint32_t us1k;
        uint32_t cb_pct;
        char mline[128];
        int ml = 0;

        md_m68k_window_get(&win);
        ipf = (uint32_t)(win.instr / frames);
        us1k = win.instr
            ? (uint32_t)(((uint64_t)g_win_m68k_us * 1000u) / win.instr)
            : 0u;
        cb_pct = g_win_m68k_us
            ? (uint32_t)(((uint64_t)win.cb_us * 100u) / g_win_m68k_us)
            : 0u;
        ml = app_str(mline, ml, "VRCORE m68k ipf=");
        ml += put_u32(mline + ml, ipf);
        ml = app_str(mline, ml, " us1k=");
        ml += put_u32(mline + ml, us1k);
        ml = app_str(mline, ml, " cb=");
        ml += put_u32(mline + ml, cb_pct);
        ml = app_str(mline, ml, "% rom=");
        ml += put_u32(mline + ml, win.cb[MD_CB_ROM] / frames);
        ml = app_str(mline, ml, " ram=");
        ml += put_u32(mline + ml, win.cb[MD_CB_WORK_RAM] / frames);
        ml = app_str(mline, ml, " dram=");
        ml += put_u32(mline + ml, win.cb[MD_CB_SVP_DRAM] / frames);
        ml = app_str(mline, ml, " io=");
        ml += put_u32(mline + ml, win.cb[MD_CB_IO] / frames);
        mline[ml] = 0;
        vcore_log(mline);
    }
#endif
#ifdef SVP_PROFILE
    /* Task 75: where the SVP's time goes.  Times are microseconds per
     * emulated frame, from DWT cycles / UVM2_SYS_MHZ; `us` is the same
     * interval as measured by md.c's clock hook.  The category cycles add
     * up to `tot` because a switch charges the elapsed cycles to the
     * category being left.  sw is category switches per frame and swc is
     * the calibrated cycles per switch (the profile's own overhead is
     * sw * swc / UVM2_SYS_MHZ us/frame). */
    {
        svp_profile_t pf;
        uint32_t n = frames ? frames : 1u;
        uint32_t tot, us;
        uint32_t xb, it, pm, dram, disp;
        char sline[160];
        char nline[160];
        int sl = 0, nl = 0;

        svp_profile_get(&pf);
        tot = (uint32_t)((uint64_t)pf.tot_cyc / n / UVM2_SYS_MHZ);
        us = g_win_svp_us / n;
        xb = (uint32_t)((uint64_t)pf.cat_cyc[SVP_PROF_XB] / n /
                        UVM2_SYS_MHZ);
        it = (uint32_t)((uint64_t)pf.cat_cyc[SVP_PROF_INT] / n /
                        UVM2_SYS_MHZ);
        pm = (uint32_t)((uint64_t)pf.cat_cyc[SVP_PROF_PM] / n /
                        UVM2_SYS_MHZ);
        dram = (uint32_t)((uint64_t)pf.cat_cyc[SVP_PROF_DRAM] / n /
                          UVM2_SYS_MHZ);
        disp = (uint32_t)((uint64_t)pf.cat_cyc[SVP_PROF_DISP] / n /
                          UVM2_SYS_MHZ);
        sl = app_str(sline, sl, "VRCORE svp tot=");
        sl += put_u32(sline + sl, tot);
        sl = app_str(sline, sl, " us=");
        sl += put_u32(sline + sl, us);
        sl = app_str(sline, sl, " xb=");
        sl += put_u32(sline + sl, xb);
        sl = app_str(sline, sl, " int=");
        sl += put_u32(sline + sl, it);
        sl = app_str(sline, sl, " pm=");
        sl += put_u32(sline + sl, pm);
        sl = app_str(sline, sl, " dram=");
        sl += put_u32(sline + sl, dram);
        sl = app_str(sline, sl, " disp=");
        sl += put_u32(sline + sl, disp);
        sline[sl] = 0;
        vcore_log(sline);

        nl = app_str(nline, nl, "VRCORE svpn calls=");
        nl += put_u32(nline + nl, pf.calls / n);
        nl = app_str(nline, nl, " blk=");
        nl += put_u32(nline + nl, pf.blk / n);
        nl = app_str(nline, nl, " bref=");
        nl += put_u32(nline + nl, pf.bref / n);
        nl = app_str(nline, nl, " iops=");
        nl += put_u32(nline + nl, pf.iops / n);
        nl = app_str(nline, nl, " pmr=");
        nl += put_u32(nline + nl, pf.pmr / n);
        nl = app_str(nline, nl, " pmw=");
        nl += put_u32(nline + nl, pf.pmw / n);
        nl = app_str(nline, nl, " dr=");
        nl += put_u32(nline + nl, pf.dr / n);
        nl = app_str(nline, nl, " dw=");
        nl += put_u32(nline + nl, pf.dw / n);
        nl = app_str(nline, nl, " sw=");
        nl += put_u32(nline + nl, pf.sw / n);
        nl = app_str(nline, nl, " swc=");
        nl += put_u32(nline + nl, pf.switch_cost);
        nline[nl] = 0;
        vcore_log(nline);
    }
#endif
#if PSRAM_CODE_TEST
    {
        if (g_psram_line[0])
            psram_log(g_psram_line);
    }
#endif
#ifdef VEC_PROFILE
    stats_log_vec();
#endif
#if VR_DUAL && VR_PACE_LOG
    stats_log_pace();
#endif
}

static void account_frame(uint32_t m68k_before, uint32_t svp_before)
{
    uint32_t interpreted = md_ops_interpreted(&g_md);
    uint32_t skipped = md_ops_skipped(&g_md);

    g_win_m68k_us += g_md.m68k_us - m68k_before;
    g_win_svp_us += g_md.svp_us - svp_before;
    g_win_svp_interpreted += interpreted - g_seen_svp_interpreted;
    g_win_svp_skipped += skipped - g_seen_svp_skipped;
    g_seen_svp_interpreted = interpreted;
    g_seen_svp_skipped = skipped;
#ifdef M68K_PROFILE
    md_m68k_window_account(&g_md);
#endif
    g_win_frames++;
    g_total_frames++;
#ifdef XIP_PROFILE
    g_c_frames++;
#endif
}

/* ------------------------------------------------------------------ */
/* setup / loop                                                       */
/* ------------------------------------------------------------------ */

static void setup(void)
{
    uint32_t now = uvm2_now_us();

    g_rom_ok = 0;
    g_error = NULL;
    g_boot_frame = 0;
    g_race = 0;
    g_manual = phys_button(1) ? 1 : 0;
    g_demo = 0;
    g_course = 0;
    g_menu_prev = 0xFF;   /* a button still held from the launch is not a press */
    g_prev_btn = 0;
    g_stick_x = 0;
    g_stick_y = 0;
    g_cut = VR_CUT_START_INDEX;
    g_have_block = 0;
    g_block_len = 0;
    g_last_scene_done = 0;
    g_state_loaded = 0;
    g_need_save = 0;
    g_save_error_until = 0;
    g_race_frames = 0;
    g_over = 0;
    g_restart_failed = 0;
    g_restart_press = 0;
#ifdef VR_TIMEUP_TEST
    g_timeup_poked = 0;
#endif
    g_total_frames = 0;
    g_pass_end_us = 0;
#ifdef XIP_PROFILE
    g_pass_start_us = now;
    g_pass_valid = 0;
    g_c_race = 0;
#endif
#ifdef VEC_PROFILE
    vec_profile_set_clock(uvm2_now_us);
#endif
    stats_reset(now);

    if (uvm2_psram_ready != 1) {
        uvm2_qmi_bring_up();
        if (!uvm2_psram_init()) {
            g_error = "NO PSRAM";
#if PSRAM_CODE_TEST
            psram_code_test();
#endif
            return;
        }
    }
    /* After the SDK's PSRAM init, in both paths: the SDK may have brought the
     * PSRAM up before setup() (uvm2_psram_ready == 1) or just now. */
    qmi_retime();
#if PSRAM_CODE_TEST
    psram_code_test();
#endif
    /* The cold code must be in PSRAM before anything in it runs.  The SDK's
     * boot path has already called the wrappers, so this is normally a
     * cached answer; it is repeated here for the direct path. */
    /* A card read during start-up can come back corrupt (see
     * load_state_file); the code file and the ROM are hashed, so a failed
     * check is read again, up to VR_READ_TRIES times in all. */
    if (!ensure_code_retry()) {
        g_error = VR_CODE_MISSING;
        stats_log();
        stats_reset(uvm2_now_us());
        return;
    }
    {
        int t, r = load_rom();

        for (t = 1; r != 0 && t < VR_READ_TRIES; t++) {
            g_error = NULL;
            r = load_rom();
        }
        if (r != 0) {
            stats_log();
            stats_reset(uvm2_now_us());
            return;
        }
    }
#if VR_SOUND
    /* No jack on a debug cartridge: uvm2_jack_init() returns 0 and the sound
     * path runs zsnd but renders and writes nothing. */
#if VR_SND_C1
    g_snd_q->head = 0;
    g_snd_q->tail = 0;
#endif
    g_snd_jack = uvm2_jack_init();
#endif
    machine_init();
    map_reset();        /* PSRAM is up: load_rom() has used it */
    g_rom_ok = 1;
    scores_load();
    hud_load();
    if (!g_scores_have) {
        /* No table on the card yet: the records screen shows the game's
         * own, as the game would. */
        uint32_t k;

        for (k = 0; k < SCORES_BYTES; k++)
            g_scores[k] = ((const uint8_t *)(uintptr_t)(PSRAM_UNCACHED +
                           VR_ROM_OFF))[0x363F6u + k];
    }
#ifdef XIP_PROFILE
    xip_benchmark();
#endif

    /* The menu first (menu_frame): it loads the race-start file of the
     * course and gearbox chosen, or boots the game when the card has none.
     * Before it, once, our own title and credit pages. */
    g_over = SCR_TITLE;

#if VR_DUAL
    /* Task 77: core 1 gets the mailbox and one first list to replay.  From
     * here on core 0 only emulates: every later list is built and published
     * by vr_worker() while the beam draws the previous one. */
    {
        vr_view_t v;

        fill_view(&v);
        mail_fill_view();
        mail_publish();
        uvm2_frame_begin();
#if !VR_FIRST_BLANK
        draw_view(&v, g_block, g_block_len, g_have_block);
        vpy_flush();
#else
        (void)v;   /* test: an empty first list; core 1 draws the first text */
#endif
        uvm2_frame_end();
    }
    /* Only now: vr_worker() builds lists on core 1, and one started while
     * the list above was still being built would be mixed into it (seen as
     * a flash of bright jump lines when the menu first appeared). */
    uvm2_worker = vr_worker_probe;
#endif

    /* A first line at the start, then once a second: a run shorter than one
     * second still says what the image and the clock are. */
    stats_log();
    stats_reset(uvm2_now_us());
}

#if VR_C0PROF
/* Task 83: close the interval that started at the previous race frame's top.
 * A non-race pass since then drops it.  `rest` is the interval minus every
 * named part, so the line's parts always add up to `frame`. */
static void c0_close_interval(uint32_t now)
{
    if (!g_c0_open)
        return;
    if (!g_c0_nonrace) {
        uint32_t elapsed = now - g_c0_start_us;
        uint32_t parts = g_c0_wait_us + g_c0_m68k_us + g_c0_svp_us +
                         g_c0_mdrest_us + g_c0_acct_us + g_c0_scene_us +
                         g_c0_view_us + g_c0_chk_us;
        uint32_t rest = elapsed > parts ? elapsed - parts : 0u;

        g_c0_win_n++;
        g_c0_win_frame_us += elapsed;
        g_c0_win_wait_us += g_c0_wait_us;
        g_c0_win_m68k_us += g_c0_m68k_us;
        g_c0_win_svp_us += g_c0_svp_us;
        g_c0_win_mdrest_us += g_c0_mdrest_us;
        g_c0_win_acct_us += g_c0_acct_us;
        g_c0_win_scene_us += g_c0_scene_us;
        g_c0_win_view_us += g_c0_view_us;
        g_c0_win_chk_us += g_c0_chk_us;
        g_c0_win_rest_us += rest;
        if (g_c0_scene_max_us > g_c0_win_scmax_us)
            g_c0_win_scmax_us = g_c0_scene_max_us;
    }
    g_c0_open = 0;
    g_c0_nonrace = 0;
}

static void c0_open_interval(uint32_t now)
{
    g_c0_start_us = now;
    g_c0_open = 1;
    g_c0_nonrace = 0;
    g_c0_wait_us = 0;
    g_c0_m68k_us = 0;
    g_c0_svp_us = 0;
    g_c0_mdrest_us = 0;
    g_c0_acct_us = 0;
    g_c0_scene_us = 0;
    g_c0_view_us = 0;
    g_c0_chk_us = 0;
    g_c0_scene_max_us = 0;
}
#endif

static void loop(void)
{
    uint32_t now = uvm2_now_us();
#if !VR_DUAL
    uint32_t t_draw0, t_draw1;
    int race_pass = 0;
#endif
#ifdef XIP_PROFILE
    uint32_t t_chk0;
#endif

    /* Task 74: a pass publishes before it emulates, so this gap is only the
     * loop's own overhead.  The wait for core 1 now happens in the emulation
     * below (race passes) or just before the next begin (other passes). */
    if (g_pass_end_us != 0u)
        g_win_out_us += now - g_pass_end_us;
    g_win_passes++;

#ifdef XIP_PROFILE
    /* Task 73: commit the previous pass now that its duration and the gap
     * after it are both known.  A race pass is one that emulated race
     * frames; boot and TIME UP passes are not averaged. */
    if (g_pass_valid) {
        if (g_c_race) {
            uint32_t pass_us = now - g_pass_start_us;
            uint32_t out_us = now - g_pass_end_us;

            g_t_pass_us += pass_us;
            g_t_emu_us += g_c_emu_us;
            g_t_m68k_us += g_c_m68k_us;
            g_t_svp_us += g_c_svp_us;
            g_t_vec_us += g_c_vec_us;
            g_t_chk_us += g_c_chk_us;
            g_t_draw_us += g_c_draw_us;
            g_t_out_us += out_us;
            g_t_frames += g_c_frames;
            g_t_passes++;
        }
        g_c_emu_us = 0;
        g_c_m68k_us = 0;
        g_c_svp_us = 0;
        g_c_vec_us = 0;
        g_c_chk_us = 0;
        g_c_draw_us = 0;
        g_c_frames = 0;
        g_c_race = 0;
    }
    t_chk0 = uvm2_now_us();
#endif

    /* The input refresh vpy_frame_begin() did before vpy_run's loop. */
    vpy_update_buttons();

    /* The music/sfx updates vpy_run did at the top of each pass; the note
     * engine was only stepped once a note had been played, which vracer never
     * does. */
    vpy_music_update();
    vpy_sfx_update();

    /* The running check takes about 0.25 ms a step on the console (VRCORE c0
     * chk, 2026-12-04) and its 4 KB read goes through the XIP cache the
     * 68000 uses, so it runs on every VR_CHECK_EVERY-th pass: a whole sweep
     * of the ROM then takes about 36 s of race instead of 9. */
    if (g_rom_ok && ++s_chk_div >= VR_CHECK_EVERY) {
        s_chk_div = 0;
#if VR_ROMCHECK_FAULT == 2
        rom_check_fault();
#endif
#if VR_C0PROF
        {
            uint32_t t = uvm2_now_us();

            rom_check_step();
            if (g_code_ok)
                code_check_step();
            g_c0_chk_us += uvm2_now_us() - t;
        }
#else
        rom_check_step();
        if (g_code_ok)
            code_check_step();
#endif
    }
#ifdef XIP_PROFILE
    g_c_chk_us += uvm2_now_us() - t_chk0;
#endif

#if !VR_DUAL
    /* Task 74 single-core path: open the frame first, draw the newest scene
     * into it, publish, and only then emulate.  Core 1 starts redrawing as
     * soon as the list is published, so the emulation below runs while that
     * redraw is in flight and the next uvm2_frame_begin() does not spin. */
    uvm2_frame_begin();

    t_draw0 = uvm2_now_us();
    draw();
    vpy_flush();   /* the list build ends here; publish it below */
    t_draw1 = uvm2_now_us();
    g_win_draw_us += t_draw1 - t_draw0;
    g_win_build_us += t_draw1 - t_draw0;
#ifdef XIP_PROFILE
    g_c_draw_us += t_draw1 - t_draw0;
#endif
#if PSRAM_CODE_TEST
    {
        uint32_t pending = (uint32_t)vpy_pending_strokes();

        if (pending > g_win_strokes_peak)
            g_win_strokes_peak = pending;
    }
#endif

    /* Publish.  Core 1 owns the bus from here and redraws this list while the
     * game's next frames run on this core. */
    uvm2_frame_end();
#endif /* !VR_DUAL */

    if (g_rom_ok) {
        if (g_over) {
            /* The menu: no emulation. */
            menu_frame();
#if VR_C0PROF
            g_c0_nonrace = 1;
#endif
        } else if (g_demo >= DEMO_PLAY) {
            play_pass();
#if VR_C0PROF
            g_c0_nonrace = 1;
#endif
        } else if (!g_race) {
            uint32_t m0 = g_md.m68k_us, s0 = g_md.svp_us;
            autostart_frame();
            account_frame(m0, s0);
#if VR_C0PROF
            g_c0_nonrace = 1;
#endif
        } else if (g_need_save) {
            /* The previous refresh showed SAVING RACE START; write the file
             * before the first race frame.  A failure is visible for 2 s. */
            g_need_save = 0;
            if (save_state_file() != 0)
                g_save_error_until = now + 2000000u;
#if VR_C0PROF
            g_c0_nonrace = 1;
#endif
        } else {
            /* One pad read per pass; then race frames for at least
             * VR_EMU_BUDGET_US.  Single core also waits until the buffer the
             * next frame fills is free (uvm2_frame_can_begin); dual core
             * leaves the pacing to core 1's list replay. */
            uint32_t emu_start = uvm2_now_us();

#ifdef XIP_PROFILE
            g_c_race = 1;
#endif
#if !VR_DUAL
            race_pass = 1;
#endif
            if (g_demo) {
                int held = phys_button(1) || phys_button(2) ||
                           phys_button(3) || phys_button(4);

                md_set_pad(&g_md, 0);
                if (g_demo == 1u && !held)
                    g_demo = 2;
                else if (g_demo == 2u && held)
                    g_demo = 3;   /* leave after this pass */
            } else {
                md_set_pad(&g_md, race_pad());
            }
            do {
                uint32_t m0 = g_md.m68k_us, s0 = g_md.svp_us;
#if VR_C0PROF
                {
                    uint32_t t_top = uvm2_now_us();

                    c0_close_interval(t_top);
                    c0_open_interval(t_top);
                }
#endif
#ifdef XIP_PROFILE
                uint32_t e0 = uvm2_now_us();
#endif
#if VR_DUAL
                /* Task 81: do not complete a scene core 1 has no room for;
                 * this also makes the game's speed follow the beat. */
#if VR_C0PROF
                {
                    uint32_t tw = uvm2_now_us();
#if !VR_FREE
                    vr_wait_for_room();
#endif
                    g_c0_wait_us += uvm2_now_us() - tw;
                }
#else
#if !VR_FREE
                vr_wait_for_room();
#endif
#endif
#endif
#if VR_SOUND
                g_snd_mute = 0;
                sound_frame_begin();
#endif
#if VR_C0PROF
                {
                    uint32_t e0p = uvm2_now_us();
                    uint32_t e1p, dm, ds, named;

                    md_run_frame(&g_md);
                    e1p = uvm2_now_us();
                    dm = g_md.m68k_us - m0;
                    ds = g_md.svp_us - s0;
                    named = dm + ds;
                    g_c0_m68k_us += dm;
                    g_c0_svp_us += ds;
                    g_c0_mdrest_us +=
                        e1p - e0p > named ? e1p - e0p - named : 0u;
                }
#else
                md_run_frame(&g_md);
#endif
#ifdef XIP_PROFILE
                g_c_emu_us += uvm2_now_us() - e0;
                g_c_m68k_us += g_md.m68k_us - m0;
                g_c_svp_us += g_md.svp_us - s0;
#endif
#if VR_SOUND
                sound_frame_end();
#endif
#if VR_C0PROF
                {
                    uint32_t ta = uvm2_now_us();

                    account_frame(m0, s0);
                    g_c0_acct_us += uvm2_now_us() - ta;
                }
#else
                account_frame(m0, s0);
#endif
                g_race_frames++;
#if VR_DUAL
#if !VR_FREE && UVM2_HZ < 60
                {
                    uint32_t t = uvm2_now_us();

                    if (g_last_frame_us != 0u) {
                        /* A schedule, not a minimum gap: a frame that runs
                         * long (one in four carries the SVP's scene) is made
                         * up by the next ones, so the average is 60 frames/s
                         * while the work fits.  More than two frames behind,
                         * the schedule restarts from now. */
                        uint32_t due = g_last_frame_us + VR_FRAME_MIN_US;
#if VR_C0PROF
                        uint32_t tw = t;
#endif
                        while ((int32_t)(uvm2_now_us() - due) < 0) { }
                        t = uvm2_now_us();
#if VR_C0PROF
                        g_c0_wait_us += t - tw;
#endif
                        if (t - due <= 2u * VR_FRAME_MIN_US)
                            t = due;
                    }
                    g_last_frame_us = t;
                }
#endif
#endif
#ifdef VR_TIMEUP_TEST
                if (!g_timeup_poked && g_race_frames == 180u) {
                    g_md.ram[RAM_TIME] = 1u;
                    g_timeup_poked = 1;
                }
#endif
#if VR_DUAL
                /* Task 77: copy a finished scene into a free slot and hand
                 * core 1 the whole view it draws. */
#if VR_C0PROF
                {
                    uint32_t t = uvm2_now_us();
                    uint32_t d;

                    mail_publish_scene();
                    d = uvm2_now_us() - t;
                    g_c0_scene_us += d;
                    if (d > g_c0_scene_max_us)
                        g_c0_scene_max_us = d;
                }
                {
                    uint32_t t = uvm2_now_us();

                    mail_fill_view();
                    mail_publish();
                    g_c0_view_us += uvm2_now_us() - t;
                }
#else
                mail_publish_scene();
                mail_fill_view();
                mail_publish();
#endif
#else
                convert_new_scene();
#endif
                if (g_demo) {
                    if (g_demo == 3u) {
                        md_set_svp_autoskip(&g_md, 0);
                        g_demo = 0;
                        g_over = SCR_MODE;
                        g_menu_prev = 0xFF;
                        break;
                    }
                } else if (g_quit_hold != 0u &&
                           uvm2_now_us() - g_quit_hold >= 1000000u) {
                    /* Buttons 1 and 2 held for a second: leave the race
                     * (the game's own way, START then A+B+C, has no keys
                     * here).  Back to the race's choices. */
                    g_quit_hold = 0;
                    g_over = 2;
                    g_menu_prev = 0xFF;
                    break;
                } else if (!g_mode && g_race_frames > 60u &&
                           md_ram8(&g_md, RAM_TIME) == 0u &&
                           md_ram8(&g_md, RAM_PHASE) == PHASE_RACE &&
                           (md_ram8(&g_md, RAM_TOTAL_TIME) |
                            md_ram8(&g_md, RAM_TOTAL_TIME + 1u) |
                            md_ram8(&g_md, RAM_TOTAL_TIME + 2u) |
                            (++g_over_wait > 600u)) != 0u) {
                    /* The clock is at 0 and the game has brought up its
                     * game over (it writes the total time then), or ten
                     * seconds have gone by without it. */
                    unsigned i;

                    g_over_wait = 0;
                    g_result[0] = md_ram8(&g_md, RAM_POSITION);
                    for (i = 0; i < 3u; i++) {
                        g_result[1u + i] = md_ram8(&g_md, RAM_TOTAL_TIME + i);
                        g_result[4u + i] = md_ram8(&g_md, RAM_BEST_LAP + i);
                    }
                    g_over = 1;
                    g_over_tail = OVER_TAIL_FRAMES;
                    g_over_tail_us = 0;
                    g_menu_prev = 0xFF;
                    break;
                } else if (!g_mode && g_race_frames > 600u &&
                           md_ram8(&g_md, RAM_PHASE) == PHASE_OVER) {
                    /* The race was finished and the game's result (and name
                     * entry, if the time made the table) is over. */
                    scores_keep();
                    g_over = 3;
                    g_menu_prev = 0xFF;
                    break;
                } else if (g_mode && g_race_frames > 600u &&
                           md_ram8(&g_md, RAM_PHASE) != PHASE_FREE &&
                           (md_ram8(&g_md, RAM_TOTAL_TIME) |
                            md_ram8(&g_md, RAM_TOTAL_TIME + 1u) |
                            md_ram8(&g_md, RAM_TOTAL_TIME + 2u)) != 0u) {
                    /* Free Run's laps are done: the game has left its
                     * track phase and written the total. */
                    unsigned i, k;

                    g_res_n = (uint8_t)(5u * (g_laps + 1u));
                    g_res_course = g_course;
                    for (i = 0; i < 3u; i++)
                        g_result[1u + i] = md_ram8(&g_md, RAM_TOTAL_TIME + i);
                    for (k = 0; k < LAPS_MAX; k++)
                        for (i = 0; i < 3u; i++)
                            g_res_lap[k][i] = md_ram8(
                                &g_md, RAM_LAP_TIMES + 4u * k + 1u + i);
                    g_page = 0;
                    g_over = SCR_RESULT;
                    g_menu_prev = 0xFF;
                    break;
                }
                if (!g_demo)
                    lap_watch();
#if VR_FREEFIN_TEST
                /* Test build: the next crossing of the line is the last. */
                if (g_mode && g_race_frames == 120u) {
                    uint8_t v = (uint8_t)(5u * (g_laps + 1u) - 1u);

                    g_md.ram[0x902Bu] = v;
                    g_md.ram[0x902Du] = v;
                    g_md.ram[0xD307u] = v;
                }
#endif
                /* No time limit on the name entry: this is not an arcade.
                 * The game's 30 seconds are held while letters are being
                 * chosen (byte 0x2EA9 is 120 until END). */
                if (name_entry_active() &&
                    md_ram8(&g_md, RAM_NAME_HOLD) == 120u)
                    g_md.ram[RAM_NAME_SECS] = 0x30u;
#if VR_SCORE_TEST
                /* Test build: the timer never runs out. */
                if (!g_demo && md_ram8(&g_md, RAM_TIME) > 0u &&
                    md_ram8(&g_md, RAM_TIME) < 30u)
                    g_md.ram[RAM_TIME] = 0x60u;
#endif
                if (g_demo && g_race_frames == 600u)
                    scores_apply();   /* before the table first shows */
                if (g_demo)
                    g_page = (uint8_t)demo_sega(g_race_frames);
                if (g_demo && rec_frame()) {
                    /* Recorded to the end: play it from here on. */
                    md_set_svp_autoskip(&g_md, 0);
                    machine_init();
                    race_reset();
                    if (play_begin() == 0) {
                        g_demo = DEMO_PLAY;
                    } else {
                        g_demo = 0;
                        g_over = SCR_MODE;
                        g_menu_prev = 0xFF;
                    }
                    break;
                }
#if VR_DUAL
            } while ((uvm2_now_us() - emu_start) < VR_EMU_BUDGET_US);
#else
            } while ((uvm2_now_us() - emu_start) < VR_EMU_BUDGET_US ||
                     !uvm2_frame_can_begin());
#endif
        }
    }
#if VR_C0PROF
    else {
        g_c0_nonrace = 1;
    }
#endif

#if VR_DUAL
    /* Boot, save, TIME UP and restart passes have no race frame to publish
     * from; the view still goes out so core 1 shows the message. */
#if VR_C0PROF
    {
        uint32_t t = uvm2_now_us();

        mail_fill_view();
        mail_publish();
        g_c0_view_us += uvm2_now_us() - t;
    }
#else
    mail_fill_view();
    mail_publish();
#endif
#else
    if (!race_pass) {
        /* No race frame ran, so nothing above waited for core 1.  Do it here,
         * without emulating, so the next uvm2_frame_begin() returns at once. */
        while (!uvm2_frame_can_begin()) { }
    }
#endif

    if (now - g_win_start_us >= STAT_PERIOD_US) {
        /* The window ends here, at the end of this pass, and the next one
         * starts here.  Starting it at `now` (this pass's start) counted
         * this pass's time in both windows but its frames only in the first,
         * so every per-second figure read about one pass (5%) low. */
        stats_log();
        stats_reset(uvm2_now_us());
    }
    g_pass_end_us = uvm2_now_us();
#ifdef XIP_PROFILE
    g_pass_start_us = now;
    g_pass_valid = 1;
#endif
}

/* Task 89 measured thin strips (lane lines, tyre streaks) drawn as one centre
 * line: 2.5 px (10 quarter pixels) cuts about 7% of the turn's strokes. */
#ifndef VR_THIN_Q2
#define VR_THIN_Q2 10
#endif

/* Task 90: draw the lines where road meets ground at full brightness.  On by
 * default; VR_ROAD_BRIGHT=0 restores the single block intensity. */
#ifndef VR_ROAD_BRIGHT
#define VR_ROAD_BRIGHT 1
#endif

/* The converter's tidy rules (vec_set_tidy); 0, the default, is none. */
#ifndef VR_TIDY
#define VR_TIDY 0
#endif
/* The road's tyre marks left out (vec_set_no_marks); 0 draws them. */
#ifndef VR_NO_MARKS
#define VR_NO_MARKS 1
#endif

int main(void)
{
    vec_set_thin_px(VR_THIN_Q2);
    vec_set_road_bright(VR_ROAD_BRIGHT);
    vec_set_tidy(VR_TIDY);
    vec_set_no_marks(VR_NO_MARKS);
    vpy_init();
    setup();
    for (;;)
        loop();
    return 0;
}
