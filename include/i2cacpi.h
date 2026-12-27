#ifndef WIN311_I2CACPI_H
#define WIN311_I2CACPI_H

/*
 * i2cacpi.h - what the ported I2C drivers ask of ACPI, milestone 40.
 *
 * Asked by src/wifi/i2cglue.c, which implements OpenBSD's ACPI calls for
 * dwiic_pci.c, and answered by src/acpica/glue/i2c.c over ACPICA. Plain
 * C types and no include, because the BSD side and the ACPICA side
 * cannot see each other's headers - acpibridge.h says why.
 */

/* The ACPI device for PCI function bus:dev.fn - a child of a PCI root
   bridge whose _ADR is dev << 16 | fn - or 0. */
void *iacpi_pci_node(int bus, int dev, int fn);

/* A controller's SSCN or FMCN: SCL high and low counts and SDA hold, a
   package of three. 0 when it is there; hold may be NULL. */
int   iacpi_timing(void *node, const char *name, unsigned short *hcnt,
                   unsigned short *lcnt, unsigned int *hold);

/* A HID-over-I2C device: PNP0C50 or ACPI0C50, present, its slave address
   from the I2cSerialBus in its _CRS and its HID descriptor's register
   from _DSM function 1. */
struct iacpi_dev {
    void          *node;
    unsigned short addr;
    unsigned short desc;
    unsigned int   speed;
    char           hid[16];
};

/* Those whose I2cSerialBus names the controller `ctl`, up to max of
   them into out; the count found. */
int   iacpi_i2c_devices(void *ctl, struct iacpi_dev *out, int max);

#endif
