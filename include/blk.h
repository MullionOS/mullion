#ifndef BLK_H
#define BLK_H

#include "types.h"

/*
 * Block devices: the bottom of the storage stack.
 *
 * Everything above this reads 512-byte sectors from something with a
 * length, and knows nothing about how they arrive. ATA PIO is what fills
 * it in now because it is the least code that can read a real sector;
 * AHCI is what a machine built this decade actually presents, and the
 * point of this interface is that AHCI can replace ata.c without a single
 * caller noticing.
 *
 * A partition is a block device too - a device plus an offset - so the
 * filesystem drivers never learn what a partition is. That is the same
 * trick the VFS plays one layer up.
 */

#define BLK_SECTOR     512
/* Eight until the first real machine, whose disk and the stick it booted
   from are ten devices between them - partitions count, and a hybrid
   ISO carries five. */
#define BLK_MAX_DEVS   32
#define BLK_NAME_LEN   16

struct blk_dev;

struct blk_ops {
    /* Read count sectors starting at lba. Returns 0 on success. */
    int (*read)(struct blk_dev *d, uint64_t lba, uint32_t count, void *buf);

    /*
     * Write count sectors starting at lba. A device that leaves this
     * null is read-only, and that is a better guarantee than a flag:
     * there is no code path to clear, so nothing can enable writing by
     * accident.
     */
    int (*write)(struct blk_dev *d, uint64_t lba, uint32_t count,
                 const void *buf);

    /*
     * Push the device's own write cache to the medium. A drive
     * acknowledges a write long before the platter has it, so without
     * this a power loss after a successful write still loses the data.
     */
    int (*flush)(struct blk_dev *d);
};

struct blk_dev {
    int                  in_use;
    char                 name[BLK_NAME_LEN];
    const struct blk_ops *ops;

    uint64_t             sectors;   /* length, in BLK_SECTOR units */
    void                *priv;      /* the driver's own handle     */

    /* A partition: the device it sits on, and where it starts. Null
       parent means this is a whole disk. */
    struct blk_dev      *parent;
    uint64_t             start;
};

void            blk_init(void);
struct blk_dev *blk_register(const char *name, const struct blk_ops *ops,
                             uint64_t sectors, void *priv);

/* A partition of an existing device, registered as a device in its own
   right. Bounds are checked once, here, rather than on every read. */
struct blk_dev *blk_partition(struct blk_dev *parent, const char *name,
                              uint64_t start, uint64_t sectors);

/* A device gone, and its sectors out of the cache. */
void            blk_unregister(struct blk_dev *d);
int             blk_count(void);
struct blk_dev *blk_at(int index);
struct blk_dev *blk_by_name(const char *name);

/*
 * The only way anything reads. Bounds-checked against the device length
 * and translated down through however many partitions deep it sits.
 */
int blk_read(struct blk_dev *d, uint64_t lba, uint32_t count, void *buf);

/*
 * And the only way anything writes, on exactly the same terms. The
 * bounds check matters more here: a read past the end of a partition
 * returns somebody else's data, and a write past it destroys theirs.
 */
int blk_write(struct blk_dev *d, uint64_t lba, uint32_t count,
              const void *buf);
int blk_flush(struct blk_dev *d);

/*
 * Commands issued, sectors moved and milliseconds spent in the drivers,
 * since boot - so that a program's start can say how much of it was the
 * disk, which on a USB stick is most of it. See winexec.c.
 */
void blk_stats(uint32_t *cmds, uint32_t *sectors, uint32_t *ms);

/* Single-sector reads answered from the cache rather than a device. */
uint32_t blk_cache_hits(void);

/* Whether this device can be written at all, asked before anything
   mounts read-write rather than discovered at the first write. */
int blk_can_write(struct blk_dev *d);

/* A read longer than one driver command, against the same sectors read
   singly: 1 passed, 0 failed, -1 no window on this disk could tell. */
int  blk_check_long_read(struct blk_dev *d, uint32_t chunk);

void ata_init(void);
void ahci_init(void);
void nvme_init(void);

#endif
