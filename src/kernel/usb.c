/*
 * usb.c - the USB core: enumeration, hubs and boot keyboards and mice,
 * over whichever host controller reaches them.
 *
 * Moved here out of xhci.c in 14.3b, when EHCI needed the same answers.
 * Everything below is chapter 9 and chapter 11 of USB 2.0 and the HID
 * class's boot protocol; nothing in it knows what a TRB or a queue head
 * is. A controller driver supplies `struct usb_hc_ops` and calls
 * usb_enumerate for each root port with something on it.
 */

#include "usb.h"
#include "usbhid.h"
#include "usbmsd.h"
#include "xhci.h"
#include "ehci.h"
#include "io.h"
#include "serial.h"
#include "timer.h"

static struct usb_dev g_devs[USB_MAX_DEVS];
static int            g_ndevs;

void usb_udelay(uint32_t us)
{
    while (us--) outb(0x80, 0);
}

void usb_place_name(const struct usb_place *at, char *out)
{
    int i, n = 0, v = at->root_port;

    if (v >= 10) out[n++] = (char)('0' + v / 10);
    out[n++] = (char)('0' + v % 10);
    for (i = 0; i < at->depth; i++) {
        v = (int)((at->route >> (4 * i)) & 0xF);
        out[n++] = '.';
        if (v >= 10) out[n++] = (char)('0' + v / 10);
        out[n++] = (char)('0' + v % 10);
    }
    out[n] = 0;
}

static int mps0_for(int speed)
{
    switch (speed) {
    case USB_SPEED_LS: return 8;
    case USB_SPEED_FS: return 8;    /* until the descriptor says */
    case USB_SPEED_HS: return 64;
    default:           return 512;
    }
}

/*
 * Find a boot keyboard or mouse in a configuration descriptor, and its
 * interrupt IN endpoint. The first one wins; a composite keyboard with
 * a media-key interface beside it is still a keyboard.
 */
static int find_hid(const uint8_t *c, int len, int *iface, int *proto,
                    int *ep, int *mps, int *ival)
{
    int i = 0, cur = -1, curproto = 0;

    while (i + 2 <= len && c[i] >= 2) {
        if (c[i + 1] == 4 && i + 9 <= len) {
            cur = -1;
            if (c[i + 5] == 3 && c[i + 6] == 1 &&
                (c[i + 7] == 1 || c[i + 7] == 2)) {
                cur = c[i + 2];
                curproto = c[i + 7];
            }
        } else if (c[i + 1] == 5 && i + 7 <= len && cur >= 0) {
            if ((c[i + 2] & 0x80) && (c[i + 3] & 3) == 3) {
                *iface = cur;
                *proto = curproto;
                *ep    = c[i + 2] & 0x0F;
                *mps   = (c[i + 4] | (c[i + 5] << 8)) & 0x7FF;
                *ival  = c[i + 6];
                return 0;
            }
        }
        i += c[i];
    }
    return -1;
}

/*
 * A HUB: tell the controller, then power its ports, reset each that has
 * something on it, and enumerate what is there - which may be another
 * hub, to the five tiers USB allows.
 *
 * Only a USB 2 or 1.1 hub. A USB 3 hub is TWO hubs on two root ports -
 * a SuperSpeed one and a USB 2 one - and a keyboard is on the second, so
 * the first is named and left alone.
 */
