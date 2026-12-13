/*
 * md.h - a small Sega Genesis / Mega Drive with the SVP, for the PC host.
 *
 * This is our own model of the parts of the machine Virtua Racing uses: the
 * 68000 (Musashi), cartridge ROM, 64 KB work RAM, the SVP's DRAM window and
 * ports, and plain stubs for VDP, Z80 and controller I/O.  It is not a
 * general Genesis emulator and does not draw anything.
 *
 * Everything here is a value type with static storage in mind: no OS calls
 * and no allocation in the core.  The ROM is copied once into host-order
 * words for the SVP; the original big-endian bytes stay the 68000's view.
 */
#ifndef MD_H
#define MD_H

#include <stdint.h>

#include "svp_dsp.h"
#include "svp_packets.h"

#ifdef MD_Z80
#include <stdio.h>
#include "z80/z80.h"
#endif

#define MD_ROM_MAX_BYTES (2u * 1024u * 1024u)
#define MD_ROM_MAX_WORDS (MD_ROM_MAX_BYTES / 2u)
#define MD_RAM_BYTES     0x10000u
#define MD_ZRAM_BYTES    0x2000u
#define MD_DRAM_WORDS    SVP_DSP_DRAM_WORDS
#define MD_DRAM_PAGE_WORDS SVP_DSP_DRAM_PAGE_WORDS
#define MD_DRAM_PAGES    SVP_DSP_DRAM_PAGES

/* Controller bits, as supplied to md_set_pad(). */
enum {
    MD_UP = 1,
    MD_DOWN = 2,
    MD_LEFT = 4,
    MD_RIGHT = 8,
    MD_B = 16,
    MD_C = 32,
    MD_A = 64,
    MD_START = 128
};

#ifdef MD_PROFILE
typedef void (*md_instr_cb_t)(void *ctx, uint32_t pc);
/* Task 72: host-only SVP DRAM write log (vr_host --svp-writes). */
typedef void (*md_svp_write_cb_t)(void *ctx, uint16_t overlay, uint16_t pc,
                                  uint32_t word_addr, uint16_t value);
#endif

/* Task 62: the 68000 memory callback kinds.  The host histogram and the
 * console profile count the same four. */
#if defined(MD_PROFILE) || defined(M68K_PROFILE)
enum {
    MD_CB_ROM = 0,
    MD_CB_WORK_RAM,
    MD_CB_SVP_DRAM,
    MD_CB_IO,
    MD_CB_KINDS
};
#endif

