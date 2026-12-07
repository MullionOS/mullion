/*
 * virtio_gpu.c - the display of the virtual machine most people will run
 * this in.
 *
 * Milestone 14.5, against the public OASIS virtio 1.0 specification.
 * "The GPU" recorded that this is worth more than its position in the
 * list suggests, and why: a VBE mode is whatever the emulated BIOS
 * offers, while virtio-gpu sets its scanout to ANY size - the size the
 * boot menu asked for, or the size the host's window wants. That is the
 * whole of what this buys, and it is deliberately the whole of what it
 * does: 2D, one scanout, set once at boot. No 3D, no cursor plane, no
 * resizing while the desktop is up - Windows 3.1 laid itself out once,
 * and a desktop that changed size underneath its windows would be a
 * thing 1993 never did.
 *
 * Underneath it is the virtio transport, which is new to this project
 * and small: a device found by its PCI capabilities, a handshake over a
 * status byte, and a VIRTQUEUE - a table of buffer descriptors, a ring
 * the driver puts requests on and a ring the device puts them back on.
 * One request at a time, polled.
 *
 * **WHAT IT CHANGES ABOUT DRAWING IS ONE HOOK.** The memory everything
 * draws into stays an ordinary buffer - the backing the host copies the
 * picture from - and the host copies only when told. fb_present already
 * knew which rectangle changed, because the scaled path needed it; it
 * now tells this file too, and a TRANSFER and a FLUSH follow.
 */

#include "virtio_gpu.h"
#include "fb.h"
#include "pci.h"
#include "mem.h"
#include "io.h"
#include "serial.h"

/* Virtio PCI capability types. */
#define VIRTIO_CAP_ID       0x09
#define CAP_COMMON          1
#define CAP_NOTIFY          2
#define CAP_DEVICE          4

/* Common configuration. */
#define CC_DFSELECT         0x00
#define CC_DF               0x04
#define CC_GFSELECT         0x08
#define CC_GF               0x0C
#define CC_STATUS           0x14
#define CC_QSELECT          0x16
#define CC_QSIZE            0x18
#define CC_QENABLE          0x1C
#define CC_QNOTIFYOFF       0x1E
#define CC_QDESC            0x20
#define CC_QDRIVER          0x28
#define CC_QDEVICE          0x30

#define ST_ACK              1
#define ST_DRIVER           2
#define ST_DRIVER_OK        4
#define ST_FEATURES_OK      8
#define ST_FAILED           128

#define VIRTQ_NEXT          1
#define VIRTQ_WRITE         2

/* virtio-gpu commands and answers. */
#define CMD_GET_DISPLAY_INFO        0x0100
#define CMD_RESOURCE_CREATE_2D      0x0101
#define CMD_SET_SCANOUT             0x0103
#define CMD_RESOURCE_FLUSH          0x0104
#define CMD_TRANSFER_TO_HOST_2D     0x0105
#define CMD_RESOURCE_ATTACH_BACKING 0x0106
#define RESP_OK_NODATA              0x1100
#define RESP_OK_DISPLAY_INFO        0x1101

/* Blue, green, red, unused, in that byte order - which is a 32-bit
   0x00RRGGBB on a little-endian machine, and so exactly what this
   kernel's framebuffer already holds. */
#define FORMAT_B8G8R8X8     2

#define QSIZE               8
#define RESOURCE            1

struct vdesc  { uint64_t addr; uint32_t len; uint16_t flags, next; }
              __attribute__((packed));
struct vavail { uint16_t flags, idx, ring[QSIZE], event; }
              __attribute__((packed));
struct vused  { uint16_t flags, idx; struct { uint32_t id, len; } ring[QSIZE];
                uint16_t event; } __attribute__((packed));

struct hdr    { uint32_t type, flags; uint64_t fence; uint32_t ctx, pad; }
              __attribute__((packed));
struct rect   { uint32_t x, y, w, h; } __attribute__((packed));

static volatile uint8_t *g_common;
static volatile uint16_t *g_notify;
static volatile struct vdesc  *g_desc;
static volatile struct vavail *g_avail;
static volatile struct vused  *g_used;
static uint64_t g_desc_phys, g_avail_phys, g_used_phys;
static uint16_t g_last_used;

