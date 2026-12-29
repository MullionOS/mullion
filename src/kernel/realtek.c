/*
 * realtek.c - Realtek's wired cards, December 2026: the RTL8169 and
 * RTL8110, the RTL8168 and RTL8111 - the commonest wired chip on boards
 * from 2008 on - and the RTL810x fast Ethernet parts, which share one
 * programming model; and the RTL8139C+ in its C+ mode, the same
 * descriptor rings, which is the card QEMU emulates and so how this file
 * is checked.
 *
 * **WRITTEN HERE, NOT PORTED.** OpenBSD's re(4), FreeBSD's and NetBSD's
 * all come from one author under a four-clause licence this tree has not
 * taken on (milestone 47), and Linux's r8169 is GPL. What this follows
 * is Realtek's published programming model for the family - the register
 * map, the descriptor format and the interrupt bits of its datasheets -
 * and nothing of anybody's driver.
 *
 * The model, in short. A 16-byte descriptor per buffer, in a ring the
 * card is told the address of: the first word's bit 31 says who owns it,
 * bit 30 that it is the ring's last, bits 29 and 28 the first and last
 * of a frame, and the low bits the length; the third and fourth words
 * are the buffer's 64-bit address. Software fills a transmit descriptor,
 * gives it to the card and pokes TxPoll; the card fills a receive
 * descriptor and gives it back. One status register says what happened,
 * cleared by writing ones.
 *
 * What this deliberately does without: checksum offload, VLAN tags,
 * jumbo frames, the per-revision PHY and MAC adjustments a full driver
 * carries for power saving and errata. A chip that needs one of those to
 * pass frames at all is what a real machine will show; the log says
 * which chip it found, by the version bits in TxConfig.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */

#include "net.h"
#include "pci.h"
#include "idt.h"
#include "mem.h"
#include "vm.h"
#include "io.h"
#include "msi.h"
#include "timer.h"
#include "serial.h"

/* Registers, as offsets into the card's window. */
#define R_IDR0       0x00    /* the address, six bytes */
#define R_MAR0       0x08    /* the multicast filter, eight */
#define R_TNPDS      0x20    /* the transmit ring's address, 64 bits */
#define R_CMD        0x37
#define   CMD_RST    0x10
#define   CMD_RE     0x08
#define   CMD_TE     0x04
#define R_TPOLL      0x38    /* 8169 family; the 8139C+'s is at 0xD9 */
#define R_TPOLL_CP   0xD9
#define   TPOLL_NPQ  0x40
#define R_IMR        0x3C
#define R_ISR        0x3E
#define   I_ROK      0x0001
#define   I_RER      0x0002
#define   I_TOK      0x0004
#define   I_TER      0x0008
#define   I_RDU      0x0010
#define   I_LINK     0x0020
#define   I_FOVW     0x0040
#define   I_SERR     0x8000
#define R_TCR        0x40
#define R_RCR        0x44
#define R_9346       0x50
#define   UNLOCK     0xC0
#define R_PHYSTATUS  0x6C    /* 8169 family */
#define   PHY_LINK   0x02
#define   PHY_1000   0x10
#define   PHY_100    0x08
#define R_MSR        0x58    /* 8139C+: bit 2 set while the link is DOWN */
#define R_RMS        0xDA    /* largest frame received */
#define R_CPCR       0xE0
#define   CP_TXENB   0x0001  /* 8139C+: C+ mode transmit */
#define   CP_RXENB   0x0002  /* 8139C+: C+ mode receive */
#define   CP_RXCSUM  0x0020
#define   CP_RXVLAN  0x0040
#define R_RDSAR      0xE4    /* the receive ring's address, 64 bits */
#define R_MTPS       0xEC    /* 8169 family: largest frame sent, 128s */

/* A descriptor's first word. */
#define D_OWN        0x80000000u
#define D_EOR        0x40000000u
#define D_FS         0x20000000u
#define D_LS         0x10000000u
#define D_RES        0x00200000u /* 8169 receive: an error in the frame */

struct desc {
    volatile uint32_t opts1, opts2;
    volatile uint64_t addr;
};

#define RING     64
#define BUFSZ    2048
#define FRAMEMAX 1536