typedef struct md {
    const uint8_t *rom;        /* big-endian bytes, as in the file */
    uint32_t rom_bytes;
    const uint16_t *rom_words; /* host-order words, filled by md_init */

    uint8_t ram[MD_RAM_BYTES];      /* 0xFF0000-0xFFFFFF, also 0xE00000 mirror */
    uint16_t *dram;                 /* 0x300000-0x31FFFF, shared with the SVP */
    uint8_t zram[MD_ZRAM_BYTES];    /* 0xA00000-0xA0FFFF */

    svp_bus_t svp_bus;
    svp_dsp_t svp;
    svp_packets_t packets; /* geometry packets of the active/last scene */

    uint32_t svp_skip;   /* svp_dsp_set_skip mask */
    uint8_t fastforward; /* md_set_fastforward: skip side-effect-free waits */
#ifdef MD_FBCHECK
    uint32_t fbcheck_mismatches; /* virtual vs real 68000 reads */
    uint32_t fbcheck_svp_access; /* SVP accesses to virtually-zero words */
#endif
    uint32_t scenes;     /* command-2 starts since md_init */
    uint32_t scenes_done;/* scenes completed (the SVP's done flag) */
    uint32_t frames;     /* md_run_frame calls */
    uint32_t line;       /* current scanline, 0..261 */

    uint8_t pad;          /* MD_* bits, 1 = pressed */
    uint8_t port1_ctrl;   /* data latch (TH) for controller ports 1-3 */
    uint8_t port2_ctrl;
    uint8_t port3_ctrl;
    uint8_t port1_dir;    /* direction registers 0xA10009/0B/0D */
    uint8_t port2_dir;
    uint8_t port3_dir;
    uint8_t pad_pulse[2]; /* TH 1->0 pulses since the last ID sequence */
    uint32_t pad_last_fall[2]; /* CPU cycle of the last TH 1->0 edge */
    uint32_t cpu_cycles;       /* accumulated 68000 cycles */

    /* VDP: only the registers needed for interrupt enables and a status word. */
    uint8_t vdp_regs[0x20];
    uint8_t vdp_latch;    /* first control word waiting for its pair */
    uint8_t vdp_latch_hi;
    uint8_t hint_enabled; /* VDP register 0 bit 4 */
    uint8_t vblank;       /* inside the vertical blank, lines 224..261 */
    uint8_t vint_pending; /* level 6 requested, not acknowledged yet */
    uint8_t hint_pending; /* level 4 requested, not acknowledged yet */

    /* SVP side of port 0xA15006: 10 pauses the DSP while the 68000 uses DRAM. */
    uint8_t svp_paused;

    /* Task 76: run the SVP every svp_batch scanlines instead of every line
     * (1 = the exact per-line behaviour).  svp_pending is the op budget
     * accumulated since the last run; it never crosses a frame. */
    uint32_t svp_batch;       /* scanlines per SVP run, >= 1 */
    uint32_t svp_pending;     /* SVP ops owed to the next run */
    uint32_t svp_batch_lines; /* scanlines accumulated since the last run */

    /* Unknown 24-bit addresses seen, logged once each by the host.  The state
     * stream keeps 32 slots for this log; the live array keeps 28, which
     * frees the SRAM task 108's fast path needs on the console. */
    uint32_t unknown[28];
    uint32_t unknown_count;

    /* Optional wall-clock hook for the console build's per-frame timing split.
     * NULL on the PC (md_init), where the host times whole frames itself. */
    uint32_t (*clock_us)(void *ctx);
    void *clock_ctx;
    uint32_t m68k_us;    /* time in m68k_execute, accumulated by run_line */
    uint32_t svp_us;     /* time in svp_dsp_run, accumulated by run_line */

#ifdef MD_Z80
    /* Genesis sound: the Z80 sound CPU and the YM2612 register interface.
     * Host builds only (vr_host -DMD_Z80); the console keeps its stub. */
    z80 z80;
    uint8_t z80_reset;        /* 1 = Z80 held in reset */
    uint8_t z80_busreq;       /* 1 = 68000 owns the Z80 bus */
    uint16_t z80_bank;        /* 9-bit 0x6000 ROM bank register */
    uint64_t z80_ts;          /* T-states the Z80 may have run so far */
    uint8_t ym_addr[2];       /* latched register, part I / part II */
    uint8_t ym_status;        /* timer overflow flags (busy is always 0) */
    uint16_t ym_na;           /* timer A period register (10 bits) */
    uint8_t ym_nb;            /* timer B period register (8 bits) */
    uint32_t ym_a_rem;        /* timer A countdown, 1/15 YM tick units */
    uint32_t ym_b_rem;
    uint32_t ym_a_period;
    uint32_t ym_b_period;
    uint8_t ym_a_en;
    uint8_t ym_b_en;
    uint64_t ym_writes;       /* every YM port write, address or data */
    uint64_t ym_dac_writes;   /* part I data writes to register 0x2A */
    uint64_t ym_psg_writes;   /* PSG writes from either CPU */
    uint64_t ym_keyon[6];     /* 0x28 data writes with a nonzero mask */
    void (*ym_write_cb)(void *ctx, uint16_t frame, uint8_t part,
                        uint8_t reg, uint8_t data);
    void *ym_write_ctx;
#endif
#if defined(MD_Z80) || defined(MD_SND_HOOK)
    /* Task 98: every 68000 byte write to the sound side, for replay. */
    void (*sound_write_cb)(void *ctx, uint16_t frame, uint16_t line,
                           uint32_t addr, uint8_t data);
    void *sound_write_ctx;
#endif
#ifdef MD_SND_HOOK
    /* Task 100: one call per scanline, where MD_Z80 would run the Z80. */
    void (*sound_line_cb)(void *ctx, uint16_t line);
    void *sound_line_ctx;
    /* The 68000's YM status reads go to the sound module that owns the YM. */
    uint8_t (*sound_read_cb)(void *ctx, uint32_t addr);
    void *sound_read_ctx;
#endif

#ifdef MD_PROFILE
    /* Task 62: memory callbacks by kind, cumulative (host histogram only;
     * the console profile keeps its counters in m68k_profile.c so md_t keeps
     * its size). */
    uint32_t cb_count[MD_CB_KINDS];
#endif

#ifdef MD_PROFILE
    /* Task 41 68000 DRAM page counters, cumulative over the race. */
    uint32_t prof_m68k_r[MD_DRAM_PAGES];
    uint32_t prof_m68k_w[MD_DRAM_PAGES];

    /* Task 51: 68000 work-RAM pages (1 KB each) and Z80 RAM traffic. */
#define MD_RAM_PAGES (MD_RAM_BYTES / 1024u)
    uint32_t prof_ram_r[MD_RAM_PAGES];
    uint32_t prof_ram_w[MD_RAM_PAGES];
    uint32_t prof_zram_r;
    uint32_t prof_zram_w;

    /* Task 51: called before each 68000 instruction when non-NULL. */
    md_instr_cb_t instr_cb;
    void *instr_ctx;

    /* Task 72: called for every SVP DRAM write during the race. */
    md_svp_write_cb_t svp_write_cb;
    void *svp_write_ctx;

    /* Task 42 dependency tracking: last writer class per DRAM word, and the
     * first qualifying read by a non-raster/blit reader.  Host-only. */
    uint8_t deps_writer[MD_DRAM_WORDS]; /* 0 none, 1 raster, 2 blit, 3 other */
    uint8_t deps_seen[MD_DRAM_WORDS];
    uint16_t deps_reader[MD_DRAM_WORDS];    /* overlay header, 0xFFFF = 68000 */
    uint16_t deps_reader_pc[MD_DRAM_WORDS];
    uint32_t deps_reads[MD_DRAM_WORDS];
    uint32_t deps_first[MD_DRAM_WORDS];     /* absolute frame number */
    uint32_t deps_base;                     /* frame number at race start */

    /* Task 67: first race frame, for the colour measurement's train/test
     * split.  The per-record arrays live in md.c (host-only). */
    uint32_t colour_base;
#endif
} md_t;

