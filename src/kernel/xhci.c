/*
 * xhci.c - a USB 3 host controller.
 *
 * Since 14.3b this is a CONTROLLER and nothing more: enumeration, hubs
 * and HID setup are usb.c's, asked through the five operations near the
 * middle of this file, because EHCI needed the same answers.
 *
 * Milestone 14.3, against the public xHCI 1.2 specification and chapter
 * 9 of USB 2.0. What it is for is 14.4: a desktop's keyboard is USB, and
 * the firmware's PS/2 emulation does not survive ExitBootServices.
 *
 * An xHCI controller is three rings in memory and some registers that
 * point at them. Software PRODUCES onto a command ring and onto one
 * transfer ring per endpoint, and rings a doorbell; the controller
 * produces onto an EVENT ring, and every answer - a command finished, a
 * transfer finished, a port changed - is a sixteen-byte TRB there. Who
 * owns a TRB is a cycle bit that flips each time a ring wraps, which is
 * the whole of the synchronisation: no locks, no head and tail registers
 * for the transfer side.
 *
 * **POLLED.** Enumeration happens once at boot, with interrupts still
 * off, and waits for each answer in turn; after that the timer drains
 * the event ring a hundred times a second, which is how the sound queues
 * already run and is a shorter interval than a boot keyboard's own
 * eight-to-ten milliseconds. No MSI, no interrupter of our own to arm.
 *
 * **HUBS, as of the milestone after 14.4**: USB 2 and 1.1 hubs to the
 * five tiers USB allows, by route string, with a high-speed hub's
 * transaction translator named for a slow device behind it. A USB 3
 * hub's SuperSpeed half is left alone - its USB 2 half is the one a
 * keyboard is on.
 *
 * **WHAT IS NOT HERE, EACH A DECISION.** Anything but HID boot keyboards
 * and mice: other
 * devices are addressed, named in the log and left alone. Hot plug: a
 * port is looked at once. Isochronous and bulk transfers. USB 1.1
 * controllers - OHCI and UHCI - which EHCI's companions would be and
 * which the machines this targets do not have. EHCI is ehci.c.
 */

#include "xhci.h"
#include "usb.h"
#include "usbhid.h"
#include "pci.h"
#include "mem.h"
#include "vm.h"
#include "io.h"
#include "serial.h"

/* Capability registers. */
#define CAP_LENGTH      0x00
#define CAP_HCSPARAMS1  0x04
#define CAP_HCSPARAMS2  0x08
#define CAP_HCCPARAMS1  0x10
#define CAP_DBOFF       0x14
#define CAP_RTSOFF      0x18

/* Operational registers, from base + CAPLENGTH. */
#define OP_USBCMD       0x00
#define OP_USBSTS       0x04
#define OP_CRCR         0x18
#define OP_DCBAAP       0x30
#define OP_CONFIG       0x38
#define OP_PORTSC(n)    (0x400 + 0x10 * ((n) - 1))

#define CMD_RS          (1u << 0)
#define CMD_HCRST       (1u << 1)
#define STS_HCH         (1u << 0)
#define STS_CNR         (1u << 11)

#define PORT_CCS        (1u << 0)
#define PORT_PED        (1u << 1)
#define PORT_PR         (1u << 4)
#define PORT_PP         (1u << 9)
#define PORT_SPEED(v)   (((v) >> 10) & 0xF)
#define PORT_CSC        (1u << 17)
#define PORT_PRC        (1u << 21)
#define PORT_WRC        (1u << 19)
#define PORT_WPR        (1u << 31)
/* Bits that clear when written as one, and PED, which DISABLES the port
   when written as one. A read-modify-write of PORTSC must write these
   as zero or it does something nobody asked for. */
#define PORT_RW1C       ((1u << 1) | (0x7Fu << 17))

/* Runtime registers, interrupter 0. */
#define RT_IMAN         0x20
#define RT_ERSTSZ       0x28
#define RT_ERSTBA       0x30
#define RT_ERDP         0x38

/* TRB types. */
#define TRB_NORMAL      1
#define TRB_SETUP       2
#define TRB_DATA        3
#define TRB_STATUS      4
#define TRB_LINK        6
#define TRB_ENABLE_SLOT 9
#define TRB_ADDRESS     11
#define TRB_CONFIG_EP   12
#define TRB_EVALUATE    13
#define TRB_DISABLE_SLOT 10
#define TRB_RESET_EP    14
#define TRB_SET_DEQ     16
#define TRB_EV_TRANSFER 32
#define TRB_EV_COMMAND  33
#define TRB_EV_PORT     34

#define TRB_TYPE(t)     (((t) >> 10) & 0x3F)
#define TRB_IOC         (1u << 5)
#define TRB_IDT         (1u << 6)
#define TRB_ISP         (1u << 2)
#define TRB_TC          (1u << 1)

#define CC_SUCCESS      1
#define CC_SHORT        13
#define CC_STALL        6

