/*
 * ehci.c - a USB 2 host controller, for the floor of the target range.
 *
 * Milestone 14.3b, against the public EHCI 1.0 specification. Intel's
 * 6-series PCH - Sandy Bridge, which "The hardware this has to run on"
 * names as the oldest machine this must be pleasant on - has no xHCI at
 * all: two EHCI controllers, each with a RATE-MATCHING HUB on its first
 * port and every connector behind that hub. So a keyboard on a 2011
 * desktop is a full- or low-speed device, behind a high-speed hub, on an
 * EHCI controller - and reaching it needs this file, usb.c's hubs, and
 * the split transactions a high-speed hub's translator carries.
 *
 * An EHCI controller walks two schedules in memory. The ASYNCHRONOUS one
 * is a ring of QUEUE HEADS - one per endpoint - visited round and round,
 * and is where control transfers go. The PERIODIC one is a frame list of
 * 1024 entries, one per millisecond, each pointing into a chain of queue
 * heads that are polled in that frame, and is where interrupt transfers
 * go. A queue head carries a queue of TRANSFER DESCRIPTORS; a transfer
 * is finished when the controller clears its Active bit.
 *
 * **POLLED**, like the rest of milestone 14: enumeration waits on each
 * descriptor in turn with interrupts still off, and the timer looks at
 * every interrupt endpoint's descriptor a hundred times a second.
 *
 * **EVERY INTERRUPT ENDPOINT IS POLLED EVERY FRAME**, whatever its
 * bInterval says, which is allowed - a host may poll more often than an
 * endpoint asks, and a keyboard that is asked more often answers NAK
 * more often - and is what keeps one chain in the frame list rather than
 * a binary tree of them.
 *
 * **NOT REACHABLE FROM QEMU, AND THEREFORE NOT CHECKED**: split
 * transactions. QEMU's EHCI implements none and its hub is full speed,
 * so the path a Sandy Bridge keyboard takes - a full-speed device behind
 * a high-speed hub's translator, with the hub's address and port in the
 * queue head and a complete-split mask for the interrupt endpoint - has
 * run zero times. What QEMU CAN check is a high-speed device on a root
 * port, and that is what `make test-usb` with EHCI does.
 */

#include "ehci.h"
#include "usb.h"
#include "usbhid.h"
#include "pci.h"
#include "mem.h"
#include "vm.h"
#include "serial.h"

/* Capability registers. */
#define CAP_LENGTH      0x00
#define CAP_HCSPARAMS   0x04
#define CAP_HCCPARAMS   0x08

/* Operational registers. */
#define OP_USBCMD       0x00
#define OP_USBSTS       0x04
#define OP_USBINTR      0x08
#define OP_CTRLDSSEG    0x10
#define OP_PERIODIC     0x14
#define OP_ASYNC        0x18
#define OP_CONFIGFLAG   0x40
#define OP_PORTSC(n)    (0x44 + 4 * ((n) - 1))

#define CMD_RS          (1u << 0)
#define CMD_HCRESET     (1u << 1)
#define CMD_PSE         (1u << 4)
#define CMD_ASE         (1u << 5)
#define CMD_ITC_1       (1u << 16)  /* interrupt threshold, one microframe */
#define STS_HALTED      (1u << 12)
#define STS_PSS         (1u << 14)
#define STS_ASS         (1u << 15)

#define PORT_CCS        (1u << 0)
#define PORT_PED        (1u << 2)
#define PORT_PR         (1u << 8)
#define PORT_LS(v)      (((v) >> 10) & 3)
#define PORT_PP         (1u << 12)
#define PORT_OWNER      (1u << 13)
/* Connect, enable and over-current CHANGE bits clear when written as one,
   so a read-modify-write writes them as zero. */
#define PORT_RW1C       ((1u << 1) | (1u << 3) | (1u << 5))

/* Link pointer types and terminate. */
#define LP_T            1u
#define LP_QH           (1u << 1)