static uint8_t *g_req;   static uint64_t g_req_phys;    /* a page each */
static uint8_t *g_resp;  static uint64_t g_resp_phys;

static uint32_t g_w, g_h;

/* ------------------------------------------------------------------ */

static uint8_t  c8(uint32_t o)  { return *(volatile uint8_t *)(g_common + o); }
static uint16_t c16(uint32_t o) { return *(volatile uint16_t *)(g_common + o); }
static void w8(uint32_t o, uint8_t v)   { *(volatile uint8_t *)(g_common + o) = v; }
static void w16(uint32_t o, uint16_t v) { *(volatile uint16_t *)(g_common + o) = v; }
static void w32(uint32_t o, uint32_t v) { *(volatile uint32_t *)(g_common + o) = v; }
static uint32_t c32(uint32_t o) { return *(volatile uint32_t *)(g_common + o); }
static void w64(uint32_t o, uint64_t v)
{
    w32(o, (uint32_t)v);
    w32(o + 4, (uint32_t)(v >> 32));
}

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

/* A capability's BAR window, through the direct map. */
static volatile uint8_t *cap_window(struct pci_dev *dev, uint8_t cap)
{
    uint8_t  bar = pci_read8(dev, (uint8_t)(cap + 4));
    uint32_t off = pci_read32(dev, (uint8_t)(cap + 8));

    if (bar > 5 || !dev->bar[bar] || dev->bar_is_io[bar] ||
        dev->bar[bar] + off >= DIRECT_SIZE)
        return 0;
    return (volatile uint8_t *)phys_to_virt(dev->bar[bar] + off);
}

/*
 * One request and one answer: the request in a device-readable
 * descriptor, the answer in a device-writable one chained after it, the
 * head put on the available ring, the queue notified, and the used ring
 * watched until the device hands it back.
 */
static int request(uint32_t reqlen, uint32_t resplen, uint32_t want,
                   const char *what)
{
    uint32_t i;
    uint16_t idx;

    g_desc[0].addr  = g_req_phys;
    g_desc[0].len   = reqlen;
    g_desc[0].flags = VIRTQ_NEXT;
    g_desc[0].next  = 1;
    g_desc[1].addr  = g_resp_phys;
    g_desc[1].len   = resplen;
    g_desc[1].flags = VIRTQ_WRITE;
    g_desc[1].next  = 0;
    ((struct hdr *)g_resp)->type = 0;

    idx = g_avail->idx;
    g_avail->ring[idx % QSIZE] = 0;
    __asm__ volatile ("mfence" ::: "memory");
    g_avail->idx = (uint16_t)(idx + 1);
    __asm__ volatile ("mfence" ::: "memory");
    *g_notify = 0;

    for (i = 0; i < 1000000; i++) {
        if (g_used->idx != g_last_used) break;
        outb(0x80, 0);
    }
    if (g_used->idx == g_last_used) {
        kprintf("virtio-gpu: %s was never answered\n", what);
        return -1;
    }
    g_last_used = g_used->idx;
    __asm__ volatile ("" ::: "memory");

    if (((struct hdr *)g_resp)->type != want) {
        kprintf("virtio-gpu: %s answered 0x%x\n", what,
                ((struct hdr *)g_resp)->type);
        return -1;
    }
    return 0;
}

static struct hdr *begin(uint32_t type, uint32_t len)
{
    struct hdr *h = (struct hdr *)g_req;
    uint32_t i;

    for (i = 0; i < len; i++) g_req[i] = 0;
    h->type = type;
    return h;
}

/*
 * Copy a changed rectangle from the backing into the host's resource,
 * then show it. Called from fb_present, so from the message loop -
 * never from an interrupt, which is why the queue needs no lock.
 */