#ifdef M68K_PROFILE
/* Task 62 console profile: the counters live in md.c, not in md_t, so that
 * enabling the profile does not change md_t's size or the cold-code file. */
typedef struct {
    uint64_t instr;    /* instructions executed since reset */
    uint32_t cb_us;    /* microseconds inside the memory callbacks */
    uint32_t cb[MD_CB_KINDS];
} md_m68k_profile_t;

/* The one-second window's copy of the same counters. */
typedef struct {
    uint64_t instr;
    uint32_t cb_us;
    uint32_t cb[MD_CB_KINDS];
} md_m68k_window_t;

void md_m68k_profile_get(const md_t *m, md_m68k_profile_t *out);
void md_m68k_profile_init(void);
void md_m68k_window_reset(const md_t *m);
void md_m68k_window_account(const md_t *m);
void md_m68k_window_get(md_m68k_window_t *out);
#endif

#ifdef MD_PROFILE
/* Task 38 host profiling (vr_host only; not in libvrengine.so or the .um2). */
#define MD_PROFILE_TOP 8
#define MD_PROFILE_WAIT_LOOPS 4
typedef struct {
    uint32_t svp_ops;
    uint32_t svp_by[5]; /* idle, geometry, raster, blit, other */
    uint32_t svp_paused_lines;
    uint64_t m68k_cycles;
    uint32_t m68k_top_n;
    uint32_t m68k_top_pc[MD_PROFILE_TOP];
    uint64_t m68k_top_cycles[MD_PROFILE_TOP];
    uint64_t m68k_wait[MD_PROFILE_WAIT_LOOPS];
} md_frame_profile_t;

/* Start a profile run, and snapshot+clear the counters of one frame. */
void md_profile_reset(md_t *m);
void md_profile_frame(md_t *m, md_frame_profile_t *out);

/* Task 41 DRAM profile: page counters and program-memory access counts. */
typedef struct {
    uint32_t svp_r[MD_DRAM_PAGES];
    uint32_t svp_w[MD_DRAM_PAGES];
    uint32_t m68k_r[MD_DRAM_PAGES];
    uint32_t m68k_w[MD_DRAM_PAGES];
    uint32_t rom_fetch;
    uint32_t rom_data;
    uint32_t iram_fetch;
    uint32_t iram_data;
} md_dram_profile_t;