/* Transfer descriptor token. */
#define TOK_ACTIVE      (1u << 7)
#define TOK_HALTED      (1u << 6)
#define TOK_ERRMASK     0x7Cu        /* halted, buffer, babble, xact, missed */
#define TOK_PID_OUT     (0u << 8)
#define TOK_PID_IN      (1u << 8)
#define TOK_PID_SETUP   (2u << 8)
#define TOK_CERR3       (3u << 10)
#define TOK_IOC         (1u << 15)
#define TOK_TOGGLE      (1u << 31)

#define MAX_HC          4

/*
 * One page per device, laid out by hand: three control queue heads -
 * address zero, the address it was given, and that again with the real
 * packet size if the descriptor said a different one - so that no queue
 * head is ever CHANGED while it is on the schedule, which the controller
 * is entitled to have cached; an interrupt queue head; four descriptors;
 * the setup packet; control data; and the report buffer.
 */
#define OFF_QH(i)       (0x000 + 0x80 * (i))    /* 0, 1, 2 control; 3 intr */
#define OFF_TD(i)       (0x200 + 0x40 * (i))    /* 0..2 control, 3 intr */
#define OFF_SETUP       0x300
#define OFF_DATA        0x400
#define OFF_REPORT      0x800

struct echc {
    volatile uint8_t *op;
    int      nports;
    int      ncc;                   /* companion controllers */
    volatile uint32_t *async_head;  uint64_t async_head_phys;
    volatile uint32_t *intr_head;   uint64_t intr_head_phys;
    uint32_t *frames;               uint64_t frames_phys;
    int      next_address;
};

struct edev {
    struct usb_dev *dev;
    struct echc    *hc;
    uint8_t        *page;  uint64_t phys;
    int             qh;             /* which control queue head is live */
    int             mps0, mps, ep;
    int             armed, dead;

    /* Bulk, which only a stick asks for: two queue heads and a
       descriptor in a page of their own, and a bounce buffer of
       USB_BULK_MAX bytes - four pages, so four buffer pointers. */
    uint8_t        *bpage;  uint64_t bphys;
    uint8_t        *bbuf;   uint64_t bbuf_phys;
    int             bep[2];         /* endpoint numbers, IN and OUT */
    int             gone;           /* detached; the entry may be reused */
};

#define BOFF_QH(in)     ((in) ? 0x000 : 0x080)
#define BOFF_TD         0x100

static struct echc g_hc[MAX_HC];
static int         g_nhc;
static struct edev g_edevs[USB_MAX_DEVS];
static int         g_nedevs;
static volatile int g_ready;

#define udelay usb_udelay

/* ------------------------------------------------------------------ */

static uint32_t rd(struct echc *c, uint32_t off)
{
    return *(volatile uint32_t *)(c->op + off);
}

static void wr(struct echc *c, uint32_t off, uint32_t v)
{
    *(volatile uint32_t *)(c->op + off) = v;
}

static int wait_op(struct echc *c, uint32_t off, uint32_t mask,
                   uint32_t want, uint32_t us)
{
    uint32_t i;
    for (i = 0; i < us; i += 10) {
        if ((rd(c, off) & mask) == want) return 0;
        udelay(10);
    }
    return (rd(c, off) & mask) == want ? 0 : -1;
}

static uint64_t page(void **virt)
{
    uint64_t p = phys_alloc(1, MEM_4GB);
    uint32_t i;

    *virt = 0;
    if (!p) return 0;
    *virt = phys_to_virt(p);
    for (i = 0; i < PAGE_SIZE; i++) ((uint8_t *)*virt)[i] = 0;
    return p;
}

static volatile uint32_t *dw(struct edev *e, uint32_t off)
{
    return (volatile uint32_t *)(e->page + off);
}

