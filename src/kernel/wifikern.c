/*
 * THE KERNEL'S HALF OF THE WI-FI GLUE: everything include/wifi_kern.h
 * promises, over this kernel's own headers. See that file for why the
 * ported stack cannot include these itself.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#include "types.h"
#include "wifi_kern.h"
#include "kalloc.h"
#include "timer.h"
#include "io.h"
#include "thread.h"
#include "serial.h"
#include "vfs.h"
#include "pci.h"
#include "msi.h"
#include "ps2.h"
#include "idt.h"
#include "mem.h"
#include "seg.h"
#include "net.h"
#include "profile.h"
#include "crypto.h"

void *wk_alloc(size_t n)     { return kalloc(n); }
void *wk_alloc_low(size_t n) { return kalloc_low(n); }
void  wk_free(void *p)       { if (p) kfree(p); }
size_t wk_low_free(void)     { return kalloc_low_free(); }

/* Low memory's identity address IS its physical address. */
void *wk_direct(void *low)   { return phys_to_virt((uint64_t)low); }

uint64_t wk_bus_addr(const void *p)
{
    uint64_t v = (uint64_t)p, phys;

    if (v >= DIRECT_BASE && v < KERNEL_VMA) phys = virt_to_phys(p);
    else if (v < 0x100000000ull)            phys = v;
    else                                    return ~0ull;
    return phys < 0x100000000ull ? phys : ~0ull;
}

uint32_t wk_ms(void)                 { return (uint32_t)timer_ms(); }
uint64_t wk_irq_save(void)           { return irq_save(); }
void     wk_irq_restore(uint64_t f)  { irq_restore(f); }
void     wk_halt_once(void)          { __asm__ volatile("sti; hlt"); }
void     wk_sleep_ms(uint32_t ms)    { thread_sleep(ms); }

void wk_thread(const char *name, void (*fn)(void *), void *arg)
{
    thread_create(name, fn, arg, 0);
}

void wk_random(void *buf, size_t n)
{
    crypto_random(buf, (uint32_t)n);
}

void wk_log(const char *s)
{
    kprintf("%s", s);
}

int wk_read_file(const char *path, uint8_t **buf, uint32_t *len)
{
    uint32_t size = 0;
    uint8_t *b = vfs_read_all(path, 8u * 1024 * 1024, &size, 0);

    if (!b) return -1;
    *buf = b;
    *len = size;
    return 0;
}

/*
 * **A FILE THE WI-FI THREAD WANTS, READ BY THE BOOT THREAD.** The VFS is
 * the boot thread's alone, so a driver that asks for its firmware after
 * the preload - iwx, whose file depends on what the card says at attach -
 * posts the path here and waits, and the message loop reads it on its
 * next pass (wk_file_tick, from PeekMessage). One request at a time.
 */
static volatile int g_freq;             /* 0 idle, 1 asked, 2 answered */
static const char  *g_freq_path;
static uint8_t     *g_freq_buf;
static uint32_t     g_freq_len;
static int          g_freq_rc;

int wk_read_file_later(const char *path, uint8_t **buf, uint32_t *len,
                       uint32_t timeout_ms)
{
    uint32_t t0 = timer_ms();
    uint64_t fl;

    if (thread_current() && thread_current()->id == 0)
        return wk_read_file(path, buf, len);
    for (;;) {                          /* the slot */
        fl = irq_save();
        if (!g_freq) {
            g_freq_path = path;
            g_freq = 1;
            irq_restore(fl);
            break;
        }
        irq_restore(fl);
        if (timer_ms() - t0 > timeout_ms) return -1;
        thread_sleep(10);
    }
    while (g_freq != 2) {
        if (timer_ms() - t0 > timeout_ms) {
            /* Left asked: the loop answers into a slot nobody reads,
               which the next request then finds answered and frees. */
            return -1;
        }
        thread_sleep(10);
    }
    *buf = g_freq_buf;
    *len = g_freq_len;
    fl = irq_save();
    g_freq = 0;
    irq_restore(fl);
    return g_freq_rc;
}

/*
 * The request, checked: a thread of its own asks for iwx's smallest
 * firmware the way loadfirmware does, waits until the message loop is
 * running and serves it, and compares what came back with a read of its
 * own size. What a card does with it no QEMU machine can say.
 */
static void file_check(void *arg)
{
    uint8_t *b = 0;
    uint32_t n = 0;
    char path[64];
    int r;

    (void)arg;
    wk_sys_path("SYSTEM\\FIRMWARE\\IWXCC.FW", path, sizeof path);
    r = wk_read_file_later(path, &b, &n, 600000);
    kprintf("wifi: file request selftest %s, %u bytes of %s through the "
            "message loop\n", r == 0 && n == 1368096 ? "OK" : "WRONG", n,
            path);
    if (b) kfree(b);
}

void wk_file_selftest(void)
{
    thread_create("fwcheck", file_check, 0, 0);
}

void wk_file_tick(void)
{
    if (g_freq != 1) return;
    g_freq_buf = 0;
    g_freq_len = 0;
    g_freq_rc = wk_read_file(g_freq_path, &g_freq_buf, &g_freq_len);
    g_freq = 2;
}

