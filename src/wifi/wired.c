/*
 * A WIRED CARD: OpenBSD's em(4), found, attached, brought up, and the
 * thread its timers run on. December 2026.
 *
 * e1000.c drives the one Intel card QEMU emulates by default, the 82540
 * of 2000, and nothing else - so a machine of the range this project
 * targets, whose Ethernet is an 82579, I217, I218 or I219 inside its
 * chipset, had no wired network at all. em(4) drives all of them and
 * the 8254x and 8257x before them, and it is ported here the way iwn
 * and iwm were: the driver's files byte-identical in dev/pci, every
 * change in the compat headers and the glue (see NOTICE.md). This file
 * is the part autoconf and ifconfig would be on OpenBSD, as wifi.c is
 * for the Wi-Fi cards.
 *
 * It runs at net_init, before the scheduler, when e1000.c has found
 * nothing: the card is attached and brought up there, so that it is the
 * wired device a normal boot asks DHCP for. Its thread - the timers that
 * check its link each second, and a poll of its handler for a line that
 * loses edges, as the Wi-Fi cards' do - starts once there are threads,
 * from wifi_start.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#include <sys/param.h>
#include <sys/mbuf.h>
#include <net/if.h>
#include <netinet/if_ether.h>
#include <dev/pci/pcivar.h>
#include "wifi_kern.h"

void bsd_run_timers(void);
void bsd_run_mountroot(void);
void bsd_run_wired_link(void);
void bsd_poll_wired_intr(void);
struct ifnet *bsd_wired_ifp(void);
extern unsigned long g_wired_intr_real, g_wired_intr_polled;

extern const struct cfattach em_ca, igc_ca;

/*
 * The wired drivers, asked in turn: em(4) for the 8254x to the I219
 * inside a 2008-2026 chipset, and since December 2026 igc(4) for the
 * I225 and I226, 2.5 gigabit, on boards from 2019 on - which has only
 * MSI-X interrupts, the kernel's msi.c behind the glue.
 */
static const struct wired_drv {
    const char *name;
    const struct cfattach *ca;
} DRVS[] = {
    { "em",  &em_ca },
    { "igc", &igc_ca },
};
static const struct wired_drv *g_drv;

typedef int  (*match_fn)(struct device *, void *, void *);
typedef void (*attach_fn)(struct device *, struct device *, void *);

static struct pci_attach_args g_pa;     /* em keeps a copy; kept anyway */
static struct ifnet *g_ifp;

/*
 * The first Intel network controller em(4) matches, by its own match
 * function. Only asked when e1000.c took nothing, so the 82540EM and the
 * 82545EM - QEMU's card, and VMware's and VirtualBox's - stay e1000.c's.
 */
static void *wired_find(void)
{
    void *dev;
    int i, k;

    for (i = 0; (dev = wk_pci_at(i)) != NULL; i++) {
        if (wk_pci_vendor(dev) != 0x8086) continue;
        if ((wk_pci_class(dev) >> 16) != 0x0200) continue;
        memset(&g_pa, 0, sizeof g_pa);
        g_pa.pa_tag = dev;
        g_pa.pa_id = (pcireg_t)wk_pci_vendor(dev) |
                     (pcireg_t)wk_pci_device(dev) << 16;
        g_pa.pa_class = wk_pci_class(dev);
        for (k = 0; k < (int)(sizeof DRVS / sizeof DRVS[0]); k++)
            if (((match_fn)DRVS[k].ca->ca_match)(NULL, NULL, &g_pa)) {
                g_drv = &DRVS[k];
                return dev;
            }
    }
    return NULL;
}

int wired_attach(void)
{
    void *dev = wired_find();
    struct device *self;
    struct ifreq ifr;
    uint8_t cap;
    int s;

    if (!dev) return -1;
    self = malloc(g_drv->ca->ca_devsize, M_DEVBUF, M_ZERO | M_NOWAIT);
    if (!self) return -1;
    snprintf(self->dv_xname, sizeof self->dv_xname, "%s0", g_drv->name);

    /* No snoop off, as for a Wi-Fi card - see wifi_attach: a card that
       reads RAM past the cache reads stale descriptors. */
    cap = wk_pci_find_cap(dev, 0x10);
    if (cap) {
        uint32_t v = wk_pci_read32(dev, cap + 8);

        if (v & 0x800) {
            wk_pci_write32(dev, cap + 8, (v & 0xffff) & ~0x800u);
            printf("%s: no snoop was on, now off\n", self->dv_xname);
        }
    }

    printf("%s at pci, 8086:%04x rev %u", self->dv_xname,
           wk_pci_device(dev), wk_pci_revision(dev));
    bsd_attaching_wired = 1;
    ((attach_fn)g_drv->ca->ca_attach)(NULL, self, &g_pa);
    bsd_run_mountroot();
    bsd_attaching_wired = 0;

    /* The interface the attach made, as the glue recorded it - so no
       softc layout is needed in this file. */
    g_ifp = bsd_wired_ifp();
    if (!g_ifp || !g_ifp->if_ioctl) {
        printf("%s: no interface came up\n", self->dv_xname);
        g_ifp = NULL;
        return -1;
    }

    memset(&ifr, 0, sizeof ifr);
    strlcpy(ifr.ifr_name, g_ifp->if_xname, sizeof ifr.ifr_name);
    g_ifp->if_flags |= IFF_UP;
    /* Every multicast group in, as a range asked for makes em_iff do:
       net.c keeps only the groups it joined, which is milestone 46's
       discovery answering for this computer. The arpcom is the softc's
       head and the ifnet is its first member. */
    ((struct arpcom *)g_ifp)->ac_multirangecnt = 1;
    s = splnet();
    g_ifp->if_ioctl(g_ifp, SIOCSIFFLAGS, (caddr_t)&ifr);
    splx(s);
    printf("%s: %s\n", self->dv_xname,
           (g_ifp->if_flags & IFF_RUNNING) ? "up" : "did not start");
    return (g_ifp->if_flags & IFF_RUNNING) ? 0 : -1;
}

static void wired_main(void *arg)
{
    struct ifnet *ifp = g_ifp;
    uint32_t last_sec = wk_ms(), last_report = wk_ms();
    uint64_t seen_in = ~0ull, seen_out = 0, seen_err = 0;

    (void)arg;
    for (;;) {
        uint32_t now;

        bsd_poll_wired_intr();
        bsd_run_timers();
        bsd_run_wired_link();
        now = wk_ms();
        if (now - last_sec >= 1000) {
            last_sec = now;
            if (ifp->if_timer > 0 && --ifp->if_timer == 0 && ifp->if_watchdog)
                ifp->if_watchdog(ifp);
        }
        if (now - last_report >= 10000) {
            last_report = now;
            if (ifp->if_ipackets != seen_in || ifp->if_opackets != seen_out ||
                ifp->if_ierrors + ifp->if_oerrors != seen_err) {
                seen_in = ifp->if_ipackets;
                seen_out = ifp->if_opackets;
                seen_err = ifp->if_ierrors + ifp->if_oerrors;
                printf("%s: %llu frames in, %llu out, %llu errors; %lu "
                       "interrupts from the line, %lu found by polling\n",
                       ifp->if_xname, (unsigned long long)seen_in,
                       (unsigned long long)seen_out,
                       (unsigned long long)seen_err, g_wired_intr_real,
                       g_wired_intr_polled);
            }
        }
        wk_sleep_ms(5);
    }
}

/* From wifi_start, once there are threads. */
void wired_start_thread(void)
{
    if (g_ifp) wk_thread(g_drv == &DRVS[1] ? "igc0" : "em0", wired_main, NULL);
}
