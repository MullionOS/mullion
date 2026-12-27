/*
 * exfat.c - exFAT, read and written. Milestone 23.
 *
 * What most USB sticks and SD cards larger than 32 GB come formatted
 * with, and the one filesystem that both a modern Windows and a modern
 * Linux write without help - which is why it is here: a file past 4 GB
 * on a disk that is not NTFS. The format is Microsoft's published exFAT
 * specification (2019), and what a driver needs of it is short:
 *
 *   - the boot sector: "EXFAT   " at 3, then at 64 on the partition
 *     offset, the volume length, the FAT's offset and length, the cluster
 *     heap's offset, the cluster count and the root's first cluster - and
 *     at 108 the sector and cluster sizes as powers of two;
 *   - a FAT of 32-bit entries, as FAT32's but with all 32 bits used, which
 *     only a FILE THAT IS NOT CONTIGUOUS uses: a stream marked NoFatChain
 *     is the run of clusters from its first, and its FAT entries mean
 *     nothing;
 *   - an allocation BITMAP, a file in the root whose bit n says cluster
 *     n + 2 is taken, and which is the only record of that;
 *   - an UP-CASE table, a file in the root, compressed as runs, which is
 *     what a name's hash is computed through;
 *   - directories of 32-byte entries in SETS: a File entry (0x85) holding
 *     the attributes and three timestamps, a Stream Extension (0xC0)
 *     holding the lengths and the first cluster, and one to seventeen File
 *     Name entries (0xC1) of fifteen UTF-16 characters each. The set's
 *     checksum is in the File entry; the name's hash in the Stream entry.
 *     An entry's high bit is "in use", so deleting is clearing that bit;
 *     type 0 ends the directory.
 *
 * **THERE ARE NO SHORT NAMES**, as on most NTFS volumes, so a name a Win16
 * program cannot express is given an alias built from the name's hash -
 * the same for as long as the name is, wherever the file goes in its
 * directory; see akey_of. A name DOS could have stored is passed through
 * in capitals. And
 * there are no "." and ".." entries, so File Manager draws its own as it
 * does for NTFS.
 *
 * WRITING follows the FAT driver's rules: the label gate, a file's new
 * length put back into its entry at the flush, an existing target refused
 * by rename. What is exFAT's own: a file is kept CONTIGUOUS while the
 * cluster after its last is free, and given a FAT chain the first time it
 * is not; the bitmap is held in memory and each sector of it written as it
 * changes; a directory that is full grows by a cluster; and the volume's
 * dirty flag is set while a change is being made and cleared after it,
 * which is what the specification asks and what makes a volume this
 * kernel was writing when the power went read as needing a check.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#include "vfs.h"
#include "blk.h"
#include "rtc.h"
#include "kalloc.h"
#include "serial.h"

#define MAX_EXF     8
#define ENT         32
#define PER_SEC     (BLK_SECTOR / ENT)
#define SET_MAX     19                  /* a File, a Stream, 17 names */
#define NAME_MAX    255

/* In vfs_dirent.first and vfs_file.first: the stream is contiguous. */
#define NOFAT       0x80000000u
#define CL(x)       ((x) & ~NOFAT)
/* In meta_slot, beside the slot: the PARENT directory is contiguous, so
   an entry set that runs off a cluster goes on in the next one. */
#define PNF         0x10
#define SLOT(x)     ((x) & 0x0F)

#define T_BITMAP    0x81
#define T_UPCASE    0x82
#define T_LABEL     0x83
#define T_FILE      0x85
#define T_STREAM    0xC0
#define T_NAME      0xC1

#define F_ALLOC     0x01                /* GeneralSecondaryFlags */
#define F_NOFAT     0x02

struct exf_vol {
    int             used;
    int             writable;
    int             changing;           /* the dirty flag is up */
    struct blk_dev *dev;
    uint32_t        spc;                /* 512-byte sectors a cluster */
    uint32_t        cbytes;
    uint64_t        fat_lba;
    uint64_t        heap_lba;
    uint32_t        clusters;
    uint32_t        root;
    uint64_t        root_len;
    uint8_t        *bm;                 /* the whole bitmap */
    uint32_t       *bm_cl;              /* its clusters, in order */
    uint32_t        bm_ncl;
    uint32_t        hint;
    uint16_t       *up;                 /* 65536 entries */
};

static struct exf_vol g_exf[MAX_EXF];

/* ------------------------------------------------------------------ */
/* Bytes                                                               */
/* ------------------------------------------------------------------ */

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16
           | (uint32_t)p[3] << 24;
}
static uint64_t rd64(const uint8_t *p)
{
    return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32;
}
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void wr64(uint8_t *p, uint64_t v) { wr32(p, (uint32_t)v); wr32(p + 4, (uint32_t)(v >> 32)); }

static void zero(void *p, uint32_t n)
{
    uint8_t *b = (uint8_t *)p;
    while (n--) *b++ = 0;
}

static void copy(void *d, const void *s, uint32_t n)
{
    uint8_t *a = (uint8_t *)d;
    const uint8_t *b = (const uint8_t *)s;
    while (n--) *a++ = *b++;
}

static int upper(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }

static int name_eq(const char *a, const char *b)
{
    while (*a && upper((unsigned char)*a) == upper((unsigned char)*b)) { a++; b++; }
    return !*a && !*b;
}

/* ------------------------------------------------------------------ */
/* Sectors, clusters, the FAT                                          */
/* ------------------------------------------------------------------ */

static int sec_read(struct exf_vol *v, uint64_t lba, void *buf)
{
    return blk_read(v->dev, lba, 1, buf);
}

static int sec_write(struct exf_vol *v, uint64_t lba, const void *buf)
{
    return blk_write(v->dev, lba, 1, buf);
}

static int valid_cl(struct exf_vol *v, uint32_t c)
{
    return c >= 2 && c < v->clusters + 2;
}

static uint64_t cl_lba(struct exf_vol *v, uint32_t c)
{
    return v->heap_lba + (uint64_t)(c - 2) * v->spc;
}

static uint32_t fat_get(struct exf_vol *v, uint32_t c)
{
    uint8_t s[BLK_SECTOR];

    if (sec_read(v, v->fat_lba + c / (BLK_SECTOR / 4), s) < 0) return 0;
    return rd32(s + (c % (BLK_SECTOR / 4)) * 4);
}

static int fat_put(struct exf_vol *v, uint32_t c, uint32_t val)
{
    uint8_t s[BLK_SECTOR];
    uint64_t lba = v->fat_lba + c / (BLK_SECTOR / 4);

    if (sec_read(v, lba, s) < 0) return -1;
    wr32(s + (c % (BLK_SECTOR / 4)) * 4, val);
    return sec_write(v, lba, s);
}

/* The cluster after `c` in a stream, or 0 at its end. */
static uint32_t next_cl(struct exf_vol *v, uint32_t c, int nofat)
{
    uint32_t n = nofat ? c + 1 : fat_get(v, c);

    return valid_cl(v, n) ? n : 0;
}

/* ------------------------------------------------------------------ */
/* Streams: a file's or a directory's clusters                         */
/* ------------------------------------------------------------------ */

struct stream {
    uint32_t first;                 /* with NOFAT */
    uint64_t len;
    uint32_t cc, ci;                /* a cursor: cluster cc is index ci */
};

static void stream_init(struct stream *st, uint32_t first, uint64_t len)
{
    st->first = first;
    st->len = len;
    st->cc = st->ci = 0;
}

/* The cluster holding byte `off`, or 0. */
static uint32_t stream_cl(struct exf_vol *v, struct stream *st, uint64_t off)
{
    uint32_t want = (uint32_t)(off / v->cbytes), c, i;
    int nofat = (st->first & NOFAT) != 0;

    if (!CL(st->first)) return 0;
    if (nofat) {
        c = CL(st->first) + want;
        return valid_cl(v, c) ? c : 0;
    }
    if (st->cc && st->ci <= want) { c = st->cc; i = st->ci; }
    else { c = CL(st->first); i = 0; }
    while (i < want && c) { c = next_cl(v, c, 0); i++; }
    if (!c) return 0;
    st->cc = c;
    st->ci = i;
    return c;
}

/* The 512-byte sector holding byte `off` of a stream, or 0. */
static uint64_t stream_lba(struct exf_vol *v, struct stream *st, uint64_t off)
{
    uint32_t c = stream_cl(v, st, off);

    if (!c) return 0;
    return cl_lba(v, c) + (off % v->cbytes) / BLK_SECTOR;
}

/* ------------------------------------------------------------------ */
/* Entry sets                                                          */
/* ------------------------------------------------------------------ */

/*
 * Where an entry set is: the sector its first entry is in, the slot in
 * it, and whether its directory is contiguous - which is enough to walk
 * on into the next sector and, past a cluster's end, the next cluster.
 */
static uint64_t next_lba(struct exf_vol *v, uint64_t lba, int pnf)
{
    uint32_t c = (uint32_t)((lba - v->heap_lba) / v->spc) + 2;

    if ((lba - v->heap_lba + 1) % v->spc) return lba + 1;
    c = next_cl(v, c, pnf);
    return c ? cl_lba(v, c) : 0;
}

