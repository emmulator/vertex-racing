# vracer: the live engine as a UVMC2 .um2 (first build: runs, not fast).
#
# Targets, from the same sources:
#   make -C uvmc2/vracer vracer  -> build_uvm2/vertex-racing.um2 (300 MHz, 50 Hz,
#                                   sound; the main build, also `all`)
#   make -C uvmc2/vracer sndvar  -> a named variant of the main build
#
# The ROM is the user's own vertex-racing/VR.MD on the card, never in the image.
# Reuses engine/ (SVP, Genesis/SVP machine, vector converter) unchanged except
# for the external-memory and timing hooks in engine/genesis/md.*; the PC
# build (make -C engine host) keeps its own static DRAM and table.
#
# Memory rule: all code stays in SRAM.  The 2 MB ROM, its host-order word
# image, the 64K-word DRAM and Musashi's dispatch/cycle tables live in PSRAM
# (the first two read through the XIP cache, the mutable DRAM through the
# uncached alias); Musashi's dispatch becomes a pointer table so its 256 KB
# can move out of SRAM.  The command list also lives in PSRAM.

-include $(CURDIR)/local.mk
-include $(abspath $(CURDIR)/../local.mk)

UVMC2_SDK   ?= $(abspath $(CURDIR)/../../third_party/uvmc2-sdk)
UVM2_SDK    ?= $(UVMC2_SDK)/uvm2-sdk
VPY_C_SDK   ?= $(UVMC2_SDK)/vpy-c
PICO_SDK_PATH ?= $(abspath $(CURDIR)/../../third_party/pico-sdk)
PITREX_INC ?= $(UVMC2_SDK)/pitrex-sim/include
export PICO_SDK_PATH
# The pico-sdk's binary info embeds __DATE__, so a build on another day would
# change the image.  The task-75 gate compares the four default-build files
# to cf053ee's build of 2026-11-23; pin the date so the comparison is
# reproducible.  An external SOURCE_DATE_EPOCH still wins.
SOURCE_DATE_EPOCH ?= 1795435200
export SOURCE_DATE_EPOCH
PICO_SDK_WANT = 2.2.0

ENGINE   := $(abspath $(CURDIR)/../../engine)
MUSASHI  := $(abspath $(CURDIR)/../../third_party/musashi)
# Build-time translation of the ROM's geometry overlay (engine/Makefile's
# xlat target writes it here).  ROM-derived, like local/.
XLAT_GEOM := $(ENGINE)/build/xlat/geom

UVM2_NAME ?= vertex-racing
UVM2_BUILD ?= build_uvm2
UVM2_CC   = arm-none-eabi-gcc
HOSTCC   ?= cc

# Musashi's dispatch and cycle tables are written at run time, so they are
# pointers set by m68k_relocate_tables() before m68k_init().  The postprocess
# below changes the generated definitions and the CPU's externs; the PC build
# uses the unmodified third_party sources.
GEN := $(UVM2_BUILD)/m68k

UVM2_SRCS = src/main.c src/draw_block.c src/cold.c src/autocut.c \
            $(VPY_C_SDK)/vpy.c \
            $(ENGINE)/genesis/md.c $(ENGINE)/genesis/md_state.c \
            $(ENGINE)/svp/svp_dsp.c \
            $(ENGINE)/svp/svp_packets.c $(ENGINE)/vector/vec.c \
            $(GEN)/m68kops.c $(GEN)/m68kcpu.c src/m68k_profile.c \
            $(MUSASHI)/softfloat/softfloat.c

UVM2_DEPS = $(GEN)/m68kops.c $(GEN)/m68kops.h $(GEN)/m68kcpu.c $(GEN)/m68kconf_force.h

UVM2_CFLAGS = -mthumb -mcpu=cortex-m33 -mfloat-abi=softfp -ffreestanding -O2 -std=gnu11 \
              -DVPY_SB_MAX=16 \
              -ffunction-sections -fdata-sections -DVPY_RP2350 -Wall -Wextra \
              -DMD_NO_STATIC_MEMORY -DVR_SKIP=$(VR_SKIP) -DM68K_INSTRUCTION_HOOK=M68K_OPT_ON \
              -Isrc -I$(VPY_C_SDK)/include -I$(PITREX_INC) -I$(UVM2_SDK) \
              -I$(ENGINE) -I$(ENGINE)/svp -I$(ENGINE)/genesis -I$(ENGINE)/vector \
              -I$(MUSASHI) -I$(GEN)

# The geometry translation is built by engine/Makefile's xlat target from the
# user's own ROM and included only when make is given ROM=...; without it the
# image is interpreter-only, as before.  The generated source is build output
# under engine/build (git-ignored), never committed or shared, like local/.
ifneq ($(strip $(ROM)),)
UVM2_CFLAGS += -DSVP_XLAT -I$(XLAT_GEOM)
UVM2_SRCS += src/xlat_geom.c
UVM2_DEPS += $(XLAT_GEOM)/svp_xlat.c
endif

ifeq ($(VEC_PROFILE),1)
UVM2_CFLAGS += -DVEC_PROFILE
endif

