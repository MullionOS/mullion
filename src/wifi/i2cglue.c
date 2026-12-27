/*
 * THE I2C TOUCHPAD: OpenBSD's dwiic, ihidev and ims, attached and polled.
 * Milestone 40, December 2026.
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
 *   attaches ihidev; ihidev attaches ims for each report id that is a
 *   mouse; and ims attaches the wscons stand-in below.
 *
 *   ACPI. dwiic_pci.c asks OpenBSD's AML interpreter for its controller's
 *   node, its SSCN and FMCN timing and the devices on its bus. The same
 *   calls are answered here by asking ACPICA, through include/i2cacpi.h
 *   and src/acpica/glue/i2c.c.
 *
 *   WSCONS. What ims reports - wscons's buttons and a motion with y
 *   counting up - goes to ps2.c's one pointer, as a USB mouse's does.
 *
 * The touchpad is POLLED: its interrupt is usually a GPIO pin, and the
 * GPIO controller is another driver. ihidev polls by itself every 10 ms
 * while a finger is down and every 200 ms otherwise, on the BSD timers
 * this file's thread runs. A precision touchpad reports as a mouse until
 * the host switches it, so ims is enough to move the pointer and click;
 * imt and its gestures are later.
 *
 * QEMU has neither the controller nor a touchpad, so the self-test
 * attaches ihidev and ims to a simulated touchpad behind a fake I2C
 * controller: the protocol, the parsers and this glue run, and dwiic
 * runs nowhere until a machine has one.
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

extern const struct cfattach dwiic_pci_ca, ihidev_ca, ims_ca;

int nowake;
struct acpi_softc *acpi_softc;

/* ---- what each device is ------------------------------------------ */

enum { K_DWIIC = 1, K_IIC, K_IHIDEV, K_IMS, K_WSMOUSE };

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

/* The wscons stand-in: the mouse driver's access ops and cookie. */
struct wsm {
    struct device dev;
    const struct wsmouse_accessops *ops;
    void *cookie;
};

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
        /* ims for a report id that is a mouse; nothing else is ported */
        struct cfdata cf;

        memset(&cf, 0, sizeof cf);
        cf.cf_attach = &ims_ca;
        cf.cf_loc[0] = IHIDEV_UNK_REPORTID;
        if (submatch ? !submatch(parent, &cf, aux)
                     : !ims_ca.ca_match(parent, &cf, aux))
            return NULL;
        return attach(&ims_ca, parent, aux, "ims", nims++, K_IMS);
    }
    if (kind == K_IMS) {
        /* the mouse attaching wscons: kept, and opened at once - which
           is what starts ihidev polling */
        struct wsmousedev_attach_args *a = aux;
        struct wsm *w = malloc(sizeof *w, M_DEVBUF, M_ZERO | M_NOWAIT);

        if (!w) return NULL;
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
static struct { int reports, dx, dy, buttons; } g_test;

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
    if (g_test_mode) {
        g_test.reports++;
        g_test.dx += dx;
        g_test.dy += -dy;
        g_test.buttons = b;
        return;
    }
    wk_input_mouse(dx, -dy, b);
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
        put16(b + 0, 30);                       /* wHIDDescLength */
        put16(b + 2, 0x0100);                   /* bcdVersion */
        put16(b + 4, sizeof t_rdesc);
        put16(b + 6, T_RDESC);
        put16(b + 8, T_INPUT);
        put16(b + 10, 6);                       /* wMaxInputLength */
        put16(b + 12, 0x0004);
        put16(b + 14, 0);
        put16(b + 16, T_CMD);
        put16(b + 18, T_DATA);
        put16(b + 20, 0x4d55);                  /* vendor, "MU" */
        put16(b + 22, 0x0001);
        put16(b + 24, 0x0001);
        return 0;
    }
    if (reg == T_RDESC) {
        memcpy(b, t_rdesc, len < sizeof t_rdesc ? len : sizeof t_rdesc);
        return 0;
    }
    return 1;
}

/*
 * Six bits: ihidev attached to the simulated touchpad, having read its
 * descriptor, powered it, reset it and read its report descriptor; ims
 * matched it as a mouse and opened it; a report - left button, 12 right
 * and 7 down - reached the pointer through the poll exactly so; the
 * empty read after it gave the buttons back up; and nothing answered at
 * an address nobody is at.
 */
void touchpad_selftest(void)
{
    static const char *const what[] = {
        "the HID descriptor and the reset", "ims, opened",
        "a report reaching the pointer", "the buttons let go",
        "the touchpad left powered", "an empty address refused",
    };
    static struct i2c_controller tag;
    struct i2c_attach_args ia;
    struct device *bus, *ih;
    unsigned bits = 0, i;
    uint32_t t0;
    uint8_t one;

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
    if (t_exec(NULL, I2C_OP_READ_WITH_STOP, 0x15, NULL, 0, &one, 1, 0))
        bits |= 1u << 5;

    g_test_mode = 0;        /* a real touchpad's reports go to the pointer */

    for (i = 0; i < 6; i++)
        if (!(bits & (1u << i))) printf("i2c: %s WRONG\n", what[i]);
    printf("i2c: selftest %s, %u of 63, %d report%s\n",
           bits == 63 ? "OK" : "WRONG", bits, g_test.reports,
           g_test.reports == 1 ? "" : "s");
}