static int set_io(struct exf_vol *v, uint64_t lba, int slot, int pnf,
                  uint8_t *set, int n, int write)
{
    uint8_t s[BLK_SECTOR];
    int i = 0;

    while (i < n) {
        if (!lba || sec_read(v, lba, s) < 0) return -1;
        while (slot < PER_SEC && i < n) {
            if (write) copy(s + slot * ENT, set + i * ENT, ENT);
            else       copy(set + i * ENT, s + slot * ENT, ENT);
            slot++;
            i++;
        }
        if (write && sec_write(v, lba, s) < 0) return -1;
        if (i < n) { lba = next_lba(v, lba, pnf); slot = 0; }
    }
    return 0;
}

static uint16_t set_checksum(const uint8_t *set, int n)
{
    uint16_t sum = 0;
    int i;

    for (i = 0; i < n * ENT; i++) {
        if (i == 2 || i == 3) continue;
        sum = (uint16_t)(((sum & 1) ? 0x8000 : 0) + (sum >> 1) + set[i]);
    }
    return sum;
}

static uint16_t name_hash(struct exf_vol *v, const uint16_t *name, int len)
{
    uint16_t h = 0;
    int i;

    for (i = 0; i < len; i++) {
        uint16_t u = v->up ? v->up[name[i]] : (uint16_t)upper(name[i]);

        h = (uint16_t)(((h & 1) ? 0x8000 : 0) + (h >> 1) + (u & 0xFF));
        h = (uint16_t)(((h & 1) ? 0x8000 : 0) + (h >> 1) + (u >> 8));
    }
    return h;
}

/* ------------------------------------------------------------------ */
/* Names                                                               */
/* ------------------------------------------------------------------ */

/* A UTF-16 character as one this system's code page has, or '_'. */
static char from_utf16(unsigned u)
{
    if (u >= 0x20 && u < 0x7F) return (char)u;
    if (u >= 0xA0 && u <= 0xFF) return (char)u;
    return '_';
}

/* Whether DOS would take `c` in an 8.3 name. */
static int dos_char(int c)
{
    const char *bad = " \"*+,/:;<=>?[\\]|";

    if (c <= ' ' || c >= 0x7F) return 0;
    while (*bad) if (*bad++ == c) return 0;
    return 1;
}

/* Whether exFAT takes `c` in a name at all. */
static int exf_char(int c)
{
    const char *bad = "\"*/:<>?\\|";

    if (c < 0x20) return 0;
    while (*bad) if (*bad++ == c) return 0;
    return 1;
}

/* Whether `full` is a name DOS could have stored, and if so it in
   capitals into `out`, which may be null. */
static int fits83(const char *full, char *out)
{
    int k = 0, i, dot = -1, base, ext;

    while (full[k]) k++;
    for (i = 0; i < k; i++) {
        if (full[i] == '.') { if (dot >= 0) return 0; dot = i; }
        else if (!dos_char((unsigned char)full[i])) return 0;
    }
    base = dot < 0 ? k : dot;
    ext = dot < 0 ? 0 : k - dot - 1;
    if (base < 1 || base > 8 || ext > 3) return 0;
    if (out) {
        for (i = 0; i < k; i++) out[i] = (char)upper(full[i]);
        out[k] = 0;
    }
    return 1;
}

/*
 * **AN ALIAS IS BUILT FROM THE NAME, NOT FROM WHERE THE NAME IS.** Its
 * parts are the first two characters of the name DOS could hold, four hex
 * digits of the name's hash - the one the Stream entry already carries,
 * computed through the up-case table from the real UTF-16 - and the
 * first three of the extension: "LongFileName.txt" is LO2F7B~1.TXT. A
 * program that saves by writing a new file and deleting the old one puts
 * the name somewhere else in its directory, and an alias by place would
 * then name nothing; this one is the same as long as the name is.
 *
 * The number after the tilde tells apart the names in one directory whose
 * parts agree - a hash is sixteen bits, so a folder of photographs has
 * them - by their order in it: ~1 for the first, ~2 for the next. That is
 * the one case where an alias still depends on place, and it needs two
 * names with the same two letters, extension and hash.
 */
struct akey {
    char base[7];                   /* up to two letters and four digits */
    char ext[4];
};

static void akey_of(const char *full, uint16_t hash, struct akey *k)
{
    static const char hex[] = "0123456789ABCDEF";
    int n = 0, i, dot = -1, at = 0, e = 0;

    while (full[n]) n++;
    for (i = 0; i < n; i++) if (full[i] == '.') dot = i;
    for (i = 0; i < (dot < 0 ? n : dot) && at < 2; i++)
        if (dos_char((unsigned char)full[i]) && full[i] != '.')
            k->base[at++] = (char)upper(full[i]);
    for (i = 12; i >= 0; i -= 4) k->base[at++] = hex[(hash >> i) & 15];
    k->base[at] = 0;
    if (dot >= 0)
        for (i = dot + 1; i < n && e < 3; i++)
            if (dos_char((unsigned char)full[i]))
                k->ext[e++] = (char)upper(full[i]);
    k->ext[e] = 0;
}

/* The alias with the parts `k` and the number `ord`. */
static void alias_text(const struct akey *k, uint32_t ord, char *out)
{
    char num[10];
    int nd = 0, keep, i, at = 0;

    do { num[nd++] = (char)('0' + ord % 10); ord /= 10; } while (ord && nd < 7);
    keep = 8 - 1 - nd;
    for (i = 0; k->base[i] && at < keep; i++) out[at++] = k->base[i];
    out[at++] = '~';
    while (nd) out[at++] = num[--nd];
    if (k->ext[0]) {
        out[at++] = '.';
        for (i = 0; k->ext[i]; i++) out[at++] = k->ext[i];
    }
    out[at] = 0;
}

/* The number after the last tilde of `leaf`'s base, or 0 if none. */
static uint32_t alias_ord_of(const char *leaf)
{
    const char *t = 0, *p;
    uint32_t n = 0;

    for (p = leaf; *p && *p != '.'; p++) if (*p == '~') t = p;
    if (!t || t[1] < '1' || t[1] > '9') return 0;
    for (p = t + 1; *p >= '0' && *p <= '9'; p++) n = n * 10 + (uint32_t)(*p - '0');
    return (*p == 0 || *p == '.') ? n : 0;
}

/* ------------------------------------------------------------------ */
/* Directories                                                         */
/* ------------------------------------------------------------------ */

/* One set as read: its entries, where it is, and its name in full. */
struct eset {
    uint8_t  e[SET_MAX * ENT];
    int      n;
    uint32_t idx;                   /* the File entry's place */
    uint64_t lba;
    int      slot;
    char     full[NAME_MAX + 1];
};

struct diter {
    struct exf_vol *v;
    struct stream   st;
    int             pnf;
    uint32_t        idx;
    uint64_t        seclba;
    uint8_t         sec[BLK_SECTOR];
};

static void diter_init(struct diter *it, struct exf_vol *v, uint32_t first,
                       uint64_t len)
{
    it->v = v;
    stream_init(&it->st, first, len);
    it->pnf = (first & NOFAT) != 0;
    it->idx = 0;
    it->seclba = 0;
}

/* Entry `idx` of the directory into `out`; its sector into `lba`. */
static int ent_get(struct diter *it, uint32_t idx, uint8_t *out, uint64_t *lba)
{
    uint64_t off = (uint64_t)idx * ENT, l;

    if (off >= it->st.len) return -1;
    l = stream_lba(it->v, &it->st, off);
    if (!l) return -1;
    if (l != it->seclba) {
        if (sec_read(it->v, l, it->sec) < 0) return -1;
        it->seclba = l;
    }
    copy(out, it->sec + (off % BLK_SECTOR), ENT);
    if (lba) *lba = l;
    return 0;
}

/* The next file set in use, or -1 at the directory's end. */
static int dir_next(struct diter *it, struct eset *s)
{
    uint8_t e[ENT];
    uint64_t lba;

    for (;;) {
        int sc, i, nl, k;

        if (ent_get(it, it->idx, e, &lba) != 0 || e[0] == 0) return -1;
        if (e[0] != T_FILE) { it->idx++; continue; }
        sc = e[1];
        if (sc < 2 || sc > SET_MAX - 1) { it->idx++; continue; }

        s->idx = it->idx;
        s->lba = lba;
        s->slot = (int)((it->idx * ENT % BLK_SECTOR) / ENT);
        copy(s->e, e, ENT);
        for (i = 1; i <= sc; i++)
            if (ent_get(it, it->idx + (uint32_t)i, s->e + i * ENT, 0) != 0)
                return -1;
        s->n = sc + 1;
        it->idx += (uint32_t)(sc + 1);
        if (s->e[ENT] != T_STREAM) continue;

        nl = s->e[ENT + 3];
        for (i = 2, k = 0; i < s->n && k < nl; i++) {
            const uint8_t *ne = s->e + i * ENT;
            int j;

            if (ne[0] != T_NAME) break;
            for (j = 0; j < 15 && k < nl; j++, k++)
                s->full[k] = from_utf16(rd16(ne + 2 + 2 * j));
        }
        s->full[k] = 0;
        return 0;
    }
}

static void set_akey(const struct eset *s, struct akey *k)
{
    akey_of(s->full, rd16(s->e + ENT + 4), k);
}

/*
 * The number in `s`'s alias - or 0 for a name that needs none. The names
 * in `dir` whose alias parts are `s`'s are ranked by place, and each takes
 * the next number **that no real name in the directory already is**: a
 * file somebody else's system named CO8E05~1.TXT keeps that name, and the
 * long name that would have had it is ~2. Nothing here can make such a
 * file - create and rename find the alias and take it as that file - so
 * it changes an alias only when an outside system writes that exact name.
 */
