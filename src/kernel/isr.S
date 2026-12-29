/*
 * isr.S - exception and IRQ stubs.
 *
 * Every vector lands in the same frame shape so idt.c has exactly one entry
 * point to reason about. The CPU pushes an error code for some exceptions
 * and not for others; the NOERR stubs push a dummy zero so the frame is
 * uniform and the common tail can pop a fixed sixteen bytes.
 *
 * IRQs are vectors 32..47 after the PIC remap, and use the NOERR form.
 *
 * Long mode has no PUSHA, so the general registers go by hand. The order
 * here is the contract with struct regs in idt.h and the two must be read
 * together; getting them out of step is silent and produces a dispatcher
 * reading the wrong field rather than a crash.
 */

.macro ISR_NOERR num
.global isr\num
.type isr\num, @function
isr\num:
    pushq $0
    pushq $\num
    jmp   isr_common
.size isr\num, . - isr\num
.endm

.macro ISR_ERR num
.global isr\num
.type isr\num, @function
isr\num:
    pushq $\num
    jmp   isr_common
.size isr\num, . - isr\num
.endm

.section .text
.code64

/* CPU exceptions. 8, 10-14 and 17 push their own error code. */
ISR_NOERR 0
ISR_NOERR 1
ISR_NOERR 2
ISR_NOERR 3
ISR_NOERR 4
ISR_NOERR 5
ISR_NOERR 6
ISR_NOERR 7
ISR_ERR   8
ISR_NOERR 9
ISR_ERR   10
ISR_ERR   11
ISR_ERR   12
ISR_ERR   13
ISR_ERR   14
ISR_NOERR 15
ISR_NOERR 16
ISR_ERR   17
ISR_NOERR 18
ISR_NOERR 19
ISR_NOERR 20
ISR_NOERR 21
ISR_NOERR 22
ISR_NOERR 23
ISR_NOERR 24
ISR_NOERR 25
ISR_NOERR 26
ISR_NOERR 27
ISR_NOERR 28
ISR_NOERR 29
ISR_NOERR 30
ISR_NOERR 31

/* Hardware interrupts: IRQ 0-7 on the master, 8-15 on the slave. */
ISR_NOERR 32
ISR_NOERR 33
ISR_NOERR 34
ISR_NOERR 35
ISR_NOERR 36
ISR_NOERR 37
ISR_NOERR 38
ISR_NOERR 39
ISR_NOERR 40
ISR_NOERR 41
ISR_NOERR 42
ISR_NOERR 43
ISR_NOERR 44
ISR_NOERR 45
ISR_NOERR 46
ISR_NOERR 47

/* Software vectors: 0x30 Win16 API call, 0x31 return from 16-bit code.
   48 goes through the common tail; 49 has its own stub below because it
   must not return where it came from. */
ISR_NOERR 48

/* ------------------------------------------------------------------ */

.macro PUSH_REGS
    pushq %rax
    pushq %rcx
    pushq %rdx
    pushq %rbx
    pushq %rbp
    pushq %rsi
    pushq %rdi
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
.endm

.macro POP_REGS
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rdi
    popq %rsi
    popq %rbp
    popq %rbx
    popq %rdx
    popq %rcx
    popq %rax
.endm

/*
 * Common tail.
 *
 * The segment registers are saved and reloaded because an interrupt does
 * not reload DS: entered from 16-bit ring 3 code, DS still holds whatever
 * the application had, and the first access to a kernel global through it
 * would read nonsense or fault. The CPU has already switched to the ring 0
 * stack out of the TSS by this point.
 *
 * There is no PUSHQ %ds in long mode, so each segment register goes via a
 * general register. They are pushed in the order struct regs declares them
 * last-first, which is to say gs is at the lowest address.
 */
.global isr_common
.type isr_common, @function
isr_common:
    PUSH_REGS

    movq  %ds, %rax
    pushq %rax
    movq  %es, %rax
    pushq %rax
    movq  %fs, %rax
    pushq %rax
    movq  %gs, %rax
    pushq %rax

    /*
     * DS and ES only. FS AND GS ARE NOT TOUCHED, and that is not an
     * omission - it is the whole of a bug that would have broken every
     * libc ever built against this kernel.
     *
     * Writing a selector to FS or GS RESETS THE HIDDEN BASE, and in
     * 64-bit mode that base is the MSR a process sets through
     * arch_prctl to anchor its thread-local storage. Loading a kernel
     * selector here therefore destroys the process's TLS on the first
     * interrupt after it is set up - a timer tick, arriving at no
     * particular moment, after which every thread-local read is an
     * offset from zero.
     *
     * Nothing needs them loaded. In 64-bit mode DS, ES and SS have no
     * base at all, so kernel data is reachable whatever they hold; the
     * kernel uses neither FS nor GS; and 16-bit code that set FS keeps
     * it, because it was never changed. They are still SAVED, because a
     * fault report that cannot show them is harder to read.
     */
    movw  $0x10, %ax                /* SEL_KDATA */
    movw  %ax, %ds
    movw  %ax, %es

    /* The frame is the argument, and the first argument is RDI. */
    movq  %rsp, %rdi
    call  isr_dispatch

    /* The same in reverse, and for the same reason: restoring FS and GS
       would write the selectors back and zero the bases all over again.
       They were not changed, so there is nothing to put back. */
    addq  $16, %rsp                 /* the saved gs and fs */
    popq  %rax
    movw  %ax, %es
    popq  %rax
    movw  %ax, %ds

    POP_REGS
    addq  $16, %rsp                 /* vector and error code */
    iretq
