/*
 * usbmsd.c - a USB stick, as a block device.
 *
 * Written so that the debug boot can write its whole log back to the
 * stick it booted from. The first real machine has no serial port, and a
 * log painted on the screen and photographed is a log read through a
 * camera: what is wanted is the file. So this is the USB Mass Storage
 * class's BULK-ONLY TRANSPORT, with the handful of SCSI commands a disk
 * needs - against the public class specification and SCSI's own - and
 * nothing more: no UAS, no CBI, no logical unit beyond the first.
 *
 * Bulk-only is three stages per command, each a bulk transfer: a 31-byte
 * COMMAND BLOCK WRAPPER out, the data in whichever direction the command
 * moves it, and a 13-byte COMMAND STATUS WRAPPER in. The wrapper carries
 * a tag the status must echo, which is how a status that belongs to some
 * other command is told apart from this one's.
 *
 * What it presents is a `blk_dev` of 512-byte sectors, named usb0 and
 * upwards, so part.c and the VFS find its partitions and volumes the way
 * they find a SATA disk's. A device whose blocks are not 512 bytes is
 * named and refused: no stick on hand has one, and nvme.c's
 * read-modify-write is the shape to borrow if one ever turns up.
 */

#include "usb.h"
#include "usbmsd.h"
#include "blk.h"
#include "serial.h"
#include "part.h"
#include "vfs.h"
#include "filemgr.h"

#define MSD_MAX         4
#define CBW_SIG         0x43425355u     /* "USBC" */
#define CSW_SIG         0x53425355u     /* "USBS" */
/* Sectors per READ(10) or WRITE(10). The data stage is carried in
   USB_BULK_MAX pieces by `bot`, so a command may be larger than one
   transfer, and fewer commands is what a stick is fast at: each costs a
   CBW and a CSW. 64K is well inside what every stick accepts. */
#define CHUNK_SECTORS   128

struct msd {
    struct usb_dev *d;
    int             iface;
    int             ep_in, ep_out;  /* ep_in carries 0x80 */
    uint32_t        tag;
    uint32_t        blocks;
    struct blk_dev *blk;
    int             used;
    int             gone;       /* unplugged: every transfer refused */
    int             fresh;      /* attached, its partitions not mounted */
    int             leaving;    /* unplugged, volumes still to let go of */
};

static struct msd g_msd[MSD_MAX];
static int        g_nmsd;

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* A stalled endpoint, on both sides: CLEAR_FEATURE(ENDPOINT_HALT) on the
   device, then the controller's own idea of it reset to match. */
static void clear_halt(struct msd *m, int ep)
{
    m->d->ops->control(m->d, 0x02, 1, 0, (uint16_t)ep, 0, "clear halt");
    m->d->ops->bulk_reset(m->d, ep);
}

/*
 * RESET RECOVERY, which the class specification prescribes for a status
 * that cannot be trusted: the class-specific reset, then both endpoints
 * cleared. After it the device is waiting for a fresh wrapper.
 */
static void reset_recovery(struct msd *m)
{
    kprintf("usb: stick reset recovery\n");
    m->d->ops->control(m->d, 0x21, 0xFF, 0, (uint16_t)m->iface, 0,
                       "mass storage reset");
    clear_halt(m, m->ep_in);
    clear_halt(m, m->ep_out);
}

/*
 * One command, all three stages. Answers 0 for a command that passed, 1
 * for one the device FAILED - a check condition, which REQUEST SENSE
 * explains - and -1 for a transport that broke.
 */
