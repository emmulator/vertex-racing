/*
 * md.c - the Genesis/SVP machine model for the PC host.
 *
 * The 68000 is Musashi (MIT, third_party/musashi).  Everything else is a
 * stub: only the parts Virtua Racing needs to reach a race are modelled.
 * The SVP is our own interpreter (engine/svp) running in lock-step with the
 * 68000 by scanline; the DRAM array is shared by both sides.
 *
 * Addresses are the 68000's 24-bit bus addresses.  Work RAM is mirrored at
 * 0xE00000 and 0xFF0000; the SVP DRAM window is 0x300000-0x31FFFF.
 */
#include "md.h"

#include <string.h>
#include "m68k.h"
#ifdef XIP_PROFILE
#include "xip_profile.h"
#endif

#define CYCLES_PER_LINE 3420 /* NTSC master clocks per scanline */
#define MASTER_PER_CPU  7    /* 68000 clock = master / 7 */

/* 744 = ceil(194,814 / 262): the largest SVP op count in any recorded race
 * frame (local/svp/pm_ops.json), spread evenly over the 262 scanlines.  A
 * scene that needs less waits; one that needs more still fits its frame. */
#ifndef SVP_OPS_PER_LINE
#define SVP_OPS_PER_LINE 744u
#endif

/* HInt cadence and frame boundary were calibrated against GPGX's boot RAM
 * (local/engine/boot_ram.bin) and its 150-scene race.  The 68000's frame runs
 * from line 225 to line 224, so the vertical-blank handler resets $d864 just
 * before each captured frame. */
#ifndef HINT_PERIOD
#define HINT_PERIOD 5u
#endif

#ifndef FRAME_START
#define FRAME_START 225u
#endif

/* GPGX's first work-RAM writes appear two frames after reset; holding the
 * 68000 for the first emulated frame reproduces that start. */
#ifndef CPU_DELAY
#define CPU_DELAY 1u
#endif

#ifndef MD_NO_STATIC_MEMORY
static uint16_t g_rom_words[MD_ROM_MAX_WORDS];
static uint16_t g_dram[MD_DRAM_WORDS];
#endif
static md_t *g_md;

/* Task 108: the vector build never uses the framebuffer that the SVP
 * rasterizer and blitter would fill.  The 68000 still runs the ROM's clear at
 * 0x21908..0x21FDF: 438 copies of `movem.l D0-D7/A1-A6,-(A0)`, 120 cycles and
 * 28 words each, entered with the 14 registers zero and A0 at DRAM word
 * 0x3000 or 0x6000.  The fast path advances A0 and PC, charges the cycles and
 * records the words it did not write as one virtual-zero range per
 * framebuffer half.  A 68000 read there returns 0; a real write, a skip or
 * fbskip change, or a state save/load materializes the range first.
 *
 * This is file-static, like the 68000 wait-loop state above, so md_t keeps its
 * size and the console build stays inside its SRAM budget.  The machine is a
 * singleton (g_md). */
#define FB_WORDS_PER_MOVEM 28u
#define FB_CYCLES_PER_MOVEM 120u
#define FB_HALF_WORDS 0x3000u
#define FB_CLEAR_LO 0x21908u
#define FB_CLEAR_HI 0x21FE0u

static uint8_t g_autoskip; /* md_set_svp_autoskip */
static uint8_t g_picture_cmd; /* the last picture command (md_picture_command) */
static uint8_t g_fbskip = 1u;    /* md_set_fbskip: on by default */
static uint8_t g_fbskip_rom;     /* the ROM has the 438-movem clear run */
static uint16_t g_fb_lo[2];      /* virtual-zero range per half, DRAM words */
static uint16_t g_fb_hi[2];
static uint32_t g_fbskip_words;  /* words the fast path did not write */

static int fb_in_virtual(const md_t *m, uint32_t word)
{
    unsigned half;

    (void)m;
    for (half = 0; half < 2u; half++)
        if (g_fb_lo[half] < g_fb_hi[half] &&
            word >= g_fb_lo[half] && word < g_fb_hi[half])
            return 1;
    return 0;
}

static void fb_materialize(md_t *m)
{
    unsigned half;

    for (half = 0; half < 2u; half++) {
        uint32_t lo = g_fb_lo[half];
        uint32_t hi = g_fb_hi[half];

        if (lo < hi) {
            memset(&m->dram[lo], 0, (size_t)(hi - lo) * sizeof(uint16_t));
            g_fb_lo[half] = 0;
            g_fb_hi[half] = 0;
        }
    }
}

/* Extend the virtual-zero range of each half that [lo, hi) touches.  The
 * clear runs downward, so a new range normally abuts the old one. */
static void fb_mark(md_t *m, uint32_t lo, uint32_t hi)
{
    unsigned half;

    for (half = 0; half < 2u; half++) {
        uint32_t h_lo = (uint32_t)half * FB_HALF_WORDS;
        uint32_t h_hi = h_lo + FB_HALF_WORDS;
        uint32_t a = lo > h_lo ? lo : h_lo;
        uint32_t b = hi < h_hi ? hi : h_hi;

        if (a >= b)
            continue;
        if (g_fb_lo[half] >= g_fb_hi[half]) {
            g_fb_lo[half] = (uint16_t)a;
            g_fb_hi[half] = (uint16_t)b;
        } else if (a <= g_fb_hi[half] && b >= g_fb_lo[half]) {
            if (a < g_fb_lo[half])
                g_fb_lo[half] = (uint16_t)a;
            if (b > g_fb_hi[half])
                g_fb_hi[half] = (uint16_t)b;
        } else {
            /* Keep one range per half: make the old one real first. */
            fb_materialize(m);
            g_fb_lo[half] = (uint16_t)a;
            g_fb_hi[half] = (uint16_t)b;
        }
    }
}

/* A 68000 read of a virtually-zero word sees 0.  MD_FBCHECK also compares
 * that answer with the real word, which its fast path writes. */
static uint16_t fb_read16(md_t *m, uint32_t word)
{
    uint16_t real = m->dram[word];
    uint16_t virt = fb_in_virtual(m, word) ? 0u : real;

#ifdef MD_FBCHECK
    if (word < 2u * FB_HALF_WORDS && virt != real)
        m->fbcheck_mismatches++;
#endif
    return virt;
}

/* The fast path is valid for this ROM only if every slot of the clear is the
 * same movem pair.  Checked once per md_init_mem(). */
static uint8_t fb_rom_ok(const uint16_t *rom_words, uint32_t words)
{
    uint32_t a;

    if (!rom_words || words < FB_CLEAR_HI / 2u)
        return 0;
    for (a = FB_CLEAR_LO; a < FB_CLEAR_HI; a += 4u)
        if (rom_words[a >> 1] != 0x48E0u ||
            rom_words[(a >> 1) + 1u] != 0xFF7Eu)
            return 0;
    return 1;
}

/* Skip n whole movems and let Musashi run the instruction at the new PC
 * normally.  n is the number of movems the slice would run (the last may
 * overrun by less than one movem) minus one, capped by the rest of the run.
 * That keeps the same PC, A0 and cycle overrun at the slice boundary as the
 * uncut run. */
static int fb_fast_path(md_t *m, unsigned int pc)
{
    static const m68k_register_t regs[14] = {
        M68K_REG_D0, M68K_REG_D1, M68K_REG_D2, M68K_REG_D3,
        M68K_REG_D4, M68K_REG_D5, M68K_REG_D6, M68K_REG_D7,
        M68K_REG_A1, M68K_REG_A2, M68K_REG_A3, M68K_REG_A4,
        M68K_REG_A5, M68K_REG_A6
    };
    int rem;
    uint32_t a0, n, rest, a0w, lo, hi;
    unsigned i;

    if (!g_fbskip || !g_fbskip_rom)
        return 0;
    if ((m->svp_skip & (SVP_SKIP_RASTER | SVP_SKIP_BLIT)) !=
        (SVP_SKIP_RASTER | SVP_SKIP_BLIT))
        return 0;
    if (pc < FB_CLEAR_LO || pc >= FB_CLEAR_HI ||
        ((pc - FB_CLEAR_LO) & 3u) != 0u)
        return 0;
    rem = m68k_cycles_remaining();
    if (rem <= 0)
        return 0;
    a0 = (uint32_t)m68k_get_reg(NULL, M68K_REG_A0) & 0xFFFFFFu;
    if ((a0 & 1u) != 0u || a0 < 0x300000u || a0 > 0x30C000u)
        return 0;
    rest = (FB_CLEAR_HI - pc) / 4u;
    n = ((uint32_t)rem + FB_CYCLES_PER_MOVEM - 1u) / FB_CYCLES_PER_MOVEM;
    if (n > rest)
        n = rest;
    if (n <= 1u)
        return 0;
    n--;
    a0w = (a0 - 0x300000u) / 2u;
    lo = a0w - FB_WORDS_PER_MOVEM * n;
    hi = a0w;
    if (lo >= 0x6000u || hi > 0x6000u || lo > hi)
        return 0;
    for (i = 0; i < 14u; i++)
        if (m68k_get_reg(NULL, regs[i]) != 0u)
            return 0;
    m68k_set_reg(M68K_REG_A0, a0 - 56u * n);
    m68k_set_reg(M68K_REG_PC, (uint32_t)pc + 4u * n);
    m68k_modify_timeslice(-(int)(FB_CYCLES_PER_MOVEM * n));
    g_fbskip_words += FB_WORDS_PER_MOVEM * n;
    fb_mark(m, lo, hi);
#ifdef MD_FBCHECK
    memset(&m->dram[lo], 0, (size_t)(hi - lo) * sizeof(uint16_t));
#endif
    return 1;
}

#ifdef M68K_PROFILE
/* Task 62: the console profile counters live in uvmc2/vracer/src/
 * m68k_profile.c, which is linked after m68kops.c so that enabling the
 * profile does not move the Musashi tables the cold handlers embed. */
extern uint64_t m68k_prof_instr;
extern uint32_t m68k_prof_cb_us;
extern uint32_t m68k_prof_cb[MD_CB_KINDS];
#endif

/* Task 39: the two side-effect-free 68000 wait loops.  The first is the ROM
 * routine at 0x248AC; the second is the race's RAM copy at 0xFF000C.  Each
 * hook times one full iteration in the loop and then drops the rest of the
 * current slice, keeping the same phase (cycles remaining modulo the
 * measured iteration length) so the slice boundary is unchanged. */
