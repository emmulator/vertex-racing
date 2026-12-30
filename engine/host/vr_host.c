/*
 * vr_host.c - run Virtua Racing from the user's ROM on the PC.
 *
 * The input schedule is tools/svp/race.py's, reimplemented here:
 * 700 idle frames, ten START presses (55 idle + 5 START), 400 idle, 120 with
 * B held, then 600 race frames with B held and the same LEFT/RIGHT pattern.
 * Work RAM after every race frame goes to --ram FILE (600 x 65536 bytes);
 * --boot-ram FILE saves it after each of the 1,820 boot frames instead.
 *
 * The SVP runs the full interpreter unless --skip is given.  For the skip
 * timing measurement, --log-skipped FILE (full run) writes one little-endian
 * u32 per would-be skip: the ops the skipped segment took.  --charge FILE
 * (with --skip) reads those u32s and stalls that many ops at each firing, so
 * each dropped segment takes the full run's time.
 *
 * --save-state FILE writes the machine at race frame 0 (before any race
 * frame); --load-state FILE skips the 1,820-frame boot and starts the race
 * from such a file.  --manual holds pad A with the seventh START press, as
 * vr_lib does, to select the manual gearbox.
 *
 * The cart's race-start files (vertex-racing/RA*.STA and .SND) for choices
 * the cart has not yet made itself: --grid --save-state X.STA --save-sound
 * X.SND with --svp-batch 32 (the console build's) and --level 0|1|2 (easy,
 * normal, hard), or --free-run 0-3 (Free Run's laps index) with
 * --boot-autoskip; --course and --manual as usual.  These two follow the
 * cart's autostart_frame() frame by frame.  Checked 2026-12-12 against the
 * console's own files: RACEAE/RAC2AE (no --boot-autoskip) and RACEAF0,
 * RACEMF0, RAC3AF0 (with it) byte-identical; the .SND's FM state never is,
 * because the console's FM runs in real time.
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "md.h"
#ifdef MD_SND_HOOK
#include "snd/zsnd.h"
#include "fm.h"
#endif
#ifdef MD_PROFILE
#include "m68kops.h"
#endif
#ifdef SVP_XLAT
#include "svp_xlat.h"
#endif

#define RAM_BYTES 65536u

static md_t g_md;
static FILE *g_log_file;
static FILE *g_charge_file;
static FILE *g_profile_file;
#ifdef MD_PROFILE
static FILE *g_svp_write_file; /* task 72: --svp-writes */
#endif
#ifdef MD_Z80
static int g_ym_log_error; /* --ym-log write failed */
static int g_cmd_log_error; /* --z80-cmd-log write failed */
#endif
#ifdef MD_SND_HOOK
static zsnd_t g_zsnd;
static fm_t g_fm;
static uint16_t g_snd_frame;
static uint16_t g_snd_line;    /* line of the write being applied */
static FILE *g_snd_ym_file;
static int g_snd_ym_error;
static int g_snd_render;       /* --save-sound: advance fm while booting */
static uint32_t g_snd_spf;     /* samples in the frame being run */
static uint32_t g_snd_acc;
#define SND_WR_MAX 512u
typedef struct {
    uint16_t sample;
    uint8_t part, reg, data;
} snd_wr_t;
static snd_wr_t g_snd_wr[SND_WR_MAX];
static uint32_t g_snd_nwr;
static int16_t g_snd_buf[536];
static void sound_frame_begin(void);
static void sound_frame_end(void);
static int write_sound_file(const char *path, const uint8_t *sta, uint32_t n);
static int read_sound_file(const char *path, const uint8_t *sta, uint32_t n);
#endif
static uint32_t g_skip_events;
static uint32_t g_charge_events;
static uint32_t g_charged_ops;
static int g_log_error;
static int g_charge_short;
static uint64_t g_svp_ops_total;

#ifdef MD_PROFILE
/* Task 48 histogram, written only when --pc-hist is given. */
static svp_pc_hist_t g_pc_hist;

/* Task 51: 68000 instruction histogram by Musashi handler.  The handler
 * addresses are static functions in m68kops.c, so the names come from nm on
 * this executable (it is built without PIE, so the addresses match). */
#define MD_HIST_MAX_HANDLERS 512
#define MD_HIST_HASH 2048
typedef struct {
    const void *addr;
    char name[64];
    uint64_t count;
} md_hist_handler_t;
typedef struct {
    uintptr_t addr;
    char name[64];
} md_hist_sym_t;

static md_hist_handler_t g_hist_handlers[MD_HIST_MAX_HANDLERS];
static uint32_t g_hist_nhandlers;
static int g_hist_slot[MD_HIST_HASH];
static uint64_t g_hist_total;
static uint32_t g_hist_peak_polygons;
static uint32_t g_hist_scene_done;
static md_hist_sym_t *g_hist_syms;
static size_t g_hist_nsyms;

/* Task 62: per-frame instructions, cycles and memory callbacks by kind for
 * the 600 race frames. */
#define MD_HIST_FRAMES 600u
static uint64_t g_hist_frame_instr[MD_HIST_FRAMES];
static uint64_t g_hist_frame_cycles[MD_HIST_FRAMES];
static uint32_t g_hist_frame_cb[MD_HIST_FRAMES][MD_CB_KINDS];
static uint32_t g_hist_cb_total[MD_CB_KINDS];
static uint64_t g_hist_last_instr;
static uint32_t g_hist_last_cb[MD_CB_KINDS];
static uint32_t g_hist_frames;

static unsigned hist_hash(const void *p)
{
    return (unsigned)((((uintptr_t)p) >> 4) % MD_HIST_HASH);
}

static md_hist_handler_t *hist_find(const void *addr)
{
    unsigned h = hist_hash(addr);

    while (g_hist_slot[h] != 0) {
        md_hist_handler_t *e = &g_hist_handlers[g_hist_slot[h] - 1];

        if (e->addr == addr)
            return e;
        h = (h + 1u) % MD_HIST_HASH;
    }
    return NULL;
}

static md_hist_handler_t *hist_new(const void *addr)
{
    unsigned h;

    if (g_hist_nhandlers >= MD_HIST_MAX_HANDLERS)
        return NULL;
    h = hist_hash(addr);
    while (g_hist_slot[h] != 0)
        h = (h + 1u) % MD_HIST_HASH;
    g_hist_slot[h] = (int)(g_hist_nhandlers + 1u);
    memset(&g_hist_handlers[g_hist_nhandlers], 0,
           sizeof(g_hist_handlers[0]));
    g_hist_handlers[g_hist_nhandlers].addr = addr;
    return &g_hist_handlers[g_hist_nhandlers++];
}

static void hist_copy_name(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);

    if (n >= cap)
        n = cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static int hist_load_symbols(void)
{
    FILE *p;
    char line[512];
    char exe[4096];
    char cmd[4200];
    ssize_t n;
    size_t cap = 0;

    n = readlink("/proc/self/exe", exe, sizeof(exe) - 1u);
    if (n <= 0)
        return -1;
    exe[n] = '\0';
    snprintf(cmd, sizeof(cmd), "nm -S --defined-only '%s' 2>/dev/null", exe);
    p = popen(cmd, "r");
    if (!p)
        return -1;
    while (fgets(line, sizeof(line), p)) {
        unsigned long long addr, size;
        char type, name[256];

        if (sscanf(line, "%llx %llx %c %255s", &addr, &size, &type,
                   name) != 4)
            continue;
        if (strncmp(name, "m68k_op_", 8) != 0)
            continue;
        if (g_hist_nsyms == cap) {
            md_hist_sym_t *n;

            cap = cap ? cap * 2u : 1024u;
            n = realloc(g_hist_syms, cap * sizeof(*n));
            if (!n) {
                pclose(p);
                return -1;
            }
            g_hist_syms = n;
        }
        g_hist_syms[g_hist_nsyms].addr = (uintptr_t)addr;
        hist_copy_name(g_hist_syms[g_hist_nsyms].name,
                       sizeof(g_hist_syms[g_hist_nsyms].name), name);
        g_hist_nsyms++;
    }
    return pclose(p) == 0 ? 0 : -1;
}

static const char *hist_symbol_name(const void *addr)
{
    size_t i;

    for (i = 0; i < g_hist_nsyms; i++)
        if (g_hist_syms[i].addr == (uintptr_t)addr)
            return g_hist_syms[i].name;
    return NULL;
}

/* Side-effect-free fetch of the instruction word at the hook's PC. */
static uint16_t hist_fetch16(const md_t *m, uint32_t pc)
{
    uint32_t a = pc & 0xFFFFFFu;

    if (a < m->rom_bytes)
        return m->rom_words[a >> 1];
    if ((a >= 0xE00000u && a < 0xE10000u) ||
        (a >= 0xFF0000u && a <= 0xFFFFFFu))
        return (uint16_t)((uint16_t)m->ram[(a & 0xFFFFu) & ~1u] << 8 |
                          m->ram[(a & 0xFFFFu) | 1u]);
    if (a >= 0x300000u && a < 0x320000u)
        return m->dram[(a - 0x300000u) >> 1];
    return 0;
}

static void hist_instr(void *ctx, uint32_t pc)
{
    void (*handler)(void);
    md_hist_handler_t *e;
    uint16_t op;

    (void)ctx;
    op = hist_fetch16(&g_md, pc);
    handler = m68ki_instruction_jump_table[op];
    e = hist_find((const void *)handler);
    if (!e) {
        const char *name = hist_symbol_name((const void *)handler);

        e = hist_new((const void *)handler);
        if (!e)
            return;
        if (name)
            hist_copy_name(e->name, sizeof(e->name), name);
        else
            snprintf(e->name, sizeof(e->name), "0x%llx",
                     (unsigned long long)(uintptr_t)handler);
    }
    e->count++;
    g_hist_total++;
}

static void hist_reset(void)
{
    memset(g_hist_slot, 0, sizeof(g_hist_slot));
    g_hist_nhandlers = 0;
    g_hist_total = 0;
    g_hist_peak_polygons = 0;
    memset(g_hist_frame_instr, 0, sizeof(g_hist_frame_instr));
    memset(g_hist_frame_cycles, 0, sizeof(g_hist_frame_cycles));
    memset(g_hist_frame_cb, 0, sizeof(g_hist_frame_cb));
    memset(g_hist_cb_total, 0, sizeof(g_hist_cb_total));
    memset(g_hist_last_cb, 0, sizeof(g_hist_last_cb));
    memset(g_md.cb_count, 0, sizeof(g_md.cb_count));
    g_hist_last_instr = 0;
    g_hist_frames = 0;
    if (!g_hist_syms)
        (void)hist_load_symbols();
}

