/*
 * Reference replay for the recorded SVP scenes.
 *
 * Compiles the emulator's own SVP core (local/gpgx) against a tiny shim,
 * restores each scene's start state, feeds the recorded 68000 events at their
 * op stamps, and compares the core's DRAM writes and end state with the
 * recording.  Prints one line per mismatching scene, then "match M/N".
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <glob.h>

#include "svp_scene.h"
#include "svp_trace.h"
#include "shared.h"

/* Provided by the SVP core. */
extern unsigned long long svp_ops;
extern unsigned long long svp_cyc_used;
extern unsigned long long svp_op_stop;
extern unsigned int svp_dramw_head;
extern unsigned long long svp_dramw_count;

typedef struct {
    unsigned long long op;
    unsigned int addr;
    unsigned short value;
    unsigned short pad;
} svp_dramw_entry_t;
extern svp_dramw_entry_t svp_dramw_ring[];

/* Globals the SVP core expects from the emulator. */
svp_t *svp;
cart_t cart;
unsigned int svp_m68k_frame;

static svp_t svp_storage;

static int load_rom(const char *path)
{
    FILE *f = fopen(path, "rb");
    size_t n;
    long sz;
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) <= 0 ||
        (size_t)sz > sizeof(cart.rom)) {
        fclose(f);
        return -1;
    }
    rewind(f);
    n = fread(cart.rom, 1, (size_t)sz, f);
    fclose(f);
    if (n != (size_t)sz) return -1;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    for (size_t i = 0; i + 1 < n; i += 2) {
        unsigned char t = cart.rom[i];
        cart.rom[i] = cart.rom[i + 1];
        cart.rom[i + 1] = t;
    }
#endif
    /* Resident SVP program lives at ROM byte 0x800 onward, as in the core. */
    memcpy(svp->iram_rom + 0x800, cart.rom + 0x800, sizeof(svp->iram_rom) - 0x800);
    return 0;
}

static void set_arch(const svp_arch_t *a)
{
    ssp1601_t *s = &svp->ssp1601;
    int i;

    ssp1601_reset(s);          /* sets the core's static ssp pointer */
    memset(s, 0, sizeof(*s));
    s->gr[SSP_GR0].v = 0xffff0000;

    s->gr[SSP_X].byte.h = a->x;
    s->gr[SSP_Y].byte.h = a->y;
    s->gr[SSP_A].v = a->a;
    s->gr[SSP_ST].byte.h = a->st;
    s->gr[SSP_STACK].byte.h = a->stack_ptr;
    memcpy(s->stack, a->stack, sizeof(a->stack));
    s->gr[SSP_PC].byte.h = a->pc;
    s->gr[SSP_P].v = a->p;
    memcpy(s->ptr.r, a->r, sizeof(a->r));
    memcpy(s->mem.bank.RAM0, a->ram0, sizeof(a->ram0));
    memcpy(s->mem.bank.RAM1, a->ram1, sizeof(a->ram1));
    for (i = 0; i < 5; i++) {
        s->pmac[0][i] = a->pmac_read[i];
        s->pmac[1][i] = a->pmac_write[i];
        s->gr[SSP_PM0 + i].byte.h = a->pm_raw[i];
    }
    s->pmac[0][5] = s->pmac[1][5] = 0;
    s->gr[13].byte.h = a->gr13;
    s->gr[SSP_PMC].v = a->pmc;
    s->gr[SSP_XST].byte.h = a->xst;
    s->gr[SSP_A].byte.l = a->al;
    s->emu_status = (unsigned int)(a->pmc_phase | a->wait_state);

    memcpy(svp->iram_rom, a->iram, sizeof(a->iram));
}

static void run_to(unsigned long long target)
{
    while (svp_ops < target) {
        unsigned long long before = svp_ops;
        svp_op_stop = target;
        ssp1601_run(1 << 30);
        svp_op_stop = 0;
        if (svp_ops == before)
            break;
    }
}

