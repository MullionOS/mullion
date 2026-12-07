/*
 * ata.c - ATA PIO, read only.
 *
 * The least code that can read a real sector. Polled rather than
 * interrupt driven, one sector per command, and no DMA: this runs a
 * handful of times at boot to mount a volume, and every clever thing that
 * could be done here is a thing that can go wrong in a way that looks
 * like a filesystem bug.
 *
 * AHCI is what a machine built this decade actually presents, and is the
 * eventual replacement. Nothing above blk.h will notice when it arrives.
 */

#include "blk.h"
#include "io.h"
#include "serial.h"

/* Two buses, two drives each. */
#define ATA_PRIMARY     0x1F0
#define ATA_SECONDARY   0x170
#define ATA_CTRL(base)  ((base) + 0x206)

#define ATA_DATA        0
#define ATA_ERROR       1
#define ATA_SECCOUNT    2
#define ATA_LBA_LOW     3
#define ATA_LBA_MID     4
#define ATA_LBA_HIGH    5
#define ATA_DRIVE       6
#define ATA_STATUS      7
#define ATA_COMMAND     7

#define ST_ERR          0x01
#define ST_DRQ          0x08
#define ST_DF           0x20
#define ST_DRDY         0x40
#define ST_BSY          0x80

#define CMD_READ_PIO    0x20
#define CMD_READ_PIO48  0x24
#define CMD_WRITE_PIO   0x30
#define CMD_WRITE_PIO48 0x34
#define CMD_FLUSH       0xE7
#define CMD_FLUSH48     0xEA
#define CMD_IDENTIFY    0xEC

#define MAX_DRIVES      4

struct ata_drive {
    uint16_t base;
    int      slave;
    int      lba48;
};

static struct ata_drive g_drives[MAX_DRIVES];
static int              g_ndrives;

/*
 * The status port needs 400ns to settle after a drive select or a
 * command, and the documented way to wait is to read the alternate status
 * four times. Reading the ordinary status port would clear the interrupt
 * as a side effect, which is why it is the alternate one.
 */
static void ata_delay(uint16_t base)
{
    inb(ATA_CTRL(base));
    inb(ATA_CTRL(base));
    inb(ATA_CTRL(base));
    inb(ATA_CTRL(base));
}

/* Wait for BSY to clear. Bounded, because a drive that never answers must
   not hang the boot.

   **THE BOUND IS A COUNT, AND IT WAS TOO SMALL FOR AN EMULATED DRIVE.**
   100000 status reads timed out on DOOM.EXE's WAD reads in 18.3 with BSY
   still set - status 0xd0, which is the "seen once, not resolved" line
   12.4 recorded - because QEMU completes a read on its own thread and a
   busy guest can outrun it. It is a count rather than a time because the
   callers may have interrupts off, so the clock does not move; the loop
   still ends the moment the drive is ready, so a larger bound costs a
   drive that works nothing. */
#define ATA_SPIN 20000000

static int ata_wait_ready(uint16_t base)
{
    int i;

    for (i = 0; i < ATA_SPIN; i++) {
        uint8_t st = inb(base + ATA_STATUS);
        if (!(st & ST_BSY)) return 0;
    }
    return -1;
}

/* Wait for DRQ, reporting an error the drive raised instead of spinning
   on it: ERR and DRQ are mutually exclusive and waiting for the wrong one
   is how a failed read becomes a hang. */
static int ata_wait_drq(uint16_t base)
{
    int i;

    for (i = 0; i < ATA_SPIN; i++) {
        uint8_t st = inb(base + ATA_STATUS);

        if (st & (ST_ERR | ST_DF)) return -1;
        if (!(st & ST_BSY) && (st & ST_DRQ)) return 0;
    }
    return -1;
}

static void ata_select(uint16_t base, int slave, uint8_t lba_high_nibble)
{
    outb(base + ATA_DRIVE,
         (uint8_t)(0xE0 | (slave ? 0x10 : 0x00) | (lba_high_nibble & 0x0F)));
    ata_delay(base);
}

/*
 * Address one sector and issue a command against it. Shared by read and
 * write, because the register dance is identical and only the opcode
 * differs - and because getting LBA48's double-write order right once is
 * better than getting it right twice.
 */
