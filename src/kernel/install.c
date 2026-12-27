/*
 * install.c - Install Mullion, milestone 25. See install.h.
 *
 * WHAT IT WRITES, on the whole of the disk it is given:
 *
 *   LBA 0          a protective MBR, with GRUB's boot code in it
 *   LBA 1-33       the primary GPT; the backup is in the last 33 sectors
 *   p1  2048       1 MiB, BIOS boot: GRUB's core image, raw
 *   p2  4096       100 MiB, EFI system, FAT32 MULLIONEFI: BOOTX64.EFI
 *   p3  208896     2 GiB, FAT32 MULLIONDSK: GRUB, its environment block
 *                  and the system twice, in /slots/A and /slots/B
 *   p4  4403200    the rest, FAT32 MULLION: C:, a copy of the stick's
 *
 * That is mullion.img's layout (tools/mkimg.sh) with the disk's own
 * labels, and the labels are the whole difference: the disk's GRUB
 * searches for MULLIONDSK and its menu tells the kernel `sys=MULLIONDSK
 * home=MULLION`, so a stick left plugged in beside the disk is never
 * taken for it. See vfs_set_boot_labels.
 *
 * WHAT IT COPIES comes from the system that is running: GRUB's modules
 * from the stick's MULLIONSYS, the booted slot into both of the disk's
 * slots, and the stick's C: into the disk's, boot logs left behind. The
 * disk-specific pieces - the core image already pointed at LBA 2048, the
 * MBR code that loads it, GRUB for UEFI and the menu - are files in the
 * slot, made by tools/mkslot.sh, so this file writes them and never
 * builds them.
 *
 * WHY A STATE MACHINE ON A TIMER rather than a thread: kernel threads
 * are preemptive and the VFS has no lock - updater.c's reason for doing
 * its disk writes from the message loop. Each WM_TIMER does about a
 * tenth of a second of work and returns, so the desktop keeps painting
 * and the gauge moves.
 *
 * WHAT IS FORMATTED is formatted here, rather than shipped as images:
 * a FAT32 boot sector, its FSInfo and backups, two zeroed FATs and a
 * root directory holding the label. The FSInfo free count is left
 * "unknown", as fat.c leaves it, for fat.c's reason.
 */

#include "types.h"
#include "install.h"
#include "blk.h"
#include "vfs.h"
#include "ab.h"
#include "kalloc.h"
#include "serial.h"
#include "crypto.h"
#include "timer.h"
#include "fwcfg.h"
#include "acpi.h"
#include "icon.h"
#include "user.h"
#include "gdi.h"
#include "dialog.h"
#include "window.h"
#include "control.h"
#include "wintimer.h"

#define ID_LIST      100
#define ID_INSTALL   IDOK
#define ID_CANCEL    IDCANCEL

/* The layout, in sectors. */
#define P1_START     2048ull
#define P1_LEN       2048ull
#define P2_START     4096ull
#define P2_LEN       204800ull
#define P3_START     208896ull
#define P3_LEN       4194304ull
#define P4_START     4403200ull
#define MIN_HOME     2097152ull           /* 1 GiB of C: at the least */
#define MIN_SECTORS  (P4_START + MIN_HOME + 34)
#define FAT32_MAX    0xFFFFFFFFull        /* a FAT32 volume's sector count */

#define MAX_DISKS    8
#define MAX_JOBS     4096
#define CHUNK        128                  /* sectors per write: 64 KB */
#define BUDGET_MS    120

enum { S_IDLE, S_GPT, S_FORMAT, S_MOUNT, S_LIST, S_COPY, S_FINISH,
       S_DONE, S_FAILED };

struct job {
    char     src[VFS_MAX_PATH];
    char     dst[VFS_MAX_PATH];
    uint64_t size;
    int64_t  mtime;
    uint8_t  dir;
};

struct fmt {
    struct blk_dev *dev;
    const char     *label;
    uint8_t         spc;
    uint32_t        total, fatsz, reserved;
    uint64_t        cursor, zero_end;
};

static HWND g_win, g_list, g_text, g_status, g_warn, g_ok, g_cancel;
static struct blk_dev *g_disks[MAX_DISKS];
static int  g_ndisks;
static struct blk_dev *g_target;
static struct blk_dev *g_part[4];
static struct fmt g_fmt[3];
static int  g_state, g_fmtcur, g_auto;
static char g_sys, g_slot, g_l_efi, g_l_sys, g_l_home;
static uint8_t *g_core, *g_mbr;
static uint32_t g_core_len, g_mbr_len;
static struct job *g_jobs;
static int  g_njobs, g_jcur;
static struct vfs_file *g_in, *g_out;
static uint64_t g_total, g_done;      /* in sectors' worth of work */
static char g_why[96];

static uint8_t g_zero[CHUNK * BLK_SECTOR];
static uint8_t g_buf[CHUNK * BLK_SECTOR];

static const struct vfs_ops *const g_fat_only[] = { &g_fat_ops };

/* ------------------------------------------------------------------ */
/* small strings, with no libc                                         */

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }

static void scpy(char *d, const char *s, int max)
{
    int i = 0;
    while (s[i] && i < max - 1) { d[i] = s[i]; i++; }
    d[i] = 0;
}

static void scat(char *d, const char *s, int max)
{
    int n = slen(d);
    scpy(d + n, s, max - n);
}

static void snum(char *d, uint64_t v, int max)
{
    char t[24];
    int k = 0;

    do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v);
    { int n = slen(d); while (k && n < max - 1) d[n++] = t[--k]; d[n] = 0; }
}

static char upc(char c) { return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c; }

/* "X:\" for a drive's root, which is what vfs_readdir wants for one. */
static void root_of(char *d, char letter)
{
    d[0] = letter; d[1] = ':'; d[2] = '\\'; d[3] = 0;
}

static void join(char *d, const char *dir, const char *name)
{
    int n;

    scpy(d, dir, VFS_MAX_PATH);
    n = slen(d);
    if (n && d[n - 1] != '\\') scat(d, "\\", VFS_MAX_PATH);
    scat(d, name, VFS_MAX_PATH);
}

static void fail(const char *why)
{
    scpy(g_why, why, sizeof g_why);
    g_state = S_FAILED;
    kprintf("install: FAILED - %s\n", why);
}

/* ------------------------------------------------------------------ */
/* the GPT                                                             */

