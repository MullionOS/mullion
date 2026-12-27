/*
 * fat.c - FAT12, FAT16 and FAT32. FAT16 and FAT32 are writable.
 *
 * One driver for all three, because they are one filesystem with three
 * widths of table. The distinction is not a flag anywhere on the disk:
 * it is the COUNT OF CLUSTERS, and the thresholds are exact rather than
 * approximate. Fewer than 4085 clusters is FAT12; fewer than 65525 is
 * FAT16; otherwise FAT32. Getting that wrong by one produces a filesystem
 * that mounts and then reads the wrong sectors.
 *
 * What FAT32 changes beyond the table width is the root directory: on
 * FAT12 and FAT16 it is a fixed run of sectors before the data area and
 * has a fixed size, and on FAT32 it is an ordinary cluster chain like any
 * other directory. Everything else is shared.
 *
 * Long filenames are read here, but only so that OUR OWN code can see
 * them. Win16 has no way to express one, and the 8.3 name lives in the
 * ordinary directory entry, so a driver that ignored the long entries
 * entirely would still be a working filesystem for 16-bit code. That is
 * by design in VFAT, and it is why FAT32 support costs Win16 nothing.
 *
 * WRITING, added in milestone 12.4, applies to FAT16 and FAT32 only.
 * FAT12 is refused, and deliberately: its only difference that matters
 * here is that an entry can straddle a sector boundary, which makes
 * every table update a read-modify-write across two sectors for the sake
 * of floppies that nothing in this project needs to write. Refusing is
 * the rule this codebase already follows for anything not implemented.
 *
 * Long names are written as well as read, which is the symmetric half of
 * the decision in "Storage and filesystems": a File Manager that can
 * show a long name and not create one would be a strange thing. Win16
 * still cannot see one, because dosfs.c still reads only the short name
 * and there is no path between the two.
 */

#include "vfs.h"
#include "rtc.h"
#include "serial.h"

#define FAT12 12
#define FAT16 16
#define FAT32 32

#define ATTR_LFN        0x0F
#define DIR_ENTRY_SIZE  32
#define DIR_FREE        0xE5
#define DIR_END         0x00
#define FAT_RUN_MAX     128     /* sectors one read command may cover */

#define LFN_LAST        0x40
#define LFN_SEQ_MASK    0x1F
#define LFN_MAX_SEQ     20

/* One short entry plus at most twenty long ones, which is the longest
   run of slots a single name can occupy. */
#define DIR_SLOTS_MAX   (LFN_MAX_SEQ + 1)
#define SLOTS_PER_SECTOR (BLK_SECTOR / DIR_ENTRY_SIZE)

struct fat_vol {
    int             used;       /* a slot, given back when a volume goes */
    struct blk_dev *dev;

    int      type;              /* 12, 16 or 32 */
    uint32_t bytes_per_sector;
    uint32_t sectors_per_cluster;
    uint32_t reserved;
    uint32_t num_fats;
    uint32_t root_entries;      /* FAT12/16 only */
    uint32_t fat_sectors;
    uint32_t total_sectors;

    uint32_t fat_start;         /* first FAT sector */
    uint32_t root_start;        /* FAT12/16: first root sector */
    uint32_t root_sectors;      /* FAT12/16: how many */
    uint32_t data_start;        /* first data sector */
    uint32_t clusters;          /* count of data clusters */
    uint32_t root_cluster;      /* FAT32 only */

    uint32_t fsinfo_sector;     /* FAT32 only, 0 when there is none */
    uint32_t next_free;         /* where the next allocation scan starts */
    int      writable;

    /*
     * **ONE SECTOR OF THE TABLE, KEPT.** Every lookup read a sector, and
     * a cluster chain is walked one lookup at a time, so a seek to the
     * end of a four megabyte WAD was a thousand disk reads - which DOOM
     * does for every lump in 18.3. Consecutive clusters share a table
     * sector, so one is enough; fat_put forgets it.
     */
    uint8_t  fcache[512];
    uint32_t fcache_lba;        /* 0 means empty: sector 0 is never FAT */
    int      fdirty;            /* fcache holds entries not yet written */

    /* Free clusters: counted once, on the first question, and kept by
       fat_put from then on - a recount scans the whole table. */
    int      free_known;
    uint32_t free_count;
};

/* One volume for now. A second would need the mount to allocate, and
   nothing yet has two filesystems it wants open at once. */
#define MAX_VOLS 16
static struct fat_vol g_vols[MAX_VOLS];

