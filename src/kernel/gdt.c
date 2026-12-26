/*
 * gdt.c - the GDT, and the TSS that makes ring 3 possible.
 *
 * The TSS exists for exactly one field. When an interrupt arrives while the
 * processor is at ring 3 it has to switch to a ring 0 stack, and the only
 * place it will look for that stack is TSS.RSP0. Everything else in the
 * structure is there because the hardware format says so; we do not
 * task-switch - long mode cannot - so the rest stays zero.
 *
 * The I/O permission bitmap is deliberately absent: the base is set past
 * the end of the segment, which denies every port to ring 3. A Win16
 * program that pokes hardware directly will fault, and being told about it
 * is better than letting it succeed.
 *
 * Two things change in long mode and both bite silently. A system
 * descriptor - the TSS and the LDT - is sixteen bytes rather than eight,
 * so each takes two GDT slots and carries the high half of a 64-bit base.
 * And the ring 0 code descriptor needs L set rather than D/B, because
 * those two bits are mutually exclusive and the wrong one decodes the
 * kernel at the wrong width.
 */

#include "seg.h"
#include "kalloc.h"
#include "smp.h"
#include "serial.h"

/* Null, code, data, TSS (two), LDT (two), user data, user code - and
   from slot 10, two slots for each further processor's TSS (SMP 37.2).
   What processor a piece of code is on is read from its task register,
   which a program at ring 3 can neither load nor see a base through. */
#define GDT_AP_FIRST 10
#define GDT_AP_MAX   255
#define GDT_ENTRIES  (GDT_AP_FIRST + 2 * GDT_AP_MAX)

struct gdt_ptr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

/*
 * The 64-bit TSS. No task state at all beyond the stack pointers: long
 * mode dropped hardware task switching, so this is a stack table with a
 * historical shape.
 */
struct tss64 {
    uint32_t reserved0;
    uint64_t rsp[3];
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
} __attribute__((packed));

static uint64_t       g_gdt[GDT_ENTRIES];
static struct gdt_ptr g_gdtp;
static struct tss64   g_tss;

/* The stack an interrupt taken at ring 3 switches to. One is enough while
   there is one thread of control. */
static uint8_t g_ring0_stack[16384] __attribute__((aligned(16)));

/*
 * An ordinary eight-byte descriptor. The base is 32 bits because that is
 * what a segment base is, in every mode: this is the reason the kernel
 * image and everything a Win16 selector describes has to stay below 4GB.
 */
uint64_t seg_descriptor(uint32_t base, uint32_t limit,
                        uint8_t access, uint8_t flags)
{
    uint64_t d = 0;

    d |= (uint64_t)(limit & 0xFFFF);
    d |= (uint64_t)(base & 0xFFFF) << 16;
    d |= (uint64_t)((base >> 16) & 0xFF) << 32;
    d |= (uint64_t)access << 40;
    d |= (uint64_t)(((limit >> 16) & 0x0F) | (flags & 0xF0)) << 48;
    d |= (uint64_t)((base >> 24) & 0xFF) << 56;
    return d;
}

/*
 * A system descriptor, which in long mode is two slots: the familiar eight
 * bytes, then the top half of a 64-bit base and nothing else.
 */
static void sys_descriptor(int slot, uint64_t base, uint32_t limit,
                           uint8_t access)
{
    g_gdt[slot]     = seg_descriptor((uint32_t)base, limit, access, 0x00);
    g_gdt[slot + 1] = base >> 32;
}

/*
 * The 4GB line. Every caller of this is a place where a 64-bit pointer has
 * to become something a segment descriptor can hold, and there is no
 * sensible way to carry on if it cannot.
 */
uint32_t seg_linear(const void *p)
{
    uint64_t a = (uint64_t)p;

    if (a >> 32) {
        kprintf("seg: 0x%016lx is above 4GB and cannot be a segment base\n", a);
        for (;;) __asm__ volatile ("cli; hlt");
    }
    return (uint32_t)a;
}