static void w16le(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void w32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void w64le(uint8_t *p, uint64_t v) { w32le(p, (uint32_t)v); w32le(p + 4, (uint32_t)(v >> 32)); }

static uint32_t crc32(const uint8_t *p, uint32_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    uint32_t i;
    int k;

    for (i = 0; i < n; i++) {
        c ^= p[i];
        for (k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(c & 1));
    }
    return ~c;
}

/* A GUID as GPT stores it: the first three fields little-endian. */
static void guid(uint8_t *p, uint32_t a, uint16_t b, uint16_t c,
                 const uint8_t rest[8])
{
    int i;
    w32le(p, a); w16le(p + 4, b); w16le(p + 6, c);
    for (i = 0; i < 8; i++) p[8 + i] = rest[i];
}

static void random_guid(uint8_t *p)
{
    crypto_random(p, 16);
    p[7] = (uint8_t)((p[7] & 0x0F) | 0x40);     /* version 4 */
    p[8] = (uint8_t)((p[8] & 0x3F) | 0x80);     /* the RFC 4122 variant */
}

static const uint8_t T_BIOS[8] = { 0x74, 0x4E, 0x65, 0x65, 0x64, 0x45, 0x46, 0x49 };
static const uint8_t T_ESP[8]  = { 0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B };
static const uint8_t T_DATA[8] = { 0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7 };

static void gpt_entry(uint8_t *e, int type, uint64_t first, uint64_t last,
                      const char *name)
{
    int i;

    if (type == 0)      guid(e, 0x21686148u, 0x6449, 0x6E6F, T_BIOS);
    else if (type == 1) guid(e, 0xC12A7328u, 0xF81F, 0x11D2, T_ESP);
    else                guid(e, 0xEBD0A0A2u, 0xB9E5, 0x4433, T_DATA);
    random_guid(e + 16);
    w64le(e + 32, first);
    w64le(e + 40, last);
    for (i = 0; name[i] && i < 36; i++) w16le(e + 56 + 2 * i, (uint8_t)name[i]);
}

static uint64_t home_end(void)
{
    uint64_t end = g_target->sectors - 34;          /* the last usable */

    if (end - P4_START + 1 > FAT32_MAX) end = P4_START + FAT32_MAX - 1;
    return end;
}

/* The MBR, both GPTs and GRUB's core image, in one go: a few dozen
   sectors, and nothing on the disk is worth reading once they land. */
static int write_gpt(void)
{
    static uint8_t ents[128 * 128];
    uint8_t hdr[BLK_SECTOR], mbr[BLK_SECTOR], dguid[16];
    uint64_t n = g_target->sectors;
    uint32_t ecrc, sz, i;

    for (i = 0; i < sizeof ents; i++) ents[i] = 0;
    gpt_entry(ents + 0,   0, P1_START, P1_START + P1_LEN - 1, "BIOS boot");
    gpt_entry(ents + 128, 1, P2_START, P2_START + P2_LEN - 1, "EFI system");
    gpt_entry(ents + 256, 2, P3_START, P3_START + P3_LEN - 1, "MULLIONDSK");
    gpt_entry(ents + 384, 2, P4_START, home_end(), "MULLION");
    ecrc = crc32(ents, sizeof ents);
    random_guid(dguid);

    /* The protective MBR: GRUB's 440 bytes, then one entry of 0xEE
       covering the disk so that a tool reading only MBRs sees it full. */
    for (i = 0; i < BLK_SECTOR; i++) mbr[i] = 0;
    for (i = 0; i < 440 && i < g_mbr_len; i++) mbr[i] = g_mbr[i];
    mbr[446 + 1] = 0x00; mbr[446 + 2] = 0x02; mbr[446 + 3] = 0x00;
    mbr[446 + 4] = 0xEE;
    mbr[446 + 5] = 0xFF; mbr[446 + 6] = 0xFF; mbr[446 + 7] = 0xFF;
    w32le(mbr + 446 + 8, 1);
    sz = (n - 1 > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)(n - 1);
    w32le(mbr + 446 + 12, sz);
    mbr[510] = 0x55; mbr[511] = 0xAA;

    for (i = 0; i < 2; i++) {
        int backup = (int)i;
        uint64_t me  = backup ? n - 1 : 1;
        uint64_t alt = backup ? 1 : n - 1;
        uint64_t elba = backup ? n - 33 : 2;
        uint32_t k;

        for (k = 0; k < BLK_SECTOR; k++) hdr[k] = 0;
        hdr[0] = 'E'; hdr[1] = 'F'; hdr[2] = 'I'; hdr[3] = ' ';
        hdr[4] = 'P'; hdr[5] = 'A'; hdr[6] = 'R'; hdr[7] = 'T';
        w32le(hdr + 8, 0x00010000u);
        w32le(hdr + 12, 92);
        w64le(hdr + 24, me);
        w64le(hdr + 32, alt);
        w64le(hdr + 40, 34);
        w64le(hdr + 48, n - 34);
        for (k = 0; k < 16; k++) hdr[56 + k] = dguid[k];
        w64le(hdr + 72, elba);
        w32le(hdr + 80, 128);
        w32le(hdr + 84, 128);
        w32le(hdr + 88, ecrc);
        w32le(hdr + 16, crc32(hdr, 92));

        /* The backup's entries before its header, and the primary's
           header after its entries, so that a header never names entries
           that are not written yet. */
        if (blk_write(g_target, elba, 32, ents) < 0) return -1;
        if (blk_write(g_target, me, 1, hdr) < 0) return -1;
    }
    if (blk_write(g_target, 0, 1, mbr) < 0) return -1;

    /* GRUB's core image, raw in the BIOS boot partition. */
    for (i = 0; i < g_core_len; i += CHUNK * BLK_SECTOR) {
        uint32_t left = g_core_len - i, k;
        uint32_t take = left > CHUNK * BLK_SECTOR ? CHUNK * BLK_SECTOR : left;
        uint32_t secs = (take + BLK_SECTOR - 1) / BLK_SECTOR;

        for (k = 0; k < secs * BLK_SECTOR; k++)
            g_buf[k] = k < take ? g_core[i + k] : 0;
        if (blk_write(g_target, P1_START + i / BLK_SECTOR, secs, g_buf) < 0)
            return -1;
    }
    kprintf("install: %s partitioned, GPT and %u bytes of GRUB written\n",
            g_target->name, g_core_len);
    return 0;
}

/* ------------------------------------------------------------------ */
/* FAT32                                                               */

/* The FAT's size by the formula in Microsoft's FAT specification, and a
   cluster size that leaves the volume FAT32 by fat.c's own count. */
static void fmt_plan(struct fmt *f, struct blk_dev *dev, const char *label,
                     uint8_t spc)
{
    uint32_t data, clusters;

    f->dev = dev;
    f->label = label;
    f->reserved = 32;
    f->total = (uint32_t)dev->sectors;
    for (;;) {
        uint32_t t1 = f->total - f->reserved;
        uint32_t t2 = (256u * spc + 2) / 2;

        f->fatsz = (t1 + t2 - 1) / t2;
        data = f->total - f->reserved - 2 * f->fatsz;
        clusters = data / spc;
        if (clusters >= 70000 || spc == 1) break;
        spc /= 2;
    }
    f->spc = spc;
    f->cursor = 1;
    f->zero_end = f->reserved + 2ull * f->fatsz + spc;
    kprintf("install: %s will be %s, %u sectors, %u per cluster, FAT %u\n",
            dev->name, label, f->total, spc, f->fatsz);
}

static int fmt_finish(struct fmt *f)
{
    uint8_t s[BLK_SECTOR];
    uint32_t vid;
    int i;

    /* The two FATs' first entries: the media, and end of chain for the
       reserved entry and for the root directory in cluster 2. */
    for (i = 0; i < BLK_SECTOR; i++) s[i] = 0;
    w32le(s, 0x0FFFFFF8u);
    w32le(s + 4, 0x0FFFFFFFu);
    w32le(s + 8, 0x0FFFFFFFu);
    if (blk_write(f->dev, f->reserved, 1, s) < 0) return -1;
    if (blk_write(f->dev, f->reserved + f->fatsz, 1, s) < 0) return -1;

    /* The root directory's first entry is the label. */
    for (i = 0; i < BLK_SECTOR; i++) s[i] = 0;
    for (i = 0; i < 11; i++) s[i] = (uint8_t)(i < slen(f->label) ? f->label[i] : ' ');
    s[11] = 0x08;
    if (blk_write(f->dev, f->reserved + 2ull * f->fatsz, 1, s) < 0) return -1;

    /* FSInfo, at 1 and its backup at 7. */
    for (i = 0; i < BLK_SECTOR; i++) s[i] = 0;
    w32le(s, 0x41615252u);
    w32le(s + 484, 0x61417272u);
    w32le(s + 488, 0xFFFFFFFFu);
    w32le(s + 492, 0xFFFFFFFFu);
    s[510] = 0x55; s[511] = 0xAA;
    if (blk_write(f->dev, 1, 1, s) < 0) return -1;
    if (blk_write(f->dev, 7, 1, s) < 0) return -1;

    /* The boot sector last, so that a format cut short is not a volume. */
    for (i = 0; i < BLK_SECTOR; i++) s[i] = 0;
    s[0] = 0xEB; s[1] = 0x58; s[2] = 0x90;
    for (i = 0; i < 8; i++) s[3 + i] = (uint8_t)"MULLION "[i];
    w16le(s + 11, BLK_SECTOR);
    s[13] = f->spc;
    w16le(s + 14, f->reserved);
    s[16] = 2;
    s[21] = 0xF8;
    w16le(s + 24, 63);
    w16le(s + 26, 255);
    w32le(s + 28, (uint32_t)(f->dev->start));
    w32le(s + 32, f->total);
    w32le(s + 36, f->fatsz);
    w32le(s + 44, 2);
    w16le(s + 48, 1);
    w16le(s + 50, 6);
    s[64] = 0x80;
    s[66] = 0x29;
    crypto_random(&vid, 4);
    w32le(s + 67, vid);
    for (i = 0; i < 11; i++) s[71 + i] = (uint8_t)(i < slen(f->label) ? f->label[i] : ' ');
    for (i = 0; i < 8; i++) s[82 + i] = (uint8_t)"FAT32   "[i];
    /* Not bootable: INT 18h, which asks the firmware for the next device. */
    s[90] = 0xCD; s[91] = 0x18; s[92] = 0xEB; s[93] = 0xFE;
    s[510] = 0x55; s[511] = 0xAA;
    if (blk_write(f->dev, 6, 1, s) < 0) return -1;
    if (blk_write(f->dev, 0, 1, s) < 0) return -1;
    kprintf("install: %s formatted as %s\n", f->dev->name, f->label);
    return 0;
}

/* ------------------------------------------------------------------ */
/* the copy list                                                       */

static int add_job(const char *src, const char *dst, uint64_t size,
                   int64_t mtime, int dir)
{
    struct job *j;

    if (g_njobs >= MAX_JOBS) { fail("more files than the installer can list"); return -1; }
    j = &g_jobs[g_njobs++];
    scpy(j->src, src ? src : "", VFS_MAX_PATH);
    scpy(j->dst, dst, VFS_MAX_PATH);
    j->size = size;
    j->mtime = mtime;
    j->dir = (uint8_t)dir;
    if (!dir) g_total += (size + BLK_SECTOR - 1) / BLK_SECTOR;
    return 0;
}

static int is_boot_log(const char *n)
{
    int k = slen(n);

    return k > 8 && upc(n[0]) == 'B' && upc(n[1]) == 'O' && upc(n[2]) == 'O'
        && upc(n[3]) == 'T' && n[k - 4] == '.' && upc(n[k - 3]) == 'L'
        && upc(n[k - 2]) == 'O' && upc(n[k - 1]) == 'G';
}

/* Everything under src, into dst - which is made first when `self`.
   At the root of the stick's C: the boot logs stay behind: they are the
   stick's history and not the disk's. */
static int walk(const char *src, const char *dst, int self, int depth)
{
    struct vfs_dirent e;
    char s[VFS_MAX_PATH], d[VFS_MAX_PATH];
    int i;

    if (depth > 8) return 0;
    if (self && add_job(0, dst, 0, 0, 1) < 0) return -1;
    for (i = 0; vfs_readdir(src, i, &e) == 0; i++) {
        const char *name = e.long_name[0] ? e.long_name : e.name;

        if (name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2])))
            continue;
        if (depth == 0 && !self && is_boot_log(e.name)) continue;
        join(s, src, e.name);
        join(d, dst, name);
        if (e.attr & VFS_ATTR_DIRECTORY) {
            if (walk(s, d, 1, depth + 1) < 0) return -1;
        } else if (add_job(s, d, e.size, e.mtime, 0) < 0) {
            return -1;
        }
    }
    return 0;
}