/* ------------------------------------------------------------------ */

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static char up(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

static int name_eq(const char *a, const char *b)
{
    while (*a && *b) {
        if (up(*a) != up(*b)) return 0;
        a++; b++;
    }
    return *a == *b;
}

/* ------------------------------------------------------------------ */

static int fat_mount(struct vfs_mount *m)
{
    uint8_t s[BLK_SECTOR];
    struct fat_vol *v;
    uint32_t root_sectors, data_sectors;
    int i;

    for (i = 0; i < MAX_VOLS && g_vols[i].used; i++) ;
    if (i == MAX_VOLS) return -1;
    if (blk_read(m->dev, 0, 1, s) < 0) return -1;

    v = &g_vols[i];

    v->bytes_per_sector    = rd16(s + 11);
    v->sectors_per_cluster = s[13];
    v->reserved            = rd16(s + 14);
    v->num_fats            = s[16];
    v->root_entries        = rd16(s + 17);
    v->fat_sectors         = rd16(s + 22);
    v->total_sectors       = rd16(s + 19);

    if (!v->total_sectors) v->total_sectors = rd32(s + 32);
    if (!v->fat_sectors)   v->fat_sectors   = rd32(s + 36);

    /*
     * Sanity before arithmetic. Every one of these has been seen wrong on
     * a volume that was not FAT at all, and dividing by a zero sectors
     * per cluster is a fault rather than a refusal.
     */
    if (v->bytes_per_sector != BLK_SECTOR) return -1;
    if (!v->sectors_per_cluster || !v->num_fats || !v->reserved) return -1;
    if (!v->fat_sectors || !v->total_sectors) return -1;
    if (v->sectors_per_cluster > 128) return -1;

    root_sectors = ((v->root_entries * DIR_ENTRY_SIZE)
                    + (BLK_SECTOR - 1)) / BLK_SECTOR;

    v->fat_start    = v->reserved;
    v->root_start   = v->fat_start + v->num_fats * v->fat_sectors;
    v->root_sectors = root_sectors;
    v->data_start   = v->root_start + root_sectors;

    if (v->data_start >= v->total_sectors) return -1;

    data_sectors = v->total_sectors - v->data_start;
    v->clusters  = data_sectors / v->sectors_per_cluster;

    /*
     * The one rule that decides everything. These constants are exact and
     * come from the specification; they are not approximations of "about
     * 4000" and "about 65000", and a volume near a boundary reads as the
     * wrong filesystem if they are rounded.
     */
    if (v->clusters < 4085)       v->type = FAT12;
    else if (v->clusters < 65525) v->type = FAT16;
    else                          v->type = FAT32;

    v->root_cluster = (v->type == FAT32) ? rd32(s + 44) : 0;
    if (v->type == FAT32 && v->root_cluster < 2) return -1;

    /*
     * FAT12 is refused for writing rather than implemented. Its one
     * relevant difference is the straddling table entry, which turns
     * every allocation into a read-modify-write across two sectors, and
     * the only FAT12 volumes are floppies that nothing here writes.
     */
    v->writable  = (v->type != FAT12) && blk_can_write(m->dev);
    m->read_only = !v->writable;

    v->next_free     = 2;
    v->fcache_lba    = 0;
    v->fdirty        = 0;
    v->fsinfo_sector = 0;
    if (v->type == FAT32) {
        uint32_t fs = rd16(s + 48);
        if (fs && fs < v->reserved) v->fsinfo_sector = fs;
    }

    /* The volume label, from the boot sector: offset 43 on FAT32,
       offset 39 on FAT12/16. It is also a directory entry, but this is
       where mkfs puts it and it is enough to name a drive. */
    {
        const uint8_t *lab = s + ((v->type == FAT32) ? 71 : 43);
        int j = 10;

        for (i = 0; i < 11; i++) m->label[i] = (char)lab[i];
        m->label[11] = 0;
        while (j >= 0 && m->label[j] == ' ') m->label[j--] = 0;
    }

    /*
     * **AND THE ROOT DIRECTORY'S LABEL ENTRY WINS**, because that is the
     * one Windows writes: renaming a stick in Explorer changes the entry
     * and leaves the boot sector saying what it said before - NO NAME,
     * often. Read from the boot sector alone, a stick its owner had
     * labelled MULLION stayed a stranger's, and read-only. The entry is
     * looked for in the root's first sectors, where every tool puts it.
     */
    {
        uint32_t lba = (v->type == FAT32)
            ? v->data_start + (v->root_cluster - 2) * v->sectors_per_cluster
            : v->root_start;
        uint32_t n = (v->type == FAT32) ? v->sectors_per_cluster : v->root_sectors;
        uint32_t k;
        int done = 0;

        if (n > 8) n = 8;
        for (k = 0; k < n && !done; k++) {
            int e;

            if (blk_read(m->dev, lba + k, 1, s) < 0) break;
            for (e = 0; e < BLK_SECTOR / DIR_ENTRY_SIZE; e++) {
                const uint8_t *d = s + e * DIR_ENTRY_SIZE;
                int j = 10;

                if (d[0] == 0) { done = 1; break; }
                if (d[0] == 0xE5 || (d[11] & 0x0F) == 0x0F || !(d[11] & 0x08))
                    continue;
                for (i = 0; i < 11; i++) m->label[i] = (char)d[i];
                m->label[11] = 0;
                while (j >= 0 && m->label[j] == ' ') m->label[j--] = 0;
                done = 1;
                break;
            }
        }
    }

    /*
     * **A VOLUME THIS PROJECT DID NOT BUILD IS FOREIGN**, unless the boot
     * menu's command line says `rw=all`. It was READ-ONLY from the first
     * boot on real silicon, October 2026, when every boot put two
     * scratch files in the root of the first FAT volume it found - on
     * that laptop its own system partition. December 2026 kept the
     * protection and moved it: a person copying their logs to their own
     * stick was refused, which cannot be a File Manager's default. So the
     * volume is writable and marked, and vfs.c keeps the system's own
     * writes off it.
     */
    if (v->writable && !vfs_foreign_writes() && !vfs_label_is_ours(m->label))
        m->foreign = 1;

    v->dev  = m->dev;
    v->used = 1;
    m->priv = v;

    kprintf("fat: FAT%d on %s, %u clusters of %u sectors, data at %u\n",
            v->type, m->dev->name, v->clusters,
            v->sectors_per_cluster, v->data_start);
    return 0;
}

/* ------------------------------------------------------------------ */

/* Where a cluster's entry sits in the table: byte offset from the start
   of the first FAT. */
static uint32_t fat_offset(struct fat_vol *v, uint32_t cluster)
{
    switch (v->type) {
    case FAT12: return cluster + (cluster / 2);     /* 1.5 bytes */
    case FAT16: return cluster * 2;
    default:    return cluster * 4;
    }
}

/*
 * **THE TABLE SECTOR IS WRITTEN BACK, NOT THROUGH.** Every entry fat_put
 * changed used to be read and written straight away, in every copy of the
 * table - so a file growing by a cluster cost four single-sector writes,
 * and a 1.9 MB recording 2000 of them. A USB stick is slow at small
 * scattered writes, and on the first notebook that write took long enough
 * to be switched off as a hang; QEMU's disk hid it completely. The sector
 * being changed is kept in fcache and written to every copy once, when
 * the table moves to another sector or the operation that changed it
 * returns - which every one that can does, through the wrappers at the
 * bottom of this file, so nothing outside an operation ever sees a
 * difference.
 */
static int fat_table_flush(struct fat_vol *v)
{
    uint32_t i;

    if (!v->fdirty) return 0;
    for (i = 0; i < v->num_fats; i++)
        if (blk_write(v->dev, v->fcache_lba + i * v->fat_sectors, 1,
                      v->fcache) < 0)
            return -1;
    v->fdirty = 0;
    return 0;
}

/* The raw table entry for a cluster, or 0xFFFFFFFF if it cannot be read.
   End-of-chain markers come back as themselves; interpreting them is
   fat_next's job. */
static uint32_t fat_get(struct fat_vol *v, uint32_t cluster)
{
    uint8_t s[BLK_SECTOR];
    uint32_t offset = fat_offset(v, cluster);
    uint32_t sector = v->fat_start + offset / BLK_SECTOR;
    uint32_t within = offset % BLK_SECTOR;

    if (cluster < 2 || cluster >= v->clusters + 2) return 0xFFFFFFFFu;
    if (v->fcache_lba == sector && v->type != FAT12) {
        uint32_t k;
        for (k = 0; k < BLK_SECTOR; k++) s[k] = v->fcache[k];
    } else {
        uint32_t k;
        if (fat_table_flush(v) < 0) return 0xFFFFFFFFu;
        if (blk_read(v->dev, sector, 1, s) < 0) return 0xFFFFFFFFu;
        for (k = 0; k < BLK_SECTOR; k++) v->fcache[k] = s[k];
        v->fcache_lba = sector;
    }

    if (v->type == FAT12) {
        uint16_t pair;

        /*
         * A FAT12 entry can straddle a sector boundary, because 1.5 bytes
         * per entry does not divide 512. The second byte then lives in
         * the next sector and has to be fetched separately - this is the
         * detail that makes FAT12 worth more code than FAT16, and the
         * reason FAT12 is not written.
         */
        if (within == BLK_SECTOR - 1) {
            uint8_t s2[BLK_SECTOR];
            if (blk_read(v->dev, sector + 1, 1, s2) < 0) return 0xFFFFFFFFu;
            pair = (uint16_t)(s[within] | (s2[0] << 8));
        } else {
            pair = (uint16_t)(s[within] | (s[within + 1] << 8));
        }

        return (cluster & 1) ? (uint32_t)(pair >> 4)
                             : (uint32_t)(pair & 0x0FFF);
    }

    if (v->type == FAT16) return rd16(s + within);
    return rd32(s + within) & 0x0FFFFFFFu;
}

/* The end-of-chain value to store, which is width-dependent. */
static uint32_t fat_eoc(struct fat_vol *v)
{
    return (v->type == FAT16) ? 0xFFFFu : 0x0FFFFFFFu;
}

/*
 * Write one table entry, into EVERY copy of the FAT. Updating only the
 * first leaves a volume that reads correctly here and is diagnosed as
 * damaged by anything that compares the copies, which is most repair
 * tools and some drivers.
 */
static int fat_put(struct fat_vol *v, uint32_t cluster, uint32_t val)
{
    uint32_t offset = fat_offset(v, cluster);
    uint32_t within = offset % BLK_SECTOR;
    uint32_t sector = v->fat_start + offset / BLK_SECTOR;
    uint8_t *s = v->fcache;

    if (!v->writable || v->type == FAT12) return -1;
    if (cluster < 2 || cluster >= v->clusters + 2) return -1;

    /* The first copy's sector, in the cache; fat_table_flush writes it to
       every copy - see there. */
    if (v->fcache_lba != sector) {
        if (fat_table_flush(v) < 0) return -1;
        v->fcache_lba = 0;
        if (blk_read(v->dev, sector, 1, s) < 0) return -1;
        v->fcache_lba = sector;
    }

    if (v->type == FAT16) {
        uint32_t was = rd16(s + within);
        wr16(s + within, (uint16_t)val);
        if (v->free_known) {
            if (!was && (val & 0xFFFF)) v->free_count--;
            if (was && !(val & 0xFFFF)) v->free_count++;
        }
    } else {
        /* The top four bits of a FAT32 entry are reserved and must be
           preserved, not zeroed. */
        uint32_t old = rd32(s + within);
        wr32(s + within, (old & 0xF0000000u) | (val & 0x0FFFFFFFu));
        if (v->free_known) {
            if (!(old & 0x0FFFFFFFu) && (val & 0x0FFFFFFFu)) v->free_count--;
            if ((old & 0x0FFFFFFFu) && !(val & 0x0FFFFFFFu)) v->free_count++;
        }
    }
    v->fdirty = 1;
    return 0;
}

/* The next cluster in a chain, or 0 when the chain ends or is damaged. */
static uint32_t fat_next(struct fat_vol *v, uint32_t cluster)
{
    uint32_t val = fat_get(v, cluster);

    if (val == 0xFFFFFFFFu && v->type != FAT32) return 0;

    if (v->type == FAT12) { if (val >= 0x0FF8) return 0; }
    else if (v->type == FAT16) { if (val >= 0xFFF8) return 0; }
    else { if (val >= 0x0FFFFFF8) return 0; }

    if (val < 2 || val >= v->clusters + 2) return 0;
    return val;
}

/*
 * FSInfo carries a free-cluster count and a hint at where to look next.
 * Keeping the count correct across every allocation and free is more
 * code and more ways to be quietly wrong, so this writes the value the
 * specification provides for exactly this case: 0xFFFFFFFF, meaning
 * unknown. Whoever mounts the volume next pays for one rescan, which is
 * a far better trade than a count that lies.
 */
static void fat_fsinfo_invalidate(struct fat_vol *v)
{
    uint8_t s[BLK_SECTOR];

    if (v->type != FAT32 || !v->fsinfo_sector) return;
    if (blk_read(v->dev, v->fsinfo_sector, 1, s) < 0) return;
    if (rd32(s) != 0x41615252u || rd32(s + 484) != 0x61417272u) return;

    wr32(s + 488, 0xFFFFFFFFu);
    wr32(s + 492, v->next_free);
    blk_write(v->dev, v->fsinfo_sector, 1, s);
}

/*
 * Take a free cluster, mark it as the end of a chain, and link it onto
 * prev when there is one. Marking it before linking matters: a crash
 * between the two leaves an orphaned cluster, where the other order
 * leaves a chain running into whatever the free cluster held.
 */
static uint32_t fat_alloc(struct fat_vol *v, uint32_t prev)
{
    uint32_t c, end = v->clusters + 2;
    uint32_t found = 0;

    if (!v->writable) return 0;

    /* From the hint, then from the start. A free-cluster bitmap is the
       obvious improvement and is not worth it while the only writer is
       a File Manager and a self-check. */
    for (c = v->next_free; c < end; c++)
        if (fat_get(v, c) == 0) { found = c; break; }

    if (!found)
        for (c = 2; c < v->next_free && c < end; c++)
            if (fat_get(v, c) == 0) { found = c; break; }

    if (!found) {
        kprintf("fat: no free clusters\n");
        return 0;
    }

    if (fat_put(v, found, fat_eoc(v)) != 0) return 0;
    if (prev && fat_put(v, prev, found) != 0) return 0;

    v->next_free = found + 1;
    return found;
}

static void fat_free_chain(struct fat_vol *v, uint32_t first)
{
    uint32_t c = first;
    uint32_t guard = 0;

    while (c >= 2 && c < v->clusters + 2 && guard++ <= v->clusters) {
        uint32_t next = fat_next(v, c);
        if (fat_put(v, c, 0) != 0) return;
        if (c < v->next_free) v->next_free = c;
        c = next;
    }
}

static uint32_t cluster_sector(struct fat_vol *v, uint32_t cluster)
{
    return v->data_start + (cluster - 2) * v->sectors_per_cluster;
}

/*
 * A freshly allocated cluster holds whatever the last file to own it
 * left behind. For file data that does not matter, because the size in
 * the directory entry bounds what is read. For a DIRECTORY it matters
 * completely: the old contents would be read as entries.
 */
static int fat_zero_cluster(struct fat_vol *v, uint32_t cluster)
{
    uint8_t s[BLK_SECTOR];
    uint32_t base = cluster_sector(v, cluster);
    uint32_t i;

    for (i = 0; i < BLK_SECTOR; i++) s[i] = 0;

    for (i = 0; i < v->sectors_per_cluster; i++)
        if (blk_write(v->dev, base + i, 1, s) < 0) return -1;

    return 0;
}

/* ------------------------------------------------------------------ */

/* "HELLO   TXT" as stored becomes "HELLO.TXT". */
static void short_name(const uint8_t *e, char *out)
{
    int i, n = 0;

    for (i = 0; i < 8 && e[i] != ' '; i++) out[n++] = (char)e[i];
    if (e[8] != ' ') {
        out[n++] = '.';
        for (i = 8; i < 11 && e[i] != ' '; i++) out[n++] = (char)e[i];
    }
    out[n] = 0;
}

/*
 * A long filename is spread backwards across the entries that PRECEDE the
 * short one, five characters in the first slot, six in the middle, two at
 * the end, all UTF-16. Only the low byte is kept here: this is a 1993
 * shell and there is nothing that could draw the rest.
 */
static void lfn_chars(const uint8_t *e, char *out13)
{
    static const int off[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
    int i;

    for (i = 0; i < 13; i++) {
        uint16_t c = rd16(e + off[i]);
        out13[i] = (c == 0 || c == 0xFFFF) ? 0 : (char)(c & 0xFF);
    }
}

/* ------------------------------------------------------------------ */

/* Where one 32-byte slot physically is, which is what an update needs. */
struct dir_slot {
    uint32_t lba;
    int      slot;
};

struct dir_iter {
    struct fat_vol *v;
    uint32_t cluster;       /* 0 means the fixed FAT12/16 root */
    uint32_t sector;        /* absolute, within the current run */
    uint32_t left_in_run;   /* sectors remaining before the chain moves */
    uint8_t  buf[BLK_SECTOR];
    int      index;         /* entry within buf */
    int      loaded;

    /* The slots the last logical entry occupied: its long-name entries
       and then its short one. Unlinking needs all of them, and there is
       no way to walk back to the long ones once the short one is
       found. */
    struct dir_slot run[DIR_SLOTS_MAX];
    int             run_n;
};

static int dir_open(struct fat_vol *v, uint32_t cluster, struct dir_iter *it)
{
    it->v       = v;
    it->cluster = cluster;
    it->index   = 0;
    it->loaded  = 0;
    it->run_n   = 0;

    if (cluster == 0) {
        if (v->type == FAT32) return -1;
        it->sector      = v->root_start;
        it->left_in_run = v->root_sectors;
    } else {
        it->sector      = cluster_sector(v, cluster);
        it->left_in_run = v->sectors_per_cluster;
    }
    return 0;
}

/* The next raw 32-byte entry, or NULL at the end of the directory. */
static const uint8_t *dir_next(struct dir_iter *it)
{
    for (;;) {
        if (!it->loaded) {
            if (!it->left_in_run) {
                /* The fixed root simply ends; a chained directory
                   follows the FAT to the next cluster. */
                if (it->cluster == 0) return NULL;
                it->cluster = fat_next(it->v, it->cluster);
                if (!it->cluster) return NULL;
                it->sector      = cluster_sector(it->v, it->cluster);
                it->left_in_run = it->v->sectors_per_cluster;
            }
            if (blk_read(it->v->dev, it->sector, 1, it->buf) < 0) return NULL;
            it->loaded = 1;
            it->index  = 0;
        }

        while (it->index < SLOTS_PER_SECTOR) {
            const uint8_t *e = it->buf + it->index * DIR_ENTRY_SIZE;
            int slot = it->index;

            it->index++;

            if (e[0] == DIR_END) return NULL;
            if (e[0] == DIR_FREE) continue;

            /*
             * A run longer than one name can legitimately occupy means
             * orphaned long-name entries, so start it over rather than
             * overflow. The short entry then ends up as the only member,
             * which keeps the metadata location right; the orphans are
             * left alone, which is what every other driver does with
             * them anyway.
             */
            if (it->run_n >= DIR_SLOTS_MAX) it->run_n = 0;

            it->run[it->run_n].lba  = it->sector;
            it->run[it->run_n].slot = slot;
            it->run_n++;
            return e;
        }

        it->loaded = 0;
        it->sector++;
        it->left_in_run--;
    }
}

/*
 * One logical entry: the short entry, plus any long-name entries that
 * came before it. Returns 0 on success, non-zero at the end.
 */
static int dir_read(struct dir_iter *it, struct vfs_dirent *out)
{
    char lfn[VFS_LONG_LEN];
    int  have_lfn = 0;
    int  i;

    for (i = 0; i < VFS_LONG_LEN; i++) lfn[i] = 0;
    it->run_n = 0;

    for (;;) {
        const uint8_t *e = dir_next(it);
        uint8_t attr;

        if (!e) return -1;
        attr = e[11];

        if (attr == ATTR_LFN) {
            int seq = e[0] & LFN_SEQ_MASK;
            char part[13];
            int base, j;

            if (seq < 1 || seq > LFN_MAX_SEQ) {
                have_lfn = 0;
                it->run_n = 0;
                continue;
            }

            lfn_chars(e, part);
            base = (seq - 1) * 13;

            for (j = 0; j < 13 && base + j < VFS_LONG_LEN - 1; j++)
                lfn[base + j] = part[j];

            have_lfn = 1;
            continue;
        }

        /* The volume label is a directory entry, and is not a file. */
        if (attr & VFS_ATTR_VOLUME) {
            have_lfn = 0;
            it->run_n = 0;
            continue;
        }

        short_name(e, out->name);
        out->attr  = attr;
        out->size  = rd32(e + 28);

        /* The write time and date, at 22 and 24, which 12.4 has been
           STORING since it learned to create a file and nothing has
           ever read back. See rtc_from_fat: zero in, zero out. */
        out->mtime = rtc_from_fat(rd16(e + 24), rd16(e + 22));
        out->first = (uint32_t)rd16(e + 26)
                   | ((uint32_t)rd16(e + 20) << 16);

        /* The short entry is the last slot of the run, and is the one an
           update has to go back to. */
        out->meta_lba  = it->run[it->run_n - 1].lba;
        out->meta_slot = (uint16_t)it->run[it->run_n - 1].slot;

        /* A long name that did not end with a terminator, or whose
           sequence was interrupted, is not trustworthy; fall back to the
           short name rather than showing half of one. */
        if (have_lfn && lfn[0]) {
            for (i = 0; i < VFS_LONG_LEN; i++) out->long_name[i] = lfn[i];
            out->long_name[VFS_LONG_LEN - 1] = 0;
        } else {
            for (i = 0; i < VFS_NAME_LEN; i++) out->long_name[i] = out->name[i];
        }
        return 0;
    }
}

/* ------------------------------------------------------------------ */

/*
 * Walk a path one component at a time. Each component is matched against
 * both the short name and the long one, because a caller may have either
 * and there is no reason to make them say which.
 */
static int fat_resolve(struct fat_vol *v, const char *path,
                       struct vfs_dirent *out)
{
    uint32_t cluster = (v->type == FAT32) ? v->root_cluster : 0;
    char component[VFS_LONG_LEN];

    /* The root itself. It has no directory entry anywhere, which is what
       a zero metadata location means. */
    out->name[0]      = 0;
    out->long_name[0] = 0;
    out->attr         = VFS_ATTR_DIRECTORY;
    out->size         = 0;
    out->first        = cluster;
    out->meta_lba     = 0;
    out->meta_slot    = 0;

    while (*path) {
        struct dir_iter it;
        int n = 0, found = 0;

        while (*path == '\\' || *path == '/') path++;
        if (!*path) break;

        while (*path && *path != '\\' && *path != '/' &&
               n < (int)sizeof(component) - 1)
            component[n++] = *path++;
        component[n] = 0;

        if (dir_open(v, cluster, &it) != 0) return -1;

        while (dir_read(&it, out) == 0) {
            if (name_eq(out->name, component) ||
                name_eq(out->long_name, component)) {
                found = 1;
                break;
            }
        }
        if (!found) return -1;

        /* More path left means this component has to be a directory. */
        if (*path && !(out->attr & VFS_ATTR_DIRECTORY)) return -1;
        cluster = out->first;
    }

    return 0;
}

static int fat_lookup(struct vfs_mount *m, const char *path,
                      struct vfs_dirent *out)
{
    return fat_resolve((struct fat_vol *)m->priv, path, out);
}

static int fat_readdir(struct vfs_mount *m, const char *path, int index,
                       struct vfs_dirent *out)
{
    struct fat_vol *v = (struct fat_vol *)m->priv;
    struct vfs_dirent dir;
    struct dir_iter it;
    int i;

    if (fat_resolve(v, path, &dir) != 0) return -1;
    if (!(dir.attr & VFS_ATTR_DIRECTORY)) return -1;

    if (dir_open(v, dir.first, &it) != 0) return -1;

    for (i = 0; ; i++) {
        if (dir_read(&it, out) != 0) return -1;
        if (i == index) return 0;
    }
}

/* ------------------------------------------------------------------ */

static int fat_read(struct vfs_file *f, void *buf, uint32_t len)
{
    struct fat_vol *v = (struct fat_vol *)f->mount->priv;
    uint8_t *out = (uint8_t *)buf;
    uint32_t cluster_bytes = v->sectors_per_cluster * BLK_SECTOR;
    uint32_t done = 0;
    uint32_t cluster, skip;

    if (!f->first) return 0;

    /*
     * Walk to the cluster the position sits in - from the file's cursor
     * when that is at or before it, which for a sequential reader or one
     * seeking forward through a WAD is almost always. ~~Walking from the
     * start every time is obviously correct and costs nothing at these
     * sizes~~: it cost DOOM's startup minutes in 18.3, a seek near the end
     * of a four megabyte file being a thousand lookups.
     */
    skip = f->pos / cluster_bytes;
    if (f->cur_cluster && f->cur_index <= skip) {
        cluster = f->cur_cluster;
        skip -= f->cur_index;
    } else {
        cluster = f->first;
    }
    for (; skip; skip--) {
        cluster = fat_next(v, cluster);
        if (!cluster) return -1;
    }
    f->cur_cluster = cluster;
    f->cur_index = f->pos / cluster_bytes;

    while (done < len) {
        uint8_t s[BLK_SECTOR];
        uint32_t within = (f->pos % cluster_bytes);
        uint32_t sector = cluster_sector(v, cluster) + within / BLK_SECTOR;
        uint32_t at     = within % BLK_SECTOR;
        uint32_t chunk  = BLK_SECTOR - at;
        uint32_t i;

        if (chunk > len - done) chunk = len - done;

        /*
         * WHOLE SECTORS GO STRAIGHT INTO THE CALLER'S BUFFER, AS ONE RUN.
         * One command per sector was invisible on an emulated IDE disk
         * and cost five seconds a program on a USB stick, where every
         * command is three transfers: a 4 MB WINWORD.EXE was eight
         * thousand of them. A run covers the rest of this cluster and
         * every cluster after it that the chain puts next on the disk,
         * up to FAT_RUN_MAX sectors.
         */
        if (at == 0 && len - done >= BLK_SECTOR) {
            uint32_t want = (len - done) / BLK_SECTOR;
            uint32_t n = v->sectors_per_cluster - within / BLK_SECTOR;
            uint32_t c = cluster, hops = 0;

            if (want > FAT_RUN_MAX) want = FAT_RUN_MAX;
            if (n > want) n = want;
            while (n < want) {
                uint32_t nx = fat_next(v, c);
                uint32_t add;
                if (nx != c + 1) break;
                c = nx;
                hops++;
                add = v->sectors_per_cluster;
                if (add > want - n) add = want - n;
                n += add;
            }
            if (blk_read(v->dev, sector, n, out + done) < 0)
                return done ? (int)done : -1;
            done   += n * BLK_SECTOR;
            f->pos += n * BLK_SECTOR;
            cluster = c;
            f->cur_cluster = c;
            f->cur_index += hops;
            if (done < len && (f->pos % cluster_bytes) == 0) {
                cluster = fat_next(v, cluster);
                if (!cluster) break;
                f->cur_cluster = cluster;
                f->cur_index = f->pos / cluster_bytes;
            }
            continue;
        }

        if (blk_read(v->dev, sector, 1, s) < 0)
            return done ? (int)done : -1;

        for (i = 0; i < chunk; i++) out[done + i] = s[at + i];

        done    += chunk;
        f->pos  += chunk;

        if (done < len && (f->pos % cluster_bytes) == 0) {
            cluster = fat_next(v, cluster);
            if (!cluster) break;
            f->cur_cluster = cluster;
            f->cur_index = f->pos / cluster_bytes;
        }
    }

    return (int)done;
}

/* ------------------------------------------------------------------ */
/* Writing.                                                            */
/* ------------------------------------------------------------------ */

static int fat_write(struct vfs_file *f, const void *buf, uint32_t len)
{
    struct fat_vol *v = (struct fat_vol *)f->mount->priv;
    const uint8_t *in = (const uint8_t *)buf;
    uint32_t cluster_bytes = v->sectors_per_cluster * BLK_SECTOR;
    uint32_t done = 0;
    uint32_t cluster, skip;

    if (!v->writable) return -1;

    /* A FAT file's length is 32 bits in its directory entry, so nothing
       may be written at or past 4 GB - which a position can reach now
       that it is 64 bits, a copy from an NTFS volume being the way. */
    if (f->pos + len > 0xFFFFFFFFull) {
        kprintf("fat: a file cannot reach 4 GB on FAT\n");
        return -1;
    }

    /* An empty file owns no clusters at all, so the first write is also
       the first allocation, and the directory entry has to learn about
       it. */
    if (!f->first) {
        f->first = fat_alloc(v, 0);
        if (!f->first) return -1;
        f->dirty = 1;
    }

    /*
     * Walk to the cluster the position sits in, extending the chain
     * where a seek has gone past the end. The clusters in between are
     * not zeroed: FAT has no sparse files, and what a reader gets for
     * that gap is whatever was there, which is exactly what DOS did.
     */
    /* From the cursor a read or the last write left, when it is at or
       before the position: a chain only ever grows here, so a cursor
       stays true, and walking from the first cluster on every call made
       a file written a sector at a time cost the square of its length. */
    skip = f->pos / cluster_bytes;
    if (f->cur_cluster && f->cur_index <= skip) {
        cluster = f->cur_cluster;
        skip -= f->cur_index;
    } else {
        cluster = f->first;
    }
    for (; skip; skip--) {
        uint32_t next = fat_next(v, cluster);

        if (!next) {
            next = fat_alloc(v, cluster);
            if (!next) return -1;
        }
        cluster = next;
    }
    f->cur_cluster = cluster;
    f->cur_index = f->pos / cluster_bytes;

    while (done < len) {
        uint8_t s[BLK_SECTOR];
        uint32_t within = f->pos % cluster_bytes;
        uint32_t sector = cluster_sector(v, cluster) + within / BLK_SECTOR;
        uint32_t at     = within % BLK_SECTOR;
        uint32_t chunk  = BLK_SECTOR - at;
        uint32_t i;

        if (chunk > len - done) chunk = len - done;

        /*
         * Whole sectors go out as one run, as fat_read takes them in:
         * the rest of this cluster and every following one the chain
         * puts - or the allocator places - next on the disk.
         */
        if (at == 0 && len - done >= BLK_SECTOR) {
            uint32_t want = (len - done) / BLK_SECTOR;
            uint32_t n = v->sectors_per_cluster - within / BLK_SECTOR;
            uint32_t c = cluster, hops = 0;

            if (want > FAT_RUN_MAX) want = FAT_RUN_MAX;
            if (n > want) n = want;
            while (n < want) {
                uint32_t nx = fat_next(v, c), add;

                if (!nx) {
                    nx = fat_alloc(v, c);
                    if (!nx) break;
                }
                if (nx != c + 1) break;
                c = nx;
                hops++;
                add = v->sectors_per_cluster;
                if (add > want - n) add = want - n;
                n += add;
            }
            if (blk_write(v->dev, sector, n, in + done) < 0)
                return done ? (int)done : -1;
            done   += n * BLK_SECTOR;
            f->pos += n * BLK_SECTOR;
            if (f->pos > f->size) {
                f->size  = f->pos;
                f->dirty = 1;
            }
            cluster = c;
            f->cur_cluster = c;
            f->cur_index += hops;
            if (done < len && (f->pos % cluster_bytes) == 0) {
                uint32_t next = fat_next(v, cluster);

                if (!next) {
                    next = fat_alloc(v, cluster);
                    if (!next) break;
                }
                cluster = next;
                f->cur_cluster = cluster;
                f->cur_index = f->pos / cluster_bytes;
            }
            continue;
        }

        /*
         * A partial sector has to be read before it is written, or the
         * bytes on either side of the chunk are replaced with whatever
         * the stack buffer held. A whole sector does not, and skipping
         * the read there is most of the speed of a large write.
         */
        if (chunk != BLK_SECTOR && blk_read(v->dev, sector, 1, s) < 0)
            return done ? (int)done : -1;

        for (i = 0; i < chunk; i++) s[at + i] = in[done + i];

        if (blk_write(v->dev, sector, 1, s) < 0)
            return done ? (int)done : -1;

        done   += chunk;
        f->pos += chunk;

        if (f->pos > f->size) {
            f->size  = f->pos;
            f->dirty = 1;
        }

        if (done < len && (f->pos % cluster_bytes) == 0) {
            uint32_t next = fat_next(v, cluster);

            if (!next) {
                next = fat_alloc(v, cluster);
                if (!next) break;
            }
            cluster = next;
            f->cur_cluster = cluster;
            f->cur_index = f->pos / cluster_bytes;
        }
    }

    return (int)done;
}

/*
 * Put the new size and first cluster back into the directory entry. The
 * data reached the disk as it was written; this is what makes it
 * findable, and without it a file reads back as zero bytes.
 */
static int fat_flush(struct vfs_file *f)
{
    struct fat_vol *v = (struct fat_vol *)f->mount->priv;
    uint8_t s[BLK_SECTOR];
    uint8_t *e;

    if (!v->writable) return -1;
    if (!f->meta_lba) return -1;

    if (blk_read(v->dev, f->meta_lba, 1, s) < 0) return -1;
    e = s + f->meta_slot * DIR_ENTRY_SIZE;

    wr32(e + 28, f->size);
    wr16(e + 26, (uint16_t)(f->first & 0xFFFF));
    wr16(e + 20, (uint16_t)(f->first >> 16));
    e[11] |= VFS_ATTR_ARCHIVE;

    {
        uint16_t d, t;

        if (f->stamp) rtc_fat_pack(f->stamp, &d, &t);
        else          rtc_fat_stamp(&d, &t);
        if (d) {
            wr16(e + 18, d);        /* last access date */
            wr16(e + 22, t);        /* write time */
            wr16(e + 24, d);        /* write date */
        }
    }

    if (blk_write(v->dev, f->meta_lba, 1, s) < 0) return -1;

    fat_fsinfo_invalidate(v);
    blk_flush(v->dev);
    f->dirty = 0;
    return 0;
}

/* ------------------------------------------------------------------ */

static int is_short_char(char c)
{
    if (c >= 'A' && c <= 'Z') return 1;
    if (c >= '0' && c <= '9') return 1;
    if (c >= 'a' && c <= 'z') return 1;
    return c == '$' || c == '%' || c == '-' || c == '_' || c == '@'
        || c == '~' || c == '`' || c == '!' || c == '(' || c == ')'
        || c == '{' || c == '}' || c == '^' || c == '#' || c == '&'
        || c == '\'';
}

static int name_len(const char *s)
{
    int n = 0;
    while (s[n]) n++;
    return n;
}

/* The last dot, which is where the extension starts. A leading dot is
   part of the name rather than a separator, as it was in DOS. */
static int ext_at(const char *name)
{
    int i, dot = -1;

    for (i = 1; name[i]; i++)
        if (name[i] == '.') dot = i;
    return dot;
}

/*
 * "FILE.EXT" as the eleven padded bytes a directory entry holds, or
 * non-zero if the name cannot be expressed that way and needs an alias.
 */
static int make_short(const char *name, uint8_t out11[11])
{
    int dot = ext_at(name);
    int len = name_len(name);
    int base = (dot < 0) ? len : dot;
    int ext  = (dot < 0) ? 0 : len - dot - 1;
    int i;

    for (i = 0; i < 11; i++) out11[i] = ' ';

    if (base < 1 || base > 8 || ext > 3) return -1;

    for (i = 0; i < base; i++) {
        if (!is_short_char(name[i])) return -1;
        out11[i] = (uint8_t)up(name[i]);
    }
    for (i = 0; i < ext; i++) {
        if (!is_short_char(name[dot + 1 + i])) return -1;
        out11[8 + i] = (uint8_t)up(name[dot + 1 + i]);
    }

    /* 0xE5 as the first byte means "free", so the one name that starts
       with it is stored as 0x05 and translated back on read. */
    if (out11[0] == DIR_FREE) out11[0] = 0x05;
    return 0;
}

/*
 * "Long File Name.txt" with n = 1 becomes "LONGFI~1TXT", and with n = 10
 * "LONGF~10TXT": the number takes what it needs of the eight and the name
 * gives way, as DOS's own aliases do. It stopped at ~9 until 24.4, whose
 * release puts twelve Liberation faces in one directory.
 */
static void make_alias(const char *name, int n, uint8_t out11[11])
{
    int dot = ext_at(name);
    int len = name_len(name);
    int base = (dot < 0) ? len : dot;
    int i, w = 0, digits = 1, keep;
    char num[8];

    for (i = n; i >= 10; i /= 10) digits++;
    keep = 7 - digits;
    for (i = 0; i < 11; i++) out11[i] = ' ';

    for (i = 0; i < base && w < keep; i++) {
        if (name[i] == ' ' || name[i] == '.') continue;
        if (!is_short_char(name[i])) { out11[w++] = '_'; continue; }
        out11[w++] = (uint8_t)up(name[i]);
    }
    if (!w) out11[w++] = '_';

    out11[w++] = '~';
    for (i = digits - 1; i >= 0; i--, n /= 10) num[i] = (char)('0' + n % 10);
    for (i = 0; i < digits; i++) out11[w++] = (uint8_t)num[i];

    if (dot >= 0)
        for (i = 0; i < 3 && name[dot + 1 + i]; i++)
            out11[8 + i] = is_short_char(name[dot + 1 + i])
                         ? (uint8_t)up(name[dot + 1 + i]) : (uint8_t)'_';
}

/* Whether a directory already holds this eleven-byte name. */
static int short_taken(struct fat_vol *v, uint32_t dir_cluster,
                       const uint8_t name11[11])
{
    struct dir_iter it;
    struct vfs_dirent e;
    char want[VFS_NAME_LEN];
    uint8_t padded[11];
    int i;

    for (i = 0; i < 11; i++) padded[i] = name11[i];
    short_name(padded, want);

    if (dir_open(v, dir_cluster, &it) != 0) return 1;
    while (dir_read(&it, &e) == 0)
        if (name_eq(e.name, want)) return 1;

    return 0;
}

/*
 * The checksum that ties the long-name entries to the short one. It is
 * what lets a driver that does not understand long names delete the
 * short entry and leave the long ones detectably orphaned rather than
 * attached to whatever is written there next.
 */
static uint8_t lfn_checksum(const uint8_t name11[11])
{
    uint8_t sum = 0;
    int i;

    for (i = 0; i < 11; i++)
        sum = (uint8_t)(((sum & 1) ? 0x80 : 0) + (sum >> 1) + name11[i]);
    return sum;
}

static void lfn_build(uint8_t *e, const char *name, int len, int seq,
                      int last, uint8_t checksum)
{
    static const int off[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
    int base = (seq - 1) * 13;
    int i;

    for (i = 0; i < DIR_ENTRY_SIZE; i++) e[i] = 0;

    e[0]  = (uint8_t)(seq | (last ? LFN_LAST : 0));
    e[11] = ATTR_LFN;
    e[13] = checksum;
    /* Bytes 26 and 27 are the first-cluster field and must be zero in a
       long-name entry. They stay zero from the clear above. */

    for (i = 0; i < 13; i++) {
        int at = base + i;
        uint16_t c;

        if (at < len)       c = (uint16_t)(uint8_t)name[at];
        else if (at == len) c = 0;              /* the terminator */
        else                c = 0xFFFF;         /* padding */

        e[off[i]]     = (uint8_t)(c & 0xFF);
        e[off[i] + 1] = (uint8_t)(c >> 8);
    }
}

/* Write one 32-byte slot back. Read-modify-write per slot is slower than
   batching a sector and is obviously correct, which at these volumes is
   the better trade. */
static int dir_put(struct fat_vol *v, uint32_t lba, int slot,
                   const uint8_t *entry)
{
    uint8_t s[BLK_SECTOR];
    int i;

    if (blk_read(v->dev, lba, 1, s) < 0) return -1;
    for (i = 0; i < DIR_ENTRY_SIZE; i++)
        s[slot * DIR_ENTRY_SIZE + i] = entry[i];
    return blk_write(v->dev, lba, 1, s);
}

/*
 * Find `need` consecutive free slots, growing the directory by a cluster
 * when there is no room. A FAT16 root cannot grow - it is a fixed run of
 * sectors before the data area - so filling one is a real error rather
 * than an oversight, and it is reported as itself.
 */
static int dir_find_free(struct fat_vol *v, uint32_t dir_cluster, int need,
                         struct dir_slot *out)
{
    uint32_t cluster = dir_cluster;
    uint32_t sector, left;
    int run = 0;

    if (cluster == 0) {
        sector = v->root_start;
        left   = v->root_sectors;
    } else {
        sector = cluster_sector(v, cluster);
        left   = v->sectors_per_cluster;
    }

    for (;;) {
        uint8_t s[BLK_SECTOR];
        int i;

        while (left) {
            if (blk_read(v->dev, sector, 1, s) < 0) return -1;

            for (i = 0; i < SLOTS_PER_SECTOR; i++) {
                uint8_t first = s[i * DIR_ENTRY_SIZE];

                if (first == DIR_END || first == DIR_FREE) {
                    out[run].lba  = sector;
                    out[run].slot = i;
                    if (++run == need) return 0;
                } else {
                    run = 0;
                }
            }

            sector++;
            left--;
        }

        if (cluster == 0) {
            kprintf("fat: the FAT16 root directory is full\n");
            return -1;
        }

        {
            uint32_t next = fat_next(v, cluster);

            if (!next) {
                next = fat_alloc(v, cluster);
                if (!next) return -1;
                if (fat_zero_cluster(v, next) != 0) return -1;
            }
            cluster = next;
            sector  = cluster_sector(v, cluster);
            left    = v->sectors_per_cluster;
        }
    }
}

/* Split "\\SUB\\FILE.TXT" into "\\SUB" and "FILE.TXT". */
static int split_parent(const char *path, char *parent, int max,
                        const char **leaf)
{
    int i, last = -1;

    for (i = 0; path[i]; i++)
        if (path[i] == '\\' || path[i] == '/') last = i;

    if (i >= max) return -1;

    if (last < 0) {
        parent[0] = 0;
        *leaf = path;
    } else {
        int j;
        for (j = 0; j < last; j++) parent[j] = path[j];
        parent[last] = 0;
        *leaf = path + last + 1;
    }

    return (*leaf)[0] ? 0 : -1;
}

/*
 * Create an entry, or empty the one already there. A directory is the
 * same call with VFS_ATTR_DIRECTORY, because on disk the difference is
 * one attribute bit and the two entries the new cluster starts with.
 */
static int fat_create(struct vfs_mount *m, const char *path, uint8_t attr,
                      struct vfs_dirent *out)
{
    struct fat_vol *v = (struct fat_vol *)m->priv;
    char parent[VFS_MAX_PATH];
    const char *leaf;
    struct vfs_dirent dir;
    struct dir_iter it;
    struct dir_slot slots[DIR_SLOTS_MAX];
    uint8_t name11[11];
    uint8_t entry[DIR_ENTRY_SIZE];
    uint32_t dir_cluster, first = 0;
    int want_dir = (attr & VFS_ATTR_DIRECTORY) ? 1 : 0;
    int lfn_count = 0, leaf_len, i;

    if (!v->writable) return -1;
    if (split_parent(path, parent, (int)sizeof(parent), &leaf) != 0) return -1;
    if (fat_resolve(v, parent, &dir) != 0) return -1;
    if (!(dir.attr & VFS_ATTR_DIRECTORY)) return -1;

    dir_cluster = dir.first;
    leaf_len = name_len(leaf);
    if (leaf_len >= VFS_LONG_LEN) return -1;

    /* Already there? A file is emptied and handed back, which is what
       every caller of the DOS _lcreat expected. A directory is not. */
    if (dir_open(v, dir_cluster, &it) == 0) {
        while (dir_read(&it, out) == 0) {
            if (!name_eq(out->name, leaf) && !name_eq(out->long_name, leaf))
                continue;

            if (want_dir || (out->attr & VFS_ATTR_DIRECTORY)) {
                kprintf("fat: \"%s\" already exists\n", path);
                return -1;
            }

            fat_free_chain(v, out->first);
            out->first = 0;
            out->size  = 0;

            {
                uint8_t s[BLK_SECTOR];
                uint8_t *e;

                if (blk_read(v->dev, out->meta_lba, 1, s) < 0) return -1;
                uint16_t d, t;

                e = s + out->meta_slot * DIR_ENTRY_SIZE;
                wr32(e + 28, 0);
                wr16(e + 26, 0);
                wr16(e + 20, 0);

                rtc_fat_stamp(&d, &t);
                if (d) { wr16(e + 18, d); wr16(e + 22, t); wr16(e + 24, d); }
                if (blk_write(v->dev, out->meta_lba, 1, s) < 0) return -1;
            }

            fat_fsinfo_invalidate(v);
            blk_flush(v->dev);
            return 0;
        }
    }

    /*
     * A name that fits 8.3 needs no long entries at all, which is both
     * less work and what a 1993 tool would have produced. Only when it
     * does not fit is an alias invented, and the alias has to be unique
     * within this directory.
     */
    if (make_short(leaf, name11) == 0) {
        if (short_taken(v, dir_cluster, name11)) {
            kprintf("fat: \"%s\" already exists\n", path);
            return -1;
        }
    } else {
        int n;

        for (n = 1; n <= 9999; n++) {
            make_alias(leaf, n, name11);
            if (!short_taken(v, dir_cluster, name11)) break;
        }
        if (n > 9999) {
            kprintf("fat: no free 8.3 alias for \"%s\"\n", leaf);
            return -1;
        }
        lfn_count = (leaf_len + 12) / 13;
        if (lfn_count > LFN_MAX_SEQ) return -1;
    }

    if (want_dir) {
        first = fat_alloc(v, 0);
        if (!first) return -1;
        if (fat_zero_cluster(v, first) != 0) return -1;
    }

    if (dir_find_free(v, dir_cluster, lfn_count + 1, slots) != 0) return -1;

    /*
     * The long entries come first on disk and count DOWN, so the one
     * nearest the short entry is sequence 1 and the one furthest away
     * carries the LAST flag. Writing them in the other order produces a
     * name that reads back reversed in thirteen-character blocks.
     */
    for (i = 0; i < lfn_count; i++) {
        int seq = lfn_count - i;

        lfn_build(entry, leaf, leaf_len, seq, seq == lfn_count,
                  lfn_checksum(name11));
        if (dir_put(v, slots[i].lba, slots[i].slot, entry) != 0) return -1;
    }

    for (i = 0; i < DIR_ENTRY_SIZE; i++) entry[i] = 0;
    for (i = 0; i < 11; i++) entry[i] = name11[i];
    /*
     * **THE ATTRIBUTES A FILE IS CREATED WITH ARE ITS OWN**, which this
     * dropped: every new file was ARCHIVE alone whatever _lcreat asked.
     * Word 6 creates the owner file it keeps beside an open template -
     * ~$NORMAL.DOT for NORMAL.DOT - hidden, and scans its STARTUP
     * directory for templates with a search that is meant not to find
     * one; left visible, a lock file a crash left behind was loaded as a
     * template and put up Convert File.
     */
    entry[11] = want_dir ? VFS_ATTR_DIRECTORY
                         : (uint8_t)(VFS_ATTR_ARCHIVE
                                     | (attr & (VFS_ATTR_READONLY
                                                | VFS_ATTR_HIDDEN
                                                | VFS_ATTR_SYSTEM)));
    wr16(entry + 26, (uint16_t)(first & 0xFFFF));
    wr16(entry + 20, (uint16_t)(first >> 16));
    wr32(entry + 28, 0);

    /*
     * Created, written and accessed, all the same instant. A zero date
     * is legal and is what this wrote before there was a clock, but it
     * displays as 1980-00-00 rather than as blank, which looks like a
     * bug to anyone reading a directory listing.
     */
    {
        uint16_t d, t;

        rtc_fat_stamp(&d, &t);
        wr16(entry + 14, t);        /* creation time */
        wr16(entry + 16, d);        /* creation date */
        wr16(entry + 18, d);        /* last access date */
        wr16(entry + 22, t);        /* write time */
        wr16(entry + 24, d);        /* write date */
    }

    if (dir_put(v, slots[lfn_count].lba, slots[lfn_count].slot, entry) != 0)
        return -1;

    /* A new directory starts with the two entries that make it one. */
    if (want_dir) {
        uint32_t base = cluster_sector(v, first);
        uint32_t parent_cluster = dir_cluster;

        /* ".." names the root as cluster zero even on FAT32, where the
           root has a real cluster number. That is what the format says
           and what every tool expects to find. */
        if (dir_cluster == v->root_cluster && v->type == FAT32)
            parent_cluster = 0;

        for (i = 0; i < DIR_ENTRY_SIZE; i++) entry[i] = 0;
        entry[0] = '.';
        for (i = 1; i < 11; i++) entry[i] = ' ';
        entry[11] = VFS_ATTR_DIRECTORY;
        wr16(entry + 26, (uint16_t)(first & 0xFFFF));
        wr16(entry + 20, (uint16_t)(first >> 16));
        if (dir_put(v, base, 0, entry) != 0) return -1;

        for (i = 0; i < DIR_ENTRY_SIZE; i++) entry[i] = 0;
        entry[0] = '.';
        entry[1] = '.';
        for (i = 2; i < 11; i++) entry[i] = ' ';
        entry[11] = VFS_ATTR_DIRECTORY;
        wr16(entry + 26, (uint16_t)(parent_cluster & 0xFFFF));
        wr16(entry + 20, (uint16_t)(parent_cluster >> 16));
        if (dir_put(v, base, 1, entry) != 0) return -1;
    }

    short_name(name11, out->name);
    for (i = 0; i < leaf_len; i++) out->long_name[i] = leaf[i];
    out->long_name[leaf_len] = 0;
    out->attr      = want_dir ? VFS_ATTR_DIRECTORY
                              : (uint8_t)(VFS_ATTR_ARCHIVE
                                          | (attr & (VFS_ATTR_READONLY
                                                     | VFS_ATTR_HIDDEN
                                                     | VFS_ATTR_SYSTEM)));
    out->size      = 0;
    out->first     = first;
    out->meta_lba  = slots[lfn_count].lba;
    out->meta_slot = (uint16_t)slots[lfn_count].slot;

    fat_fsinfo_invalidate(v);
    blk_flush(v->dev);
    return 0;
}

/* Whether a directory holds anything but "." and "..". */
static int dir_is_empty(struct fat_vol *v, uint32_t cluster)
{
    struct dir_iter it;
    struct vfs_dirent e;

    if (dir_open(v, cluster, &it) != 0) return 0;

    while (dir_read(&it, &e) == 0) {
        if (e.name[0] == '.' && (!e.name[1] ||
                                 (e.name[1] == '.' && !e.name[2])))
            continue;
        return 0;
    }
    return 1;
}

static int fat_unlink(struct vfs_mount *m, const char *path)
{
    struct fat_vol *v = (struct fat_vol *)m->priv;
    char parent[VFS_MAX_PATH];
    const char *leaf;
    struct vfs_dirent dir, e;
    struct dir_iter it;
    int i;

    if (!v->writable) return -1;
    if (split_parent(path, parent, (int)sizeof(parent), &leaf) != 0) return -1;
    if (fat_resolve(v, parent, &dir) != 0) return -1;
    if (!(dir.attr & VFS_ATTR_DIRECTORY)) return -1;
    if (dir_open(v, dir.first, &it) != 0) return -1;

    while (dir_read(&it, &e) == 0) {
        if (!name_eq(e.name, leaf) && !name_eq(e.long_name, leaf)) continue;

        if (e.attr & VFS_ATTR_DIRECTORY) {
            if (!dir_is_empty(v, e.first)) {
                kprintf("fat: \"%s\" is not empty\n", path);
                return -1;
            }
        }

        fat_free_chain(v, e.first);

        /*
         * Free the short entry and every long one in front of it. The
         * run was recorded as the entry was read, because there is no
         * way to walk backwards from a short entry to the long ones that
         * belong to it.
         */
        for (i = 0; i < it.run_n; i++) {
            uint8_t s[BLK_SECTOR];

            if (blk_read(v->dev, it.run[i].lba, 1, s) < 0) return -1;
            s[it.run[i].slot * DIR_ENTRY_SIZE] = DIR_FREE;
            if (blk_write(v->dev, it.run[i].lba, 1, s) < 0) return -1;
        }

        fat_fsinfo_invalidate(v);
        blk_flush(v->dev);
        return 0;
    }

    return -1;
}

/*
 * **A RENAME IS A NEW ENTRY AND AN OLD ONE FREED**, with the chain left
 * where it is: the new entry is made the way fat_create makes any - so
 * a long name gets its alias and its long entries - and then the old
 * short entry's attribute, times, first cluster and size are copied
 * into it, and the old entry's run is freed without freeing its
 * clusters. Files only; a directory would need its ".." rewritten when
 * it moved, and nothing has asked to move one. An existing target is
 * refused, which is what AH=56h does - a program deletes it first.
 */
static int fat_rename(struct vfs_mount *m, const char *from, const char *to)
{
    struct fat_vol *v = (struct fat_vol *)m->priv;
    char parent[VFS_MAX_PATH];
    const char *leaf;
    struct vfs_dirent dir, e, ne, x;
    struct dir_iter it;
    uint8_t old[DIR_ENTRY_SIZE];
    int i, found = 0;

    if (!v->writable) return -1;
    if (fat_resolve(v, to, &x) == 0) {
        kprintf("fat: rename onto \"%s\", which exists\n", to);
        return -1;
    }
    if (split_parent(from, parent, (int)sizeof(parent), &leaf) != 0)
        return -1;
    if (fat_resolve(v, parent, &dir) != 0) return -1;
    if (dir_open(v, dir.first, &it) != 0) return -1;

    while (dir_read(&it, &e) == 0) {
        if (name_eq(e.name, leaf) || name_eq(e.long_name, leaf)) {
            found = 1;
            break;
        }
    }
    if (!found) return -1;

    /*
     * **A DIRECTORY MOVES TOO, AS OF MILESTONE 20**, which File Manager's
     * Move and Rename needed: the entry is copied exactly as a file's is,
     * keeping its first cluster, and then its ".." is pointed at the new
     * parent - the one thing inside it that names where it lives. It may
     * not go inside itself, which would leave a loop no walk could end.
     */
    if (e.attr & VFS_ATTR_DIRECTORY) {
        int n = 0;

        while (from[n] && up(from[n]) == up(to[n])) n++;
        if (!from[n] && (to[n] == '\\' || to[n] == '/')) {
            kprintf("fat: \"%s\" cannot move inside itself\n", from);
            return -1;
        }
    }

    {
        uint8_t s[BLK_SECTOR];

        if (blk_read(v->dev, e.meta_lba, 1, s) < 0) return -1;
        for (i = 0; i < DIR_ENTRY_SIZE; i++)
            old[i] = s[e.meta_slot * DIR_ENTRY_SIZE + i];
    }

    if (fat_create(m, to, VFS_ATTR_ARCHIVE, &ne) != 0) return -1;

    {
        uint8_t s[BLK_SECTOR];

        if (blk_read(v->dev, ne.meta_lba, 1, s) < 0) return -1;
        for (i = 11; i < DIR_ENTRY_SIZE; i++)
            s[ne.meta_slot * DIR_ENTRY_SIZE + i] = old[i];
        if (blk_write(v->dev, ne.meta_lba, 1, s) < 0) return -1;
    }

    if ((e.attr & VFS_ATTR_DIRECTORY) && e.first) {
        char np[VFS_MAX_PATH];
        const char *nl;
        struct vfs_dirent pd;
        uint32_t pc = 0;
        uint8_t s[BLK_SECTOR];

        if (split_parent(to, np, (int)sizeof(np), &nl) == 0 && np[0]
            && fat_resolve(v, np, &pd) == 0)
            pc = pd.first;
        /* ".." names the root as cluster zero even on FAT32. */
        if (v->type == FAT32 && pc == v->root_cluster) pc = 0;
        if (blk_read(v->dev, cluster_sector(v, e.first), 1, s) < 0) return -1;
        if (s[DIR_ENTRY_SIZE] == '.' && s[DIR_ENTRY_SIZE + 1] == '.') {
            wr16(s + DIR_ENTRY_SIZE + 26, (uint16_t)(pc & 0xFFFF));
            wr16(s + DIR_ENTRY_SIZE + 20, (uint16_t)(pc >> 16));
            if (blk_write(v->dev, cluster_sector(v, e.first), 1, s) < 0)
                return -1;
        }
    }

    /* The old run, found again: fat_create may have written into the
       same directory, and the run recorded above is of the old read. */
    if (dir_open(v, dir.first, &it) != 0) return -1;
    while (dir_read(&it, &e) == 0) {
        if (!name_eq(e.name, leaf) && !name_eq(e.long_name, leaf)) continue;
        for (i = 0; i < it.run_n; i++) {
            uint8_t s[BLK_SECTOR];

            if (blk_read(v->dev, it.run[i].lba, 1, s) < 0) return -1;
            s[it.run[i].slot * DIR_ENTRY_SIZE] = DIR_FREE;
            if (blk_write(v->dev, it.run[i].lba, 1, s) < 0) return -1;
        }
        break;
    }

    blk_flush(v->dev);
    return 0;
}

/* Every operation that can change the table writes it back before it
   returns - see fat_table_flush. */
static int fat_write_wb(struct vfs_file *f, const void *buf, uint32_t len)
{
    int r = fat_write(f, buf, len);
    if (fat_table_flush((struct fat_vol *)f->mount->priv) < 0) return -1;
    return r;
}

static int fat_create_wb(struct vfs_mount *m, const char *path, uint8_t attr,
                         struct vfs_dirent *out)
{
    int r = fat_create(m, path, attr, out);
    if (fat_table_flush((struct fat_vol *)m->priv) < 0) return -1;
    return r;
}

static int fat_unlink_wb(struct vfs_mount *m, const char *path)
{
    int r = fat_unlink(m, path);
    if (fat_table_flush((struct fat_vol *)m->priv) < 0) return -1;
    return r;
}

static int fat_flush_wb(struct vfs_file *f)
{
    int r = fat_flush(f);
    if (fat_table_flush((struct fat_vol *)f->mount->priv) < 0) return -1;
    return r;
}

static int fat_rename_wb(struct vfs_mount *m, const char *from, const char *to)
{
    int r = fat_rename(m, from, to);
    if (fat_table_flush((struct fat_vol *)m->priv) < 0) return -1;
    return r;
}

/*
 * The free space, counted by reading the table a sector at a time rather
 * than an entry at a time - a gigabyte FAT32 volume is a quarter of a
 * million entries and two thousand sectors.
 */
static int fat_space(struct vfs_mount *m, uint32_t *cluster_bytes,
                     uint32_t *total, uint32_t *avail)
{
    struct fat_vol *v = (struct fat_vol *)m->priv;

    if (!v->free_known) {
        uint32_t c = 2, n = 0;

        if (v->type == FAT12) {
            for (c = 2; c < v->clusters + 2; c++)
                if (fat_get(v, c) == 0) n++;
        } else {
            /* 64 sectors a read, since milestone 25: an installed C: of
               240 GB has a 29 MB table, which a sector at a time is 58,000
               commands on the first File Manager status line. */
            static uint8_t buf[64 * BLK_SECTOR];
            uint32_t per = BLK_SECTOR / (v->type == FAT16 ? 2 : 4);
            uint32_t sec, k, run = 0, at = 0;

            if (fat_table_flush(v) < 0) return -1;
            for (sec = 0; c < v->clusters + 2; sec++) {
                const uint8_t *s;

                if (sec - at >= run) {
                    at = sec;
                    run = v->fat_sectors - sec < 64 ? v->fat_sectors - sec : 64;
                    if (!run || blk_read(v->dev, v->fat_start + sec, run, buf) < 0)
                        return -1;
                }
                s = buf + (sec - at) * BLK_SECTOR;
                for (k = (sec == 0 ? 2 : 0); k < per && c < v->clusters + 2;
                     k++, c++) {
                    uint32_t e = v->type == FAT16 ? rd16(s + k * 2)
                                                  : rd32(s + k * 4) & 0x0FFFFFFFu;
                    if (!e) n++;
                }
            }
        }
        v->free_count = n;
        v->free_known = 1;
        kprintf("fat: %c: has %u of %u clusters free\n", m->letter,
                n, v->clusters);
    }

    *cluster_bytes = v->bytes_per_sector * v->sectors_per_cluster;
    *total = v->clusters;
    *avail = v->free_count;
    return 0;
}

/*
 * **A FILE ENDS AT ITS POSITION**, which is what DOS made of a write of
 * zero bytes and what Word 6 asks of its scratch file: the clusters past
 * the cluster holding the last byte go back, that cluster ends the chain,
 * and the size is the position. A position of nought gives back every
 * cluster, and the entry learns it owns none - which is what an empty
 * file is in FAT.
 */
static int fat_truncate(struct vfs_file *f)
{
    struct fat_vol *v = (struct fat_vol *)f->mount->priv;
    uint32_t cluster_bytes = v->sectors_per_cluster * BLK_SECTOR;
    uint32_t keep, c, next, skip;

    if (!v->writable) return -1;
    f->cur_cluster = 0;

    if (f->pos >= f->size) {                /* nothing past the end to drop */
        if (f->pos > f->size) { f->size = f->pos; f->dirty = 1; }
        return 0;
    }

    if (f->pos == 0) {
        if (f->first) fat_free_chain(v, f->first);
        f->first = 0;
    } else if (f->first) {
        keep = (f->pos - 1) / cluster_bytes;
        c = f->first;
        for (skip = keep; skip && c; skip--) c = fat_next(v, c);
        if (c) {
            next = fat_next(v, c);
            if (fat_put(v, c, fat_eoc(v)) != 0) return -1;
            if (next) fat_free_chain(v, next);
        }
    }
    f->size = f->pos;
    f->dirty = 1;
    return fat_table_flush(v) < 0 ? -1 : 0;
}

/*
 * One byte of a directory entry: the four bits a program may set, with
 * the directory and volume bits kept as they are - a file cannot be made
 * a directory by changing its attributes, and DOS refused to try.
 */
static int fat_setattr(struct vfs_mount *m, const char *path, uint8_t attr)
{
    struct fat_vol *v = (struct fat_vol *)m->priv;
    struct vfs_dirent e;
    uint8_t s[BLK_SECTOR];
    uint8_t *d;
    const uint8_t mask = VFS_ATTR_READONLY | VFS_ATTR_HIDDEN
                       | VFS_ATTR_SYSTEM | VFS_ATTR_ARCHIVE;

    if (!v->writable) return -1;
    if (fat_lookup(m, path, &e) != 0 || !e.meta_lba) return -1;
    if (blk_read(v->dev, e.meta_lba, 1, s) < 0) return -1;
    d = s + e.meta_slot * DIR_ENTRY_SIZE;
    d[11] = (uint8_t)((d[11] & ~mask) | (attr & mask));
    if (blk_write(v->dev, e.meta_lba, 1, s) < 0) return -1;
    blk_flush(v->dev);
    return 0;
}

/* A volume taken away: its slot back. Only a disk image goes, and an
   image is read-only here, so there is nothing to write back first. */
static void fat_unmount(struct vfs_mount *m)
{
    struct fat_vol *v = (struct fat_vol *)m->priv;

    if (v) v->used = 0;
    m->priv = NULL;
}

const struct vfs_ops g_fat_ops = {
    fat_mount, fat_lookup, fat_readdir, fat_read,
    fat_write_wb, fat_create_wb, fat_unlink_wb, fat_flush_wb, fat_rename_wb,
    fat_space, fat_truncate, fat_setattr, fat_unmount, NULL, NULL
};
