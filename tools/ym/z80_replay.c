/*
 * z80_replay.c - replay a vr_host --z80-cmd-log through zsnd and write the
 * YM2612 register stream in the --ym-log format.
 *
 *   z80_replay ROM CMDLOG OUT_YMLOG [FRAMES]
 *
 * The Z80 is driven line by line in md.c's frame order (line 225 through
 * line 224); records stamped (frame, line) are applied before that line
 * runs.  FRAMES defaults to 2420 (1,820 boot/menu frames plus 600 race
 * frames).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zsnd.h"

#define REPLAY_FRAMES 2420u
#define REPLAY_FRAME_START 225u

typedef struct {
    FILE *f;
    uint16_t frame;
    int error;
    const zsnd_t *z;   /* with ZSND_LINES: also log each write's line */
} ym_out_t;

/* One 5-byte --ym-log record: u16 frame, u8 part, u8 reg, u8 data. */
static void ym_write_cb(void *ctx, uint8_t part, uint8_t reg, uint8_t data)
{
    ym_out_t *o = (ym_out_t *)ctx;
    uint8_t b[5];

    b[0] = (uint8_t)(o->frame & 0xFFu);
    b[1] = (uint8_t)(o->frame >> 8);
    b[2] = part;
    b[3] = reg;
    b[4] = data;
    if (!o->f || fwrite(b, 1, sizeof(b), o->f) != sizeof(b))
        o->error = 1;
    if (o->z && o->f) {
        uint8_t l[2];

        l[0] = (uint8_t)(o->z->line & 0xFFu);
        l[1] = (uint8_t)(o->z->line >> 8);
        if (fwrite(l, 1, sizeof(l), o->f) != sizeof(l))
            o->error = 1;
    }
}

/* Returns 1 for a record, 0 at end of file, -1 for a short record. */
static int read_record(FILE *f, uint16_t *frame, uint16_t *line,
                       uint32_t *addrdata)
{
    uint8_t b[8];
    size_t n = fread(b, 1, sizeof(b), f);

    if (n == 0)
        return 0;
    if (n != sizeof(b))
        return -1;
    *frame = (uint16_t)((uint16_t)b[0] | ((uint16_t)b[1] << 8));
    *line = (uint16_t)((uint16_t)b[2] | ((uint16_t)b[3] << 8));
    *addrdata = (uint32_t)b[4] | ((uint32_t)b[5] << 8) |
                ((uint32_t)b[6] << 16) | ((uint32_t)b[7] << 24);
    return 1;
}

/* md.c's frame runs line 225 through line 224, so a record's position in its
 * frame is not its line number.  Positions are comparable across frames. */
static uint32_t record_pos(uint16_t frame, uint16_t line)
{
    return (uint32_t)frame * 262u +
           ((uint32_t)line + 262u - REPLAY_FRAME_START) % 262u;
}

static uint8_t *load_rom(const char *path, uint32_t *bytes)
{
    FILE *f = fopen(path, "rb");
    long size;
    uint8_t *buf;

    if (!f) {
        fprintf(stderr, "z80_replay: cannot open %s\n", path);
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) <= 0) {
        fprintf(stderr, "z80_replay: cannot size %s\n", path);
        fclose(f);
        return NULL;
    }
    rewind(f);
    buf = (uint8_t *)malloc((size_t)size);
    if (!buf) {
        fprintf(stderr, "z80_replay: out of memory\n");
        fclose(f);
        return NULL;
    }
    if (fread(buf, 1, (size_t)size, f) != (size_t)size) {
        fprintf(stderr, "z80_replay: cannot read %s\n", path);
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *bytes = (uint32_t)size;
    return buf;
}