const char *wk_sys_path(const char *tail, char *out, int max)
{
    const char *d = vfs_system_dir();
    int n = 0;

    while (*d && n < max - 2) out[n++] = *d++;
    if (n < max - 1) out[n++] = '\\';
    while (*tail && n < max - 1) out[n++] = *tail++;
    out[n] = 0;
    return out;
}

/* ---- PCI ---------------------------------------------------------- */

void *wk_pci_find(uint16_t vendor, uint16_t device)
{
    return pci_find(vendor, device);
}

void *wk_pci_at(int index)
{
    return index >= 0 && index < pci_count() ? pci_at(index) : NULL;
}

uint16_t wk_pci_vendor(void *d)   { return ((struct pci_dev *)d)->vendor; }
uint16_t wk_pci_device(void *d)   { return ((struct pci_dev *)d)->device; }
uint8_t  wk_pci_revision(void *d) { return ((struct pci_dev *)d)->revision; }
uint32_t wk_pci_class(void *d)
{
    struct pci_dev *p = d;

    return (uint32_t)p->class_code << 24 | (uint32_t)p->subclass << 16
         | (uint32_t)p->prog_if << 8 | p->revision;
}
uint32_t wk_pci_read32(void *d, int off)
{
    return pci_read32((struct pci_dev *)d, (uint8_t)off);
}
void wk_pci_write32(void *d, int off, uint32_t v)
{
    pci_write32((struct pci_dev *)d, (uint8_t)off, v);
}
uint8_t wk_pci_find_cap(void *d, int id)
{
    return pci_find_cap((struct pci_dev *)d, (uint8_t)id, 0);
}
uint64_t wk_pci_bar(void *d, int i)        { return ((struct pci_dev *)d)->bar[i]; }
void wk_pci_bdf(void *d, int *bus, int *slot, int *func)
{
    struct pci_dev *p = (struct pci_dev *)d;

    *bus = p->bus;
    *slot = p->slot;
    *func = p->func;
}
void wk_input_mouse(int dx, int dy, int buttons) { input_mouse(dx, dy, buttons); }
/* A touchpad's two-finger scroll - see input_scroll in ps2.c. */
void wk_input_scroll(int vertical, int lines) { input_scroll(vertical, lines); }
int      wk_pci_bar_is_io(void *d, int i)  { return ((struct pci_dev *)d)->bar_is_io[i]; }
/* Asked once, by pci_intr_map, which is the moment the card's driver
   says it takes interrupts from the card - so the card may raise its
   line from then on. See pci_irq_claim. */
int wk_pci_irq(void *d)
{
    struct pci_dev *p = (struct pci_dev *)d;

    if (p->irq >= 1 && p->irq <= 15) pci_irq_claim(p);
    return p->irq;
}

int wk_msix_count(void *d)
{
    return msix_count((struct pci_dev *)d);
}

int wk_msix_setup(void *d, int entry, void (*fn)(void *), void *arg)
{
    return msix_setup((struct pci_dev *)d, entry, fn, arg) >= 0 ? 0 : -1;
}

/* What is holding a line up, when the card's interrupts stopped
   arriving by it and the poll is finding them instead. */
void wk_irq_report(int irq)
{
    if (irq >= 1 && irq <= 15) pci_report_line((uint8_t)irq);
}
void     wk_pci_enable(void *d)            { pci_enable((struct pci_dev *)d); }

/* A card's registers through the direct map, which covers the first
   four gigabytes - where every BAR on the test machines is. */
void *wk_mmio(uint64_t phys, uint64_t len)
{
    (void)len;
    if (phys >= 0x100000000ull) {
        kprintf("wifi: a BAR at 0x%lx is above the direct map\n", phys);
        return NULL;
    }
    return phys_to_virt(phys);
}

/* ---- interrupts --------------------------------------------------- */

#define WK_IRQS 4
static struct { int irq; void (*fn)(void); } g_irqs[WK_IRQS];

static void wk_irq_entry(struct regs *r)
{
    int i;

    (void)r;
    for (i = 0; i < WK_IRQS; i++)
        if (g_irqs[i].fn) g_irqs[i].fn();
}

void wk_irq_level(int irq, int level)
{
    uint16_t elcr;

    if (irq < 3 || irq > 15 || irq == 8 || irq == 13) return;
    elcr = (uint16_t)(inb(0x4D0) | (inb(0x4D1) << 8));
    if (level) elcr |= (uint16_t)(1u << irq);
    else       elcr &= (uint16_t)~(1u << irq);
    outb(0x4D0, (uint8_t)elcr);
    outb(0x4D1, (uint8_t)(elcr >> 8));
}

void wk_irq_install(int irq, void (*fn)(void))
{
    int i;

    for (i = 0; i < WK_IRQS; i++)
        if (!g_irqs[i].fn) {
            g_irqs[i].irq = irq;
            g_irqs[i].fn = fn;
            irq_install(irq, wk_irq_entry);
            irq_unmask(irq);
            return;
        }
    kprintf("wifi: no room for another interrupt handler\n");
}

/* ---- the network stack -------------------------------------------- */

static struct net_dev g_wifi_dev;

void wk_net_attach(const char *name, const uint8_t mac[6], wk_transmit_t tx)
{
    int i;

    g_wifi_dev.name = name;
    for (i = 0; i < 6; i++) g_wifi_dev.mac[i] = mac[i];
    g_wifi_dev.transmit = tx;
    net_attach_device(&g_wifi_dev);
}

static struct net_dev g_wired_dev;

void wk_net_attach_wired(const char *name, const uint8_t mac[6],
                         wk_transmit_t tx)
{
    int i;

    g_wired_dev.name = name;
    for (i = 0; i < 6; i++) g_wired_dev.mac[i] = mac[i];
    g_wired_dev.transmit = tx;
    net_attach_device(&g_wired_dev);
}

/* DHCP has its own thread already, asking until it is answered; a link
   that comes up is said, and the next ask is the one that works. */
void wk_net_link_wired(int up)
{
    kprintf("net: %s link %s\n", g_wired_dev.name ? g_wired_dev.name : "wired",
            up ? "up" : "down");
}

void wk_net_set_mac(const uint8_t mac[6])
{
    int i;

    for (i = 0; i < 6; i++) g_wifi_dev.mac[i] = mac[i];
}

void wk_net_rx(const uint8_t *frame, uint32_t len)
{
    net_rx(frame, len);
}

/*
 * **THE ADDRESS IS ASKED FOR ON A THREAD OF ITS OWN**, not on the Wi-Fi
 * thread that reported the join: that thread runs the 802.11 stack's
 * timeouts and tasks, and the first join on the ProBook had them all
 * stopped for the eight seconds DHCP spent waiting. This one asks while
 * the link is up and has no address, again after a pause when nobody
 * answers, and pings the router once it has one - which is the first
 * proof that a frame went out through the radio and an answer came
 * back, the handshake being frames the card itself exchanges.
 */
static volatile int g_link_up, g_link_seen;
static int g_addr_ok;

static void wk_addr_thread(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t ip, gw;
        int ms;

        if (!g_link_up || g_addr_ok) { thread_sleep(250); continue; }
        /* the address is asked for through the radio, never through a
           wired card that holds the place without a cable in it */
        if (net_use_device(&g_wifi_dev) != 0) {
            static int said;

            if (!said++)
                kprintf("wifi: link up, but the wired card has an address "
                        "and stays the device\n");
            thread_sleep(2000);
            continue;
        }
        kprintf("wifi: link up, asking for an address\n");
        if (dhcp_configure(10000) != 0) {
            kprintf("wifi: DHCP did not answer, asking again shortly\n");
            thread_sleep(3000);
            continue;
        }
        g_addr_ok = 1;
        ip = net_ip();
        gw = net_gateway();
        kprintf("wifi: address %u.%u.%u.%u, router %u.%u.%u.%u\n",
                ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255,
                gw >> 24, (gw >> 16) & 255, (gw >> 8) & 255, gw & 255);
        /* Up to three tries. One lost frame is not a broken link: the
           EliteBook's one unanswered ARP was the router's reply arriving
           just as it started a block-ack session, below the window and
           dropped, which net80211 counts as ht_rx_frame_below_ba_winstart.
           A real stack asks again, and so does this. */
        {
            int tries = 0;

            ms = -1;
            while (gw && tries++ < 3) {
                ms = net_ping(gw, 3000);
                if (ms >= 0) break;
                kprintf("wifi: ping %d of 3 to the router went unanswered "
                        "(%s)\n", tries, ms == -2 ? "no ARP reply" :
                        ms == -4 ? "ARP answered, the ping did not" :
                                   "it could not be sent");
            }
        }
        if (ms >= 0) {
            /* The first answer includes the router asking who we are,
               since it has never seen this address - so it says whether
               the link works and not how fast it is. Three more do. */
            int i, sum = 0, got = 0, best = 1 << 30, worst = 0;

            kprintf("wifi: the router answered a ping in %d ms\n", ms);
            for (i = 0; i < 3; i++) {
                int m;

                thread_sleep(200);
                m = net_ping(gw, 3000);
                if (m < 0) continue;
                got++;
                sum += m;
                if (m < best) best = m;
                if (m > worst) worst = m;
            }
            if (got)
                kprintf("wifi: %d more pings answered, %d to %d ms, "
                        "%d on average\n", got, best, worst, sum / got);
            else
                kprintf("wifi: none of three more pings was answered\n");
        } else kprintf("wifi: the router did not answer a ping - %s\n",
                     ms == -2 ? "no ARP reply" :
                     ms == -4 ? "ARP answered, the ping did not" :
                                "it could not be sent");
    }
}

void wk_net_link(int up)
{
    kprintf("wifi: link %s\n", up ? "up" : "down");
    g_link_up = up;
    if (!up) g_addr_ok = 0;
    if (up && !g_link_seen) {
        g_link_seen = 1;
        thread_create("wifiaddr", wk_addr_thread, NULL, 0);
    }
}

int wk_profile_string(const char *file, const char *section,
                      const char *key, char *out, int max)
{
    return profile_get(file, section, key, "", out, max);
}