.size isr_common, . - isr_common

/*
 * Vector 0x31: 16-bit code returning from a call the kernel made into it.
 *
 * This one cannot go through the common tail, because it must not return
 * where it came from. win16_enter left the kernel stack pointer in
 * g_call16_sp before dropping to ring 3; the job here is to abandon the
 * interrupt frame entirely, put that stack back, and return as though
 * win16_enter had simply returned. DX:AX carries the 16-bit return value
 * and is folded into EAX on the way.
 *
 * RIP-relative addressing is used for g_call16_sp deliberately: DS at this
 * moment still belongs to the application, and RIP-relative does not go
 * through it.
 */
.global isr49
.type isr49, @function
isr49:
    /*
     * **WHILE A DOS EXTENDER'S PROGRAM RUNS, INT 31h IS DPMI**, which is
     * what every such program calls it for - and vector 0x31 is a DPL 3
     * gate here, so it arrives at this stub rather than as a fault. The
     * unwind below would abandon the frame and return to whichever
     * win16_enter last ran. So the flag is asked first, RIP-relative,
     * which in 64-bit mode does not go through the program's DS, and the
     * interrupt goes through the common tail like any other.
     */
    cmpb  $0, g_dpmi_active(%rip)
    jne   isr49_dpmi

    /*
     * **AND A WIN16 PROGRAM'S OWN INT 31h IS DPMI TOO**, which 386
     * enhanced Windows answered for every program: MSVIDEO.DLL reads
     * and writes descriptors through it. The return stub is the INT at
     * offset 0 of the thunk segment, so a return arrives with IP 2 and
     * that selector; anything else goes through the common tail to
     * win16_dpmi. RCX is the program's until the tail has saved it.
     */
    cmpq  $2, 0(%rsp)
    jne   isr49_dpmi
    pushq %rcx
    movzwl g_thunk_sel16(%rip), %ecx
    cmpq  %rcx, 16(%rsp)
    popq  %rcx
    jne   isr49_dpmi
    movw  $0x10, %cx                /* kernel data, before touching memory */
    movw  %cx, %ds
    movw  %cx, %es
    movw  %cx, %fs
    movw  %cx, %gs

    movzwl %ax, %ecx
    movzwl %dx, %eax
    shll  $16, %eax
    orl   %ecx, %eax                /* EAX = DX:AX, zero-extended into RAX */

    /*
     * **AND WHERE THE 16-BIT STACK WAS WHEN IT CAME BACK**, before the
     * frame that says so is abandoned. A callee that cleaned the wrong
     * number of bytes returns here with SP somewhere other than where
     * the call began, and nothing else will ever see it - win16_call_on
     * compares. RSP is the fourth slot of the frame: RIP, CS, RFLAGS,
     * RSP, SS. R11 is caller-saved, which is what this returns as.
     */
    movq  24(%rsp), %r11
    movq  %r11, g_call16_ret_sp(%rip)

    movq  g_call16_sp(%rip), %rsp
    popq  %r15
    popq  %r14
    popq  %r13
    popq  %r12
    popq  %rbx
    popq  %rbp
    ret
.size isr49, . - isr49

isr49_dpmi:
    pushq $0
    pushq $49
    jmp   isr_common

/*
 * Drop to ring 3 and run a DOS extender's 32-bit program (18.3).
 *
 *   uint32_t dpmi_enter(uint32_t eip, uint32_t esp)
 *
 * win16_enter's shape exactly - the same saved kernel stack pointer, the
 * same two ring 0 stack pointers written under cli in the same order, for
 * the same reasons - with a 32-bit EIP and ESP, and the selectors read
 * out of g_dpmi_sel rather than passed: CS, SS, DS, ES, FS and GS, in
 * that order. In 64-bit mode DS is not consulted for a RIP-relative read,
 * so loading the program's selectors before the last read is safe here.
 *
 * It returns only through dpmi_leave, which a trap handler calls when the
 * program exits - the value it is given is what this returns.
 */