static void hub_setup(struct usb_dev *h, uint8_t cfgval)
{
    const struct usb_place *at = &h->at;
    char name[24];
    int nports, ttt, settle, i;

    usb_place_name(at, name);
    if (at->speed >= USB_SPEED_SS) {
        kprintf("usb: %s is a USB 3 hub's SuperSpeed half, left alone - "
                "its USB 2 half is a hub of its own\n", name);
        return;
    }
    if (at->depth >= 5) {
        kprintf("usb: %s is a hub six tiers down, which USB forbids\n", name);
        return;
    }

    if (h->ops->control(h, 0x00, 9, cfgval, 0, 0, "set configuration") < 0)
        return;
    if (h->ops->control(h, 0xA0, 6, 0x2900, 0, 9, "hub descriptor") < 0)
        return;
    nports = h->data[2];
    ttt    = (h->data[3] >> 5) & 3;
    settle = h->data[5] * 2;
    if (settle < 100) settle = 100;
    if (nports > 15) nports = 15;   /* a route string tier is four bits */

    if (h->ops->make_hub(h, nports, ttt) < 0) return;
    kprintf("usb: %s is a hub, %d ports\n", name, nports);

    for (i = 1; i <= nports; i++)
        h->ops->control(h, 0x23, 3, 8 /* PORT_POWER */, (uint16_t)i, 0,
                        "port power");
    usb_udelay((uint32_t)settle * 1000);

    for (i = 1; i <= nports; i++) {
        struct usb_place child;
        uint16_t st, ch = 0;
        uint32_t t;

        if (h->ops->control(h, 0xA3, 0, 0, (uint16_t)i, 4, "port status") < 0)
            continue;
        st = (uint16_t)(h->data[0] | (h->data[1] << 8));
        if (!(st & 1)) continue;                    /* nothing connected */

        /* Reset, and wait for the hub to say the reset finished: the
           change bit, not the status bit, which is the hub's promise. */
        h->ops->control(h, 0x23, 3, 4 /* PORT_RESET */, (uint16_t)i, 0,
                        "port reset");
        for (t = 0; t < 500; t += 10) {
            usb_udelay(10000);
            if (h->ops->control(h, 0xA3, 0, 0, (uint16_t)i, 4,
                                "port status") < 0)
                break;
            ch = (uint16_t)(h->data[2] | (h->data[3] << 8));
            if (ch & (1u << 4)) break;
        }
        h->ops->control(h, 0x23, 1, 20 /* C_PORT_RESET */, (uint16_t)i, 0,
                        "clear");
        h->ops->control(h, 0x23, 1, 16 /* C_PORT_CONNECTION */, (uint16_t)i,
                        0, "clear");
        usb_udelay(20000);                          /* TRSTRCY, and margin */

        if (h->ops->control(h, 0xA3, 0, 0, (uint16_t)i, 4, "port status") < 0)
            continue;
        st = (uint16_t)(h->data[0] | (h->data[1] << 8));
        if (!(st & 2)) {
            kprintf("usb: %s port %d would not enable\n", name, i);
            continue;
        }

        child.root_port = at->root_port;
        child.route     = at->route | ((uint32_t)i << (4 * at->depth));
        child.depth     = at->depth + 1;
        child.speed     = (st & (1u << 9))  ? USB_SPEED_LS :
                          (st & (1u << 10)) ? USB_SPEED_HS : USB_SPEED_FS;

        /*
         * A slow device behind a HIGH-speed hub is reached through that
         * hub's translator, so the translator is this hub and this port;
         * behind a slow hub it is whatever that hub was reached through.
         * NOT EXERCISED HERE: QEMU's hub is full speed and its EHCI does
         * no split transactions, so the first branch has run zero times.
         */
        if (at->speed == USB_SPEED_HS && child.speed != USB_SPEED_HS) {
            child.tt_hub  = h;
            child.tt_port = i;
        } else {
            child.tt_hub  = at->tt_hub;
            child.tt_port = at->tt_port;
        }
        usb_enumerate(h->hc, h->ops, &child);
    }
}

/*
 * One device, wherever it is and whatever reaches it: an address, the
 * descriptors, and then what it is - a hub, a boot keyboard or mouse, or
 * something named and left alone. The entry is taken first, because a
 * hub enumerates its children before it returns and they must not be
 * handed the same entry.
 */
void usb_enumerate(void *hc, const struct usb_hc_ops *ops,
                   const struct usb_place *at)
{
    struct usb_dev *d;
    int speed = at->speed, mps0, cfglen, iface, proto, ep, mps, ival, k;
    uint8_t cfgval, devclass;
    char name[24];

    usb_place_name(at, name);
    for (d = 0, k = 0; k < g_ndevs; k++)
        if (g_devs[k].gone) { d = &g_devs[k]; break; }
    if (!d && g_ndevs >= USB_MAX_DEVS) {
        kprintf("usb: %s ignored, %d devices are all this holds\n",
                name, USB_MAX_DEVS);
        return;
    }
    if (!d) d = &g_devs[g_ndevs++];
    for (k = 0; k < (int)sizeof *d; k++) ((uint8_t *)d)[k] = 0;
    d->ops = ops;
    d->hc  = hc;
    d->at  = *at;

    mps0 = mps0_for(speed);
    if (ops->attach(d, mps0) < 0) return;

    /* The first eight bytes of the device descriptor, which is what
       bMaxPacketSize0 needs - and the real size is set before anything
       longer is asked for. */
    if (ops->control(d, 0x80, 6, 0x0100, 0, 8, "device descriptor") < 0)
        return;
    {
        int real = speed >= USB_SPEED_SS ? (1 << d->data[7]) : d->data[7];
        if (real && real != mps0 && ops->set_mps0(d, real) < 0) return;
    }
    if (ops->control(d, 0x80, 6, 0x0100, 0, 18, "device descriptor") < 0)
        return;
    devclass = d->data[4];
    kprintf("usb: %s address %d speed %d device %04x:%04x class %02x\n",
            name, d->address, speed, d->data[8] | (d->data[9] << 8),
            d->data[10] | (d->data[11] << 8), (uint32_t)devclass);

    if (ops->control(d, 0x80, 6, 0x0200, 0, 9, "configuration") < 0) return;
    cfglen = d->data[2] | (d->data[3] << 8);
    if (cfglen > USB_DATA_MAX) cfglen = USB_DATA_MAX;
    if (ops->control(d, 0x80, 6, 0x0200, 0, (uint16_t)cfglen,
                     "configuration") < 0)
        return;
    cfgval = d->data[5];

    if (devclass == 9) {
        hub_setup(d, cfgval);
        return;
    }

    {
        int ein, min, eout, mout;
        if (usbmsd_find(d->data, cfglen, &iface, &ein, &min, &eout,
                        &mout) == 0) {
            kprintf("usb: %s is a mass storage device\n", name);
            usbmsd_attach(d, cfgval, iface, ein, min, eout, mout);
            return;
        }
    }

    if (find_hid(d->data, cfglen, &iface, &proto, &ep, &mps, &ival) < 0) {
        kprintf("usb: %s is not a boot keyboard, mouse or stick, left "
                "alone\n", name);
        return;
    }
    if (mps > 64) mps = 64;

    if (ops->control(d, 0x00, 9, cfgval, 0, 0, "set configuration") < 0)
        return;
    /* SET_PROTOCOL(boot) is required of a boot device; SET_IDLE(0) is
       allowed to stall, and a mouse usually does. */
    if (ops->control(d, 0x21, 0x0B, 0, (uint16_t)iface, 0,
                     "set protocol") < 0)
        return;
    ops->control(d, 0x21, 0x0A, 0, (uint16_t)iface, 0, "set idle");

    d->hid = proto;
    if (ops->interrupt_in(d, ep, mps, ival) < 0) { d->hid = 0; return; }
    kprintf("usb: %s is a boot %s, endpoint %d, %d bytes every %d\n",
            name, proto == 1 ? "keyboard" : "mouse", ep, mps, ival);
}

void usb_tick(void)
{
    xhci_tick();
    ehci_tick();
    usbhid_tick();
}

void usb_gone(const struct usb_hc_ops *ops, void *hc, int root_port)
{
    int k;

    for (k = 0; k < g_ndevs; k++) {
        struct usb_dev *d = &g_devs[k];
        char name[24];

        if (d->gone || d->ops != ops || d->hc != hc ||
            d->at.root_port != root_port)
            continue;
        usb_place_name(&d->at, name);
        kprintf("usb: %s unplugged\n", name);
        if (d->cls) usbmsd_detach(d);
        d->hid = 0;
        if (ops->detach) ops->detach(d);
        d->gone = 1;
    }
}

void usb_hotplug(void)
{
    static DWORD next;
    static int started;
    DWORD now = timer_ms();

    if ((int32_t)(now - next) < 0) return;
    next = now + 500;

    /* The first time, the boot has mounted what it found; nothing it
       found is new. */
    if (!started) { started = 1; usbmsd_boot_done(); }

    xhci_hotplug();
    ehci_hotplug();
    usbmsd_hot();
}