# Task 85: both builds run at 60 Hz (the Genesis's own rate); UVM2_HZ=N
# overrides both.
UVM2_HZ ?= 60
VR_SKIP ?= 1
# Task 76: run the SVP once every VR_SVP_BATCH scanlines.  The console default
# is 32 (speed over exactness); 1 restores the exact per-line schedule.
VR_SVP_BATCH ?= 32
UVM2_CFLAGS += -DVR_SVP_BATCH=$(VR_SVP_BATCH)
# Task 77: the two-core pipeline.  1 (the default) moves vec_convert() and
# draw() to core 1 through the SDK's worker mode; 0 keeps today's single-core
# path, for bisecting on the console.  The worker mode needs both flags in
# the SDK's sources and the game's, which UVM2_CFLAGS reaches through
# UVM2_GAME_DEFS.
VR_DUAL ?= 1
UVM2_CFLAGS += -DVR_DUAL=$(VR_DUAL)
ifeq ($(VR_DUAL),1)
UVM2_CFLAGS += -DUVM2_CORE0_WORKER -DUVM2_WORKER_STREAM
endif
# Task 81: one new picture every VR_BEAT display passes.  Default 4 at
# 300 MHz (4 passes at 60 Hz = 66.7 ms, 15 pictures/s, 60 emulated frames/s)
# and 6 at 150 MHz (6 passes at 60 Hz = 100 ms, 10 pictures/s, 40 emulated
# frames/s); VR_BEAT=N overrides both.  VR_WORKER_BUDGET_US bounds one worker
# call's conversion so it returns before the pass's stream ends.
VR_BEAT ?= $(if $(filter 300,$(UVM2_SYS_MHZ)),4,6)
VR_WORKER_BUDGET_US ?= 15000
UVM2_CFLAGS += -DVR_BEAT=$(VR_BEAT) -DVR_WORKER_BUDGET_US=$(VR_WORKER_BUDGET_US)
# Task 85: automatic detail.  VR_CUT_START=auto (the default) starts the race
# in auto, where core 1 adjusts the cutoff per picture; VR_CUT_START=N starts
# at a fixed N px^2.  Buttons 3+4 cycle auto/0/4/16/32/64.
VR_CUT_START ?= auto
ifeq ($(VR_CUT_START),auto)
UVM2_CFLAGS += -DVR_CUT_START=-1
else
UVM2_CFLAGS += -DVR_CUT_START=$(VR_CUT_START)
endif
# Task 90: road edges at full brightness.  VR_ROAD_BRIGHT=1 (the default) marks
# the runs between road and ground and draws them at VR_Z_ROAD; the other
# block chains use VR_Z_OTHER (today's 90).  VR_ROAD_BRIGHT=0 keeps the single
# intensity.
VR_ROAD_BRIGHT ?= 1
VR_Z_ROAD ?= 127
VR_Z_OTHER ?= 90
UVM2_CFLAGS += -DVR_ROAD_BRIGHT=$(VR_ROAD_BRIGHT) \
               -DVR_Z_ROAD=$(VR_Z_ROAD) -DVR_Z_OTHER=$(VR_Z_OTHER)
# Task 79: pacing log, off by default.  `make all ROM=... VR_PACE_LOG=1` adds
# -DVR_PACE_LOG=1 and one VRCORE pace line per stats window (when each picture
# reaches the screen); the default build compiles none of it.
VR_PACE_LOG ?= 0
ifeq ($(VR_PACE_LOG),1)
UVM2_CFLAGS += -DVR_PACE_LOG=1
endif
# A test build reads vertex-racing/CODE150P.DAT / CODE300P.DAT (VR_CODE_ALT=1) so
# it can share the card with the normal build; the files it writes in
# build_uvm2/ and build300/ keep their usual names.  On by default with
# VR_PACE_LOG=1.
# Task 82: VR_FREE=1 runs core 0 unthrottled (measuring builds only) and
# reads CODE150F.DAT / CODE300F.DAT (VR_CODE_ALT=2).
# Task 100: the sound build reads CODE300S.DAT / CODE150S.DAT (VR_CODE_ALT=3).
VR_FREE ?= 0
UVM2_CFLAGS += -DVR_FREE=$(VR_FREE)
VR_CODE_ALT ?= $(if $(filter 1,$(VR_FREE)),2,$(VR_PACE_LOG))
UVM2_CFLAGS += -DVR_CODE_ALT=$(VR_CODE_ALT)
# The HUD's course map, a test switch: 1 full, 0 none, 2 cheaper (draw_block.c).
VR_MAP_MODE ?= 1
UVM2_CFLAGS += -DVR_MAP_MODE=$(VR_MAP_MODE)
# The HUD's text, a test switch: 1 drops the words and the cut readout.
VR_HUD_LEAN ?= 0
# Auto-cut list-cost band override (bus cycles); empty keeps autocut.h's.
VR_AUTOCUT_HI ?=
VR_AUTOCUT_LO ?=
ifneq ($(VR_AUTOCUT_HI),)
UVM2_CFLAGS += -DVR_AUTOCUT_HI=$(VR_AUTOCUT_HI)u -DVR_AUTOCUT_LO=$(VR_AUTOCUT_LO)u
endif
UVM2_CFLAGS += -DVR_HUD_LEAN=$(VR_HUD_LEAN)
# Re-zero the beam before every Nth scenery chain (0: never).  4 since
# 2026-12-05 (the average cut rose from 3 to 8 on the console); 8 held the
# scenery still on the console when cars pass (2026-12-04), for about 2,400
# bus cycles a picture.
VR_ZERO_ALL ?= 4
UVM2_CFLAGS += -DVR_ZERO_ALL=$(VR_ZERO_ALL)
# The converter's tidy rules (vec_set_tidy): 1 drops chains under 4 pixels, 2
# merges straight runs, 4 welds chain ends a pixel apart; 0 is none.  On the
# PC, 7 draws the recorded race's pictures in 19% fewer bus cycles at cut 16.
VR_TIDY ?= 0
UVM2_CFLAGS += -DVR_TIDY=$(VR_TIDY)
# The road's tyre marks (vec_set_no_marks): 1, the default, leaves them out.
# In the game's picture they read as marks on the asphalt; as outlines they
# are stray lines across the road.  0 draws them, as up to 1.1.1.
VR_NO_MARKS ?= 1
UVM2_CFLAGS += -DVR_NO_MARKS=$(VR_NO_MARKS)
# Test: 1 publishes an empty first list at start-up (the start-up flash).
VR_FIRST_BLANK ?= 0
UVM2_CFLAGS += -DVR_FIRST_BLANK=$(VR_FIRST_BLANK)
# Task 100: VR_SOUND=1 compiles md.c's MD_SND_HOOK path and links the game's
# sound side (zsnd, engine/fm, engine/z80) into core 0.  The default builds
# keep no sound.
VR_SOUND ?= 0
UVM2_CFLAGS += -DVR_SOUND=$(VR_SOUND)
# The FM chip runs at its native rate: it has core 1 to itself since 12-08.
# VR_FM_HALF=1 steps it at half that (engine/fm/fm.h, FM_HALF_RATE): about
# 43% less FM time, pitch and tempo unchanged, some timbre change and
# aliasing.
VR_FM_HALF ?= 0
ifeq ($(VR_SOUND),1)
UVM2_CFLAGS += -DFM_HALF_RATE=$(VR_FM_HALF)
endif
ifeq ($(VR_SOUND),1)
UVM2_CFLAGS += -DMD_SND_HOOK -I$(ENGINE)/snd -I$(ENGINE)/fm -I$(ENGINE)/z80
UVM2_SRCS += $(ENGINE)/snd/zsnd.c $(ENGINE)/z80/z80.c $(ENGINE)/fm/fm.c \
             src/snd_stubs.c
