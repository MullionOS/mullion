/*
 * idt.c - interrupt descriptor table, 8259 PIC, IRQ dispatch.
 *
 * The PICs come out of reset mapped over the CPU's own exception vectors,
 * so a keyboard interrupt would arrive as #GP and a timer tick as #DF. They
 * get remapped to 0x20 and 0x28 before anything is unmasked.
 *
 * Everything stays masked until a handler is installed, so a device that
 * starts chattering before we are ready cannot spin us.
 */

#include "win32.h"
#include "idt.h"
#include "io.h"
#include "win16.h"
#include "dosint.h"
#include "dpmi.h"
#include "thread.h"
#include "serial.h"
#include "screenlog.h"
#include "signal.h"
#include "mem.h"
#include "seg.h"
#include "errrep.h"
#include "klock.h"
#include "smp.h"
#include "msi.h"

#define IDT_ENTRIES  256
#define IRQ_BASE     32

#define PIC1_CMD     0x20
#define PIC1_DATA    0x21
#define PIC2_CMD     0xA0
#define PIC2_DATA    0xA1

#define ICW1_INIT    0x11       /* edge triggered, cascade, expect ICW4 */
#define ICW4_8086    0x01
#define PIC_EOI      0x20
#define PIC_READ_ISR 0x0B

/*
 * A long-mode gate is sixteen bytes, not eight: the offset is 64 bits and
 * there is an IST field where the 32-bit form had a zero byte. IST 0 means
 * "use the stack the TSS names for the target privilege level", which is
 * RSP0 and is what we want.
 */
struct idt_entry {
    uint16_t offset_lo;
    uint16_t selector;
    uint8_t  ist;
    uint8_t  flags;
    uint16_t offset_mid;
    uint32_t offset_hi;
    uint32_t reserved;
} __attribute__((packed));

struct idt_ptr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

extern uint64_t isr_stubs[IDT_USED];

static struct idt_entry g_idt[IDT_ENTRIES];
static struct idt_ptr   g_idtp;
/*
 * A CHAIN per line, not one handler. PCI devices share interrupts as a
 * matter of course - on a QEMU machine the sound card and the network
 * card both land on IRQ 11 - and a table with room for one means the
 * second driver to install silently replaces the first. The symptom is
 * one device working perfectly and another that is simply deaf,
 * depending on initialisation order.
 *
 * Every handler on a line is called; each is expected to look at its
 * own device and do nothing if the interrupt was not its.
 */
#define IRQ_CHAIN 4

static irq_handler_t    g_handlers[16][IRQ_CHAIN];

/* Shadow of the PIC masks. Reading them back works, but keeping our own
   copy means a mask change never races with a device writing the port. */
static uint8_t g_mask1 = 0xFF;
static uint8_t g_mask2 = 0xFF;

static const char *const g_exception_names[32] = {
    "divide error", "debug", "NMI", "breakpoint",
    "overflow", "BOUND range exceeded", "invalid opcode", "device not available",
    "double fault", "coprocessor segment overrun", "invalid TSS", "segment not present",
    "stack-segment fault", "general protection", "page fault", "reserved",
    "x87 floating point", "alignment check", "machine check", "SIMD floating point",
    "virtualisation", "control protection", "reserved", "reserved",
    "reserved", "reserved", "reserved", "hypervisor injection",
    "VMM communication", "security exception", "reserved", "reserved"
};

static void idt_set_gate(int vec, uint64_t handler, uint16_t sel, uint8_t flags)
{
    g_idt[vec].offset_lo  = (uint16_t)(handler & 0xFFFF);
    g_idt[vec].offset_mid = (uint16_t)((handler >> 16) & 0xFFFF);
    g_idt[vec].offset_hi  = (uint32_t)(handler >> 32);
    g_idt[vec].selector   = sel;
    g_idt[vec].ist        = 0;
    g_idt[vec].flags      = flags;
    g_idt[vec].reserved   = 0;
}

