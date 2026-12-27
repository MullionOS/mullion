/*
 * ntfs.c - NTFS, read only.
 *
 * A different order of problem from FAT, and the reason it was left last.
 * FAT is a table of cluster numbers; NTFS is a database whose schema is
 * itself stored in the database. Everything on the volume, including the
 * MFT, is a file with attributes, and finding anything means parsing the
 * same structures you need in order to parse anything.
 *
 * What this reads: the boot sector, the MFT, resident and non-resident
 * attributes, data runlists, and directory indexes in both their forms.
 * What it does not do is write, and it should not be made to without a
 * deliberate decision: writing NTFS means the log file, and getting that
 * wrong damages a real volume rather than failing a test.
 *
 * Two things here have no equivalent in FAT and both are silent when got
 * wrong. Fixups, which scramble the last two bytes of every sector of
 * every record and must be undone before anything is parsed. And
 * runlists, whose offsets are signed deltas from the previous entry
 * rather than absolute cluster numbers.
 */

#include "vfs.h"
#include "serial.h"

#define NTFS_MAX_VOLS       2
#define NTFS_MAX_RECORD     4096
#define NTFS_MAX_INDEX      8192
#define NTFS_MAX_RUNS       512

/* Attribute types. */
#define AT_STANDARD_INFO    0x10
#define AT_FILE_NAME        0x30
#define AT_DATA             0x80
#define AT_INDEX_ROOT       0x90
#define AT_INDEX_ALLOCATION 0xA0
#define AT_END              0xFFFFFFFFu

/* $FILE_NAME namespaces. */
#define NS_POSIX            0
#define NS_WIN32            1
#define NS_DOS              2
#define NS_WIN32_DOS        3

#define MFT_RECORD_ROOT     5
#define REC_IN_USE          0x0001
#define REC_DIRECTORY       0x0002

struct ntfs_vol {
    struct blk_dev *dev;

    uint32_t sectors_per_cluster;
    uint32_t cluster_bytes;
    uint32_t record_bytes;
    uint32_t index_bytes;
    uint64_t mft_lcn;

    /* The MFT's own runlist, so any record can be found. The MFT is a
       file like everything else, which is the circularity at the heart
       of the format. */
    uint64_t mft_run_lcn[16];
    uint64_t mft_run_len[16];
    int      mft_runs;
};

static struct ntfs_vol g_vols[NTFS_MAX_VOLS];
static int             g_nvols;

/* One record and one index block at a time. Deliberately not on the
   stack: a 4KB record and an 8KB index would not fit. */
static uint8_t g_rec[NTFS_MAX_RECORD];
static uint8_t g_idx[NTFS_MAX_INDEX];

/* ------------------------------------------------------------------ */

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

