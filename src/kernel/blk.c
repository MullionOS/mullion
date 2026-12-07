/*
 * blk.c - the block device table.
 *
 * Small on purpose. Its whole job is to be the one place a sector read
 * goes through, so that bounds checking happens once and partitions are
 * not a special case anywhere above it.
 */

#include "blk.h"
#include "kalloc.h"
#include "serial.h"
#include "timer.h"
#include "io.h"

/* Every command, and the time spent in them - see blk_stats. */
static uint32_t g_cmds, g_sectors, g_ms;

void blk_stats(uint32_t *cmds, uint32_t *sectors, uint32_t *ms)
{
    if (cmds)    *cmds = g_cmds;
    if (sectors) *sectors = g_sectors;
    if (ms)      *ms = g_ms;
}

static struct blk_dev g_devs[BLK_MAX_DEVS];

static void str_copy(char *dst, const char *src, int max)
{
    int i = 0;

    if (!src) { dst[0] = 0; return; }
    for (; i < max - 1 && src[i]; i++) dst[i] = src[i];
    dst[i] = 0;
}

static int str_eq(const char *a, const char *b)
{
    while (*a && *b && *a == *b) { a++; b++; }
    return *a == *b;
}

void blk_init(void)
{
    int i;

    for (i = 0; i < BLK_MAX_DEVS; i++) g_devs[i].in_use = 0;
}

struct blk_dev *blk_register(const char *name, const struct blk_ops *ops,
                             uint64_t sectors, void *priv)
{
    int i;

    for (i = 0; i < BLK_MAX_DEVS; i++) {
        if (g_devs[i].in_use) continue;

        g_devs[i].in_use  = 1;
        g_devs[i].ops     = ops;
        g_devs[i].sectors = sectors;
        g_devs[i].priv    = priv;
        g_devs[i].parent  = NULL;
        g_devs[i].start   = 0;
        str_copy(g_devs[i].name, name, BLK_NAME_LEN);

        kprintf("blk: %s, %lu sectors, %lu MB\n",
                g_devs[i].name, sectors, sectors / 2048);
        return &g_devs[i];
    }

    kprintf("blk: device table full, dropping %s\n", name ? name : "(null)");
    return NULL;
}

struct blk_dev *blk_partition(struct blk_dev *parent, const char *name,
                              uint64_t start, uint64_t sectors)
{
    struct blk_dev *d;

    if (!parent) return NULL;

    /*
     * Refuse a partition that does not fit rather than trusting a table
     * that may be damaged. A partition table is the least trustworthy
     * data on a disk: it is what a failed install leaves half-written.
     */
    if (start >= parent->sectors || sectors == 0 ||
        start + sectors > parent->sectors) {
        kprintf("blk: %s runs past the end of %s, ignored\n",
                name, parent->name);
        return NULL;
    }

    d = blk_register(name, parent->ops, sectors, parent->priv);
    if (!d) return NULL;

    d->parent = parent;
    d->start  = start;
    return d;
}

int blk_count(void)
{
    int i, n = 0;

    for (i = 0; i < BLK_MAX_DEVS; i++) if (g_devs[i].in_use) n++;
    return n;
}

struct blk_dev *blk_at(int index)
{
    int i, n = 0;

    for (i = 0; i < BLK_MAX_DEVS; i++) {
        if (!g_devs[i].in_use) continue;
        if (n++ == index) return &g_devs[i];
    }
    return NULL;
}

struct blk_dev *blk_by_name(const char *name)
{
    int i;

    for (i = 0; i < BLK_MAX_DEVS; i++)
        if (g_devs[i].in_use && str_eq(g_devs[i].name, name))
            return &g_devs[i];
    return NULL;
}

/*
 * Bounds-check, then walk down through however many partitions deep this
 * sits. Nothing above here ever learns that a partition exists, and the
 * check happens once rather than in every caller.
 *
 * Shared by read and write on purpose. A partition whose bounds were
 * checked one way and not the other is the bug that ends with somebody's
 * neighbouring filesystem overwritten.
 */
static struct blk_dev *blk_resolve(struct blk_dev *d, uint64_t lba,
                                   uint32_t count, const char *what,
                                   uint64_t *abs)
{
    struct blk_dev *p;

    if (lba + count > d->sectors) {
        kprintf("blk: %s %s at %lu+%u is past %lu sectors\n",
                d->name, what, lba, count, d->sectors);
        return NULL;
    }

    *abs = lba;
    for (p = d; p->parent; p = p->parent)
        *abs += p->start;

    return p;
}

