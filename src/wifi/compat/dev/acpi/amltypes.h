/*
 * The AML types dwiic and pchgpio name, milestone 40. On OpenBSD an
 * aml_node is a node of its own interpreter's namespace; here ACPICA's
 * namespace is the one, so an aml_node is i2cglue.c's record of an
 * ACPICA handle - and the fields the drivers write are kept: the I2C
 * controller's tag, and a GPIO controller's offer of its pins.
 * MIT licence, as the tree.
 */
#ifndef WIFI_DEV_ACPI_AMLTYPES_H
#define WIFI_DEV_ACPI_AMLTYPES_H

struct acpi_gpio;

struct aml_node {
    void          *i2c;         /* the controller's tag, set by dwiic_pci */
    struct acpi_gpio *gpio;     /* set by a GPIO controller, pchgpio */
    void          *handle;      /* ACPICA's handle for the device */
    char           name[5];     /* its four-letter name */
    unsigned short addr;        /* an I2C device's slave address */
    unsigned short desc;        /* its HID descriptor's register */
    char           hid[16];

    /* An I2C device's interrupt, when its _CRS has a GpioInt: the GPIO
       controller's node, the pin, and the flags below. */
    struct aml_node *gpio_ctl;
    unsigned short gpio_pin;
    unsigned short gpio_flags;
};

/* A GpioInt's flags, laid out as the ACPI specification's GPIO
   connection descriptor lays out its interrupt flags: bit 0 the mode,
   bits 1 and 2 the polarity. */
#define LR_GPIO_MODE        (1 << 0)        /* 1 edge, 0 level */
#define LR_GPIO_POLARITY    (3 << 1)
#define LR_GPIO_ACTHI       (0 << 1)
#define LR_GPIO_ACTLO       (1 << 1)
#define LR_GPIO_ACTBOTH     (2 << 1)

#endif
