/*
 * imgdev.c - DISK IMAGES AS DRIVES.
 *
 * Asked for in November 2026 by the person whose project this is, who
 * keeps a library of floppies and CDs as image files - as most people
 * with period software now do - and could only install from one by
 * building a disk image on the host first.
 *
 * **AN IMAGE IS A BLOCK DEVICE WHOSE SECTORS ARE A FILE'S BYTES**: the
 * file stays open on whatever volume holds it, a read of sector n is a
 * read at n times 512, and the device is mounted like any other - FAT
 * for a floppy, ISO 9660 for a CD (iso.c), and a hard disk image's first
 * partition if the whole of it is neither. Read-only: the device has no
 * write, so no volume on it can be written, which is the guarantee
 * blk.h describes.
 *
 * **NOTHING IN 3.1 MOUNTED AN IMAGE**, so how it is asked for is ours:
 * IMGMOUNT at the MS-DOS Prompt, on DOSBox's word for it because that is
 * the word people with such a library already know, and opening an image
 * in File Manager. What a program sees is 1993's: a floppy at A: or B:
 * that GetDriveType calls removable, and a CD at a letter of its own
 * that it calls remote, which is how MSCDEX made one look.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#include "imgdev.h"
#include "blk.h"
#include "vfs.h"
#include "serial.h"

#define FLOPPY_MAX  (2880u * 1024u)     /* 2.88 MB, the largest floppy */

struct img {
    int              used;
    char             letter;
    char             path[VFS_MAX_PATH];
    struct vfs_file *f;
    struct blk_dev  *dev;               /* the whole image */
    struct blk_dev  *part;              /* its partition, or null */
};

static struct img g_img[IMG_MAX];

static int img_read(struct blk_dev *d, uint64_t lba, uint32_t count,
                    void *buf)
{
    struct img *im = (struct img *)d->priv;
    uint64_t at = lba * BLK_SECTOR;
    uint32_t want = count * BLK_SECTOR;
    int n;

    if (!im || !im->f || at + want > (uint64_t)im->f->size) return -1;
    im->f->pos = at;
    n = vfs_read(im->f, buf, want);
    return n == (int)want ? 0 : -1;
}

static const struct blk_ops IMG_OPS = { img_read, NULL, NULL };

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

int img_is_image(const char *name)
{
    static const char *const EXT[] = { ".img", ".ima", ".iso", ".vfd" };
    int n = 0, i, k;

    while (name[n]) n++;
    for (i = 0; i < 4; i++) {
        if (n < 4) continue;
        for (k = 0; k < 4 && lower(name[n - 4 + k]) == EXT[i][k]; k++) ;
        if (k == 4) return 1;
    }
    return 0;
}

static char free_letter(char from, char to)
{
    char l;

    for (l = from; l <= to; l++)
        if (!vfs_by_letter(l)) return l;
    return 0;
}

static void copy(char *d, const char *s, int max)
{
    int i;

    for (i = 0; i < max - 1 && s[i]; i++) d[i] = s[i];
    d[i] = 0;
}

static void release(struct img *im)
{
    if (im->part) blk_unregister(im->part);
    if (im->dev) blk_unregister(im->dev);
    if (im->f) vfs_close(im->f);
    im->part = im->dev = NULL;
    im->f = NULL;
    im->used = 0;
}

