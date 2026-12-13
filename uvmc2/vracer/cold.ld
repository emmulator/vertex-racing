/* cold.ld - the cold-code section, at PSRAM offset 0x610000.
 *
 * The code is linked at 0x11610000 (the cached XIP window; the uncached alias
 * is 0x15610000) so its calls and literal pools are resolved for that address.
 * NOLOAD: the .um2 image does not carry it.  It arrives at start-up as
 * VRACER/CODE150.DAT or CODE300.DAT, read through the uncached alias and
 * checked against the hash compiled into the image.
 *
 * This fragment is prepended to the pico-sdk's own linker script (through
 * LDFLAGS), so it claims its input sections before that script's .text and
 * .rodata catch-alls see them.  The SDK objects are named here because
 * third_party/ must not be edited.
 *
 * Task 102: the VR_SOUND build's Z80, FM and zsnd code is cold code too.  It
 * is compiled -mlong-calls (cold.cmake) and linked here so its 40 KB of
 * .text/.rodata do not use SRAM; the default builds link none of these
 * objects, so the patterns match nothing there and their images do not
 * change.  The extraction link (src/cold_extract.ld for the sound build)
 * carries the same patterns, so CODE300S.DAT holds exactly this section.
 *
 * SDK v1.4.19 (2026-11-28) needed about 1 KB more SRAM than the image had:
 * the wizard's and the options screen's .rodata are cold too, and so are the
 * uvm2_config.c functions only those two screens call (saving the .CFG and
 * three name look-ups; uvm2_config.c is -mlong-calls in cold.cmake).  A name
 * the SDK drops later matches nothing.
 */
SECTIONS
{
    .coldcode 0x11610000 (NOLOAD) :
    {
        *(.coldcode)
        *(.coldcode.*)
        *uvm2_wizard.c.obj(.text* .rodata*)
        *uvm2_options.c.obj(.text* .rodata*)
        *uvm2_config.c.obj(.text.uvm2_config_save .text.save_to
                           .text.uvm2_config_button_name
                           .text.uvm2_config_title_get
                           .text.uvm2_config_stick_name)
        *z80.c.obj(.text* .rodata*)
        *fm.c.obj(.text* .rodata*)
        *zsnd.c.obj(.text* .rodata*)
    }
}
