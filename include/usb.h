#ifndef USB_H
#define USB_H

#include "types.h"

/*
 * The USB core: what a device IS, independent of the host controller it
 * is reached through. Enumeration, hubs and finding a boot keyboard are
 * the same questions whatever answers them, so they are asked once, in
 * usb.c, and each controller driver supplies the five things that
 * differ - reaching a device, its default pipe's packet size, a control
 * transfer, telling the controller a device is a hub, and an interrupt
 * pipe.
 *
 * Written when EHCI arrived beside xHCI in 14.3b, because two copies of
 * the enumeration would have been two copies that drift.
 */

/* xHCI's port speed numbering, which both drivers use. */
#define USB_SPEED_FS    1
#define USB_SPEED_LS    2
#define USB_SPEED_HS    3
#define USB_SPEED_SS    4

#define USB_DATA_MAX    512         /* the most a control read returns */
#define USB_MAX_DEVS    16

struct usb_dev;

/*
 * Where a device is in the tree. The root port and the route string are
 * what xHCI routes by; a slow device behind a HIGH-speed hub is also
 * reached through that hub's transaction translator, which is the hub
 * and its port - and each controller names the hub its own way.
 */
struct usb_place {
    int             root_port;
    uint32_t        route;          /* four bits a tier below the root */
    int             depth;
    int             speed;
    struct usb_dev *tt_hub;
    int             tt_port;
};

struct usb_hc_ops {
    /* Make the device reachable at its own address on endpoint 0, with
       the given packet size, and point d->data at USB_DATA_MAX bytes of
       memory a control read lands in. */
    int (*attach)(struct usb_dev *d, int mps0);

    /* Endpoint 0's real packet size, once the descriptor has said. */
    int (*set_mps0)(struct usb_dev *d, int mps0);

    /* A control transfer; any data is in d->data. */
    int (*control)(struct usb_dev *d, uint8_t rt, uint8_t req, uint16_t val,
                   uint16_t idx, uint16_t len, const char *what);

    /* Tell the controller this device is a hub, where it needs telling. */
    int (*make_hub)(struct usb_dev *d, int nports, int ttt);

    /* Start polling an interrupt IN endpoint. Reports go to usbhid.c by
       d->hid, which is set before this is called. */
    int (*interrupt_in)(struct usb_dev *d, int ep, int mps, int interval);

    /*
     * BULK, which is what a USB stick is - added for the log the debug
     * boot writes back to the stick it booted from. `ep` carries 0x80 for
     * IN, as a descriptor spells it. A transfer is synchronous and at
     * most USB_BULK_MAX bytes, copied through the controller's own
     * buffer; it answers the bytes moved, USB_STALL when the device
     * stalled the endpoint, or -1. A stalled endpoint is cleared on the
     * DEVICE by the caller and on the controller by bulk_reset.
     */
    int (*bulk_open)(struct usb_dev *d, int ep, int mps);
    int (*bulk)(struct usb_dev *d, int ep, void *buf, uint32_t len);
    int (*bulk_reset)(struct usb_dev *d, int ep);

    /* The device is gone from its port: release what the controller
       holds for it, so that its slot can be given to the next one. */
    void (*detach)(struct usb_dev *d);
};

#define USB_BULK_MAX    16384
#define USB_STALL       (-2)

struct usb_dev {
    const struct usb_hc_ops *ops;
    void            *hc;            /* the controller */
    void            *priv;          /* the controller's per-device state */
    struct usb_place at;
    int              address;       /* what a translator is named by */
    uint8_t         *data;
    int              hid;           /* 1 keyboard, 2 mouse */
    void            *cls;           /* a class driver's state: usbmsd.c */
    int              gone;          /* unplugged; the entry may be reused */
};

/* Enumerate whatever is at `at` - which, for a hub, is a tree. */
void usb_enumerate(void *hc, const struct usb_hc_ops *ops,
                   const struct usb_place *at);

void usb_place_name(const struct usb_place *at, char *out);

/* About a microsecond, for drivers that run before there is a timer. */
void usb_udelay(uint32_t us);

/* From the timer: every controller's ring, and the keyboard's repeat. */
void usb_tick(void);

/*
 * PLUG AND PLAY, December 2026: a root port polled from the message loop
 * twice a second. Whatever was on a port whose connection changed is
 * gone - usb_gone - and whatever is on it now is enumerated as at boot.
 * A stick then mounts and File Manager is told; see usbmsd.c. Devices
 * behind a hub are found at boot and not after.
 */
void usb_gone(const struct usb_hc_ops *ops, void *hc, int root_port);
void usb_hotplug(void);

#endif
