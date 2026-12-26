#ifndef SEG_H
#define SEG_H

#include "types.h"

/*
 * Segmentation: our own GDT, a TSS, and the LDT that Win16 code lives in.
 *
 * GRUB leaves a usable flat GDT behind but it is not ours to extend, and an
 * LDT and a TSS both need a descriptor in the GDT, so the first thing this
 * does is build one.
 */

/*
 * The TSS and the LDT descriptors are SIXTEEN bytes in long mode, not
 * eight, so each swallows two GDT slots and the selectors after them move
 * up accordingly. Writing an eight-byte one and loading it faults with an
 * error code that does not mention the size.
 */
#define SEL_KCODE   0x08        /* 64-bit ring 0 code, flat */
#define SEL_KDATA   0x10        /* ring 0 data, flat        */
#define SEL_TSS     0x18        /* 16 bytes: 0x18 and 0x20  */
#define SEL_LDT     0x28        /* 16 bytes: 0x28 and 0x30  */

/*
 * Ring 3, 64-bit. Their ORDER is fixed by SYSRET rather than chosen:
 * SYSRET takes a base out of STAR[63:48] and loads SS from base+8 and CS
 * from base+16, so the data descriptor has to come first and they have to
 * be adjacent.
 *
 * SYSRET_BASE CARRIES RPL 3 ITSELF, and that is not tidiness.
 *
 * Intel's SYSRET forces the RPL of both selectors to 3. AMD's forces it
 * for CS and NOT for SS - so a base of 0x30 returns to ring 3 with
 * CS 0x43 and SS 0x38, a stack selector at RPL 0. Nothing notices
 * immediately. The fault comes later and somewhere else: the next
 * interrupt pushes that SS, and the IRETQ that returns through it finds
 * SS.RPL and CS.RPL disagreeing and raises a general protection fault
 * naming a selector that looks perfectly valid.
 *
 * It is invisible under emulation, which implements the Intel
 * behaviour, and intermittent on real silicon because it needs an
 * interrupt to land in user code after a SYSRET. Making the base 0x33 -
 * slot 6, which is never loaded as a selector, only used for this
 * arithmetic - means base+8 and base+16 are 0x3B and 0x43 with the RPL
 * already right, whichever processor is doing the forcing.
 */
#define SEL_UDATA   0x3B        /* slot 7, RPL 3 */
#define SEL_UCODE   0x43        /* slot 8, RPL 3 */
#define SYSRET_BASE 0x33

/*
 * Win16 selectors: LDT, RPL 3. This is why every selector in a Win16
 * debugger ends in 7 or F, and it is load-bearing rather than cosmetic -
 * see decision 4.
 */
#define SEL(i)      (uint16_t)(((i) << 3) | 0x07)
#define SEL_INDEX(s) (((s) >> 3) & 0x1FFF)

/* SMP 37.2: a TSS per further processor, and loading one. See gdt.c. */
uint16_t gdt_ap_tss(int index, uint64_t rsp0);
uint64_t gdt_tss_rsp0(int index);
void     gdt_load_tr(uint16_t sel);

/* Descriptor access bytes. P=1, S=1, DPL as named. */
#define ACC_CODE32  0x9A        /* DPL 0 */
#define ACC_DATA32  0x92        /* DPL 0 */
#define ACC_CODE16  0xFA        /* DPL 3, execute/read, non-conforming */
#define ACC_DATA16  0xF2        /* DPL 3, read/write */

/*
 * DPL 3, READ ONLY. What a freed selector becomes: present, so loading
 * it into a segment register still works - which matters because an
 * interrupt return reloads whatever the program had in ES - and
 * read-only with a zero limit, so using it faults instead of reaching
 * memory the heap has since handed to somebody else. See ldt_free.
 */
#define ACC_DATA16_RO 0xF0
#define ACC_TSS64   0x89        /* available 64-bit TSS */
#define ACC_LDT     0x82
#define ACC_CODE64U 0xFA        /* DPL 3, execute/read; with FLAG_64BIT */
#define ACC_DATAU   0xF2        /* DPL 3, read/write */

/*
 * Granularity byte, high nibble: G, D/B, L, AVL.
 *
 * L and D/B are mutually exclusive: L=1 means 64-bit, D/B=1 means 32-bit,
 * and both clear means 16-bit. A 16-bit code descriptor with either set
 * decodes the code at the wrong width and dies on the first instruction,
 * which is the same symptom for both mistakes.
 */
#define FLAG_64BIT  0xA0        /* G=1 (4K), L=1  -> 64-bit  */
#define FLAG_32BIT  0xC0        /* G=1 (4K), D/B=1 -> 32-bit */
#define FLAG_16BIT  0x00        /* G=0 (byte), both clear -> 16-bit */

/*
 * A kernel pointer as the 32-bit linear address a segment descriptor can
 * hold, and back again.
 *
 * This is the one constraint the 64-bit port does not remove. A segment
 * base is 32 bits in every mode the processor has, so anything a Win16
 * selector needs to describe - the kernel's own 16-bit thunks, a loaded
 * module's segments, a stack the kernel lends to 16-bit code - has to live
 * below 4GB. The kernel links at 1MB and its heap is a static array, so
 * that holds today; it stops holding the moment memory is allocated from
 * a real physical map, and it should fail loudly when it does rather than
 * silently truncating an address.
 */
uint32_t seg_linear(const void *p);

/*
 * The kernel is linked at KERNEL_VMA + 1MB and loaded at 1MB, so for
 * anything inside the kernel image the physical address is the virtual
 * one minus this. That is NOT true of the heap or of anything else: the
 * bottom four gigabytes are still identity mapped, so a pointer there is
 * already its own physical address. Two different translations, and
 * using the wrong one gives an address that is plausible and wrong.
 */
#define KERNEL_VMA  0xFFFFFFFF80000000ull

static inline uint64_t kimage_phys(const void *p)
{
    return (uint64_t)p - KERNEL_VMA;
}
void    *seg_pointer(uint32_t linear);

void gdt_init(void);
void gdt_load_ap(void);          /* another processor: smp.c */

/*
 * Where an interrupt taken at ring 3 lands. A segment base is 32 bits
 * whatever the mode, so everything a Win16 selector can describe has to
 * live below 4GB - but the ring 0 stack is named by a full 64-bit pointer
 * in the TSS and has no such limit.
 */
void tss_set_stack(uint64_t rsp0);
uint64_t tss_get_stack(void);

#endif
