/*
 * boot.S - Multiboot2 entry, and the climb into long mode.
 *
 * GRUB hands over in 32-bit protected mode with paging off, whatever the
 * ELF class of the image is. Long mode needs paging on before it will
 * start, so the order is fixed and unforgiving: build page tables, turn
 * on PAE, set EFER.LME, turn on paging, load a GDT with a 64-bit code
 * descriptor, and only then far jump. Getting that sequence wrong does
 * not produce an error, it produces a triple fault and a reboot.
 *
 * The identity map is four gigabytes of 2MB pages. One was the obvious
 * amount and was wrong: a framebuffer lives high in the physical address
 * space - QEMU puts it at 0xFD000000 - so a map that stops at 1GB covers
 * the spike's own code and nothing it wants to draw on.
 */

.set MB_MAGIC,  0xE85250D6
.set MB_ARCH,   0
.set MB_LEN,    (mb_end - mb_start)
.set MB_CHECK,  -(MB_MAGIC + MB_ARCH + MB_LEN)

.section .multiboot2, "a"
.align 8
mb_start:
    .long   MB_MAGIC
    .long   MB_ARCH
    .long   MB_LEN
    .long   MB_CHECK
.align 8
    /*
     * Ask for a linear framebuffer, with no preference as to size. The
     * flags word is 1, meaning optional: a machine that cannot give us
     * one should still boot and still talk on the serial line, rather
     * than GRUB refusing to start at all.
     *
     * Zero width, height and depth mean "whatever you have".
     */
    .short  5                   /* framebuffer request */
    .short  1                   /* optional */
    .long   20
    .long   0
    .long   0
    .long   0
.align 8
    .short  0                   /* end tag */
    .short  0
    .long   8
mb_end:

/* ------------------------------------------------------------------ */

.section .bss
.align 4096
.global pml4
pml4:   .space 4096
pdpt:   .space 4096
pd:     .space 4096 * 4          /* 2048 entries of 2MB = 4GB */

.align 16
kstack_bottom:
    .space 16384
.global kstack_top
kstack_top:

/*
 * The stack an interrupt from ring 3 switches to. Separate from the
 * kernel's own, because the whole point of the exercise is that the
 * 16-bit code is at CPL 3 and its stack is not one we may use.
 */
.align 16
istack_bottom:
    .space 8192
.global istack_top
istack_top:

/* ------------------------------------------------------------------ */

.section .data
.align 16
.global gdt64
gdt64:
    .quad   0                           /* 0x00  null                   */
    .quad   0x00AF9A000000FFFF          /* 0x08  64-bit code, DPL 0     */
    .quad   0x00CF92000000FFFF          /* 0x10  data, DPL 0            */
    .quad   0                           /* 0x18  spare                  */
    .quad   0, 0                        /* 0x20  TSS, filled in by C    */
    .quad   0, 0                        /* 0x30  LDT, filled in by C    */
gdt64_end:

/*
 * One descriptor serves both modes. In 32-bit mode LGDT reads six bytes
 * and takes a 32-bit base; in 64-bit mode it reads ten and takes all
 * eight. The base is below 4GB either way, so the low half is the whole
 * answer and the high half is zero.
 */
.global gdt64_ptr
gdt64_ptr:
    .short  gdt64_end - gdt64 - 1
    .quad   gdt64

/* Where GRUB's information structure was, saved before anything can
   clobber EBX. Without it there is no way to find the framebuffer. */
.global mb_info
mb_info:
    .long   0

/* ------------------------------------------------------------------ */

.section .text
.code32
.global _start
_start:
    cli
    movl    %ebx, mb_info               /* before anything clobbers it */
    movl    $kstack_top, %esp

    /* Zero every table before filling the entries that matter. */
    movl    $pml4, %edi
    movl    $(4096 * 6 / 4), %ecx
    xorl    %eax, %eax
    rep     stosl

    /*
     * Present, writable, and USER. The user bit has to be set at every
     * level, not only the leaf: clearing it anywhere up the chain makes
     * the page kernel-only, and ring 3 code faults on its first fetch
     * with a present-page protection violation rather than anything that
     * mentions privilege.
     */
    movl    $pdpt, %eax
    orl     $7, %eax
    movl    %eax, pml4

    /* Four page directories, one per gigabyte. */
    movl    $pd, %eax
    orl     $7, %eax
    movl    $pdpt, %edi
    movl    $4, %ecx
1:
    movl    %eax, (%edi)
    movl    $0, 4(%edi)
    addl    $4096, %eax
    addl    $8, %edi
    loop    1b

    /* 2048 entries of 2MB, all reachable from ring 3. */
    movl    $pd, %edi
    xorl    %eax, %eax
    movl    $2048, %ecx
2:
    movl    %eax, %ebx
    orl     $0x87, %ebx                 /* present, writable, user, 2MB */
    movl    %ebx, (%edi)
    movl    $0, 4(%edi)
    addl    $0x200000, %eax
    addl    $8, %edi
    loop    2b

    /* PAE. Long mode will not start without it. */
    movl    %cr4, %eax
    orl     $(1 << 5), %eax
    movl    %eax, %cr4

    movl    $pml4, %eax
    movl    %eax, %cr3

    /* EFER.LME: long mode enabled, but not yet active. */
    movl    $0xC0000080, %ecx
    rdmsr
    orl     $(1 << 8), %eax
    wrmsr

    /* Paging on. This is the instruction that makes long mode active. */
    movl    %cr0, %eax
    orl     $(1 << 31), %eax
    movl    %eax, %cr0

    lgdt    gdt64_ptr
    ljmp    $0x08, $long_start

/* ------------------------------------------------------------------ */

.code64
long_start:
    movw    $0x10, %ax
    movw    %ax, %ds
    movw    %ax, %es
    movw    %ax, %ss
    movw    %ax, %fs
    movw    %ax, %gs

    movq    $kstack_top, %rsp
    xorq    %rbp, %rbp

    /* The Multiboot2 information pointer is a physical address below
       4GB, so a 32-bit load zero-extends into the argument register. */
    movl    mb_info(%rip), %edi
    call    kmain64

3:
    hlt
    jmp     3b