void md_dram_profile_reset(md_t *m);
void md_dram_profile_get(const md_t *m, md_dram_profile_t *out);

/* Task 42: start dependency tracking at the current frame and return the
 * qualifying words in ascending address order.  reader 0 means resident ROM
 * code, 0xFFFF the 68000; first_frame is relative to md_deps_start(). */
#define MD_DEPS_RASTER 1u
#define MD_DEPS_BLIT   2u
#define MD_DEPS_OTHER  3u
#define MD_DEPS_M68K   0xFFFFu
typedef struct {
    uint32_t addr;
    uint8_t writer;    /* MD_DEPS_RASTER or MD_DEPS_BLIT */
    uint16_t reader;   /* overlay header or MD_DEPS_M68K */
    uint16_t reader_pc;
    uint32_t reads;
    uint32_t first_frame;
} md_deps_word_t;

void md_deps_start(md_t *m);
uint32_t md_deps_get(const md_t *m, md_deps_word_t *out, uint32_t max);

/* Task 51: per-instruction callback (host histogram). */
void md_set_instr_callback(md_t *m, md_instr_cb_t cb, void *ctx);

/* Task 72: every SVP DRAM write during the race, with the writing PC and the
 * loaded overlay header (host measurement only). */
void md_set_svp_write_callback(md_t *m, md_svp_write_cb_t cb, void *ctx);

/* Task 67: which SVP word is each polygon's colour (host measurement only).
 * md_colour_reset() starts a run at the current frame; md_colour_get()
 * computes the H -> fill-word map from the first 300 frames and the match on
 * the last 300.  The map holds at most MD_COLOUR_MAX_MAP entries, sorted by
 * header. */
#define MD_COLOUR_MAX_MAP 256
typedef struct {
    uint32_t records;          /* header stores (quads + triangles) */
    uint32_t records_filled;   /* records the rasterizer filled */
    uint32_t distinct_headers;
    uint32_t distinct_fill_words;
    double header_fill_match_train;
    double header_fill_match_test;
    double header_present;     /* packets with a header store / packets */
    uint32_t map_n;
    uint16_t map_h[MD_COLOUR_MAX_MAP];
    uint16_t map_fill[MD_COLOUR_MAX_MAP];
} md_colour_result_t;

void md_colour_reset(md_t *m);
void md_colour_get(const md_t *m, md_colour_result_t *out);
#endif

#ifdef MD_Z80
/* Genesis sound counters and the resolved-register log callback.  The JSON
 * window counters are cumulative; the host snapshots and resets them at the
 * menu/race boundary.  The callback sees data-port writes only, with the
 * absolute frame number (the race starts at frame 1820). */
typedef struct {
    uint64_t ym_writes;
    uint64_t dac_writes;
    uint64_t psg_writes;
    uint64_t keyon[6];
} md_ym_stats_t;

void     md_ym_stats_get(const md_t *m, md_ym_stats_t *out);
void     md_ym_stats_reset(md_t *m);
void     md_set_ym_write_callback(md_t *m,
                                  void (*cb)(void *ctx, uint16_t frame,
                                             uint8_t part, uint8_t reg,
                                             uint8_t data),
                                  void *ctx);
#endif
#if defined(MD_Z80) || defined(MD_SND_HOOK)
/* Task 98: every 68000 byte write to 0xA00000-0xA0FFFF, 0xA04000-0xA04003,
 * 0xA11100/1 or 0xA11200/1, with the absolute frame and scanline.  A 16-bit
 * write arrives as two calls, high byte first. */
void     md_set_sound_write_callback(md_t *m,
                                     void (*cb)(void *ctx, uint16_t frame,
                                                uint16_t line, uint32_t addr,
                                                uint8_t data),
                                     void *ctx);
#endif
#ifdef MD_SND_HOOK
/* Task 100: one call per scanline, at the point where MD_Z80 runs the Z80. */
void     md_set_sound_line_callback(md_t *m,
                                    void (*cb)(void *ctx, uint16_t line),
                                    void *ctx);
