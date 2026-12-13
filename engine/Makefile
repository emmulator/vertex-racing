# Host build: our SVP replay and the full Genesis/SVP host used from a ROM.
-include $(CURDIR)/../uvmc2/local.mk
CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror
CPPFLAGS += -Isvp -Igenesis -I.

MUSASHI := ../third_party/musashi
BUILD := build
GEN := $(BUILD)/m68k
HOST := $(BUILD)/host
XLAT_DIR := $(BUILD)/xlat
XLAT_STATE := $(XLAT_DIR)/state.bin
XLAT_HIST := $(XLAT_DIR)/hist.json
GEOM_DIR := $(XLAT_DIR)/geom
PYTHON ?= python3
ARM_CC ?= arm-none-eabi-gcc
ARM_SIZE ?= arm-none-eabi-size
ARM_CFLAGS ?= -mthumb -mcpu=cortex-m33 -mfloat-abi=softfp -ffreestanding \
              -O2 -std=gnu11 -ffunction-sections -fdata-sections -DVPY_RP2350 \
              -Wall -Wextra -DMD_NO_STATIC_MEMORY -DVR_SKIP=1 \
              -DM68K_INSTRUCTION_HOOK=M68K_OPT_ON
ARM_BASE_INCS := -Isvp -Igenesis -I.

ifneq ($(filter xlat,$(MAKECMDGOALS)),)
ifeq ($(strip $(ROM)),)
$(error ROM is not set; use make xlat ROM=/path/to/rom)
endif
endif

M68K_DEFS := -DMUSASHI_CNF='"m68k/m68kconf.h"' -DM68K_INSTRUCTION_HOOK=M68K_OPT_ON -I. -isystem $(MUSASHI) -isystem $(GEN)
M68K_SRC := $(MUSASHI)/m68kcpu.c $(MUSASHI)/softfloat/softfloat.c
M68K_OBJ := $(BUILD)/m68kcpu.o $(BUILD)/m68kops.o $(BUILD)/softfloat.o

SVP_SRC := svp/svp_dsp.c svp/svp_scene.c svp/svp_packets.c
SVP_HDR := svp/svp_dsp.h svp/svp_scene.h svp/svp_packets.h

VEC_SRC := vector/vec.c
VEC_HDR := vector/vec.h

SND_SRC := snd/zsnd.c
SND_HDR := snd/zsnd.h
FM_SRC := fm/fm.c
FM_HDR := fm/fm.h

.PHONY: host clean xlat FORCE

host: $(HOST)/svp_replay $(HOST)/vr_host $(HOST)/vr_host_fbcheck $(HOST)/vr_host_bench $(HOST)/vr_host_snd $(HOST)/vec_check $(HOST)/vec_check_prof $(HOST)/libvrengine.so $(HOST)/zsnd.o

# Build-time translation of the ROM's SVP program.  Everything here, including
# the histogram, is written under build/xlat and never committed.  The ROM is
# the user's own file, passed as ROM=...; the histogram is regenerated from a
# race-start save so it matches the task-48 flow keys.
xlat: $(HOST)/svp_replay_x $(HOST)/vr_host_xbench \
      $(HOST)/svp_replay_xg $(HOST)/vr_host_xgbench \
      $(XLAT_DIR)/svp_xlat_arm.o \
      $(XLAT_DIR)/hot90/svp_xlat_arm.o \
      $(XLAT_DIR)/hot99/svp_xlat_arm.o \
      $(GEOM_DIR)/svp_xlat_arm.o
	@printf 'full  .text %s bytes\n' "$$($(ARM_SIZE) $(XLAT_DIR)/svp_xlat_arm.o | awk 'NR==2{print $$1}')"
	@printf 'hot90 .text %s bytes\n' "$$($(ARM_SIZE) $(XLAT_DIR)/hot90/svp_xlat_arm.o | awk 'NR==2{print $$1}')"
	@printf 'hot99 .text %s bytes\n' "$$($(ARM_SIZE) $(XLAT_DIR)/hot99/svp_xlat_arm.o | awk 'NR==2{print $$1}')"
	@printf 'geom  .text+.rodata %s bytes\n' "$$($(ARM_SIZE) -A $(GEOM_DIR)/svp_xlat_arm.o | awk '/^\.(text|rodata)/{s+=$$2} END{print s}')"

$(XLAT_DIR) $(XLAT_DIR)/hot90 $(XLAT_DIR)/hot99 $(GEOM_DIR):
	mkdir -p $@

FORCE:

$(XLAT_STATE): FORCE $(HOST)/vr_host | $(XLAT_DIR)
	$(HOST)/vr_host "$(ROM)" --save-state $@