static void apply_event(const svp_event_t *e)
{
    if (e->kind == SVP_EV_DRAM_WRITE) {
        ((unsigned short *)svp->dram)[e->addr & 0xffff] = e->value;
        /* The 68000 writing a sync word releases the emulator's tight loop. */
        if (e->value) {
            unsigned int byte_addr = (e->addr & 0xffff) << 1;
            if (byte_addr == 0x30fe06)
                svp->ssp1601.emu_status &= ~0x4000u;
            else if (byte_addr == 0x30fe08)
                svp->ssp1601.emu_status &= ~0x8000u;
        }
    } else if (e->kind == SVP_EV_PORT_WRITE) {
        /* Same effect as the emulator's ctrl_io_write_word case 0x50. */
        if (!(e->addr & 0xFD)) {
            svp->ssp1601.gr[SSP_XST].byte.h = e->value;
            svp->ssp1601.gr[SSP_PM0].byte.h |= 2;
            svp->ssp1601.emu_status &= ~0x2000u;
        }
    } else if (e->kind == SVP_EV_PORT_READ) {
        /* A read of 0xA15004/5/6/7 returns PM0 and clears its bit 0. */
        if ((e->addr & 0xFE) == 0x04)
            svp->ssp1601.gr[SSP_PM0].byte.h &= ~1;
    }
}

static int compare_state(const svp_arch_t *want, unsigned int *first_op,
                         char *why, size_t why_len)
{
    const ssp1601_t *s = &svp->ssp1601;
    const unsigned short *iram = (const unsigned short *)svp->iram_rom;
    int i;
    uint32_t p = (uint32_t)((int32_t)(int16_t)want->x * (int16_t)want->y * 2);

#define DIFF(field, got, exp) do { \
    if ((got) != (exp)) { \
        snprintf(why, why_len, "%s (replay %llu, recording %llu)", field, \
                 (unsigned long long)(got), (unsigned long long)(exp)); \
        return 1; \
    } \
} while (0)

    DIFF("X", s->gr[SSP_X].byte.h, want->x);
    DIFF("Y", s->gr[SSP_Y].byte.h, want->y);
    DIFF("A", s->gr[SSP_A].v, want->a);
    DIFF("ST", s->gr[SSP_ST].byte.h, want->st);
    DIFF("STACK pointer", s->gr[SSP_STACK].byte.h, want->stack_ptr);
    for (i = 0; i < 6; i++) {
        if (s->stack[i] != want->stack[i]) {
            snprintf(why, why_len, "stack[%d] (replay %04x, recording %04x)",
                     i, s->stack[i], want->stack[i]);
            return 1;
        }
    }
    DIFF("PC", s->gr[SSP_PC].byte.h, want->pc);
    DIFF("P", s->gr[SSP_P].v, p);
    for (i = 0; i < 8; i++) {
        if (s->ptr.r[i] != want->r[i]) {
            snprintf(why, why_len, "r%d (replay %02x, recording %02x)",
                     i, s->ptr.r[i], want->r[i]);
            return 1;
        }
    }
    for (i = 0; i < 256; i++) {
        if (s->mem.bank.RAM0[i] != want->ram0[i]) {
            snprintf(why, why_len, "RAM0[%02x] (replay %04x, recording %04x)",
                     i, s->mem.bank.RAM0[i], want->ram0[i]);
            return 1;
        }
        if (s->mem.bank.RAM1[i] != want->ram1[i]) {
            snprintf(why, why_len, "RAM1[%02x] (replay %04x, recording %04x)",
                     i, s->mem.bank.RAM1[i], want->ram1[i]);
            return 1;
        }
    }
    for (i = 0; i < 1024; i++) {
        if (iram[i] != want->iram[i]) {
            snprintf(why, why_len, "IRAM[%03x] (replay %04x, recording %04x)",
                     i, iram[i], want->iram[i]);
            return 1;
        }
    }
    for (i = 0; i < 5; i++) {
        if (s->pmac[0][i] != want->pmac_read[i]) {
            snprintf(why, why_len, "PM%d read PMAC (replay %08x, recording %08x)",
                     i, s->pmac[0][i], want->pmac_read[i]);
            return 1;
        }
        if (s->pmac[1][i] != want->pmac_write[i]) {
            snprintf(why, why_len, "PM%d write PMAC (replay %08x, recording %08x)",
                     i, s->pmac[1][i], want->pmac_write[i]);
            return 1;
        }
        if (s->gr[SSP_PM0 + i].byte.h != want->pm_raw[i]) {
            snprintf(why, why_len, "PM%d raw (replay %04x, recording %04x)",
                     i, s->gr[SSP_PM0 + i].byte.h, want->pm_raw[i]);
            return 1;
        }
    }
    DIFF("gr13", s->gr[13].byte.h, want->gr13);
    DIFF("PMC", s->gr[SSP_PMC].v, want->pmc);
    DIFF("PMC phase", s->emu_status & 3u, want->pmc_phase & 3u);
    DIFF("XST", s->gr[SSP_XST].byte.h, want->xst);
    DIFF("AL", s->gr[SSP_A].byte.l, want->al);
    DIFF("wait state", s->emu_status & 0xf000u, want->wait_state & 0xf000u);