static void pic_remap(void)
{
    outb(PIC1_CMD,  ICW1_INIT);      io_wait();
    outb(PIC2_CMD,  ICW1_INIT);      io_wait();
    outb(PIC1_DATA, IRQ_BASE);       io_wait();   /* master -> 0x20 */
    outb(PIC2_DATA, IRQ_BASE + 8);   io_wait();   /* slave  -> 0x28 */
    outb(PIC1_DATA, 0x04);           io_wait();   /* slave is on IRQ2 */
    outb(PIC2_DATA, 0x02);           io_wait();   /* slave's cascade identity */
    outb(PIC1_DATA, ICW4_8086);      io_wait();
    outb(PIC2_DATA, ICW4_8086);      io_wait();

    /* Everything masked except the cascade line, which must stay open or
       nothing on the slave PIC is ever seen. */
    g_mask1 = (uint8_t)~(1 << 2);
    g_mask2 = 0xFF;
    outb(PIC1_DATA, g_mask1);
    outb(PIC2_DATA, g_mask2);
}

void irq_mask(int irq)
{
    if (irq < 0 || irq > 15) return;
    if (irq < 8) {
        g_mask1 |= (uint8_t)(1 << irq);
        outb(PIC1_DATA, g_mask1);
    } else {
        g_mask2 |= (uint8_t)(1 << (irq - 8));
        outb(PIC2_DATA, g_mask2);
    }
}

int irq_handlers(int irq)
{
    int i, n = 0;

    if (irq < 0 || irq > 15) return 0;
    for (i = 0; i < IRQ_CHAIN; i++) if (g_handlers[irq][i]) n++;
    return n;
}

int irq_masked(int irq)
{
    if (irq < 0 || irq > 15) return 1;
    return irq < 8 ? (g_mask1 >> irq) & 1 : (g_mask2 >> (irq - 8)) & 1;
}

void irq_unmask(int irq)
{
    if (irq < 0 || irq > 15) return;
    if (irq < 8) {
        g_mask1 &= (uint8_t)~(1 << irq);
        outb(PIC1_DATA, g_mask1);
    } else {
        g_mask2 &= (uint8_t)~(1 << (irq - 8));
        outb(PIC2_DATA, g_mask2);
    }
}

void irq_install(int irq, irq_handler_t fn)
{
    if (irq < 0 || irq > 15) return;
    {
        int i;

        for (i = 0; i < IRQ_CHAIN; i++) {
            if (g_handlers[irq][i]) continue;
            g_handlers[irq][i] = fn;
            kprintf("int: irq %d handler %d installed\n", irq, i);
            return;
        }
    }

    kprintf("int: irq %d already has %d handlers, dropping one\n",
            irq, IRQ_CHAIN);
}

/*
 * A spurious interrupt is the PIC reporting a line that dropped before it
 * could be latched. The giveaway is the in-service register bit not being
 * set. Master spurious (7) gets no EOI at all; slave spurious (15) still
 * needs one to the master, which did latch the cascade.
 */
static int irq_spurious(int irq)
{
    uint8_t isr;

    if (irq == 7) {
        outb(PIC1_CMD, PIC_READ_ISR);
        isr = inb(PIC1_CMD);
        if (!(isr & 0x80)) {
            kprintf("int: spurious irq 7\n");
            return 1;
        }
    } else if (irq == 15) {
        outb(PIC2_CMD, PIC_READ_ISR);
        isr = inb(PIC2_CMD);
        if (!(isr & 0x80)) {
            outb(PIC1_CMD, PIC_EOI);
            kprintf("int: spurious irq 15\n");
            return 1;
        }
    }
    return 0;
}

/* The direct map's own tables, read rather than walked - see the page
   fault arm of panic_dump for why. */
extern uint64_t boot_pdpt_dm[];
extern uint64_t boot_pd_dm[];
extern uint64_t boot_pml4[];

