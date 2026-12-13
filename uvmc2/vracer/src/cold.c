/*
 * cold.c - the words the cold-code file and the image must agree on.
 *
 * `vr_code_hash` is the FNV-1a-32 of vertex-racing/CODE150.DAT (or CODE300.DAT) as
 * the build wrote it; code_section.py fills it in after the link.  main.c
 * reads it through an extern declaration, so the compiler cannot fold the
 * value into the check.  `vr_code_build_id` lives in the cold section itself,
 * so the 150 and 300 MHz files cannot be identical.
 */
#include <stdint.h>

#ifndef VR_CODE_HASH
#define VR_CODE_HASH 0u
#endif
#ifndef UVM2_SYS_MHZ
#define UVM2_SYS_MHZ 150
#endif

__attribute__((used))
const uint32_t vr_code_hash = VR_CODE_HASH;

__attribute__((used, section(".coldcode")))
const uint32_t vr_code_build_id = UVM2_SYS_MHZ;

/* ------------------------------------------------------------------ */
/* task 103: the .SND companion of the race-start .STA                */
/* ------------------------------------------------------------------ */
#if VR_SOUND
#include "md.h"
#include "zsnd.h"
#include "fm.h"
#include "uvm2_psram.h"
#include "uvm2_sd.h"
#include "uvm2_jack.h"

#define VR_SND_STATE_OFF 0x510000u
#define VR_SND_STATE_MAX 0x4000u
#define COLD_SND __attribute__((section(".coldcode.snd")))

/* main.c owns the live sound side and the .STA path choice. */
extern zsnd_t g_zsnd;
extern fm_t g_fm;
void snd_c1_drain(void);
extern void snd_ym_write(void *ctx, uint8_t part, uint8_t reg, uint8_t data);
extern const char *state_path(void);

/* The linker's --wrap renames the callers to __wrap_*; the original symbols
 * are available as __real_*. */
void __real_md_save_state(const md_t *m, uint8_t *out);
int __real_md_load_state(md_t *m, const uint8_t *in, uint32_t n);
int __real_uvm2_sd_write(const char *path, const unsigned char *data,
                         uint32_t n);

/* The .STA buffer stashed by the md_save_state() wrapper, for the
 * uvm2_sd_write() wrapper to turn into the .SND after the .STA write. */
static const uint8_t *g_save_buf;
static uint32_t g_save_n;

