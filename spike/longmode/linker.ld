ENTRY(_start)

SECTIONS
{
    . = 1M;

    .boot ALIGN(8) : { *(.multiboot2) }
    .text ALIGN(4K) : { *(.text .text.*) }
    .rodata ALIGN(4K) : { *(.rodata .rodata.*) }
    .data ALIGN(4K) : { *(.data .data.*) }

    /*
     * The 16-bit world gets a section of its own so that one 64K segment
     * covers its code, its data and its stack, and every offset inside it
     * is a small number measured from the section's start.
     */
    .seg16 ALIGN(4K) : { *(.seg16) }

    .bss ALIGN(4K) : { *(COMMON) *(.bss .bss.*) }
}