typedef struct {
    uint32_t lo;         /* first PC of the loop, inclusive */
    uint32_t hi;         /* first PC after the loop */
    uint32_t poll_addr;  /* work-RAM byte the loop reads */
    uint8_t exit_zero;   /* 1 = exits when the byte reads 0 */
    uint8_t exit_value;  /* exit byte when exit_zero is 0 */
} md_ff68k_t;

static const md_ff68k_t g_ff68k[2] = {
    {0x0248ACu, 0x0248B4u, 0x00D864u, 0u, 0x1Au}, /* wait for $D864 == 0x1A */
    {0x0FF000Cu, 0x0FF0012u, 0x00D865u, 1u, 0u}  /* wait for $D865 == 0 */
};

static uint32_t g_ff68k_call;      /* run_line call the hook is inside */
static uint32_t g_ff68k_call_id;   /* incremented for every m68k_execute */
static uint32_t g_ff68k_iter[2];   /* measured cycles per iteration */
static uint32_t g_ff68k_start_pc;
static uint32_t g_ff68k_start_run;
static uint8_t g_ff68k_measuring;
static uint8_t g_ff68k_loop;

#ifdef MD_PROFILE
/* ------------------------------------------------------------------ */
/* Host profiling (task 38): 68000 cycles per instruction PC and per   */
/* identified wait loop.  vr_host only; not compiled into the library. */
/* ------------------------------------------------------------------ */

#define PROF_HASH_BITS 14u
#define PROF_HASH_SIZE (1u << PROF_HASH_BITS)

typedef struct {
    uint32_t pc;
    uint32_t used;
    uint64_t cycles;
} prof_pc_t;

typedef struct {
    uint32_t lo; /* first PC of the loop, inclusive */
    uint32_t hi; /* first PC after the loop */
} prof_loop_t;

/* The two 68000 wait loops found by the task-38 measurement; an empty range
 * matches nothing.  PC ranges are instruction addresses in ROM.  The race
 * also polls the SVP done flag once per frame in state handler 0x24A62, but
 * that is a state check, not a loop. */
static const prof_loop_t g_prof_loop[MD_PROFILE_WAIT_LOOPS] = {
    {0x0248ACu, 0x0248B4u}, /* wait for $D864 == 0x1A */
    {0x0FF000Cu, 0x0FF0012u}, /* wait for $D865 == 0 */
    {0u, 0u},
    {0u, 0u}
};

static prof_pc_t g_prof_hash[PROF_HASH_SIZE];
static uint32_t g_prof_used[PROF_HASH_SIZE];
static uint32_t g_prof_used_count;
static uint64_t g_prof_cpu;
static uint64_t g_prof_wait[MD_PROFILE_WAIT_LOOPS];
static uint32_t g_prof_paused;
static uint8_t g_prof_active;
static uint8_t g_prof_have_pc;
static uint32_t g_prof_last_pc;
static uint64_t g_prof_last_cycles;

static prof_pc_t *prof_slot(uint32_t pc)
{
    uint32_t i = (pc * 2654435761u) >> (32u - PROF_HASH_BITS);

    while (g_prof_hash[i].used && g_prof_hash[i].pc != pc)
        i = (i + 1u) & (PROF_HASH_SIZE - 1u);
    return &g_prof_hash[i];
}

static void prof_cycles(uint32_t pc, uint64_t cycles)
{
    prof_pc_t *e;
    unsigned i;

    if (!cycles)
        return;
    e = prof_slot(pc);
    if (!e->used) {
        e->used = 1;
        e->pc = pc;
        e->cycles = 0;
        if (g_prof_used_count < PROF_HASH_SIZE)
            g_prof_used[g_prof_used_count++] = (uint32_t)(e - g_prof_hash);
    }
    e->cycles += cycles;
    for (i = 0; i < MD_PROFILE_WAIT_LOOPS; i++)
        if (g_prof_loop[i].lo < g_prof_loop[i].hi &&
            pc >= g_prof_loop[i].lo && pc < g_prof_loop[i].hi)
            g_prof_wait[i] += cycles;
}

/* Musashi calls this before each instruction; the cycles spent since the
 * previous hook belong to the previous PC. */
static void prof_hook(unsigned int pc)
{
    uint64_t now;

    if (!g_prof_active)
        return;
    now = (uint64_t)(unsigned)m68k_cycles_run();
    if (g_prof_have_pc && now >= g_prof_last_cycles)
        prof_cycles(g_prof_last_pc, now - g_prof_last_cycles);
    g_prof_last_pc = pc;
    g_prof_last_cycles = now;
    g_prof_have_pc = 1;
}

static void prof_clear_frame(void)
{
    unsigned i;

    for (i = 0; i < g_prof_used_count; i++) {
        prof_pc_t *e = &g_prof_hash[g_prof_used[i]];

        e->used = 0;
        e->pc = 0;
        e->cycles = 0;
    }
    g_prof_used_count = 0;
    g_prof_cpu = 0;
    for (i = 0; i < MD_PROFILE_WAIT_LOOPS; i++)
        g_prof_wait[i] = 0;
    g_prof_paused = 0;
    g_prof_have_pc = 0;
    g_prof_last_pc = 0;
    g_prof_last_cycles = 0;
}

void md_set_instr_callback(md_t *m, md_instr_cb_t cb, void *ctx)
{
    m->instr_cb = cb;
    m->instr_ctx = ctx;
}

void md_set_svp_write_callback(md_t *m, md_svp_write_cb_t cb, void *ctx)
{
    m->svp_write_cb = cb;
    m->svp_write_ctx = ctx;
}

void md_profile_reset(md_t *m)
{
    prof_clear_frame();
    g_prof_active = 1;
    svp_dsp_profile_reset(&m->svp);
}

void md_profile_frame(md_t *m, md_frame_profile_t *out)
{
    unsigned i;
    uint32_t n = 0;

    memset(out, 0, sizeof(*out));
    svp_dsp_profile_get(&m->svp, &out->svp_ops, out->svp_by);
    svp_dsp_profile_reset(&m->svp);
    out->svp_paused_lines = g_prof_paused;
    out->m68k_cycles = g_prof_cpu;
    for (i = 0; i < MD_PROFILE_WAIT_LOOPS; i++)
        out->m68k_wait[i] = g_prof_wait[i];
    for (i = 0; i < g_prof_used_count; i++) {
        const prof_pc_t *e = &g_prof_hash[g_prof_used[i]];
        uint32_t pos = 0;

        while (pos < n && out->m68k_top_cycles[pos] >= e->cycles)
            pos++;
        if (pos >= MD_PROFILE_TOP)
            continue;
        if (n < MD_PROFILE_TOP)
            n++;
        {
            uint32_t k;

            for (k = n - 1u; k > pos; k--) {
                out->m68k_top_pc[k] = out->m68k_top_pc[k - 1u];
                out->m68k_top_cycles[k] = out->m68k_top_cycles[k - 1u];
            }
        }
        out->m68k_top_pc[pos] = e->pc;
        out->m68k_top_cycles[pos] = e->cycles;
    }
    out->m68k_top_n = n;
    prof_clear_frame();
}

/* Task 41: one DRAM word access by the 68000, counted in its 1-KB page. */
static void prof_m68k_dram(md_t *m, uint32_t word, unsigned write_access)
{
    uint32_t page = word / MD_DRAM_PAGE_WORDS;

    if (page >= MD_DRAM_PAGES)
        return;
    if (write_access)
        m->prof_m68k_w[page]++;
    else
        m->prof_m68k_r[page]++;
}

void md_dram_profile_reset(md_t *m)
{
    memset(m->prof_m68k_r, 0, sizeof(m->prof_m68k_r));
    memset(m->prof_m68k_w, 0, sizeof(m->prof_m68k_w));
    svp_dsp_dram_profile_reset(&m->svp);
}

void md_dram_profile_get(const md_t *m, md_dram_profile_t *out)
{
    svp_dsp_dram_profile_get(&m->svp, out->svp_r, out->svp_w);
    memcpy(out->m68k_r, m->prof_m68k_r, sizeof(out->m68k_r));
    memcpy(out->m68k_w, m->prof_m68k_w, sizeof(out->m68k_w));
    svp_dsp_prog_profile_get(&m->svp, &out->rom_fetch, &out->rom_data,
                             &out->iram_fetch, &out->iram_data);
}

/* Task 42: classify the overlay that made the current SVP DRAM write.  The
 * interpreter records the writing instruction's program word PC and the
 * header of the most recently loaded image; ROM code (PC >= 0x400) is
 * resident, and only an image still resident at < 0x400 can be raster/blit. */
static uint8_t deps_writer_class(const md_t *m)
{
    uint16_t pc = m->svp.last_pc;
    uint16_t overlay = m->svp.loaded_overlay;

    if (pc >= SVP_DSP_IRAM_WORDS)
        return MD_DEPS_OTHER;
    if (overlay == 0x1eb7u)
        return MD_DEPS_RASTER;
    if (overlay == 0x229fu)
        return MD_DEPS_BLIT;
    return MD_DEPS_OTHER;
}

static void deps_note_write(md_t *m, uint32_t word)
{
    m->deps_writer[word] = deps_writer_class(m);
}

/* A 68000 DRAM write makes the word's last writer the 68000, not an overlay. */
static void deps_note_write_other(md_t *m, uint32_t word)
{
    m->deps_writer[word] = MD_DEPS_OTHER;
}

static void deps_note_read(md_t *m, uint32_t word, uint16_t reader,
                           uint16_t reader_pc)
{
    uint8_t writer = m->deps_writer[word];

    if (writer != MD_DEPS_RASTER && writer != MD_DEPS_BLIT)
        return;
    if (!m->deps_seen[word]) {
        m->deps_seen[word] = 1;
        m->deps_reader[word] = reader;
        m->deps_reader_pc[word] = reader_pc;
        m->deps_first[word] = m->frames;
    }
    m->deps_reads[word]++;
}

/* ------------------------------------------------------------------ */
/* Task 67: polygon colour measurement                                */
/* ------------------------------------------------------------------ */

#define MD_COLOUR_MAX_RECORDS 400000u
#define MD_COLOUR_FILL_WORDS  4u
#define MD_COLOUR_MAP_WORDS   8u
#define MD_COLOUR_TRAIN_FRAMES 300u

typedef struct {
    uint16_t header;   /* H from the PC 0x11c/0x157 store */
    uint16_t fill[MD_COLOUR_FILL_WORDS];
    uint16_t count[MD_COLOUR_FILL_WORDS];
    uint8_t nfill;
    uint8_t filled;
    uint16_t frame;    /* race frame, 0-based */
} md_colour_rec_t;