static int make_list(void)
{
    char s[VFS_MAX_PATH], d[VFS_MAX_PATH], sd[VFS_MAX_PATH], dd[VFS_MAX_PATH];
    char slot[16] = "\\SLOTS\\";

    slot[7] = g_slot; slot[8] = 0;
    g_njobs = g_jcur = 0;

    root_of(d, g_l_sys);
    join(dd, d, "boot");            add_job(0, dd, 0, 0, 1);
    join(dd, d, "boot\\grub");      add_job(0, dd, 0, 0, 1);
    join(dd, d, "slots");           add_job(0, dd, 0, 0, 1);

    root_of(s, g_sys);
    join(sd, s, "boot\\grub\\i386-pc");    join(dd, d, "boot\\grub\\i386-pc");
    if (walk(sd, dd, 1, 1) < 0) return -1;
    join(sd, s, "boot\\grub\\x86_64-efi"); join(dd, d, "boot\\grub\\x86_64-efi");
    if (walk(sd, dd, 1, 1) < 0) return -1;

    sd[0] = g_sys; sd[1] = ':'; sd[2] = 0; scat(sd, slot, VFS_MAX_PATH);
    join(dd, d, "slots\\A");
    if (walk(sd, dd, 1, 1) < 0) return -1;
    join(dd, d, "slots\\B");
    if (walk(sd, dd, 1, 1) < 0) return -1;

    {
        struct vfs_dirent e;

        join(s, sd, "grub-disk.cfg");
        join(dd, d, "boot\\grub\\grub.cfg");
        if (vfs_stat(s, &e) == 0) add_job(s, dd, e.size, e.mtime, 0);

        root_of(d, g_l_efi);
        join(dd, d, "EFI");             add_job(0, dd, 0, 0, 1);
        join(dd, d, "EFI\\BOOT");       add_job(0, dd, 0, 0, 1);
        join(s, sd, "bootx64-disk.efi");
        join(dd, d, "EFI\\BOOT\\BOOTX64.EFI");
        if (vfs_stat(s, &e) == 0) add_job(s, dd, e.size, e.mtime, 0);
    }

    root_of(s, 'C');
    root_of(d, g_l_home);
    if (walk(s, d, 0, 0) < 0) return -1;

    kprintf("install: %d things to copy, %lu sectors of work in all\n",
            g_njobs, g_total);
    return g_state == S_FAILED ? -1 : 0;
}

/* One step of the copy: a directory, or 64 KB of a file. Non-zero when
   there is nothing left. */
static int copy_step(void)
{
    struct job *j;
    int n;

    if (g_jcur >= g_njobs) return 1;
    j = &g_jobs[g_jcur];
    if (j->dir) {
        struct vfs_dirent e;

        if (vfs_stat(j->dst, &e) != 0 && vfs_mkdir(j->dst) != 0) {
            fail("a folder could not be made on the disk");
            kprintf("install: mkdir %s refused\n", j->dst);
            return 1;
        }
        g_jcur++;
        return 0;
    }
    if (!g_in) {
        if (vfs_open(j->src, &g_in) != 0) {
            kprintf("install: %s could not be opened, skipped\n", j->src);
            g_in = 0;
            g_done += (j->size + BLK_SECTOR - 1) / BLK_SECTOR;
            g_jcur++;
            return 0;
        }
        if (vfs_create(j->dst, &g_out) != 0) {
            vfs_close(g_in); g_in = 0;
            kprintf("install: %s could not be created\n", j->dst);
            fail("a file could not be written to the disk");
            return 1;
        }
        if (g_status) {
            char t[VFS_MAX_PATH + 16] = "Copying ";
            scat(t, j->dst, sizeof t);
            SetWindowText(g_status, t);
        }
    }
    n = vfs_read(g_in, g_buf, sizeof g_buf);
    if (n < 0) {
        fail("a file on the stick could not be read");
        kprintf("install: read of %s failed\n", j->src);
        return 1;
    }
    if (n > 0) {
        if (vfs_write(g_out, g_buf, (uint32_t)n) != n) {
            fail("the disk would not take a file; it may be full");
            kprintf("install: write of %s failed\n", j->dst);
            return 1;
        }
        g_done += ((uint32_t)n + BLK_SECTOR - 1) / BLK_SECTOR;
    }
    if (n < (int)sizeof g_buf) {
        if (j->mtime) vfs_set_mtime(g_out, j->mtime);
        vfs_close(g_out);
        vfs_close(g_in);
        g_in = g_out = 0;
        g_jcur++;
    }
    return 0;
}