#undef DIFF
    (void)first_op;
    return 0;
}

static int replay_scene(const svp_scene_t *sc, char *why, size_t why_len,
                        unsigned int *first_op)
{
    size_t ei = 0, wi;
    unsigned long long got;

    set_arch(&sc->start);
    memcpy(svp->dram, sc->dram, (size_t)SVP_SCENE_DRAM_WORDS * 2);
    svp_ops = 0;
    svp_cyc_used = 0;
    svp_op_stop = 0;
    svp_dramw_head = 0;
    svp_dramw_count = 0;

    while (ei < sc->event_count) {
        unsigned long long target = sc->events[ei].op;
        if (target > svp_ops) {
            run_to(target);
            if (svp_ops < target) {
                *first_op = (unsigned int)svp_ops;
                snprintf(why, why_len, "stopped at op %llu before event at op %llu",
                         (unsigned long long)svp_ops, (unsigned long long)target);
                return 1;
            }
        } else if (target < svp_ops) {
            *first_op = (unsigned int)target;
            snprintf(why, why_len, "event op %llu is behind replay op %llu",
                     (unsigned long long)target, (unsigned long long)svp_ops);
            return 1;
        }
        while (ei < sc->event_count && sc->events[ei].op == svp_ops) {
            apply_event(&sc->events[ei]);
            ei++;
        }
    }

    if (svp_ops < sc->end_ops)
        run_to(sc->end_ops);
    if (svp_ops != sc->end_ops) {
        *first_op = (unsigned int)svp_ops;
        snprintf(why, why_len, "end op %llu, replay reached %llu",
                 (unsigned long long)sc->end_ops, (unsigned long long)svp_ops);
        return 1;
    }

    got = svp_dramw_count;
    if (got != sc->write_count) {
        *first_op = sc->write_count < got ? sc->writes[sc->write_count ? sc->write_count - 1 : 0].op
                                          : sc->writes[(size_t)got].op;
        snprintf(why, why_len, "SVP DRAM writes: replay %llu, recording %llu",
                 (unsigned long long)got, (unsigned long long)sc->write_count);
        return 1;
    }
    for (wi = 0; wi < sc->write_count; wi++) {
        const svp_dramw_entry_t *w = &svp_dramw_ring[wi];
        if (w->op != sc->writes[wi].op || w->addr != sc->writes[wi].word_addr ||
            w->value != sc->writes[wi].value) {
            *first_op = (unsigned int)w->op;
            snprintf(why, why_len,
                     "DRAM write %llu: replay op %llu addr %04x val %04x, recording op %u addr %04x val %04x",
                     (unsigned long long)wi, w->op, w->addr, w->value,
                     sc->writes[wi].op, sc->writes[wi].word_addr, sc->writes[wi].value);
            return 1;
        }
    }

    {
        unsigned int unused = 0;
        if (compare_state(&sc->end, &unused, why, why_len)) {
            *first_op = sc->end_ops;
            return 1;
        }
    }
    return 0;
}