#define TAKEN_MAX 32

static uint32_t alias_ord(struct exf_vol *v, const struct vfs_dirent *dir,
                          const struct eset *s)
{
    static struct eset t;
    struct diter it;
    struct akey k, kt;
    uint32_t rank = 1, taken[TAKEN_MAX], n = 0, i;
    int ntaken = 0;
    char nm[VFS_NAME_LEN], mine[VFS_NAME_LEN];

    if (fits83(s->full, 0)) return 0;
    set_akey(s, &k);
    diter_init(&it, v, dir->first, dir->size);
    while (dir_next(&it, &t) == 0) {
        if (fits83(t.full, nm)) {
            /* a real name with a tilde: is it one of these aliases? */
            uint32_t o = alias_ord_of(nm);

            if (o && ntaken < TAKEN_MAX) {
                alias_text(&k, o, mine);
                if (name_eq(mine, nm)) taken[ntaken++] = o;
            }
            continue;
        }
        if (t.idx >= s->idx) continue;
        set_akey(&t, &kt);
        if (name_eq(k.base, kt.base) && name_eq(k.ext, kt.ext)) rank++;
    }
    while (rank) {
        int used = 0;

        n++;
        for (i = 0; i < (uint32_t)ntaken; i++) if (taken[i] == n) used = 1;
        if (!used) rank--;
    }
    return n;
}

static void fill(const struct eset *s, int pnf, uint32_t ord,
                 struct vfs_dirent *out)
{
    const uint8_t *f = s->e, *st = s->e + ENT;
    uint32_t ts = rd32(f + 12);
    int i;

    if (!fits83(s->full, out->name)) {
        struct akey k;

        set_akey(s, &k);
        alias_text(&k, ord ? ord : 1, out->name);
    }
    for (i = 0; s->full[i] && i < VFS_LONG_LEN - 1; i++)
        out->long_name[i] = s->full[i];
    out->long_name[i] = 0;
    out->attr = (uint8_t)(rd16(f + 4) & 0x37);
    out->size = rd64(st + 24);
    out->first = rd32(st + 20);
    if (out->first && (st[1] & F_NOFAT)) out->first |= NOFAT;
    out->mtime = rtc_from_fat((uint16_t)(ts >> 16), (uint16_t)ts);
    out->meta_lba = (uint32_t)s->lba;
    out->meta_slot = (uint16_t)(s->slot | (pnf ? PNF : 0));
}

static void root_dirent(struct exf_vol *v, struct vfs_dirent *out)
{
    out->name[0] = out->long_name[0] = 0;
    out->attr = VFS_ATTR_DIRECTORY;
    out->first = v->root;
    out->size = v->root_len;
    out->mtime = 0;
    out->meta_lba = 0;
    out->meta_slot = 0;
}

/* Find `leaf` in the directory `dir`: 0 and its set. */
static int find(struct exf_vol *v, const struct vfs_dirent *dir,
                const char *leaf, struct eset *s, struct vfs_dirent *out)
{
    struct diter it;
    uint32_t want = alias_ord_of(leaf), ord = 0;
    char nm[VFS_NAME_LEN];
    int found = 0;

    /* A name that is really there wins, wherever it is - a real 8.3 name
       included, which an alias must never shadow. exFAT names are unique
       without regard to case, so this cannot be ambiguous. */
    diter_init(&it, v, dir->first, dir->size);
    while (!found && dir_next(&it, s) == 0)
        if (name_eq(s->full, leaf)) {
            ord = alias_ord(v, dir, s);
            found = 1;
        }

    /* Then an alias: a name whose parts give this text, and whose number
       by alias_ord - the one rule a listing uses too - is the one asked. */
    if (!found && want) {
        diter_init(&it, v, dir->first, dir->size);
        while (!found && dir_next(&it, s) == 0) {
            struct akey k;

            if (fits83(s->full, 0)) continue;
            set_akey(s, &k);
            alias_text(&k, want, nm);
            if (name_eq(nm, leaf) && alias_ord(v, dir, s) == want) {
                ord = want;
                found = 1;
            }
        }
    }
    if (!found) return -1;
    if (out) fill(s, it.pnf, ord, out);
    return 0;
}

