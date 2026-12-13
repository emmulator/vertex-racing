/*
 * snd_stubs.c - the sound build's no-op fprintf.
 *
 * engine/z80/z80.c reports an impossible opcode with fprintf(stderr, ...).
 * That reference pulls newlib's vfprintf, dtoa, mprec and malloc into SRAM
 * (about 20 KB) even though the path never runs for a valid driver.  The
 * sound build links with -Wl,--wrap=fprintf and this function satisfies the
 * reference; the default builds do not compile this file or pass the flag.
 */
#include <stdio.h>

int __wrap_fprintf(FILE *stream, const char *format, ...)
{
    (void)stream;
    (void)format;
    return 0;
}