static void gpu_flush(uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    struct { struct hdr h; struct rect r; uint64_t offset;
             uint32_t resource, pad; } __attribute__((packed)) *t;
    struct { struct hdr h; struct rect r; uint32_t resource, pad; }
           __attribute__((packed)) *f;

    if (x >= g_w || y >= g_h) return;
    if (x + w > g_w) w = g_w - x;
    if (y + h > g_h) h = g_h - y;

    t = (void *)begin(CMD_TRANSFER_TO_HOST_2D, sizeof *t);
    t->r.x = x; t->r.y = y; t->r.w = w; t->r.h = h;
    t->offset = ((uint64_t)y * g_w + x) * 4;
    t->resource = RESOURCE;
    if (request(sizeof *t, sizeof(struct hdr), RESP_OK_NODATA,
                "transfer") < 0)
        return;

    f = (void *)begin(CMD_RESOURCE_FLUSH, sizeof *f);
    f->r.x = x; f->r.y = y; f->r.w = w; f->r.h = h;
    f->resource = RESOURCE;
    request(sizeof *f, sizeof(struct hdr), RESP_OK_NODATA, "flush");
}

/* ------------------------------------------------------------------ */

static int transport(struct pci_dev *dev)
{
    uint8_t cap = 0, common = 0, notify = 0;
    uint32_t mult = 0, i;
    void *v;

    while ((cap = pci_find_cap(dev, VIRTIO_CAP_ID, cap)) != 0) {
        uint8_t type = pci_read8(dev, (uint8_t)(cap + 3));
        if (type == CAP_COMMON && !common) common = cap;
        if (type == CAP_NOTIFY && !notify) notify = cap;
    }
    if (!common || !notify) {
        kprintf("virtio-gpu: not a modern virtio device, not used\n");
        return -1;
    }
    mult = pci_read32(dev, (uint8_t)(notify + 16));

    pci_enable(dev);
    g_common = cap_window(dev, common);
    if (!g_common || !cap_window(dev, notify)) {
        kprintf("virtio-gpu: its registers are above 4GB, not used\n");
        return -1;
    }

    /* Reset, then the handshake: we see it, we drive it, we speak only
       VIRTIO_F_VERSION_1 - feature 32 - and nothing optional. */
    w8(CC_STATUS, 0);
    for (i = 0; i < 100000 && c8(CC_STATUS); i++) outb(0x80, 0);
    w8(CC_STATUS, ST_ACK);
    w8(CC_STATUS, ST_ACK | ST_DRIVER);
    w32(CC_DFSELECT, 1);
    if (!(c32(CC_DF) & 1)) {
        kprintf("virtio-gpu: device does not offer version 1\n");
        w8(CC_STATUS, ST_FAILED);
        return -1;
    }
    w32(CC_GFSELECT, 0); w32(CC_GF, 0);
    w32(CC_GFSELECT, 1); w32(CC_GF, 1);
    w8(CC_STATUS, ST_ACK | ST_DRIVER | ST_FEATURES_OK);
    if (!(c8(CC_STATUS) & ST_FEATURES_OK)) {
        kprintf("virtio-gpu: features refused\n");
        w8(CC_STATUS, ST_FAILED);
        return -1;
    }

    /* The control queue, which is queue 0, at our size. */
    w16(CC_QSELECT, 0);
    if (c16(CC_QSIZE) < QSIZE) {
        kprintf("virtio-gpu: control queue too small\n");
        return -1;
    }
    w16(CC_QSIZE, QSIZE);
    g_desc_phys  = zpage(&v); g_desc  = (volatile struct vdesc *)v;
    g_avail_phys = zpage(&v); g_avail = (volatile struct vavail *)v;
    g_used_phys  = zpage(&v); g_used  = (volatile struct vused *)v;
    g_req_phys   = zpage(&v); g_req   = (uint8_t *)v;
    g_resp_phys  = zpage(&v); g_resp  = (uint8_t *)v;
    if (!g_desc_phys || !g_avail_phys || !g_used_phys || !g_req_phys ||
        !g_resp_phys)
        return -1;
    w64(CC_QDESC, g_desc_phys);
    w64(CC_QDRIVER, g_avail_phys);
    w64(CC_QDEVICE, g_used_phys);
    g_notify = (volatile uint16_t *)(cap_window(dev, notify) +
                                     (uint32_t)c16(CC_QNOTIFYOFF) * mult);
    w16(CC_QENABLE, 1);
    g_last_used = 0;

    w8(CC_STATUS, ST_ACK | ST_DRIVER | ST_FEATURES_OK | ST_DRIVER_OK);
    return 0;
}

