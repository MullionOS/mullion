/*
 * syscall.S - the SYSCALL entry point, and the way into ring 3.
 *
 * SYSCALL is fast because it does almost nothing: it puts the return
 * address in RCX and the flags in R11, loads CS and SS from STAR, and
 * jumps to LSTAR. In particular IT DOES NOT SWITCH STACKS. The first
 * instruction here runs at ring 0 on the user's stack, which is the
 * single most important fact about this file - touching memory before
 * swapping RSP means trusting a pointer ring 3 chose.
 *
 * The usual answer is SWAPGS and a per-CPU block. This is uniprocessor,
 * so the kernel stack is a variable, and the two places that have to
 * change when there is a second processor are marked.
 *
 * Register convention is Linux's, because a Linux personality is where
 * this is going and inventing a different one would be a gratuitous
 * incompatibility: number in RAX, arguments in RDI, RSI, RDX, R10, R8,
 * R9. R10 rather than RCX, because SYSCALL has already taken RCX.
 */

.section .data
.align 16
.global syscall_kernel_rsp
/* The kernel stack to switch to, kept current by the scheduler. On a
   multiprocessor this becomes a per-CPU field reached through GS. */

.section .text

.global syscall_entry
.type syscall_entry, @function
syscall_entry:
    /*
     * Off the user stack before anything else touches memory. The global
     * is safe for exactly these two instructions because SFMASK cleared
     * IF on entry, so nothing can run in between; it is on the kernel
     * stack a moment later, before interrupts come back on. (The other
     * half of what a second processor would need GS for.)
     */
    /*
     * SMP 37.2: the stack and the place to park the user's are each
     * processor's, in syscall.c's g_sysc - found through the kernel GS
     * base, which swapgs exchanges with the user's for exactly these
     * instructions and back. Nothing else in the kernel uses GS, and
     * the task register cannot be read here: no register is free.
     */
    swapgs
    movq %rsp, %gs:8
    movq %gs:0, %rsp

    /*
     * Sixteen pushes, which is 128 bytes and therefore keeps RSP
     * sixteen-byte aligned for the call. An odd number would not, and a
     * misaligned stack is the kind of thing that works until the first
     * function that touches an XMM register.
     *
     * SIX OF THEM ARE THE CALLEE-SAVED REGISTERS, and they are here for
     * signals rather than for the call. C preserves them, so a system
     * call never needed them saved - but rt_sigreturn has to restore a
     * whole machine, sometimes one captured by a fault, and this frame
     * is the only thing it can write. Six pushes and six pops per
     * system call is what that costs.
     *
     * The order is the struct in syscall.h read backwards.
     */
    pushq %gs:8
    swapgs
    pushq %r15
    pushq %r14
    pushq %r13
    pushq %r12
    pushq %rbp
    pushq %rbx
    pushq %rcx                      /* user RIP    */
    pushq %r11                      /* user RFLAGS */
    pushq %r9
    pushq %r8
    pushq %r10
    pushq %rdx
    pushq %rsi
    pushq %rdi
    pushq %rax

    /*
     * Interrupts back on. A system call may take a while and holding
     * them off for the whole of one loses input - the same reasoning
     * that made the Win16 gates trap gates rather than interrupt gates.
     * Everything that had to be off is already on this thread's own
     * kernel stack, so being preempted here is ordinary.
     */
    sti

    /* The kernel lock, which a process at ring 3 does not hold - see
       klock.c. Taken with interrupts on, so the first processor goes on
       taking its devices' interrupts while it waits for it. */
    call klock_syscall_enter

    /* One argument: the frame. Shuffling six registers from the syscall
       ABI into the C one by hand is a rotation with no safe order, and
       this sidesteps it the way isr.S already does. */
    movq %rsp, %rdi
    call syscall_dispatch

    /* The return value goes back in RAX, so it overwrites the saved one
       rather than being lost to the pop - before the lock is given back,
       whose call is free to change RAX. */
    movq %rax, (%rsp)

    call klock_syscall_exit

    cli

    popq %rax
    popq %rdi
    popq %rsi
    popq %rdx
    popq %r10
    popq %r8
    popq %r9
    popq %r11                       /* user RFLAGS */
    popq %rcx                       /* user RIP    */
    popq %rbx
    popq %rbp
    popq %r12
    popq %r13
    popq %r14
    popq %r15
    popq %rsp                       /* user RSP, and the last thing */

    /*
     * SYSRETQ is the REX.W form. The plain SYSRET returns to 32-bit
     * compatibility mode, and the difference is one letter.
     */
    sysretq