static int bot(struct msd *m, const uint8_t *cb, int cblen, void *data,
               uint32_t len, int in)
{
    const struct usb_hc_ops *ops = m->d->ops;
    uint8_t cbw[31], csw[13];
    uint32_t tag = ++m->tag;
    int i, r;

    for (i = 0; i < 31; i++) cbw[i] = 0;
    put32(cbw, CBW_SIG);
    put32(cbw + 4, tag);
    put32(cbw + 8, len);
    cbw[12] = in ? 0x80 : 0x00;
    cbw[13] = 0;                            /* logical unit 0 */
    cbw[14] = (uint8_t)cblen;
    for (i = 0; i < cblen; i++) cbw[15 + i] = cb[i];

    if (ops->bulk(m->d, m->ep_out, cbw, 31) != 31) {
        reset_recovery(m);
        return -1;
    }

    /* The data stage, in pieces the controller can carry. A short read
       ends it: the device moved what it had, and the status says how
       much was left over. A stall ends it too, and is cleared before the
       status is read - the status is still owed. */
    if (len) {
        uint32_t done = 0;
        int ep = in ? m->ep_in : m->ep_out;

        while (done < len) {
            uint32_t n = len - done;
            if (n > USB_BULK_MAX) n = USB_BULK_MAX;
            r = ops->bulk(m->d, ep, (uint8_t *)data + done, n);
            if (r == USB_STALL) { clear_halt(m, ep); break; }
            if (r < 0) { reset_recovery(m); return -1; }
            done += (uint32_t)r;
            if ((uint32_t)r < n) break;
        }
    }

    r = ops->bulk(m->d, m->ep_in, csw, 13);
    if (r == USB_STALL) {
        clear_halt(m, m->ep_in);
        r = ops->bulk(m->d, m->ep_in, csw, 13);
    }
    if (r != 13 || get32(csw) != CSW_SIG || get32(csw + 4) != tag) {
        kprintf("usb: stick status unreadable (%d bytes)\n", r);
        reset_recovery(m);
        return -1;
    }
    if (csw[12] == 0) return 0;
    if (csw[12] == 1) return 1;
    reset_recovery(m);                      /* a phase error */
    return -1;
}

static void sense(struct msd *m, const char *what)
{
    uint8_t cb[6] = { 0x03, 0, 0, 0, 18, 0 }, s[18];
    int i;

    for (i = 0; i < 18; i++) s[i] = 0;
    if (bot(m, cb, 6, s, 18, 1) == 0)
        kprintf("usb: stick %s: sense key %x, code %02x/%02x\n", what,
                (uint32_t)(s[2] & 0x0F), (uint32_t)s[12], (uint32_t)s[13]);
}

static int rw10(struct msd *m, int write, uint32_t lba, uint32_t count,
                void *buf)
{
    uint8_t cb[10];
    int r;

    cb[0] = write ? 0x2A : 0x28;
    cb[1] = 0;
    cb[2] = (uint8_t)(lba >> 24); cb[3] = (uint8_t)(lba >> 16);
    cb[4] = (uint8_t)(lba >> 8);  cb[5] = (uint8_t)lba;
    cb[6] = 0;
    cb[7] = (uint8_t)(count >> 8); cb[8] = (uint8_t)count;
    cb[9] = 0;
    r = bot(m, cb, 10, buf, count * BLK_SECTOR, !write);
    if (r == 1) sense(m, write ? "write" : "read");
    return r == 0 ? 0 : -1;
}

/* ------------------------------------------------------------------ */

static int msd_read(struct blk_dev *b, uint64_t lba, uint32_t count,
                    void *buf)
{
    struct msd *m = (struct msd *)b->priv;

    if (m->gone) return -1;
    while (count) {
        uint32_t n = count > CHUNK_SECTORS ? CHUNK_SECTORS : count;
        if (rw10(m, 0, (uint32_t)lba, n, buf) < 0) return -1;
        lba += n;
        count -= n;
        buf = (uint8_t *)buf + n * BLK_SECTOR;
    }
    return 0;
}

static int msd_write(struct blk_dev *b, uint64_t lba, uint32_t count,
                     const void *buf)
{
    struct msd *m = (struct msd *)b->priv;

    if (m->gone) return -1;
    while (count) {
        uint32_t n = count > CHUNK_SECTORS ? CHUNK_SECTORS : count;
        if (rw10(m, 1, (uint32_t)lba, n, (void *)buf) < 0) return -1;
        lba += n;
        count -= n;
        buf = (const uint8_t *)buf + n * BLK_SECTOR;
    }
    return 0;
}