static struct pci_dev *g_pci;
static volatile uint8_t *g_mmio;     /* or 0, and g_io the ports */
static uint16_t g_io;
static int g_cplus;                  /* an 8139C+ rather than the 8169 family */
static int g_msix;
static int g_up;                     /* rings made, the card running */
static struct desc *g_rx, *g_tx;
static uint8_t *g_rxbuf[RING], *g_txbuf[RING];
static uint32_t g_rx_next, g_tx_next, g_tx_clean;
static uint32_t g_frames_in, g_frames_out, g_errors;
static uint32_t g_by_irq, g_by_timer;  /* which route found the status */
static struct net_dev g_dev;

static uint8_t r8(uint32_t o)
{
    return g_mmio ? *(volatile uint8_t *)(g_mmio + o) : inb((uint16_t)(g_io + o));
}

static uint16_t r16(uint32_t o)
{
    return g_mmio ? *(volatile uint16_t *)(g_mmio + o) : inw((uint16_t)(g_io + o));
}

static uint32_t r32(uint32_t o)
{
    return g_mmio ? *(volatile uint32_t *)(g_mmio + o) : inl((uint16_t)(g_io + o));
}

static void w8(uint32_t o, uint8_t v)
{
    if (g_mmio) *(volatile uint8_t *)(g_mmio + o) = v;
    else outb((uint16_t)(g_io + o), v);
}

static void w16(uint32_t o, uint16_t v)
{
    if (g_mmio) *(volatile uint16_t *)(g_mmio + o) = v;
    else outw((uint16_t)(g_io + o), v);
}

static void w32(uint32_t o, uint32_t v)
{
    if (g_mmio) *(volatile uint32_t *)(g_mmio + o) = v;
    else outl((uint16_t)(g_io + o), v);
}

/* ---- the rings ------------------------------------------------------ */

/* Every receive buffer the card has given back, in order, each returned
   to it at once - the frame copied out by net_rx before that. */
static void rtl_rx(void)
{
    int n;

    for (n = 0; n < RING; n++) {
        struct desc *d = &g_rx[g_rx_next];
        uint32_t o = d->opts1, len;

        if (o & D_OWN) break;
        len = o & (g_cplus ? 0x1FFFu : 0x3FFFu);
        if ((o & (D_FS | D_LS)) == (D_FS | D_LS) && len > 4 && len <= BUFSZ
            && (g_cplus || !(o & D_RES))) {
            net_rx(g_rxbuf[g_rx_next], len - 4);    /* less the CRC */
            g_frames_in++;
        } else {
            g_errors++;
        }
        d->opts2 = 0;
        __asm__ volatile ("" ::: "memory");
        d->opts1 = D_OWN | (g_rx_next == RING - 1 ? D_EOR : 0) | BUFSZ;
        g_rx_next = (g_rx_next + 1) % RING;
    }
}

/* Transmit descriptors the card has finished with, made free again. */
static void rtl_tx_clean(void)
{
    while (g_tx_clean != g_tx_next && !(g_tx[g_tx_clean].opts1 & D_OWN))
        g_tx_clean = (g_tx_clean + 1) % RING;
}

static int rtl_service(void)
{
    uint16_t s = r16(R_ISR);

    if (!s || s == 0xFFFF) return 0;
    w16(R_ISR, s);                       /* cleared by writing ones */
    if (s & (I_ROK | I_RER | I_RDU | I_FOVW)) rtl_rx();
    if (s & (I_TOK | I_TER)) rtl_tx_clean();
    if (s & I_LINK) {
        int up = g_cplus ? !(r8(R_MSR) & 0x04)
                         : (r8(R_PHYSTATUS) & PHY_LINK) != 0;

        kprintf("realtek: link %s\n", up ? "up" : "down");
    }
    if (s & I_SERR) kprintf("realtek: a PCI system error reported\n");
    return 1;
}

static void rtl_irq(struct regs *r)
{
    (void)r;
    g_by_irq += (uint32_t)rtl_service();
}

static void rtl_msi(void *arg)
{
    (void)arg;
    g_by_irq += (uint32_t)rtl_service();
}

/*
 * From the timer, a hundred times a second: the status read and served
 * whether or not an interrupt came, so that a line that lost an edge -
 * the EliteBook's IRQ 11, shared and edge-triggered, did that to the
 * Wi-Fi card and HD Audio - delays a frame by ten milliseconds rather
 * than stopping the card for good.
 */