static void panic_dump(struct regs *r)
{
    const char *name = r->int_no < 32 ? g_exception_names[r->int_no] : "unknown";

    kprintf("\n*** exception %lu: %s, error 0x%08lx\n",
            r->int_no, name, r->err_code);
    kprintf("    rip 0x%016lx  cs 0x%04x  rflags 0x%08lx\n",
            r->rip, (uint32_t)(r->cs & 0xFFFF), r->rflags);
    kprintf("    rax 0x%016lx  rbx 0x%016lx\n", r->rax, r->rbx);
    kprintf("    rcx 0x%016lx  rdx 0x%016lx\n", r->rcx, r->rdx);
    kprintf("    rsi 0x%016lx  rdi 0x%016lx\n", r->rsi, r->rdi);
    kprintf("    rbp 0x%016lx  rsp 0x%016lx  ss 0x%04x\n",
            r->rbp, r->rsp3, (uint32_t)(r->ss3 & 0xFFFF));
    kprintf("    ds 0x%04x  es 0x%04x\n",
            (uint32_t)(r->ds & 0xFFFF), (uint32_t)(r->es & 0xFFFF));

    /* A page fault's address is only in CR2, and only until the next one. */
    if (r->int_no == 14) {
        uint64_t cr2;
        __asm__ volatile ("movq %%cr2, %0" : "=r"(cr2));
        kprintf("    faulting address 0x%016lx\n", cr2);

        /*
         * **AND WHICH PAGING LEVEL IS MISSING, WHICH THE ADDRESS DOES
         * NOT SAY.** A page fault names a byte; what a reader wants to
         * know is whether the tables say that byte is mapped. That is
         * `tools/ksym.py`'s argument for an instruction pointer -
         * "a register dump names an address and the address names
         * nothing" - applied to the other number in the dump.
         *
         * Only for the DIRECT MAP, and only read from kernel-image
         * symbols. A fault on a direct-map address is exactly the case
         * where a reporter that walked the tables through the direct
         * map would fault itself, so there is no walk here: slot 256's
         * PDPT and PD are `boot_pdpt_dm` and `boot_pd_dm`, they live
         * in slot 511 which the faulting code is executing out of, and
         * they are indexed rather than followed.
         *
         * CR3 is printed beside them because the entries being right
         * and the fault happening anyway means the tables are not the
         * problem - and the next question is then which PML4 the
         * processor was actually reading.
         */
        if (cr2 >= DIRECT_BASE && cr2 < DIRECT_BASE + DIRECT_SIZE) {
            uint64_t phys = cr2 - DIRECT_BASE;
            uint64_t cr3;

            __asm__ volatile ("movq %%cr3, %0" : "=r"(cr3));
            kprintf("    it is a direct-map address for physical "
                    "0x%016lx\n", phys);
            kprintf("    boot_pdpt_dm[%lu] = 0x%016lx\n",
                    phys >> 30, boot_pdpt_dm[phys >> 30]);
            kprintf("    boot_pd_dm[%lu]   = 0x%016lx%s\n",
                    phys >> 21, boot_pd_dm[phys >> 21],
                    (boot_pd_dm[phys >> 21] & 1) ? "  (present)"
                                                 : "  NOT PRESENT");
            kprintf("    cr3 0x%016lx, boot_pml4 at 0x%016lx, "
                    "boot_pml4[256] = 0x%016lx\n",
                    cr3, kimage_phys(boot_pml4), boot_pml4[256]);
        }
    }

    /*
     * The five quadwords at the interrupted stack pointer. When a fault
     * happens ON an IRETQ - which is where a bad return frame always
     * shows up - this is the frame it was about to load, and the
     * registers alone say nothing about it.
     *
     * RING 0 ONLY. At ring 3 that pointer is the user's, and a fault
     * reporter that dereferences a pointer the faulting code chose is a
     * fault reporter that faults.
     */
    if ((r->cs & 3) == 0) {
        const uint64_t *f = (const uint64_t *)r->rsp3;
        int i;

        kprintf("    stack:");
        for (i = 0; i < 5; i++) kprintf(" %016lx", f[i]);
        kprintf("\n    (as an iret frame: rip cs rflags rsp ss)\n");
    }

    win16_panic_report();

    kprintf("*** halted\n");

    /* And on the screen, because on a machine with no serial port every
       line above went nowhere and the screen simply stopped. */
    {
        static char why[64];
        const char *a = "kernel fault: ";
        int n = 0;
        while (*a && n < 62) why[n++] = *a++;
        while (*name && n < 62) why[n++] = *name++;
        why[n] = 0;
        errrep_mark(why);           /* in the log, before the flush */
        screenlog_dump(why, r);
    }
    for (;;) __asm__ volatile ("cli; hlt");
}