/* SYNCHRONIZE CACHE. Plenty of sticks refuse it, having no cache they
   will admit to; that is an answer rather than a failure. */
static int msd_flush(struct blk_dev *b)
{
    struct msd *m = (struct msd *)b->priv;
    uint8_t cb[10] = { 0x35, 0, 0, 0, 0, 0, 0, 0, 0, 0 };

    if (m->gone) return -1;
    (void)bot(m, cb, 10, 0, 0, 0);
    return 0;
}

static const struct blk_ops g_msd_ops = { msd_read, msd_write, msd_flush };

/* ------------------------------------------------------------------ */

int usbmsd_find(const uint8_t *c, int len, int *iface, int *ep_in,
                int *mps_in, int *ep_out, int *mps_out)
{
    int i = 0, cur = -1;

    *ep_in = *ep_out = 0;
    while (i + 2 <= len && c[i] >= 2) {
        if (c[i + 1] == 4 && i + 9 <= len) {
            if (cur >= 0 && *ep_in && *ep_out) break;
            cur = -1;
            *ep_in = *ep_out = 0;
            /* Mass storage, SCSI transparent command set, bulk-only. */
            if (c[i + 5] == 8 && c[i + 6] == 6 && c[i + 7] == 0x50)
                cur = c[i + 2];
        } else if (c[i + 1] == 5 && i + 7 <= len && cur >= 0) {
            if ((c[i + 3] & 3) == 2) {
                int mps = (c[i + 4] | (c[i + 5] << 8)) & 0x7FF;
                if (c[i + 2] & 0x80) { *ep_in = c[i + 2]; *mps_in = mps; }
                else                 { *ep_out = c[i + 2]; *mps_out = mps; }
            }
        }
        i += c[i];
    }
    if (cur >= 0 && *ep_in && *ep_out) { *iface = cur; return 0; }
    return -1;
}

void usbmsd_attach(struct usb_dev *d, uint8_t cfgval, int iface,
                   int ep_in, int mps_in, int ep_out, int mps_out)
{
    struct msd *m;
    uint8_t cb[10], buf[36];
    char name[BLK_NAME_LEN], vendor[25];
    uint32_t bsize;
    int i, r = -1;

    if (!d->ops->bulk_open) {
        kprintf("usb: this controller has no bulk transfers\n");
        return;
    }
    for (i = 0; i < MSD_MAX; i++) if (!g_msd[i].used) break;
    if (i == MSD_MAX) {
        kprintf("usb: a fifth stick, which this does not hold\n");
        return;
    }
    m = &g_msd[i];
    {
        int b;
        for (b = 0; b < (int)sizeof *m; b++) ((uint8_t *)m)[b] = 0;
    }
    if (i >= g_nmsd) g_nmsd = i + 1;
    m->d = d;
    m->iface = iface;
    m->ep_in = ep_in;
    m->ep_out = ep_out;
    m->tag = 0;
    d->cls = m;

    if (d->ops->control(d, 0x00, 9, cfgval, 0, 0, "set configuration") < 0 ||
        d->ops->bulk_open(d, ep_in, mps_in) < 0 ||
        d->ops->bulk_open(d, ep_out, mps_out) < 0) {
        kprintf("usb: stick endpoints would not open\n");
        return;
    }

    /* INQUIRY: who it says it is, which is what the log names. */
    for (i = 0; i < 10; i++) cb[i] = 0;
    cb[0] = 0x12; cb[4] = 36;
    for (i = 0; i < 36; i++) buf[i] = 0;
    if (bot(m, cb, 6, buf, 36, 1) != 0) {
        kprintf("usb: stick did not answer INQUIRY\n");
        return;
    }
    for (i = 0; i < 24; i++) {
        char ch = (char)buf[8 + i];
        vendor[i] = (ch >= 0x20 && ch < 0x7F) ? ch : ' ';
    }
    vendor[24] = 0;

    /* TEST UNIT READY until it is: a stick reports a unit attention
       after a reset, and some take a moment to spin up a controller
       that has nothing to spin. */
    for (i = 0; i < 20; i++) {
        uint8_t z[6] = { 0, 0, 0, 0, 0, 0 };
        r = bot(m, z, 6, 0, 0, 0);
        if (r == 0) break;
        if (r == 1) sense(m, "not ready");
        usb_udelay(100000);
    }
    if (r != 0) {
        kprintf("usb: stick \"%s\" never became ready\n", vendor);
        return;
    }

    for (i = 0; i < 10; i++) cb[i] = 0;
    cb[0] = 0x25;
    if (bot(m, cb, 10, buf, 8, 1) != 0) {
        kprintf("usb: stick \"%s\" would not say its capacity\n", vendor);
        return;
    }
    m->blocks = be32(buf) + 1;
    bsize = be32(buf + 4);
    if (bsize != BLK_SECTOR) {
        kprintf("usb: stick \"%s\" has %u-byte blocks, refused\n",
                vendor, bsize);
        return;
    }

    name[0] = 'u'; name[1] = 's'; name[2] = 'b';
    name[3] = (char)('0' + (int)(m - g_msd)); name[4] = 0;
    m->blk = blk_register(name, &g_msd_ops, m->blocks, m);
    if (!m->blk) {
        kprintf("usb: no room for %s in the block device table\n", name);
        d->cls = 0;
        return;
    }
    m->used = 1;
    m->fresh = 1;
    kprintf("usb: %s is \"%s\", %u sectors, %u MB\n", name, vendor,
            m->blocks, m->blocks / 2048);
}