/* A queue head's endpoint fields, which say who it talks to and how. */
static void qh_fill(struct edev *e, volatile uint32_t *q, int address,
                    int ep, int mps, int control, int interrupt)
{
    const struct usb_place *at = &e->dev->at;
    uint32_t eps = at->speed == USB_SPEED_HS ? 2u :
                   at->speed == USB_SPEED_LS ? 1u : 0u;
    uint32_t c1, c2;
    int k;

    for (k = 0; k < 32; k++) q[k] = 0;

    c1 = (uint32_t)address | ((uint32_t)ep << 8) | (eps << 12) |
         ((uint32_t)mps << 16);
    if (control) c1 |= 1u << 14;            /* toggle from the descriptor */
    if (control && eps != 2) c1 |= 1u << 27; /* a slow control endpoint */

    c2 = 1u << 30;                          /* one transaction a microframe */
    if (interrupt) {
        c2 |= 0x01;                         /* start in microframe 0 */
        if (eps != 2) c2 |= 0x1Cu << 8;     /* complete splits in 2, 3, 4 */
    }
    if (eps != 2 && at->tt_hub)
        c2 |= ((uint32_t)at->tt_hub->address << 16) |
              ((uint32_t)at->tt_port << 23);

    q[1] = c1;
    q[2] = c2;
    q[4] = LP_T;                            /* next descriptor: none */
    q[5] = LP_T;
}

static void qh_init(struct edev *e, int i, int address, int ep, int mps,
                    int control, int interrupt)
{
    qh_fill(e, dw(e, OFF_QH(i)), address, ep, mps, control, interrupt);
}

/* Put a queue head on a schedule after its head, which the controller
   may be walking: the new one is made complete first, and becomes
   reachable in one aligned write. */
static void link_after(volatile uint32_t *head, uint64_t phys,
                       volatile uint32_t *q)
{
    q[0] = head[0];
    __asm__ volatile ("mfence" ::: "memory");
    head[0] = (uint32_t)phys | LP_QH;
}

/* ------------------------------------------------------------------ */

static void td_fill(volatile uint32_t *t, uint32_t next, uint32_t token,
                    uint32_t buf)
{
    t[0] = next;
    t[1] = LP_T;
    t[3] = buf;
    t[4] = (buf & ~0xFFFu) + 0x1000;
    t[5] = t[6] = t[7] = 0;
    __asm__ volatile ("" ::: "memory");
    t[2] = token;
}

/*
 * A control transfer: setup, data if any, and status the other way,
 * three descriptors chained and handed to the device's live queue head
 * by writing its overlay's next pointer. Finished is the status stage's
 * Active bit clearing; failed is any of them halting.
 */
static int e_control(struct usb_dev *d, uint8_t rt, uint8_t req,
                     uint16_t val, uint16_t idx, uint16_t len,
                     const char *what)
{
    struct edev *e = (struct edev *)d->priv;
    volatile uint32_t *q = dw(e, OFF_QH(e->qh));
    volatile uint32_t *td0 = dw(e, OFF_TD(0)), *td1 = dw(e, OFF_TD(1)),
                      *td2 = dw(e, OFF_TD(2));
    uint64_t p = e->phys;
    int in = (rt & 0x80) != 0;
    uint8_t *s = e->page + OFF_SETUP;
    uint32_t i, st;

    s[0] = rt; s[1] = req;
    s[2] = (uint8_t)val; s[3] = (uint8_t)(val >> 8);
    s[4] = (uint8_t)idx; s[5] = (uint8_t)(idx >> 8);
    s[6] = (uint8_t)len; s[7] = (uint8_t)(len >> 8);

    td_fill(td2, LP_T, TOK_ACTIVE | ((len && in) ? TOK_PID_OUT : TOK_PID_IN) |
            TOK_CERR3 | TOK_IOC | TOK_TOGGLE, 0);
    if (len)
        td_fill(td1, (uint32_t)(p + OFF_TD(2)), TOK_ACTIVE |
                (in ? TOK_PID_IN : TOK_PID_OUT) | TOK_CERR3 |
                ((uint32_t)len << 16) | TOK_TOGGLE, (uint32_t)(p + OFF_DATA));
    td_fill(td0, (uint32_t)(p + (len ? OFF_TD(1) : OFF_TD(2))),
            TOK_ACTIVE | TOK_PID_SETUP | TOK_CERR3 | (8u << 16),
            (uint32_t)(p + OFF_SETUP));

    q[6] = 0;                               /* overlay: idle, not halted */
    q[5] = LP_T;
    __asm__ volatile ("mfence" ::: "memory");
    q[4] = (uint32_t)(p + OFF_TD(0));

    for (i = 0; i < 2000000; i += 10) {
        st = td2[2];
        if (!(st & TOK_ACTIVE)) break;
        if ((td0[2] | (len ? td1[2] : 0)) & TOK_HALTED) break;
        udelay(10);
    }
    st = td0[2] | (len ? td1[2] : 0) | td2[2];
    if (st & (TOK_ACTIVE | TOK_ERRMASK)) {
        kprintf("usb: %s failed, token 0x%08x\n", what, st);
        q[4] = LP_T;
        q[6] = 0;
        return -1;
    }
    return 0;
}

