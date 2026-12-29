/*
 * THE I2C TOUCHPAD: OpenBSD's dwiic, ihidev, ims and imt, attached and
 * polled. Milestone 40, December 2026.
 *
 * A laptop of the last ten years has its touchpad on I2C rather than
 * PS/2: a HID-over-I2C device (PNP0C50) on a DesignWare I2C controller
 * inside Intel's LPSS. OpenBSD drives that chain with dwiic(4), ihidev(4)
 * and ims(4), and they are ported here the way em and the Wi-Fi drivers
 * were - byte-identical under dev/, every change in compat/ and in this
 * file (see NOTICE.md). This file is the part OpenBSD's autoconf, its
 * ACPI layer and wscons would be:
 *
 *   AUTOCONF. config_found is answered by what the parent is: a dwiic
 *   controller attaches an I2C bus, whose scan is dwiic_pci's own; a bus
 *   attaches ihidev; ihidev attaches imt for a precision touchpad, which
 *   claims several report ids at once, and ims for each report id that is
 *   a mouse; and either attaches the wscons stand-in below.
 *
 *   ACPI. dwiic_pci.c asks OpenBSD's AML interpreter for its controller's
 *   node, its SSCN and FMCN timing and the devices on its bus. The same
 *   calls are answered here by asking ACPICA, through include/i2cacpi.h
 *   and src/acpica/glue/i2c.c.
 *
 *   WSCONS. What ims reports - wscons's buttons and a motion with y
 *   counting up - goes to ps2.c's one pointer, as a USB mouse's does.
 *   What imt reports is FINGERS, and wscons's wstpad turns those into a
 *   pointer; here a smaller set of gestures of this file's own does:
 *   one finger moves the pointer, a tap clicks - two fingers the right
 *   button, three the middle - two fingers scroll, as the scroll bar's
 *   own messages since 3.1 had no wheel, and a clickpad pressed with two
 *   fingers or in its bottom right corner is the right button.
 *
 * The touchpad is POLLED: its interrupt is usually a GPIO pin, and the
 * GPIO controller is another driver. ihidev polls by itself every 10 ms
 * while a finger is down and every 200 ms otherwise, on the BSD timers
 * this file's thread runs. A precision touchpad reports as a mouse until
 * the host switches it, which imt does, into touchpad mode.
 *
 * QEMU has neither the controller nor a touchpad, so the self-test
 * attaches ihidev and ims to a simulated mouse, and imt to a simulated
 * precision touchpad, behind a fake I2C controller: the protocol, the
 * parsers, the gestures and this glue run, and dwiic runs nowhere until
 * a machine has one.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/device.h>
#include <dev/pci/pcivar.h>
#include <dev/i2c/i2cvar.h>
#include <dev/i2c/ihidev.h>
#include <dev/wscons/wsconsio.h>
#include <dev/wscons/wsmousevar.h>
#include <dev/ic/dwiicvar.h>
#include "wifi_kern.h"
#include "i2cacpi.h"

void bsd_run_timers(void);

extern const struct cfattach dwiic_pci_ca, ihidev_ca, ims_ca, imt_ca;

int nowake;
struct acpi_softc *acpi_softc;

/* ---- what each device is ------------------------------------------ */

enum { K_DWIIC = 1, K_IIC, K_IHIDEV, K_IMS, K_IMT, K_WSMOUSE };

#define GLUE_DEVS 32

static struct {
    struct device *dev;
    int            kind;
} g_devs[GLUE_DEVS];
static int g_ndevs;

static void remember(struct device *dev, int kind)
{
    if (g_ndevs < GLUE_DEVS) {
        g_devs[g_ndevs].dev = dev;
        g_devs[g_ndevs].kind = kind;
        g_ndevs++;
    }
}

static int kind_of(struct device *dev)
{
    int i;

    for (i = 0; i < g_ndevs; i++)
        if (g_devs[i].dev == dev) return g_devs[i].kind;
    return 0;
}

/*
 * The wscons stand-in: the mouse driver's access ops and cookie - and for
 * a touchpad, what it is and where its fingers are. A contact is in one
 * of TP_SLOTS slots, kept by the id the touchpad gives it; x and y are
 * the pad's own units with y counting UP, which is what hidmt hands over.
 */
#define TP_SLOTS    5
#define TP_GAIN     10      /* pointer pixels for a millimetre of finger */
#define TP_TAP_MS   200     /* a touch shorter than this ... */
#define TP_TAP_UM   2000    /* ... that moved less than this is a tap */
#define TP_LINE_UM  3000    /* two fingers this far scroll one line */

struct tp_contact { int x, y, z, seen; };

struct wsm {
    struct device dev;
    const struct wsmouse_accessops *ops;
    void *cookie;

    struct wsmousehw hw;
    int resx, resy;             /* units a millimetre, never nought */
    int ids[TP_SLOTS];          /* the contact id in each slot, -1 free */
    struct tp_contact cur[TP_SLOTS], last[TP_SLOTS];
    u_int padbtn;               /* the pad's own button, wscons's order */
    int held;                   /* what that button is pressing, ps2.c's */
    int lastb;                  /* the buttons last handed on */
    int tapping, fmax;          /* a tap may be under way, of fmax fingers */
    uint32_t t_down;
    long travel;                /* micrometres the fingers have moved */
    long rx, ry;                /* the pointer's remainders */
    long sv, sh;                /* the scroll's, in micrometres */
    int scrolled;               /* 1 vertically, 2 horizontally */
};