typedef struct {
    uint16_t h;
    uint16_t word[MD_COLOUR_MAP_WORDS];
    uint32_t count[MD_COLOUR_MAP_WORDS];
    uint8_t n;
} md_colour_map_h_t;

static md_colour_rec_t g_colour_rec[MD_COLOUR_MAX_RECORDS];
static uint32_t g_colour_nrec;
static uint32_t g_colour_header_stores;
static uint32_t g_colour_current;               /* record index + 1 */
static uint32_t g_colour_last_frame;
static uint8_t g_colour_pending_header;
static uint8_t g_colour_packet_header;
static uint8_t g_colour_packet_active;
static uint32_t g_colour_packets;
static uint32_t g_colour_packets_with_header;
static uint8_t g_colour_has_h[65536];
static uint8_t g_colour_has_fill[65536];
static uint32_t g_colour_ndistinct_h;
static uint32_t g_colour_ndistinct_fill;
static md_colour_map_h_t g_colour_map[MD_COLOUR_MAX_MAP];
static uint32_t g_colour_map_n;

static void colour_frame_check(md_t *m)
{
    if (g_colour_last_frame != m->frames) {
        g_colour_last_frame = m->frames;
        g_colour_current = 0;
    }
}

static void colour_note_header(md_t *m, uint32_t addr, uint16_t value)
{
    (void)addr;
    if (m->frames < m->colour_base)
        return;
    g_colour_header_stores++;
    if (!g_colour_has_h[value]) {
        g_colour_has_h[value] = 1;
        g_colour_ndistinct_h++;
    }
    g_colour_pending_header = 1;
}

/* The rasterizer reads a record's first word through PM4 at PC 0x98; the
 * value it reads is the header H of the record it is about to fill.  Slot
 * reuse means this can differ from the most recent PC 0x11c store, so the
 * read value is the one to measure. */
static void colour_note_record_read(md_t *m, uint32_t addr, uint16_t value)
{
    md_colour_rec_t *r;
    uint32_t frame;

    if (m->frames < m->colour_base)
        return;
    frame = m->frames - m->colour_base;
    if (frame > 0xffffu)
        frame = 0xffffu;
    if (g_colour_nrec < MD_COLOUR_MAX_RECORDS) {
        r = &g_colour_rec[g_colour_nrec];
        r->header = value;
        r->nfill = 0;
        r->filled = 0;
        r->frame = (uint16_t)frame;
        g_colour_current = g_colour_nrec + 1u;
        g_colour_nrec++;
    }
    if (!g_colour_has_h[value]) {
        g_colour_has_h[value] = 1;
        g_colour_ndistinct_h++;
    }
    (void)addr;
}

static void colour_note_fill(md_t *m, uint16_t value)
{
    md_colour_rec_t *r;
    unsigned i;

    (void)m;
    if (!g_colour_current)
        return;
    r = &g_colour_rec[g_colour_current - 1u];
    r->filled = 1;
    for (i = 0; i < r->nfill; i++) {
        if (r->fill[i] == value) {
            r->count[i]++;
            return;
        }
    }
    if (r->nfill < MD_COLOUR_FILL_WORDS) {
        r->fill[r->nfill] = value;
        r->count[r->nfill] = 1;
        r->nfill++;
    }
    if (!g_colour_has_fill[value]) {
        g_colour_has_fill[value] = 1;
        g_colour_ndistinct_fill++;
    }
}

/* The high byte of the rasterizer's header word is the colour: it is the
 * byte the fill word repeats or dithers.  The low byte selects the dither
 * pattern, so the map is keyed by the high byte. */
static uint16_t colour_key(uint16_t h)
{
    return (uint16_t)(h & 0xff00u);
}

static uint16_t colour_record_word(const md_colour_rec_t *r)
{
    unsigned i, best = 0;

    for (i = 1; i < r->nfill; i++)
        if (r->count[i] > r->count[best])
            best = i;
    return r->fill[best];
}

static void colour_note_packet_start(void)
{
    g_colour_packet_active = 1;
    g_colour_packet_header = g_colour_pending_header;
    g_colour_pending_header = 0;
}

static void colour_note_packet_done(void)
{
    if (!g_colour_packet_active)
        return;
    g_colour_packets++;
    if (g_colour_packet_header)
        g_colour_packets_with_header++;
    g_colour_packet_active = 0;
    g_colour_packet_header = 0;
}

static void colour_note_packet_abort(void)
{
    g_colour_packet_active = 0;
    g_colour_packet_header = 0;
}

void md_colour_reset(md_t *m)
{
    memset(g_colour_rec, 0, sizeof(g_colour_rec));
    memset(g_colour_has_h, 0, sizeof(g_colour_has_h));
    memset(g_colour_has_fill, 0, sizeof(g_colour_has_fill));
    memset(g_colour_map, 0, sizeof(g_colour_map));
    g_colour_nrec = 0;
    g_colour_header_stores = 0;
    g_colour_current = 0;
    g_colour_last_frame = m->frames;
    g_colour_pending_header = 0;
    g_colour_packet_header = 0;
    g_colour_packet_active = 0;
    g_colour_packets = 0;
    g_colour_packets_with_header = 0;
    g_colour_ndistinct_h = 0;
    g_colour_ndistinct_fill = 0;
    g_colour_map_n = 0;
    m->colour_base = m->frames;
}

void md_colour_get(const md_t *m, md_colour_result_t *out)
{
    uint32_t i, j;
    uint32_t train_filled = 0, test_filled = 0;
    uint32_t train_match = 0, test_match = 0;

    (void)m;
    memset(out, 0, sizeof(*out));
    out->records = g_colour_header_stores;
    out->distinct_headers = g_colour_ndistinct_h;
    out->distinct_fill_words = g_colour_ndistinct_fill;
    out->header_present = g_colour_packets
        ? (double)g_colour_packets_with_header / (double)g_colour_packets
        : 0.0;

    /* Map from the first 300 race frames. */
    g_colour_map_n = 0;
    for (i = 0; i < g_colour_nrec; i++) {
        const md_colour_rec_t *r = &g_colour_rec[i];
        md_colour_map_h_t *e;
        uint16_t w;

        if (!r->filled || r->frame >= MD_COLOUR_TRAIN_FRAMES)
            continue;
        w = colour_record_word(r);
        for (j = 0; j < g_colour_map_n; j++)
            if (g_colour_map[j].h == colour_key(r->header))
                break;
        if (j == g_colour_map_n) {
            if (g_colour_map_n >= MD_COLOUR_MAX_MAP)
                continue;
            e = &g_colour_map[g_colour_map_n++];
            memset(e, 0, sizeof(*e));
            e->h = colour_key(r->header);
        } else {
            e = &g_colour_map[j];
        }
        for (j = 0; j < e->n; j++)
            if (e->word[j] == w)
                break;
        if (j == e->n) {
            if (e->n >= MD_COLOUR_MAP_WORDS)
                continue;
            e->word[e->n] = w;
            e->count[e->n] = 0;
            e->n++;
        }
        e->count[j]++;
    }

    out->map_n = g_colour_map_n;
    for (i = 0; i < g_colour_map_n; i++) {
        unsigned best = 0;

        for (j = 1; j < g_colour_map[i].n; j++)
            if (g_colour_map[i].count[j] > g_colour_map[i].count[best])
                best = j;
        out->map_h[i] = g_colour_map[i].h;
        out->map_fill[i] = g_colour_map[i].word[best];
    }
    for (i = 1; i < out->map_n; i++) {
        uint16_t h = out->map_h[i];
        uint16_t w = out->map_fill[i];

        j = i;
        while (j > 0 && out->map_h[j - 1u] > h) {
            out->map_h[j] = out->map_h[j - 1u];
            out->map_fill[j] = out->map_fill[j - 1u];
            j--;
        }
        out->map_h[j] = h;
        out->map_fill[j] = w;
    }

    for (i = 0; i < g_colour_nrec; i++) {
        const md_colour_rec_t *r = &g_colour_rec[i];
        int hit = 0;

        if (!r->filled)
            continue;
        for (j = 0; j < out->map_n; j++) {
            if (out->map_h[j] == colour_key(r->header)) {
                unsigned f;

                for (f = 0; f < r->nfill; f++) {
                    if (r->fill[f] == out->map_fill[j]) {
                        hit = 1;
                        break;
                    }
                }
                break;
            }
        }
        if (r->frame < MD_COLOUR_TRAIN_FRAMES) {
            train_filled++;
            if (hit)
                train_match++;
        } else {
            test_filled++;
            if (hit)
                test_match++;
        }
    }
    out->records_filled = train_filled + test_filled;
    out->header_fill_match_train = train_filled
        ? (double)train_match / (double)train_filled : 0.0;
    out->header_fill_match_test = test_filled
        ? (double)test_match / (double)test_filled : 0.0;

}

/* Called from the interpreter on every DRAM read.  A reader inside an
 * overlay is that overlay; resident ROM code is header 0.  The raster and
 * blit overlays' own reads do not qualify. */
static void md_svp_read(void *ctx, uint32_t word_addr, uint16_t pc)
{
    md_t *m = ctx;
    uint16_t reader = (pc < SVP_DSP_IRAM_WORDS) ? m->svp.loaded_overlay : 0u;

#ifdef MD_FBCHECK
    if (fb_in_virtual(m, word_addr))
        m->fbcheck_svp_access++;
#endif
    colour_frame_check(m);
    if (reader == 0x1eb7u && pc == 0x98u)
        colour_note_record_read(m, word_addr, m->dram[word_addr]);
    if (reader == 0x1eb7u || reader == 0x229fu)
        return;
    deps_note_read(m, word_addr, reader, pc);
}

void md_deps_start(md_t *m)
{
    memset(m->deps_writer, 0, sizeof(m->deps_writer));
    memset(m->deps_seen, 0, sizeof(m->deps_seen));
    memset(m->deps_reader, 0, sizeof(m->deps_reader));
    memset(m->deps_reader_pc, 0, sizeof(m->deps_reader_pc));
    memset(m->deps_reads, 0, sizeof(m->deps_reads));
    memset(m->deps_first, 0, sizeof(m->deps_first));
    m->deps_base = m->frames;
}