endif
# Task 83: per-race-frame core 0 profile, off by default.  VR_C0PROF=1 adds
# -DVR_C0PROF=1 and one VRCORE c0 line per stats window (measuring only).
VR_C0PROF ?= 0
UVM2_CFLAGS += -DVR_C0PROF=$(VR_C0PROF)
# Task 60: FNV-1a-32 of vertex-racing/CODE150.DAT (or CODE300.DAT), filled in after
# the link by code_section.py.  The image and the file must agree before any
# cold code runs.
VR_CODE_HASH ?= 0
UVM2_CFLAGS += -DVR_CODE_HASH=$(VR_CODE_HASH)
# Task 58: flip one PSRAM ROM byte after the card read, to test the start-up
# ROM check.  The image must then show ROM CHECK FAILED, start no race and
# write no state file.  Off by default.
VR_ROMCHECK_FAULT ?= 0
UVM2_CFLAGS += -DVR_ROMCHECK_FAULT=$(VR_ROMCHECK_FAULT)
# Task 59: leave the SDK's QMI M1 timing register untouched (skip the
# 300 MHz MIN_DESELECT/RXDELAY rescale), to compare the 150 MHz builds.
VR_QMI_SDK ?= 0
UVM2_CFLAGS += -DVR_QMI_SDK=$(VR_QMI_SDK)
# Task 66: time-up test hook, off by default.  With 1, race frame 180 of the
# first race writes 1 to work RAM 0xD055, so the timer runs out at once.
# The longest core 0 waits for core 1 to have room for a scene (us after the
# last frame's time); 0 waits for ever (the game then slows with the screen).  Past it the frame runs and a scene
# with no room is not shown: the game keeps its speed, the screen loses a
# picture.
VR_ROOM_LIMIT_US ?= 5000
UVM2_CFLAGS += -DVR_ROOM_LIMIT_US=$(VR_ROOM_LIMIT_US)
VR_FREEFIN_TEST ?= 0
UVM2_CFLAGS += -DVR_FREEFIN_TEST=$(VR_FREEFIN_TEST)
VR_TIMEUP_TEST ?= 0
ifeq ($(VR_TIMEUP_TEST),1)
UVM2_CFLAGS += -DVR_TIMEUP_TEST
endif
# Name-entry test hook, off by default.  With 1 the race timer never runs out
# and every stored ranking time is 9 minutes or more, so any finished race
# reaches the game's name entry; the table goes to vertex-racing/SCORETST.DAT, not
# SCORES.DAT.  For testing only: build it as a variant, never as the main build.
# VR_REC_END=N: the demo recording stops after N game frames (a test; the
# whole cycle is 10,193).
ifneq ($(VR_REC_END),)
UVM2_CFLAGS += -DVR_REC_END=$(VR_REC_END)
endif
# VR_SND_LPF=1: a 3.39 kHz one-pole low-pass on the sound (a listening test).
ifeq ($(VR_SND_LPF),1)
UVM2_CFLAGS += -DVR_SND_LPF=1
endif
VR_SCORE_TEST ?= 0
ifeq ($(VR_SCORE_TEST),1)
UVM2_CFLAGS += -DVR_SCORE_TEST=1
endif
# Per-phase converter profiling is off by default.  `make all VEC_PROFILE=1`
# adds -DVEC_PROFILE to every console compile and logs one VRCORE vec line per
# second; the default build has no profiling code at all.
VEC_PROFILE ?= 0
# Task 64: XIP cache profile, off by default.  `make all XIP_PROFILE=1` adds
# -DXIP_PROFILE=1 to every console compile: one VRCORE xip line per second
# with the XIP accesses and hit percentage per phase, and a start-up
# microbenchmark.  The default build only reads the two counters once a second
# for the VRCORE mem line's xip= field.
XIP_PROFILE ?= 0
ifeq ($(XIP_PROFILE),1)
UVM2_CFLAGS += -DXIP_PROFILE=1
endif
# Task 62: the 68000 profile is off by default.  `make all M68K_PROFILE=1`
# adds -DM68K_PROFILE=1 to every console compile and logs one VRCORE m68k line
# per second: instructions per emulated frame, microseconds per 1,000
# instructions and the share of m68k time inside the memory callbacks.  The
# default build has no counters and no timer calls in the callbacks.
M68K_PROFILE ?= 0
ifeq ($(M68K_PROFILE),1)
UVM2_CFLAGS += -DM68K_PROFILE=1
endif
# Task 75: the SVP time profile is off by default.  `make all ROM=...
# SVP_PROFILE=1` adds -DSVP_PROFILE=1 to every console compile and logs two
# VRCORE svp lines per second: exclusive categories in DWT cycles and the
# per-frame counters.  The default build compiles none of it.
SVP_PROFILE ?= 0
# SVP_BODYPROF=1 (with VR_C0PROF=1): the c0 line also gives the time inside
# translated blocks (body, us a frame) and their count (blk).
SVP_BODYPROF ?= 0
ifeq ($(SVP_BODYPROF),1)
UVM2_CFLAGS += -DSVP_BODYPROF
endif
# MD_SPLITPROF=1 (with VR_C0PROF=1): the c0 line also gives the time inside
# m68k_execute (exec) and its per-instruction hook (hook), us a frame, and
# the 68000 instructions a frame (ins).
MD_SPLITPROF ?= 0
ifeq ($(MD_SPLITPROF),1)
UVM2_CFLAGS += -DMD_SPLITPROF
endif
ifeq ($(SVP_PROFILE),1)
UVM2_CFLAGS += -DSVP_PROFILE=1
endif
# Task 51: copy a checksum loop into PSRAM at start, call it through the
# cached XIP window and its SRAM twin, and log the result.  Off by default.
PSRAM_CODE_TEST ?= 0
ifeq ($(PSRAM_CODE_TEST),1)
UVM2_CFLAGS += -DPSRAM_CODE_TEST=1
endif
# The command lists stay in SRAM: in PSRAM the console drew every line on one
# diagonal (seen 2026-11-17; the SDK notes the same in uvm2_draw.c).  Two lists
# of 4,700 commands fit with the polygon array in PSRAM (3,072 stalled
# the frame hand-off in Vectrex_EMU, as it does for the replay player).
# Task 47's decoded interpreter loop costs 280 more bytes of SRAM code.  Task 54
# removes VPy's stroke buffer but leaves __bss_end__ at 0x2007D23C.  Task 57's
# geometry translation needs more SRAM, so both lists are trimmed to 4,400
# commands (26,400 B): still above the ~4,000-command point where the hand-off
# stalls, and it keeps __bss_end__ under the RP2350 limit.
ifeq ($(PSRAM_CODE_TEST),1)
# The PSRAM test adds a checksum loop, its log strings and the copied code to
# SRAM; trim both command lists further, to 4,200 commands (2,400 B).
UVM2_CMD_CAPACITY ?= 4200
else
UVM2_CMD_CAPACITY ?= 4400
endif
UVM2_CMDS_IN_PSRAM ?= 0
# m68k.h wants a quoted configuration path; CMake cannot carry the quotes
# through -D, so a forced-include header defines the macro on every C file.
UVM2_DEBUG_CFLAGS = -include $(abspath $(GEN))/m68kconf_force.h
UVM2_USB_MONITOR ?= 1
UVM2_INTRO ?= 0

