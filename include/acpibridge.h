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

/* One interrupt line, for the SCI: the handler is called with ctx. The
   count is how many times the line has come. */
int      acb_irq_install(unsigned int irq, unsigned int (*fn)(void *), void *ctx);
void     acb_irq_remove(unsigned int irq);
unsigned long long acb_sci_count(void);
int      acb_sci_irq(void);          /* -1 while none is installed */

/* How the SCI's line is to be triggered, said before it is installed:
   level unless the MADT overrides it, as the specification has it.
   acb_sci_level answers what the PIC's ELCR actually holds for it. */
void     acb_sci_trigger(int level);
int      acb_sci_level(void);

/* Work ACPICA defers - a GPE's method, a Notify - run on a kernel thread
   of its own rather than in the interrupt that found it. Start the
   thread once there is a scheduler; acb_defer queues one call, from
   anywhere, interrupts included, and answers -1 when the queue is full;
   acb_defer_wait returns once the queue is empty and nothing is running.
   acb_worker_id is the worker's thread id, so a check can tell where a
   call ran. */
int      acb_worker_start(void);
int      acb_defer(void (*fn)(void *), void *ctx);

/* One call the worker makes every `ms` milliseconds besides its queue -
   the battery, which many machines change without saying so. */
void     acb_worker_every(void (*fn)(void *), unsigned int ms);
void     acb_defer_wait(void);
unsigned long long acb_worker_id(void);

/* A power button press, said by the ACPICA side from the SCI; the kernel
   counts it until Program Manager asks (acpi_power_button_take). */
void     acb_power_button(void);

/* The ACPICA side's entry points, called by the kernel: started at every
   boot unless acpica_disable came first (`acpi=off`); the self-check on a
   self-test boot; and switching off through ACPICA's sleep states, which
   returns only if that did not happen. */
void     acpica_disable(void);
void     acpica_init(void);
void     acpica_selftest(void);
void     acpica_poweroff(void);
void     acpica_power_selftest(void);

#endif