/*
 * ATTACH: a fresh device answers at address zero. A queue head for
 * address zero is put on the asynchronous schedule, SET_ADDRESS is sent
 * through it, and a SECOND queue head - for the new address - is the one
 * that stays live. The first is left on the schedule idle, rather than
 * being changed under a controller that may have cached it.
 */
static int e_attach(struct usb_dev *d, int mps0)
{
    struct echc *c = (struct echc *)d->hc;
    struct edev *e;
    void *v;
    int addr;

    if (c->next_address > 127) return -1;
    {
        int k, b;

        for (e = 0, k = 0; k < g_nedevs; k++)
            if (g_edevs[k].gone) { e = &g_edevs[k]; break; }
        if (!e && g_nedevs >= USB_MAX_DEVS) return -1;
        if (!e) e = &g_edevs[g_nedevs++];
        /* A reused entry gets new pages: the old queue heads are still
           on the schedule, and a live queue head is never changed - see
           the top of this file. With no descriptors active they cost the
           controller a glance each. */
        for (b = 0; b < (int)sizeof *e; b++) ((uint8_t *)e)[b] = 0;
    }
    e->dev = d;
    e->hc  = c;
    d->priv = e;
    e->phys = page(&v);
    e->page = (uint8_t *)v;
    if (!e->phys) return -1;
    d->data = e->page + OFF_DATA;
    e->mps0 = mps0;

    qh_init(e, 0, 0, 0, mps0, 1, 0);
    link_after(c->async_head, e->phys + OFF_QH(0), dw(e, OFF_QH(0)));
    e->qh = 0;

    addr = c->next_address++;
    if (e_control(d, 0x00, 5, (uint16_t)addr, 0, 0, "set address") < 0)
        return -1;
    udelay(2000);                           /* SET_ADDRESS recovery, 2ms */

    qh_init(e, 1, addr, 0, mps0, 1, 0);
    link_after(c->async_head, e->phys + OFF_QH(1), dw(e, OFF_QH(1)));
    e->qh = 1;
    d->address = addr;
    return 0;
}

static int e_set_mps0(struct usb_dev *d, int mps0)
{
    struct edev *e = (struct edev *)d->priv;
    struct echc *c = e->hc;

    if (e->qh == 2) return -1;              /* there is no fourth */
    qh_init(e, 2, d->address, 0, mps0, 1, 0);
    link_after(c->async_head, e->phys + OFF_QH(2), dw(e, OFF_QH(2)));
    e->qh = 2;
    e->mps0 = mps0;
    return 0;
}

/* A hub needs nothing from the controller here: a translator is named
   in each queue head behind it, by the hub's address and port. */