void *seg_pointer(uint32_t linear)
{
    return (void *)(uint64_t)linear;
}

/* The TSS of the processor this runs on (37.2): its RSP0 is where an
   interrupt from ring 3 lands there. */
static struct tss64 *my_tss(void);

void tss_set_stack(uint64_t rsp0)
{
    my_tss()->rsp[0] = rsp0;
}

uint64_t tss_get_stack(void)
{
    return my_tss()->rsp[0];
}

/*
 * The address of the field, for win16_enter, which has to write it from
 * assembly with no register to spare for a call. See isr.S: a drop to
 * ring 3 has to move the ring 0 stack down past everything already on
 * it, or the interrupt that comes back lands on top of the frame the
 * outer call will return through.
 */
uint64_t *const g_tss_rsp0 = (uint64_t *)((char *)&g_tss
                             + __builtin_offsetof(struct tss64, rsp));

void gdt_init(void)
{
    uint32_t i;

    for (i = 0; i < sizeof(g_tss); i++) ((uint8_t *)&g_tss)[i] = 0;

    /*
     * There is no SS0 to set: long mode does not use one. The stack
     * selector is forced to null on a privilege change, which is fine
     * because in 64-bit mode a stack segment describes nothing anyway.
     */
    g_tss.rsp[0] = (uint64_t)(g_ring0_stack + sizeof(g_ring0_stack));
    /* Past the end of the segment: no bitmap, so ring 3 gets no ports. */
    g_tss.iomap_base = (uint16_t)sizeof(struct tss64);

    g_gdt[0] = 0;
    g_gdt[1] = seg_descriptor(0, 0xFFFFF, ACC_CODE32, FLAG_64BIT);
    g_gdt[2] = seg_descriptor(0, 0xFFFFF, ACC_DATA32, FLAG_32BIT);
    sys_descriptor(3, (uint64_t)&g_tss, sizeof(struct tss64) - 1, ACC_TSS64);
    g_gdt[5] = 0;                       /* LDT, filled in by ldt_init */
    g_gdt[6] = 0;

    /* Ring 3, 64-bit. Data before code and adjacent, because SYSRET
       computes both from one base - see seg.h. */
    g_gdt[7] = seg_descriptor(0, 0xFFFFF, ACC_DATAU,   FLAG_32BIT);
    g_gdt[8] = seg_descriptor(0, 0xFFFFF, ACC_CODE64U, FLAG_64BIT);
    g_gdt[9] = 0;

    g_gdtp.limit = (uint16_t)(sizeof(g_gdt) - 1);
    g_gdtp.base  = (uint64_t)&g_gdt[0];

    /*
     * Loading the GDT does not change CS, and in 64-bit mode there is no
     * far jump that takes an immediate selector and offset. The way to
     * reload CS is to push the pair and take a far return through it.
     */
    __asm__ volatile (
        "lgdt %0\n\t"
        "pushq $0x08\n\t"
        "leaq 1f(%%rip), %%rax\n\t"
        "pushq %%rax\n\t"
        "lretq\n"
        "1:\n\t"
        "movw $0x10, %%ax\n\t"
        "movw %%ax, %%ds\n\t"
        "movw %%ax, %%es\n\t"
        "movw %%ax, %%fs\n\t"
        "movw %%ax, %%gs\n\t"
        "movw %%ax, %%ss\n\t"
        :: "m"(g_gdtp) : "rax", "memory");

    __asm__ volatile ("ltr %%ax" :: "a"((uint16_t)SEL_TSS));

    kprintf("seg: gdt at 0x%016lx, 64-bit, ring 3 cs 0x%02x ss 0x%02x\n",
            g_gdtp.base, (uint32_t)SEL_UCODE, (uint32_t)SEL_UDATA);
}

