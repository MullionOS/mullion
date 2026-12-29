/*
 * virtio_net.c - the network card of the virtual machine most people
 * will run this in. December 2026.
 *
 * QEMU and KVM, Proxmox, libvirt and the clouds give a guest virtio-net
 * unless somebody asks for an emulated Intel card, and "The GPU" records
 * that most people who try this will do so in a virtual machine. Until
 * this file such a machine had no network at all. Written against the
 * public OASIS virtio 1.0 specification, on the transport virtio_gpu.c
 * already speaks: a device found by its PCI capabilities, a handshake
 * over a status byte, and virtqueues - a table of buffer descriptors, a
 * ring the driver offers buffers on and a ring the device hands them
 * back on.
 *
 * Two queues: 0 receives and 1 transmits, each of QSIZE buffers of a
 * page. A received buffer holds the 12-byte virtio-net header and then
 * the frame; a transmitted one is the same header, all nought - no
 * checksum to finish and no segmentation, which net.c never asks of a
 * card - and the frame. Only VIRTIO_F_VERSION_1 and VIRTIO_NET_F_MAC are
 * taken, so the device's address is read from its configuration and
 * nothing optional is ever in play.
 *
 * **ONLY THE MODERN TRANSPORT.** A transitional device - QEMU's default -
 * has both, and VirtualBox's has only the legacy one, which talks
 * through I/O ports with another layout; that device is named and left
 * alone, and an emulated Intel card is what VirtualBox offers by default
 * anyway.
 */

#include "net.h"
#include "pci.h"
#include "idt.h"
#include "mem.h"
#include "vm.h"
#include "io.h"
#include "serial.h"
#include "msi.h"

#define VIRTIO_CAP_ID       0x09
#define CAP_COMMON          1
#define CAP_NOTIFY          2
#define CAP_ISR             3
#define CAP_DEVICE          4

#define CC_DFSELECT         0x00
#define CC_DF               0x04
#define CC_GFSELECT         0x08
#define CC_GF               0x0C
#define CC_MSIXCFG          0x10
#define CC_STATUS           0x14
#define CC_QSELECT          0x16
#define CC_QSIZE            0x18
#define CC_QENABLE          0x1C
#define CC_QNOTIFYOFF       0x1E
#define CC_QMSIX            0x1A
#define CC_QDESC            0x20
#define NO_VECTOR           0xFFFF
#define CC_QDRIVER          0x28
#define CC_QDEVICE          0x30

#define ST_ACK              1
#define ST_DRIVER           2
#define ST_DRIVER_OK        4
#define ST_FEATURES_OK      8
#define ST_FAILED           128

#define F_MAC               (1u << 5)   /* feature bits 0 to 31 */
#define F_VERSION_1         (1u << 0)   /* feature 32, in the second word */

#define VIRTQ_WRITE         2

#define QSIZE               32
#define HDR_LEN             12          /* struct virtio_net_hdr, version 1 */
#define BUF_SIZE            PAGE_SIZE

struct vdesc  { uint64_t addr; uint32_t len; uint16_t flags, next; }
              __attribute__((packed));
struct vavail { uint16_t flags, idx, ring[QSIZE], event; }
              __attribute__((packed));
struct vused  { uint16_t flags, idx; struct { uint32_t id, len; } ring[QSIZE];
                uint16_t event; } __attribute__((packed));

struct vq {
    volatile struct vdesc  *desc;
    volatile struct vavail *avail;
    volatile struct vused  *used;
    volatile uint16_t      *notify;
    uint16_t                last_used;
    uint8_t                *buf[QSIZE];
    uint64_t                buf_phys[QSIZE];
    uint8_t                 busy[QSIZE];    /* transmit: held by the device */
};

static struct pci_dev    *g_pci;
static volatile uint8_t  *g_common, *g_isr, *g_devcfg;
static int g_msix;                  /* the queues signal by MSI-X */
static struct vq          g_rx, g_tx;
static struct net_dev     g_dev;
static unsigned long      g_rx_frames, g_tx_frames;

/* ------------------------------------------------------------------ */

static uint8_t  c8(uint32_t o)  { return *(volatile uint8_t *)(g_common + o); }
static uint16_t c16(uint32_t o) { return *(volatile uint16_t *)(g_common + o); }
static uint32_t c32(uint32_t o) { return *(volatile uint32_t *)(g_common + o); }
static void w8(uint32_t o, uint8_t v)   { *(volatile uint8_t *)(g_common + o) = v; }
static void w16(uint32_t o, uint16_t v) { *(volatile uint16_t *)(g_common + o) = v; }
static void w32(uint32_t o, uint32_t v) { *(volatile uint32_t *)(g_common + o) = v; }
static void w64(uint32_t o, uint64_t v)
{
    w32(o, (uint32_t)v);
    w32(o + 4, (uint32_t)(v >> 32));
}

/* A zeroed page the device can reach, or 0. */
static uint64_t zpage(void **virt)
{
    uint64_t p = phys_alloc(1, MEM_4GB);
    uint32_t i;

    *virt = 0;
    if (!p) return 0;
    *virt = phys_to_virt(p);
    for (i = 0; i < PAGE_SIZE; i++) ((uint8_t *)*virt)[i] = 0;
    return p;
}

static volatile uint8_t *cap_window(uint8_t cap)
{
    uint8_t  bar = pci_read8(g_pci, (uint8_t)(cap + 4));
    uint32_t off = pci_read32(g_pci, (uint8_t)(cap + 8));

    if (bar > 5 || !g_pci->bar[bar] || g_pci->bar_is_io[bar]) return 0;
    return (volatile uint8_t *)vm_mmio(g_pci->bar[bar] + off, 0x1000);
}

/*
 * One queue set up at our size: its three rings a page each, a page per
 * buffer, and the address its notifications are written to.
 */
static int queue_setup(struct vq *q, uint16_t index,
                       volatile uint8_t *notify_base, uint32_t mult)
{
    void *v;
    uint64_t d, a, u;
    int i;

    w16(CC_QSELECT, index);
    if (c16(CC_QSIZE) < QSIZE) {
        kprintf("virtio-net: queue %u holds %u, fewer than %u\n", index,
                c16(CC_QSIZE), QSIZE);
        return -1;
    }
    w16(CC_QSIZE, QSIZE);
    d = zpage(&v); q->desc  = (volatile struct vdesc *)v;
    a = zpage(&v); q->avail = (volatile struct vavail *)v;
    u = zpage(&v); q->used  = (volatile struct vused *)v;
    if (!d || !a || !u) return -1;
    for (i = 0; i < QSIZE; i++) {
        q->buf_phys[i] = zpage(&v);
        q->buf[i] = (uint8_t *)v;
        if (!q->buf_phys[i]) return -1;
    }
    w64(CC_QDESC, d);
    w64(CC_QDRIVER, a);
    w64(CC_QDEVICE, u);
    /* Under MSI-X both queues signal table entry 0, and a device that
       cannot says so by reading back NO_VECTOR. */
    if (g_msix) {
        w16(CC_QMSIX, 0);
        if (c16(CC_QMSIX) != 0) {
            kprintf("virtio-net: queue %u refused its MSI-X vector\n", index);
            return -1;
        }
    }
    q->notify = (volatile uint16_t *)(notify_base +
                                      (uint32_t)c16(CC_QNOTIFYOFF) * mult);
    q->last_used = 0;
    return 0;
}

static void kick(struct vq *q, uint16_t index)
{
    __asm__ volatile ("mfence" ::: "memory");
    *q->notify = index;
}

/* A receive buffer offered to the device again, in descriptor `i`. */
static void rx_offer(uint16_t i)
{
    uint16_t idx = g_rx.avail->idx;

    g_rx.desc[i].addr  = g_rx.buf_phys[i];
    g_rx.desc[i].len   = BUF_SIZE;
    g_rx.desc[i].flags = VIRTQ_WRITE;
    g_rx.desc[i].next  = 0;
    g_rx.avail->ring[idx % QSIZE] = i;
    __asm__ volatile ("" ::: "memory");
    g_rx.avail->idx = (uint16_t)(idx + 1);
}