/*
 * **ONE SECTOR AT A TIME IS WHAT THE FILE SYSTEM ASKS FOR, AND MOSTLY
 * THE SAME ONES.** Directory lookups, FAT entries and a program's small
 * reads through DOS handles are all single sectors, and Word 6 starting
 * read 2370 of them of which 653 were different - one directory sector
 * 447 times. On a USB stick every one is a command of three transfers,
 * which is seconds, and there was no cache under the file system at all.
 *
 * So single-sector reads are cached here, 4096 sectors in sets of eight.
 * Longer reads - a file's data in runs, see fat.c - go to the device
 * and are not kept, because they would push out exactly the sectors
 * worth keeping. Writes go to the device as before and then UPDATE any
 * sector they cover, or drop it if the write failed, so a cached copy is
 * never older than the disk. Keyed by the whole device and its absolute
 * sector, so two partitions cannot alias.
 */
#define BC_SETS 512
#define BC_WAYS 8

struct bc_ent {
    struct blk_dev *dev;
    uint64_t        lba;
    uint32_t        used;
};

static struct bc_ent g_bc[BC_SETS][BC_WAYS];
static uint8_t       g_bc_data[BC_SETS][BC_WAYS][BLK_SECTOR];
static uint32_t      g_bc_clock, g_bc_hits;

static unsigned bc_set(const struct blk_dev *dev, uint64_t lba)
{
    return (unsigned)((lba ^ (lba >> 9) ^ ((uint64_t)(unsigned long)dev >> 6)) % BC_SETS);
}

static int bc_find(const struct blk_dev *dev, uint64_t lba, unsigned *way)
{
    unsigned s = bc_set(dev, lba), w;

    for (w = 0; w < BC_WAYS; w++)
        if (g_bc[s][w].dev == dev && g_bc[s][w].lba == lba) {
            *way = w;
            return (int)s;
        }
    return -1;
}

static void copy512(void *d, const void *s)
{
    uint64_t *a = (uint64_t *)d;
    const uint64_t *b = (const uint64_t *)s;
    int i;

    for (i = 0; i < BLK_SECTOR / 8; i++) a[i] = b[i];
}

/* What the device holds at `lba` - kept, replacing the set's oldest. */
static void bc_put(struct blk_dev *dev, uint64_t lba, const void *src)
{
    unsigned s, w, way;
    int f;
    uint64_t fl = irq_save();

    f = bc_find(dev, lba, &way);
    if (f >= 0) {
        s = (unsigned)f;
    } else {
        s = bc_set(dev, lba);
        way = 0;
        for (w = 0; w < BC_WAYS; w++) {
            if (!g_bc[s][w].dev) { way = w; break; }
            if (g_bc[s][w].used < g_bc[s][way].used) way = w;
        }
        g_bc[s][way].dev = dev;
        g_bc[s][way].lba = lba;
    }
    g_bc[s][way].used = ++g_bc_clock;
    copy512(g_bc_data[s][way], src);
    irq_restore(fl);
}

static int bc_get(struct blk_dev *dev, uint64_t lba, void *dst)
{
    unsigned way;
    int s;
    uint64_t fl = irq_save();

    s = bc_find(dev, lba, &way);
    if (s >= 0) {
        g_bc[s][way].used = ++g_bc_clock;
        copy512(dst, g_bc_data[s][way]);
        g_bc_hits++;
    }
    irq_restore(fl);
    return s >= 0;
}

/* After a write: what it covered is now `src`, or unknown if it failed. */
static void bc_wrote(struct blk_dev *dev, uint64_t lba, uint32_t count,
                     const void *src, int ok)
{
    uint32_t i;

    for (i = 0; i < count; i++) {
        unsigned way;
        int s;
        uint64_t fl = irq_save();

        s = bc_find(dev, lba + i, &way);
        if (s >= 0) {
            if (ok) copy512(g_bc_data[s][way],
                            (const uint8_t *)src + (size_t)i * BLK_SECTOR);
            else    g_bc[s][way].dev = NULL;
        }
        irq_restore(fl);
    }
}

uint32_t blk_cache_hits(void)
{
    return g_bc_hits;
}

/*
 * A device that goes away - a disk image taken out, see imgdev.c - and
 * its sectors out of the cache with it: the slot is reused, so the next
 * device has the same address and would otherwise be served this one's.
 */
void blk_unregister(struct blk_dev *d)
{
    unsigned s, w;
    uint64_t fl;

    if (!d || !d->in_use) return;
    fl = irq_save();
    for (s = 0; s < BC_SETS; s++)
        for (w = 0; w < BC_WAYS; w++)
            if (g_bc[s][w].dev == d) g_bc[s][w].dev = NULL;
    irq_restore(fl);
    d->in_use = 0;
}