/* GRUB's environment block, as grub-editenv makes it: slot A good. */
static int write_grubenv(void)
{
    char path[VFS_MAX_PATH], d[8];
    struct vfs_file *f;
    const char *head = "# GRUB Environment Block\nslot=A\n";
    int i, n = slen(head);

    for (i = 0; i < AB_ENV_LEN; i++) g_buf[i] = (uint8_t)(i < n ? head[i] : '#');
    root_of(d, g_l_sys);
    join(path, d, "boot\\grub\\grubenv");
    if (vfs_create(path, &f) != 0) return -1;
    if (vfs_write(f, g_buf, AB_ENV_LEN) != AB_ENV_LEN) { vfs_close(f); return -1; }
    vfs_close(f);
    return 0;
}

/* ------------------------------------------------------------------ */
/* the target                                                          */

static struct blk_dev *disk_of(struct blk_dev *d)
{
    while (d && d->parent) d = d->parent;
    return d;
}

static struct blk_dev *disk_of_letter(char l)
{
    struct vfs_mount *m = l ? vfs_by_letter(l) : 0;
    return m ? disk_of(m->dev) : 0;
}

static void find_disks(void)
{
    struct blk_dev *src1 = disk_of_letter(g_sys), *src2 = disk_of_letter('C');
    int i;

    g_ndisks = 0;
    for (i = 0; i < blk_count() && g_ndisks < MAX_DISKS; i++) {
        struct blk_dev *d = blk_at(i);

        if (!d || d->parent || !blk_can_write(d)) continue;
        if (d == src1 || d == src2) continue;
        if (d->sectors < MIN_SECTORS) continue;
        g_disks[g_ndisks++] = d;
    }
}

/* "sda   244 GB   MULLIONLOG, EFI": the size as the sticker says it,
   in thousands, and the names of what is on it now. */
static void describe(char *t, int max, struct blk_dev *d)
{
    char l;
    int any = 0;

    scpy(t, d->name, max);
    scat(t, "    ", max);
    snum(t, d->sectors / 1953125ull, max);       /* 10^9 / 512 */
    scat(t, " GB    ", max);
    for (l = 'A'; l <= 'Z'; l++) {
        struct vfs_mount *m = vfs_by_letter(l);

        if (!m || disk_of(m->dev) != d) continue;
        if (any) scat(t, ", ", max);
        {
            char s[4] = { l, ':', ' ', 0 };
            scat(t, s, max);
        }
        scat(t, m->label[0] ? m->label : "no label", max);
        any = 1;
    }
    if (!any) scat(t, "nothing Mullion can read", max);
}

static char free_letter(void)
{
    char l;

    for (l = 'D'; l <= 'Z'; l++) if (!vfs_by_letter(l)) return l;
    return 0;
}

/* What the stick has to carry, read before the disk is touched, so that
   a stick from before the installer is refused while there is nothing
   to lose. */
static int prepare(void)
{
    char p[VFS_MAX_PATH];
    struct vfs_dirent e;

    g_sys = ab_sys_letter();
    g_slot = ab_booted();
    if (!g_sys || !g_slot) {
        fail("Mullion is not running from an installable stick");
        return -1;
    }
    p[0] = g_sys; p[1] = ':'; p[2] = 0;
    scat(p, "\\SLOTS\\", sizeof p);
    { char s[2] = { g_slot, 0 }; scat(p, s, sizeof p); }
    {
        char q[VFS_MAX_PATH];

        if (g_core) kfree(g_core);
        if (g_mbr) kfree(g_mbr);
        join(q, p, "core-disk.img");
        g_core = vfs_read_all(q, P1_LEN * BLK_SECTOR, &g_core_len, 0);
        join(q, p, "mbr-disk.bin");
        g_mbr = vfs_read_all(q, 512, &g_mbr_len, 0);
        if (!g_core || !g_mbr || g_mbr_len < 440) {
            fail("the system on this stick is older than the installer");
            return -1;
        }
        join(q, p, "grub-disk.cfg");
        if (vfs_stat(q, &e) != 0) { fail("the stick has no menu for a disk"); return -1; }
        join(q, p, "bootx64-disk.efi");
        if (vfs_stat(q, &e) != 0) { fail("the stick has no GRUB for UEFI"); return -1; }
    }
    return 0;
}

/* Take the old volumes off the disk, and its old partitions. */
static int release_disk(void)
{
    char l;
    int i;

    for (l = 'A'; l <= 'Z'; l++) {
        struct vfs_mount *m = vfs_by_letter(l);

        if (!m || disk_of(m->dev) != g_target) continue;
        if (vfs_unmount(l) != 0) {
            fail("a file on that disk is open");
            return -1;
        }
        kprintf("install: %c: taken off %s\n", l, g_target->name);
    }
    for (i = blk_count() - 1; i >= 0; i--) {
        struct blk_dev *d = blk_at(i);

        if (d && d != g_target && disk_of(d) == g_target) blk_unregister(d);
    }
    return 0;
}

static void part_name(char *out, const char *disk, int index)
{
    int i = 0;

    while (disk[i] && i < BLK_NAME_LEN - 4) { out[i] = disk[i]; i++; }
    out[i++] = 'p';
    out[i++] = (char)('0' + index);
    out[i] = 0;
}

static int make_parts(void)
{
    static const uint64_t start[4] = { P1_START, P2_START, P3_START, P4_START };
    uint64_t len[4];
    int i;

    len[0] = P1_LEN; len[1] = P2_LEN; len[2] = P3_LEN;
    len[3] = home_end() - P4_START + 1;
    for (i = 0; i < 4; i++) {
        char name[BLK_NAME_LEN];

        part_name(name, g_target->name, i + 1);
        g_part[i] = blk_partition(g_target, name, start[i], len[i]);
        if (!g_part[i]) { fail("the new partitions could not be set up"); return -1; }
    }
    fmt_plan(&g_fmt[0], g_part[1], "MULLIONEFI", 1);
    fmt_plan(&g_fmt[1], g_part[2], "MULLIONDSK", 8);
    fmt_plan(&g_fmt[2], g_part[3], "MULLION", 64);
    g_total = 0;
    for (i = 0; i < 3; i++) g_total += g_fmt[i].zero_end;
    g_done = 0;
    return 0;
}

/* ------------------------------------------------------------------ */
/* the work, a tenth of a second at a time                             */

static void set_status(const char *t)
{
    if (g_status) SetWindowText(g_status, t);
}

static void finished(void)
{
    if (g_win) win_kill_timer(g_win, 1);
    if (g_state == S_DONE) {
        kprintf("install: done - %s holds Mullion\n", g_target->name);
        set_status("Finished.");
    } else {
        set_status("The installation stopped.");
    }
    if (g_auto) {
        kprintf("install: unattended, switching off\n");
        acpi_poweroff();
        return;
    }
    if (g_cancel) { SetWindowText(g_cancel, "Close"); EnableWindow(g_cancel, TRUE); }
    if (g_win) InvalidateRect(g_win, NULL, TRUE);
    if (g_state == S_DONE) {
        MessageBox(g_win, "Mullion is on the disk now.\n\nSwitch the computer "
                   "off, take the stick out, and switch it on again: it "
                   "will start from the disk.", "Install Mullion", MB_OK);
    } else {
        char t[160] = "The installation stopped: ";
        scat(t, g_why, sizeof t);
        scat(t, ".\n\nThe disk cannot be used as it is. Choose it again to "
             "start over.", sizeof t);
        MessageBox(g_win, t, "Install Mullion", MB_OK);
    }
}