# Task 60: the cold-code section is linked at the PSRAM window but NOLOAD, so
# the pico-sdk's objcopy does not put it in the .um2.  The fragment and the
# two --wrap names go into the CMake cache as CMAKE_EXE_LINKER_FLAGS: the
# pico-sdk's CMake reads only that, and an environment LDFLAGS would also
# reach picotool's host-only sub-build, where an ARM linker script fails the
# compiler test.  The fragment is first, so it claims its input sections
# before the SDK script's .text and .rodata catch-alls.
# VR_SND_SRAM=1 (the default since 2026-12-05; 0 is the earlier layout) links the sound code (z80.c, fm.c, zsnd.c;
# about 38 KB) in SRAM instead of the cold section: cold_cache then writes
# copies of the two linker fragments without those three lines into the build
# directory's ld/, and both links use them.
VR_SND_SRAM ?= 1
COLD_LD_DIR = $(if $(filter 1,$(VR_SND_SRAM)),$(CURDIR)/$(1)/ld,$(CURDIR))
COLD_EXTRACT_DIR = $(if $(filter 1,$(VR_SND_SRAM)),$(CURDIR)/$(1)/ld,$(CURDIR)/src)
COLD_LDFLAGS = -Wl,--script=$(call COLD_LD_DIR,$(1))/cold.ld \
               -Wl,--wrap=uvm2_config_boot_combo \
               -Wl,--wrap=uvm2_options_boot \
               -Wl,--wrap=uvm2_romzip_load

