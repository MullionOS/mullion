/*
 * boot.S - Multiboot2 header, and the climb into long mode at a high
 * virtual address.
 *
 * GRUB2 loads us at 1MB in 32-bit protected mode with paging off, whatever
 * the ELF class of the image, and hands the magic in EAX and a pointer to
 * the boot information in EBX. From there the order into long mode is
 * fixed and unforgiving: page tables, PAE, EFER.LME, paging, a GDT with a
 * 64-bit code descriptor, and only then a far jump. Getting it wrong does
 * not produce an error, it produces a triple fault and a reboot.
 *
 * EVERYTHING IN .boot RUNS AT ITS PHYSICAL ADDRESS. The rest of the kernel
 * is linked at KERNEL_VMA + 1MB and only becomes reachable once paging is
 * on, so every symbol this file touches before the jump has to have
 * KERNEL_VMA subtracted from it. A reference that forgets does not fail to
 * link, it reads whatever is at a 32-bit truncation of a 64-bit address.
 *
 * Paging carries a protection layer even though it is not the primary
 * one. The confinement that matters for Win16 is still segmentation: a
 * module can reach exactly what its selectors describe. But a flat
 * 64-bit process has no segment limits at all, and from milestone 12.5
 * there can be one, so the page tables have to mean something too.
 *
 * Three mappings are built here:
 *
 *   - the bottom four gigabytes, identity, so that the code running
 *     right now keeps working across the instruction that enables
 *     paging, and so that a 32-bit segment base still describes
 *     something afterwards;
 *   - the top two gigabytes, onto physical zero, which is where the
 *     kernel actually lives from the far jump onwards;
 *
 * all supervisor-only. ldt_alloc grants ring 3 a page at a time.
 */

.set KERNEL_VMA, 0xFFFFFFFF80000000

.set MB2_MAGIC, 0xE85250D6
.set MB2_ARCH,  0                   /* 0 = i386 protected mode */

.set FB_WIDTH,  800
.set FB_HEIGHT, 600
.set FB_DEPTH,  32

.section .multiboot, "a"
.align 8
mb2_start:
    .long MB2_MAGIC
    .long MB2_ARCH
    .long mb2_end - mb2_start
    .long -(MB2_MAGIC + MB2_ARCH + (mb2_end - mb2_start))

    /* Framebuffer request tag. GRUB will try to honour this mode and will
       report what it actually set in the boot information. Never assume we
       got what we asked for: always read the reply tag. */
    .align 8
    .short 5                        /* MULTIBOOT_HEADER_TAG_FRAMEBUFFER */
    .short 0
    .long  20
    .long  FB_WIDTH
    .long  FB_HEIGHT
    .long  FB_DEPTH

    /* End tag */
    .align 8
    .short 0
    .short 0
    .long  8
mb2_end:

/* ------------------------------------------------------------------ */

.section .bss
.align 4096
.global boot_pml4
boot_pml4:    .space 4096
boot_pdpt_lo: .space 4096
boot_pd_lo:   .space 4096 * 4       /* 2048 entries of 2MB = 4GB */
boot_pdpt_hi: .space 4096
boot_pd_hi:   .space 4096           /* 512 entries of 2MB = 1GB  */
/*
 * The direct map's own tables are GLOBAL so that the page fault
 * reporter can read them, which it has to do without walking: a fault
 * on a direct-map address is exactly the case where walking through the
 * direct map would fault the reporter. These two are kernel-image
 * symbols in PML4 slot 511, which the faulting code is executing out
 * of, so reading them cannot depend on what is being investigated.
 */
.global boot_pdpt_dm
.global boot_pd_dm
boot_pdpt_dm: .space 4096
boot_pd_dm:   .space 4096 * 4       /* the direct map: 4GB of 2MB pages */

/*
 * **A GUARD BETWEEN THE STACK AND THE PAGE TABLES**, because the two
 * were adjacent and nothing said so. `pm_load` held the whole group
 * table as a local - thirty kilobytes against this sixteen - and ran
 * down through `stack_bottom` into `boot_pd_dm` above, which is the
 * direct map's page directories. Nothing failed at the time: the fault
 * arrived much later, in `as_create`, when the frame allocator handed
 * out a page whose 2MB entry the overflow had overwritten.
 *
 * This cannot stop an overflow - an unmapped page could, and the kernel
 * image is mapped in 2MB pages so that would mean splitting one - but
 * it makes the next one SAY so instead of corrupting a page table
 * quietly, which is the difference between a limit and a countdown.
 * `stack_guard_check` in main.c is what reads it.
 */