/*
 * Another processor, started by smp.c: the same table, and CS and the
 * data selectors reloaded the way gdt_init does it. Not the task
 * register: the first processor's TSS descriptor is marked busy by its
 * ltr, so this one loads its own, made by gdt_ap_tss, with gdt_load_tr.
 */
void gdt_load_ap(void)
{
    __asm__ volatile (
        "lgdt %0\n\t"
        "pushq $0x08\n\t"
        "leaq 1f(%%rip), %%rax\n\t"
        "pushq %%rax\n\t"
        "lretq\n"
        "1:\n\t"
        "movw $0x10, %%ax\n\t"
        "movw %%ax, %%ds\n\t"
        "movw %%ax, %%es\n\t"
        "movw %%ax, %%ss\n\t"
        "xorl %%eax, %%eax\n\t"
        "movw %%ax, %%fs\n\t"
        "movw %%ax, %%gs\n\t"
        :: "m"(g_gdtp) : "rax", "memory");
}

/*
 * SMP 37.2: a TSS for processor `index` (1 for the first one started),
 * its RSP0 the stack an interrupt from ring 3 lands on there. Answers the
 * selector to load into its task register, nought if there is no slot.
 * Its I/O map is past its limit, as the first processor's is, so ring 3
 * reaches no port from any processor.
 */
static struct tss64 *g_ap_tss[GDT_AP_MAX + 1];

static struct tss64 *my_tss(void)
{
    int c = cpu_index();

    if (c > 0 && c <= GDT_AP_MAX && g_ap_tss[c]) return g_ap_tss[c];
    return &g_tss;
}

uint16_t gdt_ap_tss(int index, uint64_t rsp0)
{
    struct tss64 *t;
    int slot = GDT_AP_FIRST + 2 * (index - 1);
    size_t i;

    if (index < 1 || index > GDT_AP_MAX) return 0;
    t = (struct tss64 *)kalloc(sizeof *t);
    if (!t) return 0;
    for (i = 0; i < sizeof *t; i++) ((uint8_t *)t)[i] = 0;
    t->rsp[0] = rsp0;
    t->iomap_base = (uint16_t)sizeof(struct tss64);
    g_ap_tss[index] = t;
    sys_descriptor(slot, (uint64_t)t, sizeof(struct tss64) - 1, ACC_TSS64);
    return (uint16_t)(slot << 3);
}

/* What processor `index`'s TSS says its ring 0 stack is. */
uint64_t gdt_tss_rsp0(int index)
{
    if (index == 0) return g_tss.rsp[0];
    if (index < 1 || index > GDT_AP_MAX || !g_ap_tss[index]) return 0;
    return g_ap_tss[index]->rsp[0];
}

void gdt_load_tr(uint16_t sel)
{
    __asm__ volatile ("ltr %%ax" :: "a"(sel));
}

/* Which processor this is: nought for the first, which loaded SEL_TSS,
   else the slot its own TSS is in. -1 for a task register nothing here
   loaded, which a started processor has until gdt_load_tr. */
int cpu_index(void)
{
    uint16_t tr;
    int slot;

    __asm__ volatile ("str %0" : "=r"(tr));
    if (tr == SEL_TSS) return 0;
    slot = tr >> 3;
    if (slot < GDT_AP_FIRST || (slot - GDT_AP_FIRST) & 1) return -1;
    return (slot - GDT_AP_FIRST) / 2 + 1;
}

/* ldt_init needs to drop its descriptor into the GDT slots reserved above. */
/*
 * The base here is a full 64-bit address, not a 32-bit linear one. An
 * LDT descriptor in long mode is sixteen bytes and carries all of it,
 * which is what lets the table itself live in the high-half kernel while
 * the segments it describes have to stay below 4GB.
 */
void gdt_set_ldt(uint64_t base, uint32_t limit)
{
    sys_descriptor(5, base, limit, ACC_LDT);
    __asm__ volatile ("lldt %%ax" :: "a"((uint16_t)SEL_LDT));
}