# Write the initial cache before CMake configures.  A one-line cache is enough
# (CMake fills the rest); replacing it each time also drops stale flags.  The
# project include gives the cold sources -mlong-calls (cold.cmake): without it
# the linker's branch stubs turn the NOLOAD section into PROGBITS.
# Task 102: the sound build drops unreferenced sections and wraps fprintf (the
# Z80's invalid-opcode paths call it, which would pull vfprintf and malloc into
# SRAM).  It is a per-target link option (cold.cmake), not a global linker
# flag: the pico-sdk's boot-stage2 sub-build would otherwise be garbage-
# collected to an empty ELF.
cold_cache = mkdir -p $(1)/pico $(1)/ld && \
             sed '/z80\.c\.obj\|fm\.c\.obj\|zsnd\.c\.obj/d' cold.ld > $(1)/ld/cold.ld && \
             sed '/z80\.c\.obj\|fm\.c\.obj\|zsnd\.c\.obj/d' src/cold_extract.ld > $(1)/ld/cold_extract.ld && \
             { printf 'CMAKE_EXE_LINKER_FLAGS:STRING=%s\n' '$(call COLD_LDFLAGS,$(1)) $(3)'; \
               printf 'CMAKE_PROJECT_INCLUDE:FILEPATH=%s\n' \
                      '$(CURDIR)/cold.cmake'; \
               printf 'VR_SOUND_BUILD:BOOL=%s\n' '$(if $(2),ON,OFF)'; \
               printf 'PICO_NO_PICOTOOL:BOOL=ON\n'; } > $(1)/pico/CMakeCache.txt

# No PiTrex build of this program: uvm2.mk (SDK v1.4.19 on) would otherwise
# need Malban's baremetal tree just to be read.
UVM2_NO_PITREX = 1
include $(UVM2_SDK)/uvm2.mk

$(UVM2_BUILD)/m68kmake: $(MUSASHI)/m68kmake.c | $(UVM2_BUILD)
	$(HOSTCC) -O2 -o $@ $<

$(GEN)/m68kops.c $(GEN)/m68kops.h: $(UVM2_BUILD)/m68kmake $(MUSASHI)/m68k_in.c | $(GEN)
	$(UVM2_BUILD)/m68kmake $(GEN)/ $(MUSASHI)/m68k_in.c
	sed -i 's/void  (\*m68ki_instruction_jump_table\[0x10000\])(void);/void (**m68ki_instruction_jump_table)(void);/' $(GEN)/m68kops.c
	sed -i 's/unsigned char m68ki_cycles\[NUM_CPU_TYPES\]\[0x10000\];/unsigned char (*m68ki_cycles)[0x10000];/' $(GEN)/m68kops.c
	sed -i 's/extern void (\*m68ki_instruction_jump_table\[0x10000\])(void);/extern void (**m68ki_instruction_jump_table)(void);/' $(GEN)/m68kops.h
	sed -i 's/extern unsigned char m68ki_cycles\[\]\[0x10000\];/extern unsigned char (*m68ki_cycles)[0x10000];/' $(GEN)/m68kops.h
	printf '%s\n' 'void m68k_relocate_tables(void *jump, void *cycles);' >> $(GEN)/m68kops.h
	printf '%s\n' 'void m68k_relocate_tables(void *jump, void *cycles)' >> $(GEN)/m68kops.c
	printf '%s\n' '{' >> $(GEN)/m68kops.c
	printf '%s\n' '    m68ki_instruction_jump_table = (void (**)(void))jump;' >> $(GEN)/m68kops.c
	printf '%s\n' '    m68ki_cycles = (unsigned char (*)[0x10000])cycles;' >> $(GEN)/m68kops.c
	printf '%s\n' '}' >> $(GEN)/m68kops.c
	python3 $(CURDIR)/cold_handlers.py $(CURDIR)/cold_handlers.txt $(GEN)/m68kops.c

# m68k_execute() copies the sixteen data and address registers before every
# instruction so that a bus error can restore them.  This machine never
# raises one (md.c has no m68k_pulse_bus_error), and the copy was about a
# sixth of the 68000's time on the console (2026-12-05), so the generated
# copy drops it.
$(GEN)/m68kcpu.c: $(MUSASHI)/m68kcpu.c Makefile | $(GEN)
	sed -e 's/extern unsigned char m68ki_cycles\[\]\[0x10000\];/extern unsigned char (*m68ki_cycles)[0x10000];/' \
	    -e 's/extern void (\*m68ki_instruction_jump_table\[0x10000\])(void);/extern void (**m68ki_instruction_jump_table)(void);/' \
	    -e '/Record previous D\/A register state/,/^\t\t\t}/d' \
	    $< > $@
	@! grep -q 'REG_DA_SAVE\[i\] = REG_DA\[i\]' $@ || { echo 'm68kcpu.c: the register save loop is still there'; rm -f $@; exit 1; }

$(GEN)/m68kconf_force.h: | $(GEN)
	printf '#define MUSASHI_CNF "m68k/m68kconf.h"\n' > $@

$(GEN):
	mkdir -p $@

.PHONY: all vracer sndvar xlat-rom sdk-check clean

all: vracer

ifneq ($(strip $(ROM)),)
# Build the geometry translation first.  The recursive builds inherit ROM=...
# from the command line, so they compile it in.
xlat-rom:
	$(MAKE) -C $(ENGINE) xlat ROM="$(ROM)"

$(XLAT_GEOM)/svp_xlat.c:
	$(MAKE) -C $(ENGINE) xlat ROM="$(ROM)"

vracer: xlat-rom
sndvar: xlat-rom
endif

# The main build's picture settings: a 50 Hz display pass, the
# lean HUD, the auto-cut band scaled to the 30,000-cycle pass, and the
# converter's tidy rules.
# A setting given on make's command line wins over these.
main_flag = $(if $(filter command line,$(origin $(1))),,$(1)=$(2))
VR_MAIN_FLAGS = $(call main_flag,UVM2_HZ,50) $(call main_flag,VR_HUD_LEAN,1) \
                $(call main_flag,VR_AUTOCUT_HI,26400) \
                $(call main_flag,VR_AUTOCUT_LO,24000) \
                $(call main_flag,VR_TIDY,7)

