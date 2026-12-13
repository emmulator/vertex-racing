/*
 * svp_scene.h - a recorded scene of SVP (SSP1601) work.
 *
 * The format is our own.  It is written by tools/svp/scene_capture.py and read
 * by the reference replay and by our interpreter.  Everything is little-endian.
 *
 * FILE FORMAT (version 1)
 * -----------------------
 * Header, 64 bytes:
 *   0  4  magic "SVPS"
 *   4  2  u16 version = 1
 *   6  2  u16 header size = 64
 *   8  2  u16 start race frame (0..599)
 *  10  2  reserved = 0
 *  12  4  u32 end_ops: SVP ops executed in the scene, after the start state
 *  16  4  u32 event_count
 *  20  4  u32 write_count
 *  24  4  u32 arch_size = sizeof(svp_arch_t) = 3176
 *  28  4  u32 dram_words = 65536
 *  32 32  reserved = 0
 * Then, in order:
 *   svp_arch_t start_state
 *   svp_arch_t end_state
 *   65536 u16  DRAM at the start (word 0 first)
 *   event_count records, packed 11 bytes each:
 *       u32 op, u8 kind, u32 addr, u16 value
 *   write_count records, packed 10 bytes each:
 *       u32 op, u32 word_addr, u16 value
 *
 * `op` is the number of SVP ops executed since the scene's start when the
 * access/write happened.  Events with equal op keep their recorded order; the
 * replay must apply them after running exactly that many ops.
 *
 * Architecture state, in the terms of svpdoc.txt (notaz, 2008; credit also
 * Tasco Deluxe).  The bytes of svp_arch_t are the file bytes, so the struct
 * has no padding on a little-endian ABI; the loader checks its size.
 */
#ifndef SVP_SCENE_H
#define SVP_SCENE_H

#include <stddef.h>
#include <stdint.h>

#define SVP_SCENE_MAGIC "SVPS"
#define SVP_SCENE_VERSION 1
#define SVP_SCENE_HEADER_SIZE 64
#define SVP_SCENE_ARCH_SIZE 3176
#define SVP_SCENE_DRAM_WORDS 65536

/* Event kinds. */
#define SVP_EV_DRAM_WRITE 0 /* addr is a DRAM word index 0..0xffff */
#define SVP_EV_PORT_WRITE 1 /* addr is the 68000 byte address 0xA15000-0xA1500F */
#define SVP_EV_PORT_READ  2 /* recorded because a port read can change SVP state */

typedef struct {
    /* General registers. */
    uint16_t x;          /* X: multiplier 1 */
    uint16_t y;          /* Y: multiplier 2 */
    uint32_t a;          /* A: 32-bit accumulator (a >> 16 is the "A" word) */
    uint16_t st;         /* ST: status; bits 0-9 control, 10-15 flags */
    uint16_t stack_ptr;  /* STACK register: next push slot (0..5) */
    uint16_t stack[6];   /* the six hardware stack words */
    uint16_t pc;         /* PC: word address in IRAM/program memory */
    uint32_t p;          /* P: product X*Y*2, stored as the hardware defines it */

    /* Pointer registers r0-r7.  r0-r2 index RAM0, r4-r6 index RAM1, r3/r7 are
     * the fixed bank bases. */
    uint8_t r[8];

    /* The two 256-word internal RAM banks. */
    uint16_t ram0[256];
    uint16_t ram1[256];

    /* 1024 words of instruction RAM (IRAM), word 0 first.  The resident
     * program above word 0x3ff lives in cartridge ROM and is not repeated. */
    uint16_t iram[1024];

    /* PM0-PM4 programmable-memory access registers.  Each pmac_* entry is the
     * hardware PMAC word: low 16 bits word address, high 16 bits mode word
     * (d/s/v/n bits and address bits 16-20).  read == access through a read,
     * write == access through a write. */
    uint32_t pmac_read[5];  /* PM0..PM4 programmed for reads */
    uint32_t pmac_write[5]; /* PM0..PM4 programmed for writes */

    /* Raw PM0, PM1, PM2, XST, PM4 register values.  pm_raw[0] is the PM0
     * status word (bit0: XST written, bit1: 68000 wrote XST).  pm_raw[3] is
     * the same value as xst. */
    uint16_t pm_raw[5];
    uint16_t gr13;          /* register 13, unused by the game; kept complete */

    /* PMC: low 16 bits address word, high 16 bits mode word.  pmc_phase is
     * the sequencer phase: bit0 = address written, waiting for mode; bit1 =
     * mode written, waiting for the blind PMx access that programs PMAC. */
    uint32_t pmc;
    uint16_t pmc_phase;

    uint16_t xst;           /* XST external status word */
    uint16_t al;            /* AL: low 16 bits of the accumulator */

    /* Reference-emulator wait bookkeeping needed to resume a scene exactly:
     * 0x1000 hang, 0x2000 waiting on PM0, 0x4000 waiting on word 0x30fe06,
     * 0x8000 waiting on word 0x30fe08.  An interpreter that does not poll
     * those words may ignore this. */
    uint16_t wait_state;
} svp_arch_t;

typedef struct {
    uint32_t op;    /* SVP ops since scene start */
    uint8_t kind;   /* SVP_EV_* */
    uint32_t addr;  /* DRAM word index or 68000 port byte address */
    uint16_t value;
} svp_event_t;

typedef struct {
    uint32_t op;        /* SVP ops since scene start */
    uint32_t word_addr; /* DRAM word index */
    uint16_t value;
} svp_write_t;

typedef struct {
    uint16_t start_frame;  /* race frame in which the scene started */
    uint32_t end_ops;      /* SVP ops in the scene, after start_state */
    svp_arch_t start;
    svp_arch_t end;
    uint16_t *dram;        /* 65536 words, the DRAM at the start */
    svp_event_t *events;   /* 68000 events in recorded order */
    size_t event_count;
    svp_write_t *writes;   /* the SVP's DRAM writes in recorded order */
    size_t write_count;
} svp_scene_t;

/* Load a scene file.  Returns 0 on success, -1 on error; on error `out` is
 * zeroed and no allocation is left behind. */
int svp_scene_load(const char *path, svp_scene_t *out);

/* Release what svp_scene_load allocated and zero the struct. */
void svp_scene_free(svp_scene_t *scene);

#endif