static int ata_issue(struct ata_drive *drv, uint64_t at,
                     uint8_t cmd28, uint8_t cmd48)
{
    if (ata_wait_ready(drv->base) < 0) {
        kprintf("ata: drive busy before command at %lu\n", at);
        return -1;
    }

    if (drv->lba48) {
        /*
         * LBA48 writes each register twice, high byte first. The drive
         * latches the previous value into a shadow register, so the
         * order is not optional.
         */
        ata_select(drv->base, drv->slave, 0);
        outb(drv->base + ATA_SECCOUNT, 0);
        outb(drv->base + ATA_LBA_LOW,  (uint8_t)(at >> 24));
        outb(drv->base + ATA_LBA_MID,  (uint8_t)(at >> 32));
        outb(drv->base + ATA_LBA_HIGH, (uint8_t)(at >> 40));
        outb(drv->base + ATA_SECCOUNT, 1);
        outb(drv->base + ATA_LBA_LOW,  (uint8_t)(at));
        outb(drv->base + ATA_LBA_MID,  (uint8_t)(at >> 8));
        outb(drv->base + ATA_LBA_HIGH, (uint8_t)(at >> 16));
        outb(drv->base + ATA_COMMAND,  cmd48);
    } else {
        if (at > 0x0FFFFFFFull) {
            kprintf("ata: %lu is past what LBA28 can address\n", at);
            return -1;
        }
        ata_select(drv->base, drv->slave, (uint8_t)(at >> 24));
        outb(drv->base + ATA_SECCOUNT, 1);
        outb(drv->base + ATA_LBA_LOW,  (uint8_t)(at));
        outb(drv->base + ATA_LBA_MID,  (uint8_t)(at >> 8));
        outb(drv->base + ATA_LBA_HIGH, (uint8_t)(at >> 16));
        outb(drv->base + ATA_COMMAND,  cmd28);
    }

    return 0;
}

static int ata_read_sectors(struct blk_dev *d, uint64_t lba, uint32_t count,
                            void *buf)
{
    struct ata_drive *drv = (struct ata_drive *)d->priv;
    uint16_t *out = (uint16_t *)buf;
    uint32_t s;

    if (!drv) return -1;

    for (s = 0; s < count; s++) {
        uint64_t at = lba + s;
        int i;

        if (ata_issue(drv, at, CMD_READ_PIO, CMD_READ_PIO48) < 0) return -1;

        if (ata_wait_drq(drv->base) < 0) {
            kprintf("ata: read error at sector %lu, status 0x%02x\n",
                    at, (uint32_t)inb(drv->base + ATA_STATUS));
            return -1;
        }

        for (i = 0; i < BLK_SECTOR / 2; i++)
            *out++ = inw(drv->base + ATA_DATA);
    }

    return 0;
}

/*
 * The mirror of the read, with one asymmetry that matters: after the
 * last word goes out the drive is still moving it, and the next command
 * must not be issued until BSY clears. On a read the DRQ wait at the top
 * of the next sector happens to cover that; on a write there is nothing
 * to wait for unless it is waited for explicitly, and skipping it
 * corrupts the sector after the one just written rather than the one
 * that failed.
 */
static int ata_write_sectors(struct blk_dev *d, uint64_t lba, uint32_t count,
                             const void *buf)
{
    struct ata_drive *drv = (struct ata_drive *)d->priv;
    const uint16_t *in = (const uint16_t *)buf;
    uint32_t s;

    if (!drv) return -1;

    for (s = 0; s < count; s++) {
        uint64_t at = lba + s;
        uint8_t  st;
        int i;

        if (ata_issue(drv, at, CMD_WRITE_PIO, CMD_WRITE_PIO48) < 0) return -1;

        if (ata_wait_drq(drv->base) < 0) {
            kprintf("ata: write refused at sector %lu, status 0x%02x\n",
                    at, (uint32_t)inb(drv->base + ATA_STATUS));
            return -1;
        }

        for (i = 0; i < BLK_SECTOR / 2; i++)
            outw(drv->base + ATA_DATA, *in++);

        if (ata_wait_ready(drv->base) < 0) {
            kprintf("ata: drive stuck after write at %lu\n", at);
            return -1;
        }

        st = inb(drv->base + ATA_STATUS);
        if (st & (ST_ERR | ST_DF)) {
            kprintf("ata: write error at sector %lu, status 0x%02x\n",
                    at, (uint32_t)st);
            return -1;
        }
    }

    return 0;
}