/* ------------------------------------------------------------------ */

/*
 * Every buffer the device has filled, in order: the frame after the
 * header goes to net.c and the buffer is offered again, then one
 * notification for the lot.
 */
static void vn_poll_rx(void)
{
    int any = 0;

    while (g_rx.last_used != g_rx.used->idx) {
        uint16_t slot = g_rx.last_used % QSIZE;
        uint32_t id  = g_rx.used->ring[slot].id;
        uint32_t len = g_rx.used->ring[slot].len;

        if (id < QSIZE) {
            if (len > HDR_LEN && len <= BUF_SIZE) {
                net_rx(g_rx.buf[id] + HDR_LEN, len - HDR_LEN);
                g_rx_frames++;
            }
            rx_offer((uint16_t)id);
            any = 1;
        }
        g_rx.last_used++;
    }
    if (any) kick(&g_rx, 0);
}

/* Transmit buffers the device has finished with, given back. */
static void vn_reclaim_tx(void)
{
    while (g_tx.last_used != g_tx.used->idx) {
        uint32_t id = g_tx.used->ring[g_tx.last_used % QSIZE].id;

        if (id < QSIZE) g_tx.busy[id] = 0;
        g_tx.last_used++;
    }
}

/*
 * Reading the ISR byte is what acknowledges the interrupt and lowers the
 * line, so it is read whatever it says - a line the device left raised
 * on an edge-triggered PIC is one that never interrupts again.
 */
static void vn_irq(struct regs *r)
{
    (void)r;
    (void)*g_isr;
    vn_poll_rx();
    vn_reclaim_tx();
}

/* Under MSI-X there is no line to lower and the ISR byte is not read: a
   message is one interrupt and says nothing else. */
static void vn_msi(void *arg)
{
    (void)arg;
    vn_poll_rx();
    vn_reclaim_tx();
}

static int vn_transmit(const uint8_t *frame, uint32_t len)
{
    uint32_t spin, i;
    uint16_t idx, d;

    if (len > BUF_SIZE - HDR_LEN) return -1;
    vn_reclaim_tx();
    /* A free buffer, which there always is unless the device has
       stopped taking them - so the wait is bounded. */
    for (spin = 0; spin < 1000000; spin++) {
        for (d = 0; d < QSIZE; d++) if (!g_tx.busy[d]) break;
        if (d < QSIZE) break;
        vn_reclaim_tx();
    }
    if (d == QSIZE) return -1;

    for (i = 0; i < HDR_LEN; i++) g_tx.buf[d][i] = 0;
    for (i = 0; i < len; i++) g_tx.buf[d][HDR_LEN + i] = frame[i];
    g_tx.busy[d] = 1;
    g_tx.desc[d].addr  = g_tx.buf_phys[d];
    g_tx.desc[d].len   = HDR_LEN + len;
    g_tx.desc[d].flags = 0;
    g_tx.desc[d].next  = 0;
    idx = g_tx.avail->idx;
    g_tx.avail->ring[idx % QSIZE] = d;
    __asm__ volatile ("" ::: "memory");
    g_tx.avail->idx = (uint16_t)(idx + 1);
    kick(&g_tx, 1);
    g_tx_frames++;
    return 0;
}

/* ------------------------------------------------------------------ */