uint32_t md_deps_get(const md_t *m, md_deps_word_t *out, uint32_t max)
{
    uint32_t word;
    uint32_t n = 0;

    for (word = 0; word < MD_DRAM_WORDS; word++) {
        uint8_t writer = m->deps_writer[word];

        if (!m->deps_seen[word] ||
            (writer != MD_DEPS_RASTER && writer != MD_DEPS_BLIT))
            continue;
        if (out && n < max) {
            out[n].addr = word;
            out[n].writer = writer;
            out[n].reader = m->deps_reader[word];
            out[n].reader_pc = m->deps_reader_pc[word];
            out[n].reads = m->deps_reads[word];
            out[n].first_frame = m->deps_first[word] - m->deps_base;
        }
        n++;
    }
    return n;
}
#endif /* MD_PROFILE */

static int ff68k_continues(const md_ff68k_t *l)
{
    uint8_t value;

    if (!g_md)
        return 0;
    value = g_md->ram[l->poll_addr & 0xFFFFu];
    if (l->exit_zero)
        return value != 0u;
    return value != l->exit_value;
}

#if defined(__GNUC__)
#define MD_NOINLINE __attribute__((noinline))
#else
#define MD_NOINLINE
#endif
static void md_instr_hook_slow(unsigned int pc);

/* Musashi calls this before each instruction.  Apart from the profile hook,
 * it measures one full pass of either 68000 wait loop and, once that pass has
 * put the loop at its repeating state, removes the complete iterations that
 * cannot leave before the end of the time slice.  The remainder (1..length
 * cycles) still runs normally, so PC, CCR and the cycle overrun at the slice
 * boundary match the uncut run. */
#ifdef MD_SPLITPROF
/* Measuring only (console, with VR_C0PROF): DWT cycles inside m68k_execute
 * and inside this hook, and the instruction count. */
uint32_t md_split_exec_cyc, md_split_hook_cyc, md_split_instr;
#define MD_CYCCNT (*(volatile uint32_t *)0xE0001004u)
static void md_instr_hook_body(unsigned int pc);
static void md_instr_hook(unsigned int pc)
{
    uint32_t c0 = MD_CYCCNT;

    md_instr_hook_body(pc);
    md_split_hook_cyc += MD_CYCCNT - c0;
    md_split_instr++;
}
#define md_instr_hook md_instr_hook_body
#endif
static void md_instr_hook(unsigned int pc)
{
#ifdef MD_PROFILE
    if (g_md && g_md->instr_cb)
        g_md->instr_cb(g_md->instr_ctx, pc);
    prof_hook(pc);
#endif
#ifdef M68K_PROFILE
    m68k_prof_instr++;
#endif
    /* Nearly every instruction is outside the framebuffer clear and both
     * wait loops.  For those the code below does one thing: it ends a wait
     * loop measurement (also when the fast-forward is off, where the flag is
     * already 0).  Doing that here keeps the common case to a few compares. */
    if (pc - FB_CLEAR_LO >= FB_CLEAR_HI - FB_CLEAR_LO &&
        pc - g_ff68k[0].lo >= g_ff68k[0].hi - g_ff68k[0].lo &&
        pc - g_ff68k[1].lo >= g_ff68k[1].hi - g_ff68k[1].lo) {
        g_ff68k_measuring = 0;
        return;
    }
    md_instr_hook_slow(pc);
}

static MD_NOINLINE void md_instr_hook_slow(unsigned int pc)
{
    if (g_md && fb_fast_path(g_md, pc))
        return;
    if (!g_md || !g_md->fastforward)
        return;
    {
        unsigned i;
        int idx = -1;

        for (i = 0; i < 2; i++)
            if (pc >= g_ff68k[i].lo && pc < g_ff68k[i].hi) {
                idx = (int)i;
                break;
            }
        if (g_ff68k_call_id != g_ff68k_call)
            g_ff68k_measuring = 0;
        if (idx < 0 || !ff68k_continues(&g_ff68k[idx])) {
            g_ff68k_measuring = 0;
            return;
        }
        if (g_ff68k_measuring) {
            if (g_ff68k_loop != (uint8_t)idx) {
                g_ff68k_measuring = 0;
            } else if (pc == g_ff68k_start_pc) {
                uint32_t now = (uint32_t)m68k_cycles_run();
                uint32_t len = now - g_ff68k_start_run;
                uint32_t rem, keep, skip;

                g_ff68k_measuring = 0;
                if (len == 0u)
                    return;
                g_ff68k_iter[idx] = len;
                rem = (uint32_t)m68k_cycles_remaining();
                if (rem == 0u)
                    return;
                keep = (rem - 1u) % len + 1u;
                skip = rem - keep;
                if (skip)
                    m68k_modify_timeslice(-(int)skip);
                return;
            } else {
                return;
            }
        }
        g_ff68k_measuring = 1;
        g_ff68k_loop = (uint8_t)idx;
        g_ff68k_start_pc = pc;
        g_ff68k_start_run = (uint32_t)m68k_cycles_run();
        g_ff68k_call = g_ff68k_call_id;
    }
}

#ifdef MD_SPLITPROF
#undef md_instr_hook
#endif

/* ------------------------------------------------------------------ */
/* SVP polygon packets                                                */
/* ------------------------------------------------------------------ */

/* Complete the active scene (the SVP writes the done flag once per scene). */
static void md_complete_scene(md_t *m)
{
    if (!m->packets.started)
        return;
    svp_packets_end(&m->packets);
    m->scenes_done++;
}

/* Every SVP DRAM write feeds the packet collector.  The resident done-flag
 * write (word 0x7f01 = 1) ends the scene; the geometry overlays' 6/8-word
 * packet stores were already collected while it ran. */
static void md_svp_write(void *ctx, uint32_t word_addr, uint16_t value)
{
    md_t *m = ctx;
#ifdef MD_PROFILE
    uint16_t next_before = m->packets.next_pc;
    uint16_t pc = m->svp.last_pc;
    uint16_t overlay = m->svp.loaded_overlay;
#endif

#ifdef MD_FBCHECK
    if (fb_in_virtual(m, word_addr))
        m->fbcheck_svp_access++;
#endif
#ifdef MD_PROFILE
    if (m->svp_write_cb)
        m->svp_write_cb(m->svp_write_ctx, overlay, pc, word_addr, value);
    deps_note_write(m, word_addr);
    colour_frame_check(m);
    if (overlay == SVP_PACKET_GEOMETRY_OVERLAY) {
        if (pc == 0x11cu || pc == 0x157u)
            colour_note_header(m, word_addr, value);
        else if (pc == 0x11eu || pc == 0x159u)
            colour_note_packet_start();
    } else if (overlay == 0x1eb7u && pc >= 0x38u && pc <= 0x77u) {
        colour_note_fill(m, value);
    }
#endif
    svp_packets_write(&m->packets, m->svp.last_pc, m->svp.loaded_overlay,
                      word_addr, value);
#ifdef MD_PROFILE
    if (overlay == SVP_PACKET_GEOMETRY_OVERLAY &&
        next_before != 0u && m->packets.next_pc == 0u) {
        if ((pc == 0x125u || pc == 0x15eu) && next_before == pc)
            colour_note_packet_done();
        else
            colour_note_packet_abort();
    }
#endif
    if (word_addr == 0x7f01u && value == 1u)
        md_complete_scene(m);
}

/* ------------------------------------------------------------------ */
/* memory helpers                                                     */
/* ------------------------------------------------------------------ */

static void log_unknown(md_t *m, uint32_t addr)
{
    uint32_t i;

    for (i = 0; i < m->unknown_count; i++)
        if (m->unknown[i] == addr)
            return;
    if (m->unknown_count < sizeof(m->unknown) / sizeof(m->unknown[0]))
        m->unknown[m->unknown_count++] = addr;
}

static uint8_t rom_read8(const md_t *m, uint32_t addr)
{
    if (addr < m->rom_bytes)
        return m->rom[addr];
    return 0;
}

static uint16_t rom_read16(const md_t *m, uint32_t addr)
{
    if (addr + 1u < m->rom_bytes)
        return (uint16_t)((uint16_t)m->rom[addr] << 8 | m->rom[addr + 1u]);
    return 0;
}

static uint8_t vdp_status(const md_t *m)
{
    /* Only the vertical-blank bit is modelled; DMA and FIFO are always idle. */
    return (uint8_t)(m->vblank ? 0x08 : 0x00);
}

static uint8_t pad_read(const md_t *m, int port)
{
    uint8_t ctrl;
    uint8_t p;
    uint8_t pulse;
    uint8_t v;

    if (port == 0) {
        ctrl = m->port1_ctrl;
        p = m->pad;
        pulse = m->pad_pulse[0];
    } else if (port == 1) {
        ctrl = m->port2_ctrl;
        p = 0; /* nothing plugged into port 2 */
        pulse = m->pad_pulse[1];
    } else {
        return 0x7Fu; /* port 3: no controller */
    }

    if (ctrl & 0x40u) { /* TH high: directions plus B and C */
        v = 0x3Fu;
        if (p & MD_UP)
            v &= (uint8_t)~0x01u;
        if (p & MD_DOWN)
            v &= (uint8_t)~0x02u;
        if (p & MD_LEFT)
            v &= (uint8_t)~0x04u;
        if (p & MD_RIGHT)
            v &= (uint8_t)~0x08u;
        if (p & MD_B)
            v &= (uint8_t)~0x10u;
        if (p & MD_C)
            v &= (uint8_t)~0x20u;
        return (uint8_t)(v | 0x40u);
    }

    /* TH low: A/START and Up/Down, bits 2-3 low, on EVERY low phase.  A
     * 3-button pad has no ID sequence.  Reading bits 0-3 as zero from the
     * second low on (as before 2026-11-17) is a 6-button pad's ID; the game
     * then took the next TH-high directions as X/Y/Z/MODE, and LEFT (X)
     * changed the view on its own. */
    (void)pulse;
    v = 0x3Fu;
    if (p & MD_UP)
        v &= (uint8_t)~0x01u;
    if (p & MD_DOWN)
        v &= (uint8_t)~0x02u;
    v &= (uint8_t)~0x0Cu;
    if (p & MD_A)
        v &= (uint8_t)~0x10u;
    if (p & MD_START)
        v &= (uint8_t)~0x20u;
    return v;
}

static void pad_write(md_t *m, int port, uint8_t value)
{
    uint8_t *ctrl;
    uint8_t *pulse;

    if (port == 0) {
        ctrl = &m->port1_ctrl;
        pulse = &m->pad_pulse[0];
    } else if (port == 1) {
        ctrl = &m->port2_ctrl;
        pulse = &m->pad_pulse[1];
    } else {
        m->port3_ctrl = value;
        return;
    }

    if (value & 0x40u) {
        /* TH high: a fresh read after the line has been idle starts a new
         * sequence; after the fourth low phase the ID sequence is over. */
        if (*pulse >= 4u || m->cpu_cycles - m->pad_last_fall[port] > 2000u)
            *pulse = 0;
    } else if ((*ctrl & 0x40u) && !(value & 0x40u)) {
        if (*pulse < 15u)
            (*pulse)++;
        m->pad_last_fall[port] = m->cpu_cycles;
    }
    *ctrl = value;
}