static struct wsm *g_last_tp;   /* the touchpad imt attached last */

static int g_wsmice, g_touchpads;

/* ---- autoconf ----------------------------------------------------- */

static struct device *attach(const struct cfattach *ca, struct device *parent,
                             void *aux, const char *name, int unit, int kind)
{
    struct device *self = malloc(ca->ca_devsize, M_DEVBUF, M_ZERO | M_NOWAIT);

    if (!self) return NULL;
    snprintf(self->dv_xname, sizeof self->dv_xname, "%s%d", name, unit);
    self->dv_unit = unit;
    remember(self, kind);
    printf("%s at %s", self->dv_xname, parent ? parent->dv_xname : "pci");
    ca->ca_attach(parent, self, aux);
    return self;
}

struct device *config_found_sm(struct device *parent, void *aux,
                               cfprint_t print, cfmatch_t submatch)
{
    static int nihidev, nims;
    int kind = kind_of(parent);

    (void)print;
    if (kind == K_DWIIC) {
        /* a controller attaching its bus: the bus's scan is the
           controller's own, which finds the devices through ACPI */
        struct i2cbus_attach_args *iba = aux;
        struct device *iic = malloc(sizeof *iic, M_DEVBUF, M_ZERO | M_NOWAIT);

        if (!iic) return NULL;
        snprintf(iic->dv_xname, sizeof iic->dv_xname, "iic%d",
                 parent->dv_unit);
        remember(iic, K_IIC);
        printf("%s at %s\n", iic->dv_xname, parent->dv_xname);
        if (iba->iba_bus_scan)
            iba->iba_bus_scan(iic, iba, iba->iba_bus_scan_arg);
        return iic;
    }
    if (kind == K_IIC) {
        struct i2c_attach_args *ia = aux;

        if (!ia->ia_name || strcmp(ia->ia_name, "ihidev") != 0 ||
            !ihidev_ca.ca_match(parent, NULL, aux))
            return NULL;
        return attach(&ihidev_ca, parent, aux, "ihidev", nihidev++,
                      K_IHIDEV);
    }
    if (kind == K_IHIDEV) {
        /* imt for a precision touchpad, which claims its report ids all
           at once; then ims for a report id that is a mouse */
        struct ihidev_attach_arg *iha = aux;
        struct cfdata cf;

        memset(&cf, 0, sizeof cf);
        if (iha->reportid == IHIDEV_CLAIM_MULTIPLEID) {
            static int nimt;

            cf.cf_attach = &imt_ca;
            cf.cf_loc[0] = IHIDEV_UNK_REPORTID;
            if (submatch ? !submatch(parent, &cf, aux)
                         : !imt_ca.ca_match(parent, &cf, aux))
                return NULL;
            return attach(&imt_ca, parent, aux, "imt", nimt++, K_IMT);
        }
        cf.cf_attach = &ims_ca;
        cf.cf_loc[0] = IHIDEV_UNK_REPORTID;
        if (submatch ? !submatch(parent, &cf, aux)
                     : !ims_ca.ca_match(parent, &cf, aux))
            return NULL;
        return attach(&ims_ca, parent, aux, "ims", nims++, K_IMS);
    }
    if (kind == K_IMS || kind == K_IMT) {
        /* the mouse or touchpad attaching wscons: kept, and opened at
           once - which is what starts ihidev polling */
        struct wsmousedev_attach_args *a = aux;
        struct wsm *w = malloc(sizeof *w, M_DEVBUF, M_ZERO | M_NOWAIT);
        int i;

        if (!w) return NULL;
        for (i = 0; i < TP_SLOTS; i++) w->ids[i] = -1;
        w->resx = w->resy = 1;
        if (kind == K_IMT) g_last_tp = w;
        snprintf(w->dev.dv_xname, sizeof w->dev.dv_xname, "wsmouse%d",
                 g_wsmice++);
        w->ops = a->accessops;
        w->cookie = a->accesscookie;
        remember(&w->dev, K_WSMOUSE);
        printf("%s at %s\n", w->dev.dv_xname, parent->dv_xname);
        if (w->ops && w->ops->enable && w->ops->enable(w->cookie))
            printf("%s: would not open\n", w->dev.dv_xname);
        return &w->dev;
    }
    return NULL;
}

int config_activate_children(struct device *dev, int act)
{
    (void)dev; (void)act;
    return 0;
}

int config_detach(struct device *dev, int flags)
{
    (void)dev; (void)flags;
    return 0;
}

int iicbus_print(void *aux, const char *pnp)    { (void)aux; (void)pnp; return UNCONF; }
int wsmousedevprint(void *aux, const char *pnp) { (void)aux; (void)pnp; return UNCONF; }

/* ---- PCI power ---------------------------------------------------- */

int pci_set_powerstate(pci_chipset_tag_t pc, pcitag_t tag, int state)
{
    int off;
    pcireg_t v;

    if (!pci_get_capability(pc, tag, 0x01, &off, &v)) return EOPNOTSUPP;
    v = pci_conf_read(pc, tag, off + 4);
    if ((int)(v & 3) == state) return 0;
    pci_conf_write(pc, tag, off + 4, (v & ~3u) | (pcireg_t)state);
    DELAY(10000);           /* the specification's 10 ms from D3 to D0 */
    return 0;
}

