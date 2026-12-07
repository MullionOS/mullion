/*
 * low.S - the descent into 16-bit code, the way back, and the 16-bit
 * payload itself.
 *
 * The shape is milestone 6's, because that one is known to work: a far
 * transfer cannot lower the privilege level, so getting to ring 3 is an
 * IRET, and the way back is a software interrupt. The only difference is
 * that everything on this side is 64-bit and the IRET is IRETQ.
 *
 * INT 0x30 is a checkpoint: it records AX and returns to the 16-bit code.
 * INT 0x31 is the end: it records AX and unwinds to spike_enter16's
 * caller, abandoning the interrupt frame, exactly as isr49 does in the
 * kernel proper.
 */

/*
 * Selectors into the LDT, by the kernel's own convention: index shifted
 * up three, then TI to say LDT and RPL 3, so they end in 7 or F.
 */
.set SEL_CODE16,  0x0F                  /* LDT index 1, TI=1, RPL=3 */
.set SEL_DATA16,  0x17                  /* LDT index 2, TI=1, RPL=3 */

/* Offsets inside the 16-bit segment, which is the only thing 16-bit code
   can address. A bare symbol would be a linked address above 1MB. */
.set ENTRY16_OFF, (code16_entry - seg16_base)
.set STACK16_OFF, (stack16_top - seg16_base)
.set DATA16_OFF,  (data16 - seg16_base)

.section .data
.align 8
.global g_saved_rsp
g_saved_rsp:    .quad 0
.global g_ax1
g_ax1:          .quad 0
.global g_ax2
g_ax2:          .quad 0
.global g_reached16
g_reached16:    .quad 0

/* ------------------------------------------------------------------ */

.section .text
.code64

/*
 * Build an IRETQ frame pointing at the 16-bit segment and take it. In
 * long mode IRET always pops all five slots, so SS and RSP are not
 * optional the way they are in 32-bit.
 */
.global spike_enter16
spike_enter16:
    movq    %rsp, g_saved_rsp(%rip)

    movq    $SEL_DATA16, %rax
    pushq   %rax                        /* SS     */
    movq    $STACK16_OFF, %rax
    pushq   %rax                        /* RSP    */
    movq    $0x002, %rax                /* RFLAGS, interrupts off */
    pushq   %rax
    movq    $SEL_CODE16, %rax
    pushq   %rax                        /* CS     */
    movq    $ENTRY16_OFF, %rax
    pushq   %rax                        /* RIP    */
    iretq

/*
 * A checkpoint. It must clobber nothing at all, because the 16-bit code
 * carries on with the registers it had; RIP-relative addressing is used
 * deliberately, since DS at this moment still belongs to the application.
 */
.global isr48
isr48:
    movq    %rax, g_ax1(%rip)
    movq    $1, g_reached16(%rip)
    iretq

/*
 * The end. Put the kernel stack back and return into whoever called
 * spike_enter16; the interrupt frame is simply abandoned.
 */
.global isr49
isr49:
    movq    %rax, g_ax2(%rip)
    movq    g_saved_rsp(%rip), %rsp
    ret

/* ------------------------------------------------------------------ */

/*
 * Exceptions. This is the whole diagnostic value of the spike: if 16-bit
 * compatibility mode is refused, it is refused as a #GP with the
 * offending selector in the error code, and printing that is the
 * difference between an answer and a reboot loop.
 */
.macro EXC_NOERR vec
.global isr\vec
isr\vec:
    pushq   $0
    pushq   $\vec
    jmp     exc_common
.endm

.macro EXC_ERR vec
.global isr\vec
isr\vec:
    pushq   $\vec
    jmp     exc_common
.endm

EXC_NOERR 0
EXC_NOERR 1
EXC_NOERR 2
EXC_NOERR 3
EXC_NOERR 4
EXC_NOERR 5
EXC_NOERR 6
EXC_NOERR 7
EXC_ERR   8
EXC_NOERR 9
EXC_ERR   10
EXC_ERR   11
EXC_ERR   12
EXC_ERR   13
EXC_ERR   14
EXC_NOERR 15
EXC_NOERR 16
EXC_ERR   17
EXC_NOERR 18
EXC_NOERR 19

exc_common:
    /*
     * The stack now holds: vector, error code, then the CPU's RIP, CS,
     * RFLAGS, RSP, SS. Hand the first four to C as arguments; there is no
     * returning from here, so nothing needs saving.
     */
    movq    0(%rsp), %rdi               /* vector     */
    movq    8(%rsp), %rsi               /* error code */
    movq    16(%rsp), %rdx              /* RIP        */
    movq    24(%rsp), %rcx              /* CS         */
    movq    $istack_top, %rsp
    call    exc_report
1:
    hlt
    jmp     1b

/* ------------------------------------------------------------------ */

/*
 * The 16-bit payload, and the memory it uses. All of it lives in one
 * section so that a single 64K segment covers the code, its data and its
 * stack, and every offset inside is symbol - seg16_base. Pushing a bare
 * symbol would push a linked address above 1MB, which is not an offset
 * into anything.
 */
.section .seg16, "awx"
.code16
.global seg16_base
seg16_base:

.global code16_entry
code16_entry:
    /*
     * The privilege change nulled DS, so there is not one yet. Take it
     * from CS, which works because the code descriptor is readable - the
     * same trick a single-segment Win16 module uses.
     */
    movw    %cs, %bx
    movw    %bx, %ds

    /* Registers only, so that the first checkpoint proves execution and
       nothing else. 0x1234 + 0x1111 = 0x2345. */
    movw    $0x1234, %ax
    addw    $0x1111, %ax
    int     $0x30

    /* Now a word through DS, which proves 16-bit addressing and that the
       segment base is being applied. 0x2345 + 0x1111 = 0x3456. */
    movw    DATA16_OFF, %bx
    addw    %bx, %ax
    int     $0x31

    /* Unreachable: INT 0x31 does not come back. */
1:
    jmp     1b

.align 2
data16:
    .word   0x1111

.align 16
stack16_bottom:
    .space  512
.global stack16_top
stack16_top:
