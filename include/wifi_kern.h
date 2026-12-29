/*
 * THE NARROW DOOR BETWEEN THE KERNEL AND THE PORTED WI-FI STACK.
 *
 * The OpenBSD code under src/wifi is compiled against a BSD-shaped
 * header tree (src/wifi/compat), and some of its names mean something
 * else here: PCI_VENDOR is a register offset in pci.h and a macro over
 * an id in pcireg.h, `struct mutex` is a scheduler mutex in thread.h and
 * a spl mutex in BSD. So neither side includes the other's headers.
 * Everything the port needs from the kernel crosses here, in plain C
 * types, and is implemented in src/kernel/wifikern.c.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#ifndef WIFI_KERN_H
#define WIFI_KERN_H

#include "types.h"

/* Memory: the main heap, and the low arena a card can DMA to - which is
   identity mapped, so a low pointer IS its bus address. */
void    *wk_alloc(size_t n);
void    *wk_alloc_low(size_t n);
void     wk_free(void *p);
/* What is left of the low arena, which Win16 programs allocate from too:
   GetFreeSpace answers out of it, so a driver that drains it is a Word
   that says memory is short. */
size_t   wk_low_free(void);

/* The same low memory through the direct map, which every address space
   shares - so a card's interrupt can touch its rings whatever CR3 holds,
   where the identity map is the kernel's alone. And the bus address of a
   pointer in either map, or ~0 for one no card can reach. */
void    *wk_direct(void *low);
uint64_t wk_bus_addr(const void *p);

/* Time, interrupts and the one thread the stack's timers run on. */
uint32_t wk_ms(void);
uint64_t wk_irq_save(void);
void     wk_irq_restore(uint64_t flags);
void     wk_halt_once(void);             /* sti; hlt - wait for an interrupt */
void     wk_sleep_ms(uint32_t ms);
void     wk_thread(const char *name, void (*fn)(void *), void *arg);
void     wk_random(void *buf, size_t n);

/* Logging: a line to the log, as kprintf would. */
void     wk_log(const char *s);

/* A pointing device's motion and buttons - x right, y DOWN the screen,
   buttons bit 0 left, 1 right, 2 middle - into ps2.c's one pointer, as a
   USB mouse's reach it (milestone 40, the I2C touchpad). */
void     wk_input_mouse(int dx, int dy, int buttons);
/* A two-finger scroll: lines down (> 0) or up, or right and left when
   vertical is 0, delivered as WM_VSCROLL and WM_HSCROLL to the window
   under the pointer; lines 0 ends the scroll with SB_ENDSCROLL. */
void     wk_input_scroll(int vertical, int lines);

/* The BSD side's I2C touchpads (src/wifi/i2cglue.c), called by the
   kernel once ACPICA has started: every Intel LPSS I2C controller and the
   HID-over-I2C devices on it; and on a self-test boot, a simulated one. */
void     touchpad_init(void);
void     touchpad_selftest(void);

/* A whole file off the VFS; the buffer is wk_free'd by the caller. */
int      wk_read_file(const char *path, uint8_t **buf, uint32_t *len);
/* The same from any thread: asked of the boot thread's message loop, and
   waited for. -1 when nothing answered in TIMEOUT_MS. */
int      wk_read_file_later(const char *path, uint8_t **buf, uint32_t *len,
                            uint32_t timeout_ms);
void     wk_file_tick(void);    /* the message loop's half */
void     wk_file_selftest(void);

/* `tail` in the Windows directory - C:\MULLION, or C:\WIN311 on a volume
   made before milestone 22 - written into `out`, which is returned. */
const char *wk_sys_path(const char *tail, char *out, int max);

/* PCI, through an opaque handle that is the kernel's struct pci_dev. */
void    *wk_pci_find(uint16_t vendor, uint16_t device);
void    *wk_pci_at(int index);          /* NULL past the last device */
uint16_t wk_pci_vendor(void *dev);
uint16_t wk_pci_device(void *dev);
uint8_t  wk_pci_revision(void *dev);
uint32_t wk_pci_class(void *dev);
uint32_t wk_pci_read32(void *dev, int off);
void     wk_pci_write32(void *dev, int off, uint32_t v);
uint8_t  wk_pci_find_cap(void *dev, int id);
uint64_t wk_pci_bar(void *dev, int index);
/* Where it is - bus, device, function - for an ACPI _ADR (milestone 40). */
void     wk_pci_bdf(void *dev, int *bus, int *slot, int *func);
int      wk_pci_bar_is_io(void *dev, int index);
int      wk_pci_irq(void *dev);

/* MSI-X (msi.c): how many table entries the device has, 0 for none; and
   entry ENTRY made to call FN(ARG) - 0, or -1 when it cannot be. */