/* ---- OpenBSD's ACPI calls, over ACPICA ---------------------------- */

void acpi_register_gsb(struct acpi_softc *sc, struct aml_node *node)
{
    (void)sc; (void)node;
}

struct aml_node *acpi_pci_match(struct device *dev, struct pci_attach_args *pa)
{
    struct aml_node *n;
    int bus, slot, func;
    void *h;

    (void)dev;
    wk_pci_bdf(pa->pa_tag, &bus, &slot, &func);
    h = iacpi_pci_node(bus, slot, func);
    if (!h) return NULL;
    n = malloc(sizeof *n, M_DEVBUF, M_ZERO | M_NOWAIT);
    if (n) n->handle = h;
    return n;
}

void dwiic_acpi_get_params(struct dwiic_softc *sc, char *method,
                           uint16_t *hcnt, uint16_t *lcnt, uint32_t *hold)
{
    unsigned short h = 0, l = 0;
    unsigned int s = 0;

    if (!sc->sc_devnode ||
        iacpi_timing(sc->sc_devnode->handle, method, &h, &l,
                     hold ? &s : NULL))
        return;
    *hcnt = h;
    *lcnt = l;
    if (hold && s) *hold = s;
}

/* Every HID-over-I2C device whose I2cSerialBus names the controller,
   whatever the name asked for: "_HID" is the only one dwiic_pci asks. */
void aml_find_node(struct aml_node *ctl, const char *name,
                   int (*fn)(struct aml_node *, void *), void *arg)
{
    struct iacpi_dev d[4];
    int i, n;

    (void)name;
    if (!ctl) return;
    n = iacpi_i2c_devices(ctl->handle, d, 4);
    for (i = 0; i < n; i++) {
        struct aml_node *dn = malloc(sizeof *dn, M_DEVBUF, M_ZERO | M_NOWAIT);

        if (!dn) return;
        dn->handle = d[i].node;
        dn->addr = d[i].addr;
        dn->desc = d[i].desc;
        strlcpy(dn->hid, d[i].hid, sizeof dn->hid);
        printf("i2c: %s at address 0x%02x, HID descriptor at 0x%04x, %u Hz\n",
               dn->hid, dn->addr, dn->desc, d[i].speed);
        fn(dn, arg);
    }
}

/* A device's own interrupt, which dwiic_acpi.c - not ported - would
   take through ACPI: none is taken here, so ihidev polls. */
void *dwiic_i2c_intr_establish(void *cookie, void *ih, int level,
                               int (*fn)(void *), void *arg, const char *name)
{
    (void)cookie; (void)ih; (void)level; (void)fn; (void)arg; (void)name;
    return NULL;
}

const char *dwiic_i2c_intr_string(void *cookie, void *ih)
{
    (void)cookie; (void)ih;
    return "polled";
}

/* A HID-over-I2C device found on a controller: attached as ihidev,
   polled - its interrupt, a GPIO pin as a rule, is not taken. */
int dwiic_acpi_found_hid(struct aml_node *node, void *arg)
{
    struct dwiic_softc *sc = arg;
    struct i2c_attach_args ia;

    memset(&ia, 0, sizeof ia);
    ia.ia_tag = &sc->sc_i2c_tag;
    ia.ia_name = "ihidev";
    ia.ia_addr = node->addr;
    ia.ia_size = node->desc;
    ia.ia_cookie = node->hid;
    ia.ia_poll = 1;
    if (config_found(sc->sc_iic, &ia, iicbus_print)) g_touchpads++;
    return 0;
}

/* ---- wscons ------------------------------------------------------- */

static int g_test_mode;
static struct {
    int reports, dx, dy, buttons;
    int presses[3];             /* left, right, middle - ps2.c's order */
    int vlines, hlines, ends;   /* scrolled, and scrolls ended */
} g_test;

/* Motion with y DOWN the screen and ps2.c's buttons - bit 0 left, 1
   right, 2 middle - to the pointer, or on a self-test boot to the tally. */
static void deliver(int dx, int dy, int b)
{
    int i;

    if (g_test_mode) {
        g_test.reports++;
        g_test.dx += dx;
        g_test.dy += dy;
        for (i = 0; i < 3; i++)
            if ((b & ~g_test.buttons) & (1 << i)) g_test.presses[i]++;
        g_test.buttons = b;
        return;
    }
    wk_input_mouse(dx, dy, b);
}

static void scroll_out(int vertical, int lines)
{
    if (g_test_mode) {
        if (!lines) g_test.ends++;
        else if (vertical) g_test.vlines += lines;
        else g_test.hlines += lines;
        return;
    }
    wk_input_scroll(vertical, lines);
}

void wsmouse_set(struct device *dev, int type, int value, int aux)
{
    static int said;

    (void)dev; (void)type; (void)value; (void)aux;
    if (!said++)
        printf("i2c: an absolute pointer - a touchscreen or a pen - is not "
               "followed yet\n");
}

/* wscons's buttons - left, middle, right in bits 0 to 2 - into ps2.c's
   left, right, middle; and y the other way up. */