static uint8_t io_read8(const md_t *m, uint32_t addr)
{
    switch (addr & 0x1Fu) {
    case 0x01u:
        return 0xA0u; /* USA, NTSC (export bit set), version 0 */
    case 0x03u:
        return pad_read(m, 0);
    case 0x05u:
        return pad_read(m, 1);
    case 0x07u:
        return pad_read(m, 2);
    case 0x09u:
        return m->port1_dir;
    case 0x0Bu:
        return m->port2_dir;
    case 0x0Du:
        return m->port3_dir;
    default:
        return 0; /* control/version high bytes, serial ports */
    }
}

static uint16_t io_read16(const md_t *m, uint32_t addr)
{
    return (uint16_t)((uint16_t)io_read8(m, addr) << 8 |
                      io_read8(m, addr + 1u));
}


#ifdef MD_PROFILE
static void prof_ram_access(md_t *m, uint32_t off, int write)
{
    uint32_t page = (off & 0xFFFFu) >> 10;

    if (write)
        m->prof_ram_w[page]++;
    else
        m->prof_ram_r[page]++;
}

static void prof_zram_access(md_t *m, int write)
{
    if (write)
        m->prof_zram_w++;
    else
        m->prof_zram_r++;
}
#endif

#ifdef MD_Z80
/* ------------------------------------------------------------------ */
/* Genesis sound: the Z80 bus, YM2612 registers and timers.  Host     */
/* builds only (vr_host is compiled with -DMD_Z80).                    */
/* ------------------------------------------------------------------ */

/* The YM timer clock is 7,670,453 Hz, the Z80's is 3,579,545 Hz, so one
 * Z80 T-state is 15/7 timer ticks.  Countdowns are kept in 1/15-tick units
 * (7 units per T-state) to keep both periods integral. */
static void md_ym_update_periods(md_t *m)
{
    m->ym_a_period = (uint32_t)(1024u - m->ym_na) * 144u * 15u;
    m->ym_b_period = (uint32_t)(256u - m->ym_nb) * 2304u * 15u;
}

static void md_ym_advance(md_t *m, uint32_t tstates)
{
    uint32_t units = tstates * 7u;

    if (m->ym_a_en) {
        if (units >= m->ym_a_rem) {
            m->ym_status |= 1u;
            m->ym_a_rem = m->ym_a_period;
        } else {
            m->ym_a_rem -= units;
        }
    }
    if (m->ym_b_en) {
        if (units >= m->ym_b_rem) {
            m->ym_status |= 2u;
            m->ym_b_rem = m->ym_b_period;
        } else {
            m->ym_b_rem -= units;
        }
    }
}

static uint8_t md_ym_status(const md_t *m)
{
    return (uint8_t)(m->ym_status & 0x03u); /* busy (bit 7) is always 0 */
}

static void md_ym_reg_write(md_t *m, uint8_t reg, uint8_t data)
{
    switch (reg) {
    case 0x24u:
        m->ym_na = (uint16_t)((m->ym_na & 0x300u) | data);
        md_ym_update_periods(m);
        break;
    case 0x25u:
        m->ym_na = (uint16_t)((m->ym_na & 0xFFu) |
                              ((uint16_t)(data & 3u) << 8));
        md_ym_update_periods(m);
        break;
    case 0x26u:
        m->ym_nb = data;
        md_ym_update_periods(m);
        break;
    case 0x27u:
        if (data & 0x10u)
            m->ym_status &= (uint8_t)~1u;
        if (data & 0x20u)
            m->ym_status &= (uint8_t)~2u;
        if (data & 0x01u)
            m->ym_a_rem = m->ym_a_period;
        if (data & 0x02u)
            m->ym_b_rem = m->ym_b_period;
        m->ym_a_en = (uint8_t)((data & 0x04u) != 0u);
        m->ym_b_en = (uint8_t)((data & 0x08u) != 0u);
        break;
    default:
        break;
    }
}

static void md_ym_write(md_t *m, uint8_t port, uint8_t data)
{
    uint8_t part = (uint8_t)((port >> 1) & 1u);
    uint8_t reg;

    m->ym_writes++;
    if ((port & 1u) == 0u) {
        m->ym_addr[part] = data;
        return;
    }
    reg = m->ym_addr[part];
    if (m->ym_write_cb)
        m->ym_write_cb(m->ym_write_ctx, (uint16_t)m->frames, part, reg,
                       data);
    if (reg == 0x28u && (data & 0xF0u) != 0u) {
        uint8_t ch = (uint8_t)((data & 3u) + ((data & 4u) ? 3u : 0u));

        if (ch < 6u)
            m->ym_keyon[ch]++;
    }
    if (part == 0u && reg == 0x2Au)
        m->ym_dac_writes++;
    md_ym_reg_write(m, reg, data);
}

void md_ym_stats_get(const md_t *m, md_ym_stats_t *out)
{
    uint32_t i;

    out->ym_writes = m->ym_writes;
    out->dac_writes = m->ym_dac_writes;
    out->psg_writes = m->ym_psg_writes;
    for (i = 0; i < 6u; i++)
        out->keyon[i] = m->ym_keyon[i];
}

void md_ym_stats_reset(md_t *m)
{
    uint32_t i;

    m->ym_writes = 0;
    m->ym_dac_writes = 0;
    m->ym_psg_writes = 0;
    for (i = 0; i < 6u; i++)
        m->ym_keyon[i] = 0;
}

void md_set_ym_write_callback(md_t *m,
                              void (*cb)(void *ctx, uint16_t frame,
                                         uint8_t part, uint8_t reg,
                                         uint8_t data),
                              void *ctx)
{
    m->ym_write_cb = cb;
    m->ym_write_ctx = ctx;
}
#endif /* MD_Z80 */

/* Task 98/100: the sound-write hook is shared by the MD_Z80 host build and
 * the MD_SND_HOOK console/host build; MD_SND_HOOK also reports each scanline
 * so a caller can run the Z80 side outside md.c. */
#if defined(MD_Z80) || defined(MD_SND_HOOK)
void md_set_sound_write_callback(md_t *m,
                                 void (*cb)(void *ctx, uint16_t frame,
                                            uint16_t line, uint32_t addr,
                                            uint8_t data),
                                 void *ctx)
{
    m->sound_write_cb = cb;
    m->sound_write_ctx = ctx;
}

/* Task 98: report one 68000 byte write that reaches the sound side. */
static void md_sound_note(md_t *m, uint32_t a, uint8_t data)
{
    if (m->sound_write_cb)
        m->sound_write_cb(m->sound_write_ctx, (uint16_t)m->frames,
                          (uint16_t)m->line, a & 0xFFFFFFu, data);
}
#endif

#ifdef MD_SND_HOOK
void md_set_sound_line_callback(md_t *m,
                                void (*cb)(void *ctx, uint16_t line),
                                void *ctx)
{
    m->sound_line_cb = cb;
    m->sound_line_ctx = ctx;
}

void md_set_sound_read_callback(md_t *m,
                                uint8_t (*cb)(void *ctx, uint32_t addr),
                                void *ctx)
{
    m->sound_read_cb = cb;
    m->sound_read_ctx = ctx;
}
#endif

#ifdef MD_Z80
static uint8_t md_z80_read(void *ctx, uint16_t addr)
{
    md_t *m = (md_t *)ctx;

    if (addr < 0x4000u)
        return m->zram[addr & 0x1FFFu];
    if (addr < 0x6000u)
        return md_ym_status(m);
    if (addr < 0x6100u)
        return 0xFFu;
    if (addr == 0x7F11u)
        return 0xFFu;
    if (addr >= 0x8000u) {
        uint32_t a24 = ((uint32_t)m->z80_bank << 15) |
                       (uint32_t)(addr & 0x7FFFu);

        if (a24 < m->rom_bytes)
            return m->rom[a24];
        return 0xFFu;
    }
    return 0xFFu;
}

static void md_z80_write(void *ctx, uint16_t addr, uint8_t value)
{
    md_t *m = (md_t *)ctx;

    if (addr < 0x4000u) {
        m->zram[addr & 0x1FFFu] = value;
        return;
    }
    if (addr < 0x6000u) {
        md_ym_write(m, (uint8_t)(addr & 3u), value);
        return;
    }
    if (addr < 0x6100u) {
        m->z80_bank = (uint16_t)(((m->z80_bank << 1) |
                                  (uint16_t)(value & 1u)) & 0x1FFu);
        return;
    }
    if (addr == 0x7F11u)
        m->ym_psg_writes++;
}

static uint8_t md_z80_port_in(z80 *z, uint8_t port)
{
    (void)z;
    (void)port;
    return 0xFFu;
}

static void md_z80_port_out(z80 *z, uint8_t port, uint8_t value)
{
    (void)z;
    (void)port;
    (void)value;
}

static void md_z80_reset_cpu(md_t *m)
{
    z80_init(&m->z80);
    m->z80.read_byte = md_z80_read;
    m->z80.write_byte = md_z80_write;
    m->z80.port_in = md_z80_port_in;
    m->z80.port_out = md_z80_port_out;
    m->z80.userdata = m;
    m->z80_ts = 0;
}

static void md_z80_init(md_t *m)
{
    md_z80_reset_cpu(m);
    m->z80_reset = 1; /* power-up: the 68000 holds the Z80 in reset */
    m->z80_busreq = 0;
    m->z80_bank = 0;
    m->ym_na = 0;
    m->ym_nb = 0;
    m->ym_status = 0;
    m->ym_a_en = 0;
    m->ym_b_en = 0;
    m->ym_addr[0] = 0;
    m->ym_addr[1] = 0;
    md_ym_update_periods(m);
    m->ym_a_rem = m->ym_a_period;
    m->ym_b_rem = m->ym_b_period;
}

/* 3,579,545 Hz / (3420 master clocks per line / 15 master clocks per Z80
 * T-state) = 228 T-states per scanline. */
