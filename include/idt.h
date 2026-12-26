#ifndef IDT_H
#define IDT_H

#include "types.h"

/*
 * The frame the stubs in isr.S build, in memory order: the segment
 * registers, the general registers from PUSHA, then the vector and error
 * code we pushed, then the frame the CPU pushed.
 *
 * rsp3 and ss3 are ALWAYS present in long mode, unlike 32-bit, where they
 * appeared only for an interrupt taken at ring 3: IRET in long mode pops
 * all five slots whatever the privilege change, so the CPU always pushes
 * all five. They are how the Win16 dispatcher finds the 16-bit stack its
 * arguments are sitting on, so they are the most load-bearing part of this
 * structure.
 *
 * There is no PUSHA in 64-bit mode. The stubs push the fifteen general
 * registers by hand, in the order below, and the order is the contract
 * between isr.S and this declaration.
 *
 * The segment registers have to be saved and reloaded now that ring 3
 * exists: an interrupt does not reload DS, so a handler entered from 16-bit
 * code would otherwise be reading kernel globals through an application's
 * data selector.
 */
struct regs {
    uint64_t gs, fs, es, ds;
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rdi, rsi, rbp, rbx, rdx, rcx, rax;
    uint64_t int_no, err_code;
    uint64_t rip, cs, rflags;
    uint64_t rsp3, ss3;
};

typedef void (*irq_handler_t)(struct regs *r);

/* Software vectors. 0x30 is a Win16 API call arriving from a thunk; 0x31 is
   16-bit code returning from a call the kernel made into it. */
#define VEC_WIN16_CALL   0x30
#define VEC_WIN16_RETURN 0x31
#define IDT_USED         0x32

/* SMP 37.2: the local APIC timer and spurious vectors of the other
   processors, outside the range isr_common serves. */
#define VEC_AP_TIMER     0xEF
#define VEC_AP_SPURIOUS  0xFF
#define VEC_TLB          0xEE   /* 37.2 step 4: flush your TLB */
void idt_set_handler(int vec, void (*handler)(void));

void idt_init(void);
void idt_load_ap(void);          /* another processor: smp.c */
void irq_install(int irq, irq_handler_t fn);
void irq_mask(int irq);
void irq_unmask(int irq);

/* How many handlers share a line, and whether it is masked - asked by a
   driver before it masks a line somebody else also needs. */
int  irq_handlers(int irq);
int  irq_masked(int irq);

#endif