static int e_make_hub(struct usb_dev *d, int nports, int ttt)
{
    (void)d; (void)nports; (void)ttt;
    return 0;
}

static void intr_arm(struct edev *e)
{
    volatile uint32_t *q = dw(e, OFF_QH(3));
    volatile uint32_t *t = dw(e, OFF_TD(3));

    td_fill(t, LP_T, TOK_ACTIVE | TOK_PID_IN | TOK_CERR3 | TOK_IOC |
            ((uint32_t)e->mps << 16), (uint32_t)(e->phys + OFF_REPORT));
    __asm__ volatile ("mfence" ::: "memory");
    q[4] = (uint32_t)(e->phys + OFF_TD(3));
    e->armed = 1;
}

/* The interrupt queue head keeps its own data toggle - it is never told
   one by a descriptor - so re-arming touches only its next pointer. */
static int e_interrupt_in(struct usb_dev *d, int ep, int mps, int ival)
{
    struct edev *e = (struct edev *)d->priv;
    struct echc *c = e->hc;

    (void)ival;
    e->ep  = ep;
    e->mps = mps;
    qh_init(e, 3, d->address, ep, mps, 0, 1);
    intr_arm(e);
    link_after(c->intr_head, e->phys + OFF_QH(3), dw(e, OFF_QH(3)));
    return 0;
}

/* ------------------------------------------------------------------ */

/*
 * BULK: one queue head per direction on the asynchronous schedule, each
 * keeping its OWN data toggle in the overlay - so a transfer is handed
 * over by writing the overlay's next pointer and nothing else, which is
 * what intr_arm does for the same reason. Touching the overlay's token
 * would reset the toggle, and a stick that sees the same toggle twice
 * drops the packet as a retry.
 */
static int e_bulk_open(struct usb_dev *d, int ep, int mps)
{
    struct edev *e = (struct edev *)d->priv;
    int in = (ep & 0x80) != 0;
    volatile uint32_t *q;
    void *v;

    if (!e->bphys) {
        uint32_t k;
        e->bphys = page(&v);
        e->bpage = (uint8_t *)v;
        e->bbuf_phys = phys_alloc(USB_BULK_MAX / PAGE_SIZE, MEM_4GB);
        if (!e->bphys || !e->bbuf_phys) return -1;
        e->bbuf = (uint8_t *)phys_to_virt(e->bbuf_phys);
        for (k = 0; k < USB_BULK_MAX; k++) e->bbuf[k] = 0;
    }
    q = (volatile uint32_t *)(e->bpage + BOFF_QH(in));
    e->bep[in] = ep & 0x0F;
    qh_fill(e, q, d->address, ep & 0x0F, mps, 0, 0);
    link_after(e->hc->async_head, e->bphys + BOFF_QH(in), q);
    return 0;
}

static int e_bulk(struct usb_dev *d, int ep, void *buf, uint32_t len)
{
    struct edev *e = (struct edev *)d->priv;
    int in = (ep & 0x80) != 0;
    volatile uint32_t *q = (volatile uint32_t *)(e->bpage + BOFF_QH(in));
    volatile uint32_t *t = (volatile uint32_t *)(e->bpage + BOFF_TD);
    uint32_t i, tok, k;

    if (!e->bphys || len > USB_BULK_MAX || e->dead) return -1;
    if (!in)
        for (k = 0; k < len; k++) e->bbuf[k] = ((const uint8_t *)buf)[k];

    t[0] = LP_T;
    t[1] = LP_T;
    for (k = 0; k < 5; k++)
        t[3 + k] = (uint32_t)e->bbuf_phys + k * PAGE_SIZE;
    __asm__ volatile ("" ::: "memory");
    t[2] = TOK_ACTIVE | (in ? TOK_PID_IN : TOK_PID_OUT) | TOK_CERR3 |
           (len << 16);
    __asm__ volatile ("mfence" ::: "memory");
    q[4] = (uint32_t)(e->bphys + BOFF_TD);

    /* Ten seconds: a stick that has to erase a block before it writes
       one is allowed to be slow, and one that never answers is dead. */
    for (i = 0; i < 10000000; i += 10) {
        tok = t[2];
        if (!(tok & TOK_ACTIVE)) break;
        udelay(10);
    }
    tok = t[2];
    if (tok & TOK_ACTIVE) {
        kprintf("usb: EHCI address %d bulk %s never finished, device "
                "stopped\n", d->address, in ? "in" : "out");
        e->dead = 1;
        return -1;
    }
    if (tok & TOK_ERRMASK) {
        /* Halted with no other error bit is a STALL: the device said
           no, and the transaction itself was fine. */
        if ((tok & TOK_ERRMASK) == TOK_HALTED) return USB_STALL;
        kprintf("usb: EHCI bulk %s failed, token 0x%08x\n",
                in ? "in" : "out", tok);
        return -1;
    }
    k = len - ((tok >> 16) & 0x7FFF);
    if (in)
        for (i = 0; i < k; i++) ((uint8_t *)buf)[i] = e->bbuf[i];
    return (int)k;
}