void realtek_tick(void)
{
    static uint32_t n, last_in, last_out;

    if (!g_up) return;
    g_by_timer += (uint32_t)rtl_service();
    /* And every ten seconds for the first minute, then every minute,
       while frames move: how many
       and by which route the card's status was found - a real machine's
       log is read afterwards, and "no network" has several causes, a
       line that never interrupts among them. */
    if (((++n % 1000 == 0 && n <= 6000) || n % 6000 == 0)
        && (g_frames_in != last_in || g_frames_out != last_out)) {
        kprintf("realtek: %u frames in, %u out, %u errors; %u times by "
                "interrupt, %u by the timer\n", g_frames_in, g_frames_out,
                g_errors, g_by_irq, g_by_timer);
        last_in = g_frames_in;
        last_out = g_frames_out;
    }
}

static int rtl_transmit(const uint8_t *frame, uint32_t len)
{
    uint64_t f = irq_save();
    uint32_t i = g_tx_next, k;
    struct desc *d;

    if (len > FRAMEMAX) { irq_restore(f); return -1; }
    rtl_tx_clean();
    if ((i + 1) % RING == g_tx_clean) {         /* full */
        irq_restore(f);
        return -1;
    }
    d = &g_tx[i];
    for (k = 0; k < len; k++) g_txbuf[i][k] = frame[k];
    for (; k < 60; k++) g_txbuf[i][k] = 0;      /* the minimum, padded */
    d->opts2 = 0;
    __asm__ volatile ("" ::: "memory");
    d->opts1 = D_OWN | D_FS | D_LS | (i == RING - 1 ? D_EOR : 0)
             | (len < 60 ? 60 : len);
    g_tx_next = (i + 1) % RING;
    __asm__ volatile ("mfence" ::: "memory");
    w8(g_cplus ? R_TPOLL_CP : R_TPOLL, TPOLL_NPQ);
    g_frames_out++;
    irq_restore(f);
    return 0;
}

/* ---- finding and starting the card ---------------------------------- */

static const struct { uint16_t ven, dev; const char *name; } IDS[] = {
    { 0x10EC, 0x8169, "RTL8169/8110" },
    { 0x10EC, 0x8167, "RTL8169SC/8110SC" },
    { 0x10EC, 0x8168, "RTL8168/8111" },
    { 0x10EC, 0x8161, "RTL8168/8111" },
    { 0x10EC, 0x8136, "RTL810x" },
    { 0x1186, 0x4300, "D-Link DGE-528T" },
    { 0x1186, 0x4302, "D-Link DGE-530T" },
    { 0x10EC, 0x8139, "RTL8139C+" },
};

/* A ring of RING descriptors and a page per buffer, all below 4 GB, as
   a 32-bit-only card's buffers would need to be. */
static int rings(void)
{
    uint64_t p;
    int i;

    if (!(p = phys_alloc(1, MEM_4GB))) return -1;
    g_rx = (struct desc *)phys_to_virt(p);
    w32(R_RDSAR, (uint32_t)p);
    w32(R_RDSAR + 4, (uint32_t)(p >> 32));
    if (!(p = phys_alloc(1, MEM_4GB))) return -1;
    g_tx = (struct desc *)phys_to_virt(p);
    w32(R_TNPDS, (uint32_t)p);
    w32(R_TNPDS + 4, (uint32_t)(p >> 32));
    for (i = 0; i < RING; i++) {
        uint64_t rb = phys_alloc(1, MEM_4GB), tb = phys_alloc(1, MEM_4GB);

        if (!rb || !tb) return -1;
        g_rxbuf[i] = (uint8_t *)phys_to_virt(rb);
        g_txbuf[i] = (uint8_t *)phys_to_virt(tb);
        g_rx[i].addr = rb;
        g_rx[i].opts2 = 0;
        g_rx[i].opts1 = D_OWN | (i == RING - 1 ? D_EOR : 0) | BUFSZ;
        g_tx[i].addr = tb;
        g_tx[i].opts2 = 0;
        g_tx[i].opts1 = i == RING - 1 ? D_EOR : 0;
    }
    g_rx_next = g_tx_next = g_tx_clean = 0;
    return 0;
}