int img_mount(const char *path, char letter, char *got)
{
    static const struct vfs_ops *const DISK[] = { &g_fat_ops, &g_ntfs_ops,
                                                   &g_exfat_ops };
    static const struct vfs_ops *const CD[] = { &g_iso_ops };
    struct img *im = NULL;
    char name[8] = "img0";
    uint8_t s[BLK_SECTOR];
    int i, floppy, cd;

    for (i = 0; i < IMG_MAX; i++)
        if (!g_img[i].used) { im = &g_img[i]; break; }
    if (!im) return -4;
    if (letter >= 'a' && letter <= 'z') letter = (char)(letter - 32);
    if (letter && vfs_by_letter(letter)) return -2;

    if (vfs_open(path, &im->f) != 0) return -1;
    im->used = 1;
    copy(im->path, path, (int)sizeof im->path);
    name[3] = (char)('0' + (im - g_img));
    im->dev = blk_register(name, &IMG_OPS, im->f->size / BLK_SECTOR, im);
    if (!im->dev) { release(im); return -4; }
    /* A CD is told by its signature rather than its size: a small one
       is under 2.88 MB too, and belongs at a letter past C: anyway. */
    cd = blk_read(im->dev, 16 * 4, 1, s) == 0 && s[1] == 'C' && s[2] == 'D'
         && s[3] == '0' && s[4] == '0' && s[5] == '1';
    floppy = !cd && im->f->size <= FLOPPY_MAX;

    /* A CD first, because an ISO's first sixteen sectors are anybody's
       and a FAT driver should not be asked to read them as a boot
       sector; then a floppy or a disk written whole. */
    if (!letter) letter = floppy ? free_letter('A', 'B') : 0;
    if (!letter) letter = free_letter('D', 'Z');
    if (!letter) { release(im); return -4; }

    if (cd && vfs_mount_dev(im->dev, letter, VFS_KIND_CDROM, CD, 1) == 0)
        goto ok;
    if (vfs_mount_dev(im->dev, letter, floppy ? VFS_KIND_FLOPPY
                                              : VFS_KIND_FIXED, DISK, 2) == 0)
        goto ok;

    /* A hard disk image: its first partition, from the MBR. */
    if (blk_read(im->dev, 0, 1, s) == 0 && s[510] == 0x55 && s[511] == 0xAA
        && s[446 + 4]) {
        uint32_t start = (uint32_t)(s[454] | s[455] << 8 | s[456] << 16
                                    | (uint32_t)s[457] << 24);
        uint32_t len = (uint32_t)(s[458] | s[459] << 8 | s[460] << 16
                                  | (uint32_t)s[461] << 24);
        char pn[8] = "img0p1";

        pn[3] = name[3];
        if (start && len && (uint64_t)start + len <= im->dev->sectors)
            im->part = blk_partition(im->dev, pn, start, len);
        if (im->part &&
            vfs_mount_dev(im->part, letter, VFS_KIND_FIXED, DISK, 2) == 0)
            goto ok;
    }
    kprintf("img: %s is not a disk this system reads\n", path);
    release(im);
    return -3;

ok:
    im->letter = letter;
    if (got) *got = letter;
    kprintf("img: %s mounted on %c:\n", path, letter);
    return 0;
}

int img_unmount(char letter)
{
    int i, rc;

    if (letter >= 'a' && letter <= 'z') letter = (char)(letter - 32);
    for (i = 0; i < IMG_MAX; i++) {
        struct img *im = &g_img[i];

        if (!im->used || im->letter != letter) continue;
        rc = vfs_unmount(letter);
        if (rc == -2) return -2;
        kprintf("img: %s taken out of %c:\n", im->path, letter);
        release(im);
        return 0;
    }
    return -1;
}

int img_at(int n, char *letter, char *path, int max)
{
    int i;

    for (i = 0; i < IMG_MAX; i++) {
        if (!g_img[i].used || n--) continue;
        if (letter) *letter = g_img[i].letter;
        if (path) copy(path, g_img[i].path, max);
        return 1;
    }
    return 0;
}

/* ---- the self-check ------------------------------------------------------ */

extern WORD Win16GetDriveType(WORD drive);

#define TEST_FLOPPY "C:\\IMAGES\\TEST.IMG"
#define TEST_CD     "C:\\IMAGES\\TEST.ISO"
#define TEST_CD1    "C:\\IMAGES\\PRIMARY.ISO"

static int same(const uint8_t *a, const char *b, int n)
{
    int i;

    for (i = 0; i < n; i++) if (a[i] != (uint8_t)b[i]) return 0;
    return 1;
}

/* Equal, case and all. */
static int name_exact(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return !*a && !*b;
}

/* The whole of a small file, compared with `want`. */
static int file_is(const char *path, const char *want)
{
    struct vfs_file *f;
    uint8_t buf[64];
    int n, w = 0;

    while (want[w]) w++;
    if (vfs_open(path, &f) != 0) return 0;
    n = vfs_read(f, buf, sizeof buf);
    vfs_close(f);
    return n == w && same(buf, want, w);
}

/* `rest` after the drive letter `d`, in `p`. */
static const char *on(char *p, char d, const char *rest)
{
    int i;

    p[0] = d; p[1] = ':';
    for (i = 0; rest[i] && i < VFS_MAX_PATH - 3; i++) p[2 + i] = rest[i];
    p[2 + i] = 0;
    return p;
}

/* BIG.DAT's byte at `o`: "000000.000001..." - see vfstest.c. */
static uint8_t big_at(uint32_t o)
{
    uint32_t n = o / 7, d = o % 7, i;

    if (d == 6) return '.';
    for (i = 5; i > d; i--) n /= 10;
    return (uint8_t)('0' + n % 10);
}

