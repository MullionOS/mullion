#ifndef WIN311_ACPI_H
#define WIN311_ACPI_H

#include "types.h"

/*
 * acpi.h - the two things this kernel asks ACPI for: how to switch the
 * machine off, and how to restart it. See acpi.c.
 */

/* The RSDP GRUB copied into a Multiboot2 tag, 14 for ACPI 1.0 and 15 for
   2.0 and later. Kept until acpi_init reads it. */
void acpi_set_rsdp(const void *rsdp, uint32_t len);

/* Find the FADT and, in the DSDT, the sleep type for S5. Says what it
   found; quiet failure would leave Exit Windows doing nothing. */
void acpi_init(void);

/* Soft off. Returns only if the machine did not go off. */
void acpi_poweroff(void);

/* The FADT's reset register, then the keyboard controller, then the
   PCH's reset port, then a triple fault. Does not return. */
void acpi_reset(void);

#endif