int main(int argc, char **argv)
{
    const char *rom_path;
    const char *cmd_path;
    const char *out_path;
    uint32_t frames = REPLAY_FRAMES;
    uint8_t *rom;
    uint32_t rom_bytes = 0;
    FILE *cmd;
    FILE *out;
    ym_out_t ym;
    zsnd_t z;
    uint16_t rec_frame = 0;
    uint16_t rec_line = 0;
    uint32_t rec_addrdata = 0;
    int have;
    uint32_t f;
    unsigned i;
    int rc = 1;

    if (argc < 4 || argc > 5) {
        fprintf(stderr, "usage: z80_replay ROM CMDLOG OUT_YMLOG [FRAMES]\n");
        return 2;
    }
    rom_path = argv[1];
    cmd_path = argv[2];
    out_path = argv[3];
    if (argc == 5) {
        char *end = NULL;
        unsigned long v = strtoul(argv[4], &end, 0);

        if (!end || *end != '\0' || v == 0 || v > 0xFFFFu) {
            fprintf(stderr, "z80_replay: bad FRAMES %s\n", argv[4]);
            return 2;
        }
        frames = (uint32_t)v;
    }

    rom = load_rom(rom_path, &rom_bytes);
    if (!rom)
        return 2;
    cmd = fopen(cmd_path, "rb");
    if (!cmd) {
        fprintf(stderr, "z80_replay: cannot read %s\n", cmd_path);
        free(rom);
        return 2;
    }
    out = fopen(out_path, "wb");
    if (!out) {
        fprintf(stderr, "z80_replay: cannot write %s\n", out_path);
        fclose(cmd);
        free(rom);
        return 2;
    }

    ym.f = out;
    ym.frame = 0;
    ym.error = 0;
    zsnd_init(&z, rom, rom_bytes, ym_write_cb, &ym);
    /* Test switches: ZSND_LINES=1 adds the line of each write to the log
     * (7-byte records); ZSND_DEFER=1 puts the lines off as the cartridge
     * does.  The two logs must be the same with and without ZSND_DEFER. */
    ym.z = getenv("ZSND_LINES") ? &z : NULL;

    have = read_record(cmd, &rec_frame, &rec_line, &rec_addrdata);
    if (have < 0) {
        fprintf(stderr, "z80_replay: %s is not a whole record stream\n",
                cmd_path);
        goto done;
    }
    for (f = 0; f < frames; f++) {
        ym.frame = (uint16_t)f;
        for (i = 0; i < 262u; i++) {
            uint16_t line = (uint16_t)((i + REPLAY_FRAME_START) % 262u);
            uint32_t now = f * 262u + i;

            while (have > 0 &&
                   record_pos(rec_frame, rec_line) <= now) {
                z.line = line;
                zsnd_m68k_write(&z, rec_addrdata >> 8,
                                (uint8_t)(rec_addrdata & 0xFFu));
                have = read_record(cmd, &rec_frame, &rec_line,
                                   &rec_addrdata);
                if (have < 0) {
                    fprintf(stderr, "z80_replay: short record in %s\n",
                            cmd_path);
                    goto done;
                }
            }
            if (getenv("ZSND_DEFER"))
                zsnd_defer_line(&z, line);
            else
                zsnd_run_line(&z, line);
        }
        zsnd_sync(&z);
    }

    /* Test switch: ZSND_STATE=FILE writes the sound side's final state. */
    if (getenv("ZSND_STATE")) {
        uint32_t zn = zsnd_state_bytes();
        uint8_t *sb = (uint8_t *)malloc(zn);
        FILE *sf = fopen(getenv("ZSND_STATE"), "wb");

        if (sb && sf) {
            zsnd_save(&z, sb);
            fwrite(sb, 1, zn, sf);
        }
        if (sf)
            fclose(sf);
        free(sb);
    }

    if (ferror(cmd)) {
        fprintf(stderr, "z80_replay: read failed on %s\n", cmd_path);
        goto done;
    }
    if (ym.error) {
        fprintf(stderr, "z80_replay: write failed on %s\n", out_path);
        goto done;
    }
    rc = 0;

done:
    if (fclose(out) != 0) {
        fprintf(stderr, "z80_replay: close failed on %s\n", out_path);
        rc = 1;
    }
    fclose(cmd);
    free(rom);
    return rc;
}