static void step(void)
{
    DWORD t0;

    /*
     * Paint first. PeekMessage hands out a due timer before a paint, and
     * a tick that takes longer than its interval is always due - so the
     * desktop was never repainted while the install ran, the message box
     * that started it left a hole, and the gauge drew into nothing.
     */
    msg_flush_paints();
    t0 = timer_ms();

    while (timer_ms() - t0 < BUDGET_MS) {
        switch (g_state) {
        case S_GPT:
            set_status("Writing the partition table");
            if (release_disk() < 0) break;
            if (write_gpt() < 0) { fail("the disk would not take the partition table"); break; }
            if (make_parts() < 0) break;
            g_fmtcur = 0;
            g_state = S_FORMAT;
            {
                char t[48] = "Formatting ";
                scat(t, g_fmt[0].label, sizeof t);
                set_status(t);
            }
            return;                 /* let the status paint */

        case S_FORMAT: {
            struct fmt *f = &g_fmt[g_fmtcur];

            if (f->cursor < f->zero_end) {
                uint64_t left = f->zero_end - f->cursor;
                uint32_t n = left > CHUNK ? CHUNK : (uint32_t)left;

                if (blk_write(f->dev, f->cursor, n, g_zero) < 0) {
                    fail("the disk would not take a write");
                    break;
                }
                f->cursor += n;
                g_done += n;
                break;
            }
            if (fmt_finish(f) < 0) { fail("the disk would not take a write"); break; }
            if (++g_fmtcur == 3) { g_state = S_MOUNT; break; }
            {
                char t[48] = "Formatting ";
                scat(t, g_fmt[g_fmtcur].label, sizeof t);
                set_status(t);
            }
            return;
        }

        case S_MOUNT: {
            char *letters[3];
            int i;

            letters[0] = &g_l_efi; letters[1] = &g_l_sys; letters[2] = &g_l_home;
            blk_flush(g_target);
            for (i = 0; i < 3; i++) {
                *letters[i] = free_letter();
                if (!*letters[i] ||
                    vfs_mount_dev(g_part[i + 1], *letters[i], VFS_KIND_FIXED,
                                  g_fat_only, 1) != 0 ||
                    vfs_by_letter(*letters[i])->read_only) {
                    fail("a new volume would not mount for writing");
                    break;
                }
            }
            if (g_state != S_FAILED) g_state = S_LIST;
            break;
        }

        case S_LIST:
            set_status("Making a list of the files");
            if (!g_jobs) g_jobs = kalloc(sizeof(struct job) * MAX_JOBS);
            if (!g_jobs) { fail("there is not enough memory"); break; }
            if (make_list() < 0) break;
            g_state = S_COPY;
            return;

        case S_COPY:
            if (copy_step()) {
                if (g_state != S_FAILED) g_state = S_FINISH;
            }
            break;

        case S_FINISH:
            set_status("Finishing");
            if (write_grubenv() < 0) { fail("GRUB's settings could not be written"); break; }
            blk_flush(g_target);
            g_done = g_total;
            g_state = S_DONE;
            break;

        default:
            break;
        }
        if (g_state == S_DONE || g_state == S_FAILED) {
            if (g_in) { vfs_close(g_in); g_in = 0; }
            if (g_out) { vfs_close(g_out); g_out = 0; }
            finished();
            return;
        }
    }
    if (g_win) InvalidateRect(g_win, NULL, FALSE);
}

static void start(struct blk_dev *d)
{
    g_target = d;
    g_why[0] = 0;
    kprintf("install: installing slot %c onto %s, %lu sectors\n",
            g_slot, d->name, d->sectors);
    g_state = S_GPT;
    if (g_list) ShowWindow(g_list, SW_HIDE);
    if (g_warn) ShowWindow(g_warn, SW_HIDE);
    if (g_ok) EnableWindow(g_ok, FALSE);
    if (g_cancel) EnableWindow(g_cancel, FALSE);
    if (g_text) SetWindowText(g_text, "Mullion is being installed. This takes a "
                              "minute or two; do not switch the computer off.");
    if (g_win) win_set_timer(g_win, 1, 1, 0);
    else for (;;) {             /* no window: a harness with no desktop */
        step();
        if (g_state == S_DONE || g_state == S_FAILED) break;
    }
}

/* ------------------------------------------------------------------ */
/* the window                                                          */

static int du_x(int v) { return v * (int)LOWORD(GetDialogBaseUnits()) / 4; }
static int du_y(int v) { return v * (int)HIWORD(GetDialogBaseUnits()) / 8; }

static void gauge_rect(RECT *r)
{
    r->left = du_x(8); r->right = du_x(232);
    r->top = du_y(52); r->bottom = du_y(66);
}

static void paint(HWND h)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);

    if (g_state != S_IDLE) {
        RECT r, f;
        char t[8] = "";
        uint64_t pc = g_total ? g_done * 100 / g_total : 0;
        int w, n, x, y;
        HBRUSH navy = CreateSolidBrush(RGB(0, 0, 128));

        if (pc > 100) pc = 100;
        if (g_state == S_FAILED) pc = 0;
        gauge_rect(&r);
        FrameRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
        f = r; f.left++; f.top++; f.right--; f.bottom--;
        w = (int)((f.right - f.left) * pc / 100);
        snum(t, pc, sizeof t);
        scat(t, "%", sizeof t);
        n = slen(t);
        x = (r.left + r.right) / 2 - (int)LOWORD(GetTextExtent(dc, t, n)) / 2;
        y = (r.top + r.bottom) / 2 - (int)HIWORD(GetTextExtent(dc, t, n)) / 2;
        SetBkMode(dc, TRANSPARENT);

        /* The 3.1 Setup gauge: blue to the left with the figure in white,
           white to the right with the figure in blue. */
        SaveDC(dc);
        IntersectClipRect(dc, f.left, f.top, f.left + w, f.bottom);
        { RECT b = f; b.right = f.left + w; FillRect(dc, &b, navy); }
        SetTextColor(dc, RGB(255, 255, 255));
        TextOut(dc, x, y, t, n);
        RestoreDC(dc, -1);
        SaveDC(dc);
        IntersectClipRect(dc, f.left + w, f.top, f.right, f.bottom);
        { RECT b = f; b.left = f.left + w; FillRect(dc, &b, (HBRUSH)GetStockObject(WHITE_BRUSH)); }
        SetTextColor(dc, RGB(0, 0, 128));
        TextOut(dc, x, y, t, n);
        RestoreDC(dc, -1);
        DeleteObject(navy);
    }
    EndPaint(h, &ps);
}

static void install_clicked(HWND h)
{
    int sel = g_list ? listbox_cursel(g_list) : -1;
    char t[200];

    if (sel < 0 || sel >= g_ndisks) {
        MessageBox(h, "Choose the disk to install Mullion on.", "Install Mullion", MB_OK);
        return;
    }
    if (prepare() < 0) {
        char m[160] = "Mullion cannot be installed from here: ";
        scat(m, g_why, sizeof m);
        scat(m, ".", sizeof m);
        MessageBox(h, m, "Install Mullion", MB_OK);
        g_state = S_IDLE;
        return;
    }
    scpy(t, "Everything on ", sizeof t);
    describe(t + slen(t), (int)sizeof t - slen(t), g_disks[sel]);
    scat(t, " will be erased.\n\nInstall Mullion on this disk?", sizeof t);
    if (MessageBox(h, t, "Install Mullion", MB_YESNO) != IDYES) return;
    start(g_disks[sel]);
}