/* Called from isr_common with interrupts already disabled by the gate. */
static void dispatch(struct regs *r)
{
    int irq;

    /*
     * SMP 37.2 step 3: another processor's timer that arrived in a
     * process at ring 3 comes here rather than to its own stub, so that
     * a signal posted to that process is delivered at the next tick, as
     * the first processor's timer delivers one.
     */
    if (r->int_no == VEC_AP_TIMER) {
        smp_ap_tick(&r->rip);
        sig_check_regs(r);
        return;
    }

    /*
     * And a fault in a 64-bit process is the process's, wherever it ran:
     * the Win16, DOS and Win32 routes below ask flags that are about the
     * first processor's program, and a process on another one must not
     * be handed to them.
     */
    if (r->cs == SEL_UCODE && r->int_no < IRQ_BASE) {
        if (sig_from_exception(r)) return;
        panic_dump(r);
        return;
    }

    /* Every entry from 16-bit code is asked where its frame landed. */
    if ((r->cs & 7) == 7) win16_check_entry(r);

    /*
     * A DOS extender's program, which is 32-bit code out of an LDT
     * selector: its software interrupts, its port I/O and its faults are
     * dpmi.c's, and have to be asked for before the Win16 and signal
     * paths below claim them. See dpmi.c.
     */
    if (g_dpmi_active && (r->cs & 3) == 3
        && (r->int_no < IRQ_BASE || r->int_no == VEC_WIN16_CALL
            || r->int_no == VEC_WIN16_RETURN)
        && dpmi_trap(r))
        return;

    /* A Win32 program's call arrives on the same vector, from its own
       32-bit code selector - see win32.c. */
    if (g_w32_active && r->int_no == VEC_WIN16_CALL
        && (uint16_t)r->cs == g_w32_cs) {
        win32_dispatch(r);
        return;
    }

    if (r->int_no == VEC_WIN16_CALL) {
        win16_dispatch(r);
        return;
    }

    /* The return stub's INT 31h never reaches here - isr49 unwinds it -
       so one that does is a Win16 program asking for DPMI. */
    if (r->int_no == VEC_WIN16_RETURN && (r->cs & 7) == 7) {
        win16_dpmi(r);
        return;
    }

    if (r->int_no < IRQ_BASE) {
        /*
         * A FAULT AT RING 3 IS THE PROGRAM'S PROBLEM, NOT THE
         * MACHINE'S. Until 12.19 every exception came here and halted the
         * kernel, so a user program with a null pointer took the whole
         * system down. It is now a signal: a handler runs if the
         * program installed one, and otherwise the process is killed
         * and the machine carries on. panic_dump is for ring 0, where
         * halting is still the only honest answer.
         */
        /*
         * A general protection fault from ring 3 may be a Win16 program
         * reaching for a DOS interrupt rather than anything wrong. The
         * processor's error code names the vector it tried, so this is
         * a lookup rather than a guess - see dosint.c, and note that it
         * is checked BEFORE the signal path, because a 16-bit task is
         * not a POSIX process and has no handler to run.
         */
        if (r->int_no == 13 && dos_from_gp(r)) return;

        /*
         * A fault in 16-bit code, which is neither the machine's problem
         * nor a POSIX process's. The table-indicator bit in CS says so:
         * this kernel puts Win16 segments in the LDT and nothing else.
         * It has to be checked BEFORE the signal path, which would
         * otherwise kill whichever process happened to be current.
         */
        if ((r->cs & 3) == 3 && win32_fault(r)) return;
        if ((r->cs & 3) == 3 && (r->cs & 4) && win16_fault(r)) return;

        if ((r->cs & 3) == 3 && sig_from_exception(r)) return;

        /* A watchpoint the kernel itself tripped: say where, go on. */
        if (r->int_no == 1 && (r->cs & 3) == 0 && w16_watch_kernel(r)) return;

        panic_dump(r);
        return;
    }

    /* MSI-X: handled and acknowledged at the local APIC by msi.c, then
       the same way out as a line below. */
    if (r->int_no >= VEC_MSI_BASE && r->int_no < VEC_MSI_BASE + MSI_VECTORS) {
        msi_dispatch(r->int_no);
        goto tail;
    }

    irq = (int)r->int_no - IRQ_BASE;
    if (irq > 15) return;

    if (irq_spurious(irq)) return;
    screenlog_irq(irq);

    if (g_handlers[irq][0]) {
        int h;

        for (h = 0; h < IRQ_CHAIN; h++)
            if (g_handlers[irq][h]) g_handlers[irq][h](r);
    } else {
        kprintf("int: unhandled irq %d\n", irq);
    }

    /* The slave is acknowledged first: EOI to the master before the slave
       has finished lets the next slave interrupt be lost. */
    if (irq >= 8) outb(PIC2_CMD, PIC_EOI);
    outb(PIC1_CMD, PIC_EOI);
tail:

    /*
     * And only now, with the interrupt acknowledged, may the processor be
     * given to somebody else. Switching before the EOI leaves the PIC
     * believing this interrupt is still in service, and the next one
     * never arrives.
     *
     * The ring test is the Win16 scheduling model: an interrupt from ring
     * 3 interrupted 16-bit code, which is never preempted.
     */
    sched_preempt_if_needed((r->cs & 3) == 0);

    /*
     * And last of all, on the way back out to ring 3, a signal that was
     * posted while this interrupt was being handled - by the timer, for
     * an alarm, or by another thread. This is the ASYNCHRONOUS half of
     * delivery: everything else arrives on the way out of a call the
     * program made itself.
     *
     * After the reschedule on purpose, because the thread that returns
     * through this frame is the one whose signals matter.
     */
    sig_check_regs(r);

    /* And a DOS extender's program is handed the interrupts it hooked
       on its way back to ring 3, which is where it can take them. */
    if (g_dpmi_active && (r->cs & 3) == 3) dpmi_irq_tail(r);
    else if (g_dpmi_active) dpmi_irq_ring0();
}