# Task 100: live Genesis sound.  Task 102: the sound objects are cold code
# (cold.ld), so the extraction link must collect the same patterns:
# src/cold_extract.ld is the sound build's variant and code_section.py reads
# it through --source-dir.  Task 103: src/cold.c wraps md_save_state(),
# md_load_state() and uvm2_sd_write() so the .SND is written right after the
# .STA and loaded with it.  The wraps are link options on a sound build only.
SND_WRAP_FLAGS = -Wl,--wrap=md_save_state -Wl,--wrap=md_load_state \
                 -Wl,--wrap=uvm2_sd_write
VR_SND_FLAGS = VR_SOUND=1 UVM2_JACK_RING_LOG2=11

# The main build (2026-12-04): 300 MHz, 50 Hz, sound, three display passes a
# picture.  build_uvm2/vertex-racing.um2; its code file is vertex-racing/CODE300.DAT.
vracer:
	$(call cold_cache,build_uvm2,1,$(SND_WRAP_FLAGS))
	$(MAKE) -f $(firstword $(MAKEFILE_LIST)) UVM2_NAME=vertex-racing UVM2_BUILD=build_uvm2 UVM2_SYS_MHZ=300 $(VR_SND_FLAGS) $(call main_flag,VR_BEAT,3) $(VR_MAIN_FLAGS) uvm2
	python3 $(CURDIR)/code_section.py --source-dir $(call COLD_EXTRACT_DIR,build_uvm2) --build-dir $(CURDIR)/build_uvm2 --name vertex-racing --mhz 300

# A named variant of the main build for A/B tests on one card; settings given
# on the command line win over the main build's:
#   make sndvar VAR_NAME=vrs3nm VAR_ALT=4 VR_MAP_MODE=0 ROM=...
# VAR_ALT 4 reads CODE300A.DAT, 5 reads CODE300B.DAT.
VAR_NAME ?= vrsvar
VAR_ALT  ?= 4
# VAR_SOUND=0 leaves the sound out: a measuring build (SVP_PROFILE=1, ...)
# that would not fit in SRAM with it.
VAR_SOUND ?= 1
sndvar:
	$(call cold_cache,build_$(VAR_NAME),$(filter 1,$(VAR_SOUND)),$(if $(filter 1,$(VAR_SOUND)),$(SND_WRAP_FLAGS)))
	$(MAKE) -f $(firstword $(MAKEFILE_LIST)) UVM2_NAME=$(VAR_NAME) UVM2_BUILD=build_$(VAR_NAME) UVM2_SYS_MHZ=300 $(if $(filter 1,$(VAR_SOUND)),$(VR_SND_FLAGS)) $(call main_flag,VR_BEAT,3) $(VR_MAIN_FLAGS) VR_CODE_ALT=$(VAR_ALT) uvm2
	python3 $(CURDIR)/code_section.py --source-dir $(call COLD_EXTRACT_DIR,build_$(VAR_NAME)) --build-dir $(CURDIR)/build_$(VAR_NAME) --name $(VAR_NAME) --mhz 300

# ------------------------------------------------------------------
# Release and bundle.
#
#   make -C uvmc2/vracer release
#       The package that can be shared: the main build with NO ROM given
#       (so no translation of the ROM's code: the SVP runs on the
#       interpreter) and its code file, as a Universal Vectrex Package
#       (.uvp, the SDK's tools/uvp.py) and as loose card files, with the
#       read-me and the licence notices.
#       -> dist/vertex-racing-<version>/ and .zip.  The user adds their own
#       vertex-racing/VR.MD; the game records its demo and states itself.
#
#   make -C uvmc2/vracer bundle ROM=/path/to/rom [CARD=/path/to/card]
#       For your own use, one file with everything in it: the main build
#       with the ROM's translation, its code file, the ROM as
#       vertex-racing/VR.MD, the licence notices, the race-start files of
#       all 42 races (tools/engine/make_states.sh, so no race starts with
#       "FIRST TIME") and, with CARD=, the recordings, states and records
#       already on a card (a card's own state wins over a made one).
#       -> local/bundle/vertex-racing-<version>-full.uvp
#       ROM-derived from end to end: local/ only, never shared.
#
# The version is VR_VERSION in src/version.h; the program and its folder on
# the card are both VR_PROG (VR_DIR in src/main.c is the same name).
REPO_ROOT   := $(abspath $(CURDIR)/../..)
VR_PROG     := vertex-racing
VR_VERSION  := $(shell sed -n 's/^#define VR_VERSION "\(.*\)"/\1/p' $(CURDIR)/src/version.h)
REL_NAME    := $(VR_PROG)-$(VR_VERSION)
REL_DIR     := $(REPO_ROOT)/dist/$(REL_NAME)
BUNDLE_DIR  := $(REPO_ROOT)/local/bundle/.stage
BUNDLE_UVP  := $(REPO_ROOT)/local/bundle/$(REL_NAME)-full.uvp
CARD_FILES   = DEMO.IDX DEMO?.REC *.STA *.SND SCORES.DAT
UVP_PACK     = python3 -I $(UVMC2_SDK)/tools/uvp.py

.PHONY: release bundle notices

