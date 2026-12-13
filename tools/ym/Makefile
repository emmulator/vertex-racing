# PC-only: ym_render plays a vr_host --ym-log stream through ymfm (task 95);
# fm_render plays it through the cart's slim C engine (task 96); z80_replay
# runs a vr_host --z80-cmd-log through zsnd and writes a --ym-log (task 98);
# fm_state_test round-trips fm_t through fm_save/fm_load (task 103).
CC ?= cc
CFLAGS ?= -std=c99 -O2 -Wall -Wextra
CXX ?= g++
CXXFLAGS ?= -std=c++14 -O2 -Wall
YMFM = ../../engine/ymfm
YMSRC = ym_render.cpp $(YMFM)/ymfm_opn.cpp $(YMFM)/ymfm_ssg.cpp $(YMFM)/ymfm_adpcm.cpp
FMSRC = fm_render.c ../../engine/fm/fm.c
Z80SRC = z80_replay.c ../../engine/snd/zsnd.c ../../engine/z80/z80.c
FMTESTSRC = fm_state_test.c ../../engine/fm/fm.c

all: ym_render fm_render z80_replay fm_state_test

ym_render: $(YMSRC)
	$(CXX) $(CXXFLAGS) -I$(YMFM) $(YMSRC) -o $@

fm_render: $(FMSRC) ../../engine/fm/fm.h
	$(CC) $(CFLAGS) -I../../engine/fm $(FMSRC) -o $@

z80_replay: $(Z80SRC) ../../engine/snd/zsnd.h ../../engine/z80/z80.h
	$(CC) $(CFLAGS) -I../../engine -I../../engine/snd $(Z80SRC) -o $@

fm_state_test: $(FMTESTSRC) ../../engine/fm/fm.h
	$(CC) $(CFLAGS) -I../../engine/fm $(FMTESTSRC) -o $@

clean:
	rm -f ym_render fm_render z80_replay fm_state_test
.PHONY: all clean
