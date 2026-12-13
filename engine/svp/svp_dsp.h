/*
 * svp_dsp.h - our SSP1601 (SVP DSP) interpreter.
 *
 * Written from the public SVP documentation in local/svp/ref/svpdoc.txt
 * (notaz, 2008), which asks to credit notaz and Tasco Deluxe for their
 * pioneering SVP work.  The instruction set and memory map below follow that
 * document and the per-scene recordings; no non-commercial emulator source
 * was used.
 *
 * Plain C11: no allocation, no OS calls.  The DSP is a value type so it can
 * live in static storage on the RP2350.
 *
 * The cart ROM is host-order 16-bit words.  DRAM is 0x10000 host-order words
 * shared with the 68000 side.  Program memory is word addressed: words
 * 0x000-0x3ff are IRAM, words >= 0x400 are cart ROM words.
 */
#ifndef SVP_DSP_H
#define SVP_DSP_H

#include <stddef.h>
#include <stdint.h>

#include "svp_scene.h"

/* Program memory (IRAM) size in words. */
#define SVP_DSP_IRAM_WORDS 1024
#define SVP_DSP_RAM_WORDS 256
#define SVP_DSP_DRAM_WORDS 65536
#define SVP_DSP_DRAM_PAGE_WORDS 512
#define SVP_DSP_DRAM_PAGES (SVP_DSP_DRAM_WORDS / SVP_DSP_DRAM_PAGE_WORDS)

/* Overlays that can be skipped with svp_dsp_set_skip(). */
#define SVP_SKIP_RASTER 1u /* 2D span rasterizer, loader header 0x1eb7 */
#define SVP_SKIP_BLIT   2u /* ROM-to-DRAM tile blitter, loader header 0x229f */

typedef struct {
    const uint16_t *rom;      /* cartridge ROM as host-order words */
    uint32_t rom_words;       /* number of 16-bit words in rom */
    uint16_t *dram;           /* 0x10000 words, shared with the 68000 side */
    void (*on_dram_write)(void *ctx, uint32_t word_addr, uint16_t value);
    void *ctx;
#ifdef MD_PROFILE
    /* Host-only: called after every DRAM read with the reading instruction's
     * program word PC (task 42's dependency tracking). */
    void (*on_dram_read)(void *ctx, uint32_t word_addr, uint16_t pc);
#endif
} svp_bus_t;

#ifdef MD_PROFILE
/*
 * Task 48 host-only PC histogram.  One key per loaded overlay header for
 * IRAM code and one "rom" key for resident cart-ROM code; the histogram is
 * reset at race start and written by vr_host after the run.  The `seen`
 * bitmap records IRAM words that executed as code under the key's overlay,
 * so a later write to one is reported as a code write.
 */
#define SVP_PC_HIST_KEYS 16
#define SVP_PC_HIST_IRAM_WORDS 1024
#define SVP_PC_HIST_ROM_WORDS 65536
#define SVP_PC_HIST_CODE_WRITES 4096
#define SVP_PC_HIST_INDIRECT 8192

typedef struct {
    uint16_t header;
    uint32_t ops[SVP_PC_HIST_IRAM_WORDS];
    uint8_t seen[SVP_PC_HIST_IRAM_WORDS / 8];
} svp_pc_hist_key_t;

typedef struct {
    uint16_t header;
    uint16_t pc;
    uint16_t addr;
    uint32_t count;
} svp_code_write_t;

typedef struct {
    uint16_t header;
    uint16_t site;
    uint16_t target;
    uint32_t count;
} svp_indirect_t;

typedef struct {
    uint8_t enabled;
    uint32_t ops_total;
    uint32_t rom_ops[SVP_PC_HIST_ROM_WORDS];
    uint32_t nkeys;
    svp_pc_hist_key_t key[SVP_PC_HIST_KEYS];
    uint32_t ncode_writes;
    uint32_t code_writes_dropped;
    svp_code_write_t code_writes[SVP_PC_HIST_CODE_WRITES];
    uint32_t nindirect;
    uint32_t indirect_dropped;
    svp_indirect_t indirect[SVP_PC_HIST_INDIRECT];
} svp_pc_hist_t;
#endif