# make_uvp DIR OUT: DIR/card/ holds the card's files as they lie on a card;
# OUT is the package made of them.
define make_uvp
	@{ printf '[package]\nid = "$(VR_PROG)"\ntitle = "Vertex Racing"\nversion = "$(VR_VERSION)"\n'; \
	   printf 'author = "John Emmer"\ndescription = "Virtua Racing (Genesis, SVP) as vectors"\nmenu = "Sega"\n\n[files]\n'; \
	   cd $(1)/card && find $(VR_PROG) -type f | LC_ALL=C sort | \
	     sed 's|.*|"gamedata/&" = "card/&"|'; } > $(1)/uvp.toml
	$(UVP_PACK) pack --project $(1) --name $(VR_PROG) --um2 $(1)/card/$(VR_PROG).um2 --out $(2)
	@rm -f $(1)/uvp.toml
	$(UVP_PACK) show $(2)
endef

# The release build has its own directory, so it never picks up objects of a
# ROM build, and ROM is emptied for it whatever the caller gave.
release:
	@test -n "$(VR_VERSION)" || { echo "no VR_VERSION in src/version.h"; exit 1; }
	$(call cold_cache,build_release,1,$(SND_WRAP_FLAGS))
	$(MAKE) -f $(firstword $(MAKEFILE_LIST)) ROM= UVM2_NAME=$(VR_PROG) UVM2_BUILD=build_release UVM2_SYS_MHZ=300 $(VR_SND_FLAGS) $(call main_flag,VR_BEAT,3) $(VR_MAIN_FLAGS) uvm2
	python3 $(CURDIR)/code_section.py --source-dir $(call COLD_EXTRACT_DIR,build_release) --build-dir $(CURDIR)/build_release --name $(VR_PROG) --mhz 300
	@test -f build_release/pico/$(VR_PROG).elf || { echo "release: no build_release/pico/$(VR_PROG).elf to check"; exit 1; }
	@! strings -a build_release/pico/$(VR_PROG).elf | grep -q 'xlat_geom\|xlat_k[0-9a-f]' || { echo "release: the ROM translation is in the image"; exit 1; }
	@test -z "$$(find build_release -name '*xlat_geom*')" || { echo "release: the ROM translation was compiled"; exit 1; }
	rm -rf $(REL_DIR) $(REL_DIR).zip
	mkdir -p $(REL_DIR)/card/$(VR_PROG)
	cp build_release/$(VR_PROG).um2 $(REL_DIR)/card/
	cp build_release/CODE300.DAT $(REL_DIR)/card/$(VR_PROG)/
	$(call make_uvp,$(REL_DIR),$(REL_DIR)/$(REL_NAME).uvp)
	cp release/README.txt $(REL_DIR)/
	$(MAKE) -f $(firstword $(MAKEFILE_LIST)) notices NOTICES_OUT=$(REL_DIR)/NOTICES.txt
	cd $(dir $(REL_DIR)) && zip -q -r -X $(REL_NAME).zip $(REL_NAME)
	@echo "release: $(REL_DIR).zip"

bundle:
	@test -n "$(strip $(ROM))" || { echo "bundle: give your ROM, make bundle ROM=/path/to/rom [CARD=/path/to/card]"; exit 1; }
	@test -f "$(ROM)" || { echo "bundle: no such file: $(ROM)"; exit 1; }
	@test -z "$(CARD)" || test -d "$(CARD)/$(VR_PROG)" || { echo "bundle: no $(VR_PROG)/ folder in $(CARD)"; exit 1; }
	$(MAKE) -f $(firstword $(MAKEFILE_LIST)) vracer ROM="$(ROM)"
	rm -rf $(BUNDLE_DIR) $(BUNDLE_UVP) $(REPO_ROOT)/local/bundle/$(REL_NAME)-full $(REPO_ROOT)/local/bundle/$(REL_NAME)-full.zip
	mkdir -p $(BUNDLE_DIR)/card/$(VR_PROG)
	cp build_uvm2/$(VR_PROG).um2 $(BUNDLE_DIR)/card/
	cp build_uvm2/CODE300.DAT $(BUNDLE_DIR)/card/$(VR_PROG)/
	cp "$(ROM)" $(BUNDLE_DIR)/card/$(VR_PROG)/VR.MD
	$(MAKE) -C $(ENGINE) build/host/vr_host_snd
	$(REPO_ROOT)/tools/engine/make_states.sh $(ENGINE)/build/host/vr_host_snd "$(ROM)" $(BUNDLE_DIR)/card/$(VR_PROG) $(VR_SVP_BATCH)
	@if [ -n "$(CARD)" ]; then for f in $(addprefix "$(CARD)"/$(VR_PROG)/,$(CARD_FILES)); do \
	    [ -f "$$f" ] && cp "$$f" $(BUNDLE_DIR)/card/$(VR_PROG)/ && echo "bundle: + $$(basename "$$f")"; done; true; fi
	$(MAKE) -f $(firstword $(MAKEFILE_LIST)) notices NOTICES_OUT=$(BUNDLE_DIR)/card/$(VR_PROG)/NOTICES.TXT
	$(call make_uvp,$(BUNDLE_DIR),$(BUNDLE_UVP))
	rm -rf $(BUNDLE_DIR)
	@echo "bundle: $(BUNDLE_UVP) (holds your ROM: your own use only)"

# The licence notices of everything compiled into the image.
NOTICES_OUT ?= $(REPO_ROOT)/dist/NOTICES.txt
notices:
	@mkdir -p $(dir $(NOTICES_OUT))
	@{ cat release/NOTICES.head.txt; \
	   for p in "UVMC2 SDK (Dani Ferrer)|$(UVMC2_SDK)/LICENSE" \
	            "Musashi 68000 emulator (Karl Stenerud)|$(MUSASHI)/readme.txt" \
	            "Z80 emulator (Nicolas Allemand)|$(ENGINE)/z80/LICENSE" \
	            "ymfm, the FM arithmetic (Aaron Giles)|$(ENGINE)/ymfm/LICENSE" \
	            "Raspberry Pi Pico SDK|$(PICO_SDK_PATH)/LICENSE.TXT"; do \
	     printf '\n%s\n%s\n\n' "$${p%%|*}" "------------------------------------------------------------"; \
	     cat "$${p#*|}"; done; } > $(NOTICES_OUT)