static int big_ok(const uint8_t *b, uint32_t at, uint32_t n)
{
    uint32_t i;

    for (i = 0; i < n; i++) if (b[i] != big_at(at + i)) return 0;
    return 1;
}

/*
 * mkdisk.sh puts a floppy image and a CD image in C:\IMAGES, and this
 * mounts both and asks the questions that would be wrong in a way a
 * picture cannot show: which letter and which drive type a Win16
 * program is told, whether a read that crosses a CD block comes back
 * right, whether a volume on an image refuses a write, and whether an
 * image with a file open on it refuses to go.
 */
void img_selftest(void)
{
    static uint8_t big[9000];
    struct vfs_dirent de;
    struct vfs_file *f;
    char fl = 0, cd = 0, got, p[VFS_MAX_PATH], q[VFS_MAX_PATH];
    int score = 0, i, n, alias = 0;

    if (vfs_stat(TEST_FLOPPY, &de) != 0 || vfs_stat(TEST_CD, &de) != 0) {
        kprintf("img: no test images on C:, check skipped\n");
        return;
    }

    /* 0: the floppy goes on A: as a floppy, and 1: a program is told so */
    if (img_mount(TEST_FLOPPY, 0, &fl) == 0 && fl == 'A'
        && vfs_by_letter('A')->kind == VFS_KIND_FLOPPY)
        score |= 1 << 0;
    if (fl && Win16GetDriveType((WORD)(fl - 'A')) == 2) score |= 1 << 1;

    /* 2, 3: its files, at the root and a directory down */
    if (fl && file_is(on(p, fl, "\\README.TXT"), "floppy image\r\n"))
        score |= 1 << 2;
    if (fl && file_is(on(p, fl, "\\DIR\\INNER.TXT"), "inner\r\n"))
        score |= 1 << 3;

    /* 4: a volume on an image takes no write */
    if (fl && !vfs_writable(on(p, fl, "\\README.TXT"))) score |= 1 << 4;

    /* 5: not taken out while a file on it is open, and then taken out */
    if (fl && vfs_open(on(p, fl, "\\README.TXT"), &f) == 0) {
        int busy = img_unmount(fl);

        vfs_close(f);
        if (busy == -2 && img_unmount(fl) == 0 && !vfs_by_letter(fl))
            score |= 1 << 5;
    }

    /* 6: the CD goes past C: whatever its size, and is told as remote */
    if (img_mount(TEST_CD, 0, &cd) == 0 && cd > 'C'
        && vfs_by_letter(cd)->kind == VFS_KIND_CDROM
        && Win16GetDriveType((WORD)(cd - 'A')) == 4)
        score |= 1 << 6;

    /* 7: a file on it */
    if (cd && file_is(on(p, cd, "\\README.TXT"), "cd image\r\n"))
        score |= 1 << 7;

    /* 8: four whole blocks and part of a fifth in one read, and 9:
       twenty bytes across the boundary between the first two */
    if (cd && vfs_open(on(p, cd, "\\BIG.DAT"), &f) == 0) {
        n = vfs_read(f, big, sizeof big);
        if (n == 9000 && big_ok(big, 0, 9000)) score |= 1 << 8;
        f->pos = 2040;
        n = vfs_read(f, big, 20);
        if (n == 20 && big_ok(big, 2040, 20)) score |= 1 << 9;
        vfs_close(f);
    }

    /* 10: Joliet's name - capitals, small letters and spaces, which the
       primary tree cannot spell - is listed with an alias, and found by
       the alias and by itself */
    for (i = 0; cd && vfs_readdir(on(p, cd, "\\"), i, &de) == 0; i++) {
        if (!name_exact(de.long_name, "Long File Name.txt")) continue;
        q[0] = '\\';
        for (n = 0; de.name[n] && n < 12; n++) q[1 + n] = de.name[n];
        q[1 + n] = 0;
        alias = de.name[6] == '~'
                && file_is(on(p, cd, q), "long name\r\n");
    }
    if (alias && file_is(on(p, cd, "\\Long File Name.txt"), "long name\r\n"))
        score |= 1 << 10;

    /* 11: a directory down */
    if (cd && file_is(on(p, cd, "\\SUBDIR\\DEEP.TXT"), "deep\r\n"))
        score |= 1 << 11;

    /* 12: refusals - a taken letter, and a file that is no disk */
    if (img_mount(TEST_FLOPPY, 'C', &got) == -2
        && img_mount("C:\\HELLO.TXT", 0, &got) == -3)
        score |= 1 << 12;

    /* 13: the CD taken out, and its letter free */
    if (cd && img_unmount(cd) == 0 && !vfs_by_letter(cd)) score |= 1 << 13;

    /* 14: a CD with no Joliet tree reads its primary one, a long name
       lowered, and 15: is taken out */
    cd = 0;
    if (vfs_stat(TEST_CD1, &de) == 0 && img_mount(TEST_CD1, 0, &cd) == 0) {
        for (i = 0; vfs_readdir(on(p, cd, "\\"), i, &de) == 0; i++)
            if (name_exact(de.long_name, "longfilename.txt")
                && de.name[6] == '~'
                && file_is(on(p, cd, "\\LONGFILENAME.TXT"), "long name\r\n"))
                score |= 1 << 14;
        if (img_unmount(cd) == 0) score |= 1 << 15;
    }

    if (score == 0xFFFF)
        kprintf("img: selftest OK, %d of 65535\n", score);
    else
        kprintf("img: selftest WRONG, %d of 65535\n", score);
}

