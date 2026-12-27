/*
 * The namespace walk dwiic_pci.c asks for, milestone 40 - over ACPICA,
 * in i2cglue.c. Called on a controller with "_HID", it reports each
 * HID-over-I2C device whose I2cSerialBus names that controller.
 * MIT licence, as the tree.
 */
#ifndef WIFI_DEV_ACPI_DSDT_H
#define WIFI_DEV_ACPI_DSDT_H

struct aml_node;
void aml_find_node(struct aml_node *, const char *,
                   int (*)(struct aml_node *, void *), void *);

#endif