void i2cglue_wsmouse_input(struct device *dev, u_int btns, int dx, int dy,
                           int dz, int dw)
{
    int b = ((btns & 1) ? 1 : 0) | ((btns & 4) ? 2 : 0) | ((btns & 2) ? 4 : 0);

    (void)dev; (void)dz; (void)dw;
    deliver(dx, -dy, b);
}

/* ---- wscons: a touchpad's fingers ---------------------------------- */

struct wsmousehw *wsmouse_get_hw(struct device *dev)
{
    return &((struct wsm *)dev)->hw;
}

/* hidmt has filled in the pad's size; with no physical size given, a
   pad is taken to be a hundred millimetres wide. */
int wsmouse_configure(struct device *dev, struct wsmouse_param *p, u_int n)
{
    struct wsm *w = (struct wsm *)dev;
    int wx = w->hw.x_max - w->hw.x_min, wy = w->hw.y_max - w->hw.y_min;

    (void)p; (void)n;
    w->resx = w->hw.h_res > 0 ? w->hw.h_res : wx / 100;
    w->resy = w->hw.v_res > 0 ? w->hw.v_res : w->resx;
    if (w->resx < 1) w->resx = 1;
    if (w->resy < 1) w->resy = 1;
    printf("%s: a %s %d by %d mm\n", w->dev.dv_xname,
           w->hw.hw_type == WSMOUSEHW_CLICKPAD ? "clickpad" : "touchpad",
           wx / w->resx, wy / w->resy);
    return 0;
}

void wsmouse_set_mode(struct device *dev, int mode)
{
    (void)dev; (void)mode;
}

int wsmouse_id_to_slot(struct device *dev, int id)
{
    struct wsm *w = (struct wsm *)dev;
    int i, f = -1;

    for (i = 0; i < TP_SLOTS; i++) {
        if (w->ids[i] == id) return i;
        if (w->ids[i] < 0 && f < 0) f = i;
    }
    if (f >= 0) w->ids[f] = id;
    return f;
}

void wsmouse_buttons(struct device *dev, u_int btns)
{
    ((struct wsm *)dev)->padbtn = btns;
}

void wsmouse_mtstate(struct device *dev, int slot, int x, int y, int z)
{
    struct wsm *w = (struct wsm *)dev;

    if (slot < 0 || slot >= TP_SLOTS) return;
    w->cur[slot].x = x;
    w->cur[slot].y = y;
    w->cur[slot].z = z;
    w->cur[slot].seen = 1;
}

/* A clickpad's one button is the right one when two fingers are down or
   the finger is in the bottom fifth of the pad's right half, as on
   Windows; otherwise the left. */
static int clickpad_button(struct wsm *w, int n)
{
    int i, midx = (w->hw.x_min + w->hw.x_max) / 2;
    int low = w->hw.y_min + (w->hw.y_max - w->hw.y_min) / 5;

    if (n >= 2) return 2;
    for (i = 0; i < TP_SLOTS; i++)
        if (w->cur[i].z > 0 && w->cur[i].x > midx && w->cur[i].y < low)
            return 2;
    return 1;
}

static long iabs(long v) { return v < 0 ? -v : v; }

/*
 * One report's worth of fingers, turned into what a mouse would have
 * said. The choices are this file's and not wscons's: a gain of ten
 * pixels a millimetre with no acceleration, a tap of under 200 ms that
 * moved under 2 mm, and two-finger scrolling in the direction Windows'
 * precision touchpads scroll by default, the content following the
 * fingers - three millimetres a line.
 */
