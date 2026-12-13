CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra
GPGX := ../../../local/gpgx
SVP := $(GPGX)/core/cart_hw/svp

CPPFLAGS := -DLSB_FIRST -Ishim -I$(SVP) -I../../../engine/svp
SRCS := ref_replay.c ../../../engine/svp/svp_scene.c $(SVP)/ssp16.c
HDRS := ../../../engine/svp/svp_scene.h ../../../engine/svp/svp_trace.h

ref_replay: $(SRCS) $(HDRS) shim/shared.h
	$(CC) $(CFLAGS) $(CPPFLAGS) -o $@ $(SRCS)

# A minimal stand-in for the emulator's shared.h; ssp16.c only needs these
# declarations to build outside the full emulator.
shim/shared.h:
	mkdir -p shim
	printf '%s\n' \
	  '#ifndef SVP_REF_SHARED_H' \
	  '#define SVP_REF_SHARED_H' \
	  '#include <stdint.h>' \
	  '#include <string.h>' \
	  '#include "ssp16.h"' \
	  'typedef struct { unsigned char iram_rom[0x20000]; unsigned char dram[0x20000]; ssp1601_t ssp1601; } svp_t;' \
	  'extern svp_t *svp;' \
	  'typedef struct { unsigned char rom[0x200000]; } cart_t;' \
	  'extern cart_t cart;' \
	  '#endif' > $@

clean:
	rm -rf ref_replay shim

.PHONY: clean