static int hist_name_cmp(const void *a, const void *b)
{
    const md_hist_handler_t *x = *(const md_hist_handler_t *const *)a;
    const md_hist_handler_t *y = *(const md_hist_handler_t *const *)b;

    return strcmp(x->name, y->name);
}

/* One JSON object: handler counts, work-RAM page traffic, Z80 traffic, the
 * largest completed scene's polygon count, and task 62's per-frame
 * instructions, cycles and memory callbacks by kind. */
static int write_m68k_hist(FILE *f, const md_t *m)
{
    const md_hist_handler_t *order[MD_HIST_MAX_HANDLERS];
    uint32_t i;

    for (i = 0; i < g_hist_nhandlers; i++)
        order[i] = &g_hist_handlers[i];
    qsort(order, g_hist_nhandlers, sizeof(order[0]), hist_name_cmp);
    fprintf(f, "{\"m68k_instructions\": %llu, \"handlers\": {",
            (unsigned long long)g_hist_total);
    for (i = 0; i < g_hist_nhandlers; i++)
        fprintf(f, "%s\"%s\": %llu", i ? ", " : "",
                order[i]->name, (unsigned long long)order[i]->count);
    fprintf(f, "}, \"work_ram\": {\"page_bytes\": 1024, \"pages\": [");
    for (i = 0; i < MD_RAM_PAGES; i++)
        fprintf(f, "%s[%u, %u]", i ? ", " : "",
                (unsigned)m->prof_ram_r[i], (unsigned)m->prof_ram_w[i]);
    fprintf(f, "]}, \"z80_ram\": {\"read\": %u, \"write\": %u}, "
            "\"peak_polygons\": %u, \"m68k_per_frame\": {\"instructions\": [",
            (unsigned)m->prof_zram_r, (unsigned)m->prof_zram_w,
            (unsigned)g_hist_peak_polygons);
    for (i = 0; i < g_hist_frames; i++)
        fprintf(f, "%s%llu", i ? ", " : "",
                (unsigned long long)g_hist_frame_instr[i]);
    fprintf(f, "], \"cycles\": [");
    for (i = 0; i < g_hist_frames; i++)
        fprintf(f, "%s%llu", i ? ", " : "",
                (unsigned long long)g_hist_frame_cycles[i]);
    fprintf(f, "], \"callbacks\": {\"rom\": [");
    for (i = 0; i < g_hist_frames; i++)
        fprintf(f, "%s%u", i ? ", " : "",
                (unsigned)g_hist_frame_cb[i][MD_CB_ROM]);
    fprintf(f, "], \"work_ram\": [");
    for (i = 0; i < g_hist_frames; i++)
        fprintf(f, "%s%u", i ? ", " : "",
                (unsigned)g_hist_frame_cb[i][MD_CB_WORK_RAM]);
    fprintf(f, "], \"svp_dram\": [");
    for (i = 0; i < g_hist_frames; i++)
        fprintf(f, "%s%u", i ? ", " : "",
                (unsigned)g_hist_frame_cb[i][MD_CB_SVP_DRAM]);
    fprintf(f, "], \"io\": [");
    for (i = 0; i < g_hist_frames; i++)
        fprintf(f, "%s%u", i ? ", " : "",
                (unsigned)g_hist_frame_cb[i][MD_CB_IO]);
    fprintf(f, "]}}, \"m68k_callbacks\": {\"rom\": %u, \"work_ram\": %u, "
            "\"svp_dram\": %u, \"io\": %u}}\n",
            (unsigned)g_hist_cb_total[MD_CB_ROM],
            (unsigned)g_hist_cb_total[MD_CB_WORK_RAM],
            (unsigned)g_hist_cb_total[MD_CB_SVP_DRAM],
            (unsigned)g_hist_cb_total[MD_CB_IO]);
    return ferror(f) ? -1 : 0;
}

/* Names of the 68000 wait loops, in the order of md.c's g_prof_loop. */
static const char *const g_wait_name[MD_PROFILE_WAIT_LOOPS] = {
    "vblank_d864", "vblank_d865", "loop2", "loop3"
};

static int write_profile(FILE *f, unsigned frame, uint32_t started,
                         uint32_t done, const md_frame_profile_t *p)
{
    unsigned i;

    fprintf(f, "{\"frame\": %u, \"scenes_started\": %u, "
            "\"scenes_done\": %u, \"svp_ops\": %u, \"svp_ops_by\": "
            "{\"idle\": %u, \"geometry\": %u, \"raster\": %u, "
            "\"blit\": %u, \"other\": %u}, \"svp_paused_lines\": %u, "
            "\"m68k_cycles\": %llu, \"m68k_top\": [",
            frame, (unsigned)started, (unsigned)done,
            (unsigned)p->svp_ops, (unsigned)p->svp_by[0],
            (unsigned)p->svp_by[1], (unsigned)p->svp_by[2],
            (unsigned)p->svp_by[3], (unsigned)p->svp_by[4],
            (unsigned)p->svp_paused_lines,
            (unsigned long long)p->m68k_cycles);
    for (i = 0; i < p->m68k_top_n; i++)
        fprintf(f, "%s[%u, %llu]", i ? ", " : "",
                (unsigned)p->m68k_top_pc[i],
                (unsigned long long)p->m68k_top_cycles[i]);
    fprintf(f, "], \"m68k_wait\": {");
    for (i = 0; i < MD_PROFILE_WAIT_LOOPS; i++)
        fprintf(f, "%s\"%s\": %llu", i ? ", " : "", g_wait_name[i],
                (unsigned long long)p->m68k_wait[i]);
    fprintf(f, "}}\n");
    return ferror(f) ? -1 : 0;
}

/* Task 41: one JSON object with the four page counts of every 1-KB page. */
static int write_dram_profile(FILE *f, const md_dram_profile_t *d)
{
    unsigned i;

    fprintf(f, "{\"page_words\": %u, \"pages\": [", MD_DRAM_PAGE_WORDS);
    for (i = 0; i < MD_DRAM_PAGES; i++) {
        fprintf(f, "%s{\"page\": %u, \"svp_r\": %u, \"svp_w\": %u, "
                   "\"m68k_r\": %u, \"m68k_w\": %u}",
                i ? ", " : "", i,
                (unsigned)d->svp_r[i], (unsigned)d->svp_w[i],
                (unsigned)d->m68k_r[i], (unsigned)d->m68k_w[i]);
    }
    fprintf(f, "]}\n");
    return ferror(f) ? -1 : 0;
}

/* Task 42: one JSON line per DRAM word whose last writer was the rasterizer
 * or blitter and which a non-raster/blit reader read. */
static int write_deps(FILE *f, const md_deps_word_t *w, uint32_t n)
{
    uint32_t i;

    for (i = 0; i < n; i++) {
        const md_deps_word_t *e = &w[i];
        const char *writer = e->writer == MD_DEPS_RASTER ? "raster" : "blit";

        if (e->reader == MD_DEPS_M68K)
            fprintf(f, "{\"addr\": %u, \"writer\": \"%s\", "
                       "\"reader\": \"m68k\", \"reader_pc\": %u, "
                       "\"reads\": %u, \"first_frame\": %u}\n",
                    (unsigned)e->addr, writer, (unsigned)e->reader_pc,
                    (unsigned)e->reads, (unsigned)e->first_frame);
        else
            fprintf(f, "{\"addr\": %u, \"writer\": \"%s\", "
                       "\"reader\": \"0x%04x\", \"reader_pc\": %u, "
                       "\"reads\": %u, \"first_frame\": %u}\n",
                    (unsigned)e->addr, writer, (unsigned)e->reader,
                    (unsigned)e->reader_pc, (unsigned)e->reads,
                    (unsigned)e->first_frame);
    }
    return ferror(f) ? -1 : 0;
}

#ifdef MD_PROFILE
/* Task 67: the H -> fill-word map and the train/test match fractions. */
static int write_colour_json(FILE *f, const md_colour_result_t *r)
{
    uint32_t i;

    fprintf(f, "{\n");
    fprintf(f, "  \"records\": %u,\n", (unsigned)r->records);
    fprintf(f, "  \"records_filled\": %u,\n", (unsigned)r->records_filled);
    fprintf(f, "  \"distinct_headers\": %u,\n",
            (unsigned)r->distinct_headers);
    fprintf(f, "  \"distinct_fill_words\": %u,\n",
            (unsigned)r->distinct_fill_words);
    fprintf(f, "  \"header_fill_match_train\": %.4f,\n",
            r->header_fill_match_train);
    fprintf(f, "  \"header_fill_match_test\": %.4f,\n",
            r->header_fill_match_test);
    fprintf(f, "  \"header_present\": %.4f,\n", r->header_present);
    fprintf(f, "  \"map\": {");
    for (i = 0; i < r->map_n; i++) {
        fprintf(f, "%s\"%04x\": \"%04x\"", i ? ", " : "",
                (unsigned)r->map_h[i], (unsigned)r->map_fill[i]);
    }
    fprintf(f, "}\n}\n");
    return ferror(f) ? -1 : 0;
}
#endif

/* Task 48: every interpreted SVP op by PC, grouped by the loaded overlay
 * header for IRAM (< 0x400) and "rom" for resident code, plus the IRAM code
 * writes.  Keys and PCs are sorted; addresses in code_writes are hex. */