static void COLD_SND snd_put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t COLD_SND snd_get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int COLD_SND snd_streq(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

/* "vertex-racing/RACEA.STA" -> "vertex-racing/RACEA.SND", the same name the .STA has. */
static void COLD_SND snd_sound_path(char *dst)
{
    const char *p = state_path();
    uint32_t n = 0;

    while (p[n] != '\0' && n < 31u) {
        dst[n] = p[n];
        n++;
    }
    dst[n] = '\0';
    if (n >= 4u && dst[n - 4u] == '.' && dst[n - 3u] == 'S' &&
        dst[n - 2u] == 'T' && dst[n - 1u] == 'A') {
        dst[n - 3u] = 'S';
        dst[n - 2u] = 'N';
        dst[n - 1u] = 'D';
    }
}

static uint32_t COLD_SND snd_fnv1a(const uint8_t *p, uint32_t n)
{
    uint32_t h = 2166136261u;

    while (n-- != 0u) {
        h ^= *p++;
        h *= 16777619u;
    }
    return h;
}

static void COLD_SND sound_reset(md_t *m)
{
    snd_c1_drain();
    zsnd_init(&g_zsnd, m->rom, m->rom_bytes, snd_ym_write, NULL);
    fm_init(&g_fm, UVM2_JACK_RATE);
}

/* magic "VSN1", u32 version 1, u32 FNV-1a-32 of the .STA bytes, then the
 * zsnd and fm blobs. */
static int COLD_SND save_sound_file(const uint8_t *sta, uint32_t n)
{
    uint8_t *buf = (uint8_t *)(uintptr_t)(UVM2_PSRAM_NO_CACHE +
                                         VR_SND_STATE_OFF);
    char path[32];
    uint32_t zn = zsnd_state_bytes();
    uint32_t fn = fm_state_bytes();
    uint32_t total = 12u + zn + fn;

    if (total > VR_SND_STATE_MAX)
        return -1;
    snd_sound_path(path);
    buf[0] = 'V';
    buf[1] = 'S';
    buf[2] = 'N';
    buf[3] = '1';
    snd_put_le32(buf + 4, 1u);
    snd_put_le32(buf + 8, snd_fnv1a(sta, n));
    snd_c1_drain();
    zsnd_save(&g_zsnd, buf + 12);
    fm_save(&g_fm, buf + 12 + zn);
    return uvm2_sd_write(path, buf, total) ? 0 : -1;
}

/* Load only a .SND whose size is this build's and whose hash is the loaded
 * .STA's; the caller resets the sound side on any failure. */
static int COLD_SND load_sound_file(const uint8_t *sta, uint32_t n)
{
    uint8_t *buf = (uint8_t *)(uintptr_t)(UVM2_PSRAM_NO_CACHE +
                                         VR_SND_STATE_OFF);
    uvm2_sd_file f;
    char path[32];
    uint32_t zn = zsnd_state_bytes();
    uint32_t fn = fm_state_bytes();
    uint32_t total = 12u + zn + fn;
    uint32_t got = 0;

    snd_sound_path(path);
    if (total > VR_SND_STATE_MAX || !uvm2_sd_open(path, &f))
        return -1;
    if (f.len != total) {
        uvm2_sd_close(&f);
        return -1;
    }
    while (got < total) {
        uint32_t chunk = total - got;
        uint32_t r;

        if (chunk > 4096u)
            chunk = 4096u;
        r = uvm2_sd_next(&f, buf + got, chunk);
        if (r == 0u)
            break;
        got += r;
    }
    uvm2_sd_close(&f);
    snd_c1_drain();
    if (got != total || buf[0] != 'V' || buf[1] != 'S' ||
        buf[2] != 'N' || buf[3] != '1' ||
        snd_get_le32(buf + 4) != 1u ||
        snd_get_le32(buf + 8) != snd_fnv1a(sta, n) ||
        zsnd_load(&g_zsnd, buf + 12, zn) != 0 ||
        fm_load(&g_fm, buf + 12 + zn, fn) != 0)
        return -1;
    return 0;
}

/* The linker wraps these three: md_save_state() only stashes the bytes,
 * uvm2_sd_write() writes the .SND right after the .STA, and
 * md_load_state() restores the sound side after a successful .STA load. */
void COLD_SND __wrap_md_save_state(const md_t *m, uint8_t *out);
void COLD_SND __wrap_md_save_state(const md_t *m, uint8_t *out)
{
    __real_md_save_state(m, out);
    g_save_buf = out;
    g_save_n = md_state_size();
}

int COLD_SND __wrap_uvm2_sd_write(const char *path, const unsigned char *data,
                                  uint32_t n);
int COLD_SND __wrap_uvm2_sd_write(const char *path, const unsigned char *data,
                                  uint32_t n)
{
    int rc = __real_uvm2_sd_write(path, data, n);

    if (rc && g_save_buf && n == g_save_n &&
        snd_streq(path, state_path())) {
        if (save_sound_file(g_save_buf, g_save_n) != 0)
            rc = 0;
        g_save_buf = NULL;
        g_save_n = 0;
    }
    return rc;
}

int COLD_SND __wrap_md_load_state(md_t *m, const uint8_t *in, uint32_t n);
int COLD_SND __wrap_md_load_state(md_t *m, const uint8_t *in, uint32_t n)
{
    int rc = __real_md_load_state(m, in, n);

    if (rc == 0) {
        /* A start-up card read can come back corrupt; the .SND is hashed
         * against the .STA, so a failed check is read again. */
        int t, ok = load_sound_file(in, n);

        for (t = 1; ok != 0 && t < 5; t++)
            ok = load_sound_file(in, n);
        if (ok != 0)
            sound_reset(m);
    }
    return rc;
}
#endif /* VR_SOUND */