static char up(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

/* ------------------------------------------------------------------ */

/*
 * Undo the update sequence array.
 *
 * NTFS replaces the last two bytes of every sector of a multi-sector
 * record with a single sequence number, and keeps the real values in an
 * array at the start. It is a torn-write detector: if the sector at the
 * end does not carry the number the first one promised, the record was
 * only partly written.
 *
 * Nothing in the record can be trusted before this runs, and the symptom
 * of forgetting is not a parse error but a value that is wrong once every
 * 512 bytes.
 */
static int apply_fixups(uint8_t *buf, uint32_t len)
{
    uint16_t usa_off = rd16(buf + 4);
    uint16_t usa_cnt = rd16(buf + 6);
    uint16_t usn;
    uint32_t i;

    if (!usa_cnt || (uint32_t)usa_off + (uint32_t)usa_cnt * 2 > len) return -1;

    usn = rd16(buf + usa_off);

    for (i = 1; i < usa_cnt; i++) {
        uint32_t at = i * BLK_SECTOR - 2;
        const uint8_t *src = buf + usa_off + i * 2;

        if (at + 2 > len) return -1;
        if (rd16(buf + at) != usn) {
            kprintf("ntfs: fixup mismatch in sector %u, record is torn\n", i);
            return -1;
        }
        buf[at]     = src[0];
        buf[at + 1] = src[1];
    }
    return 0;
}

/*
 * **AN NTFS TIMESTAMP IS 100-NANOSECOND INTERVALS SINCE 1601**, where
 * `vfs_dirent.mtime` is seconds since 1970 - so it is a divide and a
 * subtract, and the constant is the seconds between the two epochs.
 *
 * A zero stays zero, which is the "no date" the field documents, and a
 * value before 1970 is clamped to it rather than going negative: a
 * listing has nothing useful to do with a date it cannot show, and an
 * NTFS volume whose timestamps are nonsense should look undated rather
 * than look like 1969.
 *
 * **AND THE ONE READ IS $FILE_NAME'S RATHER THAN $STANDARD_INFORMATION'S,
 * WHICH IS A STATED DEVIATION.** NTFS keeps two sets: the authoritative
 * one is in $STANDARD_INFORMATION and moves on every write, and the copy
 * embedded in a directory index entry is only refreshed when the NAME
 * changes. So a file written to and never renamed shows an older date
 * here than Windows would show for it.
 *
 * It is read anyway because of where it sits: the index entry is already
 * in hand, so this costs nothing, where the authoritative one costs a
 * whole MFT record read PER FILE in a listing. That is the trade, and it
 * is the direction to be wrong in - a date that is too old is visibly a
 * date, where a listing that reads a record per entry is a File Manager
 * that stops for a second on a large directory.
 */
#define NTFS_EPOCH_DELTA 11644473600LL

static int64_t ntfs_unix(uint64_t t)
{
    int64_t secs;

    if (!t) return 0;
    secs = (int64_t)(t / 10000000ULL) - NTFS_EPOCH_DELTA;
    return secs > 0 ? secs : 0;
}

/* ------------------------------------------------------------------ */

/*
 * Decode a runlist into cluster runs.
 *
 * Each entry starts with a byte whose nibbles say how many bytes the
 * length and the offset take. The offset is a SIGNED delta from the
 * previous run's start, not an absolute cluster, which is the detail that
 * makes a naive reader produce plausible garbage from the second run
 * onwards. A zero-length offset field means a sparse run, which has no
 * location at all.
 */
static int decode_runs(const uint8_t *p, const uint8_t *end,
                       uint64_t *lcn, uint64_t *len, int max)
{
    int64_t prev = 0;
    int n = 0;

    while (p < end && *p && n < max) {
        int lsz = *p & 0x0F;
        int osz = (*p >> 4) & 0x0F;
        uint64_t count = 0;
        int64_t  delta = 0;
        int i;

        p++;
        if (!lsz || p + lsz + osz > end) break;

        for (i = 0; i < lsz; i++) count |= (uint64_t)p[i] << (i * 8);
        p += lsz;

        if (osz) {
            for (i = 0; i < osz; i++) delta |= (int64_t)p[i] << (i * 8);
            /* Sign-extend from the top byte actually present. */
            if (p[osz - 1] & 0x80)
                delta |= -((int64_t)1 << (osz * 8));
            p += osz;
        }

        prev += delta;

        lcn[n] = osz ? (uint64_t)prev : 0;   /* 0 marks a sparse run */
        len[n] = count;
        n++;
    }
    return n;
}

/* ------------------------------------------------------------------ */

/* Find an attribute in a record, or NULL. */
static const uint8_t *find_attr(const uint8_t *rec, uint32_t len, uint32_t type)
{
    uint32_t off = rd16(rec + 0x14);

    while (off + 8 <= len) {
        const uint8_t *a = rec + off;
        uint32_t atype = rd32(a);
        uint32_t alen;

        if (atype == AT_END) return NULL;

        alen = rd32(a + 4);
        if (!alen || off + alen > len) return NULL;

        if (atype == type) return a;
        off += alen;
    }
    return NULL;
}

/* Read count clusters starting at an LCN. */
static int read_clusters(struct ntfs_vol *v, uint64_t lcn, uint32_t count,
                         void *buf)
{
    return blk_read(v->dev,
                    lcn * v->sectors_per_cluster,
                    count * v->sectors_per_cluster, buf);
}

/*
 * One MFT record, fixups applied. The MFT is itself a file, so this walks
 * the MFT's own runlist to find where record n lives - which is why the
 * runlist has to be decoded during mount, before any record but the first
 * can be read.
 */
static int read_record(struct ntfs_vol *v, uint64_t n, uint8_t *out)
{
    uint64_t byte = n * v->record_bytes;
    uint64_t vcn  = byte / v->cluster_bytes;
    uint64_t within = byte % v->cluster_bytes;
    uint64_t seen = 0;
    int i;

    if (v->record_bytes > NTFS_MAX_RECORD) return -1;

    for (i = 0; i < v->mft_runs; i++) {
        if (vcn < seen + v->mft_run_len[i]) {
            uint64_t lcn = v->mft_run_lcn[i] + (vcn - seen);
            uint8_t cluster[NTFS_MAX_INDEX];
            uint32_t need = v->cluster_bytes;

            if (need > sizeof(cluster)) return -1;
            if (read_clusters(v, lcn, 1, cluster) < 0) return -1;

            if (within + v->record_bytes <= need) {
                uint32_t k;
                for (k = 0; k < v->record_bytes; k++)
                    out[k] = cluster[within + k];
            } else {
                /* A record straddling two clusters, which happens when
                   the cluster is smaller than the record. */
                uint32_t first = need - (uint32_t)within, k;
                for (k = 0; k < first; k++) out[k] = cluster[within + k];
                if (read_clusters(v, lcn + 1, 1, cluster) < 0) return -1;
                for (k = first; k < v->record_bytes; k++)
                    out[k] = cluster[k - first];
            }

            if (out[0] != 'F' || out[1] != 'I' || out[2] != 'L' ||
                out[3] != 'E')
                return -1;

            return apply_fixups(out, v->record_bytes);
        }
        seen += v->mft_run_len[i];
    }
    return -1;
}

/* ------------------------------------------------------------------ */

static int fat_name_cmp(const char *a, const char *b)
{
    while (*a && *b) {
        if (up(*a) != up(*b)) return 0;
        a++; b++;
    }
    return *a == *b;
}

/* A UTF-16 name as far as this shell can represent it: the low byte, and
   a question mark for anything above it, so a non-Latin name comes out
   visibly wrong rather than silently truncated. */
static void utf16_name(const uint8_t *p, int chars, char *out, int max)
{
    int i;

    for (i = 0; i < chars && i < max - 1; i++) {
        uint16_t c = rd16(p + i * 2);
        out[i] = (c < 0x80) ? (char)c : '?';
    }
    out[i] = 0;
}

/*
 * An 8.3 alias for a name that has none.
 *
 * Modern Windows does not create DOS-namespace names on a non-system
 * volume, and mkntfs does not either, so most files on a real NTFS volume
 * have only a long name. Win16 code cannot express one, so an alias has
 * to be invented - and it has to be stable for as long as the volume is
 * mounted, which is why it is derived from the MFT record number rather
 * than from a counter.
 */
/* Whether a name is already something DOS could have stored as it is. */
static int fits_8_3(const char *name)
{
    int stem = 0, ext = 0, dots = 0;
    const char *p;

    for (p = name; *p; p++) {
        if (*p == '.') {
            if (++dots > 1) return 0;
            continue;
        }
        /* Space and the long-name-only characters rule it out. */
        if (*p == ' ' || *p == '+' || *p == ',' || *p == ';' ||
            *p == '=' || *p == '[' || *p == ']')
            return 0;
        if (dots) ext++; else stem++;
    }
    return stem >= 1 && stem <= 8 && ext <= 3;
}

static void synth_short(const char *long_name, uint64_t rec, char *out)
{
    static const char hex[] = "0123456789ABCDEF";
    const char *dot = 0;
    const char *p;
    int n = 0, i;

    /*
     * A name that DOS could already have stored is passed through
     * uppercased rather than mangled. Inventing SUB~0 for a directory
     * called SUB would be wrong in the same way that showing every file
     * as SOMETH~1 is wrong: the alias exists to make an impossible name
     * expressible, not to rename things that were always fine.
     */
    if (fits_8_3(long_name)) {
        for (i = 0; long_name[i] && i < VFS_NAME_LEN - 1; i++)
            out[i] = up(long_name[i]);
        out[i] = 0;
        return;
    }

    for (p = long_name; *p; p++) if (*p == '.') dot = p;

    /* Up to six from the stem, then ~ and a digit from the record. */
    for (p = long_name; *p && (!dot || p < dot) && n < 6; p++) {
        char c = up(*p);
        if (c == ' ') continue;
        out[n++] = c;
    }
    if (!n) out[n++] = 'X';

    out[n++] = '~';
    out[n++] = hex[rec & 0x0F];

    if (dot) {
        out[n++] = '.';
        for (i = 1; i <= 3 && dot[i]; i++) out[n++] = up(dot[i]);
    }
    out[n] = 0;
}

/*
 * Fill a dirent from a $FILE_NAME key. NTFS keeps one $FILE_NAME per
 * namespace, so a file can appear in an index more than once; the Win32
 * name is the one to show and the DOS one is the alias, and when there is
 * no DOS one an alias is synthesised.
 */
static void fill_dirent(const uint8_t *fn, uint64_t rec, uint32_t flags,
                        struct vfs_dirent *out)
{
    /*
     * The name sits at the very end of $FILE_NAME, after the parent
     * reference, four timestamps, two sizes and two flag words: length in
     * CHARACTERS at 0x40, namespace at 0x41, then the UTF-16 itself.
     */
    int chars = fn[0x40];
    int ns    = fn[0x41];

    utf16_name(fn + 0x42, chars, out->long_name, VFS_LONG_LEN);

    if (ns == NS_DOS || ns == NS_WIN32_DOS) {
        int i;
        for (i = 0; i < VFS_NAME_LEN - 1 && out->long_name[i]; i++)
            out->name[i] = up(out->long_name[i]);
        out->name[i] = 0;
    } else {
        synth_short(out->long_name, rec, out->name);
    }

    out->size  = rd64(fn + 0x30);                /* real size, 64 bits */
    out->attr  = (flags & REC_DIRECTORY) ? VFS_ATTR_DIRECTORY : 0;
    out->first = (uint32_t)rec;
    out->mtime = ntfs_unix(rd64(fn + 0x10));     /* altered */
}

/* ------------------------------------------------------------------ */

/*
 * Walk one index node's entries, calling back for each. A node is a run
 * of variable-length entries ending with one that has the last-entry
 * flag; the key is a $FILE_NAME structure.
 */
typedef int (*index_fn)(const uint8_t *key, uint64_t rec, void *ctx);

static int walk_node(const uint8_t *node, uint32_t node_len,
                     index_fn fn, void *ctx)
{
    uint32_t off = rd32(node);           /* first entry, from the header */
    uint32_t used = rd32(node + 4);

    if (used > node_len) used = node_len;

    while (off + 0x10 <= used) {
        const uint8_t *e = node + off;
        uint64_t ref = rd64(e) & 0x0000FFFFFFFFFFFFull;
        uint16_t elen = rd16(e + 8);
        uint16_t klen = rd16(e + 0x0A);
        uint16_t eflags = rd16(e + 0x0C);

        if (!elen) break;

        if (!(eflags & 2) && klen) {
            int r = fn(e + 0x10, ref, ctx);
            if (r) return r;
        }

        if (eflags & 2) break;           /* last entry in this node */
        off += elen;
    }
    return 0;
}

struct find_ctx {
    const char       *want;
    struct vfs_dirent *out;
    int               index;     /* for enumeration */
    int               seen;
    int               found;
    uint32_t          flags;
};

/* NTFS stores the directory flag in the referenced record, not in the
   index entry, so it is filled in by the caller after the record is
   read. Here the entry only supplies the name and the reference. */
static int match_name(const uint8_t *key, uint64_t rec, void *vctx)
{
    struct find_ctx *c = (struct find_ctx *)vctx;
    struct vfs_dirent tmp;

    /*
     * Records below 16 are the volume's own metadata - $MFT, $LogFile,
     * $Bitmap and the rest - and they live in the root directory's index
     * like anything else. Windows hides them and so does this: they are
     * not files anyone asked about, and listing them makes every NTFS
     * root look broken.
     */
    if (rec < 16) return 0;

    fill_dirent(key, rec, 0, &tmp);

    /* The same file appears once per namespace. Showing the DOS alias as
       a separate entry would list everything twice. */
    if (key[0x41] == NS_DOS) return 0;

    if (c->want) {
        if (!fat_name_cmp(tmp.name, c->want) &&
            !fat_name_cmp(tmp.long_name, c->want))
            return 0;
    } else if (c->seen++ != c->index) {
        return 0;
    }

    *c->out = tmp;
    c->found = 1;
    return 1;
}

/*
 * Search a directory record's index. INDEX_ROOT holds the small case
 * entirely; a directory with more entries than fit spills into
 * INDEX_ALLOCATION, which is a non-resident attribute of INDX blocks -
 * each with its own fixups.
 */
static int search_index(struct ntfs_vol *v, const uint8_t *rec,
                        struct find_ctx *ctx)
{
    const uint8_t *root = find_attr(rec, v->record_bytes, AT_INDEX_ROOT);
    const uint8_t *alloc;

    if (root && !root[8]) {              /* resident, as it always is */
        const uint8_t *val = root + rd16(root + 0x14);
        uint32_t vlen = rd32(root + 0x10);

        if (vlen > 0x10 && walk_node(val + 0x10, vlen - 0x10,
                                     match_name, ctx))
            return 1;
    }

    alloc = find_attr(rec, v->record_bytes, AT_INDEX_ALLOCATION);
    if (alloc && alloc[8]) {             /* non-resident, as it must be */
        uint64_t lcn[16], len[16];
        int runs = decode_runs(alloc + rd16(alloc + 0x20),
                               alloc + rd32(alloc + 4), lcn, len, 16);
        uint32_t per = v->index_bytes / v->cluster_bytes;
        int i;

        if (!per) per = 1;

        for (i = 0; i < runs; i++) {
            uint64_t c;

            if (!lcn[i]) continue;       /* sparse */
            for (c = 0; c + per <= len[i]; c += per) {
                if (v->index_bytes > NTFS_MAX_INDEX) return 0;
                if (read_clusters(v, lcn[i] + c, per, g_idx) < 0) continue;

                if (g_idx[0] != 'I' || g_idx[1] != 'N' ||
                    g_idx[2] != 'D' || g_idx[3] != 'X')
                    continue;
                if (apply_fixups(g_idx, v->index_bytes) < 0) continue;

                /* The node header sits at 0x18 in an INDX block, and its
                   offsets are relative to itself. */
                if (walk_node(g_idx + 0x18, v->index_bytes - 0x18,
                              match_name, ctx))
                    return 1;
            }
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */

static int ntfs_mount(struct vfs_mount *m)
{
    uint8_t s[BLK_SECTOR];
    struct ntfs_vol *v;
    int8_t  per_rec, per_idx;
    const uint8_t *data;

    if (g_nvols >= NTFS_MAX_VOLS) return -1;
    if (blk_read(m->dev, 0, 1, s) < 0) return -1;

    if (s[3] != 'N' || s[4] != 'T' || s[5] != 'F' || s[6] != 'S') return -1;

    v = &g_vols[g_nvols];

    if (rd16(s + 0x0B) != BLK_SECTOR) return -1;
    v->sectors_per_cluster = s[0x0D];
    if (!v->sectors_per_cluster || v->sectors_per_cluster > 128) return -1;

    v->cluster_bytes = v->sectors_per_cluster * BLK_SECTOR;
    v->mft_lcn       = rd64(s + 0x30);

    /*
     * A negative "clusters per record" is a power of two in bytes, which
     * is how a 1KB record is expressed on a volume with 4KB clusters.
     * Reading it as unsigned gives an enormous record size and a mount
     * that fails for the wrong reason.
     */
    per_rec = (int8_t)s[0x40];
    per_idx = (int8_t)s[0x44];
    v->record_bytes = (per_rec < 0) ? (1u << (uint32_t)(-per_rec))
                                    : (uint32_t)per_rec * v->cluster_bytes;
    v->index_bytes  = (per_idx < 0) ? (1u << (uint32_t)(-per_idx))
                                    : (uint32_t)per_idx * v->cluster_bytes;

    if (!v->record_bytes || v->record_bytes > NTFS_MAX_RECORD) return -1;
    if (!v->index_bytes  || v->index_bytes  > NTFS_MAX_INDEX)  return -1;

    v->dev = m->dev;

    /*
     * The circular part. Record 0 is $MFT and describes where the MFT
     * lives, but reading it needs to know where the MFT lives - so it is
     * read directly from the LCN the boot sector gives, and its own
     * runlist is what locates every other record.
     */
    v->mft_runs = 1;
    v->mft_run_lcn[0] = v->mft_lcn;
    v->mft_run_len[0] = 1;              /* enough for record 0 */

    if (read_record(v, 0, g_rec) < 0) {
        kprintf("ntfs: $MFT record will not read\n");
        return -1;
    }

    data = find_attr(g_rec, v->record_bytes, AT_DATA);
    if (!data || !data[8]) {
        kprintf("ntfs: $MFT has no non-resident data\n");
        return -1;
    }

    v->mft_runs = decode_runs(data + rd16(data + 0x20),
                              data + rd32(data + 4),
                              v->mft_run_lcn, v->mft_run_len, 16);
    if (v->mft_runs <= 0) return -1;

    /* The root directory is record 5, always. Reading it is the check
       that the runlist and the fixups are both right. */
    if (read_record(v, MFT_RECORD_ROOT, g_rec) < 0) {
        kprintf("ntfs: root directory record will not read\n");
        return -1;
    }

    {
        const uint8_t *lab;
        int i;

        /* $Volume is record 3; its $VOLUME_NAME is attribute 0x60. */
        for (i = 0; i < 11; i++) m->label[i] = 0;
        if (read_record(v, 3, g_idx) == 0) {
            lab = find_attr(g_idx, v->record_bytes, 0x60);
            if (lab && !lab[8]) {
                int chars = (int)(rd32(lab + 0x10) / 2);
                char tmp[VFS_LONG_LEN];

                utf16_name(lab + rd16(lab + 0x14), chars, tmp, VFS_LONG_LEN);
                for (i = 0; i < 11 && tmp[i]; i++) m->label[i] = tmp[i];
                m->label[i] = 0;
            }
        }
    }

    m->priv = v;
    g_nvols++;

    kprintf("ntfs: %s, %u byte records, %u byte index, cluster %u, "
            "%d MFT run(s)\n",
            m->dev->name, v->record_bytes, v->index_bytes,
            v->cluster_bytes, v->mft_runs);
    return 0;
}

/* ------------------------------------------------------------------ */

static int resolve(struct ntfs_vol *v, const char *path,
                   struct vfs_dirent *out)
{
    uint64_t rec = MFT_RECORD_ROOT;
    char component[VFS_LONG_LEN];

    out->name[0] = 0;
    out->long_name[0] = 0;
    out->attr  = VFS_ATTR_DIRECTORY;
    out->size  = 0;
    out->first = (uint32_t)rec;
    out->mtime = 0;       /* the root has no $FILE_NAME to read one from */

    while (*path) {
        struct find_ctx ctx;
        int n = 0;

        while (*path == '\\' || *path == '/') path++;
        if (!*path) break;

        while (*path && *path != '\\' && *path != '/' &&
               n < (int)sizeof(component) - 1)
            component[n++] = *path++;
        component[n] = 0;

        if (read_record(v, rec, g_rec) < 0) return -1;
        if (!(rd16(g_rec + 0x16) & REC_DIRECTORY)) return -1;

        ctx.want = component;
        ctx.out = out;
        ctx.index = 0;
        ctx.seen = 0;
        ctx.found = 0;
        ctx.flags = 0;

        if (!search_index(v, g_rec, &ctx) || !ctx.found) return -1;

        rec = out->first;

        /* The directory flag lives in the referenced record. */
        if (read_record(v, rec, g_rec) == 0) {
            if (rd16(g_rec + 0x16) & REC_DIRECTORY)
                out->attr |= VFS_ATTR_DIRECTORY;
            else
                out->attr &= (uint8_t)~VFS_ATTR_DIRECTORY;
        }

        if (*path && !(out->attr & VFS_ATTR_DIRECTORY)) return -1;
    }
    return 0;
}

static int ntfs_lookup(struct vfs_mount *m, const char *path,
                       struct vfs_dirent *out)
{
    struct ntfs_vol *v = (struct ntfs_vol *)m->priv;
    const uint8_t *data;

    if (resolve(v, path, out) != 0) return -1;

    /*
     * **A FILE'S SIZE IS ITS $DATA'S**, which a lookup reads, rather than
     * the copy in the directory index - refreshed only when the name
     * changes, so a file that grew after it was named reads short. A
     * listing keeps the index's, for the reason readdir gives; an open,
     * which is what comes through here, costs one record more. 21 is
     * what made it matter: a disk image read to a stale length is a
     * volume whose last gigabytes are not there.
     */
    if (!(out->attr & VFS_ATTR_DIRECTORY)
        && read_record(v, out->first, g_rec) >= 0
        && (data = find_attr(g_rec, v->record_bytes, AT_DATA)) != NULL)
        out->size = data[8] ? rd64(data + 0x30) : rd32(data + 0x10);
    return 0;
}

static int ntfs_readdir(struct vfs_mount *m, const char *path, int index,
                        struct vfs_dirent *out)
{
    struct ntfs_vol *v = (struct ntfs_vol *)m->priv;
    struct vfs_dirent dir;
    struct find_ctx ctx;

    if (resolve(v, path, &dir) != 0) return -1;
    if (!(dir.attr & VFS_ATTR_DIRECTORY)) return -1;
    if (read_record(v, dir.first, g_rec) < 0) return -1;

    ctx.want = 0;
    ctx.out = out;
    ctx.index = index;
    ctx.seen = 0;
    ctx.found = 0;
    ctx.flags = 0;

    if (!search_index(v, g_rec, &ctx) || !ctx.found) return -1;

    /* And the directory flag, from the record the entry points at. */
    {
        uint8_t save[NTFS_MAX_RECORD];
        uint32_t i;

        for (i = 0; i < v->record_bytes; i++) save[i] = g_rec[i];
        if (read_record(v, out->first, g_rec) == 0 &&
            (rd16(g_rec + 0x16) & REC_DIRECTORY))
            out->attr |= VFS_ATTR_DIRECTORY;
        for (i = 0; i < v->record_bytes; i++) g_rec[i] = save[i];
    }
    return 0;
}

/* ------------------------------------------------------------------ */

static int ntfs_read(struct vfs_file *f, void *buf, uint32_t len)
{
    struct ntfs_vol *v = (struct ntfs_vol *)f->mount->priv;
    uint8_t *out = (uint8_t *)buf;
    const uint8_t *data;
    uint32_t done = 0;

    if (read_record(v, f->first, g_rec) < 0) return -1;

    data = find_attr(g_rec, v->record_bytes, AT_DATA);
    if (!data) return -1;

    /*
     * A small file lives inside its own MFT record, which is one of the
     * genuinely good ideas in the format: no cluster is allocated and the
     * read costs nothing beyond the record already in hand.
     */
    if (!data[8]) {
        uint32_t vlen = rd32(data + 0x10);
        const uint8_t *val = data + rd16(data + 0x14);
        uint32_t i;

        if (f->pos >= vlen) return 0;
        if (len > vlen - f->pos) len = vlen - f->pos;
        for (i = 0; i < len; i++) out[i] = val[f->pos + i];
        f->pos += len;
        return (int)len;
    }

    {
        /*
         * **A LARGE FILE IS MANY RUNS**, and a disk image of gigabytes
         * on a well-used volume is the case that has them: 32 was the
         * number until 21, and 512 now, static because two arrays of
         * that are eight kilobytes.
         */
        static uint64_t lcn[NTFS_MAX_RUNS], rlen[NTFS_MAX_RUNS];
        int runs = decode_runs(data + rd16(data + 0x20),
                               data + rd32(data + 4), lcn, rlen,
                               NTFS_MAX_RUNS);
        int i;

        while (done < len) {
            uint64_t vcn = f->pos / v->cluster_bytes;
            uint32_t within = f->pos % v->cluster_bytes;
            uint64_t seen = 0;
            int hit = -1;

            for (i = 0; i < runs; i++) {
                if (vcn < seen + rlen[i]) { hit = i; break; }
                seen += rlen[i];
            }
            if (hit < 0) break;

            if (v->cluster_bytes > NTFS_MAX_INDEX) break;

            if (!lcn[hit]) {
                /* Sparse: reads as zeroes, and costs no disk at all. */
                uint32_t chunk = v->cluster_bytes - within;
                uint32_t k;

                if (chunk > len - done) chunk = len - done;
                for (k = 0; k < chunk; k++) out[done + k] = 0;
                done += chunk;
                f->pos += chunk;
                continue;
            }

            /* Whole clusters straight into the caller's buffer, as many
               as the run and the request have - an image read a block
               at a time otherwise costs a cluster read per block. */
            if (!within && len - done >= v->cluster_bytes) {
                uint64_t left = rlen[hit] - (vcn - seen);
                uint32_t want = (len - done) / v->cluster_bytes;

                if (want > left) want = (uint32_t)left;
                if (want > 64) want = 64;
                if (read_clusters(v, lcn[hit] + (vcn - seen), want,
                                  out + done) < 0)
                    break;
                done += want * v->cluster_bytes;
                f->pos += (uint64_t)want * v->cluster_bytes;
                continue;
            }

            if (read_clusters(v, lcn[hit] + (vcn - seen), 1, g_idx) < 0)
                break;

            {
                uint32_t chunk = v->cluster_bytes - within;
                uint32_t k;

                if (chunk > len - done) chunk = len - done;
                for (k = 0; k < chunk; k++) out[done + k] = g_idx[within + k];
                done += chunk;
                f->pos += chunk;
            }
        }
    }

    return (int)done;
}

/*
 * The four write entry points are null, and should stay that way until
 * somebody decides to implement the log file. Writing NTFS without
 * $LOGFILE does not fail a test, it damages a real volume - and a null
 * pointer is a better guarantee than a flag, because there is no path
 * to enable by accident.
 */
const struct vfs_ops g_ntfs_ops = {
    ntfs_mount, ntfs_lookup, ntfs_readdir, ntfs_read,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
};