.global dpmi_enter
.type dpmi_enter, @function
dpmi_enter:
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    cli
    movq  %rsp, g_call16_sp(%rip)
    movq  g_rsp0_slot(%rip), %rax
    testq %rax, %rax
    jz    1f
    movq  %rsp, (%rax)
1:
    movq  g_tss_rsp0(%rip), %rax
    movq  %rsp, (%rax)

    movzwq g_dpmi_sel+2(%rip), %rax /* ss */
    pushq %rax
    movl  %esi, %eax                /* esp */
    pushq %rax
    pushq $0x0202                   /* IF set, IOPL 0 */
    movzwq g_dpmi_sel(%rip), %rax   /* cs */
    pushq %rax
    movl  %edi, %eax                /* eip */
    pushq %rax

    movw  g_dpmi_sel+6(%rip), %ax
    movw  %ax, %es
    movw  g_dpmi_sel+8(%rip), %ax
    movw  %ax, %fs
    movw  g_dpmi_sel+10(%rip), %ax
    movw  %ax, %gs
    movw  g_dpmi_sel+4(%rip), %ax
    movw  %ax, %ds

    xorl  %eax, %eax
    xorl  %ebx, %ebx
    xorl  %ecx, %ecx
    xorl  %edx, %edx
    xorl  %esi, %esi
    xorl  %edi, %edi
    xorl  %ebp, %ebp
    iretq
.size dpmi_enter, . - dpmi_enter

/*
 *   void dpmi_leave(uint32_t code)
 *
 * Abandon the trap frame the caller is running on and return from
 * dpmi_enter with `code`, which is isr49's unwind called from C. FS and
 * GS are nulled because they held the program's selectors and nothing
 * else will reload them.
 */
.global dpmi_leave
.type dpmi_leave, @function
dpmi_leave:
    movl  %edi, %eax
    xorl  %ecx, %ecx
    movw  %cx, %fs
    movw  %cx, %gs
    movw  $0x10, %cx
    movw  %cx, %ds
    movw  %cx, %es
    movq  g_call16_sp(%rip), %rsp
    popq  %r15
    popq  %r14
    popq  %r13
    popq  %r12
    popq  %rbx
    popq  %rbp
    ret
.size dpmi_leave, . - dpmi_leave

/*
 * Drop to ring 3 and run 16-bit code.
 *
 *   uint32_t win16_enter(uint16_t cs, uint16_t ip, uint16_t ss, uint16_t sp,
 *                        uint16_t ds)
 *
 * Arguments arrive in DI, SI, DX, CX, R8W under the System V ABI rather
 * than on the stack, which is the one place this differs from the 32-bit
 * version beyond the register widths.
 *
 * IRET is the only way down: a far jump cannot lower the privilege level.
 * In long mode IRETQ always pops all five slots, so SS and RSP are not
 * optional the way they were in 32-bit. The processor nulls DS, ES, FS and
 * GS on the way if they are selectors ring 3 may not use, which the
 * kernel's are, so DS is loaded here with the module's own data selector
 * just before the IRETQ. A DPL 3 selector survives the transition; passing
 * 0 leaves 16-bit code to set up its own.
 *
 * Nothing may touch a kernel global between loading DS and the IRETQ.
 */
.global win16_enter
.type win16_enter, @function
win16_enter:
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    /*
     * **INTERRUPTS OFF FROM HERE TO THE IRETQ**, which turns them back
     * on: the frame below carries RFLAGS 0x0202. Two copies of the ring
     * 0 stack pointer are written below - the TSS, which the processor
     * reads, and the thread's slot, which the scheduler restores the TSS
     * FROM on every switch back to this thread. A timer preemption
     * between the two writes - which ring 0 allows - came back with the
     * TSS restored from the slot that had not been written yet, so the
     * next trap out of the 16-bit code this drops into pushed its frame
     * at the OUTER level's stack pointer, over the live kernel call
     * chain. The fault arrived later and elsewhere, as an invalid opcode
     * at ring 0 at a wild low address once a `ret` read what the trap's
     * own printing had left there - seen in 17.7 and twice in 17.9, and
     * caught by `win16_check_entry` in 17.9's PIF Editor trace with the
     * frame 0x248 bytes above the slot's value.
     *
     * The slot is also written FIRST now, so the order alone would be
     * enough: a preemption between the writes then restores the TSS to
     * the value about to be written anyway. The cli is what makes it a
     * rule rather than an argument about which window is harmless.
     */
    cli

    movq  %rsp, g_call16_sp(%rip)

    /*
     * In the THREAD first, because the TSS is not per-thread state: a
     * yield from inside 16-bit code - which GetMessage does every time
     * its queue is empty - has to come back to this stack rather than to
     * the top of the thread's. The scheduler restores from the slot,
     * which it repoints on every switch.
     */
    movq  g_rsp0_slot(%rip), %rax
    testq %rax, %rax
    jz    1f
    movq  %rsp, (%rax)