#define RING_TRBS       256         /* one page; the last is the link */
#define HID_INFLIGHT    4

struct trb {
    uint64_t param;
    uint32_t status;
    uint32_t control;
} __attribute__((packed));

struct ring {
    volatile struct trb *t;
    uint64_t phys;
    uint32_t enq;
    uint32_t cycle;
};

/* What this controller keeps per device, beside the core's usb_dev. */
struct xdev {
    struct usb_dev *dev;
    int      slot;
    struct ring ep0;
    uint8_t *out;   uint64_t out_phys;      /* device context */
    uint8_t *in;    uint64_t in_phys;       /* input context */
    uint8_t *buf;   uint64_t buf_phys;      /* control data, and reports */

    int      dci, mps;
    struct ring ep;
    uint64_t inflight[HID_INFLIGHT];        /* TRB addresses queued */
    int      dead;

    /* Bulk, for a stick: a ring per direction and a bounce buffer of
       USB_BULK_MAX bytes that crosses no 64K boundary, which a TRB's
       buffer may not. Index 1 is IN. */
    struct ring bring[2];
    int      bdci[2];
    uint8_t *bbuf;  uint64_t bbuf_phys;
    int      gone;                          /* detached; may be reused */
};

static volatile uint8_t *g_base, *g_op, *g_rt;
static volatile uint32_t *g_db;
static int      g_csz;                      /* context size, 32 or 64 */
static int      g_maxports, g_maxslots;

static uint64_t *g_dcbaa;
static struct ring g_cmd;
static volatile struct trb *g_ev;
static uint64_t g_ev_phys;
static uint32_t g_ev_deq, g_ev_cycle;

static uint8_t  g_usb3[256];                /* port is a USB 3 port */

static struct xdev g_xdevs[USB_MAX_DEVS];
static int      g_nxdevs;
static volatile int g_ready;

/* ------------------------------------------------------------------ */

static uint32_t rd(volatile uint8_t *b, uint32_t off)
{
    return *(volatile uint32_t *)(b + off);
}

static void wr(volatile uint8_t *b, uint32_t off, uint32_t v)
{
    *(volatile uint32_t *)(b + off) = v;
}

/* Low half first: a controller without 64-bit addressing ignores the
   high half, and one with it latches the pair on the high write. */
static void wr64(volatile uint8_t *b, uint32_t off, uint64_t v)
{
    wr(b, off, (uint32_t)v);
    wr(b, off + 4, (uint32_t)(v >> 32));
}

#define udelay usb_udelay