/*
 * Full DSP state.  The fields mirror svp_arch_t exactly (svp_dsp_set_state /
 * svp_dsp_get_state convert between the two), plus `op_count`, the number of
 * instructions executed since the last reset/state load.  During an
 * instruction op_count is that instruction's 1-based ordinal, which is the
 * op stamp used by the scene recordings.
 *
 * Overlay skipping is hooked at the resident overlay loader (ROM word PC
 * 0x0481).  The command-2 sequencer stores the overlay's two-word ROM header
 * address in internal RAM1 word 0x00 (the loader's `((r7|00))` operand); when
 * that header is a skipped overlay, the loader's `ret` is emulated instead of
 * copying the image into IRAM.  The sequencer then pushes the overlay's return
 * address (as usual at 0x08d5/0x094b) and branches to the entry.  A pending
 * skip makes the interpreter emulate the overlay's own tail (`ld PC,(r5)` at
 * IRAM word 0x039e) at that point: it loads the return address the sequencer
 * pushed and resumes there, so no overlay instruction executes and the
 * sequencer continues as if the overlay had run and returned.  The entry
 * addresses are 0x1ea7 (resident glue for 0x1eb7) and 0x0000 (0x229f).
 *
 * `loaded_overlay` records the header address of the most recently loaded
 * image and `last_pc` the program word PC of the instruction that made the
 * current DRAM write; the replay uses both to classify writes.
 *
 * Timing measurement.  svp_dsp_add_stall() queues ops that the next
 * svp_dsp_run() calls spend without executing; they are counted in op_count
 * and the PC does not move.  svp_dsp_set_skip_event() installs a callback
 * that, in a full run (skip mask 0), fires once per would-be skip with the
 * number of ops the skip actually drops: from the loader entry to the
 * overlay's return, minus the sequencer ops after the loader's return that a
 * skip run still executes.  (Those sequencer ops are left to happen, so the
 * charged run's op count matches the full one through each dropped segment.)  The callback is not
 * called before the race starts because the host installs it at the point
 * where it would enable the skip.  svp_dsp_set_skip_charge() installs the
 * opposite callback for the skip run: at each firing it returns the stall
 * count to add.  svp_dsp_skipped_ops() is the cumulative number of ops
 * executed so far with the opcode below IRAM word 0x400 while the loaded
 * image is one of the two skipped overlays (the task 29 kept-write test's
 * "inside"); it is meaningful in a full run and counts from the last reset.
 *
 * Fast-forward (md_set_fastforward, task 39).  svp_dsp_set_fastforward()
 * enables skipping whole iterations of the two side-effect-free wait loops
 * (dispatcher 0x0425-0x0437 polling DRAM word 0x7f04; resident sync
 * 0x2789-0x2793 polling 0x7f03), by PC range and polled word.  The loop's
 * iteration length is measured while it runs, not assumed.  One iteration
 * is executed normally before the rest of a slice's complete iterations are
 * dropped, which puts the loop's A/flags/PMAC/PMC state at the same fixed
 * point it reaches after any number of iterations; the slice remainder is
 * then executed normally.  ops_interpreted counts instructions passed to
 * execute(); ops_skipped counts the dropped loop instructions.
 */
typedef struct svp_dsp svp_dsp_t;

/*
 * Build-time translation tables written by tools/svp/svp2c.py.  The lookup
 * returns the block for (loaded overlay header, PC) for IRAM code and by PC
 * for cartridge-ROM code; NULL means the interpreter keeps that PC.
 */
typedef struct svp_xlat_block {
    uint16_t pc;
    uint16_t ops;
    /* Runs the block; returns which successor follows (0 or 1). */
    unsigned (*fn)(svp_dsp_t *d);
    /* The blocks this one hands over to without a lookup, or NULL: [0] the
     * PC after it, [1] the target of its closing jump or call. */
    const struct svp_xlat_block *succ[2];
} svp_xlat_block_t;

typedef struct svp_xlat svp_xlat_t;
struct svp_xlat {
    const svp_xlat_block_t *(*lookup)(const svp_xlat_t *x, uint16_t header,
                                      uint16_t pc);
};

struct svp_dsp {
    const svp_bus_t *bus;

    uint16_t x;
    uint16_t y;
    uint32_t a;
    uint16_t st;
    uint16_t stack_ptr;
    uint16_t stack[6];
    uint16_t pc;
    uint32_t p;

    uint8_t r[8];