static LRESULT inst_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_COMMAND:
        if (wp == ID_INSTALL && g_state == S_IDLE) { install_clicked(h); return 0; }
        if (wp == ID_CANCEL) {
            if (g_state == S_IDLE || g_state == S_DONE || g_state == S_FAILED)
                DestroyWindow(h);
            return 0;
        }
        if (wp == ID_LIST && HIWORD(lp) == LBN_DBLCLK && g_state == S_IDLE) {
            install_clicked(h);
            return 0;
        }
        break;
    case WM_TIMER:
        if (g_state != S_IDLE && g_state != S_DONE && g_state != S_FAILED) step();
        return 0;
    case WM_PAINT:
        paint(h);
        return 0;
    case WM_CLOSE:
        if (g_state != S_IDLE && g_state != S_DONE && g_state != S_FAILED) return 0;
        break;
    case WM_QUERYENDSESSION:
        /* Not while a disk is half written: Shut Down asks every window
           first, and this one says no until it has finished. */
        if (g_state != S_IDLE && g_state != S_DONE && g_state != S_FAILED) {
            kprintf("install: the session may not end during an install\n");
            return FALSE;
        }
        return TRUE;
    case WM_DESTROY:
        win_kill_timer(h, 1);
        g_win = g_list = g_text = g_status = g_warn = g_ok = g_cancel = 0;
        if (g_state == S_DONE || g_state == S_FAILED) g_state = S_IDLE;
        break;
    }
    return DefWindowProc(h, msg, wp, lp);
}

void install_init(void)
{
    WNDCLASS wc;

    wc.style         = 0;
    wc.lpfnWndProc   = inst_proc;
    wc.cbClsExtra    = 0;
    wc.cbWndExtra    = 0;
    wc.hInstance     = 0;
    wc.hIcon         = IDI_APP;
    wc.hCursor       = 0;
    /* A dialog is white in 3.x - see "Looking like 1993, not 1995". */
    wc.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
    wc.lpszMenuName  = NULL;
    wc.lpszClassName = "MullionInstall";
    RegisterClass(&wc);
}

static HWND child(const char *cls, const char *text, DWORD style, int x,
                  int y, int w, int hgt, int id)
{
    return CreateWindow(cls, text, WS_CHILD | WS_VISIBLE | style,
                        du_x(x), du_y(y), du_x(w), du_y(hgt), g_win,
                        (HMENU)id, 0, NULL);
}

void install_open(void)
{
    RECT wr, cr;
    int i;

    if (g_win) { SetActiveWindow(g_win); return; }
    if (g_state != S_IDLE) return;

    g_win = CreateWindow("MullionInstall", "Install Mullion",
                         WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                         60, 60, du_x(240) + 8, du_y(116) + 30, 0, 0, 0, NULL);
    if (!g_win) return;
    GetWindowRect(g_win, &wr);
    GetClientRect(g_win, &cr);
    MoveWindow(g_win, wr.left, wr.top,
               (wr.right - wr.left) + du_x(240) - cr.right,
               (wr.bottom - wr.top) + du_y(116) - cr.bottom, TRUE);

    g_text = child("STATIC", "Install Mullion copies the system on this stick "
                   "onto a disk in this computer, so that it starts without "
                   "the stick.", SS_LEFT, 8, 6, 224, 24, 0);
    g_status = child("STATIC", "&Disk to install on:", SS_LEFT, 8, 34, 224, 9, 0);
    g_list = child("LISTBOX", "", WS_BORDER | WS_VSCROLL | LBS_NOTIFY,
                   8, 44, 224, 36, ID_LIST);
    g_warn = child("STATIC", "Everything on the disk you choose is erased.", SS_LEFT,
          8, 82, 224, 9, 0);
    g_ok = child("BUTTON", "Install", BS_DEFPUSHBUTTON, 128, 96, 48, 14, ID_INSTALL);
    g_cancel = child("BUTTON", "Cancel", 0, 184, 96, 48, 14, ID_CANCEL);

    g_sys = ab_sys_letter();
    find_disks();
    for (i = 0; i < g_ndisks; i++) {
        char t[120];
        describe(t, sizeof t, g_disks[i]);
        listbox_add(g_list, t);
    }
    if (g_ndisks) {
        listbox_select(g_list, 0);
    } else {
        listbox_add(g_list, "(no disk here can take Mullion)");
        EnableWindow(g_ok, FALSE);
    }
    ShowWindow(g_win, SW_SHOWNORMAL);
    SetActiveWindow(g_win);
    SetFocus(g_list);
    kprintf("install: window opened, %d disk%s offered\n", g_ndisks,
            g_ndisks == 1 ? "" : "s");
}

void install_boot(void)
{
    if (!fwcfg_flag("opt/mullion/autoinstall")) return;
    g_auto = 1;
    install_open();
    if (!g_ndisks) {
        kprintf("install: unattended, but no disk can take Mullion\n");
        acpi_poweroff();
        return;
    }
    if (prepare() < 0) { finished(); return; }
    start(g_disks[0]);
}

/* ------------------------------------------------------------------ */
/* GROWING THE STICK'S C:, milestone 44                                */

/*
 * mullion.img is written to a stick byte for byte, so its partitions are
 * as large as the download: C:, the fourth and last, is 64 MB on a stick
 * of 16 GB or more. Asked for by the person whose project this is in
 * December 2026, the way most live images do it: at the first boot the
 * last partition is grown to fill the stick.
 *
 * Only when C: is MULLIONLOG - the stick's, never an installed disk's -
 * on a GPT behind a protective MBR, as the last partition, with at least
 * 64 MB of the stick unused after it. FAT16 stops at 2 GB, so C: is made
 * again as FAT32 and its files written back:
 *
 *   1. every file and directory on C: staged, raw, in the space past the
 *      image - the end of the partition-to-be, which neither the format
 *      (it clears only the start) nor the files written back (they fill
 *      clusters from the bottom) reach - with an index in its last MiB;
 *   2. C: taken away, the GPT rewritten: partition 4 to the stick's end,
 *      the backup header and entries moved there, the protective MBR's
 *      size with them;
 *   3. the partition formatted FAT32, labelled MULLIONLOG again;
 *   4. mounted at C: again, the files written back, the index wiped.
 *
 * **A POWER CUT AFTER 2 IS RECOVERED**: a MULLIONLOG volume with no
 * \MULLION and an index in its last MiB is written back from the index
 * at the next boot, which then restarts so that C: is assigned again.
 * `grow=off` on the boot line leaves the stick as it is.
 */
#define GROW_MAX     768
#define GROW_ENT     160                  /* bytes an index entry */
#define GROW_PATH    128

struct gfile {
    char     path[GROW_PATH];             /* "\MULLION\WIN.INI", long names */
    uint64_t at;                          /* absolute LBA of its bytes */
    uint32_t size;
    uint8_t  attr, dir;
    int64_t  mtime;
};

static struct gfile g_gf[GROW_MAX];
static int g_ngf, g_grow_off, g_grow_stop;
static uint8_t g_gidx[512 + GROW_MAX * GROW_ENT];

void install_grow_disable(void) { g_grow_off = 1; }

static uint32_t r32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint64_t r64(const uint8_t *p) { return r32(p) | (uint64_t)r32(p + 4) << 32; }

/* Every file and directory under DIR (C:-relative, "" for the root),
   recorded, and each file's bytes counted: 0, or -1 past the limits. */