.align 16
.global stack_guard
stack_guard:
    .skip 512
/*
 * Both ends are global so that the low-water mark can be measured: the
 * guard says nothing is reaching the bottom and says nothing about how
 * much room is left, which is the number that decides what frame size
 * this kernel can afford. `stack_paint` and `stack_watermark` in main.c
 * are what read them.
 */
/*
 * **SIXTY-FOUR KILOBYTES, AND THE FIGURE IS MEASURED.** It was sixteen,
 * and painting the stack said the deepest a boot ever got was 13,208
 * bytes of that - 81 per cent, reached before any application runs, in
 * `vfs_selftest`. So the margin for an interrupt landing on the deepest
 * chain was about three kilobytes, and one more ordinary function on it
 * would have overflowed rather than eventually overflowed.
 *
 * Four times is not a round number chosen for comfort: it puts the
 * measured peak at a fifth, which leaves room for the deepest chain and
 * an interrupt handler's own on top of it. "Memory is not tight" is the
 * hardware section's own rule - the floor is four gigabytes - so this
 * costs 48KB of .bss against a number that was a real risk.
 */
.align 16
.global stack_bottom
stack_bottom:
    .skip 65536
.global stack_top
stack_top:

/* ------------------------------------------------------------------ */

.section .boot, "ax"
.align 16

/*
 * The GDT that gets us into long mode. gdt.c replaces it with the real one
 * as soon as C is running; this exists only because the far jump that
 * activates 64-bit mode needs a 64-bit code descriptor to jump through.
 *
 * It lives in .boot rather than .data because lgdt happens before paging
 * and therefore needs a physical address that fits in the 32-bit operand.
 */
boot_gdt:
    .quad 0                                 /* null                     */
    .quad 0x00AF9A000000FFFF                /* 0x08 64-bit code, DPL 0  */
    .quad 0x00CF92000000FFFF                /* 0x10 data, DPL 0         */
boot_gdt_end:

boot_gdt_ptr:
    .short boot_gdt_end - boot_gdt - 1
    .quad  boot_gdt

/* Saved before anything can clobber the registers GRUB left them in. */
mb_magic:   .long 0
mb_info:    .long 0

.code32
.global _start
.type _start, @function
_start:
    cli
    cld
    movl %eax, mb_magic
    movl %ebx, mb_info
    movl $(stack_top - KERNEL_VMA), %esp

    /* Zero every table before filling the entries that matter: one PML4,
       three PDPTs, four low page directories, one high one, and four
       for the direct map. */
    movl $(boot_pml4 - KERNEL_VMA), %edi
    movl $(4096 * 13 / 4), %ecx
    xorl %eax, %eax
    rep  stosl

    /*
     * User at the INTERMEDIATE levels, and not on the leaves.
     *
     * The rule that cost a day in the spike is that a cleared user bit
     * anywhere up the chain overrides everything below it, so the way to
     * deny by default and grant later is to permit all the way down and
     * deny at the leaf. vm_protect then has one entry to change - after
     * splitting the 2MB page it lives in - to let ring 3 at a page.
     *
     * Getting this backwards produces a ring 3 fault on the first
     * instruction fetch with a present-page protection violation, which
     * says nothing about privilege and looks exactly like a rejected
     * segment.
     */

    /* PML4[0] -> the low PDPT: the identity map. */
    movl $(boot_pdpt_lo - KERNEL_VMA), %eax
    orl  $7, %eax
    movl %eax, (boot_pml4 - KERNEL_VMA)

    /*
     * PML4[511] -> the high PDPT, and within it entry 510, which is
     * where 0xFFFFFFFF80000000 decodes to: bits 47:39 are 511 and bits
     * 38:30 are 510. Those two indices are the whole of why the kernel
     * is at that address and not a rounder-looking one.
     */
    movl $(boot_pdpt_hi - KERNEL_VMA), %eax
    orl  $7, %eax
    movl %eax, (boot_pml4 - KERNEL_VMA + 511 * 8)

    movl $(boot_pd_hi - KERNEL_VMA), %eax
    orl  $7, %eax
    movl %eax, (boot_pdpt_hi - KERNEL_VMA + 510 * 8)

    /*
     * PML4[256] -> the direct map: every physical address the kernel can
     * reach, at DIRECT_BASE plus itself. This is what replaces "physical
     * equals virtual" once a process owns the bottom of the address
     * space, and it is shared by every address space because the kernel
     * needs it whatever CR3 holds.
     */
    movl $(boot_pdpt_dm - KERNEL_VMA), %eax
    orl  $7, %eax
    movl %eax, (boot_pml4 - KERNEL_VMA + 256 * 8)

    movl $(boot_pd_dm - KERNEL_VMA), %eax
    orl  $7, %eax
    movl $(boot_pdpt_dm - KERNEL_VMA), %edi
    movl $4, %ecx