/*
 * Every interrupt and fault, with the kernel lock round it: taken for
 * an entry from ring 0 or from a 64-bit process, and not for one from
 * Win16, DOS or Win32 code, whose thread holds it all the while - see
 * klock.c. The lock's half is out here so that none of dispatch's many
 * early returns can skip it.
 */
void isr_dispatch(struct regs *r)
{
    int taken = klock_isr_enter(r);

    dispatch(r);
    klock_isr_exit(taken);
}

void idt_init(void)
{
    uint16_t cs;
    int i;

    /*
     * Use whatever code selector we are actually running on rather than
     * assuming GRUB's GDT layout. Multiboot2 guarantees a valid flat code
     * selector in CS, not a particular value for it.
     */
    __asm__ volatile ("movw %%cs, %0" : "=r"(cs));

    for (i = 0; i < IDT_ENTRIES; i++)
        idt_set_gate(i, 0, 0, 0);

    /* 0x8E: present, DPL 0, interrupt gate. */
    for (i = 0; i < IDT_USED; i++)
        idt_set_gate(i, isr_stubs[i], cs, 0x8E);

    /*
     * The two software vectors are reached by INT from ring 3, so their
     * gates need DPL 3 or the INT itself faults. They are trap gates rather
     * than interrupt gates: a Win16 API call can take a while, and holding
     * interrupts off for the whole of one would stall the timer and lose
     * input. 0xEF is present, DPL 3, trap gate.
     */
    idt_set_gate(VEC_WIN16_CALL,   isr_stubs[VEC_WIN16_CALL],   cs, 0xEF);
    idt_set_gate(VEC_WIN16_RETURN, isr_stubs[VEC_WIN16_RETURN], cs, 0xEF);

    g_idtp.limit = (uint16_t)(sizeof(g_idt) - 1);
    g_idtp.base  = (uint64_t)&g_idt[0];
    __asm__ volatile ("lidt %0" :: "m"(g_idtp));

    pic_remap();

    kprintf("int: idt at 0x%08x, 16-byte gates, cs 0x%04x, pic remapped to 0x20/0x28\n",
            (uint32_t)g_idtp.base, cs);
}

/* A vector outside the 48 isr_common serves, with a stub of its own:
   SMP 37.2's local APIC timer and spurious vector, which only another
   processor takes. An interrupt gate at DPL 0, so INT n from ring 3 is a
   general protection fault as every other vector here is. */
void idt_set_handler(int vec, void (*handler)(void))
{
    uint16_t cs;

    __asm__ volatile ("movw %%cs, %0" : "=r"(cs));
    idt_set_gate(vec, (uint64_t)handler, cs, 0x8E);
}

/* Another processor, started by smp.c: the same table, so that a fault
   there is reported rather than a triple fault. */
void idt_load_ap(void)
{
    __asm__ volatile ("lidt %0" :: "m"(g_idtp));
}