static int wait_op(uint32_t off, uint32_t mask, uint32_t want, uint32_t us)
{
    uint32_t i;
    for (i = 0; i < us; i += 10) {
        if ((rd(g_op, off) & mask) == want) return 0;
        udelay(10);
    }
    return (rd(g_op, off) & mask) == want ? 0 : -1;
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

/* ------------------------------------------------------------------ */

static int ring_init(struct ring *r)
{
    void *v;

    r->phys = page(&v);
    if (!r->phys) return -1;
    r->t = (volatile struct trb *)v;
    r->enq = 0;
    r->cycle = 1;
    r->t[RING_TRBS - 1].param   = r->phys;
    r->t[RING_TRBS - 1].control = (TRB_LINK << 10) | TRB_TC;
    return 0;
}

/*
 * Produce one TRB and say where it went. The cycle bit is written LAST
 * and separately, because it is what hands the TRB to the controller -
 * a TRB whose cycle bit lands before its parameter is one the
 * controller may read half written. Reaching the link hands that over
 * too, with the current cycle, and then flips ours.
 */
static uint64_t ring_push(struct ring *r, uint64_t param, uint32_t status,
                          uint32_t control)
{
    volatile struct trb *t = &r->t[r->enq];
    uint64_t at = r->phys + (uint64_t)r->enq * sizeof(struct trb);

    t->param  = param;
    t->status = status;
    __asm__ volatile ("" ::: "memory");
    t->control = (control & ~1u) | r->cycle;

    if (++r->enq == RING_TRBS - 1) {
        volatile struct trb *l = &r->t[RING_TRBS - 1];
        l->control = (TRB_LINK << 10) | TRB_TC | r->cycle;
        r->cycle ^= 1;
        r->enq = 0;
    }
    return at;
}

static void doorbell(int slot, uint32_t target)
{
    __asm__ volatile ("mfence" ::: "memory");
    g_db[slot] = target;
}

/* Consume one event if the controller has produced one. */
static int ev_next(struct trb *out)
{
    volatile struct trb *e = &g_ev[g_ev_deq];

    if ((e->control & 1) != g_ev_cycle) return 0;
    __asm__ volatile ("" ::: "memory");
    out->param   = e->param;
    out->status  = e->status;
    out->control = e->control;

    if (++g_ev_deq == RING_TRBS) { g_ev_deq = 0; g_ev_cycle ^= 1; }
    /* EHB is write-one-to-clear, and set here on purpose. */
    wr64(g_rt, RT_ERDP, (g_ev_phys + (uint64_t)g_ev_deq * 16) | (1u << 3));
    return 1;
}

/*
 * ONE EVENT RING, TWO READERS. The timer drains it for keyboard reports
 * a hundred times a second, and a synchronous wait - a command, a control
 * transfer, a bulk transfer to a stick - reads it for the one event it
 * is waiting for. Until bulk arrived every synchronous wait happened at
 * boot with interrupts off; a stick written to from the message loop
 * waits with them ON, and a tick that consumed its completion would
 * leave it waiting for ever.
 *
 * So `g_sync` is set BEFORE the TRB is produced - after would leave a
 * window in which the controller answers and the tick takes the answer -
 * and while it is set the tick stands aside and the wait hands every
 * event that is not its own to the same handler the tick would have.
 */
static volatile int g_sync;

static void hid_event(const struct trb *e);

/* The completion code of the event that finishes the TRB at `at`, or
   -1 if none came in time. */
static int wait_trb(uint64_t at, int type, struct trb *done, uint32_t us)
{
    uint32_t i;
    struct trb e;

    for (i = 0; i < us; i += 10) {
        while (ev_next(&e)) {
            if ((int)TRB_TYPE(e.control) == type && e.param == at) {
                if (done) *done = e;
                g_sync = 0;
                return (int)(e.status >> 24);
            }
            hid_event(&e);
        }
        udelay(10);
    }
    g_sync = 0;
    return -1;
}

static int wait_for_trb(uint64_t at, int type, struct trb *done,
                        const char *what)
{
    int cc = wait_trb(at, type, done, 2000000);

    if (cc == CC_SUCCESS || cc == CC_SHORT) return 0;
    if (cc < 0) kprintf("usb: %s was never answered\n", what);
    else        kprintf("usb: %s failed, completion code %d\n", what, cc);
    return -1;
}

static int command(uint32_t control, uint64_t param, struct trb *done,
                   const char *what)
{
    uint64_t at;

    g_sync = 1;
    at = ring_push(&g_cmd, param, 0, control);
    doorbell(0, 0);
    return wait_for_trb(at, TRB_EV_COMMAND, done, what);
}

/* ------------------------------------------------------------------ */

/* A context, by index: the input context has its control context in
   front, so index i there is i + 1 here. */
static uint32_t *in_ctx(struct xdev *x, int i)
{
    return (uint32_t *)(x->in + (size_t)g_csz * (size_t)(i + 1));
}

static uint32_t *out_ctx(struct xdev *x, int i)
{
    return (uint32_t *)(x->out + (size_t)g_csz * (size_t)i);
}

static void in_clear(struct xdev *x)
{
    uint32_t i;
    for (i = 0; i < PAGE_SIZE; i++) x->in[i] = 0;
}

/* The slot context as the controller has it, copied into the input
   context - which is how a command that changes part of it says that
   the rest stays. */
static uint32_t *in_slot_from_out(struct xdev *x)
{
    uint32_t *s = in_ctx(x, 0);
    int k;
    for (k = 0; k < 4; k++) s[k] = out_ctx(x, 0)[k];
    return s;
}

/*
 * The five operations the core asks of a controller.
 *
 * ATTACH: a slot, and Address Device - which on xHCI also SENDS the
 * SET_ADDRESS, so there is no address-zero phase for the core to see.
 * Where the device is goes into the slot context: the route string, the
 * root port, and for a slow device behind a high-speed hub the slot and
 * port of that hub's translator.
 */
static int x_attach(struct usb_dev *d, int mps0)
{
    struct xdev *x;
    struct trb done;
    void *v;
    uint32_t *s, *e;
    const struct usb_place *at = &d->at;

    {
        int k, b;

        for (x = 0, k = 0; k < g_nxdevs; k++)
            if (g_xdevs[k].gone) { x = &g_xdevs[k]; break; }
        if (!x && g_nxdevs >= USB_MAX_DEVS) return -1;
        if (!x) x = &g_xdevs[g_nxdevs++];
        /* A reused entry starts again from nothing: its old pages were
           the controller's, and are left to it rather than reclaimed. */
        for (b = 0; b < (int)sizeof *x; b++) ((uint8_t *)x)[b] = 0;
    }
    x->dev = d;
    d->priv = x;

    if (ring_init(&x->ep0) < 0) return -1;
    x->out_phys = page(&v); x->out = (uint8_t *)v;
    x->in_phys  = page(&v); x->in  = (uint8_t *)v;
    x->buf_phys = page(&v); x->buf = (uint8_t *)v;
    if (!x->out_phys || !x->in_phys || !x->buf_phys) return -1;
    d->data = x->buf;

    if (command(TRB_ENABLE_SLOT << 10, 0, &done, "enable slot") < 0) return -1;
    x->slot = (int)(done.control >> 24);
    if (x->slot <= 0 || x->slot > g_maxslots) return -1;
    g_dcbaa[x->slot] = x->out_phys;
    d->address = x->slot;

    in_clear(x);
    in_ctx(x, -1)[1] = 0x3;                         /* add slot and EP0 */
    s = in_ctx(x, 0);
    s[0] = (at->route & 0xFFFFFu) | ((uint32_t)at->speed << 20) | (1u << 27);
    s[1] = (uint32_t)at->root_port << 16;
    if (at->tt_hub)
        s[2] = (uint32_t)((struct xdev *)at->tt_hub->priv)->slot |
               ((uint32_t)at->tt_port << 8);
    e = in_ctx(x, 1);
    e[1] = (3u << 1) | (4u << 3) | ((uint32_t)mps0 << 16);
    e[2] = (uint32_t)x->ep0.phys | 1;
    e[3] = (uint32_t)(x->ep0.phys >> 32);
    e[4] = 8;
    return command((TRB_ADDRESS << 10) | ((uint32_t)x->slot << 24),
                   x->in_phys, 0, "address device");
}

static int x_set_mps0(struct usb_dev *d, int mps0)
{
    struct xdev *x = (struct xdev *)d->priv;
    uint32_t *e;

    in_clear(x);
    in_ctx(x, -1)[1] = 0x2;
    e = in_ctx(x, 1);
    e[1] = (3u << 1) | (4u << 3) | ((uint32_t)mps0 << 16);
    return command((TRB_EVALUATE << 10) | ((uint32_t)x->slot << 24),
                   x->in_phys, 0, "evaluate context");
}

/*
 * A control transfer on endpoint 0: a setup stage carrying the eight
 * request bytes in the TRB itself, a data stage if there is data, and a
 * status stage in the opposite direction to the data. Only the status
 * stage asks for an event, so there is exactly one to wait for.
 */
static int x_control(struct usb_dev *d, uint8_t rt, uint8_t req,
                     uint16_t val, uint16_t idx, uint16_t len,
                     const char *what)
{
    struct xdev *x = (struct xdev *)d->priv;
    uint64_t setup = (uint64_t)rt | ((uint64_t)req << 8) |
                     ((uint64_t)val << 16) | ((uint64_t)idx << 32) |
                     ((uint64_t)len << 48);
    int in = (rt & 0x80) != 0;
    uint32_t trt = len ? (in ? 3u : 2u) : 0u;
    uint64_t at;

    g_sync = 1;
    ring_push(&x->ep0, setup, 8, (TRB_SETUP << 10) | TRB_IDT | (trt << 16));
    if (len)
        ring_push(&x->ep0, x->buf_phys, len,
                  (TRB_DATA << 10) | (in ? (1u << 16) : 0));
    at = ring_push(&x->ep0, 0, 0, (TRB_STATUS << 10) | TRB_IOC |
                                  ((len && in) ? 0 : (1u << 16)));
    doorbell(x->slot, 1);
    return wait_for_trb(at, TRB_EV_TRANSFER, 0, what);
}

/*
 * The slot becomes a hub through Configure Endpoint, the one command
 * that may change the slot context's Hub bit, its port count and the TT
 * think time - a controller routing to what is behind it reads them.
 * Multi-TT is left off: a multi-TT hub runs single-TT in its default
 * alternate setting, which is the one this driver selects.
 */
static int x_make_hub(struct usb_dev *d, int nports, int ttt)
{
    struct xdev *x = (struct xdev *)d->priv;
    uint32_t *s;

    in_clear(x);
    in_ctx(x, -1)[1] = 1;
    s = in_slot_from_out(x);
    /* NOT CHECKED BY ANYTHING HERE: QEMU routes by the route string and
       never reads this bit, so leaving it out passes every test - which
       was measured. A real controller reads it. */
    s[0] |= 1u << 26;
    s[1] = (s[1] & 0x00FFFFFFu) | ((uint32_t)nports << 24);
    if (d->at.speed == USB_SPEED_HS)
        s[2] = (s[2] & ~(3u << 16)) | ((uint32_t)ttt << 16);
    return command((TRB_CONFIG_EP << 10) | ((uint32_t)x->slot << 24),
                   x->in_phys, 0, "configure hub");
}

/* A FS/LS bInterval is in milliseconds; xHCI wants an exponent of
   125-microsecond frames. HS and SS already give an exponent plus one. */
static int interval_for(int speed, int b)
{
    int x = 0, f;

    if (speed == USB_SPEED_HS || speed >= USB_SPEED_SS) {
        if (b < 1) b = 1;
        if (b > 16) b = 16;
        return b - 1;
    }
    if (b < 1) b = 1;
    for (f = b * 8; f > 1; f >>= 1) x++;
    if (x < 3) x = 3;
    if (x > 10) x = 10;
    return x;
}

static void hid_queue(struct xdev *x, int i)
{
    x->inflight[i] = ring_push(&x->ep, x->buf_phys + 512 + (uint64_t)i * 64,
                               (uint32_t)x->mps,
                               (TRB_NORMAL << 10) | TRB_IOC | TRB_ISP);
}

static int x_interrupt_in(struct usb_dev *d, int ep, int mps, int ival)
{
    struct xdev *x = (struct xdev *)d->priv;
    uint32_t *s, *e;
    int k;

    x->dci = ep * 2 + 1;
    x->mps = mps;
    if (ring_init(&x->ep) < 0) return -1;

    in_clear(x);
    in_ctx(x, -1)[1] = 1u | (1u << x->dci);
    s = in_slot_from_out(x);
    s[0] = (s[0] & ~(0x1Fu << 27)) | ((uint32_t)x->dci << 27);
    e = in_ctx(x, x->dci);
    e[0] = (uint32_t)interval_for(d->at.speed, ival) << 16;
    e[1] = (3u << 1) | (7u << 3) | ((uint32_t)mps << 16);
    e[2] = (uint32_t)x->ep.phys | 1;
    e[3] = (uint32_t)(x->ep.phys >> 32);
    e[4] = (uint32_t)mps | ((uint32_t)mps << 16);
    if (command((TRB_CONFIG_EP << 10) | ((uint32_t)x->slot << 24),
                x->in_phys, 0, "configure endpoint") < 0)
        return -1;

    for (k = 0; k < HID_INFLIGHT; k++) hid_queue(x, k);
    doorbell(x->slot, (uint32_t)x->dci);
    return 0;
}

/*
 * BULK: an endpoint context per direction, added by Configure Endpoint
 * the way the interrupt one is, and a ring of Normal TRBs - one at a
 * time, because the caller waits for each. The controller keeps the
 * data toggle, which is one thing xHCI does that EHCI leaves to the
 * queue head.
 */
static int x_bulk_open(struct usb_dev *d, int ep, int mps)
{
    struct xdev *x = (struct xdev *)d->priv;
    int in = (ep & 0x80) != 0;
    int dci = (ep & 0x0F) * 2 + in;
    uint32_t *s, *e, entries;

    if (!x->bbuf_phys) {
        uint64_t p = 0;
        int tries;
        uint32_t k;

        /* A TRB's buffer may not cross a 64K boundary, and a run of
           four frames sometimes does; a second run is cheaper than
           splitting every transfer. */
        for (tries = 0; tries < 4; tries++) {
            p = phys_alloc(USB_BULK_MAX / PAGE_SIZE, MEM_4GB);
            if (!p || ((p & 0xFFFF) + USB_BULK_MAX) <= 0x10000) break;
        }
        if (!p || ((p & 0xFFFF) + USB_BULK_MAX) > 0x10000) return -1;
        x->bbuf_phys = p;
        x->bbuf = (uint8_t *)phys_to_virt(p);
        for (k = 0; k < USB_BULK_MAX; k++) x->bbuf[k] = 0;
    }
    if (ring_init(&x->bring[in]) < 0) return -1;
    x->bdci[in] = dci;

    in_clear(x);
    in_ctx(x, -1)[1] = 1u | (1u << dci);
    s = in_slot_from_out(x);
    entries = (s[0] >> 27) & 0x1F;
    if ((uint32_t)dci > entries) entries = (uint32_t)dci;
    s[0] = (s[0] & ~(0x1Fu << 27)) | (entries << 27);
    e = in_ctx(x, dci);
    e[1] = (3u << 1) | ((in ? 6u : 2u) << 3) | ((uint32_t)mps << 16);
    e[2] = (uint32_t)x->bring[in].phys | 1;
    e[3] = (uint32_t)(x->bring[in].phys >> 32);
    e[4] = 1024;                            /* average TRB length */
    return command((TRB_CONFIG_EP << 10) | ((uint32_t)x->slot << 24),
                   x->in_phys, 0, "configure bulk endpoint");
}

static int x_bulk(struct usb_dev *d, int ep, void *buf, uint32_t len)
{
    struct xdev *x = (struct xdev *)d->priv;
    int in = (ep & 0x80) != 0;
    struct trb done;
    uint64_t at;
    uint32_t k, got;
    int cc;

    if (!x->bbuf_phys || !x->bdci[in] || len > USB_BULK_MAX || x->dead)
        return -1;
    if (!in)
        for (k = 0; k < len; k++) x->bbuf[k] = ((const uint8_t *)buf)[k];

    g_sync = 1;
    at = ring_push(&x->bring[in], x->bbuf_phys, len,
                   (TRB_NORMAL << 10) | TRB_IOC | TRB_ISP);
    doorbell(x->slot, (uint32_t)x->bdci[in]);
    cc = wait_trb(at, TRB_EV_TRANSFER, &done, 10000000);

    if (cc == CC_STALL) return USB_STALL;
    if (cc != CC_SUCCESS && cc != CC_SHORT) {
        kprintf("usb: slot %d bulk %s %s\n", x->slot, in ? "in" : "out",
                cc < 0 ? "never finished" : "failed");
        if (cc < 0) x->dead = 1;
        return -1;
    }
    got = len - (done.status & 0xFFFFFF);
    if (in)
        for (k = 0; k < got; k++) ((uint8_t *)buf)[k] = x->bbuf[k];
    return (int)got;
}

/* A stalled endpoint is HALTED on the controller too: Reset Endpoint
   brings it back, and Set TR Dequeue Pointer moves it past the TRB that
   stalled - to where the next one will be produced. */
static int x_bulk_reset(struct usb_dev *d, int ep)
{
    struct xdev *x = (struct xdev *)d->priv;
    int in = (ep & 0x80) != 0;
    struct ring *r = &x->bring[in];
    uint32_t sd = ((uint32_t)x->slot << 24) | ((uint32_t)x->bdci[in] << 16);

    if (!x->bdci[in]) return -1;
    if (command((TRB_RESET_EP << 10) | sd, 0, 0, "reset endpoint") < 0)
        return -1;
    return command((TRB_SET_DEQ << 10) | sd,
                   (r->phys + (uint64_t)r->enq * sizeof(struct trb)) |
                   r->cycle, 0, "set dequeue pointer");
}

/* Unplugged: the controller's slot is given back, so that the next
   device can have one. */
static void x_detach(struct usb_dev *d)
{
    struct xdev *x = (struct xdev *)d->priv;

    if (!x) return;
    x->dead = 1;
    if (x->slot > 0) {
        command((TRB_DISABLE_SLOT << 10) | ((uint32_t)x->slot << 24), 0, 0,
                "disable slot");
        g_dcbaa[x->slot] = 0;
    }
    x->slot = 0;
    x->gone = 1;
}

static const struct usb_hc_ops g_xhci_ops = {
    x_attach, x_set_mps0, x_control, x_make_hub, x_interrupt_in,
    x_bulk_open, x_bulk, x_bulk_reset, x_detach,
};

/*
 * A USB 2 port is enabled by a RESET; a USB 3 port enables itself once
 * the link trains, and a reset is only needed if it did not. Which a
 * port is comes from the Supported Protocol capability, not from the
 * port - the same connector is two ports, one of each.
 */
static int port_reset(int n)
{
    uint32_t v = rd(g_op, OP_PORTSC(n));
    uint32_t i;

    if (g_usb3[n] && (v & PORT_PED)) return 0;

    wr(g_op, OP_PORTSC(n), (v & ~PORT_RW1C) |
                           (g_usb3[n] ? PORT_WPR : PORT_PR));
    for (i = 0; i < 500000; i += 100) {
        v = rd(g_op, OP_PORTSC(n));
        if (v & (PORT_PRC | PORT_WRC)) break;
        udelay(100);
    }
    wr(g_op, OP_PORTSC(n), (v & ~PORT_RW1C) | PORT_PRC | PORT_WRC | PORT_CSC);
    udelay(20000);                  /* USB 2.0 TRSTRCY, 10ms, and margin */

    v = rd(g_op, OP_PORTSC(n));
    return (v & PORT_PED) ? 0 : -1;
}

/* A device on a ROOT port: the port is reset by the controller, and the
   tree starts here. */
static void device_probe(int port)
{
    struct usb_place at;

    if (port_reset(port) < 0) {
        kprintf("usb: port %d would not enable\n", port);
        return;
    }
    at.root_port = port;
    at.route     = 0;
    at.depth     = 0;
    at.speed     = (int)PORT_SPEED(rd(g_op, OP_PORTSC(port)));
    at.tt_hub    = 0;
    at.tt_port   = 0;
    usb_enumerate(0, &g_xhci_ops, &at);
}

/* ------------------------------------------------------------------ */

/*
 * The extended capabilities: the BIOS handoff, and which ports are
 * which USB. The handoff matters on real hardware, where the firmware's
 * SMI handler is driving the same controller to fake a PS/2 keyboard -
 * until it is asked to let go, two drivers own one ring.
 */
static void ext_caps(uint32_t hcc1)
{
    uint32_t off = (hcc1 >> 16) * 4;
    int guard = 0;

    while (off && guard++ < 64) {
        uint32_t c = rd(g_base, off);
        uint32_t id = c & 0xFF;

        if (id == 1) {
            uint32_t i;
            wr(g_base, off, c | (1u << 24));
            for (i = 0; i < 1000000; i += 100) {
                if (!(rd(g_base, off) & (1u << 16))) break;
                udelay(100);
            }
            if (rd(g_base, off) & (1u << 16))
                kprintf("usb: firmware did not release the controller\n");
            /* SMI enables off, status written back to clear. */
            wr(g_base, off + 4,
               (rd(g_base, off + 4) & ~0x0000E011u) | 0xE0000000u);
        } else if (id == 2) {
            uint32_t major = c >> 24;
            uint32_t ports = rd(g_base, off + 8);
            uint32_t first = ports & 0xFF, count = (ports >> 8) & 0xFF, p;
            for (p = first; p < first + count && p < 256; p++)
                g_usb3[p] = major >= 3;
        }

        if (!((c >> 8) & 0xFF)) break;
        off += ((c >> 8) & 0xFF) * 4;
    }
}

/*
 * Intel's 7, 8 and 9 series PCH share their USB 2 ports between EHCI
 * and xHCI, and route them to EHCI until told otherwise - so on exactly
 * the machines this targets, a keyboard plugged into a black port is on
 * a controller this file does not drive. The two mask registers say
 * which ports may be switched; writing them to the routing registers
 * switches all of those. From the PCH datasheets.
 */
static void intel_route(struct pci_dev *dev)
{
    static const uint16_t ids[] = { 0x1E31, 0x8C31, 0x9C31, 0x8CB1, 0x9CB1 };
    unsigned i;

    if (dev->vendor != 0x8086) return;
    for (i = 0; i < sizeof ids / sizeof ids[0]; i++)
        if (dev->device == ids[i]) break;
    if (i == sizeof ids / sizeof ids[0]) return;

    pci_write32(dev, 0xD8, pci_read32(dev, 0xDC));
    pci_write32(dev, 0xD0, pci_read32(dev, 0xD4));
    kprintf("usb: Intel PCH ports routed to xHCI\n");
}

void xhci_init(void)
{
    struct pci_dev *dev = 0;
    uint32_t hcs1, hcs2, hcc1, nsp, i;
    void *v;
    uint64_t dcbaa_phys, erst_phys;
    uint64_t *erst;
    int n;

    for (n = 0; n < pci_count(); n++) {
        struct pci_dev *p = pci_at(n);
        if (p->class_code == PCI_CLASS_SERIAL && p->subclass == 0x03 &&
            p->prog_if == 0x30) { dev = p; break; }
    }
    if (!dev) { kprintf("usb: no xHCI controller\n"); return; }
    g_base = (!dev->bar[0] || dev->bar_is_io[0]) ? 0
           : (volatile uint8_t *)vm_mmio(dev->bar[0], 0x10000);
    if (!g_base) {
        kprintf("usb: xHCI controller has no usable BAR\n");
        return;
    }

    pci_enable(dev);
    intel_route(dev);

    g_op   = g_base + (rd(g_base, CAP_LENGTH) & 0xFF);
    g_rt   = g_base + (rd(g_base, CAP_RTSOFF) & ~0x1Fu);
    g_db   = (volatile uint32_t *)(g_base + (rd(g_base, CAP_DBOFF) & ~3u));

    hcs1 = rd(g_base, CAP_HCSPARAMS1);
    hcs2 = rd(g_base, CAP_HCSPARAMS2);
    hcc1 = rd(g_base, CAP_HCCPARAMS1);
    g_maxslots = (int)(hcs1 & 0xFF);
    g_maxports = (int)(hcs1 >> 24);
    g_csz      = (hcc1 & (1u << 2)) ? 64 : 32;
    if (g_maxslots > 32) g_maxslots = 32;

    ext_caps(hcc1);

    /* Stop, then reset. Firmware may have left it running. */
    wr(g_op, OP_USBCMD, rd(g_op, OP_USBCMD) & ~CMD_RS);
    if (wait_op(OP_USBSTS, STS_HCH, STS_HCH, 100000) < 0) {
        kprintf("usb: controller would not halt\n");
        return;
    }
    wr(g_op, OP_USBCMD, CMD_HCRST);
    if (wait_op(OP_USBCMD, CMD_HCRST, 0, 1000000) < 0 ||
        wait_op(OP_USBSTS, STS_CNR, 0, 1000000) < 0) {
        kprintf("usb: controller would not reset\n");
        return;
    }

    wr(g_op, OP_CONFIG, (uint32_t)g_maxslots);

    dcbaa_phys = page(&v);
    if (!dcbaa_phys) return;
    g_dcbaa = (uint64_t *)v;

    /* Scratchpad buffers, which the controller may require and which
       are memory it uses for itself and we never look at. */
    nsp = ((hcs2 >> 27) & 0x1F) | (((hcs2 >> 21) & 0x1F) << 5);
    if (nsp) {
        uint64_t *arr;
        uint64_t arr_phys = page(&v);
        if (!arr_phys || nsp > PAGE_SIZE / 8) return;
        arr = (uint64_t *)v;
        for (i = 0; i < nsp; i++) {
            uint64_t p = phys_alloc(1, MEM_4GB);
            if (!p) return;
            arr[i] = p;
        }
        g_dcbaa[0] = arr_phys;
    }
    wr64(g_op, OP_DCBAAP, dcbaa_phys);

    if (ring_init(&g_cmd) < 0) return;
    wr64(g_op, OP_CRCR, g_cmd.phys | 1);

    g_ev_phys = page(&v);
    if (!g_ev_phys) return;
    g_ev = (volatile struct trb *)v;
    g_ev_deq = 0;
    g_ev_cycle = 1;
    erst_phys = page(&v);
    if (!erst_phys) return;
    erst = (uint64_t *)v;
    erst[0] = g_ev_phys;
    erst[1] = RING_TRBS;
    wr(g_rt, RT_ERSTSZ, 1);
    wr64(g_rt, RT_ERDP, g_ev_phys);
    wr64(g_rt, RT_ERSTBA, erst_phys);
    wr(g_rt, RT_IMAN, 1);           /* pending cleared, interrupts off */

    wr(g_op, OP_USBCMD, CMD_RS);
    if (wait_op(OP_USBSTS, STS_HCH, 0, 100000) < 0) {
        kprintf("usb: controller would not start\n");
        return;
    }

    kprintf("usb: xHCI %04x:%04x version %x, %d ports, %d slots, %d-byte "
            "contexts, %u scratchpads\n", dev->vendor, dev->device,
            rd(g_base, CAP_LENGTH) >> 16, g_maxports, g_maxslots, g_csz,
            nsp);

    /* Port power, where software controls it, and time for a device to
       connect: USB 2.0 gives a hub 100ms after power-good. */
    for (n = 1; n <= g_maxports; n++) {
        uint32_t ps = rd(g_op, OP_PORTSC(n));
        if (!(ps & PORT_PP))
            wr(g_op, OP_PORTSC(n), (ps & ~PORT_RW1C) | PORT_PP);
    }
    udelay(100000);

    for (n = 1; n <= g_maxports; n++)
        if (rd(g_op, OP_PORTSC(n)) & PORT_CCS) device_probe(n);

    if (!g_nxdevs) kprintf("usb: nothing attached\n");
    g_ready = 1;
}

/* One event the timer, or a synchronous wait standing in for it, has to
   do something with: a finished keyboard or mouse report, handed to
   usbhid.c and its TRB put straight back on the ring. A transfer that
   fails stops that device rather than retrying it for ever. */
static void hid_event(const struct trb *ev)
{
    int slot = (int)(ev->control >> 24);
    int epid = (int)((ev->control >> 16) & 0x1F);
    uint32_t cc = ev->status >> 24;
    struct xdev *x = 0;
    int k;

    if (TRB_TYPE(ev->control) != TRB_EV_TRANSFER) return;
    for (k = 0; k < g_nxdevs; k++)
        if (g_xdevs[k].slot == slot && g_xdevs[k].dci == epid &&
            g_xdevs[k].dev->hid && !g_xdevs[k].dead) {
            x = &g_xdevs[k];
            break;
        }
    if (!x) return;

    for (k = 0; k < HID_INFLIGHT; k++)
        if (x->inflight[k] == ev->param) break;
    if (k == HID_INFLIGHT) return;

    if (cc != CC_SUCCESS && cc != CC_SHORT) {
        kprintf("usb: slot %d transfer failed, code %u, device "
                "stopped\n", slot, cc);
        x->dead = 1;
        return;
    }

    {
        int got = x->mps - (int)(ev->status & 0xFFFFFF);
        const uint8_t *r = x->buf + 512 + k * 64;
        if (x->dev->hid == 1) usbhid_keyboard_report(r, got);
        else                  usbhid_mouse_report(r, got);
    }
    hid_queue(x, k);
    doorbell(x->slot, (uint32_t)x->dci);
}

/*
 * From the timer, a hundred times a second - unless a synchronous wait
 * owns the ring just now, in which case that wait is handing the events
 * on itself.
 */
void xhci_tick(void)
{
    struct trb e;

    if (!g_ready || g_sync) return;
    while (ev_next(&e)) hid_event(&e);
}

/* A root port whose connection changed: what was there is gone, and
   what is there now is found as at boot. From the message loop. */
void xhci_hotplug(void)
{
    int n;

    if (!g_ready) return;
    for (n = 1; n <= g_maxports; n++) {
        uint32_t v = rd(g_op, OP_PORTSC(n));

        if (!(v & PORT_CSC)) continue;
        wr(g_op, OP_PORTSC(n), (v & ~PORT_RW1C) | PORT_CSC);
        usb_gone(&g_xhci_ops, 0, n);
        if (v & PORT_CCS) {
            udelay(100000);         /* USB 2.0 TATTDB, debounce */
            if (rd(g_op, OP_PORTSC(n)) & PORT_CCS) {
                kprintf("usb: something plugged into port %d\n", n);
                device_probe(n);
            }
        }
    }
}

/*
 * NOT HERE, AND WORTH KNOWING BEFORE A MACHINE IS CHOSEN: Intel's
 * 6-series PCH - Sandy Bridge, the floor of the target range - has NO
 * xHCI. Its USB is EHCI, with a rate-matching hub on each controller,
 * so a keyboard on such a machine needs an EHCI driver AND hub support -
 * which are ehci.c and usb.c, as of 14.3b. The 7 series added xHCI.
 */