    uint16_t ram0[SVP_DSP_RAM_WORDS];
    uint16_t ram1[SVP_DSP_RAM_WORDS];
    uint16_t iram[SVP_DSP_IRAM_WORDS];

    /* Decoded instruction kinds, one byte per IRAM word, so the hot loop does
     * not re-run the opcode decoder.  Refreshed when IRAM is written (the
     * overlay loader) or loaded by svp_dsp_set_state().  Resident ROM code is
     * decoded on the fly: it is only about 1% of a scene's fetches, so a ROM
     * cache would cost SRAM for no useful gain. */
    uint8_t iram_kind[SVP_DSP_IRAM_WORDS];
    uint8_t loaded_skippable;
    uint8_t decode_valid;   /* iram_kind matches iram */

    /* PMAC: low 16 bits address word, high 16 bits mode word. */
    uint32_t pmac_read[5];
    uint32_t pmac_write[5];

    uint16_t pm_raw[5];
    uint16_t gr13;

    uint32_t pmc;
    uint16_t pmc_phase;

    uint16_t xst;
    uint16_t al;

    uint16_t wait_state;
    uint8_t halted;

    uint32_t op_count;

    /* Overlay skipping and write classification (see comment above). */
    uint32_t skip_mask;      /* SVP_SKIP_* bits; 0 = exact behavior */
    uint16_t skip_pending;   /* skipped overlay header whose entry is pending */
    uint16_t loaded_overlay; /* header address of the last loaded image */
    uint16_t last_pc;        /* PC of the instruction making the current write */

    /* Timing measurement (see svp_dsp_add_stall / svp_dsp_skipped_ops). */
    uint32_t stall_ops;          /* ops still to spend without executing */
    uint32_t skipped_ops;        /* ops run inside a skipped overlay so far */
    uint32_t skip_measure_start; /* op_count when the hook would fire */
    uint32_t skip_measure_target;/* PC the dropped overlay returns to */
    uint32_t skip_measure_loader_end; /* op_count after the loader's ret */
    uint32_t skip_measure_seq_ops;    /* sequencer ops the skip still runs */
    uint16_t skip_measure_header;
    uint8_t skip_measure;        /* a would-be skip is being measured */
    uint8_t skip_measure_wait;   /* measurement waits for the overlay entry */
    uint8_t skip_measure_loader_done; /* the loader's ret has executed */
    void (*on_skip_event)(void *ctx, uint16_t header, uint32_t ops);
    void *skip_event_ctx;
    uint32_t (*on_skip_charge)(void *ctx, uint16_t header);
    void *skip_charge_ctx;

    /* Build-time translation; NULL = interpreter only. */
    const svp_xlat_t *xlat;

    /* Fast-forward of side-effect-free wait loops (md_set_fastforward). */
    uint8_t fastforward;      /* 1 = skip measured wait-loop iterations */
    uint32_t ops_interpreted; /* instructions actually execute()d */
    uint32_t ops_skipped;     /* wait-loop instructions skipped */
    uint8_t ff_measuring;     /* one iteration is being timed */
    uint8_t ff_meas_loop;     /* index of the loop being timed */
    uint16_t ff_meas_start;   /* PC an iteration must return to */
    uint32_t ff_meas_count;   /* instructions timed so far */
    uint16_t ff_iter_len[2];  /* measured iteration length by loop index */

#ifdef MD_PROFILE
    /* Host-only op accounting (task 38): executed instructions, split by the
     * SVP code that ran.  Compiled in for vr_host only. */
    uint32_t prof_ops;
    uint32_t prof_by[5]; /* idle, geometry, raster, blit, other */

    /* Task 41 host accounting: cumulative over the race, not cleared by
     * svp_dsp_profile_reset() (that one snapshots per frame). */
    uint32_t prof_dram_r[SVP_DSP_DRAM_PAGES];
    uint32_t prof_dram_w[SVP_DSP_DRAM_PAGES];
    uint32_t prof_rom_fetch;
    uint32_t prof_rom_data;
    uint32_t prof_iram_fetch;
    uint32_t prof_iram_data;

    /* Task 48 PC histogram; NULL unless vr_host --pc-hist started it. */
    svp_pc_hist_t *hist;
#endif
};

#ifdef MD_PROFILE
void     svp_dsp_profile_reset(svp_dsp_t *d);
void     svp_dsp_profile_get(const svp_dsp_t *d, uint32_t *ops,
                             uint32_t by[5]);
