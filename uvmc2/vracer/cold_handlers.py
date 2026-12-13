#!/usr/bin/env python3
"""Put the Musashi handlers that never ran in the cold section.

`vr_host --m68k-hist` names the handlers that ran in a race (task 51);
`cold_handlers.txt` is its complement, the 1,727 handlers that did not.
The generated m68kops.c defines each one as `static void m68k_op_...`, so
this adds the section attribute before compiling it.  The names are
Musashi's; no ROM data is involved.  The opcode table those handlers are
listed in goes to the cold section too.
"""
import sys


def main() -> int:
    if len(sys.argv) != 3:
        sys.exit("usage: cold_handlers.py LIST M68KOPS_C")
    with open(sys.argv[1]) as f:
        names = {line.strip() for line in f if line.strip()}
    path = sys.argv[2]
    seen = set()
    table = False
    out = []
    with open(path) as f:
        for line in f:
            if line.startswith("static void m68k_op_"):
                name = line[len("static void "):].split("(", 1)[0].strip()
                if name in names:
                    line = line.replace(
                        "static void ",
                        'static void __attribute__((section(".coldcode"))) ',
                        1)
                    seen.add(name)
            elif line.startswith("static const opcode_handler_struct "
                                 "m68k_opcode_handler_table[]"):
                # The 39 KB table is read once, by m68ki_build_opcode_table()
                # from m68k_init(), and setup() loads the CODE file before
                # machine_init() calls that: it need not be in SRAM.
                line = line.replace(
                    "static const ",
                    'static const __attribute__((section(".coldcode.optable"))) ',
                    1)
                table = True
            out.append(line)
    if not table:
        sys.exit("cold_handlers: no m68k_opcode_handler_table in %s" % path)
    missing = names - seen
    if missing:
        sys.exit("cold_handlers: %d names not in %s, e.g. %s"
                 % (len(missing), path, sorted(missing)[:3]))
    with open(path, "w") as f:
        f.writelines(out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