1:

    /*
     * MOVE THE RING 0 STACK DOWN TO HERE BEFORE DROPPING.
     *
     * The processor takes the ring 0 stack pointer from TSS.RSP0 on every
     * transition from ring 3, and it is the SAME address every time. So a
     * drop to ring 3 taken from INSIDE a ring 3 call - which is what a
     * window procedure is - has its interrupt frame pushed exactly on top
     * of the frame the outer call is still going to return through.
     *
     * The symptom is not a fault. The outer IRETQ pops RIP, CS and SS:RSP
     * that now belong to the INNER call, so the outer 16-bit code returns
     * into the middle of the callback's return stub with a ring 0 address
     * in its stack pointer - and the return value the kernel carefully put
     * in RAX goes nowhere at all.
     *
     * RSP here is below everything this level has on the stack, so the
     * nested entry pushes into memory nothing is using. win16_call_on
     * puts the old value back, because the outer level's transitions must
     * go on landing where they did.
     */
    movq  g_tss_rsp0(%rip), %rax
    movq  %rsp, (%rax)

    /* Build the IRETQ frame: SS, RSP, RFLAGS, CS, RIP. */
    movzwq %dx, %rax                /* ss */
    pushq %rax
    movzwq %cx, %rax                /* sp */
    pushq %rax
    pushq $0x0202                   /* RFLAGS: IF set, IOPL 0 */
    movzwq %di, %rax                /* cs */
    pushq %rax
    movzwq %si, %rax                /* ip */
    pushq %rax

    /*
     * **SOME 16-BIT CODE TAKES ITS ARGUMENTS IN REGISTERS**, which is
     * not a curiosity: a library's entry point is one of exactly two
     * things in the whole of Win16 that does, and InitTask - which
     * RETURNS six of them - is the other.
     *
     * RECORDER.DLL's entry begins `jcxz`, so the heap size is in CX and
     * not on the stack, and its `retf` carries no immediate, so it pops
     * nothing because it was never passed anything. DI is the instance
     * and ES:SI the command line.
     *
     * Read here, BEFORE DS is loaded, because nothing may touch a
     * kernel global between that and the IRETQ - and %rbx is free,
     * because its own value is already saved on the stack above.
     */
    movw  g_enter_cx(%rip), %cx
    movw  g_enter_di(%rip), %di
    movw  g_enter_si(%rip), %si
    movw  g_enter_es(%rip), %bx
    movw  g_enter_bx(%rip), %r11w

    /*
     * **AND THEY ARE FOR ONE ENTRY**, December 2026: a task's own entry
     * now sets them too, and a task's entry is a call that does not
     * return until the task has ended - so values left standing would
     * reach every window procedure called back into it. Cleared here,
     * while kernel memory may still be written.
     */
    movw  $0, g_enter_cx(%rip)
    movw  $0, g_enter_di(%rip)
    movw  $0, g_enter_si(%rip)
    movw  $0, g_enter_es(%rip)
    movw  $0, g_enter_bx(%rip)

    movw  %r8w, %ax                 /* ds, last thing before the drop */
    movw  %ax, %ds
    movw  %ax, %es
    testw %bx, %bx                  /* an ES of its own, if one was asked */
    jz    2f
    movw  %bx, %es
2:
    movw  %r11w, %bx                /* BX, a task's stack size */
    iretq
.size win16_enter, . - win16_enter

/* MSI-X's eight, December 2026 (msi.c): through isr_common like the
   legacy lines, installed by msi.c rather than by idt_init's loop. */
ISR_NOERR 80
ISR_NOERR 81
ISR_NOERR 82
ISR_NOERR 83
ISR_NOERR 84
ISR_NOERR 85
ISR_NOERR 86
ISR_NOERR 87

.section .rodata
.align 8
.global msi_stubs
msi_stubs:
    .quad isr80, isr81, isr82, isr83, isr84, isr85, isr86, isr87

.section .text
/* Indexed by vector, so idt_init can install every stub in one loop. */
.section .rodata
.align 8
.global isr_stubs
isr_stubs:
    .quad isr0,  isr1,  isr2,  isr3,  isr4,  isr5,  isr6,  isr7
    .quad isr8,  isr9,  isr10, isr11, isr12, isr13, isr14, isr15
    .quad isr16, isr17, isr18, isr19, isr20, isr21, isr22, isr23
    .quad isr24, isr25, isr26, isr27, isr28, isr29, isr30, isr31
    .quad isr32, isr33, isr34, isr35, isr36, isr37, isr38, isr39
    .quad isr40, isr41, isr42, isr43, isr44, isr45, isr46, isr47
    .quad isr48, isr49
