/* cold_extract.ld - the same section, but PROGBITS.
 *
 * The image link uses cold.ld, where (NOLOAD) makes .coldcode NOBITS: it has
 * no bytes in the ELF to copy out, which is what keeps the section out of the
 * .um2 payload.  This variant is used by a second link of the same objects
 * (code_section.py) only to give the section contents, which objcopy
 * then extracts as the CODE file.  The address and the
 * input sections are the same as cold.ld's, including task 102's sound
 * objects (a build without sound has none of them), so the bytes are what the image's cold code would be.
 */
SECTIONS
{
    .coldcode 0x11610000 :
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