/* After the device's halt is cleared: the overlay idle, not halted, and
   its toggle back to DATA0, which is what CLEAR_FEATURE did to the
   device's side. A halted queue head is one the controller has stopped
   looking at, so this is the one moment its overlay may be written. */
static int e_bulk_reset(struct usb_dev *d, int ep)
{
    struct edev *e = (struct edev *)d->priv;
    volatile uint32_t *q;

    if (!e->bphys) return -1;
    q = (volatile uint32_t *)(e->bpage + BOFF_QH((ep & 0x80) != 0));
    q[4] = LP_T;
    q[5] = LP_T;
    __asm__ volatile ("mfence" ::: "memory");
    q[6] = 0;
    return 0;
}

static void e_detach(struct usb_dev *d)
{
    struct edev *e = (struct edev *)d->priv;

    if (!e) return;
    e->dead = 1;
    e->gone = 1;
}

static const struct usb_hc_ops g_ehci_ops = {
    e_attach, e_set_mps0, e_control, e_make_hub, e_interrupt_in,
    e_bulk_open, e_bulk, e_bulk_reset, e_detach,
};

/* ------------------------------------------------------------------ */

/*
 * A root port: a low-speed device is recognised BEFORE the reset by the
 * line state, and a full-speed one AFTER it by the port not enabling -
 * and both belong to a companion controller, which this driver hands
 * them to if there is one and names if there is not. On the machine this
 * is for there is not, and nothing but the rate-matching hub is on a
 * root port.
 */
static void port_probe(struct echc *c, int n)
{
    uint32_t v = rd(c, OP_PORTSC(n));
    struct usb_place at;

    if (!(v & PORT_CCS)) return;

    if (PORT_LS(v) == 1) {
        if (c->ncc) wr(c, OP_PORTSC(n), (v & ~PORT_RW1C) | PORT_OWNER);
        kprintf("usb: EHCI port %d is a low-speed device, %s\n", n,
                c->ncc ? "handed to its companion" : "and has no companion");
        return;
    }

    wr(c, OP_PORTSC(n), (v & ~(PORT_RW1C | PORT_PED)) | PORT_PR);
    udelay(50000);                          /* TDRSTR, 50ms at a root port */
    v = rd(c, OP_PORTSC(n));
    wr(c, OP_PORTSC(n), v & ~(PORT_RW1C | PORT_PR));
    wait_op(c, OP_PORTSC(n), PORT_PR, 0, 2000);
    udelay(20000);

    v = rd(c, OP_PORTSC(n));
    if (!(v & PORT_PED)) {
        if (c->ncc) wr(c, OP_PORTSC(n), (v & ~PORT_RW1C) | PORT_OWNER);
        kprintf("usb: EHCI port %d is a full-speed device, %s\n", n,
                c->ncc ? "handed to its companion" : "and has no companion");
        return;
    }

    at.root_port = n;
    at.route     = 0;
    at.depth     = 0;
    at.speed     = USB_SPEED_HS;
    at.tt_hub    = 0;
    at.tt_port   = 0;
    usb_enumerate(c, &g_ehci_ops, &at);
}