static int write_pc_hist(FILE *f, const svp_pc_hist_t *h)
{
    unsigned order[SVP_PC_HIST_KEYS];
    unsigned i, j, nkeys = h->nkeys;
    int first = 1;
    int rom_any = 0;

    if (nkeys > SVP_PC_HIST_KEYS)
        nkeys = SVP_PC_HIST_KEYS;
    for (i = 0; i < nkeys; i++)
        order[i] = i;
    for (i = 0; i < nkeys; i++) {
        for (j = i + 1u; j < nkeys; j++) {
            if (h->key[order[j]].header < h->key[order[i]].header) {
                unsigned t = order[i];

                order[i] = order[j];
                order[j] = t;
            }
        }
    }
    fprintf(f, "{\"ops_total\": %u, \"by\": {", (unsigned)h->ops_total);
    for (i = 0; i < nkeys; i++) {
        const svp_pc_hist_key_t *k = &h->key[order[i]];
        int first_pc = 1;

        if (!first)
            fprintf(f, ", ");
        first = 0;
        fprintf(f, "\"%04x\": {", (unsigned)k->header);
        for (j = 0; j < SVP_PC_HIST_IRAM_WORDS; j++) {
            if (!k->ops[j])
                continue;
            fprintf(f, "%s\"%04x\": %u", first_pc ? "" : ", ",
                    (unsigned)j, (unsigned)k->ops[j]);
            first_pc = 0;
        }
        fprintf(f, "}");
    }
    for (j = 0; j < SVP_PC_HIST_ROM_WORDS; j++) {
        if (h->rom_ops[j]) {
            rom_any = 1;
            break;
        }
    }
    if (rom_any) {
        int first_pc = 1;

        if (!first)
            fprintf(f, ", ");
        fprintf(f, "\"rom\": {");
        for (j = 0; j < SVP_PC_HIST_ROM_WORDS; j++) {
            if (!h->rom_ops[j])
                continue;
            fprintf(f, "%s\"%04x\": %u", first_pc ? "" : ", ",
                    (unsigned)j, (unsigned)h->rom_ops[j]);
            first_pc = 0;
        }
        fprintf(f, "}");
    }
    fprintf(f, "}, \"code_writes\": [");
    for (i = 0; i < h->ncode_writes; i++) {
        const svp_code_write_t *w = &h->code_writes[i];

        fprintf(f, "%s[\"%04x\", \"%04x\", \"%04x\", %u]",
                i ? ", " : "", (unsigned)w->header, (unsigned)w->pc,
                (unsigned)w->addr, (unsigned)w->count);
    }
    fprintf(f, "]");
    if (h->code_writes_dropped)
        fprintf(f, ", \"code_writes_dropped\": %u",
                (unsigned)h->code_writes_dropped);
    fprintf(f, ", \"indirect\": [");
    for (i = 0; i < h->nindirect; i++) {
        const svp_indirect_t *e = &h->indirect[i];

        fprintf(f, "%s[", i ? ", " : "");
        if (e->header == 0xffffu)
            fprintf(f, "\"rom\"");
        else
            fprintf(f, "\"%04x\"", (unsigned)e->header);
        fprintf(f, ", \"%04x\", \"%04x\", %u]",
                (unsigned)e->site, (unsigned)e->target,
                (unsigned)e->count);
    }
    fprintf(f, "]");
    if (h->indirect_dropped)
        fprintf(f, ", \"indirect_dropped\": %u",
                (unsigned)h->indirect_dropped);
    fprintf(f, "}\n");
    return ferror(f) ? -1 : 0;
}
#endif

static int load_rom(const char *path, uint8_t **out, uint32_t *out_bytes)
{
    FILE *f = fopen(path, "rb");
    long size;
    uint8_t *buf;

    *out = NULL;
    *out_bytes = 0;
    if (!f) {
        fprintf(stderr, "vr_host: cannot open %s: %s\n", path, strerror(errno));
        return -1;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) <= 0 ||
        (size & 1) != 0 || (unsigned long)size > MD_ROM_MAX_BYTES) {
        fprintf(stderr, "vr_host: %s is not a usable ROM image\n", path);
        fclose(f);
        return -1;
    }
    rewind(f);
    buf = malloc((size_t)size);
    if (!buf) {
        fclose(f);
        return -1;
    }
    if (fread(buf, 1, (size_t)size, f) != (size_t)size) {
        free(buf);
        fclose(f);
        return -1;
    }
    fclose(f);
    *out = buf;
    *out_bytes = (uint32_t)size;
    return 0;
}

static int write_ram(FILE *f, const md_t *m)
{
    if (f && fwrite(m->ram, 1, RAM_BYTES, f) != RAM_BYTES) {
        fprintf(stderr, "vr_host: RAM write failed\n");
        return -1;
    }
    return 0;
}

/* Race-start state files (engine/genesis/md_state.c).  The optional sound
 * file (task 103) is written right after the .STA, from the same bytes. */
static int write_state(const char *path, const md_t *m, const char *sound_path)
{
    uint32_t n = md_state_size();
    uint8_t *buf = malloc(n);
    FILE *f;

    if (!buf)
        return -1;
    md_save_state(m, buf);
    f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "vr_host: cannot write %s: %s\n", path,
                strerror(errno));
        free(buf);
        return -1;
    }
    if (fwrite(buf, 1, n, f) != n || fclose(f) != 0) {
        fprintf(stderr, "vr_host: state write failed: %s\n", path);
        free(buf);
        return -1;
    }
    if (sound_path) {
#ifdef MD_SND_HOOK
        if (write_sound_file(sound_path, buf, n) != 0) {
            free(buf);
            return -1;
        }
#endif
    }
    free(buf);
    return 0;
}

static int read_state(const char *path, md_t *m, const char *sound_path)
{
    uint32_t n = md_state_size();
    uint8_t *buf = malloc(n);
    FILE *f;
    long size;
    int rc;

    if (!buf)
        return -1;
    f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "vr_host: cannot read %s: %s\n", path,
                strerror(errno));
        free(buf);
        return -1;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) < 0 ||
        (unsigned long)size != n) {
        fprintf(stderr, "vr_host: %s is not a version 2 state file\n", path);
        fclose(f);
        free(buf);
        return -1;
    }
    rewind(f);
    if (fread(buf, 1, n, f) != n) {
        fprintf(stderr, "vr_host: state read failed: %s\n", path);
        fclose(f);
        free(buf);
        return -1;
    }
    fclose(f);
    rc = md_load_state(m, buf, n);
    if (rc == 0 && sound_path) {
#ifdef MD_SND_HOOK
        (void)read_sound_file(sound_path, buf, n);
#endif
    }
    free(buf);
    return rc;
}

/* Run a schedule step; with a boot capture file, save RAM after each frame. */
/* The game's menu/boot state machine runs a few frames ahead of GPGX in this
 * model; --pad-delay 4 delays what the pad port reports by four frames and
 * aligns the race clock and steering with the recording (speed exact, time
 * 1.000, position 0.990).  This is an input-latency calibration, not a pad
 * hardware detail; the default is 0 because the delay only aligns the PC run
 * with the GPGX recording. */
#define PAD_DELAY_MAX 255u

static unsigned g_pad_delay; /* frames of input latency */
static uint8_t g_pad_hist[PAD_DELAY_MAX + 1u];
static unsigned g_pad_pos;

static int run(md_t *m, int frames, uint8_t pad, FILE *boot_file)
{
    unsigned span = g_pad_delay + 1u;
    int i;

    for (i = 0; i < frames; i++) {
        g_pad_hist[g_pad_pos] = pad;
        g_pad_pos = (g_pad_pos + 1u) % span;
        md_set_pad(m, g_pad_hist[g_pad_pos]);
#ifdef MD_SND_HOOK
        sound_frame_begin();
#endif
        md_run_frame(m);
#ifdef MD_SND_HOOK
        sound_frame_end();
#endif
        if (boot_file && write_ram(boot_file, m) != 0)
            return -1;
    }
    return 0;
}

static uint8_t race_pad(int k)
{
    uint8_t pad = MD_B;

    if ((k / 150) % 4 == 1)
        pad |= MD_LEFT;
    else if ((k / 150) % 4 == 3)
        pad |= MD_RIGHT;
    /* VR_VIEW_TAPS=N: N presses of C (the next view) early in the race, for
     * recording the other camera views. */
    {
        static int taps = -1;

        if (taps < 0)
            taps = getenv("VR_VIEW_TAPS") ? atoi(getenv("VR_VIEW_TAPS")) : 0;
        if (k >= 20 && (k - 20) / 30 < taps && (k - 20) % 30 < 8)
            pad |= MD_C;
    }
    return pad;
}

/* The START press on the course-select screen in this schedule (vr_lib). */
#define MANUAL_START_INDEX 6u
/* --course: RIGHT presses in that screen's idle, from this frame of it. */
#define COURSE_PULSE_AT 40
#define COURSE_PULSE_ON 4
#define COURSE_PULSE_PERIOD 7

/* --level / --free-run: the cart's autostart_frame() schedule, frame by frame
 * (uvmc2/vracer/src/main.c), for the race-start files of the other choices.
 * Virtua Racing's level goes into work RAM at frame 940, while the mode
 * screen is up; Free Run walks the mode screen and its course screen. */
#define CART_BOOT_FRAMES 700u
#define CART_START_COUNT 10u
#define CART_START_IDLE 55u
#define CART_START_PERIOD 60u
#define CART_RAM_LEVEL 0xFDC9u

static uint8_t cart_pad(uint32_t f, int free_run, int laps, int course,
                        int manual)
{
    uint32_t rel, index, pos;

    if (f < CART_BOOT_FRAMES ||
        f >= CART_BOOT_FRAMES + CART_START_COUNT * CART_START_PERIOD)
        return 0;
    rel = f - CART_BOOT_FRAMES;
    index = rel / CART_START_PERIOD;
    pos = rel % CART_START_PERIOD;
    if (free_run) {
        if (pos >= CART_START_IDLE)
            return (index != 2u && index != 3u && index != 7u && index != 8u)
                ? MD_START : 0;
        if (index == 4u && pos < 5u)
            return MD_RIGHT;
        if (index == 8u && pos % COURSE_PULSE_PERIOD < COURSE_PULSE_ON) {
            uint32_t k = pos / COURSE_PULSE_PERIOD;
            uint32_t c = (uint32_t)course, l = (uint32_t)laps;

            if (k < c)
                return MD_RIGHT;
            if (k == c)
                return MD_DOWN;
            if (k < c + 1u + l)
                return MD_RIGHT;
            if (k == c + 1u + l)
                return MD_DOWN;
            if (k == c + 2u + l && manual)
                return MD_RIGHT;
        }
        return 0;
    }
    if (pos >= CART_START_IDLE)
        return (manual && index == MANUAL_START_INDEX)
            ? (uint8_t)(MD_START | MD_A) : MD_START;
    if (index == MANUAL_START_INDEX && pos >= COURSE_PULSE_AT &&
        pos < COURSE_PULSE_AT + (uint32_t)course * COURSE_PULSE_PERIOD &&
        (pos - COURSE_PULSE_AT) % COURSE_PULSE_PERIOD < COURSE_PULSE_ON)
        return MD_RIGHT;
    return 0;
}

static void print_unknowns(const md_t *m)
{
    uint32_t i;

    for (i = 0; i < m->unknown_count; i++)
        fprintf(stderr, "vr_host: unknown access at 0x%06X (returns 0)\n",
                (unsigned)m->unknown[i]);
}

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* Full run: one record per would-be skip, in firing order. */
static void skip_event(void *ctx, uint16_t header, uint32_t ops)
{
    uint8_t b[4];

    (void)ctx;
    (void)header;
    g_skip_events++;
    put_le32(b, ops);
    if (!g_log_file || fwrite(b, 1, sizeof(b), g_log_file) != sizeof(b))
        g_log_error = 1;
}

