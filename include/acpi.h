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

/* The enabled processors' APIC ids out of the MADT, at most `max` of them
   stored; returns how many there are, nought if there is no MADT. The
   local APIC's physical address goes to *lapic. After acpi_init. */
int acpi_cpus(uint32_t *ids, int max, uint64_t *lapic);

/* Soft off. Returns only if the machine did not go off. */
/* Milestone 40: the RSDP's physical address for ACPICA, nought if
   acpi_init found none. */
uint64_t acpi_rsdp_phys(void);

void acpi_poweroff(void);

/* Power button presses since the last time this was asked, and none
   now: ACPICA hears them from the SCI (milestone 40) and Program
   Manager's timer asks. */
int acpi_power_button_take(void);

/* PWRSTAT.1, the Power applet's one question (spec/pwrstat.spec): the
   charge in the low word, 0xFFFF when it is not known, and in the high
   word bit 0 ACPI up, bit 1 the AC state known, bit 2 on AC, bit 3 a
   battery present, bit 4 charging, bits 5 and 6 the level (power.h),
   bit 7 a lid, bit 8 the lid open. */
DWORD W16PowerStatus(void);

/* The FADT's reset register, then the keyboard controller, then the
   PCH's reset port, then a triple fault. Does not return. */
void acpi_reset(void);

#endif
