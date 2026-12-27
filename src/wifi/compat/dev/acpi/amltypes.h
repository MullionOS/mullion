/*
 * The one AML type dwiic names, milestone 40. On OpenBSD an aml_node is
 * a node of its own interpreter's namespace; here ACPICA's namespace is
 * the one, so an aml_node is i2cglue.c's record of an ACPICA handle -
 * and the field dwiic_pci.c writes, the controller's I2C tag, is kept.
 * MIT licence, as the tree.
 */
#ifndef WIFI_DEV_ACPI_AMLTYPES_H
#define WIFI_DEV_ACPI_AMLTYPES_H

struct aml_node {
    void          *i2c;         /* the controller's tag, set by dwiic_pci */
    void          *handle;      /* ACPICA's handle for the device */
    unsigned short addr;        /* an I2C device's slave address */
    unsigned short desc;        /* its HID descriptor's register */
    char           hid[16];
};

#endif