int blk_read(struct blk_dev *d, uint64_t lba, uint32_t count, void *buf)
{
    uint64_t abs;
    struct blk_dev *p;

    if (!d || !buf || !count) return -1;

    p = blk_resolve(d, lba, count, "read", &abs);
    if (!p) return -1;

    if (count == 1 && bc_get(p, abs, buf)) return 0;

    {
        uint32_t t0 = timer_ms();
        int r = p->ops->read(p, abs, count, buf);

        g_ms += timer_ms() - t0;
        g_cmds++;
        g_sectors += count;
        if (r == 0 && count == 1) bc_put(p, abs, buf);
        return r;
    }
}

int blk_can_write(struct blk_dev *d)
{
    struct blk_dev *p;

    if (!d) return 0;
    for (p = d; p->parent; p = p->parent)
        ;
    return p->ops && p->ops->write ? 1 : 0;
}

int blk_write(struct blk_dev *d, uint64_t lba, uint32_t count,
              const void *buf)
{
    uint64_t abs;
    struct blk_dev *p;

    if (!d || !buf || !count) return -1;

    p = blk_resolve(d, lba, count, "write", &abs);
    if (!p) return -1;

    if (!p->ops->write) {
        kprintf("blk: %s is read-only\n", d->name);
        return -1;
    }

    {
        uint32_t t0 = timer_ms();
        int r = p->ops->write(p, abs, count, buf);

        g_ms += timer_ms() - t0;
        g_cmds++;
        g_sectors += count;
        bc_wrote(p, abs, count, buf, r == 0);
        return r;
    }
}

int blk_flush(struct blk_dev *d)
{
    struct blk_dev *p;

    if (!d) return -1;
    for (p = d; p->parent; p = p->parent)
        ;

    if (!p->ops->flush) return 0;       /* nothing to push */
    {
        uint32_t t0 = timer_ms();
        int r = p->ops->flush(p);

        g_ms += timer_ms() - t0;
        g_cmds++;
        return r;
    }
}

/*
 * **A READ LONGER THAN THE DRIVER MOVES IN ONE COMMAND**, which nothing
 * above blk.h ever issues - a FAT driver asks for a cluster at a time -
 * so a driver's chunking loop is otherwise reached by nothing. 14.1
 * wrote this inside ahci.c and 14.2 needed the same question asked of
 * NVMe, which makes it the block layer's: one check, every driver.
 *
 * `chunk` is the driver's own command size in sectors. The read is
 * chunk + 72 sectors, compared with the same sectors read one at a
 * time - and **only over a window whose second chunk is SEEN to differ
 * from its first**, because 14.1's first version read the zeroed gap
 * before a partition and a loop that re-read its first chunk agreed with
 * it perfectly. Odd starts come first, so a driver whose device block is
 * larger than a sector is asked about a read that does not begin on one.
 *
 * Returns 1 if it passed, 0 if it failed, -1 if no window on this disk
 * could tell, which a caller reports as not tried rather than as passed.
 */
int blk_check_long_read(struct blk_dev *d, uint32_t chunk)
{
    uint32_t n = chunk + 72, k, s;
    uint8_t *whole, *single;
    uint64_t starts[5];
    int c, result = -1;

    if (!d || chunk == 0 || d->sectors < (uint64_t)n + 4096) return -1;

    whole  = (uint8_t *)kalloc((size_t)n * BLK_SECTOR);
    single = (uint8_t *)kalloc((size_t)n * BLK_SECTOR);

    starts[0] = 3; starts[1] = 2051; starts[2] = 0; starts[3] = 2048;
    starts[4] = d->sectors / 2;

    for (c = 0; whole && single && c < 5 && result < 0; c++) {
        uint64_t from = starts[c];
        int ok = 1, differs = 0;

        for (s = 0; s < n && ok; s++)
            ok = blk_read(d, from + s, 1, single + (size_t)s * BLK_SECTOR) == 0;
        if (!ok) continue;

        for (k = 0; k < 72u * BLK_SECTOR && !differs; k++)
            if (single[k] != single[(size_t)chunk * BLK_SECTOR + k])
                differs = 1;
        if (!differs) continue;

        result = blk_read(d, from, n, whole) == 0;
        for (k = 0; result && k < n * BLK_SECTOR; k++)
            if (whole[k] != single[k]) {
                kprintf("blk: %s: byte %u of a %u-sector read from %lu "
                        "differs from the same read one sector at a time\n",
                        d->name, k, n, from);
                result = 0;
            }
    }

    if (whole)  kfree(whole);
    if (single) kfree(single);
    return result;
}