.size syscall_entry, . - syscall_entry

/* ------------------------------------------------------------------ */

/*
 * The first entry into ring 3, which SYSRET cannot do because there is
 * nothing to return from. IRETQ can, and in long mode it always pops all
 * five slots, so the frame is fixed: SS, RSP, RFLAGS, CS, RIP.
 *
 * void user_enter(uint64_t rip, uint64_t rsp);
 */
.global user_enter
.type user_enter, @function
user_enter:
    movq %rdi, %rax                 /* entry point */
    movq %rsi, %rcx                 /* user stack  */

    /*
     * IRETQ loads CS and SS. It does not touch DS, ES, FS or GS, and a
     * ring 0 selector left in DS would be one ring 3 keeps using.
     *
     * FS and GS are set NULL rather than to the data selector, because
     * in 64-bit mode their bases come from MSRs and writing any selector
     * resets the base to zero. A process's thread-local storage lives in
     * the FS base, so leaving the selector null is what lets arch_prctl
     * be the only thing that decides where it points.
     */
    movw $0x3B, %dx                 /* SEL_UDATA */
    movw %dx, %ds
    movw %dx, %es
    xorw %dx, %dx
    movw %dx, %fs
    movw %dx, %gs

    pushq $0x3B                     /* SS            */
    pushq %rcx                      /* RSP           */
    pushq $0x202                    /* RFLAGS, IF set */
    pushq $0x43                     /* CS: SEL_UCODE */
    pushq %rax                      /* RIP           */
    iretq
.size user_enter, . - user_enter

/* ------------------------------------------------------------------ */

/*
 * Return to ring 3 with a whole register set, rather than an entry
 * point and a stack. This is how a cloned thread starts: it has never
 * made a system call, but it has to come out of one as though it had,
 * with its parent's registers and its own stack.
 *
 * void user_resume(const struct syscall_frame *f, uint64_t fs_base);
 *
 * The frame's layout is the order syscall_entry pushes in, and syscall.h
 * is the contract. RAX and user_rsp are the two fields thread_clone
 * changed; the rest are the parent's.
 *
 * THE FS BASE IS SET HERE, LAST, and that ordering is the whole reason
 * it is an argument rather than something the caller did already.
 * Writing a selector to FS resets the hidden base, so a caller that sets
 * the base and then calls this would have it cleared on the way out -
 * and a thread whose thread-local storage is at offset zero faults on
 * its first thread-local read, a long way from anything about clone.
 */
.global user_resume
.type user_resume, @function
user_resume:
    movq %rdi, %r15                 /* the frame, in a register nothing
                                       below this reloads */
    movq %rsi, %r14                 /* the thread pointer */

    movw $0x3B, %dx                 /* SEL_UDATA */
    movw %dx, %ds
    movw %dx, %es
    xorw %dx, %dx                   /* FS and GS null: in 64-bit mode
                                       the bases are MSRs and the
                                       selectors decide nothing */
    movw %dx, %fs
    movw %dx, %gs

    /* Now, after the writes that would have undone it. */
    testq %r14, %r14
    jz 1f
    movq %r14, %rax
    movq %r14, %rdx
    shrq $32, %rdx
    movl $0xC0000100, %ecx          /* MSR_FS_BASE */
    wrmsr
1:

    /* The iret frame, from the saved one. The offsets are the struct
       in syscall.h, which grew six fields in 12.19. */
    pushq $0x3B                     /* SS      */
    pushq 120(%r15)                 /* user_rsp */
    pushq 56(%r15)                  /* r11 -> RFLAGS */
    pushq $0x43                     /* CS      */
    pushq 64(%r15)                  /* rcx -> RIP    */

    /* Then the general registers the child expects to still hold what
       its parent had. R15 last, because it is the pointer. */
    movq  8(%r15), %rdi
    movq 16(%r15), %rsi
    movq 24(%r15), %rdx
    movq 32(%r15), %r10
    movq 40(%r15), %r8
    movq 48(%r15), %r9
    movq 64(%r15), %rcx
    movq 56(%r15), %r11
    movq 72(%r15), %rbx
    movq 80(%r15), %rbp
    movq 88(%r15), %r12
    movq 96(%r15), %r13
    movq 104(%r15), %r14
    movq  0(%r15), %rax
    movq 112(%r15), %r15

    iretq
.size user_resume, . - user_resume