/* Skip run: give the interpreter the next logged count to stall. */
static uint32_t skip_charge(void *ctx, uint16_t header)
{
    uint8_t b[4];

    (void)ctx;
    (void)header;
    if (!g_charge_file || fread(b, 1, sizeof(b), g_charge_file) != sizeof(b)) {
        g_charge_short = 1;
        return 0;
    }
    {
        uint32_t ops = get_le32(b);

        g_charge_events++;
        g_charged_ops += ops;
        return ops;
    }
}

/* One polygon scene: u32 race frame, u16 polygon count, then per polygon
 * u8 vertex count and that many little-endian i16 (x, y) pairs.  VRP2 puts
 * a u8 colour byte right after the vertex count. */
static int write_vrp_scene(FILE *f, uint32_t race_frame,
                           const md_poly_t *polys, uint32_t count, int v2)
{
    uint8_t hdr[6];
    uint32_t i;
    unsigned j;
    unsigned off = v2 ? 2u : 1u;

    put_le32(hdr, race_frame);
    put_le16(hdr + 4, (uint16_t)count);
    if (fwrite(hdr, 1, sizeof(hdr), f) != sizeof(hdr))
        return -1;
    for (i = 0; i < count; i++) {
        uint8_t rec[18];
        uint8_t n = polys[i].n;

        if (n != 3 && n != 4)
            n = 4;
        rec[0] = n;
        if (v2)
            rec[1] = polys[i].colour;
        for (j = 0; j < n; j++) {
            put_le16(rec + off + 4u * j, (uint16_t)polys[i].x[j]);
            put_le16(rec + off + 2u + 4u * j, (uint16_t)polys[i].y[j]);
        }
        if (fwrite(rec, 1, off + 4u * n, f) != off + 4u * n)
            return -1;
    }
    return 0;
}

static FILE *open_vrp(const char *path, int v2)
{
    uint8_t hdr[8];
    FILE *f = fopen(path, "wb");

    if (!f) {
        fprintf(stderr, "vr_host: cannot write %s: %s\n", path,
                strerror(errno));
        return NULL;
    }
    memcpy(hdr, v2 ? "VRP2" : "VRP1", 4);
    put_le32(hdr + 4, 0);
    if (fwrite(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) {
        fprintf(stderr, "vr_host: polygon write failed\n");
        fclose(f);
        return NULL;
    }
    return f;
}

static int finish_vrp(FILE *f, uint32_t scenes)
{
    uint8_t hdr[4];

    if (fseek(f, 4, SEEK_SET) != 0) {
        fprintf(stderr, "vr_host: polygon seek failed\n");
        return -1;
    }
    put_le32(hdr, scenes);
    if (fwrite(hdr, 1, 4, f) != 4) {
        fprintf(stderr, "vr_host: polygon write failed\n");
        return -1;
    }
    return 0;
}

#ifdef MD_PROFILE
/* Task 72: one line per SVP DRAM write during the race. */
static void svp_write_log(void *ctx, uint16_t overlay, uint16_t pc,
                          uint32_t word_addr, uint16_t value)
{
    (void)ctx;
    if (!g_svp_write_file)
        return;
    fprintf(g_svp_write_file, "W %04x %04x %04x %04x\n",
            (unsigned)overlay, (unsigned)pc, (unsigned)word_addr,
            (unsigned)value);
}
#endif

#ifdef MD_Z80
/* Task 94: one 5-byte record per resolved YM register write (data ports
 * only): u16 frame, u8 part, u8 reg, u8 data, little-endian.  The frame is
 * absolute (the race starts at frame 1820). */
static void ym_log_write(void *ctx, uint16_t frame, uint8_t part,
                         uint8_t reg, uint8_t data)
{
    FILE *f = (FILE *)ctx;
    uint8_t b[5];

    b[0] = (uint8_t)(frame & 0xFFu);
    b[1] = (uint8_t)(frame >> 8);
    b[2] = part;
    b[3] = reg;
    b[4] = data;
    if (!f || fwrite(b, 1, sizeof(b), f) != sizeof(b))
        g_ym_log_error = 1;
}

/* Task 98: one 8-byte record per 68000 byte write to the sound side:
 * u16 frame, u16 line, u32 (addr << 8 | data), little-endian.  A 16-bit
 * write arrives as two calls, high byte first. */
static void z80_cmd_log_write(void *ctx, uint16_t frame, uint16_t line,
                              uint32_t addr, uint8_t data)
{
    FILE *f = (FILE *)ctx;
    uint8_t b[8];

    put_le16(b, frame);
    put_le16(b + 2, line);
    put_le32(b + 4, (addr << 8) | data);
    if (!f || fwrite(b, 1, sizeof(b), f) != sizeof(b))
        g_cmd_log_error = 1;
}

static int write_ym_json(FILE *f, const md_ym_stats_t *menu,
                         uint32_t menu_frames, const md_ym_stats_t *race,
                         uint32_t race_frames)
{
    const md_ym_stats_t *w[2];
    uint32_t frames[2];
    unsigned i;

    w[0] = menu;
    w[1] = race;
    frames[0] = menu_frames;
    frames[1] = race_frames;
    fprintf(f, "{\n");
    for (i = 0; i < 2u; i++) {
        unsigned c;

        fprintf(f, "  \"%s\": {\n", i == 0u ? "menu" : "race");
        fprintf(f, "    \"ym_writes\": %llu,\n",
                (unsigned long long)w[i]->ym_writes);
        fprintf(f, "    \"dac_writes\": %llu,\n",
                (unsigned long long)w[i]->dac_writes);
        fprintf(f, "    \"psg_writes\": %llu,\n",
                (unsigned long long)w[i]->psg_writes);
        fprintf(f, "    \"keyon_events\": {");
        for (c = 0; c < 6u; c++)
            fprintf(f, "%s\"ch%u\": %llu", c ? ", " : "", c + 1u,
                    (unsigned long long)w[i]->keyon[c]);
        fprintf(f, "},\n");
        fprintf(f, "    \"frames\": %u\n", (unsigned)frames[i]);
        fprintf(f, "  }%s\n", i == 0u ? "," : "");
    }
    fprintf(f, "}\n");
    return ferror(f) ? -1 : 0;
}
#endif

#ifdef MD_SND_HOOK
/* Task 100: the --ym-log path without md.c's own Z80.  The 68000's sound-side
 * bytes are applied to zsnd as they arrive and each scanline runs zsnd; its
 * resolved YM writes are written in the same 5-byte format as vr_host's. */
static uint32_t snd_pos(uint16_t line)
{
    return ((uint32_t)line + 262u - 225u) % 262u;
}

static void snd_ym_log_write(void *ctx, uint8_t part, uint8_t reg,
                             uint8_t data)
{
    FILE *f = (FILE *)ctx;
    uint8_t b[5];

    b[0] = (uint8_t)(g_snd_frame & 0xFFu);
    b[1] = (uint8_t)(g_snd_frame >> 8);
    b[2] = part;
    b[3] = reg;
    b[4] = data;
    if (f && fwrite(b, 1, sizeof(b), f) != sizeof(b))
        g_snd_ym_error = 1;
    if (g_snd_render && g_snd_nwr < SND_WR_MAX) {
        uint32_t at = (uint32_t)(((uint64_t)snd_pos(g_snd_line) *
                                  g_snd_spf) / 262u);

        g_snd_wr[g_snd_nwr].sample = (uint16_t)at;
        g_snd_wr[g_snd_nwr].part = part;
        g_snd_wr[g_snd_nwr].reg = reg;
        g_snd_wr[g_snd_nwr].data = data;
        g_snd_nwr++;
    }
}

static void snd_write_cb(void *ctx, uint16_t frame, uint16_t line,
                         uint32_t addr, uint8_t data)
{
    (void)ctx;
    g_snd_frame = frame;
    g_snd_line = line;
    zsnd_m68k_write(&g_zsnd, addr, data);
}

static void snd_line_cb(void *ctx, uint16_t line)
{
    (void)ctx;
    g_snd_frame = (uint16_t)g_md.frames;
    g_snd_line = line;
    zsnd_run_line(&g_zsnd, line);
}

static uint8_t snd_read_cb(void *ctx, uint32_t addr)
{
    (void)ctx;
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

/* Task 103: --save-sound advances the FM engine over the boot exactly as the
 * cartridge does, so the saved fm_t is the race-start state. */
static void sound_frame_begin(void)
{
    if (!g_snd_render)
        return;
    g_snd_acc += 34998701u;
    g_snd_spf = g_snd_acc >> 16;
    g_snd_acc &= 0xFFFFu;
    g_snd_nwr = 0;
}

static void sound_frame_end(void)
{
    uint32_t ns;
    uint32_t i;
    uint32_t pos;

    if (!g_snd_render)
        return;
    ns = g_snd_spf;
    if (ns > 536u)
        ns = 536u;
    pos = 0;
    for (i = 0; i < g_snd_nwr; i++) {
        uint32_t at = g_snd_wr[i].sample;

        if (at > ns)
            at = ns;
        if (at > pos) {
            fm_render(&g_fm, g_snd_buf + pos, at - pos);
            pos = at;
        }
        fm_write(&g_fm, g_snd_wr[i].part, g_snd_wr[i].reg,
                 g_snd_wr[i].data);
    }
    if (pos < ns)
        fm_render(&g_fm, g_snd_buf + pos, ns - pos);
}

/* Task 103: the .SND companion of a .STA.  Magic "VSN1", version 1, the
 * FNV-1a-32 of the .STA bytes, then the zsnd and fm blobs. */
static uint32_t snd_fnv1a(const uint8_t *p, uint32_t n)
{
    uint32_t h = 2166136261u;

    while (n-- != 0u) {
        h ^= *p++;
        h *= 16777619u;
    }
    return h;
}

static void sound_reset(void)
{
    zsnd_init(&g_zsnd, g_md.rom, g_md.rom_bytes, snd_ym_log_write,
              g_snd_ym_file);
    fm_init(&g_fm, 32000u);
}

static int write_sound_file(const char *path, const uint8_t *sta, uint32_t n)
{
    uint32_t zn = zsnd_state_bytes();
    uint32_t fn = fm_state_bytes();
    uint32_t total = 12u + zn + fn;
    uint8_t *buf = malloc(total);
    FILE *f;

    if (!buf)
        return -1;
    buf[0] = 'V';
    buf[1] = 'S';
    buf[2] = 'N';
    buf[3] = '1';
    put_le32(buf + 4, 1u);
    put_le32(buf + 8, snd_fnv1a(sta, n));
    zsnd_save(&g_zsnd, buf + 12);
    fm_save(&g_fm, buf + 12 + zn);
    f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "vr_host: cannot write %s: %s\n", path,
                strerror(errno));
        free(buf);
        return -1;
    }
    if (fwrite(buf, 1, total, f) != total || fclose(f) != 0) {
        fprintf(stderr, "vr_host: sound write failed: %s\n", path);
        free(buf);
        return -1;
    }
    free(buf);
    return 0;
}

