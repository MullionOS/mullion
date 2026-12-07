#ifndef USBHID_H
#define USBHID_H

#include "types.h"

/*
 * A boot-protocol USB keyboard and mouse, turned into what ps2.c already
 * consumes. The transport is xhci.c's; this is only what a report means.
 */

/* The set 1 scancode of a HID keyboard usage, 0x80 meaning E0-prefixed,
   or 0 for a usage with no PC key. */
int  usbhid_usage_scancode(uint8_t usage);

void usbhid_keyboard_report(const uint8_t *r, int len);
void usbhid_mouse_report(const uint8_t *r, int len);

/* Typematic repeat, from the timer. */
void usbhid_tick(void);

void usbhid_selftest(void);

#endif
