#ifndef EHCI_H
#define EHCI_H

/* A USB 2 host controller - the only USB a Sandy Bridge PCH has. Its
   devices are enumerated by usb.c; ehci_tick runs from the timer. */
void ehci_init(void);
void ehci_tick(void);

void ehci_hotplug(void);

#endif