/*
 * The BIOS handoff, which on EHCI lives in PCI configuration space at
 * the offset HCCPARAMS names - the firmware's SMI handler drives this
 * controller to fake a PS/2 keyboard until it is asked to let go.
 */
static void bios_handoff(struct pci_dev *dev, uint32_t hccparams)
{
    uint8_t off = (uint8_t)((hccparams >> 8) & 0xFF);
    uint32_t i, v;

    if (off < 0x40) return;
    v = pci_read32(dev, off);
    if ((v & 0xFF) != 1) return;

    pci_write32(dev, off, v | (1u << 24));
    for (i = 0; i < 1000000; i += 100) {
        if (!(pci_read32(dev, off) & (1u << 16))) break;
        udelay(100);
    }
    if (pci_read32(dev, off) & (1u << 16))
        kprintf("usb: firmware did not release the EHCI controller\n");
    pci_write32(dev, (uint8_t)(off + 4), 0xE0000000u);  /* SMIs off */
}

static void controller(struct pci_dev *dev)
{
    struct echc *c;
    volatile uint8_t *cap;
    uint32_t hcs, hcc, i;
    void *v;
    int n;

    if (g_nhc >= MAX_HC) return;
    cap = (!dev->bar[0] || dev->bar_is_io[0]) ? 0
        : (volatile uint8_t *)vm_mmio(dev->bar[0], 0x1000);
    if (!cap) {
        kprintf("usb: EHCI controller has no usable BAR\n");
        return;
    }
    pci_enable(dev);

    c = &g_hc[g_nhc];
    c->op = cap + (*(volatile uint32_t *)cap & 0xFF);
    hcs = *(volatile uint32_t *)(cap + CAP_HCSPARAMS);
    hcc = *(volatile uint32_t *)(cap + CAP_HCCPARAMS);
    c->nports = (int)(hcs & 0xF);
    c->ncc    = (int)((hcs >> 12) & 0xF);
    c->next_address = 1;

    bios_handoff(dev, hcc);

    wr(c, OP_USBCMD, rd(c, OP_USBCMD) & ~CMD_RS);
    if (wait_op(c, OP_USBSTS, STS_HALTED, STS_HALTED, 100000) < 0) {
        kprintf("usb: EHCI controller would not halt\n");
        return;
    }
    wr(c, OP_USBCMD, CMD_HCRESET);
    if (wait_op(c, OP_USBCMD, CMD_HCRESET, 0, 1000000) < 0) {
        kprintf("usb: EHCI controller would not reset\n");
        return;
    }

    /* The asynchronous ring's head, pointing at itself, and the periodic
       chain's head, which every frame points at. Both are idle queue
       heads that are never given work; they are where others are
       linked in. */
    c->async_head_phys = page(&v);
    c->async_head = (volatile uint32_t *)v;
    c->intr_head_phys = page(&v);
    c->intr_head = (volatile uint32_t *)v;
    c->frames_phys = page(&v);
    c->frames = (uint32_t *)v;
    if (!c->async_head_phys || !c->intr_head_phys || !c->frames_phys) return;

    c->async_head[0] = (uint32_t)c->async_head_phys | LP_QH;
    c->async_head[1] = 1u << 15;            /* head of reclamation list */
    c->async_head[4] = LP_T;
    c->async_head[5] = LP_T;
    c->async_head[6] = TOK_HALTED;
    c->intr_head[0] = LP_T;
    c->intr_head[4] = LP_T;
    c->intr_head[5] = LP_T;
    c->intr_head[6] = TOK_HALTED;
    for (i = 0; i < 1024; i++)
        c->frames[i] = (uint32_t)c->intr_head_phys | LP_QH;

    wr(c, OP_CTRLDSSEG, 0);
    wr(c, OP_USBINTR, 0);                   /* polled */
    wr(c, OP_PERIODIC, (uint32_t)c->frames_phys);
    wr(c, OP_ASYNC, (uint32_t)c->async_head_phys);
    wr(c, OP_USBCMD, CMD_RS | CMD_PSE | CMD_ASE | CMD_ITC_1);
    if (wait_op(c, OP_USBSTS, STS_HALTED, 0, 100000) < 0 ||
        wait_op(c, OP_USBSTS, STS_ASS | STS_PSS, STS_ASS | STS_PSS,
                100000) < 0) {
        kprintf("usb: EHCI controller would not start its schedules\n");
        return;
    }

    /* Every port to this controller rather than a companion, then
       power, and time for a device to connect. */
    wr(c, OP_CONFIGFLAG, 1);
    if (hcs & (1u << 4))
        for (n = 1; n <= c->nports; n++) {
            uint32_t ps = rd(c, OP_PORTSC(n));
            if (!(ps & PORT_PP))
                wr(c, OP_PORTSC(n), (ps & ~PORT_RW1C) | PORT_PP);
        }
    udelay(100000);

    kprintf("usb: EHCI %04x:%04x, %d ports, %d companion controllers%s\n",
            dev->vendor, dev->device, c->nports, c->ncc,
            (hcc & 1) ? ", 64-bit structures" : "");
    g_nhc++;

    for (n = 1; n <= c->nports; n++) port_probe(c, n);
}

