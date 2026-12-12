/*
 * part.c - MBR and GPT partition tables.
 *
 * A disk from the era is MBR; a disk out of a machine built this decade
 * is GPT. Both have to work, and the output of both is the same thing: a
 * block device per partition, registered so that nothing above ever finds
 * out which kind of table it came from.
 *
 * A partition table is the least trustworthy data on a disk - it is what
 * a failed install leaves half-written - so everything here is bounded
 * and refuses rather than believes.
 */

#include "blk.h"
#include "part.h"
#include "serial.h"

#define MBR_SIG_OFF     0x1FE
#define MBR_TABLE_OFF   0x1BE
#define MBR_ENTRIES     4
#define MBR_ENTRY_SIZE  16

#define TYPE_EMPTY      0x00
#define TYPE_EXTENDED   0x05
#define TYPE_EXT_LBA    0x0F
#define TYPE_GPT_PROT   0xEE

#define GPT_HEADER_LBA  1
/*
 * 128 is the specification's MINIMUM, not a ceiling, and was this cap
 * until the boot stick: xorriso sizes a hybrid ISO's table to fill the
 * gap in front of the first partition and writes 176. The cap only
 * bounds a walk that reads a sector per entry, so it can be generous.
 */
#define GPT_MAX_ENTRIES 1024

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const uint8_t *p)
{
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

/* "diskNpM", built by hand because there is no sprintf down here. */
static void part_name(char *out, const char *disk, int index)
{
    int i = 0;

    while (disk[i] && i < BLK_NAME_LEN - 4) { out[i] = disk[i]; i++; }
    out[i++] = 'p';
    if (index >= 10) out[i++] = (char)('0' + index / 10);
    out[i++] = (char)('0' + index % 10);
    out[i] = 0;
}

/* ------------------------------------------------------------------ */

static int scan_gpt(struct blk_dev *disk)
{
    uint8_t sector[BLK_SECTOR];
    uint64_t entry_lba;
    uint32_t n, entry_size, i;
    int found = 0;

    if (blk_read(disk, GPT_HEADER_LBA, 1, sector) < 0) return 0;

    if (sector[0] != 'E' || sector[1] != 'F' || sector[2] != 'I' ||
        sector[3] != ' ' || sector[4] != 'P' || sector[5] != 'A' ||
        sector[6] != 'R' || sector[7] != 'T') {
        kprintf("part: %s has a protective MBR but no GPT header\n",
                disk->name);
        return 0;
    }

    entry_lba  = rd64(sector + 72);
    n          = rd32(sector + 80);
    entry_size = rd32(sector + 84);

    if (!entry_size || entry_size > BLK_SECTOR || n > GPT_MAX_ENTRIES) {
        kprintf("part: %s GPT claims %u entries of %u bytes, refusing\n",
                disk->name, n, entry_size);
        return 0;
    }

    kprintf("part: %s GPT, %u entries at lba %lu\n", disk->name, n, entry_lba);

    for (i = 0; i < n; i++) {
        uint64_t off = (uint64_t)i * entry_size;
        const uint8_t *e;
        uint64_t first, last;
        char name[BLK_NAME_LEN];
        int j, empty = 1;

        /* One sector at a time, re-read per entry. Slow and obviously
           correct, and this runs a handful of times at boot. */
        if (blk_read(disk, entry_lba + off / BLK_SECTOR, 1, sector) < 0)
            break;
        e = sector + (off % BLK_SECTOR);

        /* An all-zero type GUID means the slot is unused. */
        for (j = 0; j < 16; j++) if (e[j]) { empty = 0; break; }
        if (empty) continue;

        first = rd64(e + 32);
        last  = rd64(e + 40);
        if (last < first) continue;

        part_name(name, disk->name, found + 1);
        if (blk_partition(disk, name, first, last - first + 1))
            found++;
    }

    return found;
}

/* ------------------------------------------------------------------ */

static int scan_mbr(struct blk_dev *disk)
{
    uint8_t sector[BLK_SECTOR];
    int i, found = 0;

    if (blk_read(disk, 0, 1, sector) < 0) return 0;

    if (rd16(sector + MBR_SIG_OFF) != 0xAA55) {
        kprintf("part: %s has no partition table signature\n", disk->name);
        return 0;
    }

    /*
     * A GPT disk carries a protective MBR: one entry of type 0xEE
     * covering the whole disk, there so that a tool which only
     * understands MBR sees the disk as full rather than as empty and
     * offers to partition it. Finding one means the real table is a GPT.
     */
    for (i = 0; i < MBR_ENTRIES; i++) {
        const uint8_t *e = sector + MBR_TABLE_OFF + i * MBR_ENTRY_SIZE;
        if (e[4] == TYPE_GPT_PROT) return scan_gpt(disk);
    }

    for (i = 0; i < MBR_ENTRIES; i++) {
        const uint8_t *e = sector + MBR_TABLE_OFF + i * MBR_ENTRY_SIZE;
        uint8_t  type  = e[4];
        uint32_t start = rd32(e + 8);
        uint32_t count = rd32(e + 12);
        char name[BLK_NAME_LEN];

        if (type == TYPE_EMPTY || !count) continue;

        if (type == TYPE_EXTENDED || type == TYPE_EXT_LBA) {
            /* An extended partition is a linked list of further tables.
               Nothing needs one yet, and pretending to understand it
               would be worse than saying so. */
            kprintf("part: %s entry %d is extended, not followed\n",
                    disk->name, i + 1);
            continue;
        }

        part_name(name, disk->name, found + 1);
        kprintf("part: %s entry %d type 0x%02x at %u, %u sectors\n",
                disk->name, i + 1, (uint32_t)type, start, count);

        if (blk_partition(disk, name, start, count))
            found++;
    }

    return found;
}

/* ------------------------------------------------------------------ */

/* One disk, plugged in after the boot scanned the rest. */
void part_scan(struct blk_dev *disk)
{
    scan_mbr(disk);
}

void part_scan_all(void)
{
    int i, n;

    /*
     * blk_count() grows as partitions are registered, so the list of
     * whole disks is taken once up front. Walking a table that is being
     * appended to while you walk it is how a scan finds its own output.
     */
    struct blk_dev *disks[BLK_MAX_DEVS];
    int ndisks = 0;

    n = blk_count();
    for (i = 0; i < n; i++) {
        struct blk_dev *d = blk_at(i);
        if (d && !d->parent && ndisks < BLK_MAX_DEVS) disks[ndisks++] = d;
    }

    for (i = 0; i < ndisks; i++)
        scan_mbr(disks[i]);
}