static int resolve(struct exf_vol *v, const char *path, struct vfs_dirent *out)
{
    static struct eset s;
    char comp[NAME_MAX + 1];

    root_dirent(v, out);
    while (*path) {
        struct vfs_dirent dir = *out;
        int n = 0;

        while (*path == '\\' || *path == '/') path++;
        if (!*path) break;
        while (*path && *path != '\\' && *path != '/' && n < NAME_MAX)
            comp[n++] = *path++;
        comp[n] = 0;
        if (!(dir.attr & VFS_ATTR_DIRECTORY)) return -1;
        if (find(v, &dir, comp, &s, out) != 0) return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Mounting                                                            */
/* ------------------------------------------------------------------ */

/* A stream's whole contents into memory, through its FAT chain. */
static int load_chain(struct exf_vol *v, uint32_t first, uint64_t len,
                      uint8_t *buf, uint32_t *cls, uint32_t maxcl)
{
    uint32_t c = first, n = 0;
    uint64_t at = 0;

    while (at < len) {
        if (!valid_cl(v, c) || n >= maxcl) return -1;
        if (cls) cls[n] = c;
        if (blk_read(v->dev, cl_lba(v, c), v->spc, buf + at) < 0) return -1;
        at += v->cbytes;
        n++;
        if (at < len) c = next_cl(v, c, 0);
    }
    return (int)n;
}

static void exf_unmount(struct vfs_mount *m)
{
    struct exf_vol *v = (struct exf_vol *)m->priv;

    if (!v) return;
    if (v->bm) kfree(v->bm);
    if (v->bm_cl) kfree(v->bm_cl);
    if (v->up) kfree(v->up);
    v->bm = 0; v->bm_cl = 0; v->up = 0;
    v->used = 0;
    m->priv = NULL;
}

static int exf_mount(struct vfs_mount *m)
{
    uint8_t s[BLK_SECTOR];
    struct exf_vol *v = NULL;
    struct diter it;
    uint8_t e[ENT];
    uint32_t bm_first = 0, up_first = 0, i;
    uint64_t bm_len = 0, up_len = 0;
    int bshift, cshift, nfats, flags;
    static const char sig[] = "EXFAT   ";

    if (blk_read(m->dev, 0, 1, s) < 0) return -1;
    for (i = 0; i < 8; i++) if (s[3 + i] != (uint8_t)sig[i]) return -1;
    if (s[510] != 0x55 || s[511] != 0xAA) return -1;
    for (i = 0; i < MAX_EXF; i++)
        if (!g_exf[i].used) { v = &g_exf[i]; break; }
    if (!v) return -1;

    bshift = s[108];
    cshift = s[109];
    nfats  = s[110];
    flags  = rd16(s + 106);
    if (bshift < 9 || bshift > 12 || bshift + cshift > 25) return -1;

    zero(v, sizeof *v);
    v->dev      = m->dev;
    v->spc      = 1u << (bshift - 9 + cshift);
    v->cbytes   = v->spc * BLK_SECTOR;
    v->fat_lba  = (uint64_t)rd32(s + 80) << (bshift - 9);
    v->heap_lba = (uint64_t)rd32(s + 88) << (bshift - 9);
    v->clusters = rd32(s + 92);
    v->root     = rd32(s + 96);
    v->hint     = 2;
    if (nfats == 2 && (flags & 1))      /* TexFAT's second FAT */
        v->fat_lba += (uint64_t)rd32(s + 84) << (bshift - 9);
    if (v->clusters >= NOFAT || !valid_cl(v, v->root)) return -1;
    if (v->heap_lba + (uint64_t)v->clusters * v->spc > m->dev->sectors)
        return -1;

    /* The root's length, which nothing records: its chain, walked. */
    {
        uint32_t c = v->root, n = 0;

        while (c && n < 65536) { n++; c = next_cl(v, c, 0); }
        v->root_len = (uint64_t)n * v->cbytes;
    }

    /* The bitmap, the up-case table and the label, out of the root. */
    m->label[0] = 0;
    diter_init(&it, v, v->root, v->root_len);
    for (i = 0; ent_get(&it, i, e, 0) == 0 && e[0]; i++) {
        if (e[0] == T_BITMAP && !(e[1] & 1)) {
            bm_first = rd32(e + 20);
            bm_len = rd64(e + 24);
        } else if (e[0] == T_UPCASE) {
            up_first = rd32(e + 20);
            up_len = rd64(e + 24);
        } else if (e[0] == T_LABEL) {
            int k, cnt = e[1] > 11 ? 11 : e[1];

            for (k = 0; k < cnt; k++) m->label[k] = from_utf16(rd16(e + 2 + 2 * k));
            m->label[cnt] = 0;
        }
    }
    if (!bm_first || bm_len < (v->clusters + 7) / 8) {
        kprintf("exfat: no allocation bitmap on %s\n", m->dev->name);
        return -1;
    }

    {
        uint32_t ncl = (uint32_t)((bm_len + v->cbytes - 1) / v->cbytes);
        int got;

        v->bm = (uint8_t *)kalloc(ncl * v->cbytes);
        v->bm_cl = (uint32_t *)kalloc(ncl * sizeof(uint32_t));
        if (!v->bm || !v->bm_cl) { exf_unmount(m); return -1; }
        m->priv = v;
        got = load_chain(v, bm_first, bm_len, v->bm, v->bm_cl, ncl);
        if (got < 0) { exf_unmount(m); return -1; }
        v->bm_ncl = (uint32_t)got;
    }

    /* The up-case table, decompressed: a value of FFFF and a count is a
       run of characters that map to themselves. */
    if (up_first && up_len && up_len <= 0x20000) {
        uint32_t ncl = (uint32_t)((up_len + v->cbytes - 1) / v->cbytes), o = 0;
        uint8_t *raw = (uint8_t *)kalloc(ncl * v->cbytes);

        v->up = (uint16_t *)kalloc(65536 * sizeof(uint16_t));
        if (raw && v->up && load_chain(v, up_first, up_len, raw, 0, ncl) >= 0) {
            uint32_t k;

            for (k = 0; k + 1 < up_len && o < 65536; k += 2) {
                uint16_t u = rd16(raw + k);

                if (u == 0xFFFF && k + 3 < up_len) {
                    uint32_t run = rd16(raw + k + 2);

                    while (run-- && o < 65536) { v->up[o] = (uint16_t)o; o++; }
                    k += 2;
                } else {
                    v->up[o++] = u;
                }
            }
        }
        while (v->up && o < 65536) { v->up[o] = (uint16_t)o; o++; }
        if (raw) kfree(raw);
    }

    v->used = 1;
    m->priv = v;

    /* The write gate, as FAT's: foreign unless a volume of ours or
       `rw=all`. TexFAT, two FATs, is read but not written. */
    v->writable = nfats == 1 && blk_can_write(m->dev);
    m->read_only = !v->writable;
    m->foreign = v->writable && !vfs_label_is_ours(m->label)
                 && !vfs_foreign_writes();

    kprintf("exfat: %u clusters of %u bytes on %s, \"%s\"%s%s\n",
            v->clusters, v->cbytes, m->dev->name, m->label,
            (flags & 2) ? ", marked dirty" : "",
            v->writable ? "" : ", read-only");
    return 0;
}

/* ------------------------------------------------------------------ */
/* Reading                                                             */
/* ------------------------------------------------------------------ */

static int exf_lookup(struct vfs_mount *m, const char *path,
                      struct vfs_dirent *out)
{
    return resolve((struct exf_vol *)m->priv, path, out);
}

static int exf_readdir(struct vfs_mount *m, const char *path, int index,
                       struct vfs_dirent *out)
{
    static struct eset s;
    struct exf_vol *v = (struct exf_vol *)m->priv;
    struct vfs_dirent dir;
    struct diter it;
    int n = 0;

    if (resolve(v, path, &dir) != 0) return -1;
    if (!(dir.attr & VFS_ATTR_DIRECTORY)) return -1;
    diter_init(&it, v, dir.first, dir.size);
    while (dir_next(&it, &s) == 0)
        if (n++ == index) {
            fill(&s, it.pnf, alias_ord(v, &dir, &s), out);
            return 0;
        }
    return -1;
}

/* How much of a file is valid: past ValidDataLength it reads as zeros. */
static uint64_t valid_len(struct exf_vol *v, struct vfs_file *f)
{
    uint8_t set[2 * ENT];

    if (!f->meta_lba) return f->size;
    if (set_io(v, f->meta_lba, SLOT(f->meta_slot), (f->meta_slot & PNF) != 0,
               set, 2, 0) != 0 || set[ENT] != T_STREAM)
        return f->size;
    return rd64(set + ENT + 8) < f->size ? rd64(set + ENT + 8) : f->size;
}

static int exf_read(struct vfs_file *f, void *buf, uint32_t len)
{
    struct exf_vol *v = (struct exf_vol *)f->mount->priv;
    uint8_t *out = (uint8_t *)buf, s[BLK_SECTOR];
    struct stream st;
    uint64_t valid;
    uint32_t done = 0;

    if (f->pos >= f->size) return 0;
    if (len > f->size - f->pos) len = (uint32_t)(f->size - f->pos);
    stream_init(&st, f->first, f->size);
    st.cc = f->cur_cluster;
    st.ci = f->cur_index;
    valid = valid_len(v, f);

    while (done < len) {
        uint32_t c = stream_cl(v, &st, f->pos), within, n;
        uint64_t lba;

        if (!c) return done ? (int)done : -1;
        within = (uint32_t)(f->pos % v->cbytes);
        lba = cl_lba(v, c) + within / BLK_SECTOR;

        if (!(within % BLK_SECTOR) && len - done >= BLK_SECTOR) {
            /* Whole sectors straight into the buffer: the rest of this
               cluster, and on into the next while it follows on disk. */
            uint32_t want = (len - done) / BLK_SECTOR, run;

            if (want > 128) want = 128;
            run = v->spc - within / BLK_SECTOR;
            while (run < want) {
                uint32_t nx = next_cl(v, c, (f->first & NOFAT) != 0);

                if (nx != c + 1) break;
                c = nx;
                run += v->spc;
            }
            if (run > want) run = want;
            if (blk_read(v->dev, lba, run, out + done) < 0)
                return done ? (int)done : -1;
            n = run * BLK_SECTOR;
        } else {
            uint32_t at = within % BLK_SECTOR, i;

            if (sec_read(v, lba, s) < 0) return done ? (int)done : -1;
            n = BLK_SECTOR - at;
            if (n > len - done) n = len - done;
            for (i = 0; i < n; i++) out[done + i] = s[at + i];
        }
        /* Past ValidDataLength the bytes are not the file's. */
        if (f->pos + n > valid) {
            uint64_t from = f->pos < valid ? valid - f->pos : 0;

            zero(out + done + from, (uint32_t)(n - from));
        }
        done += n;
        f->pos += n;
    }
    f->cur_cluster = st.cc;
    f->cur_index = st.ci;
    return (int)done;
}

static int exf_space(struct vfs_mount *m, uint32_t *cluster_bytes,
                     uint32_t *total, uint32_t *avail)
{
    struct exf_vol *v = (struct exf_vol *)m->priv;
    uint32_t i, free_ = 0;

    for (i = 0; i < v->clusters; i++)
        if (!(v->bm[i >> 3] & (1u << (i & 7)))) free_++;
    *cluster_bytes = v->cbytes;
    *total = v->clusters;
    *avail = free_;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Writing: the dirty flag, the bitmap, allocation                     */
/* ------------------------------------------------------------------ */

/*
 * **THE VOLUME IS MARKED DIRTY WHILE IT IS BEING CHANGED**, and clean
 * again when the change is on the disk: VolumeFlags bit 1, in the boot
 * sector, outside its checksum. PercentInUse beside it is set to FF, "not
 * known", the first time, rather than kept up to date.
 */
static int volflag(struct exf_vol *v, int dirty)
{
    uint8_t s[BLK_SECTOR];
    uint16_t fl;

    if (sec_read(v, 0, s) < 0) return -1;
    fl = rd16(s + 106);
    fl = (uint16_t)(dirty ? (fl | 2) : (fl & ~2));
    wr16(s + 106, fl);
    s[112] = 0xFF;
    if (sec_write(v, 0, s) < 0) return -1;
    return blk_flush(v->dev);
}

static void begin(struct exf_vol *v)
{
    if (!v->changing++) volflag(v, 1);
}

static int end(struct exf_vol *v, int r)
{
    if (--v->changing == 0) {
        blk_flush(v->dev);
        volflag(v, 0);
    }
    return r;
}

static int bm_sync(struct exf_vol *v, uint32_t bit)
{
    uint32_t byte = bit >> 3;
    uint32_t i = byte / v->cbytes, in = byte % v->cbytes;

    if (i >= v->bm_ncl) return -1;
    return sec_write(v, cl_lba(v, v->bm_cl[i]) + in / BLK_SECTOR,
                     v->bm + (byte & ~(uint32_t)(BLK_SECTOR - 1)));
}

static int is_free(struct exf_vol *v, uint32_t c)
{
    uint32_t b = c - 2;

    return valid_cl(v, c) && !(v->bm[b >> 3] & (1u << (b & 7)));
}

static int take(struct exf_vol *v, uint32_t c, int on)
{
    uint32_t b = c - 2;

    if (on) v->bm[b >> 3] |= (uint8_t)(1u << (b & 7));
    else    v->bm[b >> 3] &= (uint8_t)~(1u << (b & 7));
    return bm_sync(v, b);
}

/* A free cluster: `want` if it is free, else the first after the hint. */
static uint32_t alloc(struct exf_vol *v, uint32_t want)
{
    uint32_t i, c;

    if (want && is_free(v, want)) c = want;
    else {
        c = 0;
        for (i = 0; i < v->clusters; i++) {
            uint32_t k = (v->hint - 2 + i) % v->clusters + 2;

            if (is_free(v, k)) { c = k; break; }
        }
        if (!c) { kprintf("exfat: the volume is full\n"); return 0; }
    }
    if (take(v, c, 1) < 0) return 0;
    v->hint = c + 1 < v->clusters + 2 ? c + 1 : 2;
    return c;
}

static int zero_cluster(struct exf_vol *v, uint32_t c)
{
    uint8_t s[BLK_SECTOR];
    uint32_t i;

    zero(s, sizeof s);
    for (i = 0; i < v->spc; i++)
        if (sec_write(v, cl_lba(v, c) + i, s) < 0) return -1;
    return 0;
}

/* Give back every cluster of a stream from cluster index `keep` on. */
static void free_from(struct exf_vol *v, uint32_t first, uint64_t len,
                      uint32_t keep)
{
    uint32_t n = (uint32_t)((len + v->cbytes - 1) / v->cbytes), i, c, nx;
    int nofat = (first & NOFAT) != 0;

    if (!CL(first)) return;
    if (!n) n = 1;                      /* an empty stream with a cluster */
    c = CL(first);
    for (i = 0; i < n && c; i++, c = nx) {
        nx = (i + 1 < n) ? next_cl(v, c, nofat) : 0;
        if (i == keep - 1 && !nofat && keep) fat_put(v, c, 0xFFFFFFFFu);
        if (i >= keep) {
            take(v, c, 0);
            if (!nofat) fat_put(v, c, 0);
        }
    }
}

/*
 * One more cluster at the end of a stream of `n` clusters ending at
 * `last`: the next on the disk while it is free, so that a contiguous
 * stream stays one; otherwise the first free, and a contiguous stream is
 * given a FAT chain for what it had, which is its NoFatChain cleared.
 */
static uint32_t extend(struct exf_vol *v, uint32_t *first, uint32_t last,
                       uint32_t n)
{
    uint32_t c, i;

    if (!CL(*first)) {
        c = alloc(v, 0);
        if (c) *first = c | NOFAT;
        return c;
    }
    c = alloc(v, last + 1);
    if (!c) return 0;
    if (*first & NOFAT) {
        if (c == last + 1) return c;
        for (i = 0; i + 1 < n; i++)
            fat_put(v, CL(*first) + i, CL(*first) + i + 1);
        *first &= ~NOFAT;
    }
    fat_put(v, last, c);
    fat_put(v, c, 0xFFFFFFFFu);
    return c;
}

/* ------------------------------------------------------------------ */
/* Writing: files                                                      */
/* ------------------------------------------------------------------ */

static int wend(struct exf_vol *v, int began, int r)
{
    return began ? end(v, r) : r;
}

static uint32_t nclusters(struct exf_vol *v, struct vfs_file *f)
{
    uint32_t n = (uint32_t)((f->size + v->cbytes - 1) / v->cbytes);

    return CL(f->first) ? (n ? n : 1) : 0;
}

static int exf_write(struct vfs_file *f, const void *buf, uint32_t len)
{
    struct exf_vol *v = (struct exf_vol *)f->mount->priv;
    const uint8_t *in = (const uint8_t *)buf;
    struct stream st;
    uint32_t done = 0, have;
    uint8_t s[BLK_SECTOR];
    int began = 0;

    if (!v->writable) return -1;

    have = nclusters(v, f);
    while (done < len) {
        uint32_t want = (uint32_t)(f->pos / v->cbytes), c, within, at, n, i;
        uint64_t lba;

        /* Every cluster up to the one the position is in. */
        while (have <= want) {
            uint32_t last = 0, old = f->first;

            /* Only an allocation changes the volume's metadata, so only
               a write that allocates raises the dirty flag. */
            if (!began) { begin(v); began = 1; }
            if (have) {
                stream_init(&st, f->first, (uint64_t)have * v->cbytes);
                st.cc = f->cur_cluster; st.ci = f->cur_index;
                last = stream_cl(v, &st, (uint64_t)(have - 1) * v->cbytes);
            }
            if (!extend(v, &f->first, last, have))
                return wend(v, began, done ? (int)done : -1);
            if (f->first != old) f->dirty = 1;
            have++;
            f->cur_cluster = f->cur_index = 0;
        }

        stream_init(&st, f->first, (uint64_t)have * v->cbytes);
        st.cc = f->cur_cluster; st.ci = f->cur_index;
        c = stream_cl(v, &st, f->pos);
        if (!c) return wend(v, began, done ? (int)done : -1);
        f->cur_cluster = st.cc;
        f->cur_index = st.ci;

        within = (uint32_t)(f->pos % v->cbytes);
        lba = cl_lba(v, c) + within / BLK_SECTOR;
        at = within % BLK_SECTOR;

        if (!at && len - done >= BLK_SECTOR) {
            n = (len - done) / BLK_SECTOR;
            if (n > v->spc - within / BLK_SECTOR) n = v->spc - within / BLK_SECTOR;
            if (blk_write(v->dev, lba, n, in + done) < 0)
                return wend(v, began, done ? (int)done : -1);
            n *= BLK_SECTOR;
        } else {
            n = BLK_SECTOR - at;
            if (n > len - done) n = len - done;
            if (n != BLK_SECTOR && sec_read(v, lba, s) < 0)
                return wend(v, began, done ? (int)done : -1);
            for (i = 0; i < n; i++) s[at + i] = in[done + i];
            if (sec_write(v, lba, s) < 0) return wend(v, began, done ? (int)done : -1);
        }
        done += n;
        f->pos += n;
        if (f->pos > f->size) { f->size = f->pos; f->dirty = 1; }
    }
    return wend(v, began, (int)done);
}

static void stamp_now(uint8_t *fe, int64_t when, int created)
{
    uint16_t d, t;

    if (when) rtc_fat_pack(when, &d, &t);
    else      rtc_fat_stamp(&d, &t);
    if (!d) return;
    if (created) { wr32(fe + 8, (uint32_t)d << 16 | t); fe[20] = 0; fe[22] = 0; }
    wr32(fe + 12, (uint32_t)d << 16 | t);
    wr32(fe + 16, (uint32_t)d << 16 | t);
    fe[21] = 0;
    fe[23] = 0;
    fe[24] = 0;
}

/* Put a stream's first cluster and length into its set, and write it. */
static int set_stream(struct exf_vol *v, uint64_t lba, int slot, int pnf,
                      uint32_t first, uint64_t size, int64_t when, int arch)
{
    uint8_t set[SET_MAX * ENT];
    int n;

    if (set_io(v, lba, slot, pnf, set, 1, 0) != 0 || set[0] != T_FILE)
        return -1;
    n = set[1] + 1;
    if (n < 3 || n > SET_MAX || set_io(v, lba, slot, pnf, set, n, 0) != 0
        || set[ENT] != T_STREAM)
        return -1;
    set[ENT + 1] = (uint8_t)(F_ALLOC | (CL(first) && (first & NOFAT) ? F_NOFAT : 0));
    wr32(set + ENT + 20, CL(first));
    wr64(set + ENT + 8, size);
    wr64(set + ENT + 24, size);
    if (arch && !(rd16(set + 4) & VFS_ATTR_DIRECTORY))
        wr16(set + 4, (uint16_t)(rd16(set + 4) | VFS_ATTR_ARCHIVE));
    stamp_now(set, when, 0);
    wr16(set + 2, set_checksum(set, n));
    return set_io(v, lba, slot, pnf, set, n, 1);
}

static int exf_flush(struct vfs_file *f)
{
    struct exf_vol *v = (struct exf_vol *)f->mount->priv;
    int r;

    if (!v->writable || !f->meta_lba) return -1;
    begin(v);
    r = set_stream(v, f->meta_lba, SLOT(f->meta_slot),
                   (f->meta_slot & PNF) != 0, f->first, f->size, f->stamp, 1);
    if (r == 0) f->dirty = 0;
    return end(v, r);
}

static int exf_truncate(struct vfs_file *f)
{
    struct exf_vol *v = (struct exf_vol *)f->mount->priv;
    uint32_t keep;

    if (!v->writable) return -1;
    if (f->pos >= f->size) return 0;
    begin(v);
    keep = (uint32_t)((f->pos + v->cbytes - 1) / v->cbytes);
    free_from(v, f->first, f->size, keep);
    if (!keep) f->first = 0;
    f->size = f->pos;
    f->cur_cluster = f->cur_index = 0;
    f->dirty = 1;
    return end(v, 0);
}

/* ------------------------------------------------------------------ */
/* Writing: directories                                                */
/* ------------------------------------------------------------------ */

static int split_parent(const char *path, char *parent, int max,
                        const char **leaf)
{
    int i, last = -1;

    for (i = 0; path[i]; i++)
        if (path[i] == '\\' || path[i] == '/') last = i;
    if (last >= max) return -1;
    for (i = 0; i < last; i++) parent[i] = path[i];
    parent[last < 0 ? 0 : last] = 0;
    *leaf = path + last + 1;
    return **leaf ? 0 : -1;
}

/*
 * Grow a directory by one zeroed cluster. The root has no entry to tell;
 * any other directory's length is in its own set, in its parent.
 */
static int dir_grow(struct exf_vol *v, struct vfs_dirent *dir)
{
    uint32_t n = (uint32_t)(dir->size / v->cbytes), last, c;
    struct stream st;

    stream_init(&st, dir->first, dir->size);
    last = stream_cl(v, &st, dir->size - 1);
    if (!last) return -1;
    if (dir->first == v->root) {
        uint32_t root = v->root;

        c = extend(v, &root, last, n);      /* the root is never NOFAT */
        if (!c || zero_cluster(v, c) < 0) return -1;
        v->root_len += v->cbytes;
        dir->size = v->root_len;
        return 0;
    }
    c = extend(v, &dir->first, last, n);
    if (!c || zero_cluster(v, c) < 0) return -1;
    dir->size += v->cbytes;
    return set_stream(v, dir->meta_lba, SLOT(dir->meta_slot),
                      (dir->meta_slot & PNF) != 0, dir->first, dir->size, 0, 0);
}

/* Place `n` entries of `set` in the directory: its first entry's place. */
static int place(struct exf_vol *v, struct vfs_dirent *dir, uint8_t *set, int n,
                 uint64_t *lba_out, int *slot_out, uint32_t *idx_out)
{
    struct diter it;
    uint8_t e[ENT];
    uint32_t i, run = 0, start = 0;

    for (;;) {
        diter_init(&it, v, dir->first, dir->size);
        for (i = 0; ent_get(&it, i, e, 0) == 0; i++) {
            if (e[0] & 0x80) { run = 0; continue; }
            if (!run) start = i;
            if (++run == (uint32_t)n) break;
        }
        if (run == (uint32_t)n) break;
        /* Not enough room: one more cluster, and look again. */
        if (dir_grow(v, dir) != 0) return -1;
        run = 0;
    }

    diter_init(&it, v, dir->first, dir->size);
    *lba_out = stream_lba(v, &it.st, (uint64_t)start * ENT);
    *slot_out = (int)((start * ENT % BLK_SECTOR) / ENT);
    *idx_out = start;
    if (!*lba_out) return -1;
    return set_io(v, *lba_out, *slot_out, (dir->first & NOFAT) != 0, set, n, 1);
}

/* A new set for `leaf`: File, Stream and names. Its entry count. */
static int build(struct exf_vol *v, uint8_t *set, const char *leaf, uint16_t attr,
                 uint32_t first, uint64_t size, const uint8_t *keep_fe)
{
    uint16_t u[NAME_MAX];
    int len = 0, nn, n, i;

    while (leaf[len] && len < NAME_MAX) {
        u[len] = (uint8_t)leaf[len];
        len++;
    }
    nn = (len + 14) / 15;
    n = 2 + nn;
    zero(set, (uint32_t)(n * ENT));

    if (keep_fe) copy(set, keep_fe, ENT);
    else {
        wr16(set + 4, attr);
        stamp_now(set, 0, 1);
    }
    set[0] = T_FILE;
    set[1] = (uint8_t)(n - 1);

    set[ENT] = T_STREAM;
    set[ENT + 1] = (uint8_t)(F_ALLOC | (CL(first) && (first & NOFAT) ? F_NOFAT : 0));
    set[ENT + 3] = (uint8_t)len;
    wr16(set + ENT + 4, name_hash(v, u, len));
    wr64(set + ENT + 8, size);
    wr32(set + ENT + 20, CL(first));
    wr64(set + ENT + 24, size);

    for (i = 0; i < len; i++) {
        uint8_t *ne = set + (2 + i / 15) * ENT;

        ne[0] = T_NAME;
        wr16(ne + 2 + 2 * (i % 15), u[i]);
    }
    wr16(set + 2, set_checksum(set, n));
    return n;
}

static int good_name(const char *leaf)
{
    int i;

    for (i = 0; leaf[i]; i++)
        if (!exf_char((unsigned char)leaf[i])) return 0;
    return i > 0 && i < VFS_LONG_LEN && !(i == 1 && leaf[0] == '.')
           && !(i == 2 && leaf[0] == '.' && leaf[1] == '.');
}

static int exf_create(struct vfs_mount *m, const char *path, uint8_t attr,
                      struct vfs_dirent *out)
{
    static struct eset s;
    struct exf_vol *v = (struct exf_vol *)m->priv;
    char parent[VFS_MAX_PATH];
    const char *leaf;
    struct vfs_dirent dir;
    uint8_t set[SET_MAX * ENT];
    uint64_t lba;
    int slot, n, want_dir = (attr & VFS_ATTR_DIRECTORY) != 0;
    uint32_t idx, first = 0;
    uint16_t a;

    if (!v->writable) return -1;
    if (split_parent(path, parent, (int)sizeof parent, &leaf) != 0) return -1;
    if (resolve(v, parent, &dir) != 0 || !(dir.attr & VFS_ATTR_DIRECTORY))
        return -1;
    if (!good_name(leaf)) return -1;

    begin(v);

    /* Already there: a file is emptied and handed back, as FAT does. */
    if (find(v, &dir, leaf, &s, out) == 0) {
        if (want_dir || (out->attr & VFS_ATTR_DIRECTORY)) {
            kprintf("exfat: \"%s\" already exists\n", path);
            return end(v, -1);
        }
        free_from(v, out->first, out->size, 0);
        out->first = 0;
        out->size = 0;
        return end(v, set_stream(v, out->meta_lba, SLOT(out->meta_slot),
                                 (out->meta_slot & PNF) != 0, 0, 0, 0, 1));
    }

    if (want_dir) {
        first = alloc(v, 0);
        if (!first || zero_cluster(v, first) < 0) return end(v, -1);
        first |= NOFAT;
    }
    a = want_dir ? VFS_ATTR_DIRECTORY
                 : (uint16_t)(VFS_ATTR_ARCHIVE
                              | (attr & (VFS_ATTR_READONLY | VFS_ATTR_HIDDEN
                                         | VFS_ATTR_SYSTEM)));
    n = build(v, set, leaf, a, first, want_dir ? v->cbytes : 0, 0);
    if (place(v, &dir, set, n, &lba, &slot, &idx) != 0) return end(v, -1);

    {
        int i;

        for (i = 0; leaf[i] && i < NAME_MAX; i++) s.full[i] = leaf[i];
        s.full[i] = 0;
    }
    copy(s.e, set, (uint32_t)(n * ENT));
    s.n = n;
    s.idx = idx;
    s.lba = lba;
    s.slot = slot;
    fill(&s, (dir.first & NOFAT) != 0, alias_ord(v, &dir, &s), out);
    return end(v, 0);
}

static int dir_empty(struct exf_vol *v, const struct vfs_dirent *d)
{
    static struct eset s;
    struct diter it;

    diter_init(&it, v, d->first, d->size);
    return dir_next(&it, &s) != 0;
}

/* Clear the in-use bit of every entry of a set. */
static int unuse(struct exf_vol *v, const struct vfs_dirent *e, int n)
{
    uint8_t set[SET_MAX * ENT];
    int i, pnf = (e->meta_slot & PNF) != 0;

    if (set_io(v, e->meta_lba, SLOT(e->meta_slot), pnf, set, n, 0) != 0)
        return -1;
    for (i = 0; i < n; i++) set[i * ENT] &= 0x7F;
    return set_io(v, e->meta_lba, SLOT(e->meta_slot), pnf, set, n, 1);
}

static int exf_unlink(struct vfs_mount *m, const char *path)
{
    static struct eset s;
    struct exf_vol *v = (struct exf_vol *)m->priv;
    char parent[VFS_MAX_PATH];
    const char *leaf;
    struct vfs_dirent dir, e;

    if (!v->writable) return -1;
    if (split_parent(path, parent, (int)sizeof parent, &leaf) != 0) return -1;
    if (resolve(v, parent, &dir) != 0) return -1;
    if (find(v, &dir, leaf, &s, &e) != 0) return -1;
    if ((e.attr & VFS_ATTR_DIRECTORY) && !dir_empty(v, &e)) {
        kprintf("exfat: \"%s\" is not empty\n", path);
        return -1;
    }
    begin(v);
    free_from(v, e.first, e.size, 0);
    return end(v, unuse(v, &e, s.n));
}

/*
 * **A RENAME IS A NEW SET AND AN OLD ONE CLEARED**, the clusters left
 * where they are: the File entry is copied whole - attributes and times -
 * and the Stream's lengths, first cluster and flags, under a new name and
 * hash. A directory moves the same way, there being no ".." in it to put
 * right; it may not go inside itself.
 */
static int exf_rename(struct vfs_mount *m, const char *from, const char *to)
{
    static struct eset s;
    struct exf_vol *v = (struct exf_vol *)m->priv;
    char parent[VFS_MAX_PATH];
    const char *leaf, *nleaf;
    struct vfs_dirent dir, ndir, e, x;
    uint8_t set[SET_MAX * ENT];
    uint64_t lba;
    int slot, n, k = 0;
    uint32_t idx;

    if (!v->writable) return -1;
    if (resolve(v, to, &x) == 0) {
        kprintf("exfat: rename onto \"%s\", which exists\n", to);
        return -1;
    }
    if (split_parent(from, parent, (int)sizeof parent, &leaf) != 0) return -1;
    if (resolve(v, parent, &dir) != 0) return -1;
    if (find(v, &dir, leaf, &s, &e) != 0) return -1;
    if (e.attr & VFS_ATTR_DIRECTORY) {
        while (from[k] && upper((unsigned char)from[k]) == upper((unsigned char)to[k])) k++;
        if (!from[k] && (to[k] == '\\' || to[k] == '/')) {
            kprintf("exfat: \"%s\" cannot move inside itself\n", from);
            return -1;
        }
    }
    if (split_parent(to, parent, (int)sizeof parent, &nleaf) != 0) return -1;
    if (resolve(v, parent, &ndir) != 0 || !(ndir.attr & VFS_ATTR_DIRECTORY))
        return -1;
    if (!good_name(nleaf)) return -1;

    begin(v);
    n = build(v, set, nleaf, 0, e.first, e.size, s.e);
    /* The Stream's own valid length and flags, as they were. */
    set[ENT + 1] = s.e[ENT + 1];
    copy(set + ENT + 8, s.e + ENT + 8, 8);
    wr16(set + 2, set_checksum(set, n));
    if (place(v, &ndir, set, n, &lba, &slot, &idx) != 0) return end(v, -1);

    /* The old set, found again: placing may have grown its directory. */
    if (resolve(v, from, &e) != 0) return end(v, -1);
    return end(v, unuse(v, &e, s.n));
}

static int exf_setattr(struct vfs_mount *m, const char *path, uint8_t attr)
{
    struct exf_vol *v = (struct exf_vol *)m->priv;
    struct vfs_dirent e;
    uint8_t set[SET_MAX * ENT];
    int pnf;
    uint16_t a;

    if (!v->writable || resolve(v, path, &e) != 0 || !e.meta_lba) return -1;
    pnf = (e.meta_slot & PNF) != 0;
    if (set_io(v, e.meta_lba, SLOT(e.meta_slot), pnf, set, 1, 0) != 0) return -1;
    {
        int n = set[1] + 1;

        if (n < 3 || n > SET_MAX
            || set_io(v, e.meta_lba, SLOT(e.meta_slot), pnf, set, n, 0) != 0)
            return -1;
        a = (uint16_t)((rd16(set + 4) & VFS_ATTR_DIRECTORY)
                       | (attr & (VFS_ATTR_READONLY | VFS_ATTR_HIDDEN
                                  | VFS_ATTR_SYSTEM | VFS_ATTR_ARCHIVE)));
        wr16(set + 4, a);
        wr16(set + 2, set_checksum(set, n));
        begin(v);
        return end(v, set_io(v, e.meta_lba, SLOT(e.meta_slot), pnf, set, n, 1));
    }
}

const struct vfs_ops g_exfat_ops = {
    exf_mount, exf_lookup, exf_readdir, exf_read,
    exf_write, exf_create, exf_unlink, exf_flush, exf_rename,
    exf_space, exf_truncate, exf_setattr, exf_unmount, NULL, NULL
};

/* ------------------------------------------------------------------ */
/* The self-check                                                      */
/* ------------------------------------------------------------------ */

/*
 * **WHAT THE STORAGE CHECK CANNOT REACH**, which vfstest.c's write check
 * runs on this volume as on any of ours: a directory outgrowing its first
 * cluster, a contiguous file that has to be given a FAT chain because the
 * cluster after it is taken, a rename across directories and of a
 * directory, a truncation, an attribute, and every cluster given back. On
 * a volume of ours only, and everything it makes is removed - and
 * `fsck.exfat` on the image after the boot is the check of what is left.
 */
#define T_FILES 60

static char *at(char *p, char l, const char *rest)
{
    int i = 0;

    p[i++] = l; p[i++] = ':';
    while (*rest && i < VFS_MAX_PATH - 1) p[i++] = *rest++;
    p[i] = 0;
    return p;
}

static void tname(char *out, char l, int k)
{
    static const char a[] = "\\EXTEST\\File number ", b[] = " has a long name.txt";
    int i = 0, j;

    out[i++] = l; out[i++] = ':';
    for (j = 0; a[j]; j++) out[i++] = a[j];
    out[i++] = (char)('0' + k / 10);
    out[i++] = (char)('0' + k % 10);
    for (j = 0; b[j]; j++) out[i++] = b[j];
    out[i] = 0;
}

static int put(const char *path, uint8_t fill, uint32_t n)
{
    static uint8_t buf[4096];
    struct vfs_file *f;
    uint32_t i, done = 0;

    for (i = 0; i < sizeof buf; i++) buf[i] = (uint8_t)(fill + i % 7);
    if (vfs_create(path, &f) != 0) return -1;
    while (done < n) {
        uint32_t c = n - done > sizeof buf ? sizeof buf : n - done;

        if (vfs_write(f, buf, c) != (int)c) { vfs_close(f); return -1; }
        done += c;
    }
    vfs_close(f);
    return 0;
}

/* Whether `path` holds `n` bytes of `fill`'s pattern from `from` on. */
static int holds_pattern(const char *path, uint8_t fill, uint32_t from,
                         uint32_t n)
{
    static uint8_t buf[4096];
    struct vfs_file *f;
    uint32_t done = 0, i;

    if (vfs_open(path, &f) != 0) return 0;
    if (vfs_seek(f, (int32_t)from, VFS_SEEK_SET) < 0) { vfs_close(f); return 0; }
    while (done < n) {
        uint32_t c = n - done > sizeof buf ? sizeof buf : n - done;

        if (vfs_read(f, buf, c) != (int)c) { vfs_close(f); return 0; }
        for (i = 0; i < c; i++)
            if (buf[i] != (uint8_t)(fill + (from + done + i) % 4096 % 7)) {
                vfs_close(f);
                return 0;
            }
        done += c;
    }
    vfs_close(f);
    return 1;
}

void exfat_selftest(void)
{
    struct vfs_mount *m = 0;
    struct exf_vol *v;
    struct vfs_dirent d;
    struct vfs_file *f;
    char p[VFS_MAX_PATH], q[VFS_MAX_PATH], l;
    uint32_t cb, total, free0, free1, cs;
    int score = 0, k, n, ok;

    for (l = 'C'; l <= 'Z' && !m; l++) {
        struct vfs_mount *c = vfs_by_letter(l);

        if (c && c->ops == &g_exfat_ops && !c->read_only
            && vfs_label_is_ours(c->label))
            m = c;
    }
    if (!m) {
        kprintf("exfat: no writable exFAT volume of ours, check skipped\n");
        return;
    }
    l = m->letter;
    v = (struct exf_vol *)m->priv;
    cs = v->cbytes;
    vfs_space(l, &cb, &total, &free0);
    score |= 1 << 0;

    /* 1-4: a directory of sixty long names, five entries each, which is
       more than one cluster of a 4K-cluster volume holds. */
    if (vfs_mkdir(at(p, l, "\\EXTEST")) == 0) {
        for (k = 0, ok = 1; k < T_FILES; k++) {
            tname(p, l, k);
            if (put(p, (uint8_t)k, 100) != 0) ok = 0;
        }
        if (ok) score |= 1 << 1;
    }
    for (n = 0; vfs_readdir(at(p, l, "\\EXTEST"), n, &d) == 0; n++) ;
    if (n == T_FILES) score |= 1 << 2;
    for (k = 0, ok = 1; k < T_FILES; k++) {
        tname(p, l, k);
        if (!holds_pattern(p, (uint8_t)k, 0, 100)) ok = 0;
    }
    /* and one by its alias, the name a Win16 program would use */
    if (vfs_readdir(at(p, l, "\\EXTEST"), 5, &d) == 0) {
        char *e = at(q, l, "\\EXTEST\\");
        int i = 0;

        while (*e) e++;
        while (d.name[i]) *e++ = d.name[i++];
        *e = 0;
        if (!holds_pattern(q, (uint8_t)5, 0, 100)) ok = 0;
    } else ok = 0;
    if (ok) score |= 1 << 3;
    if (vfs_stat(at(p, l, "\\EXTEST"), &d) == 0 && d.size >= 3ull * cs)
        score |= 1 << 4;

    /* 5-6: A, then B straight after it, then A grown - the cluster after
       A is B's, so A has to be given a FAT chain. */
    put(at(p, l, "\\EXTEST\\A.DAT"), 0x41, cs);
    put(at(p, l, "\\EXTEST\\B.DAT"), 0x42, cs);
    if (vfs_open_rw(at(p, l, "\\EXTEST\\A.DAT"), &f) == 0) {
        static uint8_t buf[4096];
        uint32_t i, done = 0;

        vfs_seek(f, 0, VFS_SEEK_END);
        while (done < cs) {
            uint32_t c = cs - done > sizeof buf ? sizeof buf : cs - done;

            for (i = 0; i < c; i++)
                buf[i] = (uint8_t)(0x41 + (cs + done + i) % 4096 % 7);
            vfs_write(f, buf, c);
            done += c;
        }
        vfs_close(f);
    }
    if (holds_pattern(at(p, l, "\\EXTEST\\A.DAT"), 0x41, 0, 2 * cs)
        && holds_pattern(at(p, l, "\\EXTEST\\B.DAT"), 0x42, 0, cs))
        score |= 1 << 5;
    if (vfs_stat(at(p, l, "\\EXTEST\\A.DAT"), &d) == 0 && !(d.first & NOFAT)
        && d.size == 2ull * cs
        && vfs_stat(at(p, l, "\\EXTEST\\B.DAT"), &d) == 0
        && (d.first & NOFAT))
        score |= 1 << 6;

    /* 7: A cut to a hundred bytes. */
    if (vfs_open_rw(at(p, l, "\\EXTEST\\A.DAT"), &f) == 0) {
        vfs_seek(f, 100, VFS_SEEK_SET);
        vfs_truncate(f);
        vfs_close(f);
    }
    if (vfs_stat(at(p, l, "\\EXTEST\\A.DAT"), &d) == 0 && d.size == 100
        && holds_pattern(p, 0x41, 0, 100))
        score |= 1 << 7;

    /* 8: renamed into another directory, under a long name. */
    vfs_mkdir(at(p, l, "\\EXTEST2"));
    if (vfs_rename(at(p, l, "\\EXTEST\\A.DAT"),
                   at(q, l, "\\EXTEST2\\Renamed with a long name.dat")) == 0
        && vfs_stat(at(p, l, "\\EXTEST\\A.DAT"), &d) != 0
        && holds_pattern(q, 0x41, 0, 100))
        score |= 1 << 8;

    /* 9: and the directory it is in, moved into the first. */
    if (vfs_rename(at(p, l, "\\EXTEST2"), at(q, l, "\\EXTEST\\MOVED")) == 0
        && holds_pattern(at(p, l, "\\EXTEST\\MOVED\\Renamed with a long name.dat"),
                         0x41, 0, 100)
        && vfs_rename(at(q, l, "\\EXTEST"), at(p, l, "\\EXTEST\\MOVED\\IN")) != 0)
        score |= 1 << 9;

    /* 10: an attribute. */
    if (vfs_setattr(at(p, l, "\\EXTEST\\B.DAT"),
                    VFS_ATTR_HIDDEN | VFS_ATTR_ARCHIVE) == 0
        && vfs_stat(p, &d) == 0 && (d.attr & VFS_ATTR_HIDDEN))
        score |= 1 << 10;

    /* 12: a directory with something in it is not removed, and 13: a
       name exFAT cannot hold is not made. */
    if (vfs_unlink(at(p, l, "\\EXTEST\\MOVED")) != 0) score |= 1 << 12;
    if (vfs_create(at(p, l, "\\EXTEST\\A?B"), &f) != 0) score |= 1 << 13;

    /*
     * 14-15: **THE HASH AND THE CHECKSUM, AGAINST SOMEBODY ELSE'S.** A
     * name hash computed wrongly is invisible to everything above - this
     * driver finds names by comparing them - and every file this check
     * makes is gone before fsck.exfat sees the volume, which is what a
     * wrong-direction run found. LongFileName.txt was written by
     * exfat-fuse in mkdisk.sh, so its stored hash and checksum are an
     * independent implementation's answers to the same arithmetic.
     */
    {
        static struct eset ks;
        struct vfs_dirent rd;

        root_dirent(v, &rd);
        if (find(v, &rd, "LongFileName.txt", &ks, 0) == 0) {
            uint16_t u[NAME_MAX];
            int i;

            for (i = 0; ks.full[i]; i++) u[i] = (uint8_t)ks.full[i];
            if (name_hash(v, u, i) == rd16(ks.e + ENT + 4)) score |= 1 << 14;
            if (set_checksum(ks.e, ks.n) == rd16(ks.e + 2)) score |= 1 << 15;
        }
    }

    /*
     * 16: **AN ALIAS SURVIVES ITS FILE MOVING IN THE DIRECTORY.** File 30's
     * alias is taken, the ten names in front of it are deleted, and it is
     * deleted and written again - which is how a program saves through a
     * temporary file, and puts the name in the first hole it finds. The
     * alias must be what it was and must open the new file. And the form
     * itself, on a file exfat-fuse wrote: LongFileName.txt hashes to 2F7B,
     * worked out on the host rather than by this driver.
     */
    {
        char was[VFS_NAME_LEN];
        int i;

        tname(p, l, 30);
        ok = vfs_stat(p, &d) == 0;
        for (i = 0; i < VFS_NAME_LEN; i++) was[i] = d.name[i];
        for (k = 0; k < 10; k++) { tname(q, l, k); vfs_unlink(q); }
        vfs_unlink(p);
        put(p, 0x30, 100);
        if (ok && vfs_stat(p, &d) == 0 && name_eq(d.name, was)) {
            char *e = at(q, l, "\\EXTEST\\");

            while (*e) e++;
            for (i = 0; was[i]; i++) *e++ = was[i];
            *e = 0;
            if (holds_pattern(q, 0x30, 0, 100)
                && vfs_stat(at(q, l, "\\LongFileName.txt"), &d) == 0
                && name_eq(d.name, "LO2F7B~1.TXT")
                && vfs_stat(at(q, l, "\\LO2F7B~1.TXT"), &d) == 0)
                score |= 1 << 16;
        }
    }

    /*
     * 17: two names whose parts agree - the same two letters, extension
     * and hash, 8E05, found on the host - are told apart by the number,
     * and each alias opens its own file.
     */
    {
        static const char *nm[2] = { "\\EXTEST\\Collision test 00001.txt",
                                     "\\EXTEST\\Collision test 00040.txt" };
        char a0[VFS_NAME_LEN] = "", a1[VFS_NAME_LEN] = "";
        int i;

        put(at(p, l, nm[0]), 0x51, 100);
        put(at(p, l, nm[1]), 0x52, 100);
        if (vfs_stat(at(p, l, nm[0]), &d) == 0)
            for (i = 0; i < VFS_NAME_LEN; i++) a0[i] = d.name[i];
        if (vfs_stat(at(p, l, nm[1]), &d) == 0)
            for (i = 0; i < VFS_NAME_LEN; i++) a1[i] = d.name[i];
        if (((name_eq(a0, "CO8E05~1.TXT") && name_eq(a1, "CO8E05~2.TXT"))
             || (name_eq(a0, "CO8E05~2.TXT") && name_eq(a1, "CO8E05~1.TXT")))) {
            char *e = at(q, l, "\\EXTEST\\");

            while (*e) e++;
            for (i = 0; a0[i]; i++) e[i] = a0[i];
            e[i] = 0;
            ok = holds_pattern(q, 0x51, 0, 100);
            for (i = 0; a1[i]; i++) e[i] = a1[i];
            e[i] = 0;
            if (ok && holds_pattern(q, 0x52, 0, 100)) score |= 1 << 17;
        }

        /*
         * 18: **A REAL NAME BEATS AN ALIAS.** A file really named
         * CO8E05~1.TXT, as another system could write - placed by hand,
         * because create here would find the alias and take it as that
         * file. Opening the name must give the real one, the two long
         * names must move to ~2 and ~3 and still open their own, and with
         * the real one gone they must be ~1 and ~2 again.
         */
        {
            static uint8_t set[SET_MAX * ENT];
            struct vfs_dirent xd;
            uint64_t lba;
            int slot, sn, r = -1, good = 0;
            uint32_t idx;

            if (resolve(v, "\\EXTEST", &xd) == 0) {
                begin(v);
                sn = build(v, set, "CO8E05~1.TXT", VFS_ATTR_ARCHIVE, 0, 0, 0);
                r = place(v, &xd, set, sn, &lba, &slot, &idx);
                end(v, r);
            }
            if (r == 0
                && vfs_stat(at(p, l, "\\EXTEST\\CO8E05~1.TXT"), &d) == 0
                && d.size == 0 && name_eq(d.long_name, "CO8E05~1.TXT")
                && vfs_stat(at(p, l, nm[0]), &d) == 0) {
                for (i = 0; i < VFS_NAME_LEN; i++) a0[i] = d.name[i];
                if (vfs_stat(at(p, l, nm[1]), &d) == 0) {
                    for (i = 0; i < VFS_NAME_LEN; i++) a1[i] = d.name[i];
                    good = (name_eq(a0, "CO8E05~2.TXT") && name_eq(a1, "CO8E05~3.TXT"))
                        || (name_eq(a0, "CO8E05~3.TXT") && name_eq(a1, "CO8E05~2.TXT"));
                }
            }
            if (good) {
                char *e = at(q, l, "\\EXTEST\\");

                while (*e) e++;
                for (i = 0; a0[i]; i++) e[i] = a0[i];
                e[i] = 0;
                good = holds_pattern(q, 0x51, 0, 100);
                for (i = 0; a1[i]; i++) e[i] = a1[i];
                e[i] = 0;
                good = good && holds_pattern(q, 0x52, 0, 100);
            }
            if (good && vfs_unlink(at(p, l, "\\EXTEST\\CO8E05~1.TXT")) == 0) {
                good = 0;
                if (vfs_stat(at(p, l, nm[0]), &d) == 0) {
                    for (i = 0; i < VFS_NAME_LEN; i++) a0[i] = d.name[i];
                    if (vfs_stat(at(p, l, nm[1]), &d) == 0)
                        good = (name_eq(a0, "CO8E05~1.TXT")
                                && name_eq(d.name, "CO8E05~2.TXT"))
                            || (name_eq(a0, "CO8E05~2.TXT")
                                && name_eq(d.name, "CO8E05~1.TXT"));
                }
                if (good) score |= 1 << 18;
            } else
                vfs_unlink(at(p, l, "\\EXTEST\\CO8E05~1.TXT"));
        }
        vfs_unlink(at(p, l, nm[0]));
        vfs_unlink(at(p, l, nm[1]));
    }

    /* 11: every cluster back. */
    vfs_unlink(at(p, l, "\\EXTEST\\MOVED\\Renamed with a long name.dat"));
    vfs_unlink(at(p, l, "\\EXTEST\\MOVED"));
    vfs_unlink(at(p, l, "\\EXTEST\\B.DAT"));
    for (k = 0; k < T_FILES; k++) { tname(p, l, k); vfs_unlink(p); }
    vfs_unlink(at(p, l, "\\EXTEST"));
    vfs_space(l, &cb, &total, &free1);
    if (free1 == free0 && vfs_stat(at(p, l, "\\EXTEST"), &d) != 0)
        score |= 1 << 11;

    if (score == 524287)
        kprintf("exfat: selftest OK, %d of 524287\n", score);
    else
        kprintf("exfat: selftest WRONG, %d of 524287 (free %u then %u)\n",
                score, free0, free1);
}
