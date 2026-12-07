/*
 * switch.S - the context switch.
 *
 * One function, and every thread change in the kernel goes through it.
 * Only the callee-saved registers need saving, because a context switch
 * looks like an ordinary function call to whoever called it: the System V
 * ABI already says the caller-saved ones may be destroyed by a call.
 *
 * RFLAGS goes too, and that is not decoration. A thread switched away
 * from inside an interrupt handler had interrupts off, and must resume
 * with them off; one switched away from thread_yield had them on. Getting
 * that wrong enables interrupts in the middle of a handler, which fails
 * somewhere else entirely.
 */

.section .text
.code64

/* void context_switch(uint64_t *save_rsp, uint64_t load_rsp) */
.global context_switch
.type context_switch, @function
context_switch:
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    pushfq

    movq  %rsp, (%rdi)              /* where we were */
    movq  %rsi, %rsp                /* where we are going */

    popfq
    popq  %r15
    popq  %r14
    popq  %r13
    popq  %r12
    popq  %rbx
    popq  %rbp
    ret
.size context_switch, . - context_switch

/*
 * Where a brand new thread starts. thread_create leaves the thread
 * pointer in the saved R12, because that is a register context_switch
 * restores and there is no other way to pass an argument through a
 * return into code that was never called.
 */
.global thread_start
.type thread_start, @function
thread_start:
    movq  %r12, %rdi
    call  thread_trampoline
1:
    hlt
    jmp   1b
.size thread_start, . - thread_start