static void md_run_z80_line(md_t *m)
{
    uint32_t budget = 228u;
    uint64_t before;
    uint64_t used;

    if (m->z80_reset || m->z80_busreq) {
        md_ym_advance(m, budget);
        return;
    }
    m->z80_ts += budget;
    before = (uint64_t)m->z80.cyc;
    while ((uint64_t)m->z80.cyc < m->z80_ts) {
        uint64_t step_before = (uint64_t)m->z80.cyc;

        z80_step(&m->z80);
        md_ym_advance(m,
                      (uint32_t)((uint64_t)m->z80.cyc - step_before));
    }
    used = (uint64_t)m->z80.cyc - before;
    if (used < budget)
        md_ym_advance(m, (uint32_t)(budget - used));
}

static void md_z80_control_write(md_t *m, uint32_t a, uint16_t value)
{
    if (a == 0xA11100u) {
        m->z80_busreq = (uint8_t)((value & 0x100u) != 0u);
        return;
    }
    if (a == 0xA11200u) {
        if (value & 0x100u) {
            if (m->z80_reset) {
                m->z80_reset = 0;
                md_z80_reset_cpu(m);
            }
        } else {
            m->z80_reset = 1;
        }
    }
}
#endif /* MD_Z80 */

static uint16_t read16(md_t *m, uint32_t addr)
{
    uint32_t a = addr & 0xFFFFFFu;

    if (a < 0x200000u) {
        /* The word image holds the same value in one load; every opcode
         * fetch from the ROM comes through here. */
        if (!(a & 1u) && a + 1u < m->rom_bytes && m->rom_words)
            return m->rom_words[a >> 1];
        return rom_read16(m, a);
    }
    if (a >= 0xFF0000u) {
        /* Work RAM, tested early: the second most frequent target. */
#ifdef MD_PROFILE
        prof_ram_access(m, a & 0xFFFFu, 0);
#endif
        return (uint16_t)((uint16_t)m->ram[(a & 0xFFFFu) & ~1u] << 8 |
                          m->ram[(a & 0xFFFFu) | 1u]);
    }
    if (a >= 0x300000u && a < 0x320000u) {
        uint32_t w = (a - 0x300000u) >> 1;
#ifdef MD_PROFILE
        prof_m68k_dram(m, w, 0);
        deps_note_read(m, w, MD_DEPS_M68K,
                       (uint16_t)m68k_get_reg(NULL, M68K_REG_PC));
#endif
        return fb_read16(m, w);
    }
    if (a >= 0x390000u && a < 0x390800u)
        return 0; /* cell-arrange window; unused by the race */
    if (a >= 0xE00000u && a < 0xE10000u) {
#ifdef MD_PROFILE
        prof_ram_access(m, a & 0xFFFFu, 0);
#endif
        return (uint16_t)((uint16_t)m->ram[(a & 0xFFFFu) & ~1u] << 8 |
                          m->ram[(a & 0xFFFFu) | 1u]);
    }
#if defined(MD_Z80) || defined(MD_SND_HOOK)
    if (a >= 0xA04000u && a <= 0xA04003u) {
#ifdef MD_Z80
        return md_ym_status(m);
#else
        return m->sound_read_cb
            ? m->sound_read_cb(m->sound_read_ctx, a) : 0u;
#endif
    }
#endif
#ifdef MD_SND_HOOK
    if (a >= 0xA00000u && a < 0xA10000u) {
        uint8_t hi = m->sound_read_cb
            ? m->sound_read_cb(m->sound_read_ctx, a) : 0u;
        uint8_t lo = m->sound_read_cb
            ? m->sound_read_cb(m->sound_read_ctx, a + 1u) : 0u;

        return (uint16_t)((uint16_t)hi << 8 | lo);
    }
#endif
    if (a >= 0xA00000u && a < 0xA10000u) {
#ifdef MD_PROFILE
        prof_zram_access(m, 0);
#endif
        return (uint16_t)((uint16_t)m->zram[(a & 0x1FFFu) & ~1u] << 8 |
                          m->zram[(a & 0x1FFFu) | 1u]);
    }
    if (a >= 0xA10000u && a < 0xA10020u)
        return io_read16(m, a);
#ifdef MD_Z80
    if (a == 0xA11100u)
        return (uint16_t)(m->z80_busreq ? 0x0000u : 0x0001u);
    if (a == 0xA11200u)
        return (uint16_t)(m->z80_reset ? 0x0000u : 0x0100u);
#endif
#ifdef MD_SND_HOOK
    if (a == 0xA11100u || a == 0xA11101u ||
        a == 0xA11200u || a == 0xA11201u) {
        uint8_t v = m->sound_read_cb
            ? m->sound_read_cb(m->sound_read_ctx, a) : 0u;

        if (a == 0xA11100u)
            return (uint16_t)(v ? 0x0001u : 0x0000u);
        if (a == 0xA11200u)
            return (uint16_t)(v ? 0x0100u : 0x0000u);
        return 0u;
    }
#endif
    if (a == 0xA11100u || a == 0xA11200u)
        return 0; /* bus request/reset granted, reset line low */
    if (a >= 0xA15000u && a < 0xA15010u)
        return svp_dsp_m68k_read(&m->svp, a);
    if (a >= 0xC00000u && a < 0xC00010u) {
        if ((a & 0x0Cu) == 0x04u)
            return vdp_status(m);
        return 0;
    }
    log_unknown(m, a);
    return 0;
}

static uint8_t read8(md_t *m, uint32_t addr)
{
    uint32_t a = addr & 0xFFFFFFu;

    if (a < 0x200000u)
        return rom_read8(m, a);
    if (a >= 0x300000u && a < 0x320000u) {
        uint32_t w = (a - 0x300000u) >> 1;
        uint16_t v = fb_read16(m, w);
#ifdef MD_PROFILE
        prof_m68k_dram(m, w, 0);
        deps_note_read(m, w, MD_DEPS_M68K,
                       (uint16_t)m68k_get_reg(NULL, M68K_REG_PC));
#endif
        return (a & 1u) ? (uint8_t)(v & 0xFFu) : (uint8_t)(v >> 8);
    }
    if (a >= 0xE00000u && a < 0xE10000u) {
#ifdef MD_PROFILE
        prof_ram_access(m, a & 0xFFFFu, 0);
#endif
        return m->ram[a & 0xFFFFu];
    }
    if (a >= 0xFF0000u && a <= 0xFFFFFFu) {
#ifdef MD_PROFILE
        prof_ram_access(m, a & 0xFFFFu, 0);
#endif
        return m->ram[a & 0xFFFFu];
    }
#if defined(MD_Z80) || defined(MD_SND_HOOK)
    if (a >= 0xA04000u && a <= 0xA04003u) {
#ifdef MD_Z80
        return md_ym_status(m);
#else
        return m->sound_read_cb
            ? m->sound_read_cb(m->sound_read_ctx, a) : 0u;
#endif
    }
#endif
#ifdef MD_SND_HOOK
    if (a >= 0xA00000u && a < 0xA10000u)
        return m->sound_read_cb
            ? m->sound_read_cb(m->sound_read_ctx, a) : 0u;
#endif
    if (a >= 0xA00000u && a < 0xA10000u) {
#ifdef MD_PROFILE
        prof_zram_access(m, 0);
#endif
        return m->zram[a & 0x1FFFu];
    }
    if (a >= 0xA10000u && a < 0xA10020u)
        return io_read8(m, a);
#ifdef MD_Z80
    if (a == 0xA11100u)
        return (uint8_t)(m->z80_busreq ? 0u : 1u);
    if (a == 0xA11101u)
        return 0u;
    if (a == 0xA11200u)
        return (uint8_t)(m->z80_reset ? 0u : 1u);
    if (a == 0xA11201u)
        return (uint8_t)(m->z80_reset ? 0u : 1u);
#endif
#ifdef MD_SND_HOOK
    if (a == 0xA11100u || a == 0xA11101u ||
        a == 0xA11200u || a == 0xA11201u)
        return m->sound_read_cb
            ? m->sound_read_cb(m->sound_read_ctx, a) : 0u;
#endif
    if (a == 0xA11100u || a == 0xA11200u)
        return 0;
    if (a >= 0xA15000u && a < 0xA15010u) {
        uint16_t v = svp_dsp_m68k_read(&m->svp, a & ~1u);
        return (a & 1u) ? (uint8_t)(v & 0xFFu) : (uint8_t)(v >> 8);
    }
    if (a >= 0xC00000u && a < 0xC00010u) {
        if ((a & 0x0Cu) == 0x04u)
            return vdp_status(m);
        return 0;
    }
    log_unknown(m, a);
    return 0;
}

static uint32_t read32(md_t *m, uint32_t addr)
{
    return (uint32_t)read16(m, addr) << 16 | read16(m, addr + 2u);
}

static void write16(md_t *m, uint32_t addr, uint16_t value);