void wsmouse_input_sync(struct device *dev)
{
    struct wsm *w = (struct wsm *)dev;
    long dxu[TP_SLOTS], dyu[TP_SLOTS], bestd = -1;
    int i, n = 0, ln = 0, best = -1, b, mx = 0, my = 0;
    uint32_t now = wk_ms();

    for (i = 0; i < TP_SLOTS; i++) {
        int down = w->cur[i].z > 0, ldown = w->last[i].z > 0;

        n += down;
        ln += ldown;
        dxu[i] = dyu[i] = 0;
        if (down && ldown) {
            long d;

            dxu[i] = (long)(w->cur[i].x - w->last[i].x) * 1000 / w->resx;
            dyu[i] = (long)(w->cur[i].y - w->last[i].y) * 1000 / w->resy;
            d = iabs(dxu[i]) + iabs(dyu[i]);
            w->travel += d;
            if (d > bestd) { bestd = d; best = i; }
        }
    }

    /* the pad's own button */
    if (w->hw.hw_type == WSMOUSEHW_CLICKPAD) {
        if (w->padbtn && !w->held) w->held = clickpad_button(w, n);
        else if (!w->padbtn) w->held = 0;
    } else {
        w->held = ((w->padbtn & 1) ? 1 : 0) | ((w->padbtn & 4) ? 2 : 0) |
                  ((w->padbtn & 2) ? 4 : 0);
    }

    if (n && !ln) {
        w->tapping = 1;
        w->t_down = now;
        w->travel = 0;
        w->fmax = 0;
    }
    if (n > w->fmax) w->fmax = n;
    if (w->padbtn) w->tapping = 0;

    if (best >= 0 && (n == 1 || w->held)) {
        /* the finger that moved most moves the pointer */
        w->rx += dxu[best] * TP_GAIN;
        w->ry -= dyu[best] * TP_GAIN;
        mx = (int)(w->rx / 1000);
        my = (int)(w->ry / 1000);
        w->rx -= (long)mx * 1000;
        w->ry -= (long)my * 1000;
    } else if (n == 2 && !w->held) {
        long ax = 0, ay = 0;
        int k = 0, lines;

        for (i = 0; i < TP_SLOTS; i++)
            if (w->cur[i].z > 0 && w->last[i].z > 0) {
                ax += dxu[i];
                ay += dyu[i];
                k++;
            }
        if (k == 2) {
            w->sv += ay / 2;            /* fingers up: the next lines */
            w->sh -= ax / 2;            /* fingers left: further right */
            if ((lines = (int)(w->sv / TP_LINE_UM)) != 0) {
                scroll_out(1, lines);
                w->sv -= (long)lines * TP_LINE_UM;
                w->scrolled |= 1;
            }
            if ((lines = (int)(w->sh / TP_LINE_UM)) != 0) {
                scroll_out(0, lines);
                w->sh -= (long)lines * TP_LINE_UM;
                w->scrolled |= 2;
            }
        }
    }
    if (n != 2) {
        if (w->scrolled & 1) scroll_out(1, 0);
        if (w->scrolled & 2) scroll_out(0, 0);
        w->scrolled = 0;
        w->sv = w->sh = 0;
    }

    b = w->held;
    if (!n && ln && w->tapping && now - w->t_down < TP_TAP_MS &&
        w->travel < TP_TAP_UM) {
        int t = w->fmax >= 3 ? 4 : w->fmax == 2 ? 2 : 1;

        deliver(0, 0, b | t);
        deliver(0, 0, b);
        w->lastb = b;
    }
    if (!n) w->tapping = 0;
    if (mx || my || b != w->lastb) {
        deliver(mx, my, b);
        w->lastb = b;
    }

    for (i = 0; i < TP_SLOTS; i++) {
        if (w->cur[i].seen && w->cur[i].z == 0) w->ids[i] = -1;
        w->cur[i].seen = 0;
        w->last[i] = w->cur[i];
    }
}

/* ---- attaching, and the thread ------------------------------------ */

static void i2c_main(void *arg)
{
    (void)arg;
    for (;;) {
        bsd_run_timers();
        wk_sleep_ms(5);
    }
}

static int g_thread;

static void start_thread(void)
{
    if (!g_thread) {
        g_thread = 1;
        wk_thread("i2c", i2c_main, NULL);
    }
}

/*
 * Every Intel LPSS I2C controller dwiic_pci matches, attached - which
 * scans its bus through ACPI and attaches the touchpads on it. After
 * ACPICA has started, and after the scheduler, since ihidev waits for a
 * touchpad's reset by sleeping.
 */
void touchpad_init(void)
{
    struct pci_attach_args pa;
    int i, n = 0;
    void *dev;

    for (i = 0; (dev = wk_pci_at(i)) != NULL; i++) {
        if (wk_pci_vendor(dev) != 0x8086) continue;
        memset(&pa, 0, sizeof pa);
        pa.pa_tag = dev;
        pa.pa_id = (pcireg_t)wk_pci_vendor(dev) |
                   (pcireg_t)wk_pci_device(dev) << 16;
        pa.pa_class = wk_pci_class(dev);
        if (!dwiic_pci_ca.ca_match(NULL, NULL, &pa)) continue;
        wk_pci_enable(dev);
        attach(&dwiic_pci_ca, NULL, &pa, "dwiic", n++, K_DWIIC);
    }
    printf("i2c: %d controller%s, %d touchpad%s\n", n, n == 1 ? "" : "s",
           g_touchpads, g_touchpads == 1 ? "" : "s");
    if (g_touchpads) start_thread();
}

/* ---- the self-test: a simulated touchpad -------------------------- */

/*
 * A HID-over-I2C mouse at address 0x2c, its HID descriptor at register
 * 0x0001, answering as the HID over I2C specification says a device
 * does: the descriptor, SET_POWER, RESET and its empty reset response,
 * the report descriptor, and input reports read with no register - a
 * length, then the report. The report descriptor is the HID
 * specification's boot mouse with a wheel: three buttons, X, Y, wheel.
 */
#define T_ADDR  0x2c
#define T_DESC  0x0001
#define T_RDESC 0x0002
#define T_INPUT 0x0003
#define T_CMD   0x0005
#define T_DATA  0x0006

static const uint8_t t_rdesc[] = {
    0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x09, 0x01, 0xa1, 0x00,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01,
    0x95, 0x03, 0x75, 0x01, 0x81, 0x02, 0x95, 0x01, 0x75, 0x05,
    0x81, 0x03, 0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x38,
    0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x03, 0x81, 0x06,
    0xc0, 0xc0,
};

static struct {
    int powered, resets, reset_pending;
    int queued;                 /* a report waiting to be read */
    uint8_t report[4];
} g_t;

static void put16(uint8_t *p, unsigned v) { p[0] = v & 0xff; p[1] = v >> 8; }

