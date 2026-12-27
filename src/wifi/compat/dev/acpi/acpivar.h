/*
 * The ACPI calls dwiic_pci.c makes, milestone 40 - implemented in
 * i2cglue.c over ACPICA rather than over OpenBSD's own interpreter.
 * MIT licence, as the tree.
 */
#ifndef WIFI_DEV_ACPI_ACPIVAR_H
#define WIFI_DEV_ACPI_ACPIVAR_H

struct acpi_softc;
struct aml_node;
extern struct acpi_softc *acpi_softc;
void acpi_register_gsb(struct acpi_softc *, struct aml_node *);

#endif