static void write8(md_t *m, uint32_t addr, uint8_t value)
{
    uint32_t a = addr & 0xFFFFFFu;

    if (a < 0x200000u)
        return; /* ROM is read-only */
    if (a >= 0x300000u && a < 0x320000u) {
        uint32_t w = (a - 0x300000u) >> 1;
        if (fb_in_virtual(m, w))
            fb_materialize(m);
#ifdef MD_PROFILE
        prof_m68k_dram(m, w, 1);
        deps_note_write_other(m, w);
#endif
        if (a & 1u)
            m->dram[w] = (uint16_t)((m->dram[w] & 0xFF00u) | value);
        else
            m->dram[w] = (uint16_t)((m->dram[w] & 0x00FFu) | ((uint16_t)value << 8));
        return;
    }
    if ((a >= 0xE00000u && a < 0xE10000u) ||
        (a >= 0xFF0000u && a <= 0xFFFFFFu)) {
#ifdef MD_PROFILE
        prof_ram_access(m, a & 0xFFFFu, 1);
#endif
        m->ram[a & 0xFFFFu] = value;
        return;
    }
#if defined(MD_Z80) || defined(MD_SND_HOOK)
    if (a >= 0xA04000u && a <= 0xA04003u) {
        md_sound_note(m, a, value);
#ifdef MD_Z80
        md_ym_write(m, (uint8_t)(a & 3u), value);
#endif
        return;
    }
#endif
    if (a >= 0xA00000u && a < 0xA10000u) {
#ifdef MD_PROFILE
        prof_zram_access(m, 1);
#endif
#if defined(MD_Z80) || defined(MD_SND_HOOK)
        md_sound_note(m, a, value);
#endif
        m->zram[a & 0x1FFFu] = value;
        return;
    }
    if (a >= 0xA10000u && a < 0xA10020u) {
        switch (a & 0x1Fu) {
        case 0x03u:
            pad_write(m, 0, value);
            return;
        case 0x05u:
            pad_write(m, 1, value);
            return;
        case 0x07u:
            pad_write(m, 2, value);
            return;
        case 0x09u:
            m->port1_dir = value;
            return;
        case 0x0Bu:
            m->port2_dir = value;
            return;
        case 0x0Du:
            m->port3_dir = value;
            return;
        default:
            return; /* version, serial control and Tx/Rx data */
        }
    }
#if defined(MD_Z80) || defined(MD_SND_HOOK)
    if (a == 0xA11100u || a == 0xA11101u) {
        md_sound_note(m, a, value);
#ifdef MD_Z80
        md_z80_control_write(m, 0xA11100u, (uint16_t)(value << 8));
#endif
    } else if (a == 0xA11200u || a == 0xA11201u) {
        md_sound_note(m, a, value);
#ifdef MD_Z80
        md_z80_control_write(m, 0xA11200u, (uint16_t)(value << 8));
#endif
    }
    if (a == 0xA11100u || a == 0xA11101u ||
        a == 0xA11200u || a == 0xA11201u)
        return;
#endif
    if (a == 0xA11100u || a == 0xA11200u || a == 0xA13000u)
        return; /* Z80 bus/reset and bank switch are granted at once */
    if (a >= 0xA15000u && a < 0xA15010u) {
        if ((a & 0x0Fu) == 0x06u) {
            /* 0xA15006 halts the DSP while the 68000 owns DRAM (svpdoc 3). */
            m->svp_paused = (value == 0x0Au);
            return;
        }
        svp_dsp_m68k_write(&m->svp, a & ~1u, (uint16_t)value);
        return;
    }
    if (a >= 0xC00000u && a < 0xC00010u) {
        if ((a & 0x0Cu) == 0x00u)
            return; /* VDP data port: picture is not drawn */
        if ((a & 0x0Cu) == 0x04u) {
            uint16_t w = (uint16_t)((uint16_t)value << 8 |
                                    (uint16_t)value); /* byte writes unsupported */
            (void)w;
        }
        return;
    }
#ifdef MD_Z80
    if (a == 0xC00011u) {
        m->ym_psg_writes++;
        return;
    }
#endif
    if (a >= 0xC00010u && a < 0xC00020u)
        return; /* PSG / YM2612 writes are silent */
    log_unknown(m, a);
}

static void write16(md_t *m, uint32_t addr, uint16_t value)
{
    uint32_t a = addr & 0xFFFFFFu;

    if (a < 0x200000u)
        return;
    if (a >= 0x300000u && a < 0x320000u) {
        uint32_t w = (a - 0x300000u) >> 1;
        if (fb_in_virtual(m, w))
            fb_materialize(m);
#ifdef MD_PROFILE
        prof_m68k_dram(m, w, 1);
        deps_note_write_other(m, w);
#endif
        m->dram[w] = value;
        /* A nonzero command word at DRAM word 0x7f04 starts one scene: 2 is
         * the race, 5/6/8 the title car and the attract mode's flyover and
         * replay, 1/7/9 pictures without polygons (docs/research/attract.md). */
        if (a == 0x30FE08u && value != 0u) {
            g_picture_cmd = (uint8_t)value;
            if (g_autoskip) {
                /* The skips follow the picture command.  The race (2) and
                 * the goal sequence (3) drop the rasterizer and the blitter;
                 * the title, the flyover and the replay (5, 6, 8) only the
                 * rasterizer; the 2D pictures need both. */
                uint32_t mask = (value == 2u || value == 3u)
                    ? (SVP_SKIP_RASTER | SVP_SKIP_BLIT)
                    : (value == 5u || value == 6u || value == 8u)
                    ? SVP_SKIP_RASTER : 0u;

                if (mask != m->svp_skip)
                    md_set_svp_skip(m, mask);
            }
            m->scenes++;
            svp_packets_begin(&m->packets);
        }
        return;
    }
    if ((a >= 0xE00000u && a < 0xE10000u) ||
        (a >= 0xFF0000u && a <= 0xFFFFFFu)) {
#ifdef MD_PROFILE
        prof_ram_access(m, a & 0xFFFFu, 1);
#endif
        m->ram[a & 0xFFFFu] = (uint8_t)(value >> 8);
        m->ram[(a & 0xFFFFu) | 1u] = (uint8_t)(value & 0xFFu);
        return;
    }
#if defined(MD_Z80) || defined(MD_SND_HOOK)
    if (a >= 0xA04000u && a <= 0xA04002u) {
        md_sound_note(m, a, (uint8_t)(value >> 8));
        md_sound_note(m, a + 1u, (uint8_t)(value & 0xFFu));
#ifdef MD_Z80
        md_ym_write(m, (uint8_t)(a & 3u), (uint8_t)(value >> 8));
        md_ym_write(m, (uint8_t)((a + 1u) & 3u), (uint8_t)(value & 0xFFu));
#endif
        return;
    }
#endif
    if (a >= 0xA00000u && a < 0xA10000u) {
#ifdef MD_PROFILE
        prof_zram_access(m, 1);
#endif
#if defined(MD_Z80) || defined(MD_SND_HOOK)
        md_sound_note(m, a, (uint8_t)(value >> 8));
        md_sound_note(m, a + 1u, (uint8_t)(value & 0xFFu));
#endif
        m->zram[(a & 0x1FFFu) & ~1u] = (uint8_t)(value >> 8);
        m->zram[(a & 0x1FFFu) | 1u] = (uint8_t)(value & 0xFFu);
        return;
    }
    if (a >= 0xA10000u && a < 0xA10020u) {
        write8(m, a, (uint8_t)(value >> 8));
        write8(m, a + 1u, (uint8_t)(value & 0xFFu));
        return;
    }
#if defined(MD_Z80) || defined(MD_SND_HOOK)
    if (a == 0xA11100u || a == 0xA11200u) {
        md_sound_note(m, a, (uint8_t)(value >> 8));
        md_sound_note(m, a + 1u, (uint8_t)(value & 0xFFu));
#ifdef MD_Z80
        md_z80_control_write(m, a, value);
#endif
        return;
    }
#endif
    if (a == 0xA11100u || a == 0xA11200u || a == 0xA13000u)
        return;
    if (a >= 0xA15000u && a < 0xA15010u) {
        if ((a & 0x0Fu) == 0x06u) {
            /* 0xA15006 halts the DSP while the 68000 owns DRAM (svpdoc 3). */
            m->svp_paused = (value == 0x0Au);
            return;
        }
        /* Port registers are 16 bits wide; XST is one word. */
        svp_dsp_m68k_write(&m->svp, a & ~1u, value);
        return;
    }
    if (a >= 0xC00000u && a < 0xC00010u) {
        if ((a & 0x0Cu) == 0x04u && (value & 0xC000u) == 0x8000u) {
            uint32_t reg = (value >> 8) & 0x1Fu;
            uint8_t data = (uint8_t)(value & 0xFFu);
            m->vdp_regs[reg] = data;
            if (reg == 0u) {
                m->hint_enabled = (uint8_t)((data & 0x10u) != 0);
            }
        }
        return;
    }
#ifdef MD_Z80
    if (a >= 0xC00010u && a < 0xC00020u) {
        write8(m, a, (uint8_t)(value >> 8));
        write8(m, a + 1u, (uint8_t)(value & 0xFFu));
        return;
    }
#endif
    if (a >= 0xC00010u && a < 0xC00020u)
        return;
    log_unknown(m, a);
}

static void write32(md_t *m, uint32_t addr, uint32_t value)
{
    write16(m, addr, (uint16_t)(value >> 16));
    write16(m, addr + 2u, (uint16_t)(value & 0xFFFFu));
}

/* ------------------------------------------------------------------ */
/* Musashi interrupt acknowledge                                      */
/* ------------------------------------------------------------------ */

static int md_int_ack(int level)
{
    if (level == 6)
        g_md->vint_pending = 0;
    else if (level == 4)
        g_md->hint_pending = 0;
    m68k_set_irq(0);
    return M68K_INT_ACK_AUTOVECTOR;
}

/* ------------------------------------------------------------------ */
/* Musashi memory callbacks                                           */
/* ------------------------------------------------------------------ */

#if defined(MD_PROFILE) || defined(M68K_PROFILE)
static uint32_t cb_time_begin(void)
{
#ifdef M68K_PROFILE
    if (g_md && g_md->clock_us)
        return g_md->clock_us(g_md->clock_ctx);
#endif
    return 0u;
}

/* One callback is classified by the address it reaches and, in the console
 * profile, timed with the system timer.  The exit timer read is inside the
 * measured interval; the entry read is not. */
static void cb_record(md_t *m, uint32_t addr, uint32_t t0)
{
    uint32_t a = addr & 0xFFFFFFu;
    unsigned kind;

    if (a < 0x200000u)
        kind = MD_CB_ROM;
    else if ((a >= 0xE00000u && a < 0xE10000u) ||
             (a >= 0xFF0000u && a <= 0xFFFFFFu))
        kind = MD_CB_WORK_RAM;
    else if (a >= 0x300000u && a < 0x320000u)
        kind = MD_CB_SVP_DRAM;
    else
        kind = MD_CB_IO;
#ifdef MD_PROFILE
    m->cb_count[kind]++;
#else
    m68k_prof_cb[kind]++;
#endif
#ifdef M68K_PROFILE
    if (t0 != 0u && m->clock_us) {
        uint32_t t1 = m->clock_us(m->clock_ctx);

        m68k_prof_cb_us += t1 - t0;
    }
#else
    (void)t0;
#endif
}
#endif

unsigned int m68k_read_memory_8(unsigned int address)
{
#if defined(MD_PROFILE) || defined(M68K_PROFILE)
    uint32_t t0 = cb_time_begin();
    unsigned int v = read8(g_md, address);

    cb_record(g_md, address, t0);
    return v;
#else
    return read8(g_md, address);
#endif
}

unsigned int m68k_read_memory_16(unsigned int address)
{
#if defined(MD_PROFILE) || defined(M68K_PROFILE)
    uint32_t t0 = cb_time_begin();
    unsigned int v = read16(g_md, address);

    cb_record(g_md, address, t0);
    return v;
#else
    return read16(g_md, address);
#endif
}

unsigned int m68k_read_memory_32(unsigned int address)
{
#if defined(MD_PROFILE) || defined(M68K_PROFILE)
    uint32_t t0 = cb_time_begin();
    unsigned int v = read32(g_md, address);

    cb_record(g_md, address, t0);
    return v;
#else
    return read32(g_md, address);
#endif
}