int virtio_net_init(struct net_dev **out)
{
    uint8_t cap = 0, common = 0, notify = 0, isr = 0, devcfg = 0;
    volatile uint8_t *notify_base;
    uint32_t mult, i;

    g_pci = pci_find(0x1AF4, 0x1041);           /* modern only */
    if (!g_pci) g_pci = pci_find(0x1AF4, 0x1000); /* transitional */
    if (!g_pci) return -1;

    while ((cap = pci_find_cap(g_pci, VIRTIO_CAP_ID, cap)) != 0) {
        uint8_t type = pci_read8(g_pci, (uint8_t)(cap + 3));
        if (type == CAP_COMMON && !common) common = cap;
        if (type == CAP_NOTIFY && !notify) notify = cap;
        if (type == CAP_ISR && !isr) isr = cap;
        if (type == CAP_DEVICE && !devcfg) devcfg = cap;
    }
    if (!common || !notify || !isr || !devcfg) {
        kprintf("virtio-net: %04x:%04x speaks only the legacy transport,"
                " left alone\n", g_pci->vendor, g_pci->device);
        return -1;
    }
    mult = pci_read32(g_pci, (uint8_t)(notify + 16));

    pci_enable(g_pci);
    g_common = cap_window(common);
    notify_base = cap_window(notify);
    g_isr = cap_window(isr);
    g_devcfg = cap_window(devcfg);
    if (!g_common || !notify_base || !g_isr || !g_devcfg) {
        kprintf("virtio-net: its registers cannot be mapped\n");
        return -1;
    }

    /* Reset, then the handshake: version 1 and the address, nothing
       else. A device that will not take that is refused, not driven. */
    w8(CC_STATUS, 0);
    for (i = 0; i < 100000 && c8(CC_STATUS); i++) outb(0x80, 0);
    w8(CC_STATUS, ST_ACK);
    w8(CC_STATUS, ST_ACK | ST_DRIVER);
    w32(CC_DFSELECT, 0);
    if (!(c32(CC_DF) & F_MAC)) {
        kprintf("virtio-net: the device offers no address of its own\n");
        w8(CC_STATUS, ST_FAILED);
        return -1;
    }
    w32(CC_DFSELECT, 1);
    if (!(c32(CC_DF) & F_VERSION_1)) {
        kprintf("virtio-net: device does not offer version 1\n");
        w8(CC_STATUS, ST_FAILED);
        return -1;
    }
    w32(CC_GFSELECT, 0); w32(CC_GF, F_MAC);
    w32(CC_GFSELECT, 1); w32(CC_GF, F_VERSION_1);
    w8(CC_STATUS, ST_ACK | ST_DRIVER | ST_FEATURES_OK);
    if (!(c8(CC_STATUS) & ST_FEATURES_OK)) {
        kprintf("virtio-net: features refused\n");
        w8(CC_STATUS, ST_FAILED);
        return -1;
    }

    /*
     * MSI-X where the device has it, December 2026: what msi.c was
     * checked on, a device's message reaching the first processor's
     * local APIC. On before the queues are set up, because a queue's
     * vector is written as it is. `msi=off` on the boot line keeps the
     * legacy line.
     */
    g_msix = msix_setup(g_pci, 0, vn_msi, 0) >= 0;
    if (g_msix) w16(CC_MSIXCFG, NO_VECTOR);

    if (queue_setup(&g_rx, 0, notify_base, mult) != 0 ||
        queue_setup(&g_tx, 1, notify_base, mult) != 0) {
        kprintf("virtio-net: no memory for its queues\n");
        w8(CC_STATUS, ST_FAILED);
        return -1;
    }
    w16(CC_QSELECT, 0); w16(CC_QENABLE, 1);
    w16(CC_QSELECT, 1); w16(CC_QENABLE, 1);

    for (i = 0; i < 6; i++) g_dev.mac[i] = g_devcfg[i];

    for (i = 0; i < QSIZE; i++) rx_offer((uint16_t)i);
    if (!g_msix) {
        pci_irq_claim(g_pci);
        irq_install(g_pci->irq, vn_irq);
        irq_unmask(g_pci->irq);
    }

    w8(CC_STATUS, ST_ACK | ST_DRIVER | ST_FEATURES_OK | ST_DRIVER_OK);
    kick(&g_rx, 0);

    g_dev.name     = "virtio-net";
    g_dev.transmit = vn_transmit;
    kprintf("virtio-net: %02x:%02x:%02x:%02x:%02x:%02x, %s %u, %u buffers"
            " each way\n", g_dev.mac[0], g_dev.mac[1], g_dev.mac[2],
            g_dev.mac[3], g_dev.mac[4], g_dev.mac[5],
            g_msix ? "MSI-X entry" : "irq",
            g_msix ? 0u : (uint32_t)g_pci->irq, (uint32_t)QSIZE);
    *out = &g_dev;
    return 0;
}