/*
 * And a Windows precision touchpad at 0x2d, written to the published
 * description of one: a touch pad collection with two fingers in it -
 * confidence, tip, contact id, x and y, a hundred by sixty millimetres
 * at ten units a millimetre - a contact count and the pad's button in
 * report 1; the contact count maximum and the pad type in feature report
 * 2, which says a clickpad; and the input mode in a configuration
 * collection's feature report 3.
 */
#define P_ADDR  0x2d
#define P_REP   14                      /* report 1, past its id */
#define P_INLEN (2 + 1 + P_REP)

#define P_FINGER \
    0x09, 0x22, 0xa1, 0x02, \
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01, \
    0x09, 0x47, 0x81, 0x02, 0x09, 0x42, 0x81, 0x02, \
    0x95, 0x06, 0x81, 0x03, \
    0x25, 0x7f, 0x75, 0x08, 0x95, 0x01, 0x09, 0x51, 0x81, 0x02, \
    0x05, 0x01, 0x26, 0xe8, 0x03, 0x75, 0x10, 0x55, 0x0e, 0x65, 0x11, \
    0x35, 0x00, 0x46, 0xe8, 0x03, 0x09, 0x30, 0x81, 0x02, \
    0x26, 0x58, 0x02, 0x46, 0x58, 0x02, 0x09, 0x31, 0x81, 0x02, \
    0x05, 0x0d, 0xc0

static const uint8_t p_rdesc[] = {
    0x05, 0x0d, 0x09, 0x05, 0xa1, 0x01, 0x85, 0x01,
    P_FINGER, P_FINGER,
    0x55, 0x00, 0x65, 0x00, 0x35, 0x00, 0x45, 0x00,
    0x25, 0x05, 0x75, 0x08, 0x95, 0x01, 0x09, 0x54, 0x81, 0x02,
    0x05, 0x09, 0x09, 0x01, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02,
    0x95, 0x07, 0x81, 0x03,
    0x05, 0x0d, 0x85, 0x02,
    0x09, 0x55, 0x25, 0x05, 0x75, 0x04, 0x95, 0x01, 0xb1, 0x02,
    0x09, 0x59, 0x25, 0x0f, 0xb1, 0x02,
    0xc0,
    0x09, 0x0e, 0xa1, 0x01, 0x85, 0x03,
    0x09, 0x22, 0xa1, 0x02,
    0x09, 0x52, 0x15, 0x00, 0x25, 0x0a, 0x75, 0x10, 0x95, 0x01, 0xb1, 0x02,
    0xc0, 0xc0,
};

static struct {
    int powered, resets, reset_pending, mode;
    int live, once, reads;      /* sent on every read, or once */
    uint8_t report[P_REP];
} g_p;

/* The HID descriptor both simulated devices answer with. */
static void hid_desc(uint8_t *b, unsigned rdlen, unsigned maxin)
{
    put16(b + 0, 30);                           /* wHIDDescLength */
    put16(b + 2, 0x0100);                       /* bcdVersion */
    put16(b + 4, rdlen);
    put16(b + 6, T_RDESC);
    put16(b + 8, T_INPUT);
    put16(b + 10, maxin);                       /* wMaxInputLength */
    put16(b + 12, 0x0004);
    put16(b + 14, 0);
    put16(b + 16, T_CMD);
    put16(b + 18, T_DATA);
    put16(b + 20, 0x4d55);                      /* vendor, "MU" */
    put16(b + 22, 0x0001);
    put16(b + 24, 0x0001);
}

static int p_exec(i2c_op_t op, const uint8_t *c, size_t cmdlen, uint8_t *b,
                  size_t len)
{
    unsigned reg = cmdlen >= 2 ? (unsigned)(c[0] | c[1] << 8) : 0;

    if (I2C_OP_WRITE_P(op)) {
        if (reg == T_CMD && cmdlen >= 4) {
            if (c[3] == 0x08) g_p.powered = c[2] == 0;      /* SET_POWER */
            if (c[3] == 0x01) { g_p.resets++; g_p.reset_pending = 1; }
            if (c[3] == 0x03 && cmdlen >= 11 && (c[2] & 15) == 3)
                g_p.mode = c[9] | c[10] << 8;               /* SET_REPORT */
        }
        return 0;
    }
    memset(b, 0, len);
    if (cmdlen == 0) {
        if (g_p.reset_pending) {
            g_p.reset_pending = 0;
        } else if ((g_p.live || g_p.once) && len >= P_INLEN) {
            put16(b, P_INLEN);
            b[2] = 1;
            memcpy(b + 3, g_p.report, P_REP);
            g_p.once = 0;
            g_p.reads++;
        }
        return 0;
    }
    if (reg == T_CMD && cmdlen >= 6 && c[3] == 0x02) {      /* GET_REPORT */
        if ((c[2] & 15) != 2 || len < 4) return 1;
        put16(b, len);
        b[2] = 2;
        b[3] = 0x02;            /* two contacts; pad type 0, a clickpad */
        return 0;
    }
    if (reg == T_DESC && len >= 30) {
        hid_desc(b, sizeof p_rdesc, P_INLEN);
        return 0;
    }
    if (reg == T_RDESC) {
        memcpy(b, p_rdesc, len < sizeof p_rdesc ? len : sizeof p_rdesc);
        return 0;
    }
    return 1;
}