void m68k_write_memory_8(unsigned int address, unsigned int value)
{
#if defined(MD_PROFILE) || defined(M68K_PROFILE)
    uint32_t t0 = cb_time_begin();

    write8(g_md, address, (uint8_t)value);
    cb_record(g_md, address, t0);
#else
    write8(g_md, address, (uint8_t)value);
#endif
}

void m68k_write_memory_16(unsigned int address, unsigned int value)
{
#if defined(MD_PROFILE) || defined(M68K_PROFILE)
    uint32_t t0 = cb_time_begin();

    write16(g_md, address, (uint16_t)value);
    cb_record(g_md, address, t0);
#else
    write16(g_md, address, (uint16_t)value);
#endif
}

void m68k_write_memory_32(unsigned int address, unsigned int value)
{
#if defined(MD_PROFILE) || defined(M68K_PROFILE)
    uint32_t t0 = cb_time_begin();

    write32(g_md, address, (uint32_t)value);
    cb_record(g_md, address, t0);
#else
    write32(g_md, address, (uint32_t)value);
#endif
}

/* ------------------------------------------------------------------ */
/* public API                                                         */
/* ------------------------------------------------------------------ */

#ifndef MD_NO_STATIC_MEMORY
void md_init(md_t *m, const uint8_t *rom, uint32_t rom_bytes)
{
    uint32_t i;
    uint32_t words;

    if (rom_bytes > MD_ROM_MAX_BYTES)
        rom_bytes = MD_ROM_MAX_BYTES;
    words = rom_bytes / 2u;
    for (i = 0; i < words; i++)
        g_rom_words[i] = (uint16_t)((uint16_t)rom[2u * i] << 8 | rom[2u * i + 1u]);
    md_init_mem(m, rom, rom_bytes, g_rom_words, g_dram);
}
#endif

void md_init_mem(md_t *m, const uint8_t *rom, uint32_t rom_bytes,
                 const uint16_t *rom_words, uint16_t *dram)
{
    uint32_t words;

    memset(m, 0, sizeof(*m));
#ifdef M68K_PROFILE
    md_m68k_profile_init();
#endif
    m->rom = rom;
    m->rom_bytes = rom_bytes;
    if (m->rom_bytes > MD_ROM_MAX_BYTES)
        m->rom_bytes = MD_ROM_MAX_BYTES;
    words = m->rom_bytes / 2u;
    m->rom_words = rom_words;
    m->dram = dram;

    m->svp_bus.rom = m->rom_words;
    m->svp_bus.rom_words = words;
    m->svp_bus.dram = m->dram;
    m->svp_bus.on_dram_write = md_svp_write;
    m->svp_bus.ctx = m;
#ifdef MD_PROFILE
    m->svp_bus.on_dram_read = md_svp_read;
#endif

    svp_packets_reset(&m->packets);
    svp_dsp_reset(&m->svp, &m->svp_bus);
    /* svpdoc: the SVP entry point is ROM word 0x400 at power-up. */
    m->svp.pc = 0x400u;
    m->fastforward = 1u;
    svp_dsp_set_fastforward(&m->svp, 1);
    m->svp_batch = 1u; /* exact per-line behaviour unless asked otherwise */
    g_fbskip = 1u;
    g_fbskip_rom = fb_rom_ok(m->rom_words, words);
    g_fbskip_words = 0;
    g_fb_lo[0] = g_fb_hi[0] = g_fb_lo[1] = g_fb_hi[1] = 0;

#ifdef MD_Z80
    md_z80_init(m);
#endif

    g_md = m;
    m68k_init();
    m68k_set_cpu_type(M68K_CPU_TYPE_68000);
    m68k_set_int_ack_callback(md_int_ack);
    m68k_set_instr_hook_callback(md_instr_hook);
    m68k_set_irq(0);
    m68k_pulse_reset();
}

void md_set_clock(md_t *m, uint32_t (*clock_us)(void *ctx), void *ctx)
{
    m->clock_us = clock_us;
    m->clock_ctx = ctx;
}

void md_set_pad(md_t *m, uint8_t buttons)
{
    m->pad = buttons;
}

void md_set_svp_skip(md_t *m, uint32_t mask)
{
    md_fbskip_flush(m);
    m->svp_skip = mask;
    svp_dsp_set_skip(&m->svp, mask);
}

uint32_t md_picture_command(const md_t *m)
{
    (void)m;
    return g_picture_cmd;
}

void md_set_svp_autoskip(md_t *m, int on)
{
    (void)m;
    g_autoskip = on ? 1u : 0u;
}

void md_set_fbskip(md_t *m, int on)
{
    md_fbskip_flush(m);
    g_fbskip = on ? 1u : 0u;
}

uint32_t md_fbskip_words(const md_t *m)
{
    (void)m;
    return g_fbskip_words;
}

void md_fbskip_flush(const md_t *m)
{
    fb_materialize((md_t *)m);
}

void md_set_svp_batch(md_t *m, uint32_t lines)
{
    m->svp_batch = lines ? lines : 1u;
}

void md_set_fastforward(md_t *m, int on)
{
    m->fastforward = on ? 1u : 0u;
    svp_dsp_set_fastforward(&m->svp, on);
    if (!m->fastforward)
        g_ff68k_measuring = 0;
}

uint32_t md_ops_interpreted(const md_t *m)
{
    return svp_dsp_ops_interpreted(&m->svp);
}

uint32_t md_ops_skipped(const md_t *m)
{
    return svp_dsp_ops_skipped(&m->svp);
}

static void run_line(md_t *m, uint32_t line)
{
    uint32_t master = CYCLES_PER_LINE * (line + 1u);
    uint32_t cycles = (master + (MASTER_PER_CPU - 1u)) / MASTER_PER_CPU -
                      (CYCLES_PER_LINE * line + (MASTER_PER_CPU - 1u)) /
                          MASTER_PER_CPU;

    m->line = line;
    m->vblank = (uint8_t)(line >= 224u);
    if (line == 224u)
        m->vint_pending = 1; /* vertical blank, held until acknowledged */
#ifdef MD_Z80
    /* 64 lines before the blank, as zsnd.c's ZSND_INT_LINE (see there). */
    if (line == 160u && !m->z80_reset)
        z80_gen_int(&m->z80, 0xFFu);
#endif
    m->hint_pending = (m->hint_enabled &&
                       (line % HINT_PERIOD) == (HINT_PERIOD - 1u)) ? 1u : 0u;
    if (m->vint_pending)
        m68k_set_irq(6);
    else if (m->hint_pending)
        m68k_set_irq(4); /* horizontal interrupt at the calibrated cadence */
    else
        m68k_set_irq(0);

    m->cpu_cycles += cycles;
    uint32_t t0 = m->clock_us ? m->clock_us(m->clock_ctx) : 0u;
#if CPU_DELAY > 0
    if (cycles && m->frames >= CPU_DELAY)
#else
    if (cycles)
#endif
    {
#ifdef MD_PROFILE
        if (g_prof_active) {
            g_prof_have_pc = 0;
            g_prof_last_cycles = 0;
        }
#endif
        g_ff68k_call_id++;
#ifdef XIP_PROFILE
        xip_phase_enter(XIP_PHASE_M68K);
#endif
#ifdef MD_SPLITPROF
        {
            uint32_t c0 = MD_CYCCNT;

            m68k_execute((int)cycles);
            md_split_exec_cyc += MD_CYCCNT - c0;
        }
#else
        m68k_execute((int)cycles);
#endif
#ifdef XIP_PROFILE
        xip_phase_exit(XIP_PHASE_M68K);
#endif
#ifdef MD_PROFILE
        if (g_prof_active) {
            uint64_t used = (uint64_t)(unsigned)m68k_cycles_run();

            if (g_prof_have_pc && used > g_prof_last_cycles)
                prof_cycles(g_prof_last_pc, used - g_prof_last_cycles);
            g_prof_cpu += used;
        }
#endif
    }
#ifdef MD_SND_HOOK
    if (m->sound_line_cb)
        m->sound_line_cb(m->sound_line_ctx, (uint16_t)line);
#endif
#ifdef MD_Z80
    md_run_z80_line(m);
#endif
    uint32_t t1 = m->clock_us ? m->clock_us(m->clock_ctx) : 0u;

    /* Task 76: the per-line budget accumulates and the interpreter runs every
     * svp_batch lines.  The frame's last line always spends what is left, so
     * no budget crosses a frame.  A paused line adds nothing (as before); the
     * flush still runs the budget owed from earlier unpaused lines. */
    if (!m->svp_paused)
        m->svp_pending += SVP_OPS_PER_LINE;
    m->svp_batch_lines++;
    uint8_t svp_run = (uint8_t)(m->svp_batch_lines >= m->svp_batch);
    if (line == (FRAME_START + 261u) % 262u)
        svp_run = 1; /* last line md_run_frame() runs */

#ifdef XIP_PROFILE
    xip_phase_enter(XIP_PHASE_SVP);
#endif
    if (svp_run) {
        if (m->svp_pending)
            svp_dsp_run(&m->svp, m->svp_pending);
        m->svp_pending = 0;
        m->svp_batch_lines = 0;
    }
#ifdef MD_PROFILE
    if (m->svp_paused && g_prof_active)
        g_prof_paused++;
#endif
#ifdef XIP_PROFILE
    xip_phase_exit(XIP_PHASE_SVP);
#endif
    if (m->clock_us) {
        uint32_t t2 = m->clock_us(m->clock_ctx);
        m->m68k_us += t1 - t0;
        m->svp_us += t2 - t1;
    }
}

void md_run_frame(md_t *m)
{
    uint32_t i;

    for (i = 0; i < 262u; i++)
        run_line(m, (i + FRAME_START) % 262u);
    m->frames++;
}

uint8_t md_ram8(const md_t *m, uint32_t addr)
{
    return m->ram[addr & 0xFFFFu];
}

uint32_t md_scenes(const md_t *m)
{
    return m->scenes;
}

uint32_t md_scene_count(const md_t *m)
{
    return m->scenes_done;
}

uint32_t md_last_scene(const md_t *m, md_poly_t *out, uint32_t max)
{
    return svp_packets_last(&m->packets, out, max);
}

void md_end_scene(md_t *m)
{
    md_complete_scene(m);
}

/* Drop an unfinished scene (e.g. a boot/menu scene when the race starts). */
void md_discard_scene(md_t *m)
{
    svp_packets_reset(&m->packets);
}