$(XLAT_HIST): FORCE $(HOST)/vr_host $(XLAT_STATE) | $(XLAT_DIR)
	$(HOST)/vr_host "$(ROM)" --load-state $(XLAT_STATE) --skip \
	    --pad-delay 4 --pc-hist $@

$(XLAT_DIR)/svp_xlat.c $(XLAT_DIR)/svp_xlat.h &: ../tools/svp/svp2c.py \
        $(XLAT_HIST) | $(XLAT_DIR)
	$(PYTHON) ../tools/svp/svp2c.py "$(ROM)" $(XLAT_DIR) --hist $(XLAT_HIST)

$(XLAT_DIR)/hot90/svp_xlat.c $(XLAT_DIR)/hot90/svp_xlat.h &: \
        ../tools/svp/svp2c.py $(XLAT_HIST) | $(XLAT_DIR)/hot90
	$(PYTHON) ../tools/svp/svp2c.py "$(ROM)" $(XLAT_DIR)/hot90 --hot 90 \
	    --hist $(XLAT_HIST)

$(XLAT_DIR)/hot99/svp_xlat.c $(XLAT_DIR)/hot99/svp_xlat.h &: \
        ../tools/svp/svp2c.py $(XLAT_HIST) | $(XLAT_DIR)/hot99
	$(PYTHON) ../tools/svp/svp2c.py "$(ROM)" $(XLAT_DIR)/hot99 --hot 99 \
	    --hist $(XLAT_HIST)

# Geometry: every key and block the task-48 histogram saw (19b5, 126f and the
# resident rom code), translated whole.  Task 60 freed enough SRAM for the
# full table; task 61 measures its console time in Vectrex_EMU.
$(GEOM_DIR)/svp_xlat.c $(GEOM_DIR)/svp_xlat.h &: ../tools/svp/svp2c.py \
        $(XLAT_HIST) | $(GEOM_DIR)
	$(PYTHON) ../tools/svp/svp2c.py "$(ROM)" $(GEOM_DIR) \
	    --hist $(XLAT_HIST)

$(HOST)/svp_replay_x: host/svp_replay.c $(SVP_SRC) $(SVP_HDR) \
                      $(XLAT_DIR)/svp_xlat.c $(XLAT_DIR)/svp_xlat.h | $(HOST)
	$(CC) $(CFLAGS) $(CPPFLAGS) -I$(XLAT_DIR) -DSVP_XLAT -o $@ \
	    host/svp_replay.c $(SVP_SRC) $(XLAT_DIR)/svp_xlat.c

$(HOST)/svp_replay_xg: host/svp_replay.c $(SVP_SRC) $(SVP_HDR) \
                       $(GEOM_DIR)/svp_xlat.c $(GEOM_DIR)/svp_xlat.h | $(HOST)
	$(CC) $(CFLAGS) $(CPPFLAGS) -I$(GEOM_DIR) -DSVP_XLAT -o $@ \
	    host/svp_replay.c $(SVP_SRC) $(GEOM_DIR)/svp_xlat.c

$(HOST)/vr_host_xbench: host/vr_host.c genesis/md.c genesis/md.h \
                        genesis/md_state.c $(SVP_SRC) $(SVP_HDR) \
                        $(XLAT_DIR)/svp_xlat.c $(XLAT_DIR)/svp_xlat.h \
                        $(BUILD)/m68kcpu.o $(BUILD)/m68kops.o \
                        $(BUILD)/softfloat.o | $(HOST)
	$(CC) $(CFLAGS) $(CPPFLAGS) $(M68K_DEFS) -I$(XLAT_DIR) -DSVP_XLAT -o $@ \
	    host/vr_host.c genesis/md.c genesis/md_state.c $(SVP_SRC) \
	    $(XLAT_DIR)/svp_xlat.c $(BUILD)/m68kcpu.o \
	    $(BUILD)/m68kops.o $(BUILD)/softfloat.o -lm

$(HOST)/vr_host_xgbench: host/vr_host.c genesis/md.c genesis/md.h \
                         genesis/md_state.c $(SVP_SRC) $(SVP_HDR) \
                         $(GEOM_DIR)/svp_xlat.c $(GEOM_DIR)/svp_xlat.h \
                         $(BUILD)/m68kcpu.o $(BUILD)/m68kops.o \
                         $(BUILD)/softfloat.o | $(HOST)
	$(CC) $(CFLAGS) $(CPPFLAGS) $(M68K_DEFS) -I$(GEOM_DIR) -DSVP_XLAT -o $@ \
	    host/vr_host.c genesis/md.c genesis/md_state.c $(SVP_SRC) \
	    $(GEOM_DIR)/svp_xlat.c $(BUILD)/m68kcpu.o \
	    $(BUILD)/m68kops.o $(BUILD)/softfloat.o -lm