/*
 * A drive acknowledges a write as soon as it has the data in its own
 * cache, which is long before the platter does. FLUSH CACHE is what
 * makes the difference, and it is a separate command rather than a flag
 * on the write.
 */
static int ata_flush_cache(struct blk_dev *d)
{
    struct ata_drive *drv = (struct ata_drive *)d->priv;

    if (!drv) return -1;

    if (ata_wait_ready(drv->base) < 0) return -1;
    ata_select(drv->base, drv->slave, 0);
    outb(drv->base + ATA_COMMAND, drv->lba48 ? CMD_FLUSH48 : CMD_FLUSH);
    ata_delay(drv->base);

    if (ata_wait_ready(drv->base) < 0) {
        kprintf("ata: cache flush did not complete\n");
        return -1;
    }
    return 0;
}

static const struct blk_ops g_ata_ops = {
    ata_read_sectors, ata_write_sectors, ata_flush_cache
};

/*
 * IDENTIFY, which is also how a drive is detected: an empty channel reads
 * back status 0, and a device that is not plain ATA - ATAPI, mostly -
 * announces itself by putting a signature in the LBA mid and high
 * registers rather than answering.
 */
static void ata_probe(uint16_t base, int slave, int index)
{
    uint16_t id[256];
    uint64_t sectors;
    uint8_t  st;
    char     name[BLK_NAME_LEN];
    int      i;

    ata_select(base, slave, 0);
    outb(base + ATA_SECCOUNT, 0);
    outb(base + ATA_LBA_LOW,  0);
    outb(base + ATA_LBA_MID,  0);
    outb(base + ATA_LBA_HIGH, 0);
    outb(base + ATA_COMMAND,  CMD_IDENTIFY);
    ata_delay(base);

    /*
     * Nothing on this channel reads back 0. NO CHANNEL AT ALL reads
     * back 0xFF, which is a floating bus - and that is the target
     * machine, whose SATA controller is AHCI with no legacy ports
     * behind it. Without this the BSY bit in 0xFF is waited out four
     * times per boot.
     */
    st = inb(base + ATA_STATUS);
    if (st == 0 || st == 0xFF) return;

    if (ata_wait_ready(base) < 0) return;

    if (inb(base + ATA_LBA_MID) || inb(base + ATA_LBA_HIGH)) {
        /* ATAPI or SATA answering an ATA question. Not ours to read. */
        return;
    }

    if (ata_wait_drq(base) < 0) return;

    for (i = 0; i < 256; i++) id[i] = inw(base + ATA_DATA);

    /* Word 83 bit 10 says LBA48 is supported; words 100-103 hold its
       sector count, and 60-61 hold LBA28's. */
    if (id[83] & (1 << 10)) {
        sectors = (uint64_t)id[100]
                | ((uint64_t)id[101] << 16)
                | ((uint64_t)id[102] << 32)
                | ((uint64_t)id[103] << 48);
        g_drives[index].lba48 = 1;
    } else {
        sectors = (uint64_t)id[60] | ((uint64_t)id[61] << 16);
        g_drives[index].lba48 = 0;
    }

    if (!sectors) return;

    g_drives[index].base  = base;
    g_drives[index].slave = slave;

    name[0] = 'h'; name[1] = 'd'; name[2] = (char)('a' + index); name[3] = 0;
    blk_register(name, &g_ata_ops, sectors, &g_drives[index]);
}

void ata_init(void)
{
    g_ndrives = 0;

    ata_probe(ATA_PRIMARY,   0, g_ndrives++);
    ata_probe(ATA_PRIMARY,   1, g_ndrives++);
    ata_probe(ATA_SECONDARY, 0, g_ndrives++);
    ata_probe(ATA_SECONDARY, 1, g_ndrives++);

    if (!blk_count()) kprintf("ata: no legacy IDE drives\n");
}