static void capture_arch(svp_arch_t *a)
{
    const ssp1601_t *s = &svp->ssp1601;
    const unsigned short *iram = (const unsigned short *)svp->iram_rom;
    int i;

    memset(a, 0, sizeof(*a));
    a->pc = s->gr[SSP_PC].byte.h;
    a->x = s->gr[SSP_X].byte.h;
    a->y = s->gr[SSP_Y].byte.h;
    a->a = s->gr[SSP_A].v;
    a->st = s->gr[SSP_ST].byte.h;
    a->stack_ptr = s->gr[SSP_STACK].byte.h;
    for (i = 0; i < 6; i++)
        a->stack[i] = s->stack[i];
    /* P is architecturally X*Y*2; the core keeps a lazy register copy. */
    a->p = (uint32_t)((int32_t)(int16_t)a->x * (int32_t)(int16_t)a->y * 2);
    for (i = 0; i < 8; i++)
        a->r[i] = s->ptr.r[i];
    for (i = 0; i < 256; i++) {
        a->ram0[i] = s->mem.bank.RAM0[i];
        a->ram1[i] = s->mem.bank.RAM1[i];
    }
    for (i = 0; i < 1024; i++)
        a->iram[i] = iram[i];
    for (i = 0; i < 5; i++) {
        a->pmac_read[i] = s->pmac[0][i];
        a->pmac_write[i] = s->pmac[1][i];
        a->pm_raw[i] = s->gr[SSP_PM0 + i].byte.h;
    }
    a->gr13 = s->gr[13].byte.h;
    a->pmc = s->gr[SSP_PMC].v;
    a->pmc_phase = s->emu_status & 3u;
    a->xst = s->gr[SSP_XST].byte.h;
    a->al = s->gr[SSP_A].byte.l;
    a->wait_state = s->emu_status & 0xf000u;
}

static void put32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static int write_trace_header(FILE *f)
{
    uint8_t h[SVP_TRACE_HEADER_SIZE];

    memcpy(h, SVP_TRACE_MAGIC, 4);
    put32le(h + 4, SVP_TRACE_VERSION);
    put32le(h + 8, (uint32_t)sizeof(svp_trace_rec_t));
    return fwrite(h, 1, sizeof(h), f) == sizeof(h) ? 0 : -1;
}

static int parse_u32(const char *s, uint32_t *out)
{
    char *end;
    unsigned long v;

    if (!s || !*s || *s == '-')
        return -1;
    errno = 0;
    v = strtoul(s, &end, 0);
    if (errno || *end || v > UINT32_MAX)
        return -1;
    *out = (uint32_t)v;
    return 0;
}

