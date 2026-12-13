# uvmc2 replay player: make uvm2 -> build_uvm2/vrreplay.um2
# Tools: see local.mk.example. The SDK and pico-sdk are the repository's submodules;
# override UVMC2_SDK / PICO_SDK_PATH to build from another copy.
-include $(CURDIR)/local.mk

UVMC2_SDK   ?= $(abspath $(CURDIR)/../third_party/uvmc2-sdk)
UVM2_SDK    ?= $(UVMC2_SDK)/uvm2-sdk
VPY_C_SDK   ?= $(UVMC2_SDK)/vpy-c
PITREX_INC  ?= $(UVMC2_SDK)/pitrex-sim/include
PICO_SDK_PATH ?= $(abspath $(CURDIR)/../third_party/pico-sdk)
export PICO_SDK_PATH
PICO_SDK_WANT = 2.2.0

UVM2_NAME    = vrreplay
UVM2_SRCS    = src/main.c $(VPY_C_SDK)/vpy.c
UVM2_CC      = arm-none-eabi-gcc
UVM2_CFLAGS  = -mthumb -mcpu=cortex-m33 -mfloat-abi=soft -ffreestanding -O2 -std=gnu11 \
               -ffunction-sections -fdata-sections -DVPY_RP2350 -Wall -Wextra \
               -Isrc -I$(VPY_C_SDK)/include -I$(PITREX_INC) -I$(UVM2_SDK)
UVM2_HZ ?= 50
# Worst scene at cutoff 0 is 808 strokes (~11,300 commands); the info line fits in the rest.
UVM2_CMD_CAPACITY ?= 12288
# The monitor costs ~2 KB of SRAM; it loads MONITOR.BIN into the PSRAM at boot.
UVM2_USB_MONITOR ?= 1
# No OPTIONS screen is declared, so UVM2_INTRO would never show; compiling it out keeps
# the card's ~36 KB jingle out of the image anyway.
UVM2_INTRO ?= 0

# No PiTrex build of this program: uvm2.mk (SDK v1.4.19 on) would otherwise
# need Malban's baremetal tree just to be read.
UVM2_NO_PITREX = 1
include $(UVM2_SDK)/uvm2.mk

# The menu's build check, kept because a wrong pico-sdk fails later and less clearly.
.PHONY: sdk-check
sdk-check:
	@for t in arm-none-eabi-gcc cargo rustup cmake; do command -v $$t >/dev/null || { \
	  echo "$$t is not on the PATH: install it or set its path in local.mk (see local.mk.example)"; exit 1; }; done
	@v=$$(sed -n 's/.*set(PICO_SDK_VERSION_\(MAJOR\|MINOR\|REVISION\) \([0-9]*\)).*/\2/p' "$(PICO_SDK_PATH)/pico_sdk_version.cmake" | paste -sd.); \
	  test "$$v" = "$(PICO_SDK_WANT)" || { echo "pico-sdk at $(PICO_SDK_PATH) is $$v, want $(PICO_SDK_WANT)"; exit 1; }
	@echo "uvmc2-sdk $$(git -C $(UVMC2_SDK) describe --tags --always --dirty 2>/dev/null || echo local-copy), pico-sdk $(PICO_SDK_WANT)"
uvm2: sdk-check
