#!/usr/bin/env python3
"""
ksym.py - which kernel function an address is in.

**THE REGISTER DUMP NAMES AN ADDRESS AND THE ADDRESS NAMES NOTHING.**
This project's gotchas have said since 12.8 to dump the frame rather
than the instruction, and that reporter has earned its place three
times - the SYSRET bug, 16.18's divide-by-zero in a live function, and
16.50's general protection fault in the heap allocator. Every one of
them began with a hexadecimal number and a guess.

    *** exception 13: general protection, error 0x00000000
        rip 0xffffffff8010f699  cs 0x0008  rflags 0x00000286

    $ python3 tools/ksym.py ffffffff8010f699
    alloc_from + 9   (starts 0xffffffff8010f690, next is arena_init)

Nine bytes into the heap allocator is a different investigation from
anywhere else in the kernel, and nothing in the dump says so.

**IT IS PYTHON RATHER THAN A LINE OF awk BECAUSE THE ADDRESSES ARE
SIXTY-FOUR BITS.** The obvious `nm -n | awk` comparison loses precision
on a kernel linked at 0xFFFFFFFF80100000 and answers with a symbol that
is merely nearby - which is the plausible wrong answer this project
keeps meeting, and it did it here on the first try.
"""
import bisect
import subprocess
import sys


def symbols(elf):
    out = subprocess.run(["nm", "-n", elf], capture_output=True,
                         text=True).stdout
    syms = []
    for line in out.split("\n"):
        f = line.split()
        # A value, a type and a name. 't' and 'T' are text; everything
        # else would make a data symbol swallow the function after it.
        if len(f) == 3 and f[1] in "tT":
            try:
                syms.append((int(f[0], 16), f[2]))
            except ValueError:
                pass
    syms.sort()
    return syms


def main():
    if len(sys.argv) < 2:
        print("usage: ksym.py ADDR [ADDR ...] [--elf kernel.elf]")
        return 1

    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    elf = "kernel.elf"
    if "--elf" in sys.argv:
        elf = sys.argv[sys.argv.index("--elf") + 1]
        args = [a for a in args if a != elf]

    syms = symbols(elf)
    if not syms:
        print("no text symbols in %s - is it the stripped one?" % elf)
        return 1
    keys = [a for a, _ in syms]

    for a in args:
        target = int(a, 16)
        i = bisect.bisect_right(keys, target) - 1
        if i < 0:
            print("%s: below the first symbol" % a)
            continue
        base, name = syms[i]
        nxt = syms[i + 1][1] if i + 1 < len(syms) else "?"
        print("%-18s %s + %d   (starts 0x%x, next is %s)"
              % (a, name, target - base, base, nxt))
    return 0


if __name__ == "__main__":
    sys.exit(main())
