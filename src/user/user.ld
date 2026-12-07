/*
 * Where a user program is linked: 0x400000, which is simply what a stock
 * toolchain uses for a static executable.
 *
 * This file now says nothing a default would not, and that is the point
 * of it. Before the kernel moved to the higher half the low addresses
 * were the kernel's, a process's own memory started a terabyte up, and
 * every binary needed a custom base and -mcmodel=large to reach it.
 *
 * It is kept only to leave the ELF without a build-id note and without
 * anything else the loader does not want yet.
 */

ENTRY(_start)

SECTIONS
{
    /* SIZEOF_HEADERS so the ELF header and the program headers fall
       inside the first loadable segment. A libc finds its thread-local
       storage template through AT_PHDR, and headers outside every
       segment are headers with no address to give it. */
    . = 0x400000 + SIZEOF_HEADERS;

    .text : { *(.text) *(.text.*) }

    .rodata ALIGN(4K) : { *(.rodata) *(.rodata.*) }
    .data   ALIGN(4K) : { *(.data) *(.data.*) }
    .bss    ALIGN(4K) : { *(COMMON) *(.bss) *(.bss.*) }

    /DISCARD/ : { *(.comment) *(.note.*) *(.eh_frame) }
}
