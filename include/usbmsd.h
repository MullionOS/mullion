#ifndef USBMSD_H
#define USBMSD_H

#include "usb.h"

/*
 * A USB stick as a block device: bulk-only transport and SCSI. See
 * usbmsd.c.
 */

/* Find a bulk-only SCSI interface and its two endpoints in a
   configuration descriptor. 0 when there is one. */
int  usbmsd_find(const uint8_t *cfg, int len, int *iface, int *ep_in,
                 int *mps_in, int *ep_out, int *mps_out);

/* Configure it, ask it what it is, and register it with blk.c. */
void usbmsd_attach(struct usb_dev *d, uint8_t cfgval, int iface,
                   int ep_in, int mps_in, int ep_out, int mps_out);

/* Plug and play, from usb.c: a stick unplugged; what the boot found
   taken as mounted already; and from the message loop, a new stick's
   partitions mounted and a removed one's let go of once nothing on it
   is open. */
void usbmsd_detach(struct usb_dev *d);
void usbmsd_boot_done(void);
void usbmsd_hot(void);

#endif
