# Running the UVMC2 at 300 MHz: what is known about the risk

Researched 2026-11-16 for the engine's optional 300 MHz build (`vrac300.um2`, see the design's "Clocks" section).
Web sources are community reports unless stated; nobody was found running a UVMC2 at 300 MHz.

## What the SDK does

`third_party/uvmc2-sdk/uvm2-sdk/uvm2_bus.c` (`uvm2_set_sys_clock()`, comment at ~lines 174-190; added in SDK commit
09333be, 2026-10-05, first in v1.3.2). Not in the SDK's docs or changelog.

- Enabled with `-DUVM2_SYS_MHZ=300` (`make uvm2 UVM2_SYS_MHZ=300`); must be a multiple of 150. Without it a `.um2`
  runs at the firmware's 150 MHz.
- Raises the core regulator to 1.30 V first (`VREG_VOLTAGE_1_30`), then the PLL.
- Keeps the rest where it was measured: the PIO bus stream divides back to 150 MHz, the PSRAM divider keeps that chip
  at <= 75 MHz, the SD card ends up at 12 MHz instead of 12.5, and the LED/jack/E-clock counts are calibrated after.
- The author's note: "300 MHz is twice the RP2350's rated clock, and 1.30 V is the most the regulator gives without
  unlocking it. Untried on a console when written."
- Why it matters here: everything core 0 does (the emulated 68000 and SVP, the vector conversion) scales with the
  clock; the bus and the beam do not.

## What others report for the RP2350

- Official rating: 150 MHz; no official certification above that was found.
- 300 MHz at the default voltage: one user ran a Pico 2 for about a week at 37-38 °C with no problems
  (forum.clockworkpi.com/t/overclocking-pico-2/18226); a reviewer quoted on Hacker News ran 300 MHz in all projects
  (news.ycombinator.com/item?id=41194219).
- Voltage: 288 MHz stable at default, 340 MHz at 1.2 V (github.com/orgs/micropython/discussions/15722); DigiKey's
  write-up calls about 400 MHz at 1.3 V "a more reasonable target" (digikey.co.uk, "Overclocking Raspberry Pi Pico 2").
- Extremes: Pimoroni reached 800+ MHz with dry ice and over 3 V on the core and reported the Pico 2 "still works just
  fine" afterwards (learn.pimoroni.com/article/overclocking-the-pico-2). Single units, short runs.
- 1.30 V is the highest core voltage before a deliberate unlock of the regulator's limit (pico-sdk
  `hardware_vreg/include/hardware/vreg.h`; chibios-upstream/chibios PR #357), which the SDK does not do.
- Official caution (datasheet wording quoted on forums.raspberrypi.com t=301902): no warranty outside the specified
  limits; higher core voltage "may affect the life expectancy of your device". No long-term lifetime data published.

## Risk assessment

- **Most likely failure: instability**, i.e. crashes, hangs or wrong results; rebuilding at 150 MHz restores it.
- **UVMC2:** realistic worst case is reduced lifetime of its RP2350; 300 MHz at 1.30 V is mild next to what chips
  survive in the reports above, so outright damage looks unlikely.
- **Vectrex electronics:** no path found. The 1.30 V feeds only the RP2350's internal core; the pins on the Vectrex
  bus run from the separate I/O supply, which the overclock does not change, and the SDK's list of affected parts does
  not include the bus. (Reasoned from the chip's design; no source tested this.)
- **Vectrex screen: the one real risk.** A program that hangs with the beam on and parked can burn a dot into the
  phosphor. The Vectrex has a spot-killer circuit; a persistent dot means it is not working properly (r/Vectrex
  discussion, 2025-02). Whether it catches a hung cartridge was not found. This applies to any crash; overclocking only
  matters if it makes crashes likelier.

## How to try it

Stay at the console for the first runs; if the picture freezes into a stuck bright dot or line, switch the Vectrex
off at once; fall back to the 150 MHz build if it is not solid. The engine's USB log states the clock of each build.

## What is not determined

Whether this UVMC2's RP2350 is stable at 300 MHz under the engine's load; long-term effect of 1.30 V; whether the
Vectrex spot killer blanks a beam parked by a hung cartridge.