static int read_sound_file(const char *path, const uint8_t *sta, uint32_t n)
{
    uint32_t zn = zsnd_state_bytes();
    uint32_t fn = fm_state_bytes();
    uint32_t total = 12u + zn + fn;
    uint8_t *buf = malloc(total);
    FILE *f;
    long size;
    int rc = -1;

    if (!buf)
        return -1;
    f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "vr_host: no sound state %s; sound side reset\n",
                path);
        sound_reset();
        free(buf);
        return -1;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) < 0 ||
        (unsigned long)size != total) {
        fprintf(stderr, "vr_host: %s is not a version 1 sound file; "
                        "sound side reset\n", path);
        fclose(f);
        sound_reset();
        free(buf);
        return -1;
    }
    rewind(f);
    if (fread(buf, 1, total, f) != total) {
        fprintf(stderr, "vr_host: sound read failed: %s\n", path);
        fclose(f);
        sound_reset();
        free(buf);
        return -1;
    }
    fclose(f);
    if (buf[0] != 'V' || buf[1] != 'S' || buf[2] != 'N' || buf[3] != '1' ||
        get_le32(buf + 4) != 1u ||
        get_le32(buf + 8) != snd_fnv1a(sta, n)) {
        fprintf(stderr, "vr_host: %s does not match the state file; "
                        "sound side reset\n", path);
        sound_reset();
    } else if (zsnd_load(&g_zsnd, buf + 12, zn) != 0 ||
               fm_load(&g_fm, buf + 12 + zn, fn) != 0) {
        fprintf(stderr, "vr_host: sound load failed: %s\n", path);
        sound_reset();
    } else {
        rc = 0;
    }
    free(buf);
    return rc;
}
#endif

int main(int argc, char **argv)
{
    const char *rom_path = NULL;
    const char *ram_path = NULL;
    const char *boot_path = NULL;
    const char *poly_path = NULL;
    const char *poly2_path = NULL;
    const char *log_path = NULL;
    const char *charge_path = NULL;
    const char *save_path = NULL;
    const char *load_path = NULL;
#ifdef MD_SND_HOOK
    const char *save_sound_path = NULL;
    const char *load_sound_path = NULL;
#endif
    const char *profile_path = NULL;
    const char *dram_path = NULL;
    const char *deps_path = NULL;
    const char *hist_path = NULL;
    const char *m68k_hist_path = NULL;
    const char *colour_path = NULL;
    const char *svp_write_path = NULL;
    const char *ym_json_path = NULL;
    const char *ym_log_path = NULL;
    const char *z80_cmd_log_path = NULL;
    uint8_t *rom = NULL;
    uint32_t rom_bytes = 0;
    uint32_t scenes_before;
    uint32_t scenes_in_race;
    uint32_t boot_frames = 0;
    uint32_t pending_start = 0;
    uint32_t svp_batch = 1; /* task 76: 1 = exact per-line SVP */
    uint32_t poly_scenes = 0;
    uint32_t ops_interpreted0 = 0;
    uint32_t ops_skipped0 = 0;
#ifdef MD_PROFILE
    md_dram_profile_t dram_prof;
    md_deps_word_t *deps_words = NULL;
#endif
    uint64_t dram_svp_reads = 0, dram_svp_writes = 0;
    uint64_t dram_m68k_reads = 0, dram_m68k_writes = 0;
    uint32_t svp_rom_fetch = 0, svp_rom_data = 0;
    uint32_t svp_iram_fetch = 0, svp_iram_data = 0;
    static md_poly_t polys[SVP_PACKET_MAX_POLYS];
    int skip = 0;
    int boot_skip = 0;   /* --boot-autoskip */
    int manual = 0;
    int course = 0;
    int level = -1;      /* --level: 0 easy, 1 normal, 2 hard (cart schedule) */
    int free_laps = -1;  /* --free-run: laps index 0-3 (cart schedule) */
    int grid = 0;
    int no_input = 0;
    int fastforward = 1;
    int fbskip = 1;
    int i;
#ifdef MD_Z80
    md_ym_stats_t menu_ym;
    md_ym_stats_t race_ym;
    uint32_t menu_ym_frames = 0;
    FILE *ym_json_file = NULL;
    FILE *ym_log_file = NULL;
    FILE *cmd_log_file = NULL;
#endif
    FILE *ram_file = NULL;
    FILE *boot_file = NULL;
    FILE *poly_file = NULL;
    FILE *poly2_file = NULL;
    /* VR_ATTRACT_FRAMES=N (a test aid): no START is pressed, and the N
     * frames after the boot are the game's own demo, for --polys2. */
    int attract = getenv("VR_ATTRACT_FRAMES") ? atoi(getenv("VR_ATTRACT_FRAMES")) : 0;
    struct timespec t0, t1;
    double host_seconds;

    g_pad_delay = 0;
    memset(g_pad_hist, 0, sizeof(g_pad_hist));
    g_pad_pos = 0;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--skip") == 0) {
            skip = 1;
        } else if (strcmp(argv[i], "--no-input") == 0) {
            no_input = 1;
        } else if (strcmp(argv[i], "--skip-deps") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "vr_host: --skip-deps needs a file name\n");
                return 2;
            }
            deps_path = argv[i];
        } else if (strcmp(argv[i], "--no-ff") == 0) {
            fastforward = 0;
        } else if (strcmp(argv[i], "--no-fbskip") == 0) {
            fbskip = 0;
        } else if (strcmp(argv[i], "--manual") == 0) {
            manual = 1;
        } else if (strcmp(argv[i], "--grid") == 0) {
            grid = 1;
        } else if (strcmp(argv[i], "--course") == 0) {
            if (++i >= argc || argv[i][0] < '0' || argv[i][0] > '2' ||
                argv[i][1] != '\0') {
                fprintf(stderr, "vr_host: --course needs 0, 1 or 2\n");
                return 2;
            }
            course = argv[i][0] - '0';
        } else if (strcmp(argv[i], "--boot-autoskip") == 0) {
            boot_skip = 1;
        } else if (strcmp(argv[i], "--level") == 0) {
            if (++i >= argc || argv[i][0] < '0' || argv[i][0] > '2' ||
                argv[i][1] != '\0') {
                fprintf(stderr, "vr_host: --level needs 0, 1 or 2\n");
                return 2;
            }
            level = argv[i][0] - '0';
        } else if (strcmp(argv[i], "--free-run") == 0) {
            if (++i >= argc || argv[i][0] < '0' || argv[i][0] > '3' ||
                argv[i][1] != '\0') {
                fprintf(stderr, "vr_host: --free-run needs a laps index 0-3\n");
                return 2;
            }
            free_laps = argv[i][0] - '0';
        } else if (strcmp(argv[i], "--save-state") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "vr_host: --save-state needs a file name\n");
                return 2;
            }
            save_path = argv[i];
        } else if (strcmp(argv[i], "--load-state") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "vr_host: --load-state needs a file name\n");
                return 2;
            }
            load_path = argv[i];
        } else if (strcmp(argv[i], "--save-sound") == 0) {
#ifdef MD_SND_HOOK
            if (++i >= argc) {
                fprintf(stderr, "vr_host: --save-sound needs a file name\n");
                return 2;
            }
            save_sound_path = argv[i];
#else
            fprintf(stderr, "vr_host: --save-sound needs a -DMD_SND_HOOK "
                            "build\n");
            return 2;
#endif
        } else if (strcmp(argv[i], "--load-sound") == 0) {
#ifdef MD_SND_HOOK
            if (++i >= argc) {
                fprintf(stderr, "vr_host: --load-sound needs a file name\n");
                return 2;
            }
            load_sound_path = argv[i];
#else
            fprintf(stderr, "vr_host: --load-sound needs a -DMD_SND_HOOK "
                            "build\n");
            return 2;
#endif
        } else if (strcmp(argv[i], "--ram") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "vr_host: --ram needs a file name\n");
                return 2;
            }
            ram_path = argv[i];
        } else if (strcmp(argv[i], "--boot-ram") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "vr_host: --boot-ram needs a file name\n");
                return 2;
            }
            boot_path = argv[i];
        } else if (strcmp(argv[i], "--polys") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "vr_host: --polys needs a file name\n");
                return 2;
            }
            poly_path = argv[i];
        } else if (strcmp(argv[i], "--polys2") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "vr_host: --polys2 needs a file name\n");
                return 2;
            }
            poly2_path = argv[i];
        } else if (strcmp(argv[i], "--log-skipped") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "vr_host: --log-skipped needs a file name\n");
                return 2;
            }
            log_path = argv[i];
        } else if (strcmp(argv[i], "--charge") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "vr_host: --charge needs a file name\n");
                return 2;
            }
            charge_path = argv[i];
        } else if (strcmp(argv[i], "--profile") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "vr_host: --profile needs a file name\n");
                return 2;
            }
            profile_path = argv[i];
        } else if (strcmp(argv[i], "--dram-profile") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "vr_host: --dram-profile needs a file name\n");
                return 2;
            }
            dram_path = argv[i];
        } else if (strcmp(argv[i], "--pc-hist") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "vr_host: --pc-hist needs a file name\n");
                return 2;
            }
            hist_path = argv[i];
        } else if (strcmp(argv[i], "--m68k-hist") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "vr_host: --m68k-hist needs a file name\n");
                return 2;
            }
            m68k_hist_path = argv[i];
        } else if (strcmp(argv[i], "--colour-json") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "vr_host: --colour-json needs a file name\n");
                return 2;
            }
            colour_path = argv[i];
        } else if (strcmp(argv[i], "--svp-writes") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "vr_host: --svp-writes needs a file name\n");
                return 2;
            }
            svp_write_path = argv[i];
        } else if (strcmp(argv[i], "--ym-json") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "vr_host: --ym-json needs a file name\n");
                return 2;
            }
            ym_json_path = argv[i];
        } else if (strcmp(argv[i], "--ym-log") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "vr_host: --ym-log needs a file name\n");
                return 2;
            }
            ym_log_path = argv[i];
        } else if (strcmp(argv[i], "--z80-cmd-log") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "vr_host: --z80-cmd-log needs a file name\n");
                return 2;
            }
            z80_cmd_log_path = argv[i];
        } else if (strcmp(argv[i], "--svp-batch") == 0) {
            char *end = NULL;
            unsigned long v;

            if (++i >= argc) {
                fprintf(stderr, "vr_host: --svp-batch needs a line count\n");
                return 2;
            }
            v = strtoul(argv[i], &end, 0);
            if (!end || *end != '\0' || v == 0 || v > 0xFFFFu) {
                fprintf(stderr, "vr_host: bad --svp-batch %s\n", argv[i]);
                return 2;
            }
            svp_batch = (uint32_t)v;
        } else if (strcmp(argv[i], "--pad-delay") == 0) {
            char *end = NULL;
            unsigned long v;

            if (++i >= argc) {
                fprintf(stderr, "vr_host: --pad-delay needs a frame count\n");
                return 2;
            }
            v = strtoul(argv[i], &end, 0);
            if (!end || *end != '\0' || v > PAD_DELAY_MAX) {
                fprintf(stderr, "vr_host: bad --pad-delay %s\n", argv[i]);
                return 2;
            }
            g_pad_delay = (unsigned)v;
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "vr_host: unknown option %s\n", argv[i]);
            return 2;
        } else if (!rom_path) {
            rom_path = argv[i];
        } else {
            fprintf(stderr, "vr_host: unexpected argument %s\n", argv[i]);
            return 2;
        }
    }
    if (!rom_path) {
        fprintf(stderr, "usage: vr_host ROM [--skip] [--no-ff] [--no-fbskip] "
                        "[--manual] [--course 0|1|2] [--level 0|1|2] [--free-run 0-3] [--boot-autoskip] [--grid] "
                        "[--no-input] [--pad-delay N] [--svp-batch N] [--ram FILE] "
                        "[--boot-ram FILE] [--polys FILE] [--polys2 FILE] "
                        "[--log-skipped FILE] [--charge FILE] "
                        "[--profile FILE] [--dram-profile FILE] "
                        "[--pc-hist FILE] [--m68k-hist FILE] [--skip-deps FILE] "
                        "[--colour-json FILE] [--svp-writes FILE] "
                        "[--ym-json FILE] [--ym-log FILE] "
                        "[--z80-cmd-log FILE] "
                        "[--save-state FILE] [--load-state FILE] "
                        "[--save-sound FILE] [--load-sound FILE]\n");
        return 2;
    }
    if (save_path && load_path) {
        fprintf(stderr, "vr_host: --save-state and --load-state are "
                        "exclusive\n");
        return 2;
    }