$(XLAT_DIR)/svp_xlat_arm.o: $(XLAT_DIR)/svp_xlat.c $(XLAT_DIR)/svp_xlat.h | $(XLAT_DIR)
	$(ARM_CC) $(ARM_CFLAGS) $(ARM_BASE_INCS) -I$(XLAT_DIR) -c -o $@ $<

$(XLAT_DIR)/hot90/svp_xlat_arm.o: $(XLAT_DIR)/hot90/svp_xlat.c \
                                  $(XLAT_DIR)/hot90/svp_xlat.h | $(XLAT_DIR)/hot90
	$(ARM_CC) $(ARM_CFLAGS) $(ARM_BASE_INCS) -I$(XLAT_DIR)/hot90 -c -o $@ $<

$(XLAT_DIR)/hot99/svp_xlat_arm.o: $(XLAT_DIR)/hot99/svp_xlat.c \
                                  $(XLAT_DIR)/hot99/svp_xlat.h | $(XLAT_DIR)/hot99
	$(ARM_CC) $(ARM_CFLAGS) $(ARM_BASE_INCS) -I$(XLAT_DIR)/hot99 -c -o $@ $<

$(GEOM_DIR)/svp_xlat_arm.o: $(GEOM_DIR)/svp_xlat.c $(GEOM_DIR)/svp_xlat.h \
                            | $(GEOM_DIR)
	$(ARM_CC) $(ARM_CFLAGS) $(ARM_BASE_INCS) -I$(GEOM_DIR) -c -o $@ $<

# The shared library used by tools/engine/vr_play.py through ctypes.
$(HOST)/libvrengine.so: host/vr_lib.c host/vr_lib.h genesis/md.c genesis/md.h \
                        genesis/md_state.c $(SVP_SRC) $(SVP_HDR) \
                        $(VEC_SRC) $(VEC_HDR) $(M68K_OBJ) | $(HOST)
	$(CC) $(CFLAGS) $(CPPFLAGS) $(M68K_DEFS) -fPIC -shared -o $@ \
	    host/vr_lib.c genesis/md.c genesis/md_state.c $(SVP_SRC) \
	    $(VEC_SRC) $(M68K_OBJ) -lm

$(HOST)/vec_check: host/vec_check.c $(VEC_SRC) $(VEC_HDR) | $(HOST)
	$(CC) $(CFLAGS) $(CPPFLAGS) -o $@ host/vec_check.c $(VEC_SRC) -lm

$(HOST)/vec_check_prof: host/vec_check.c $(VEC_SRC) $(VEC_HDR) | $(HOST)
	$(CC) $(CFLAGS) $(CPPFLAGS) -DVEC_PROFILE -o $@ host/vec_check.c \
	    $(VEC_SRC) -lm

$(HOST)/svp_replay: host/svp_replay.c $(SVP_SRC) $(SVP_HDR) | $(HOST)
	$(CC) $(CFLAGS) $(CPPFLAGS) -o $@ host/svp_replay.c $(SVP_SRC)

# Task 98: the standalone Genesis sound side (Z80, sound RAM, YM2612).
$(HOST)/zsnd.o: $(SND_SRC) $(SND_HDR) z80/z80.h | $(HOST)
	$(CC) $(CFLAGS) $(CPPFLAGS) -c -o $@ $(SND_SRC)

# vr_host only: the instruction hook is compiled in for per-PC cycle counts;
# every other build keeps Musashi's default (no hook call).
$(BUILD)/m68kcpu_prof.o: $(MUSASHI)/m68kcpu.c $(MUSASHI)/m68kcpu.h \
                          $(MUSASHI)/m68k.h $(GEN)/m68kops.h \
                          m68k/m68kconf.h | $(BUILD)
	$(CC) -std=c11 -O2 -w -fPIC $(M68K_DEFS) \
	    -DM68K_INSTRUCTION_HOOK=M68K_OPT_ON -c -o $@ $<

$(HOST)/vr_host: host/vr_host.c genesis/md.c genesis/md.h genesis/md_state.c \
                 z80/z80.c z80/z80.h $(SVP_SRC) $(SVP_HDR) \
                 $(BUILD)/m68kcpu_prof.o \
                 $(BUILD)/m68kops.o $(BUILD)/softfloat.o | $(HOST)
	$(CC) $(CFLAGS) $(CPPFLAGS) $(M68K_DEFS) -DMD_PROFILE -DMD_Z80 -o $@ \
	    host/vr_host.c genesis/md.c genesis/md_state.c z80/z80.c $(SVP_SRC) \
	    $(BUILD)/m68kcpu_prof.o $(BUILD)/m68kops.o $(BUILD)/softfloat.o -lm

