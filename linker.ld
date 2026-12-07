/*
 * The kernel is linked HIGH and loaded LOW.
 *
 * It runs at 0xFFFFFFFF80100000 and GRUB puts it in memory at 0x100000,
 * which is what every AT() below says: the virtual address is where the
 * code thinks it is, the load address is where the bytes actually go.
 *
 * Why the top two gigabytes and not somewhere roomier: that is the range
 * -mcmodel=kernel assumes, and it is what lets the compiler keep using
 * 32-bit sign-extended displacements. A kernel linked anywhere else needs
 * -mcmodel=large and pays for every symbol reference with a movabs.
 *
 * .boot is the exception and has to be. It contains the code that runs
 * before paging exists, so its virtual address and its load address are
 * the same - there is no mapping yet to make them differ, and the ELF
 * entry point lands there for the same reason.
 */

KERNEL_VMA = 0xFFFFFFFF80000000;

ENTRY(_start)

SECTIONS
{
    . = 1M;

    /* Identity, because paging is off when this runs. The multiboot
       header must be in the first 32KB of the image and nothing is
       allowed before it. */
    .boot ALIGN(4K) : {
        KEEP(*(.multiboot))
        KEEP(*(.boot))
    }

    . += KERNEL_VMA;

    .text ALIGN(4K) : AT(ADDR(.text) - KERNEL_VMA)
    {
        *(.text)
        *(.text.*)

        /*
         * 16-bit code the LDT points selectors at. A segment base is 32
         * bits, so a descriptor cannot be built over these where they
         * are linked any more - win16.c copies them into low memory
         * first. They stay here because they have to live somewhere the
         * linker can name, and page aligned on both sides because
         * ldt_alloc grants ring 3 the whole page a selector sits in and
         * SMEP makes sharing one with kernel code fatal.
         */
        . = ALIGN(4K);
        KEEP(*(.thunk16))
        . = ALIGN(16);
        KEEP(*(.win16test))
        . = ALIGN(4K);
    }

    .rodata ALIGN(4K) : AT(ADDR(.rodata) - KERNEL_VMA)
    {
        *(.rodata)
        *(.rodata.*)
    }

    .data ALIGN(4K) : AT(ADDR(.data) - KERNEL_VMA)
    {
        *(.data)
        *(.data.*)
    }

    .bss ALIGN(4K) : AT(ADDR(.bss) - KERNEL_VMA)
    {
        *(COMMON)
        *(.bss)
        *(.bss.*)
    }

    _kernel_end = .;
    _kernel_end_phys = . - KERNEL_VMA;

    /DISCARD/ : { *(.comment) *(.note.*) *(.eh_frame) }
}