#ifdef MD_SND_HOOK
    if (save_sound_path && !save_path) {
        fprintf(stderr, "vr_host: --save-sound needs --save-state\n");
        return 2;
    }
    if (load_sound_path && !load_path) {
        fprintf(stderr, "vr_host: --load-sound needs --load-state\n");
        return 2;
    }
#endif
    if (charge_path && !skip) {
        fprintf(stderr, "vr_host: --charge needs --skip\n");
        return 2;
    }
    if (log_path && skip) {
        fprintf(stderr, "vr_host: --log-skipped is for the full run (no --skip)\n");
        return 2;
    }
    if (deps_path && skip) {
        fprintf(stderr, "vr_host: --skip-deps is for the full run (no --skip)\n");
        return 2;
    }
#ifndef MD_PROFILE
    if (colour_path) {
        fprintf(stderr, "vr_host: --colour-json needs a -DMD_PROFILE build\n");
        return 2;
    }
    if (deps_path) {
        fprintf(stderr, "vr_host: --skip-deps needs a -DMD_PROFILE build\n");
        return 2;
    }
    if (dram_path) {
        fprintf(stderr, "vr_host: --dram-profile needs a -DMD_PROFILE build\n");
        return 2;
    }
    if (hist_path) {
        fprintf(stderr, "vr_host: --pc-hist needs a -DMD_PROFILE build\n");
        return 2;
    }
    if (m68k_hist_path) {
        fprintf(stderr, "vr_host: --m68k-hist needs a -DMD_PROFILE build\n");
        return 2;
    }
    if (svp_write_path) {
        fprintf(stderr, "vr_host: --svp-writes needs a -DMD_PROFILE build\n");
        return 2;
    }
#endif
#if !defined(MD_Z80) && !defined(MD_SND_HOOK)
    if (ym_json_path || ym_log_path || z80_cmd_log_path) {
        fprintf(stderr, "vr_host: --ym-json/--ym-log/--z80-cmd-log need a "
                        "-DMD_Z80 build\n");
        return 2;
    }
#elif !defined(MD_Z80)
    if (ym_json_path || z80_cmd_log_path) {
        fprintf(stderr, "vr_host: --ym-json/--z80-cmd-log need a "
                        "-DMD_Z80 build\n");
        return 2;
    }
#endif
    if (load_rom(rom_path, &rom, &rom_bytes) != 0)
        return 2;
    if (ram_path) {
        ram_file = fopen(ram_path, "wb");
        if (!ram_file) {
            fprintf(stderr, "vr_host: cannot write %s: %s\n", ram_path,
                    strerror(errno));
            free(rom);
            return 2;
        }
    }
    if (boot_path) {
        boot_file = fopen(boot_path, "wb");
        if (!boot_file) {
            fprintf(stderr, "vr_host: cannot write %s: %s\n", boot_path,
                    strerror(errno));
            if (ram_file)
                fclose(ram_file);
            free(rom);
            return 2;
        }
    }
    if (poly_path) {
        poly_file = open_vrp(poly_path, 0);
        if (!poly_file) {
            if (ram_file)
                fclose(ram_file);
            if (boot_file)
                fclose(boot_file);
            free(rom);
            return 2;
        }
    }
    if (poly2_path) {
        poly2_file = open_vrp(poly2_path, 1);
        if (!poly2_file) {
            if (poly_file)
                fclose(poly_file);
            if (ram_file)
                fclose(ram_file);
            if (boot_file)
                fclose(boot_file);
            free(rom);
            return 2;
        }
    }

    if (log_path) {
        g_log_file = fopen(log_path, "wb");
        if (!g_log_file) {
            fprintf(stderr, "vr_host: cannot write %s: %s\n", log_path,
                    strerror(errno));
            goto fail;
        }
    }
    if (charge_path) {
        g_charge_file = fopen(charge_path, "rb");
        if (!g_charge_file) {
            fprintf(stderr, "vr_host: cannot read %s: %s\n", charge_path,
                    strerror(errno));
            goto fail;
        }
    }
    if (profile_path) {
        g_profile_file = fopen(profile_path, "wb");
        if (!g_profile_file) {
            fprintf(stderr, "vr_host: cannot write %s: %s\n", profile_path,
                    strerror(errno));
            goto fail;
        }
    }
#ifdef MD_PROFILE
    if (svp_write_path) {
        g_svp_write_file = fopen(svp_write_path, "w");
        if (!g_svp_write_file) {
            fprintf(stderr, "vr_host: cannot write %s: %s\n", svp_write_path,
                    strerror(errno));
            goto fail;
        }
    }
#endif
#ifdef MD_Z80
    if (ym_log_path) {
        ym_log_file = fopen(ym_log_path, "wb");
        if (!ym_log_file) {
            fprintf(stderr, "vr_host: cannot write %s: %s\n", ym_log_path,
                    strerror(errno));
            goto fail;
        }
    }
    if (z80_cmd_log_path) {
        cmd_log_file = fopen(z80_cmd_log_path, "wb");
        if (!cmd_log_file) {
            fprintf(stderr, "vr_host: cannot write %s: %s\n",
                    z80_cmd_log_path, strerror(errno));
            goto fail;
        }
    }
#endif
#ifdef MD_SND_HOOK
    if (ym_log_path) {
        g_snd_ym_file = fopen(ym_log_path, "wb");
        if (!g_snd_ym_file) {
            fprintf(stderr, "vr_host: cannot write %s: %s\n", ym_log_path,
                    strerror(errno));
            goto fail;
        }
    }
#endif

    clock_gettime(CLOCK_MONOTONIC, &t0);
    md_init(&g_md, rom, rom_bytes);
    md_set_fastforward(&g_md, fastforward);
    md_set_fbskip(&g_md, fbskip);
    md_set_svp_batch(&g_md, svp_batch);
#ifdef MD_Z80
    if (ym_log_file)
        md_set_ym_write_callback(&g_md, ym_log_write, ym_log_file);
    if (cmd_log_file)
        md_set_sound_write_callback(&g_md, z80_cmd_log_write, cmd_log_file);
#endif
#ifdef MD_SND_HOOK
    zsnd_init(&g_zsnd, rom, rom_bytes, snd_ym_log_write, g_snd_ym_file);
    fm_init(&g_fm, 32000u);
    g_snd_render = save_sound_path != NULL;
    md_set_sound_write_callback(&g_md, snd_write_cb, NULL);
    md_set_sound_line_callback(&g_md, snd_line_cb, NULL);
    md_set_sound_read_callback(&g_md, snd_read_cb, NULL);
