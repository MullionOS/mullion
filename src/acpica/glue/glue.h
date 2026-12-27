#ifndef MULLION_ACPICA_GLUE_H
#define MULLION_ACPICA_GLUE_H

/*
 * glue.h - between the ACPICA-side files of milestone 40: mullion.c
 * starts ACPICA and calls these. Compiled against ACPICA's headers only.
 */

/* The embedded controller: found by PNP0C09, its address space handler
   installed - which runs its _REG - and its query GPE armed. Before
   AcpiInitializeObjects, because a device's _INI may read the EC. */
void ec_init(void);

/* The batteries, the AC adapter and the lid: found, read, and followed by
   their notifications and a poll. May be called again after a table is
   loaded; what it already knows it keeps. */
void power_scan(void);

#endif
