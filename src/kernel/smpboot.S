/*
 * smpboot.S - where another processor starts, SMP stage 1.
 *
 * A processor woken by a startup IPI begins in REAL MODE at the page the
 * IPI names, CS = page >> 4 and IP = 0, which has to be below a megabyte.
 * So this is not run where it is linked: smp.c copies the bytes between
 * smp_tramp_start and smp_tramp_end to a free page under 1 MB
 * (mem_low_page) and fills in the fields at the end. Everything here
 * therefore addresses itself by its distance from smp_tramp_start:
 *
 *   - in real mode, DS = CS, so a distance is an address;
 *   - in protected mode EBX holds the page's linear base, worked out from
 *     CS before leaving real mode;
 *   - in 64-bit mode, RIP-relative addressing.
 *
 * The climb is boot.S's: a temporary GDT, protection, PAE and the
 * kernel's own page tables, long mode with NX so that a page-table entry
 * with bit 63 set is not a reserved-bit fault, paging, and a far jump to
 * 64-bit code - which jumps to smp.c's ap_main on the stack it was given.
 * The page is identity mapped in the kernel's address space, which is
 * what keeps the instruction after the CR0 write fetchable.
 *
 * Interrupts stay off throughout; ap_main loads the kernel's GDT and IDT.
 */

    .section .rodata
    .globl smp_tramp_start
    .globl smp_tramp_end
    .globl smp_tramp_cr3
    .globl smp_tramp_efer
    .globl smp_tramp_stack
    .globl smp_tramp_entry

#define OFF(x) ((x) - smp_tramp_start)

    .code16
    .balign 16
smp_tramp_start:
    cli
    cld
    movw    %cs, %ax
    movw    %ax, %ds
    movzwl  %ax, %ebx
    shll    $4, %ebx                    /* the page's linear base */

    /* The three addresses that depend on where the page is. */
    leal    OFF(tr_gdt)(%ebx), %eax
    movl    %eax, OFF(tr_gdtp) + 2
    leal    OFF(tr_pm32)(%ebx), %eax
    movl    %eax, OFF(tr_far32)
    leal    OFF(tr_lm64)(%ebx), %eax
    movl    %eax, OFF(tr_far64)

    lgdtl   OFF(tr_gdtp)
    movl    %cr0, %eax
    orl     $1, %eax                    /* PE */
    movl    %eax, %cr0
    ljmpl   *OFF(tr_far32)

    .code32
tr_pm32:
    movl    $0x10, %eax
    movw    %ax, %ds
    movw    %ax, %es
    movw    %ax, %ss

    movl    %cr4, %eax
    orl     $0x20, %eax                 /* PAE */
    movl    %eax, %cr4
    movl    OFF(smp_tramp_cr3)(%ebx), %eax
    movl    %eax, %cr3

    movl    $0xC0000080, %ecx           /* EFER: LME, and NXE when the  */
    movl    OFF(smp_tramp_efer)(%ebx), %eax /* first processor has it  */
    xorl    %edx, %edx
    wrmsr

    movl    %cr0, %eax
    orl     $0x80000001, %eax           /* PG */
    movl    %eax, %cr0
    ljmpl   *OFF(tr_far64)(%ebx)

    .code64
tr_lm64:
    movq    smp_tramp_stack(%rip), %rsp
    movq    smp_tramp_entry(%rip), %rax
    jmpq    *%rax

    .balign 8
tr_gdt:
    .quad   0
    .quad   0x00CF9A000000FFFF          /* 0x08: 32-bit code */
    .quad   0x00CF92000000FFFF          /* 0x10: data        */
    .quad   0x00AF9A000000FFFF          /* 0x18: 64-bit code */
tr_gdtp:
    .word   tr_gdtp - tr_gdt - 1
    .long   0                           /* filled in above   */
    .balign 4
tr_far32:
    .long   0
    .word   0x08
    .balign 4
tr_far64:
    .long   0
    .word   0x18

    /* Filled in by smp.c before each startup IPI. */
    .balign 8
smp_tramp_cr3:
    .quad   0
smp_tramp_efer:
    .quad   0
smp_tramp_stack:
    .quad   0
smp_tramp_entry:
    .quad   0
smp_tramp_end:

/*
 * SMP 37.2: what another processor's local APIC timer and spurious
 * vector run. Not isr_common, whose work - Win16, the extender, the 8259
 * - is the first processor's; these interrupt only ring 0 code on the
 * processor they arrive at, so the caller-saved registers are all there
 * is to keep. The processor aligns RSP to sixteen before its five-quad
 * frame, so nine pushes leave it aligned for the call. No XMM register
 * is touched: the kernel is built -mno-sse.
 */
    .text
    .globl smp_timer_stub
    .globl smp_spurious_stub
smp_timer_stub:
    /* From a process at ring 3 it goes the long way, through isr_dispatch
       with the kernel lock, so a pending signal is delivered (37.2 step
       3). CS is the second quad of the frame. */
    testb   $3, 8(%rsp)
    jz      1f
    pushq   $0
    pushq   $0xEF                   /* VEC_AP_TIMER */
    jmp     isr_common
1:
    pushq   %rax
    pushq   %rcx
    pushq   %rdx
    pushq   %rsi
    pushq   %rdi
    pushq   %r8
    pushq   %r9
    pushq   %r10
    pushq   %r11
    cld
    leaq    72(%rsp), %rdi          /* the interrupt frame, past 9 pushes */
    call    smp_ap_tick
    popq    %r11
    popq    %r10
    popq    %r9
    popq    %r8
    popq    %rdi
    popq    %rsi
    popq    %rdx
    popq    %rcx
    popq    %rax
    iretq

    /* A spurious interrupt is not acknowledged. */
smp_spurious_stub:
    iretq

    /*
     * 37.2 step 4: a TLB shootdown, from whichever ring. Never the long
     * way: the processor that sent it holds the kernel lock and is
     * waiting for this one, so this must not want the lock.
     */
    .globl smp_tlb_stub
smp_tlb_stub:
    pushq   %rax
    pushq   %rcx
    pushq   %rdx
    pushq   %rsi
    pushq   %rdi
    pushq   %r8
    pushq   %r9
    pushq   %r10
    pushq   %r11
    cld
    call    smp_tlb_ipi
    popq    %r11
    popq    %r10
    popq    %r9
    popq    %r8
    popq    %rdi
    popq    %rsi
    popq    %rdx
    popq    %rcx
    popq    %rax
    iretq
