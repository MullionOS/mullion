/*
 * iso.c - ISO 9660, the CD-ROM's filesystem, read-only.
 *
 * Written for disk images (imgdev.c): a CD's .ISO file mounted as a
 * drive. ECMA-119 is public and small, and what a reader needs of it is
 * three things:
 *
 *   - the volume descriptors, from 2048-byte sector 16 on: "CD001", type
 *     1 the primary one, type 255 the end. The primary says the block
 *     size, the volume's length, its name at 40, and holds the root
 *     directory's record at 156;
 *   - a directory record: its length, the extent's first block and the
 *     data length both-endian (the little-endian half is read), seven
 *     bytes of date, flag 2 for a directory, and the name;
 *   - a directory is a run of records that never crosses a block, a
 *     zero length byte meaning the rest of the block is padding. Its
 *     first two are itself and its parent, named by a single byte 0 and
 *     1, which are "." and ".." here as FAT gives them.
 *
 * **A NAME IS "FILE.EXT;1"** and the ";1" is a version nobody uses, so
 * it goes, with a trailing dot. A name that is not 8.3 - level 2 allows
 * thirty-one characters - is given an alias for a Win16 program, NAME~n
 * by its place in the directory so that it is the same every time, and
 * keeps its own name as the long name File Manager shows.
 *
 * **JOLIET IS READ WHERE THE DISC HAS IT**, which is most discs made on
 * Windows since 1995: a supplementary volume descriptor, type 2, whose
 * escape sequence at 88 is "%/@", "%/C" or "%/E", with a directory tree
 * of its own whose names are UCS-2, big-endian, in mixed case and up to
 * 64 characters. Its tree is used instead of the primary one, and a
 * character with no place in the code page this system draws becomes
 * an underscore. Rock Ridge, which is Unix's, is not read.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#include "vfs.h"
#include "blk.h"
#include "rtc.h"
#include "serial.h"

#define ISO_BLOCK   2048
#define PER_BLOCK   (ISO_BLOCK / BLK_SECTOR)
#define MAX_ISO     8

struct iso_vol {
    int      used;
    int      joliet;                    /* names are UCS-2 */
    uint32_t blocks;
    uint32_t root_lba, root_len;
};

static struct iso_vol g_iso[MAX_ISO];
static uint8_t g_blk[ISO_BLOCK];       /* one block, read at a time */

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16
           | (uint32_t)p[3] << 24;
}

