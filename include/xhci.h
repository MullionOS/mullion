#ifndef XHCI_H
#define XHCI_H

/* A USB 3 host controller, and the root-port devices on it that are boot
   keyboards and mice. Polled: xhci_tick runs from the timer. */
void xhci_init(void);
void xhci_tick(void);

void xhci_hotplug(void);

#endif