void ehci_init(void)
{
    int i, before = g_nedevs;

    for (i = 0; i < pci_count(); i++) {
        struct pci_dev *p = pci_at(i);
        if (p->class_code == PCI_CLASS_SERIAL && p->subclass == 0x03 &&
            p->prog_if == 0x20)
            controller(p);
    }
    if (g_nhc && g_nedevs == before) kprintf("usb: nothing on EHCI\n");
    g_ready = 1;
}

/*
 * From the timer: a finished interrupt descriptor is a report. It is
 * handed to usbhid.c and the descriptor re-armed. A transaction error
 * stops that device rather than retrying it for ever.
 */
void ehci_tick(void)
{
    int k;

    if (!g_ready) return;

    for (k = 0; k < g_nedevs; k++) {
        struct edev *e = &g_edevs[k];
        uint32_t tok;
        int got;

        if (!e->dev->hid || e->dead || !e->armed) continue;
        tok = dw(e, OFF_TD(3))[2];
        if (tok & TOK_ACTIVE) continue;

        if (tok & TOK_ERRMASK) {
            kprintf("usb: EHCI address %d transfer failed, token 0x%08x, "
                    "device stopped\n", e->dev->address, tok);
            e->dead = 1;
            continue;
        }
        got = e->mps - (int)((tok >> 16) & 0x7FFF);
        if (e->dev->hid == 1)
            usbhid_keyboard_report(e->page + OFF_REPORT, got);
        else
            usbhid_mouse_report(e->page + OFF_REPORT, got);
        intr_arm(e);
    }
}

/* A root port whose connection changed, as xhci_hotplug. */
void ehci_hotplug(void)
{
    int h, n;

    if (!g_ready) return;
    for (h = 0; h < g_nhc; h++) {
        struct echc *c = &g_hc[h];

        for (n = 1; n <= c->nports; n++) {
            uint32_t v = rd(c, OP_PORTSC(n));

            if (!(v & (1u << 1))) continue;         /* connect change */
            wr(c, OP_PORTSC(n), (v & ~PORT_RW1C) | (1u << 1));
            usb_gone(&g_ehci_ops, c, n);
            if (v & PORT_CCS) {
                udelay(100000);
                kprintf("usb: something plugged into EHCI port %d\n", n);
                port_probe(c, n);
            }
        }
    }
}