int      wk_msix_count(void *dev);
int      wk_msix_setup(void *dev, int entry, void (*fn)(void *), void *arg);
void     wk_pci_enable(void *dev);
void    *wk_mmio(uint64_t phys, uint64_t len);

/* An interrupt line, with a handler that takes no frame. */
void     wk_irq_install(int irq, void (*fn)(void));
/* An 8259 line made level-triggered (level 1) or edge in the ELCR, as an
   ACPI device's _CRS says it is - lines 0, 1, 2, 8 and 13 being the
   board's own and left alone. */
void     wk_irq_level(int irq, int level);
void     wk_irq_report(int irq);

/* The network stack: a card presenting itself, and the frames it
   receives. Ethernet frames both ways. */
typedef int (*wk_transmit_t)(const uint8_t *frame, uint32_t len);
void     wk_net_attach(const char *name, const uint8_t mac[6],
                       wk_transmit_t tx);
void     wk_net_rx(const uint8_t *frame, uint32_t len);
void     wk_net_set_mac(const uint8_t mac[6]);
void     wk_net_link(int up);

/*
 * **A WIRED CARD**, December 2026: OpenBSD's em(4) on the same glue, for
 * the Intel Ethernet a 2011-2016 machine has (82579, I217, I218, I219) and
 * QEMU's e1000e. It presents itself as net.c's wired device, the one a
 * normal boot asks DHCP for. wired_attach is net_init's, when e1000.c
 * found nothing: 0 when a card attached and came up. Its thread, which
 * runs its timers and polls its handler, starts in wifi_start.
 */
void     wk_net_attach_wired(const char *name, const uint8_t mac[6],
                             wk_transmit_t tx);
void     wk_net_link_wired(int up);
int      wired_attach(void);

/* The Windows directory's profile, for the network to join. */
int      wk_profile_string(const char *file, const char *section,
                           const char *key, char *out, int max);

/* Start the Wi-Fi stack's thread, which finds a card and joins the
   network WIFI.INI names. Called once the volumes are mounted, because
   the firmware is read off one. */
void     wifi_start(void);

/*
 * **THE SNIFFER**: `wifimonitor` on the boot line, or `wifimonitor=N` for
 * channel N. The card joins nothing; it listens on one channel and logs
 * every frame to or from WIFI.INI's [Monitor] Station - every frame at
 * all when none is named - with ACKs and CTSs to it. The channel is the
 * boot line's, else [Monitor] Channel, else 64. Called while the boot
 * line is read, before wifi_start.
 */
void     wifi_monitor_request(int channel);

/*
 * **WHAT A SETTINGS PROGRAM ASKS**, through the WLAN module (wlan.c).
 * The stack's thread copies what it sees into a snapshot once a second,
 * so these never walk net80211's tables from another thread, and a join
 * or a leave is a request that thread carries out.
 */
#define WK_SEC_OPEN  0
#define WK_SEC_OTHER 1          /* WEP or WPA1: seen, not joinable here */
#define WK_SEC_WPA2  2

struct wk_net {
    char    ssid[33];
    uint8_t bssid[6];
    uint8_t channel;
    uint8_t signal;             /* 0 to 100 */
    uint8_t security;           /* WK_SEC_ */
};

#define WK_STATE_NOCARD     0
#define WK_STATE_IDLE       1   /* scanning, no network named */
#define WK_STATE_JOINING    2
#define WK_STATE_CONNECTED  3

/* How far a join has got, for a program to say so while it waits. */
#define WK_STAGE_NONE       0
#define WK_STAGE_SCANNING   1   /* looking for the network */
#define WK_STAGE_AUTH       2   /* authenticating with the access point */
#define WK_STAGE_ASSOC      3   /* associating */
#define WK_STAGE_KEYS       4   /* exchanging keys - the 4-way handshake */
#define WK_STAGE_READY      5   /* joined, keys in place */

struct wk_status {
    int     state;
    char    ssid[33];           /* the network joined or being joined */
    uint8_t signal;
    uint8_t channel;
    uint8_t stage;              /* WK_STAGE_ */
};

int      wifi_networks(struct wk_net *out, int max);
void     wifi_status(struct wk_status *st);
/* A join, on the channel given or on any when it is 0: a router that
   offers one name on both bands is two entries in the list, and the one
   chosen is the band joined. */
int      wifi_join(const char *ssid, const char *pass, int channel);
void     wifi_leave(void);
/* The same with the network's key already made - what the password list
   keeps instead of the passphrase (pwl.h) - and making one: PBKDF2 over
   the name, as WPA2 does, so a passphrase need never be kept. */
int      wifi_join_key(const char *ssid, const uint8_t psk[32], int channel);
void     wifi_psk(const char *pass, const char *ssid, uint8_t out[32]);

#endif
