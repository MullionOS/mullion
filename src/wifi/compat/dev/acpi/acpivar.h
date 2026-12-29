/*
 * The ACPI calls dwiic_pci.c and pchgpio.c make, milestone 40 -
 * implemented in i2cglue.c over ACPICA rather than over OpenBSD's own
 * interpreter, and written here from what the two call. MIT licence, as
 * the tree.
 */
#ifndef WIFI_DEV_ACPI_ACPIVAR_H
#define WIFI_DEV_ACPI_ACPIVAR_H

struct acpi_softc;
struct aml_node;
extern struct acpi_softc *acpi_softc;
void acpi_register_gsb(struct acpi_softc *, struct aml_node *);

/* A device found in the namespace, as a driver's match and attach are
   handed it: its node and _HID, and the memory ranges and interrupts of
   its _CRS. Only what pchgpio reads. */
struct acpi_attach_args {
    struct aml_node *aaa_node;
    const char      *aaa_dev;
    uint64_t         aaa_addr[8];
    uint64_t         aaa_size[8];
    bus_space_tag_t  aaa_bst[8];
    int              aaa_naddr;
    uint32_t         aaa_irq[8];
    uint32_t         aaa_irq_flags[8];      /* bit 0 edge, bit 1 active low */
    int              aaa_nirq;
};

/* A GPIO controller, as it offers its pins to the devices wired to them:
   a pin read and written, and a pin's interrupt established, enabled and
   disabled. The controller puts this in its node's `gpio`. */
struct acpi_gpio {
    void *cookie;
    int  (*read_pin)(void *, int);
    void (*write_pin)(void *, int, int);
    void (*intr_establish)(void *, int, int, int, int (*)(void *), void *);
    void (*intr_enable)(void *, int);
    void (*intr_disable)(void *, int);
};

int   acpi_matchhids(struct acpi_attach_args *, const char *[], const char *);
void *acpi_intr_establish(int, int, int, int (*)(void *), void *,
                          const char *);
void  acpi_register_gpio(struct acpi_softc *, struct aml_node *);

#endif
