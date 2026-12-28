/*
 * e1000.c - the Intel 82540EM, which is what QEMU offers and what a
 * great many machines of the target era actually have.
 *
 * A network card is two rings of descriptors and a pair of pointers into
 * each. The card owns everything between HEAD and TAIL; software owns
 * the rest. Transmitting means writing a descriptor and moving the tail
 * forward; receiving means reading descriptors the card has marked done
 * and moving the tail to give the buffers back. Getting the direction of
 * ownership backwards is the classic way to write a driver that
 * transmits once and then stops for ever.
 *
 * Unlike every device before this one, its registers are MEMORY mapped
 * rather than ports - which is why PCI had to come first, and why the
 * BAR is a physical address that has to be reached through the direct
 * map rather than dereferenced where it sits.
 */

#include "net.h"
#include "pci.h"
#include "idt.h"
#include "mem.h"
#include "io.h"
#include "serial.h"

#define REG_CTRL      0x0000
#define REG_STATUS    0x0008
#define REG_EERD      0x0014
#define REG_ICR       0x00C0
#define REG_IMS       0x00D0
#define REG_IMC       0x00D8
#define REG_RCTL      0x0100
#define REG_TCTL      0x0400
#define REG_RDBAL     0x2800
#define REG_RDBAH     0x2804
#define REG_RDLEN     0x2808
#define REG_RDH       0x2810
#define REG_RDT       0x2818
#define REG_TDBAL     0x3800
#define REG_TDBAH     0x3804
#define REG_TDLEN     0x3808
#define REG_TDH       0x3810
#define REG_TDT       0x3818
#define REG_MTA       0x5200
#define REG_RAL       0x5400
#define REG_RAH       0x5404

#define CTRL_RST      0x04000000
#define CTRL_ASDE     0x00000020
#define CTRL_SLU      0x00000040

#define RCTL_EN       0x00000002
#define RCTL_BAM      0x00008000    /* accept broadcast, which ARP is */
#define RCTL_MPE      0x00000010    /* every multicast: net.c filters */
#define RCTL_SECRC    0x04000000    /* strip the ethernet checksum */
#define RCTL_BSIZE_2K 0x00000000

#define TCTL_EN       0x00000002
#define TCTL_PSP      0x00000008    /* pad short packets */

#define TXD_CMD_EOP   0x01
#define TXD_CMD_IFCS  0x02          /* insert the checksum for us */
#define TXD_CMD_RS    0x08          /* report status when done */
#define TXD_STA_DD    0x01

#define RXD_STA_DD    0x01
#define RXD_STA_EOP   0x02

#define ICR_RXT0      0x00000080

#define RING_SIZE     32
#define BUF_SIZE      2048

struct rx_desc {
    uint64_t addr;
    uint16_t length;
    uint16_t checksum;
    uint8_t  status;
    uint8_t  errors;
    uint16_t special;
} __attribute__((packed));

struct tx_desc {
    uint64_t addr;
    uint16_t length;
    uint8_t  cso;
    uint8_t  cmd;
    uint8_t  status;
    uint8_t  css;
    uint16_t special;
} __attribute__((packed));

static struct pci_dev  *g_pci;
static volatile uint8_t *g_mmio;

static struct rx_desc *g_rx;
static struct tx_desc *g_tx;
static uint64_t        g_rx_phys, g_tx_phys;
static uint8_t        *g_rx_buf[RING_SIZE];
static uint8_t        *g_tx_buf[RING_SIZE];
static uint64_t        g_rx_buf_phys[RING_SIZE];
static uint64_t        g_tx_buf_phys[RING_SIZE];
static uint32_t        g_tx_next;

static struct net_dev  g_dev;

/* ------------------------------------------------------------------ */

static uint32_t reg_read(uint32_t off)
{
    return *(volatile uint32_t *)(g_mmio + off);
}

static void reg_write(uint32_t off, uint32_t v)
{
    *(volatile uint32_t *)(g_mmio + off) = v;
}

/*
 * The MAC, out of the EEPROM. QEMU also leaves it in RAL/RAH, and real
 * cards usually do too, but the EEPROM is the one that is always right -
 * RAL is whatever firmware happened to program, and on a card that was
 * never initialised it is zero.
 */