# Task 108: the same run with the framebuffer fast path's virtual zeros also
# written for real, so every 68000 read there can be compared and every SVP
# access to a virtually-zero word counted.  It is a check build only.
$(HOST)/vr_host_fbcheck: host/vr_host.c genesis/md.c genesis/md.h \
                         genesis/md_state.c z80/z80.c z80/z80.h \
                         $(SVP_SRC) $(SVP_HDR) \
                         $(BUILD)/m68kcpu_prof.o \
                         $(BUILD)/m68kops.o $(BUILD)/softfloat.o | $(HOST)
	$(CC) $(CFLAGS) $(CPPFLAGS) $(M68K_DEFS) -DMD_PROFILE -DMD_Z80 \
	    -DMD_FBCHECK -o $@ \
	    host/vr_host.c genesis/md.c genesis/md_state.c z80/z80.c $(SVP_SRC) \
	    $(BUILD)/m68kcpu_prof.o $(BUILD)/m68kops.o $(BUILD)/softfloat.o -lm

# Benchmark twin of vr_host: the same sources without -DMD_PROFILE, so the
# SVP run is measured without the host profile counters and DRAM-read
# callbacks.  Built with the normal m68kcpu.o.
$(HOST)/vr_host_bench: host/vr_host.c genesis/md.c genesis/md.h \
                       genesis/md_state.c $(SVP_SRC) $(SVP_HDR) \
                       $(BUILD)/m68kcpu.o $(BUILD)/m68kops.o \
                       $(BUILD)/softfloat.o | $(HOST)
	$(CC) $(CFLAGS) $(CPPFLAGS) $(M68K_DEFS) -o $@ host/vr_host.c \
	    genesis/md.c genesis/md_state.c $(SVP_SRC) \
	    $(BUILD)/m68kcpu.o $(BUILD)/m68kops.o $(BUILD)/softfloat.o -lm

# Task 100: the same host run with md.c's sound hooks and zsnd outside md.c.
# --ym-log must match vr_host's byte for byte.  Task 103 links engine/fm too,
# so --save-sound can store the rendered FM state.
$(HOST)/vr_host_snd: host/vr_host.c genesis/md.c genesis/md.h \
                     genesis/md_state.c $(SND_SRC) $(SND_HDR) \
                     $(FM_SRC) $(FM_HDR) \
                     z80/z80.c z80/z80.h $(SVP_SRC) $(SVP_HDR) \
                     $(BUILD)/m68kcpu.o $(BUILD)/m68kops.o \
                     $(BUILD)/softfloat.o | $(HOST)
	$(CC) $(CFLAGS) $(CPPFLAGS) -Ifm $(M68K_DEFS) -DMD_SND_HOOK -o $@ \
	    host/vr_host.c genesis/md.c genesis/md_state.c $(SND_SRC) \
	    $(FM_SRC) z80/z80.c $(SVP_SRC) $(BUILD)/m68kcpu.o \
	    $(BUILD)/m68kops.o $(BUILD)/softfloat.o -lm

# Musashi's generated opcode table, made by its own generator at build time.
$(BUILD)/m68kmake: $(MUSASHI)/m68kmake.c | $(BUILD)
	$(CC) -O2 -o $@ $<

$(GEN)/m68kops.c $(GEN)/m68kops.h: $(BUILD)/m68kmake $(MUSASHI)/m68k_in.c | $(GEN)
	$(BUILD)/m68kmake $(GEN)/ $(MUSASHI)/m68k_in.c

# Musashi itself is third-party code: warnings there are not ours.
$(BUILD)/m68kcpu.o: $(MUSASHI)/m68kcpu.c $(MUSASHI)/m68kcpu.h $(MUSASHI)/m68k.h \
                    $(GEN)/m68kops.h m68k/m68kconf.h | $(BUILD)
	$(CC) -std=c11 -O2 -w -fPIC $(M68K_DEFS) -c -o $@ $<

$(BUILD)/m68kops.o: $(GEN)/m68kops.c $(GEN)/m68kops.h $(MUSASHI)/m68kcpu.h \
                    $(MUSASHI)/m68k.h m68k/m68kconf.h | $(BUILD)
	$(CC) -std=c11 -O2 -w -fPIC $(M68K_DEFS) -c -o $@ $<

$(BUILD)/softfloat.o: $(MUSASHI)/softfloat/softfloat.c $(MUSASHI)/softfloat/softfloat.h | $(BUILD)
	$(CC) -std=c11 -O2 -w -fPIC -I$(MUSASHI) -c -o $@ $<

$(BUILD) $(GEN) $(HOST):
	mkdir -p $@

clean:
	rm -rf build