static int grow_walk(char letter, const char *dir, int depth, uint64_t *bytes)
{
    struct vfs_dirent de;
    char p[GROW_PATH + 4];
    int i;

    if (depth > 8) return -1;
    p[0] = letter; p[1] = ':';
    scpy(p + 2, dir[0] ? dir : "\\", sizeof p - 2);
    for (i = 0; vfs_readdir(p, i, &de) == 0; i++) {
        const char *nm = de.long_name[0] ? de.long_name : de.name;
        struct gfile *g;

        if (de.attr & VFS_ATTR_VOLUME) continue;
        if (nm[0] == '.' && (!nm[1] || (nm[1] == '.' && !nm[2]))) continue;
        if (g_ngf >= GROW_MAX) return -1;
        g = &g_gf[g_ngf++];
        scpy(g->path, dir, GROW_PATH);
        scat(g->path, "\\", GROW_PATH);
        scat(g->path, nm, GROW_PATH);
        if (slen(g->path) >= GROW_PATH - 1) return -1;
        g->attr = de.attr;
        g->dir = (de.attr & VFS_ATTR_DIRECTORY) != 0;
        g->size = (uint32_t)de.size;
        g->mtime = de.mtime;
        g->at = 0;
        if (g->dir) {
            char sub[GROW_PATH];

            scpy(sub, g->path, sizeof sub);
            if (grow_walk(letter, sub, depth + 1, bytes) < 0) return -1;
        } else {
            if (de.size > 0xFFFFFFFFull) return -1;
            *bytes += (de.size + BLK_SECTOR - 1) / BLK_SECTOR * BLK_SECTOR;
        }
    }
    return 0;
}

/* The index, written to or read from the MiB at IDX. */
static int grow_index_write(struct blk_dev *disk, uint64_t idx, int wipe)
{
    uint32_t n = 512 + (uint32_t)g_ngf * GROW_ENT, i, secs;

    for (i = 0; i < sizeof g_gidx; i++) g_gidx[i] = 0;
    if (!wipe) {
        for (i = 0; i < 8; i++) g_gidx[i] = (uint8_t)"MULLGROW"[i];
        w32le(g_gidx + 8, (uint32_t)g_ngf);
        for (i = 0; i < (uint32_t)g_ngf; i++) {
            uint8_t *e = g_gidx + 512 + i * GROW_ENT;
            int k;

            for (k = 0; k < GROW_PATH && g_gf[i].path[k]; k++)
                e[k] = (uint8_t)g_gf[i].path[k];
            w64le(e + 128, g_gf[i].at);
            w32le(e + 136, g_gf[i].size);
            e[140] = g_gf[i].attr;
            e[141] = g_gf[i].dir;
            w64le(e + 144, (uint64_t)g_gf[i].mtime);
        }
        w32le(g_gidx + 12, crc32(g_gidx + 512, n - 512));
    } else {
        n = 512;
    }
    secs = (n + BLK_SECTOR - 1) / BLK_SECTOR;
    for (i = 0; i < secs; i += CHUNK) {
        uint32_t c = secs - i < CHUNK ? secs - i : CHUNK;

        if (blk_write(disk, idx + i, c, g_gidx + i * BLK_SECTOR) < 0) return -1;
    }
    return blk_flush(disk);
}

static int grow_index_read(struct blk_dev *disk, uint64_t idx)
{
    uint32_t n, i, secs;

    if (blk_read(disk, idx, 1, g_gidx) < 0) return -1;
    for (i = 0; i < 8; i++) if (g_gidx[i] != (uint8_t)"MULLGROW"[i]) return -1;
    g_ngf = (int)r32(g_gidx + 8);
    if (g_ngf <= 0 || g_ngf > GROW_MAX) return -1;
    n = 512 + (uint32_t)g_ngf * GROW_ENT;
    secs = (n + BLK_SECTOR - 1) / BLK_SECTOR;
    for (i = 1; i < secs; i += CHUNK) {
        uint32_t c = secs - i < CHUNK ? secs - i : CHUNK;

        if (blk_read(disk, idx + i, c, g_gidx + i * BLK_SECTOR) < 0) return -1;
    }
    if (crc32(g_gidx + 512, n - 512) != r32(g_gidx + 12)) return -1;
    for (i = 0; i < (uint32_t)g_ngf; i++) {
        const uint8_t *e = g_gidx + 512 + i * GROW_ENT;
        int k;

        for (k = 0; k < GROW_PATH - 1 && e[k]; k++) g_gf[i].path[k] = (char)e[k];
        g_gf[i].path[k] = 0;
        g_gf[i].at = r64(e + 128);
        g_gf[i].size = r32(e + 136);
        g_gf[i].attr = e[140];
        g_gf[i].dir = e[141];
        g_gf[i].mtime = (int64_t)r64(e + 144);
    }
    return 0;
}

/* Each file's bytes from C: to the stick, from LBA AT upwards. */
static int grow_stage(char letter, struct blk_dev *disk, uint64_t at)
{
    char p[GROW_PATH + 4];
    int i;

    for (i = 0; i < g_ngf; i++) {
        struct gfile *g = &g_gf[i];
        struct vfs_file *f;
        uint32_t done = 0;

        if (g->dir) continue;
        g->at = at;
        p[0] = letter; p[1] = ':';
        scpy(p + 2, g->path, sizeof p - 2);
        if (vfs_open(p, &f) != 0) return -1;
        while (done < g->size) {
            uint32_t want = g->size - done, k, secs;
            int r;

            if (want > CHUNK * BLK_SECTOR) want = CHUNK * BLK_SECTOR;
            r = vfs_read(f, g_buf, want);
            if (r != (int)want) { vfs_close(f); return -1; }
            secs = (want + BLK_SECTOR - 1) / BLK_SECTOR;
            for (k = want; k < secs * BLK_SECTOR; k++) g_buf[k] = 0;
            if (blk_write(disk, at, secs, g_buf) < 0) { vfs_close(f); return -1; }
            at += secs;
            done += want;
        }
        vfs_close(f);
    }
    return blk_flush(disk);
}

/* And back again, onto the volume at LETTER: 0, or how many failed. */
static int grow_restore(char letter, struct blk_dev *disk)
{
    char p[GROW_PATH + 4];
    int i, bad = 0;

    for (i = 0; i < g_ngf; i++) {
        struct gfile *g = &g_gf[i];
        struct vfs_file *f;
        uint32_t done = 0;
        uint64_t at = g->at;

        p[0] = letter; p[1] = ':';
        scpy(p + 2, g->path, sizeof p - 2);
        if (g->dir) {
            if (vfs_mkdir(p) != 0) bad++;
            continue;
        }
        if (vfs_create(p, &f) != 0) { bad++; continue; }
        while (done < g->size) {
            uint32_t want = g->size - done, secs;

            if (want > CHUNK * BLK_SECTOR) want = CHUNK * BLK_SECTOR;
            secs = (want + BLK_SECTOR - 1) / BLK_SECTOR;
            if (blk_read(disk, at, secs, g_buf) < 0
                || vfs_write(f, g_buf, want) != (int)want) { bad++; break; }
            at += secs;
            done += want;
        }
        if (g->mtime) vfs_set_mtime(f, g->mtime);
        vfs_close(f);
        if (g->attr & (VFS_ATTR_READONLY | VFS_ATTR_HIDDEN | VFS_ATTR_SYSTEM))
            vfs_setattr(p, (uint8_t)(g->attr & (VFS_ATTR_READONLY
                        | VFS_ATTR_HIDDEN | VFS_ATTR_SYSTEM
                        | VFS_ATTR_ARCHIVE)));
    }
    return bad;
}

