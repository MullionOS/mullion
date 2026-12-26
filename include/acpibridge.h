#ifndef MULLION_ACPIBRIDGE_H
#define MULLION_ACPIBRIDGE_H

/*
 * acpibridge.h - between ACPICA's OS layer and the kernel, milestone 40.
 *
 * ACPICA's headers and the kernel's cannot meet in one file: both have an
 * acpi.h, and ACPICA's integer types would sit beside the kernel's Win16
 * ones. So the OS layer (src/acpica/glue/osl.c) sees only ACPICA, the
 * kernel side (src/kernel/acpibridge.c) sees only the kernel, and this is
 * the one header both include - plain C types and no include at all,
 * because the kernel's types.h and the compiler's stdint.h spell
 * uint64_t differently and cannot both be seen.
 */

/* Where the RSDP is, physically; nought if there is none. */
unsigned long long acb_rsdp_phys(void);

/* Memory: the heap, and physical memory reached through the direct map,
   or vm_mmio above 4 GB. */
void    *acb_alloc(unsigned long long n);
void     acb_free(void *p);
void    *acb_map(unsigned long long phys, unsigned long long len);
unsigned long long acb_virt_to_phys(const void *p);

/* Interrupts off and back, the flags handed over as a number. */
unsigned long long acb_irq_save(void);
void     acb_irq_restore(unsigned long long flags);

/* Ports and PCI configuration space, at 8, 16 or 32 bits. */
unsigned int acb_port_read(unsigned short port, int bits);
void     acb_port_write(unsigned short port, unsigned int v, int bits);
int      acb_pci_read(int bus, int dev, int fn, int reg, int bits, unsigned long long *v);
int      acb_pci_write(int bus, int dev, int fn, int reg, int bits, unsigned long long v);

/* Time: milliseconds since boot, a busy wait, a sleep that lets the
   processor go once there is a scheduler, and a yield. */
unsigned long long acb_ms(void);
void     acb_stall_us(unsigned int us);
void     acb_sleep_ms(unsigned long long ms);
void     acb_yield(void);

/* Which thread this is: never nought. */
unsigned long long acb_thread_id(void);

/* A line of text into the log. */
void     acb_print(const char *s);

/* One interrupt line, for the SCI: the handler is called with ctx. */
int      acb_irq_install(unsigned int irq, unsigned int (*fn)(void *), void *ctx);
void     acb_irq_remove(unsigned int irq);

/* The ACPICA side's entry points, called by the kernel. */
void     acpica_selftest(void);

#endif