static int upper(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int name_eq(const char *a, const char *b)
{
    while (*a && upper(*a) == upper(*b)) { a++; b++; }
    return !*a && !*b;
}

static int read_block(struct vfs_mount *m, uint32_t lba, void *buf)
{
    return blk_read(m->dev, (uint64_t)lba * PER_BLOCK, PER_BLOCK, buf);
}

static int iso_mount(struct vfs_mount *m)
{
    struct iso_vol *v = NULL;
    uint32_t lba;
    int i;

    for (i = 0; i < MAX_ISO; i++)
        if (!g_iso[i].used) { v = &g_iso[i]; break; }
    if (!v || m->dev->sectors < 17 * PER_BLOCK) return -1;

    {
        uint32_t jroot = 0, jlen = 0;
        int primary = 0;

        for (lba = 16; lba < 64; lba++) {
            if (read_block(m, lba, g_blk) != 0) return -1;
            if (g_blk[1] != 'C' || g_blk[2] != 'D' || g_blk[3] != '0'
                || g_blk[4] != '0' || g_blk[5] != '1') return -1;
            if (g_blk[0] == 255) break;             /* the terminator */
            if (g_blk[0] == 1 && !primary) {
                if ((g_blk[128] | g_blk[129] << 8) != ISO_BLOCK) return -1;
                primary = 1;
                v->blocks   = rd32(g_blk + 80);
                v->root_lba = rd32(g_blk + 156 + 2);
                v->root_len = rd32(g_blk + 156 + 10);
                /* The volume's name, eleven characters, as a label. */
                for (i = 0; i < 11; i++) m->label[i] = (char)g_blk[40 + i];
                m->label[11] = 0;
                for (i = 10; i >= 0 && m->label[i] == ' '; i--)
                    m->label[i] = 0;
            }
            if (g_blk[0] == 2 && g_blk[88] == '%' && g_blk[89] == '/'
                && (g_blk[90] == '@' || g_blk[90] == 'C'
                    || g_blk[90] == 'E')) {
                jroot = rd32(g_blk + 156 + 2);
                jlen  = rd32(g_blk + 156 + 10);
            }
        }
        if (!primary || !v->root_lba || !v->root_len) return -1;
        v->joliet = 0;
        if (jroot && jlen) {
            v->joliet = 1;
            v->root_lba = jroot;
            v->root_len = jlen;
        }
    }

    v->used = 1;
    m->priv = v;
    m->read_only = 1;
    kprintf("iso: %u blocks, root at %u, \"%s\"%s\n", v->blocks, v->root_lba,
            m->label, v->joliet ? ", Joliet" : "");
    return 0;
}

static void iso_unmount(struct vfs_mount *m)
{
    struct iso_vol *v = (struct iso_vol *)m->priv;

    if (v) v->used = 0;
    m->priv = NULL;
}

/* Whether DOS would take `c` in an 8.3 name. */
static int dos_char(int c)
{
    const char *bad = " \"*+,/:;<=>?[\\]|";

    if (c <= ' ' || c >= 0x7F) return 0;
    while (*bad) if (*bad++ == c) return 0;
    return 1;
}

/* A UCS-2 character as one this system's code page has, or '_'. */
static char from_ucs2(unsigned u)
{
    if (u >= 0x20 && u < 0x7F) return (char)u;
    if (u >= 0xA0 && u <= 0xFF) return (char)u;     /* Latin-1 is 1252 */
    return '_';
}

/* A record's name as 8.3 and as it is, the alias by its index `n`. */
static void record_name(const uint8_t *r, int n, struct vfs_dirent *out,
                        int joliet)
{
    int len = r[32], i, k, dot = -1, base, ext, ok83 = 1;
    char full[VFS_LONG_LEN];

    if (len == 1 && r[33] == 0) { out->name[0] = '.'; out->name[1] = 0; }
    if (len == 1 && r[33] == 1) {
        out->name[0] = out->name[1] = '.'; out->name[2] = 0;
    }
    if (len == 1 && r[33] <= 1) {
        for (i = 0; out->name[i]; i++) out->long_name[i] = out->name[i];
        out->long_name[i] = 0;
        return;
    }
    if (joliet) {
        for (i = k = 0; i + 1 < len && k < VFS_LONG_LEN - 1; i += 2) {
            unsigned u = (unsigned)r[33 + i] << 8 | r[34 + i];

            if (u == ';') break;
            full[k++] = from_ucs2(u);
        }
    } else {
        for (i = k = 0; i < len && k < VFS_LONG_LEN - 1; i++) {
            if (r[33 + i] == ';') break;
            full[k++] = (char)r[33 + i];
        }
    }
    if (k && full[k - 1] == '.') k--;
    full[k] = 0;
    /* A primary-tree name has no case - its characters are capitals and
       digits by definition - so the long name is lowered, as File
       Manager lowers an 8.3 one, rather than shouted. A Joliet name has
       its own case and keeps it. */
    for (i = 0; i < k; i++) {
        out->long_name[i] = joliet ? full[i] : (char)lower(full[i]);
        if (full[i] == '.') dot = i;
        else if (!dos_char((unsigned char)full[i])) ok83 = 0;
    }
    out->long_name[k] = 0;

    base = dot < 0 ? k : dot;
    ext = dot < 0 ? 0 : k - dot - 1;
    for (i = 0; i < k; i++)
        if (full[i] == '.' && i != dot) base = 99;     /* two dots */
    if (ok83 && base <= 8 && ext <= 3) {
        for (i = 0; i < k; i++) out->name[i] = (char)upper(full[i]);
        out->name[k] = 0;
        return;
    }
    {
        /* NAME~n.EXT, n the record's place in its directory. */
        char num[8];
        int nd = 0, at = 0, keep;

        do { num[nd++] = (char)('0' + n % 10); n /= 10; } while (n && nd < 6);
        keep = 8 - 1 - nd;
        for (i = 0; i < k && (dot < 0 || i < dot) && at < keep; i++)
            if (dos_char((unsigned char)full[i]) && full[i] != '.')
                out->name[at++] = (char)upper(full[i]);
        out->name[at++] = '~';
        while (nd) out->name[at++] = num[--nd];
        if (dot >= 0) {
            int e = 0;

            out->name[at++] = '.';
            for (i = dot + 1; i < k && e < 3; i++)
                if (dos_char((unsigned char)full[i])) {
                    out->name[at++] = (char)upper(full[i]);
                    e++;
                }
            if (!e) at--;                       /* nothing kept: no dot */
        }
        out->name[at] = 0;
    }
}

static void fill(const uint8_t *r, int n, struct vfs_dirent *out,
                 int joliet)
{
    const uint8_t *d = r + 18;

    record_name(r, n, out, joliet);
    out->first = rd32(r + 2);
    out->size = rd32(r + 10);
    out->attr = VFS_ATTR_READONLY;
    if (r[25] & 0x02) out->attr |= VFS_ATTR_DIRECTORY;
    if (r[25] & 0x01) out->attr |= VFS_ATTR_HIDDEN;
    out->mtime = d[1] ? rtc_time_from_civil(1900 + d[0], d[1], d[2], d[3],
                                            d[4], d[5]) : 0;
    out->meta_lba = 0;
    out->meta_slot = 0;
}

/*
 * The index-th record of the directory at `lba`, `len` bytes long: 0 and
 * `out`, or -1 past the last.
 */
static int dir_entry(struct vfs_mount *m, uint32_t lba, uint32_t len,
                     int index, struct vfs_dirent *out)
{
    uint32_t off = 0, blk = 0xFFFFFFFFu;
    int n = 0;

    while (off < len) {
        uint32_t b = off / ISO_BLOCK, in = off % ISO_BLOCK;
        const uint8_t *r;

        if (b != blk) {
            if (read_block(m, lba + b, g_blk) != 0) return -1;
            blk = b;
        }
        r = g_blk + in;
        if (!r[0] || in + r[0] > ISO_BLOCK || r[0] < 34) {
            off = (b + 1) * ISO_BLOCK;          /* the rest is padding */
            continue;
        }
        if (n == index) {
            fill(r, n, out, ((struct iso_vol *)m->priv)->joliet);
            return 0;
        }
        n++;
        off += r[0];
    }
    return -1;
}

static int resolve(struct vfs_mount *m, const char *path,
                   struct vfs_dirent *out)
{
    struct iso_vol *v = (struct iso_vol *)m->priv;
    char comp[VFS_LONG_LEN];

    out->name[0] = out->long_name[0] = 0;
    out->attr = VFS_ATTR_DIRECTORY | VFS_ATTR_READONLY;
    out->first = v->root_lba;
    out->size = v->root_len;
    out->mtime = 0;
    out->meta_lba = 0;
    out->meta_slot = 0;

    while (*path) {
        uint32_t lba = out->first, len = out->size;
        int n = 0, i, found = 0;

        while (*path == '\\' || *path == '/') path++;
        if (!*path) break;
        while (*path && *path != '\\' && *path != '/'
               && n < (int)sizeof comp - 1)
            comp[n++] = *path++;
        comp[n] = 0;
        if (!(out->attr & VFS_ATTR_DIRECTORY)) return -1;

        for (i = 0; dir_entry(m, lba, len, i, out) == 0; i++)
            if (name_eq(out->name, comp) || name_eq(out->long_name, comp)) {
                found = 1;
                break;
            }
        if (!found) return -1;
    }
    return 0;
}

static int iso_lookup(struct vfs_mount *m, const char *path,
                      struct vfs_dirent *out)
{
    return resolve(m, path, out);
}

static int iso_readdir(struct vfs_mount *m, const char *path, int index,
                       struct vfs_dirent *out)
{
    struct vfs_dirent dir;
    int root;

    if (resolve(m, path, &dir) != 0) return -1;
    if (!(dir.attr & VFS_ATTR_DIRECTORY)) return -1;
    /* The root has no "." and ".." to show, as a FAT root has none. */
    root = dir.first == ((struct iso_vol *)m->priv)->root_lba;
    return dir_entry(m, dir.first, dir.size, root ? index + 2 : index, out);
}

static int iso_read(struct vfs_file *f, void *buf, uint32_t len)
{
    uint8_t *out = (uint8_t *)buf;
    uint32_t done = 0;

    if (f->pos >= f->size) return 0;
    if (len > f->size - f->pos) len = f->size - f->pos;
    while (done < len) {
        uint32_t lba = f->first + f->pos / ISO_BLOCK;
        uint32_t in = f->pos % ISO_BLOCK, n;

        if (!in && len - done >= ISO_BLOCK) {
            /* Whole blocks straight into the caller's buffer, as many
               as fit in one read. */
            uint32_t blocks = (len - done) / ISO_BLOCK;

            if (blocks > 32) blocks = 32;
            if (blk_read(f->mount->dev, (uint64_t)lba * PER_BLOCK,
                         blocks * PER_BLOCK, out + done) != 0)
                return done ? (int)done : -1;
            n = blocks * ISO_BLOCK;
        } else {
            if (read_block(f->mount, lba, g_blk) != 0)
                return done ? (int)done : -1;
            n = ISO_BLOCK - in;
            if (n > len - done) n = len - done;
            for (uint32_t i = 0; i < n; i++) out[done + i] = g_blk[in + i];
        }
        done += n;
        f->pos += n;
    }
    return (int)done;
}

static int iso_space(struct vfs_mount *m, uint32_t *cluster_bytes,
                     uint32_t *total, uint32_t *avail)
{
    struct iso_vol *v = (struct iso_vol *)m->priv;

    *cluster_bytes = ISO_BLOCK;
    *total = v->blocks;
    *avail = 0;
    return 0;
}

const struct vfs_ops g_iso_ops = {
    iso_mount, iso_lookup, iso_readdir, iso_read,
    NULL, NULL, NULL, NULL, NULL, iso_space, NULL, NULL, iso_unmount, NULL, NULL
};