static int read_mac(uint8_t mac[ETH_ALEN])
{
    int i;

    for (i = 0; i < 3; i++) {
        uint32_t v;
        int spin;

        reg_write(REG_EERD, ((uint32_t)i << 8) | 1);

        for (spin = 0; spin < 100000; spin++) {
            v = reg_read(REG_EERD);
            if (v & (1 << 4)) break;
        }
        if (!(v & (1 << 4))) return -1;

        mac[i * 2]     = (uint8_t)(v >> 16);
        mac[i * 2 + 1] = (uint8_t)(v >> 24);
    }

    return 0;
}

/* ------------------------------------------------------------------ */

static int e1000_transmit(const uint8_t *frame, uint32_t len)
{
    uint32_t i = g_tx_next;
    uint32_t spin;

    if (len > BUF_SIZE) return -1;

    /*
     * Wait for the card to be done with this descriptor. It is a ring
     * of thirty-two and nothing here sends in bursts, so this spins
     * only if something is badly wrong.
     */
    for (spin = 0; spin < 1000000; spin++)
        if (g_tx[i].status & TXD_STA_DD) break;

    for (spin = 0; spin < len; spin++) g_tx_buf[i][spin] = frame[spin];

    g_tx[i].addr   = g_tx_buf_phys[i];
    g_tx[i].length = (uint16_t)len;
    g_tx[i].cso    = 0;
    g_tx[i].cmd    = TXD_CMD_EOP | TXD_CMD_IFCS | TXD_CMD_RS;
    g_tx[i].status = 0;
    g_tx[i].css    = 0;

    g_tx_next = (i + 1) % RING_SIZE;
    reg_write(REG_TDT, g_tx_next);
    return 0;
}

/*
 * Everything the card has finished with, in order, until one is not
 * done. The tail is moved to the last descriptor handed back, which is
 * what tells the card it may use them again - forgetting that gives a
 * driver that receives exactly RING_SIZE packets and then goes deaf.
 */
static void e1000_poll_rx(void)
{
    uint32_t tail = reg_read(REG_RDT);
    uint32_t i = (tail + 1) % RING_SIZE;

    while (g_rx[i].status & RXD_STA_DD) {
        if (g_rx[i].status & RXD_STA_EOP)
            net_rx(g_rx_buf[i], g_rx[i].length);

        g_rx[i].status = 0;
        reg_write(REG_RDT, i);
        i = (i + 1) % RING_SIZE;
    }
}

static void e1000_irq(struct regs *r)
{
    uint32_t icr = reg_read(REG_ICR);      /* reading clears it */

    (void)r;
    if (icr & ICR_RXT0) e1000_poll_rx();
}

/* ------------------------------------------------------------------ */

static int alloc_rings(void)
{
    uint64_t p;
    int i;

    p = phys_alloc(1, MEM_4GB);
    if (!p) return -1;
    g_rx_phys = p;
    g_rx = (struct rx_desc *)phys_to_virt(p);

    p = phys_alloc(1, MEM_4GB);
    if (!p) return -1;
    g_tx_phys = p;
    g_tx = (struct tx_desc *)phys_to_virt(p);

    for (i = 0; i < RING_SIZE; i++) {
        uint64_t rb = phys_alloc(1, MEM_4GB);
        uint64_t tb = phys_alloc(1, MEM_4GB);

        if (!rb || !tb) return -1;

        g_rx_buf[i] = (uint8_t *)phys_to_virt(rb);
        g_tx_buf[i] = (uint8_t *)phys_to_virt(tb);
        g_rx_buf_phys[i] = rb;
        g_tx_buf_phys[i] = tb;

        g_rx[i].addr   = rb;
        g_rx[i].status = 0;

        g_tx[i].addr = tb;
        /* DD set, so the first pass round the ring does not wait for a
           transmit that never happened. */
        g_tx[i].status = TXD_STA_DD;
        g_tx[i].cmd    = 0;
    }

    return 0;
}