int realtek_init(struct net_dev **out)
{
    const char *name = 0;
    uint32_t tcr, i;
    int b, n;

    *out = NULL;
    for (n = 0; n < pci_count() && !name; n++) {
        struct pci_dev *d = pci_at(n);
        uint32_t k;

        for (k = 0; k < sizeof IDS / sizeof IDS[0]; k++)
            if (d->vendor == IDS[k].ven && d->device == IDS[k].dev) {
                /* an 8139 only in its C+ revision: the plain 8139's
                   receive is one buffer, which is another driver */
                if (d->device == 0x8139 && d->revision < 0x20) break;
                g_pci = d;
                name = IDS[k].name;
                break;
            }
    }
    if (!name) return -1;
    g_cplus = g_pci->device == 0x8139;

    /* Its registers: a memory window where it has one, else its ports. */
    for (b = 0; b < 6; b++)
        if (!g_pci->bar_is_io[b] && g_pci->bar[b]) {
            g_mmio = g_pci->bar[b] + 256 <= MEM_4GB
                   ? (volatile uint8_t *)phys_to_virt(g_pci->bar[b])
                   : (volatile uint8_t *)vm_mmio(g_pci->bar[b], 256);
            break;
        }
    if (!g_mmio)
        for (b = 0; b < 6; b++)
            if (g_pci->bar_is_io[b] && g_pci->bar[b]) {
                g_io = (uint16_t)g_pci->bar[b];
                break;
            }
    if (!g_mmio && !g_io) {
        kprintf("realtek: %s with no register window\n", name);
        g_pci = 0;
        return -1;
    }
    pci_enable(g_pci);

    /* A reset, which clears the rings' state and stops both engines. */
    w8(R_CMD, CMD_RST);
    for (i = 0; i < 100000 && (r8(R_CMD) & CMD_RST); i++) outb(0x80, 0);
    if (r8(R_CMD) & CMD_RST) {
        kprintf("realtek: %s did not come out of reset\n", name);
        g_pci = 0;
        return -1;
    }
    w16(R_IMR, 0);
    w16(R_ISR, 0xFFFF);

    for (i = 0; i < 6; i++) g_dev.mac[i] = r8(R_IDR0 + i);
    tcr = r32(R_TCR);

    w8(R_9346, UNLOCK);
    if (g_cplus) w16(R_CPCR, CP_TXENB | CP_RXENB);
    else w16(R_CPCR, (uint16_t)(r16(R_CPCR) & ~(CP_RXCSUM | CP_RXVLAN)));
    if (rings() != 0) {
        kprintf("realtek: no memory for its rings\n");
        w8(R_9346, 0);
        g_pci = 0;
        return -1;
    }
    if (!g_cplus) {
        w16(R_RMS, FRAMEMAX);
        w8(R_MTPS, 0x3F);
    }
    /*
     * The two configurations written before the engines are enabled and
     * again after, because the 8169's earliest revisions take them only
     * with the engine on and later ones either way. Transmit: the
     * standard gap, DMA bursts unlimited. Receive: no early threshold,
     * bursts unlimited, and frames to this address, broadcast and
     * multicast - the filter below passes every group, and net.c keeps
     * the ones it joined (46).
     */
    w32(R_TCR, (tcr & 0x7CF00000u) | 0x03000700u);
    w32(R_RCR, 0x0000E70Eu);
    w8(R_CMD, CMD_RE | CMD_TE);
    w32(R_TCR, (tcr & 0x7CF00000u) | 0x03000700u);
    w32(R_RCR, 0x0000E70Eu);
    for (i = 0; i < 8; i++) w8(R_MAR0 + i, 0xFF);
    w8(R_9346, 0);

    g_msix = msix_setup(g_pci, 0, rtl_msi, 0) >= 0;
    if (!g_msix && g_pci->irq >= 1 && g_pci->irq <= 15) {
        pci_irq_claim(g_pci);
        irq_install(g_pci->irq, rtl_irq);
        irq_unmask(g_pci->irq);
    }
    w16(R_IMR, I_ROK | I_RER | I_TOK | I_TER | I_RDU | I_LINK | I_FOVW
               | I_SERR);

    g_dev.name = "realtek";
    g_dev.transmit = rtl_transmit;
    g_up = 1;
    kprintf("realtek: %s, %02x:%02x:%02x:%02x:%02x:%02x, version bits "
            "0x%03x, %s, %s %u, link %s\n", name, g_dev.mac[0], g_dev.mac[1],
            g_dev.mac[2], g_dev.mac[3], g_dev.mac[4], g_dev.mac[5],
            (tcr >> 20) & 0x7CF, g_mmio ? "memory window" : "ports",
            g_msix ? "MSI-X entry" : "irq", g_msix ? 0u : (uint32_t)g_pci->irq,
            g_cplus ? (r8(R_MSR) & 0x04 ? "down" : "up")
                    : (r8(R_PHYSTATUS) & PHY_LINK ? "up" : "down"));
    *out = &g_dev;
    return 0;
}