/* FAT32 on DEV, labelled LABEL, the cluster size Windows would choose. */
static int fat32_format(struct blk_dev *dev, const char *label)
{
    struct fmt f;
    uint64_t gb = dev->sectors >> 21;
    uint8_t spc = gb < 8 ? 8 : gb < 16 ? 16 : gb < 32 ? 32 : 64;

    if (dev->sectors > 0xFFFFFFFFull) return -1;
    fmt_plan(&f, dev, label, spc);
    while (f.cursor < f.zero_end) {
        uint64_t left = f.zero_end - f.cursor;
        uint32_t c = left > CHUNK ? CHUNK : (uint32_t)left;

        if (blk_write(dev, f.cursor, c, g_zero) < 0) return -1;
        f.cursor += c;
    }
    return fmt_finish(&f);
}

static int is_stick_c(struct vfs_mount *m)
{
    const char *w = "MULLIONLOG";
    int i;

    if (!m || !m->dev || !m->dev->parent || m->ops != &g_fat_ops) return 0;
    for (i = 0; w[i]; i++) if (upc(m->label[i]) != w[i]) return 0;
    return m->label[i] == 0;
}

/* After a cut: a MULLIONLOG volume with no \MULLION and an index. */
static void grow_resume(void)
{
    char l, p[16];
    struct vfs_dirent de;

    for (l = 'C'; l <= 'Z'; l++) {
        struct vfs_mount *m = vfs_by_letter(l);
        struct blk_dev *disk;
        uint64_t idx;
        int bad;

        if (!is_stick_c(m)) continue;
        p[0] = l; p[1] = ':'; p[2] = 0;
        scat(p, "\\MULLION", sizeof p);
        if (vfs_stat(p, &de) == 0) return;
        disk = m->dev->parent;
        idx = m->dev->start + m->dev->sectors - 2048;
        if (grow_index_read(disk, idx) != 0) return;
        kprintf("grow: %c: lost its files when growing was cut short; "
                "writing back %d from the index\n", l, g_ngf);
        bad = grow_restore(l, disk);
        blk_flush(disk);
        if (!bad) grow_index_write(disk, idx, 1);
        kprintf("grow: %d of them would not be written; restarting\n", bad);
        acpi_reset();
        return;
    }
}

void install_grow_stick(void)
{
    static uint8_t ents[128 * 128];
    struct vfs_mount *m = vfs_by_letter('C');
    uint8_t s[BLK_SECTOR], hdr[BLK_SECTOR], bh[BLK_SECTOR];
    struct blk_dev *dev, *disk;
    uint64_t n, old_end, new_end, elba, idx, stage, bytes = 0, oldalt;
    uint32_t num, esz, i, e4 = 0;
    int kind, bad, found = 0;

    if (g_grow_off) return;
    if (fwcfg_flag("opt/mullion/growstop")) g_grow_stop = 1;
    grow_resume();
    if (!is_stick_c(m)) return;
    dev = m->dev;
    disk = dev->parent;
    n = disk->sectors;
    old_end = dev->start + dev->sectors - 1;

    /* A protective MBR and a GPT, with this as the last partition. */
    if (blk_read(disk, 0, 1, s) < 0 || s[510] != 0x55 || s[511] != 0xAA
        || s[446 + 4] != 0xEE || s[462 + 4] || s[478 + 4] || s[494 + 4])
        return;
    if (blk_read(disk, 1, 1, hdr) < 0 || hdr[0] != 'E' || hdr[1] != 'F'
        || hdr[2] != 'I' || hdr[3] != ' ' || r64(hdr + 24) != 1)
        return;
    elba = r64(hdr + 72);
    num = r32(hdr + 80);
    esz = r32(hdr + 84);
    oldalt = r64(hdr + 32);
    if (esz != 128 || !num || num > 128) return;
    if (blk_read(disk, elba, (num * 128 + 511) / 512, ents) < 0) return;
    for (i = 0; i < num; i++) {
        const uint8_t *e = ents + i * 128;
        uint64_t first = r64(e + 32), last = r64(e + 40);
        int k, used = 0;

        for (k = 0; k < 16; k++) if (e[k]) used = 1;
        if (!used) continue;
        if (first == dev->start && last == old_end) { e4 = i; found = 1; }
        else if (first > dev->start) return;    /* not the last one */
    }
    if (!found) return;

    new_end = (n - 34 + 1) / 2048 * 2048 - 1;
    if (new_end < old_end + 131072) return;     /* under 64 MB to gain */

    /* The files, and room for them at the far end. */
    g_ngf = 0;
    if (grow_walk('C', "", 0, &bytes) != 0 || bytes > (128ull << 20)) {
        kprintf("grow: C: holds more than this will move, left as it is\n");
        return;
    }
    idx = new_end - 2047;
    stage = idx - bytes / BLK_SECTOR - 2048;
    if (stage <= old_end
        || stage - dev->start < (new_end - dev->start) / 512
                                + 2 * bytes / BLK_SECTOR + 8192) {
        kprintf("grow: the stick has too little room to grow C: safely\n");
        return;
    }
    kprintf("grow: C: is %u MB on a stick of %u MB; growing it to the end, "
            "%d files and directories, %u KB moved\n",
            (unsigned)(dev->sectors >> 11), (unsigned)(n >> 11), g_ngf,
            (unsigned)(bytes >> 10));
    if (grow_stage('C', disk, stage) != 0 || grow_index_write(disk, idx, 0) != 0) {
        kprintf("grow: the files could not be set aside, C: left as it is\n");
        return;
    }

    kind = m->kind;
    if (vfs_unmount('C') != 0) {
        kprintf("grow: C: is in use, left as it is\n");
        return;
    }

    /* The GPT: partition 4 to the end, the backup moved there. */
    {
        uint8_t *e = ents + e4 * 128;
        uint32_t ecrc;

        w64le(e + 40, new_end);
        ecrc = crc32(ents, num * 128);
        w64le(hdr + 32, n - 1);
        w64le(hdr + 48, n - 34);
        w32le(hdr + 88, ecrc);
        w32le(hdr + 16, 0);
        w32le(hdr + 16, crc32(hdr, r32(hdr + 12)));
        for (i = 0; i < BLK_SECTOR; i++) bh[i] = hdr[i];
        w64le(bh + 24, n - 1);
        w64le(bh + 32, 1);
        w64le(bh + 72, n - 33);
        w32le(bh + 16, 0);
        w32le(bh + 16, crc32(bh, r32(bh + 12)));
        if (blk_write(disk, n - 33, (num * 128 + 511) / 512, ents) < 0
            || blk_write(disk, n - 1, 1, bh) < 0
            || blk_write(disk, elba, (num * 128 + 511) / 512, ents) < 0
            || blk_write(disk, 1, 1, hdr) < 0) {
            kprintf("grow: the partition table could not be written\n");
            return;
        }
        w32le(s + 446 + 12, n - 1 > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)(n - 1));
        blk_write(disk, 0, 1, s);
        /* The old backup header, inside the partition now. */
        if (oldalt > old_end && oldalt < stage) {
            for (i = 0; i < BLK_SECTOR; i++) bh[i] = 0;
            blk_write(disk, oldalt, 1, bh);
        }
        blk_flush(disk);
    }

    dev->sectors = new_end - dev->start + 1;
    if (fat32_format(dev, "MULLIONLOG") != 0) {
        kprintf("grow: C: could not be formatted\n");
        return;
    }
    blk_flush(disk);
    if (g_grow_stop) {
        kprintf("grow: stopped after the format, as asked\n");
        return;
    }
    if (vfs_mount_dev(dev, 'C', kind, g_fat_only, 1) != 0) {
        kprintf("grow: C: does not mount after the format\n");
        return;
    }
    bad = grow_restore('C', disk);
    blk_flush(disk);
    if (!bad) grow_index_write(disk, idx, 1);
    kprintf("grow: C: is %u MB now, FAT32; %d of %d written back%s\n",
            (unsigned)(dev->sectors >> 11), g_ngf - bad, g_ngf,
            bad ? " - the rest are lost" : "");
}