4:
    movl %eax, (%edi)
    movl $0, 4(%edi)
    addl $4096, %eax
    addl $8, %edi
    loop 4b

    movl $(boot_pd_dm - KERNEL_VMA), %edi
    xorl %eax, %eax
    movl $2048, %ecx
5:
    movl %eax, %ebx
    orl  $0x83, %ebx
    movl %ebx, (%edi)
    movl $0, 4(%edi)
    addl $0x200000, %eax
    addl $8, %edi
    loop 5b

    /* Four low page directories, one per gigabyte. */
    movl $(boot_pd_lo - KERNEL_VMA), %eax
    orl  $7, %eax
    movl $(boot_pdpt_lo - KERNEL_VMA), %edi
    movl $4, %ecx
1:
    movl %eax, (%edi)
    movl $0, 4(%edi)
    addl $4096, %eax
    addl $8, %edi
    loop 1b

    /* 2048 entries of 2MB, identity. */
    movl $(boot_pd_lo - KERNEL_VMA), %edi
    xorl %eax, %eax
    movl $2048, %ecx
2:
    movl %eax, %ebx
    orl  $0x83, %ebx                /* present, writable, 2MB, NOT user */
    movl %ebx, (%edi)
    movl $0, 4(%edi)
    addl $0x200000, %eax
    addl $8, %edi
    loop 2b

    /* 512 entries of 2MB: the top two gigabytes onto physical zero. */
    movl $(boot_pd_hi - KERNEL_VMA), %edi
    xorl %eax, %eax
    movl $512, %ecx
3:
    movl %eax, %ebx
    orl  $0x83, %ebx
    movl %ebx, (%edi)
    movl $0, 4(%edi)
    addl $0x200000, %eax
    addl $8, %edi
    loop 3b

    /* PAE. Long mode will not start without it. */
    movl %cr4, %eax
    orl  $(1 << 5), %eax
    movl %eax, %cr4

    movl $(boot_pml4 - KERNEL_VMA), %eax
    movl %eax, %cr3

    /* EFER.LME: long mode enabled, but not yet active. */
    movl $0xC0000080, %ecx
    rdmsr
    orl  $(1 << 8), %eax
    wrmsr

    /* Paging on. This is the instruction that makes long mode active,
       and the identity map is what makes the next one fetchable. */
    movl %cr0, %eax
    orl  $(1 << 31), %eax
    movl %eax, %cr0

    lgdt (boot_gdt_ptr)
    ljmp $0x08, $low64
.size _start, . - _start

/*
 * Still running out of the identity map, now in 64-bit mode. There is no
 * far jump with a 64-bit immediate, so reaching the high mapping takes a
 * register - which is the entire reason this trampoline exists.
 */
.code64
low64:
    movabsq $high_start, %rax
    jmp *%rax

/* ------------------------------------------------------------------ */

.section .text
.code64
.type high_start, @function
high_start:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movw %ax, %fs
    movw %ax, %gs

    movabsq $stack_top, %rsp
    xorq %rbp, %rbp

    /*
     * The multiboot values were saved at physical addresses in .boot,
     * which is still identity mapped, so they are read from there. Both
     * are below 4GB, so a 32-bit load zero-extends into the argument
     * registers the System V ABI wants them in.
     */
    movl (mb_magic), %edi
    movl (mb_info), %esi
    call kmain

    /* kmain should not return. If it does, park the CPU. */
.Lhang:
    cli
    hlt
    jmp .Lhang
.size high_start, . - high_start