sdk-check:
	@for t in arm-none-eabi-gcc cargo rustup cmake; do command -v $$t >/dev/null || { \
	  echo "$$t is not on the PATH: install it or set its path in local.mk (see uvmc2/local.mk.example)"; exit 1; }; done
	@v=$$(sed -n 's/.*set(PICO_SDK_VERSION_\(MAJOR\|MINOR\|REVISION\) \([0-9]*\)).*/\2/p' "$(PICO_SDK_PATH)/pico_sdk_version.cmake" | paste -sd.); \
	  test "$$v" = "$(PICO_SDK_WANT)" || { echo "pico-sdk at $(PICO_SDK_PATH) is $$v, want $(PICO_SDK_WANT)"; exit 1; }
	@echo "uvmc2-sdk $$(git -C $(UVMC2_SDK) describe --tags --always --dirty 2>/dev/null || echo local-copy), pico-sdk $(PICO_SDK_WANT)"

clean:
	rm -rf build_uvm2 build_release

# Host draw check: compare the direct drawing path with the old per-segment
# VPy path on vec_check's VRS1 output.  Links the SDK's real emitter and the
# same Rust cabi library the .um2 uses, built for the host in build_draw/.
DRAW_BUILD        := $(CURDIR)/build_draw
DRAW_DIR          := $(DRAW_BUILD)/obj
DRAW_CARGO_TARGET := $(DRAW_BUILD)/cargo
DRAW_CABI         := $(UVMC2_SDK)/vectrex-draw/cabi
DRAW_CABI_LIB     := $(DRAW_CARGO_TARGET)/release/libvectrex_draw_cabi.a
DRAW_CHECK        := $(DRAW_BUILD)/draw_check

DRAW_CFLAGS = -O2 -std=gnu11 -Wall -Wextra -DUVM2_HOST -DUVM2_BENCH_NO_CORE1 \
              -DUVM2_SUBUNITS -DUVM2_HZ=0 -DUVM2_CMD_CAPACITY=65536u \
              -I$(UVM2_SDK) -I$(VPY_C_SDK)/include -I$(PITREX_INC) -Isrc

DRAW_OBJS = $(DRAW_DIR)/draw_check.o $(DRAW_DIR)/draw_block.o \
            $(DRAW_DIR)/draw_block_vpy.o $(DRAW_DIR)/uvm2_draw.o \
            $(DRAW_DIR)/uvm2_hud.o $(DRAW_DIR)/uvm2_text.o \
            $(DRAW_DIR)/uvm2_host_stubs.o $(DRAW_DIR)/draw_stubs.o

.PHONY: draw_check draw_check_clean

draw_check: $(DRAW_CHECK)

draw_check_clean:
	rm -rf $(DRAW_BUILD)

$(DRAW_CABI_LIB):
	mkdir -p $(DRAW_CARGO_TARGET)
	cd $(DRAW_CABI) && CARGO_TARGET_DIR=$(DRAW_CARGO_TARGET) cargo build --release -q

$(DRAW_DIR):
	mkdir -p $@

$(DRAW_DIR)/draw_check.o: host/draw_check.c src/draw_block.h | $(DRAW_DIR)
	$(HOSTCC) $(DRAW_CFLAGS) -c -o $@ $<

$(DRAW_DIR)/draw_block.o: src/draw_block.c src/draw_block.h src/font_data.h | $(DRAW_DIR)
	$(HOSTCC) $(DRAW_CFLAGS) -c -o $@ $<

$(DRAW_DIR)/draw_block_vpy.o: src/draw_block.c src/draw_block.h src/font_data.h | $(DRAW_DIR)
	$(HOSTCC) $(DRAW_CFLAGS) -DDRAW_VIA_VPY -c -o $@ $<

$(DRAW_DIR)/uvm2_draw.o: $(UVM2_SDK)/uvm2_draw.c | $(DRAW_DIR)
	$(HOSTCC) $(DRAW_CFLAGS) -c -o $@ $<

$(DRAW_DIR)/uvm2_hud.o: $(UVM2_SDK)/uvm2_hud.c | $(DRAW_DIR)
	$(HOSTCC) $(DRAW_CFLAGS) -c -o $@ $<

$(DRAW_DIR)/uvm2_text.o: $(UVM2_SDK)/uvm2_text.c | $(DRAW_DIR)
	$(HOSTCC) $(DRAW_CFLAGS) -c -o $@ $<

$(DRAW_DIR)/uvm2_host_stubs.o: $(UVM2_SDK)/tools/uvm2_host_stubs.c | $(DRAW_DIR)
	$(HOSTCC) $(DRAW_CFLAGS) -c -o $@ $<

$(DRAW_DIR)/draw_stubs.o: host/draw_stubs.c | $(DRAW_DIR)
	$(HOSTCC) $(DRAW_CFLAGS) -c -o $@ $<

$(DRAW_CHECK): $(DRAW_OBJS) $(DRAW_CABI_LIB)
	$(HOSTCC) $(DRAW_CFLAGS) -o $@ $(DRAW_OBJS) $(DRAW_CABI_LIB) -lm