int e1000_init(struct net_dev **out)
{
    uint32_t i;

    *out = NULL;

    /*
     * **ONLY THE PARTS WHOSE REGISTER MODEL THIS IS.** It took any
     * Ethernet controller as a fallback, and an Intel PCH LAN part is a
     * different chip behind the same register names: the ProBook's 82579
     * survived being driven as an 82540, and the EliteBook 820 G3's I219
     * hung the boot inside this function, before it printed anything.
     * The 82540EM is QEMU's card and the 82545EM what VMware and
     * VirtualBox offer; anything else is named and left alone.
     */
    g_pci = pci_find(0x8086, 0x100E);
    if (!g_pci) g_pci = pci_find(0x8086, 0x100F);
    if (!g_pci) {
        struct pci_dev *other = pci_find_class(PCI_CLASS_NETWORK, 0x00);

        if (other)
            kprintf("e1000: Ethernet controller %04x:%04x is not a model this "
                    "driver knows, left alone\n", other->vendor, other->device);
        return -1;
    }

    if (g_pci->bar_is_io[0] || !g_pci->bar[0]) {
        kprintf("e1000: expected a memory BAR, found none\n");
        return -1;
    }

    /*
     * Through the direct map. The BAR is a physical address and this is
     * the first driver whose registers are memory rather than ports, so
     * it is also the first that needed PCI at all.
     */
    g_mmio = (volatile uint8_t *)phys_to_virt(g_pci->bar[0]);
    pci_enable(g_pci);

    /* Reset, then wait for it to finish before touching anything. */
    reg_write(REG_IMC, 0xFFFFFFFF);
    reg_write(REG_CTRL, reg_read(REG_CTRL) | CTRL_RST);
    for (i = 0; i < 1000000; i++)
        if (!(reg_read(REG_CTRL) & CTRL_RST)) break;
    reg_write(REG_IMC, 0xFFFFFFFF);

    if (read_mac(g_dev.mac) != 0) {
        /* Fall back to the address registers, which firmware may have
           programmed even where the EEPROM cannot be read. */
        uint32_t ral = reg_read(REG_RAL), rah = reg_read(REG_RAH);

        g_dev.mac[0] = (uint8_t)ral;
        g_dev.mac[1] = (uint8_t)(ral >> 8);
        g_dev.mac[2] = (uint8_t)(ral >> 16);
        g_dev.mac[3] = (uint8_t)(ral >> 24);
        g_dev.mac[4] = (uint8_t)rah;
        g_dev.mac[5] = (uint8_t)(rah >> 8);
    }

    if (alloc_rings() != 0) {
        kprintf("e1000: no memory for the descriptor rings\n");
        return -1;
    }

    /* Link up, and let the card work the speed out for itself. */
    reg_write(REG_CTRL, reg_read(REG_CTRL) | CTRL_SLU | CTRL_ASDE);

    /* The multicast filter, all of it off. Left as whatever reset
       produced, a card can pass traffic nobody asked for. */
    for (i = 0; i < 128; i++) reg_write(REG_MTA + i * 4, 0);

    reg_write(REG_RDBAL, (uint32_t)g_rx_phys);
    reg_write(REG_RDBAH, (uint32_t)(g_rx_phys >> 32));
    reg_write(REG_RDLEN, RING_SIZE * (uint32_t)sizeof(struct rx_desc));
    reg_write(REG_RDH, 0);
    /*
     * The tail is the LAST descriptor software owns, so starting it one
     * behind the head means the card owns all but one - which is what
     * "the ring is empty and ready" looks like from the card's side.
     */
    reg_write(REG_RDT, RING_SIZE - 1);
    reg_write(REG_RCTL, RCTL_EN | RCTL_BAM | RCTL_MPE | RCTL_SECRC
                        | RCTL_BSIZE_2K);

    reg_write(REG_TDBAL, (uint32_t)g_tx_phys);
    reg_write(REG_TDBAH, (uint32_t)(g_tx_phys >> 32));
    reg_write(REG_TDLEN, RING_SIZE * (uint32_t)sizeof(struct tx_desc));
    reg_write(REG_TDH, 0);
    reg_write(REG_TDT, 0);
    g_tx_next = 0;
    reg_write(REG_TCTL, TCTL_EN | TCTL_PSP);

    pci_irq_claim(g_pci);
    irq_install(g_pci->irq, e1000_irq);
    irq_unmask(g_pci->irq);
    reg_write(REG_IMS, ICR_RXT0);

    g_dev.name     = "e1000";
    g_dev.transmit = e1000_transmit;

    kprintf("e1000: %02x:%02x:%02x:%02x:%02x:%02x at 0x%08lx, irq %u, "
            "link %s\n",
            g_dev.mac[0], g_dev.mac[1], g_dev.mac[2],
            g_dev.mac[3], g_dev.mac[4], g_dev.mac[5],
            g_pci->bar[0], (uint32_t)g_pci->irq,
            (reg_read(REG_STATUS) & 2) ? "up" : "down");

    *out = &g_dev;
    return 0;
}