#endif

    if (load_path) {
        /* No auto-start: the file already is race frame 0. */
#ifdef MD_SND_HOOK
        if (read_state(load_path, &g_md, load_sound_path) != 0) {
#else
        if (read_state(load_path, &g_md, NULL) != 0) {
#endif
            fprintf(stderr, "vr_host: cannot load state %s\n", load_path);
            goto fail;
        }
        boot_frames = 0;
    } else {
        /* tools/svp/race.py start_race() */
        /* --boot-autoskip: the SVP's skips follow the game's picture
         * command from power-on (md_set_svp_autoskip), as in the cart when
         * a race is started after its demo has run. */
        if (boot_skip)
            md_set_svp_autoskip(&g_md, 1);
        if (run(&g_md, 700, 0, boot_file) != 0)
            goto fail;
        boot_frames += 700;
        if (level >= 0 || free_laps >= 0) {
            uint32_t f;

            for (f = CART_BOOT_FRAMES;
                 f < CART_BOOT_FRAMES + CART_START_COUNT * CART_START_PERIOD;
                 f++) {
                if (level >= 0 && free_laps < 0 && f == 940u)
                    g_md.ram[CART_RAM_LEVEL] = (uint8_t)level;
                if (run(&g_md, 1,
                        cart_pad(f, free_laps >= 0, free_laps, course, manual),
                        boot_file) != 0)
                    goto fail;
            }
            boot_frames += CART_START_COUNT * CART_START_PERIOD;
        }
        for (i = 0; !attract && level < 0 && free_laps < 0 && i < 10; i++) {
            uint8_t start_pad = MD_START;

            if (manual && (uint32_t)i == MANUAL_START_INDEX)
                start_pad |= MD_A;
            /* --course: that many RIGHT presses on the course-select
             * screen, inside the idle before its START (the cart's
             * autostart_frame() does the same). */
            if ((uint32_t)i == MANUAL_START_INDEX && course) {
                int c;

                if (run(&g_md, COURSE_PULSE_AT, 0, boot_file) != 0)
                    goto fail;
                for (c = 0; c < course; c++)
                    if (run(&g_md, COURSE_PULSE_ON, MD_RIGHT, boot_file) != 0 ||
                        run(&g_md, COURSE_PULSE_PERIOD - COURSE_PULSE_ON, 0,
                            boot_file) != 0)
                        goto fail;
                if (run(&g_md, 55 - COURSE_PULSE_AT -
                                   course * COURSE_PULSE_PERIOD, 0,
                        boot_file) != 0)
                    goto fail;
            } else if (run(&g_md, 55, 0, boot_file) != 0) {
                goto fail;
            }
            if (run(&g_md, 5, start_pad, boot_file) != 0)
                goto fail;
            boot_frames += 60;
        }
        /* --grid: the state is saved here, on the grid before the game's
         * start sequence, which is the cart's race frame 0; the run then
         * goes on as usual. */
        if (grid && save_path) {
            md_discard_scene(&g_md);
#ifdef MD_SND_HOOK
            if (write_state(save_path, &g_md, save_sound_path) != 0)
                goto fail;
#else
            if (write_state(save_path, &g_md, NULL) != 0)
                goto fail;
#endif
            save_path = NULL;
        }
        if (!attract && (run(&g_md, 400, 0, boot_file) != 0 ||
                         run(&g_md, 120, MD_B, boot_file) != 0))
            goto fail;
        boot_frames += 520;
    }

#ifdef MD_Z80
    /* The menu window is everything before the race; start a fresh set of
     * counters for the 600 race frames. */
    md_ym_stats_get(&g_md, &menu_ym);
    menu_ym_frames = boot_frames;
    md_ym_stats_reset(&g_md);
#endif

    /* --skip applies to the race, not the boot/menu: the menu needs the full
     * SVP to reach the race, and task 32 measures the race with the
     * rasterizer and blitter skipped. */
    if (skip)
        md_set_svp_skip(&g_md, SVP_SKIP_RASTER | SVP_SKIP_BLIT);
    if (g_log_file)
        svp_dsp_set_skip_event(&g_md.svp, skip_event, NULL);
    if (g_charge_file)
        svp_dsp_set_skip_charge(&g_md.svp, skip_charge, NULL);

    /* Drop the boot/menu scene that may still be active; Q holds only
     * scenes completed during the 600 race frames, and the saved state is
     * taken with the collector clean. */
    md_discard_scene(&g_md);
#ifdef MD_PROFILE
    md_colour_reset(&g_md);
    if (g_svp_write_file)
        md_set_svp_write_callback(&g_md, svp_write_log, NULL);
#endif
#ifdef SVP_XLAT
    svp_dsp_set_xlat(&g_md.svp, &svp_xlat);
#endif
    pending_start = 0;
    scenes_before = md_scenes(&g_md);
#ifdef MD_SND_HOOK
    if (save_path && write_state(save_path, &g_md, save_sound_path) != 0)
        goto fail;
#else
    if (save_path && write_state(save_path, &g_md, NULL) != 0)
        goto fail;
#endif
    /* The JSON counters describe the 600 race frames, like svp_ops_total. */
    ops_interpreted0 = md_ops_interpreted(&g_md);
    ops_skipped0 = md_ops_skipped(&g_md);
#ifdef MD_PROFILE
    md_profile_reset(&g_md);
    md_dram_profile_reset(&g_md); /* the DRAM profile also covers the race */
    g_svp_ops_total = 0;
    if (hist_path)
        svp_dsp_pc_hist_start(&g_md.svp, &g_pc_hist);
    if (deps_path)
        md_deps_start(&g_md);
    if (m68k_hist_path) {
        hist_reset();
        memset(g_md.prof_ram_r, 0, sizeof(g_md.prof_ram_r));
        memset(g_md.prof_ram_w, 0, sizeof(g_md.prof_ram_w));
        g_md.prof_zram_r = 0;
        g_md.prof_zram_w = 0;
        g_hist_scene_done = md_scene_count(&g_md);
        md_set_instr_callback(&g_md, hist_instr, NULL);
    }
#endif
    for (i = 0; i < (attract ? attract : getenv("VR_RACE_FRAMES") ? atoi(getenv("VR_RACE_FRAMES")) : 600); i++) {
        uint32_t s_before = md_scenes(&g_md);
        uint32_t d_before = md_scene_count(&g_md);

#ifdef MD_PROFILE
        if (g_svp_write_file)
            fprintf(g_svp_write_file, "F %d\n", i);
#endif
        /* VR_TIMEUP_AT=N: the race clock is set to 1 at race frame N, to
         * see what the game does when the time runs out. */
        if (getenv("VR_TIMEUP_AT")) {
            if (i == atoi(getenv("VR_TIMEUP_AT")))
                g_md.ram[0xD055] = 1u;
            if (i >= atoi(getenv("VR_TIMEUP_AT")))
                fprintf(stderr, "TU f=%d time=%u phase=%u total=%02x%02x%02x\n", i,
                        g_md.ram[0xD055], g_md.ram[0xFFB9], g_md.ram[0xD265],
                        g_md.ram[0xD266], g_md.ram[0xD267]);
        }
        md_set_pad(&g_md, (no_input || attract) ? 0 : race_pad(i));
#ifdef MD_SND_HOOK
        sound_frame_begin();
#endif
        md_run_frame(&g_md);
#ifdef MD_SND_HOOK
        sound_frame_end();
#endif
        if (write_ram(ram_file, &g_md) != 0)
            goto fail;
#ifdef MD_PROFILE
        if (m68k_hist_path) {
            uint32_t done = md_scene_count(&g_md);
            uint32_t k;
            uint64_t total = g_hist_total;

            while (g_hist_scene_done < done) {
                uint32_t n = svp_packets_last_count(&g_md.packets);

                if (n > g_hist_peak_polygons)
                    g_hist_peak_polygons = n;
                g_hist_scene_done++;
            }
            g_hist_frame_instr[i] = total - g_hist_last_instr;
            g_hist_last_instr = total;
            for (k = 0; k < MD_CB_KINDS; k++) {
                g_hist_frame_cb[i][k] =
                    g_md.cb_count[k] - g_hist_last_cb[k];
                g_hist_cb_total[k] += g_hist_frame_cb[i][k];
                g_hist_last_cb[k] = g_md.cb_count[k];
            }
            g_hist_frames = (uint32_t)i + 1u;
        }
#endif
#ifdef MD_PROFILE
        {
            md_frame_profile_t prof;

            md_profile_frame(&g_md, &prof);
            if (m68k_hist_path)
                g_hist_frame_cycles[i] = prof.m68k_cycles;
            g_svp_ops_total += prof.svp_ops;
            if (g_profile_file &&
                write_profile(g_profile_file, (unsigned)i,
                              md_scenes(&g_md) - s_before,
                              md_scene_count(&g_md) - d_before,
                              &prof) != 0) {
                fprintf(stderr, "vr_host: profile write failed\n");
                goto fail;
            }
        }
#endif

        if (poly_file || poly2_file) {
            uint32_t done;

            if (md_scenes(&g_md) != s_before)
                pending_start = (uint32_t)i; /* command 2 was written here */
            done = md_scene_count(&g_md);
            while (d_before < done) {
                uint32_t n = md_last_scene(&g_md, polys,
                                           SVP_PACKET_MAX_POLYS);

                if (n > SVP_PACKET_MAX_POLYS)
                    n = SVP_PACKET_MAX_POLYS;
                if (poly_file &&
                    write_vrp_scene(poly_file, pending_start, polys, n,
                                    0) != 0) {
                    fprintf(stderr, "vr_host: polygon write failed\n");
                    goto fail;
                }
                if (poly2_file &&
                    write_vrp_scene(poly2_file, pending_start, polys, n,
                                    1) != 0) {
                    fprintf(stderr, "vr_host: polygon write failed\n");
                    goto fail;
                }
                poly_scenes++;
                d_before++;
            }
        }
    }
    scenes_in_race = md_scenes(&g_md) - scenes_before;
#ifdef MD_Z80
    md_ym_stats_get(&g_md, &race_ym);
#endif

    if (poly_file || poly2_file) {
        uint32_t d_before = md_scene_count(&g_md);
        uint32_t done;

        md_end_scene(&g_md); /* flush a scene still active after frame 599 */
        done = md_scene_count(&g_md);
        while (d_before < done) {
            uint32_t n = md_last_scene(&g_md, polys, SVP_PACKET_MAX_POLYS);

            if (n > SVP_PACKET_MAX_POLYS)
                n = SVP_PACKET_MAX_POLYS;
            if (poly_file &&
                write_vrp_scene(poly_file, pending_start, polys, n, 0) != 0) {
                fprintf(stderr, "vr_host: polygon write failed\n");
                goto fail;
            }
            if (poly2_file &&
                write_vrp_scene(poly2_file, pending_start, polys, n, 1) != 0) {
                fprintf(stderr, "vr_host: polygon write failed\n");
                goto fail;
            }
            poly_scenes++;
            d_before++;
        }
        if (poly_file && finish_vrp(poly_file, poly_scenes) != 0)
            goto fail;
        if (poly2_file && finish_vrp(poly2_file, poly_scenes) != 0)
            goto fail;
    }

    if (g_log_file) {
        if (fclose(g_log_file) != 0) {
            g_log_file = NULL;
            fprintf(stderr, "vr_host: skipped log close failed\n");
            goto fail;
        }
        g_log_file = NULL;
    }
    if (g_log_error) {
        fprintf(stderr, "vr_host: skipped log write failed\n");
        goto fail;
    }
    if (g_skip_events)
        fprintf(stderr, "vr_host: logged %u skip events\n",
                (unsigned)g_skip_events);
    if (g_charge_file) {
        uint8_t b[4];
        uint32_t leftover = 0;

        while (fread(b, 1, sizeof(b), g_charge_file) == sizeof(b))
            leftover++;
        if (fclose(g_charge_file) != 0) {
            g_charge_file = NULL;
            fprintf(stderr, "vr_host: charge close failed\n");
            goto fail;
        }
        g_charge_file = NULL;
        if (g_charge_short)
            fprintf(stderr, "vr_host: --charge exhausted after %u skip "
                            "events; %u logged counts left\n",
                    (unsigned)g_charge_events, (unsigned)leftover);
        else if (leftover)
            fprintf(stderr, "vr_host: %u logged counts unused (%u skip "
                            "events charged)\n",
                    (unsigned)leftover, (unsigned)g_charge_events);
        else
            fprintf(stderr, "vr_host: charged %u ops over %u skip events\n",
                    (unsigned)g_charged_ops, (unsigned)g_charge_events);
    }

#ifdef MD_PROFILE
    md_dram_profile_get(&g_md, &dram_prof);
    for (i = 0; i < MD_DRAM_PAGES; i++) {
        dram_svp_reads += dram_prof.svp_r[i];
        dram_svp_writes += dram_prof.svp_w[i];
        dram_m68k_reads += dram_prof.m68k_r[i];
        dram_m68k_writes += dram_prof.m68k_w[i];
    }
    svp_rom_fetch = dram_prof.rom_fetch;
    svp_rom_data = dram_prof.rom_data;
    svp_iram_fetch = dram_prof.iram_fetch;
    svp_iram_data = dram_prof.iram_data;
    if (dram_path) {
        FILE *df = fopen(dram_path, "wb");

        if (!df) {
            fprintf(stderr, "vr_host: cannot write %s: %s\n", dram_path,
                    strerror(errno));
            goto fail;
        }
        if (write_dram_profile(df, &dram_prof) != 0) {
            fprintf(stderr, "vr_host: DRAM profile write failed\n");
            fclose(df);
            goto fail;
        }
        if (fclose(df) != 0) {
            fprintf(stderr, "vr_host: DRAM profile close failed\n");
            goto fail;
        }
    }
    if (deps_path) {
        uint32_t n = md_deps_get(&g_md, NULL, 0);
        FILE *df;

        deps_words = n ? malloc((size_t)n * sizeof(*deps_words)) : NULL;
        if (n && !deps_words) {
            fprintf(stderr, "vr_host: out of memory for --skip-deps\n");
            goto fail;
        }
        md_deps_get(&g_md, deps_words, n);
        df = fopen(deps_path, "wb");
        if (!df) {
            fprintf(stderr, "vr_host: cannot write %s: %s\n", deps_path,
                    strerror(errno));
            goto fail;
        }
        if (write_deps(df, deps_words, n) != 0) {
            fprintf(stderr, "vr_host: dependency write failed\n");
            fclose(df);
            goto fail;
        }
        if (fclose(df) != 0) {
            fprintf(stderr, "vr_host: dependency close failed\n");
            goto fail;
        }
        free(deps_words);
        deps_words = NULL;
    }
    if (colour_path) {
        md_colour_result_t colour;
        FILE *cf;

        md_colour_get(&g_md, &colour);
        cf = fopen(colour_path, "wb");
        if (!cf) {
            fprintf(stderr, "vr_host: cannot write %s: %s\n", colour_path,
                    strerror(errno));
            goto fail;
        }
        if (write_colour_json(cf, &colour) != 0) {
            fprintf(stderr, "vr_host: colour JSON write failed\n");
            fclose(cf);
            goto fail;
        }
        if (fclose(cf) != 0) {
            fprintf(stderr, "vr_host: colour JSON close failed\n");
            goto fail;
        }
    }
#endif

    if (ram_file && fclose(ram_file) != 0) {
        fprintf(stderr, "vr_host: RAM close failed\n");
        free(rom);
        return 2;
    }
    if (boot_file && fclose(boot_file) != 0) {
        fprintf(stderr, "vr_host: boot RAM close failed\n");
        free(rom);
        return 2;
    }
    if (poly_file && fclose(poly_file) != 0) {
        fprintf(stderr, "vr_host: polygon close failed\n");
        free(rom);
        return 2;
    }
    if (poly2_file && fclose(poly2_file) != 0) {
        fprintf(stderr, "vr_host: polygon close failed\n");
        free(rom);
        return 2;
    }
    if (g_profile_file && fclose(g_profile_file) != 0) {
        g_profile_file = NULL;
        fprintf(stderr, "vr_host: profile close failed\n");
        free(rom);
        return 2;
    }
    g_profile_file = NULL;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    host_seconds = (double)(t1.tv_sec - t0.tv_sec) +
                   (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;

#ifdef MD_PROFILE
    if (hist_path) {
        FILE *hf = fopen(hist_path, "wb");

        if (!hf) {
            fprintf(stderr, "vr_host: cannot write %s: %s\n", hist_path,
                    strerror(errno));
            goto fail;
        }
        if (write_pc_hist(hf, &g_pc_hist) != 0) {
            fprintf(stderr, "vr_host: PC histogram write failed\n");
            fclose(hf);
            goto fail;
        }
        if (fclose(hf) != 0) {
            fprintf(stderr, "vr_host: PC histogram close failed\n");
            goto fail;
        }
    }
    if (m68k_hist_path) {
        FILE *hf = fopen(m68k_hist_path, "wb");

        if (!hf) {
            fprintf(stderr, "vr_host: cannot write %s: %s\n",
                    m68k_hist_path, strerror(errno));
            goto fail;
        }
        if (write_m68k_hist(hf, &g_md) != 0) {
            fprintf(stderr, "vr_host: 68000 histogram write failed\n");
            fclose(hf);
            goto fail;
        }
        if (fclose(hf) != 0) {
            fprintf(stderr, "vr_host: 68000 histogram close failed\n");
            goto fail;
        }
    }
#endif

#ifdef MD_PROFILE
    if (g_svp_write_file) {
        if (fclose(g_svp_write_file) != 0) {
            g_svp_write_file = NULL;
            fprintf(stderr, "vr_host: --svp-writes close failed\n");
            goto fail;
        }
        g_svp_write_file = NULL;
    }
#endif
#ifdef MD_Z80
    if (ym_json_path) {
        ym_json_file = fopen(ym_json_path, "wb");
        if (!ym_json_file) {
            fprintf(stderr, "vr_host: cannot write %s: %s\n", ym_json_path,
                    strerror(errno));
            goto fail;
        }
        if (write_ym_json(ym_json_file, &menu_ym, menu_ym_frames,
                          &race_ym, 600u) != 0) {
            fprintf(stderr, "vr_host: YM JSON write failed\n");
            fclose(ym_json_file);
            ym_json_file = NULL;
            goto fail;
        }
        if (fclose(ym_json_file) != 0) {
            ym_json_file = NULL;
            fprintf(stderr, "vr_host: YM JSON close failed\n");
            goto fail;
        }
        ym_json_file = NULL;
    }
    if (ym_log_file) {
        if (fclose(ym_log_file) != 0) {
            ym_log_file = NULL;
            fprintf(stderr, "vr_host: --ym-log close failed\n");
            goto fail;
        }
        ym_log_file = NULL;
    }
    if (g_ym_log_error) {
        fprintf(stderr, "vr_host: --ym-log write failed\n");
        goto fail;
    }
    if (cmd_log_file) {
        if (fclose(cmd_log_file) != 0) {
            cmd_log_file = NULL;
            fprintf(stderr, "vr_host: --z80-cmd-log close failed\n");
            goto fail;
        }
        cmd_log_file = NULL;
    }
    if (g_cmd_log_error) {
        fprintf(stderr, "vr_host: --z80-cmd-log write failed\n");
        goto fail;
    }
#endif
#ifdef MD_SND_HOOK
    if (g_snd_ym_file) {
        if (fclose(g_snd_ym_file) != 0) {
            g_snd_ym_file = NULL;
            fprintf(stderr, "vr_host: --ym-log close failed\n");
            goto fail;
        }
        g_snd_ym_file = NULL;
    }
    if (g_snd_ym_error) {
        fprintf(stderr, "vr_host: --ym-log write failed\n");
        goto fail;
    }
#endif

    printf("{\"boot_frames\": %u, \"host_seconds\": %.4f, "
           "\"scenes_in_race\": %u, \"svp_ops_total\": %llu, "
           "\"svp_ops_interpreted\": %u, \"svp_ops_skipped\": %u, "
           "\"dram_svp_reads\": %llu, \"dram_svp_writes\": %llu, "
           "\"dram_m68k_reads\": %llu, \"dram_m68k_writes\": %llu, "
           "\"svp_rom_fetch\": %u, \"svp_rom_data\": %u, "
           "\"svp_iram_fetch\": %u, \"svp_iram_data\": %u, "
           "\"fbskip_words\": %u"
#ifdef MD_FBCHECK
           ", \"fbcheck_mismatches\": %u, \"fbcheck_svp_access\": %u"
#endif
           "}\n",
           (unsigned)boot_frames, host_seconds, (unsigned)scenes_in_race,
           (unsigned long long)g_svp_ops_total,
           (unsigned)(md_ops_interpreted(&g_md) - ops_interpreted0),
           (unsigned)(md_ops_skipped(&g_md) - ops_skipped0),
           (unsigned long long)dram_svp_reads,
           (unsigned long long)dram_svp_writes,
           (unsigned long long)dram_m68k_reads,
           (unsigned long long)dram_m68k_writes,
           (unsigned)svp_rom_fetch, (unsigned)svp_rom_data,
           (unsigned)svp_iram_fetch, (unsigned)svp_iram_data,
           (unsigned)md_fbskip_words(&g_md)
#ifdef MD_FBCHECK
           , (unsigned)g_md.fbcheck_mismatches,
           (unsigned)g_md.fbcheck_svp_access
#endif
           );
    print_unknowns(&g_md);
    free(rom);
    return 0;

fail:
    if (ram_file)
        fclose(ram_file);
    if (boot_file)
        fclose(boot_file);
    if (poly_file)
        fclose(poly_file);
    if (poly2_file)
        fclose(poly2_file);
    if (g_log_file)
        fclose(g_log_file);
    if (g_charge_file)
        fclose(g_charge_file);
    if (g_profile_file)
        fclose(g_profile_file);
#ifdef MD_PROFILE
    if (g_svp_write_file)
        fclose(g_svp_write_file);
    free(deps_words);
#endif
#ifdef MD_Z80
    if (ym_log_file)
        fclose(ym_log_file);
    if (cmd_log_file)
        fclose(cmd_log_file);
#endif
#ifdef MD_SND_HOOK
    if (g_snd_ym_file)
        fclose(g_snd_ym_file);
#endif
    free(rom);
    return 2;
}