static int t_acquire(void *c, int f) { (void)c; (void)f; return 0; }
static void t_release(void *c, int f) { (void)c; (void)f; }

static int t_exec(void *cookie, i2c_op_t op, i2c_addr_t addr,
                  const void *cmdbuf, size_t cmdlen, void *buf, size_t len,
                  int flags)
{
    const uint8_t *c = cmdbuf;
    uint8_t *b = buf;
    unsigned reg = cmdlen >= 2 ? (unsigned)(c[0] | c[1] << 8) : 0;

    (void)cookie; (void)flags;
    if (addr == P_ADDR) return p_exec(op, c, cmdlen, b, len);
    if (addr != T_ADDR) return 1;               /* nobody answers */

    if (I2C_OP_WRITE_P(op)) {
        if (reg == T_CMD && cmdlen >= 4) {
            if (c[3] == 0x08) g_t.powered = c[2] == 0;      /* SET_POWER */
            if (c[3] == 0x01) { g_t.resets++; g_t.reset_pending = 1; }
        }
        return 0;
    }

    memset(b, 0, len);
    if (cmdlen == 0) {                          /* an input read */
        if (g_t.reset_pending) {                /* the reset's response */
            g_t.reset_pending = 0;
        } else if (g_t.queued && len >= 6) {
            put16(b, 6);
            memcpy(b + 2, g_t.report, 4);
            g_t.queued = 0;
        }
        return 0;
    }
    if (reg == T_DESC && len >= 30) {
        hid_desc(b, sizeof t_rdesc, 6);
        return 0;
    }
    if (reg == T_RDESC) {
        memcpy(b, t_rdesc, len < sizeof t_rdesc ? len : sizeof t_rdesc);
        return 0;
    }
    return 1;
}

/* The fingers on the simulated touchpad: n of them at the points given,
   the pad's button down or not, sent on every read until changed - which
   is what a touchpad does while it is touched. */
static void p_touch(int n, const int *xy, int btn)
{
    int i;

    memset(g_p.report, 0, sizeof g_p.report);
    for (i = 0; i < n; i++) {
        uint8_t *f = g_p.report + 6 * i;

        f[0] = 3;                               /* confidence, tip */
        f[1] = (uint8_t)i;
        put16(f + 2, (unsigned)xy[2 * i]);
        put16(f + 4, (unsigned)xy[2 * i + 1]);
    }
    g_p.report[12] = (uint8_t)n;
    g_p.report[13] = (uint8_t)btn;
    g_p.once = 0;
    g_p.live = 1;
}

/* Every finger lifted, in one last report with the tips off. */
static void p_lift(void)
{
    int i;

    for (i = 0; i < 2; i++) g_p.report[6 * i] &= ~2;
    g_p.report[13] = 0;
    g_p.live = 0;
    g_p.once = 1;
}

/* Until the touchpad has been read k more times, and then ms more. */
static void p_wait(int k, int ms)
{
    int r = g_p.reads + k;
    uint32_t t0;

    for (t0 = wk_ms(); wk_ms() - t0 < 1000 && g_p.reads < r; )
        wk_sleep_ms(2);
    for (t0 = wk_ms(); wk_ms() - t0 < (uint32_t)ms; )
        wk_sleep_ms(2);
}

static void p_tally_reset(void)
{
    memset(&g_test, 0, sizeof g_test);
}

/*
 * Six bits: ihidev attached to the simulated touchpad, having read its
 * descriptor, powered it, reset it and read its report descriptor; ims
 * matched it as a mouse and opened it; a report - left button, 12 right
 * and 7 down - reached the pointer through the poll exactly so; the
 * empty read after it gave the buttons back up; and nothing answered at
 * an address nobody is at.
 *
 * And seven for the precision touchpad: imt attached it, switched it
 * into touchpad mode and took it for a clickpad of a hundred by sixty
 * millimetres at ten units a millimetre; a finger moved four millimetres
 * right and two up moved the pointer 40 right and 20 up; a tap was a
 * left click, and a two-finger tap a right one; two fingers moved six
 * millimetres up scrolled two lines down and then ended the scroll; and
 * the pad pressed in the middle was the left button and in its bottom
 * right corner the right one.
 */