static int trace_scene(const svp_scene_t *sc, uint32_t from, uint32_t count,
                       const char *out)
{
    const uint64_t first = (uint64_t)from + 1;
    const uint64_t stop = (uint64_t)from + count;
    svp_trace_rec_t rec;
    svp_arch_t a;
    FILE *f;
    size_t ei = 0;
    uint32_t written = 0;

    set_arch(&sc->start);
    memcpy(svp->dram, sc->dram, (size_t)SVP_SCENE_DRAM_WORDS * 2);
    svp_ops = 0;
    svp_cyc_used = 0;
    svp_op_stop = 0;
    svp_dramw_head = 0;
    svp_dramw_count = 0;

    f = fopen(out, "wb");
    if (!f) {
        fprintf(stderr, "ref_replay: cannot write %s\n", out);
        return 2;
    }
    if (write_trace_header(f) != 0) {
        fprintf(stderr, "ref_replay: cannot write trace header to %s\n", out);
        fclose(f);
        return 2;
    }

    /* Events stamped op 0 happen before the first op. */
    while (ei < sc->event_count && sc->events[ei].op == 0) {
        apply_event(&sc->events[ei]);
        ei++;
    }

    for (;;) {
        unsigned long long before;

        if (svp_ops >= sc->end_ops) {
            /* Keep the normal mode's ordering for events at the last op. */
            while (ei < sc->event_count && sc->events[ei].op == svp_ops) {
                apply_event(&sc->events[ei]);
                ei++;
            }
            break;
        }
        if (svp_ops >= stop)
            break;

        before = svp_ops;
        ssp1601_run(1);
        if (svp_ops == before) {
            fprintf(stderr, "ref_replay: trace stalled at op %llu\n",
                    (unsigned long long)svp_ops);
            fclose(f);
            return 2;
        }
        if (ei < sc->event_count && sc->events[ei].op < svp_ops) {
            fprintf(stderr,
                    "ref_replay: trace event at op %u is behind replay op %llu\n",
                    sc->events[ei].op, (unsigned long long)svp_ops);
            fclose(f);
            return 2;
        }
        while (ei < sc->event_count && sc->events[ei].op == svp_ops) {
            apply_event(&sc->events[ei]);
            ei++;
        }

        if (svp_ops >= first && svp_ops <= stop) {
            capture_arch(&a);
            svp_trace_fill(&rec, (uint32_t)svp_ops, &a);
            if (fwrite(&rec, 1, sizeof(rec), f) != sizeof(rec)) {
                fprintf(stderr, "ref_replay: cannot write trace record to %s\n",
                        out);
                fclose(f);
                return 2;
            }
            written++;
        }
    }

    if (fclose(f) != 0) {
        fprintf(stderr, "ref_replay: cannot close %s\n", out);
        return 2;
    }
    if (written != count) {
        fprintf(stderr,
                "ref_replay: trace wrote %u/%u records (scene ends at op %u)\n",
                written, count, sc->end_ops);
        return 2;
    }
    return 0;
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "local/engine/svpscenes";
    const char *rom = getenv("ROM");
    char rom_default[4096];
    char pattern[4096];
    glob_t g;
    int total = 0, matched = 0;
    size_t i;

    if (!rom) {
        const char *home = getenv("HOME");
        snprintf(rom_default, sizeof(rom_default), "%s/ROMs/genesis/Virtua Racing (USA).md",
                 home ? home : "");
        rom = rom_default;
    }

    if (argc > 1 && strcmp(argv[1], "--trace") == 0) {
        svp_scene_t sc;
        uint32_t from, count;
        int rc;

        if (argc != 6) {
            fprintf(stderr,
                    "usage: %s [SCENE_DIR]\n"
                    "       %s --trace SCENE_FILE FROM COUNT OUT\n",
                    argv[0], argv[0]);
            return 2;
        }
        if (parse_u32(argv[3], &from) != 0 || parse_u32(argv[4], &count) != 0 ||
            (uint64_t)from + count > UINT32_MAX) {
            fprintf(stderr, "ref_replay: bad trace window '%s' '%s'\n",
                    argv[3], argv[4]);
            return 2;
        }

        svp = &svp_storage;
        memset(&svp_storage, 0, sizeof(svp_storage));
        if (load_rom(rom) != 0) {
            fprintf(stderr, "ref_replay: cannot read ROM %s\n", rom);
            return 2;
        }
        if (svp_scene_load(argv[2], &sc) != 0) {
            fprintf(stderr, "ref_replay: cannot load scene %s\n", argv[2]);
            return 2;
        }
        rc = trace_scene(&sc, from, count, argv[5]);
        svp_scene_free(&sc);
        return rc;
    }

    svp = &svp_storage;
    memset(&svp_storage, 0, sizeof(svp_storage));
    if (load_rom(rom) != 0) {
        fprintf(stderr, "ref_replay: cannot read ROM %s\n", rom);
        return 2;
    }

    snprintf(pattern, sizeof(pattern), "%s/scene_*.bin", dir);
    memset(&g, 0, sizeof(g));
    if (glob(pattern, 0, NULL, &g) != 0) {
        fprintf(stderr, "ref_replay: no scene files in %s\n", dir);
        return 2;
    }

    for (i = 0; i < g.gl_pathc; i++) {
        svp_scene_t sc;
        char why[256];
        unsigned int first_op = 0;

        total++;
        if (svp_scene_load(g.gl_pathv[i], &sc) != 0) {
            printf("%s: cannot load\n", g.gl_pathv[i]);
            continue;
        }
        memset(why, 0, sizeof(why));
        if (replay_scene(&sc, why, sizeof(why), &first_op)) {
            printf("%s: first difference at op %u: %s\n",
                   g.gl_pathv[i], first_op, why);
        } else {
            matched++;
        }
        svp_scene_free(&sc);
    }

    globfree(&g);
    printf("match %d/%d\n", matched, total);
    return matched == total ? 0 : 1;
}