/*
 * **AN IMAGE PAST 4 GB**, which needs a volume that can hold a file that
 * large - NTFS, here - and so a disk of its own that tools/mkbigdisk.sh
 * builds sparse and a harness attaches. Without it this says so and
 * checks nothing; with it, it reads the bytes past the 4 GB mark two
 * ways: through the NTFS file directly, and through the CD mounted on
 * it, which is the path from a drive letter to a block 4.5 GB in.
 */
#define BIG_SIZE    4831840256ull
#define BIG_TAIL    (2359296ull * 2048)

/*
 * **AND ON EVERY VOLUME THAT HOLDS ONE**, as of milestone 23: the big disk
 * carries the image on NTFS and on exFAT, and each is the path from a
 * drive letter to a block 4.5 GB in through a different driver.
 */
static void big_on(char v)
{
    static const char tail[] = "tail of a big image, past 4 GB\r\n";
    struct vfs_file *f;
    char p[VFS_MAX_PATH], cd = 0;
    uint8_t buf[64];
    int score = 0, n;

    /* 0: its size, all of it, from the file's own $DATA */
    if (vfs_open(on(p, v, "\\BIGIMAGE.ISO"), &f) == 0) {
        if (f->size == BIG_SIZE) score |= 1 << 0;

        /* 1: a 64-bit seek and a read past 4 GB, on the volume itself */
        if (vfs_seek64(f, (int64_t)BIG_TAIL, VFS_SEEK_SET) == (int64_t)BIG_TAIL
            && (n = vfs_read(f, buf, sizeof tail - 1)) == (int)sizeof tail - 1
            && same(buf, tail, n))
            score |= 1 << 1;
        vfs_close(f);
    }

    /* 2: mounted, as a CD; 3: its first file; 4: its last, 4.5 GB in */
    if (img_mount(on(p, v, "\\BIGIMAGE.ISO"), 0, &cd) == 0
        && vfs_by_letter(cd)->kind == VFS_KIND_CDROM)
        score |= 1 << 2;
    if (cd && file_is(on(p, cd, "\\HEAD.TXT"), "head of a big image\r\n"))
        score |= 1 << 3;
    if (cd && file_is(on(p, cd, "\\TAIL.TXT"), tail)) score |= 1 << 4;

    /* 5: and a DOS program is told the largest size it can hold */
    if (vfs_size32(BIG_SIZE) == 0xFFFFFFFFu && cd && img_unmount(cd) == 0)
        score |= 1 << 5;

    if (score == 63)
        kprintf("img: past 4 GB on %c: OK, %d of 63\n", v, score);
    else
        kprintf("img: past 4 GB on %c: WRONG, %d of 63\n", v, score);
}

void img_big_selftest(void)
{
    struct vfs_dirent de;
    char p[VFS_MAX_PATH], l;
    int found = 0;

    for (l = 'D'; l <= 'Z'; l++) {
        struct vfs_mount *m = vfs_by_letter(l);

        if (!m || m->kind != VFS_KIND_FIXED
            || vfs_stat(on(p, l, "\\BIGIMAGE.ISO"), &de) != 0)
            continue;
        big_on(l);
        found++;
    }
    if (!found)
        kprintf("img: no image past 4 GB attached, that check skipped\n");
}