void touchpad_selftest(void)
{
    static const char *const what[] = {
        "the HID descriptor and the reset", "ims, opened",
        "a report reaching the pointer", "the buttons let go",
        "the touchpad left powered", "an empty address refused",
        "imt and touchpad mode", "a finger moving the pointer",
        "a tap", "a two-finger tap", "a two-finger scroll",
        "the clickpad's left button", "the clickpad's right corner",
    };
    static const int one[] = { 500, 300 }, moved[] = { 540, 280 };
    static const int tap[] = { 300, 300 }, two[] = { 400, 300, 600, 300 };
    static const int up6[] = { 400, 240, 600, 240 };
    static const int corner[] = { 900, 580 };
    struct wsm *tp;
    static struct i2c_controller tag;
    struct i2c_attach_args ia;
    struct device *bus, *ih;
    unsigned bits = 0;
    int i, n;
    uint32_t t0;
    uint8_t unused;

    tag.ic_cookie = NULL;
    tag.ic_acquire_bus = t_acquire;
    tag.ic_release_bus = t_release;
    tag.ic_exec = t_exec;

    bus = malloc(sizeof *bus, M_DEVBUF, M_ZERO | M_NOWAIT);
    if (!bus) return;
    snprintf(bus->dv_xname, sizeof bus->dv_xname, "iictest");
    remember(bus, K_IIC);

    g_test_mode = 1;
    memset(&g_t, 0, sizeof g_t);
    memset(&g_test, 0, sizeof g_test);
    memset(&ia, 0, sizeof ia);
    ia.ia_tag = &tag;
    ia.ia_name = "ihidev";
    ia.ia_addr = T_ADDR;
    ia.ia_size = T_DESC;
    ia.ia_cookie = "PNP0C50 (simulated)";
    ia.ia_poll = 1;

    ih = config_found(bus, &ia, iicbus_print);
    if (ih && g_t.resets == 1) bits |= 1u << 0;
    if (g_wsmice >= 1) bits |= 1u << 1;
    start_thread();

    g_t.report[0] = 0x01;                       /* the left button */
    g_t.report[1] = 12;                         /* right */
    g_t.report[2] = 7;                          /* down, as HID counts */
    g_t.report[3] = 0;
    g_t.queued = 1;
    for (t0 = wk_ms(); wk_ms() - t0 < 1000 && !g_test.reports; )
        wk_sleep_ms(5);
    if (g_test.reports == 1 && g_test.dx == 12 && g_test.dy == 7 &&
        g_test.buttons == 1)
        bits |= 1u << 2;
    for (t0 = wk_ms(); wk_ms() - t0 < 1000 && g_test.buttons; )
        wk_sleep_ms(5);
    /* the second report, ihidev's zeroed one: with no report at all the
       buttons are "up" too, which would pass on an empty machine */
    if (g_test.buttons == 0 && g_test.reports == 2) bits |= 1u << 3;
    if (g_t.powered) bits |= 1u << 4;
    if (t_exec(NULL, I2C_OP_READ_WITH_STOP, 0x15, NULL, 0, &unused, 1, 0))
        bits |= 1u << 5;
    i = g_test.reports;

    /* the precision touchpad */
    memset(&g_p, 0, sizeof g_p);
    g_last_tp = NULL;
    ia.ia_addr = P_ADDR;
    ia.ia_cookie = "PNP0C50 precision touchpad (simulated)";
    config_found(bus, &ia, iicbus_print);
    tp = g_last_tp;
    if (tp && g_p.mode == 3 && tp->hw.hw_type == WSMOUSEHW_CLICKPAD &&
        tp->hw.x_max == 1000 && tp->hw.y_max == 600 && tp->resx == 10 &&
        tp->resy == 10)
        bits |= 1u << 6;

    if (tp) {
        p_tally_reset();
        p_touch(1, one, 0);
        p_wait(2, 20);
        p_touch(1, moved, 0);
        p_wait(2, 20);
        p_lift();
        p_wait(1, 30);
        if (g_test.dx == 40 && g_test.dy == -20 && !g_test.presses[0] &&
            !g_test.presses[1] && !g_test.buttons)
            bits |= 1u << 7;

        p_tally_reset();
        p_touch(1, tap, 0);
        p_wait(2, 20);
        p_lift();
        p_wait(1, 30);
        if (g_test.presses[0] == 1 && !g_test.presses[1] && !g_test.buttons &&
            !g_test.dx && !g_test.dy)
            bits |= 1u << 8;

        p_tally_reset();
        p_touch(2, two, 0);
        p_wait(2, 20);
        p_lift();
        p_wait(1, 30);
        if (g_test.presses[1] == 1 && !g_test.presses[0] && !g_test.buttons)
            bits |= 1u << 9;

        p_tally_reset();
        p_touch(2, two, 0);
        p_wait(2, 20);
        p_touch(2, up6, 0);
        p_wait(2, 20);
        p_lift();
        p_wait(1, 30);
        if (g_test.vlines == 2 && !g_test.hlines && g_test.ends == 1 &&
            !g_test.dx && !g_test.dy && !g_test.presses[0] &&
            !g_test.presses[1])
            bits |= 1u << 10;

        p_tally_reset();
        p_touch(1, one, 1);
        p_wait(2, 20);
        if (g_test.buttons == 1) {
            p_touch(1, one, 0);
            p_wait(2, 20);
            if (!g_test.buttons && g_test.presses[0] == 1 &&
                !g_test.presses[1])
                bits |= 1u << 11;
        }
        p_lift();
        p_wait(1, 30);

        p_tally_reset();
        p_touch(1, corner, 1);
        p_wait(2, 20);
        if (g_test.buttons == 2) {
            p_touch(1, corner, 0);
            p_wait(2, 20);
            if (!g_test.buttons && g_test.presses[1] == 1 &&
                !g_test.presses[0])
                bits |= 1u << 12;
        }
        p_lift();
        p_wait(1, 30);
    }

    g_test_mode = 0;        /* a real touchpad's reports go to the pointer */

    for (n = 0; n < 13; n++)
        if (!(bits & (1u << n))) printf("i2c: %s WRONG\n", what[n]);
    printf("i2c: selftest %s, %u of 8191, %d mouse report%s\n",
           bits == 8191 ? "OK" : "WRONG", bits, i, i == 1 ? "" : "s");
}