/* ------------------------------------------------------------------ */

/*
 * PLUG AND PLAY, December 2026. A stick plugged in after the boot is
 * mounted here rather than by vfs_mount_all, which ran once; one pulled
 * out has its volumes let go of - at once, or when the last file open
 * on them is closed, because a volume with an open file cannot be
 * unmounted under its holder. Until then every transfer to it is
 * refused, which is what a stick that is not there would answer anyway.
 */
static void finish_leaving(struct msd *m)
{
    int i;

    if (vfs_unmount_disk(m->blk) > 0) return;       /* still open */
    for (i = 0; i < blk_count(); i++) {
        struct blk_dev *p = blk_at(i);
        if (p && p->in_use && p->parent == m->blk) blk_unregister(p);
    }
    kprintf("usb: %s let go of\n", m->blk->name);
    blk_unregister(m->blk);
    m->blk = 0;
    m->leaving = 0;
    m->used = 0;
    filemgr_drives_changed();
}

void usbmsd_detach(struct usb_dev *d)
{
    struct msd *m = (struct msd *)d->cls;

    d->cls = 0;
    if (!m || !m->used) return;
    m->gone = 1;
    m->fresh = 0;
    m->d = 0;
    m->leaving = 1;
    if (vfs_unmount_disk(m->blk) > 0)
        kprintf("usb: %s was unplugged with a file open on it; its drive "
                "stays until that file is closed\n", m->blk->name);
    finish_leaving(m);
}

void usbmsd_boot_done(void)
{
    int i;

    for (i = 0; i < g_nmsd; i++) g_msd[i].fresh = 0;
}

void usbmsd_hot(void)
{
    int i, n;

    for (i = 0; i < g_nmsd; i++) {
        struct msd *m = &g_msd[i];

        if (m->leaving) finish_leaving(m);
        if (!m->used || !m->fresh) continue;
        m->fresh = 0;
        part_scan(m->blk);
        n = vfs_mount_disk(m->blk);
        kprintf("usb: %s plugged in, %d volume(s) mounted\n", m->blk->name, n);
        if (n) filemgr_drives_changed();
    }
}