/* Task 100: the 68000's reads of the YM status ports 0xA04000-0xA04003. */
void     md_set_sound_read_callback(md_t *m,
                                    uint8_t (*cb)(void *ctx, uint32_t addr),
                                    void *ctx);
#endif

void     md_init(md_t *m, const uint8_t *rom, uint32_t rom_bytes);
/* Same, but the caller owns the ROM's host-order word image and the 64K-word
 * DRAM (the console keeps both in PSRAM).  Does not copy or allocate. */
void     md_init_mem(md_t *m, const uint8_t *rom, uint32_t rom_bytes,
                     const uint16_t *rom_words, uint16_t *dram);
void     md_set_clock(md_t *m, uint32_t (*clock_us)(void *ctx), void *ctx);
void     md_set_pad(md_t *m, uint8_t buttons);
void     md_set_svp_skip(md_t *m, uint32_t mask);
/* On: every picture command sets the skip mask itself (race: rasterizer and
 * blitter; attract flyover and replay: rasterizer; anything else: none), for
 * running the game's attract mode.  Off (the default) leaves the mask to
 * md_set_svp_skip().  Process-wide, like md_set_fbskip(). */
void     md_set_svp_autoskip(md_t *m, int on);
/* The last picture command the game gave the SVP: 2 the race, 3 the goal
 * sequence, 5/6/8 the title, flyover and replay, 1/7/9 pictures without
 * polygons. */
uint32_t md_picture_command(const md_t *m);
/* Task 108: virtualize the ROM's framebuffer clear (on by default).  The
 * fast path runs only with both the rasterizer and blitter skipped and a ROM
 * that has the 438 identical movem instructions at 0x21908..0x21FDF. */
void     md_set_fbskip(md_t *m, int on);
uint32_t md_fbskip_words(const md_t *m);
/* Write the virtual zeros into DRAM and empty both ranges.  md_save_state()
 * calls this so a state file is byte-identical with or without the fast
 * path. */
void     md_fbskip_flush(const md_t *m);
/* Task 76: run the SVP once every `lines` scanlines (0 and 1 both mean every
 * line, the exact behaviour).  The op budget accumulates and is always spent
 * on the frame's last line, so no budget crosses a frame. */
void     md_set_svp_batch(md_t *m, uint32_t lines);
/* Skip side-effect-free SVP and 68000 wait-loop iterations.  On by default
 * after md_init(); pass 0 for a bit-exact uncut run. */
void     md_set_fastforward(md_t *m, int on);
uint32_t md_ops_interpreted(const md_t *m); /* SVP instructions interpreted */
uint32_t md_ops_skipped(const md_t *m);     /* SVP wait-loop instructions skipped */
void     md_run_frame(md_t *m);
uint8_t  md_ram8(const md_t *m, uint32_t addr);
uint32_t md_scenes(const md_t *m);

/* Race-start state file.  md_state_size() is the exact byte count of the
 * little-endian layout in md_state.c (221,418 bytes).  md_save_state() writes
 * that many bytes to out; md_load_state() restores a machine that was
 * md_init()ed with the same ROM.  Version 2 adds a layout word after the ROM
 * hash; it returns 0 on success, -1 for a bad magic/version/size or a layout
 * word this build does not understand (a v1 file included), and -2 when the
 * file was made from another ROM (its FNV-1a-32 and ROM length differ).
 * Pointer fields are left as md_init set them; the caller calls
 * md_set_svp_skip() after a load. */
uint32_t md_state_size(void);
void     md_save_state(const md_t *m, uint8_t *out);
int      md_load_state(md_t *m, const uint8_t *in, uint32_t n);

/* Polygon packets of the geometry overlays.  md_scene_count() is the number
 * of scenes completed so far (the SVP's done-flag write, DRAM word 0x7f01 =
 * 1); md_last_scene() copies that scene's polygons into out (at most max) and
 * returns its polygon count.  md_end_scene() completes a still-active scene,
 * for the host to flush the last scene after the race. */
uint32_t md_scene_count(const md_t *m);
uint32_t md_last_scene(const md_t *m, md_poly_t *out, uint32_t max);
void     md_end_scene(md_t *m);
void     md_discard_scene(md_t *m);

#endif
