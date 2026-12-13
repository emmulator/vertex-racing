# fmbench: run the game's sound side on the cart and time it.
#   make -C uvmc2/fmbench uvm2                     -> build_uvm2/fmbench.um2 (150 MHz)
#   make -C uvmc2/fmbench uvm2 UVM2_SYS_MHZ=300 UVM2_BUILD=build300
# The card needs VRACER/VR.MD and FMBENCH/CMD.BIN (a `vr_host --z80-cmd-log`);
# without CMD.BIN it falls back to FMBENCH/YM.BIN (a `vr_host --ym-log`).  Both
# are ROM-derived and never committed.
-include $(CURDIR)/local.mk
-include $(abspath $(CURDIR)/../local.mk)

UVMC2_SDK   ?= $(abspath $(CURDIR)/../../third_party/uvmc2-sdk)
UVM2_SDK    ?= $(UVMC2_SDK)/uvm2-sdk
VPY_C_SDK   ?= $(UVMC2_SDK)/vpy-c
PITREX_INC  ?= $(UVMC2_SDK)/pitrex-sim/include
PICO_SDK_PATH ?= $(abspath $(CURDIR)/../../third_party/pico-sdk)
export PICO_SDK_PATH
ENGINE := $(abspath $(CURDIR)/../../engine)
FM := $(ENGINE)/fm
SND := $(ENGINE)/snd
Z80 := $(ENGINE)/z80

UVM2_NAME    = fmbench
UVM2_SRCS    = src/main.c $(FM)/fm.c $(SND)/zsnd.c $(Z80)/z80.c $(VPY_C_SDK)/vpy.c
UVM2_CC      = arm-none-eabi-gcc
UVM2_CFLAGS  = -mthumb -mcpu=cortex-m33 -mfloat-abi=soft -ffreestanding -O2 -std=gnu11 \
               -ffunction-sections -fdata-sections -DVPY_RP2350 -Wall -Wextra \
               -Isrc -I$(ENGINE) -I$(FM) -I$(SND) -I$(Z80) \
               -I$(VPY_C_SDK)/include -I$(PITREX_INC) -I$(UVM2_SDK)
UVM2_HZ ?= 50
UVM2_USB_MONITOR ?= 1
UVM2_INTRO ?= 0

# No PiTrex build of this program: uvm2.mk (SDK v1.4.19 on) would otherwise
# need Malban's baremetal tree just to be read.
UVM2_NO_PITREX = 1
include $(UVM2_SDK)/uvm2.mk