/*
 * The size, in order of who has the better claim: what the boot menu
 * asked for, then what the display says it wants, then what the machine
 * booted in. Bounded, because a window the host made enormous would
 * otherwise ask for memory nothing needs.
 */
static void choose(uint32_t *w, uint32_t *h)
{
    struct { struct hdr h; struct { struct rect r; uint32_t enabled, flags; }
             pm[16]; } __attribute__((packed)) *info;

    if (fb_requested_mode(w, h)) {
        kprintf("virtio-gpu: the boot menu asked for %ux%u\n", *w, *h);
    } else {
        begin(CMD_GET_DISPLAY_INFO, sizeof(struct hdr));
        info = (void *)g_resp;
        if (request(sizeof(struct hdr), sizeof *info, RESP_OK_DISPLAY_INFO,
                    "display info") == 0 &&
            info->pm[0].enabled && info->pm[0].r.w && info->pm[0].r.h) {
            *w = info->pm[0].r.w;
            *h = info->pm[0].r.h;
            kprintf("virtio-gpu: the display asks for %ux%u\n", *w, *h);
        } else {
            *w = fb_phys_width();
            *h = fb_phys_height();
            kprintf("virtio-gpu: no size from the display, keeping %ux%u\n",
                    *w, *h);
        }
    }
    if (*w < 640) *w = 640;
    if (*h < 480) *h = 480;
    if (*w > 3840) *w = 3840;
    if (*h > 2160) *h = 2160;
    *w &= ~1u;
}

void virtio_gpu_init(void)
{
    struct pci_dev *dev = pci_find(0x1AF4, 0x1050);
    uint32_t w, h, frames;
    uint64_t backing;

    if (!dev) return;
    if (transport(dev) < 0) return;
    choose(&w, &h);

    frames = (w * h * 4 + PAGE_SIZE - 1) / PAGE_SIZE;
    backing = phys_alloc(frames, MEM_4GB);
    if (!backing) {
        kprintf("virtio-gpu: no %u contiguous frames for %ux%u, keeping the "
                "firmware's mode\n", frames, w, h);
        return;
    }
    {
        uint32_t i, *p = (uint32_t *)phys_to_virt(backing);
        for (i = 0; i < w * h; i++) p[i] = 0;
    }

    {
        struct { struct hdr h; uint32_t resource, format, width, height; }
               __attribute__((packed)) *c = (void *)begin(
                   CMD_RESOURCE_CREATE_2D, sizeof *c);
        c->resource = RESOURCE; c->format = FORMAT_B8G8R8X8;
        c->width = w; c->height = h;
        if (request(sizeof *c, sizeof(struct hdr), RESP_OK_NODATA,
                    "create resource") < 0)
            return;
    }
    {
        struct { struct hdr h; uint32_t resource, n;
                 uint64_t addr; uint32_t len, pad; }
               __attribute__((packed)) *a = (void *)begin(
                   CMD_RESOURCE_ATTACH_BACKING, sizeof *a);
        a->resource = RESOURCE; a->n = 1;
        a->addr = backing; a->len = frames * PAGE_SIZE;
        if (request(sizeof *a, sizeof(struct hdr), RESP_OK_NODATA,
                    "attach backing") < 0)
            return;
    }
    {
        struct { struct hdr h; struct rect r; uint32_t scanout, resource; }
               __attribute__((packed)) *s = (void *)begin(
                   CMD_SET_SCANOUT, sizeof *s);
        s->r.w = w; s->r.h = h;
        s->scanout = 0; s->resource = RESOURCE;
        if (request(sizeof *s, sizeof(struct hdr), RESP_OK_NODATA,
                    "set scanout") < 0)
            return;
    }

    /*
     * The panel is the backing now. It is below 4GB and identity mapped
     * in the kernel's address space, which is what fb_init's address
     * has always been - the firmware's framebuffer was too.
     */
    g_w = w; g_h = h;
    if (fb_init((uint32_t)backing, w * 4, w, h, 32) < 0) return;
    fb_set_flush(gpu_flush);
    kprintf("virtio-gpu: scanout 0 is %ux%u, %u frames of backing\n",
            w, h, frames);
}