void     svp_dsp_dram_profile_reset(svp_dsp_t *d);
void     svp_dsp_dram_profile_get(const svp_dsp_t *d,
                                  uint32_t svp_r[SVP_DSP_DRAM_PAGES],
                                  uint32_t svp_w[SVP_DSP_DRAM_PAGES]);
void     svp_dsp_prog_profile_get(const svp_dsp_t *d, uint32_t *rom_fetch,
                                  uint32_t *rom_data, uint32_t *iram_fetch,
                                  uint32_t *iram_data);

/* Task 48: reset the histogram and start counting interpreted ops. */
void     svp_dsp_pc_hist_start(svp_dsp_t *d, svp_pc_hist_t *hist);
#endif

#ifdef SVP_PROFILE
/* Task 75: exclusive time categories inside svp_dsp_run, in DWT cycles.
 * `sw` and `switch_cost` are diagnostics for the profile's own overhead. */
enum {
    SVP_PROF_DISP = 0, /* entry/exit, lookup, budget test */
    SVP_PROF_XB,       /* translated block bodies */
    SVP_PROF_INT,      /* interpreted decode and execute, wait/skip handling */
    SVP_PROF_PM,       /* PM/PMC/prog helper bodies, except DRAM words */
    SVP_PROF_DRAM,     /* DRAM word reads and writes */
    SVP_PROF_N
};

typedef struct {
    uint32_t tot_cyc;          /* CYCCNT around svp_dsp_run calls */
    uint32_t cat_cyc[SVP_PROF_N];
    uint32_t calls;            /* svp_dsp_run calls */
    uint32_t blk;              /* translated block entries */
    uint32_t bref;             /* blocks refused for the budget */
    uint32_t iops;             /* interpreted ops */
    uint32_t pmr;              /* PM/PMC reads */
    uint32_t pmw;              /* PM/PMC writes */
    uint32_t dr;               /* DRAM word reads */
    uint32_t dw;               /* DRAM word writes */
    uint32_t sw;               /* category switches */
    uint32_t switch_cost;      /* cycles per category switch, calibrated */
} svp_profile_t;

void svp_profile_reset(void);
void svp_profile_get(svp_profile_t *out);
#endif

void     svp_dsp_reset(svp_dsp_t *d, const svp_bus_t *bus);
void     svp_dsp_set_state(svp_dsp_t *d, const svp_arch_t *s);
void     svp_dsp_get_state(const svp_dsp_t *d, svp_arch_t *s);
void     svp_dsp_set_xlat(svp_dsp_t *d, const svp_xlat_t *x);
void     svp_dsp_set_skip(svp_dsp_t *d, uint32_t mask);
void     svp_dsp_set_fastforward(svp_dsp_t *d, int on);
uint32_t svp_dsp_ops_interpreted(const svp_dsp_t *d);
uint32_t svp_dsp_ops_skipped(const svp_dsp_t *d);
void     svp_dsp_set_skip_event(svp_dsp_t *d,
                                void (*fn)(void *ctx, uint16_t header,
                                           uint32_t ops),
                                void *ctx);
void     svp_dsp_set_skip_charge(svp_dsp_t *d,
                                 uint32_t (*fn)(void *ctx, uint16_t header),
                                 void *ctx);
void     svp_dsp_add_stall(svp_dsp_t *d, uint32_t ops);
uint32_t svp_dsp_skipped_ops(const svp_dsp_t *d);
uint32_t svp_dsp_run(svp_dsp_t *d, uint32_t max_ops);
uint16_t svp_dsp_m68k_read(svp_dsp_t *d, uint32_t addr);
void     svp_dsp_m68k_write(svp_dsp_t *d, uint32_t addr, uint16_t value);

/* Helpers the generated translation calls; same effects as the interpreter. */
uint16_t svp_xlat_prog_read(svp_dsp_t *d, uint16_t addr, int fetch);
uint16_t svp_xlat_pm_read(svp_dsp_t *d, unsigned i);
void     svp_xlat_pm_write(svp_dsp_t *d, unsigned i, uint16_t value);
void     svp_xlat_pm_blind(svp_dsp_t *d, unsigned i, int write_access);
uint16_t svp_xlat_pmc_read(svp_dsp_t *d);
void     svp_xlat_pmc_write(svp_dsp_t *d, uint16_t value);

#endif
