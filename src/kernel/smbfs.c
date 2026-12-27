/*
 * smbfs.c - a network share as a drive letter, milestone 42.
 *
 * smb2.c speaks to a server in UTF-16 paths and file handles; the VFS
 * speaks in paths a program spelled, which for a Win16 program are 8.3
 * names. This is the translation, and the one thing in it that is a
 * decision rather than plumbing is the SHORT NAME:
 *
 *   - a server that keeps one gives it in every listing - Samba mangles
 *     one from the long name, Windows has one where 8.3 names are on -
 *     and that is the name used, because it is the name every other DOS
 *     client of that server sees too;
 *   - a name that already fits 8.3 is its own, in capitals;
 *   - anything else is given exFAT's alias (milestone 23): two letters,
 *     four hex digits of the name's hash and the extension, LO2F7B~1.TXT,
 *     which stays the same wherever the file moves in its directory.
 *
 * A path is resolved a component at a time against the parent's listing,
 * matching either name, so `C:\LONGDI~1\README.TXT` and the long spelling
 * File Manager uses both reach the same file. Listings are kept for three
 * seconds - a directory is listed once per component per path otherwise -
 * and forgotten whenever this machine changes anything on the share.
 */

#include "smbfs.h"
#include "smb2.h"
#include "srvsvc.h"
#include "vfs.h"
#include "net.h"
#include "netbrowse.h"
#include "kalloc.h"
#include "timer.h"
#include "fwcfg.h"
#include "serial.h"

#define LIST_KEEP_MS   3000
#define LISTS          4
#define NAME16_MAX     512          /* bytes of UTF-16, 255 characters */
#define PATH16_MAX     2048

struct sent {
    uint32_t noff;                  /* the real name, UTF-16, in the pool */
    uint16_t nlen;
    char     shortn[VFS_NAME_LEN];
    char     longn[VFS_LONG_LEN];
    uint8_t  attr;
    uint8_t  aliased;               /* shortn is an alias made here */
    uint16_t hash;
    uint64_t size;
    int64_t  mtime;
};

struct listing {
    int          used;
    uint32_t     when, lru;
    uint8_t     *key;               /* the directory's real path */
    uint32_t     klen;
    struct sent *e;
    int          n, cap;
    uint8_t     *pool;
    uint32_t     plen, pcap;
};

struct share {
    int               used;
    char              letter;
    char              server[64], share[64];
    uint32_t          ip;
    uint16_t          port;
    struct ntlm       auth;
    struct smb2_conn *c;
    struct listing    lists[LISTS];
    uint32_t          lru;
};

struct sfile {
    struct share *sh;
    uint8_t       fid[16];
};

static struct share g_shares[SMB_MAX_SHARES];

static void copy(void *d, const void *s, uint32_t n)
{
    uint8_t *a = d;
    const uint8_t *b = s;

    while (n--) *a++ = *b++;
}

static void zero(void *d, uint32_t n)
{
    uint8_t *a = d;

    while (n--) *a++ = 0;
}

static int slen(const char *s)
{
    int n = 0;

    while (s[n]) n++;
    return n;
}

static void scopy(char *d, const char *s, int max)
{
    int i;

    for (i = 0; s[i] && i < max - 1; i++) d[i] = s[i];
    d[i] = 0;
}

static uint32_t up16(uint32_t c)
{
    if (c >= 'a' && c <= 'z') return c - 32;
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7) return c - 32;
    return c;
}

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, v); put16(p + 2, v >> 16);
}

static void put64(uint8_t *p, uint64_t v)
{
    put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32));
}

static uint32_t get16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t get32(const uint8_t *p) { return get16(p) | get16(p + 2) << 16; }

static uint64_t get64(const uint8_t *p)
{
    return get32(p) | (uint64_t)get32(p + 4) << 32;
}

static int64_t from_filetime(uint64_t ft)
{
    if (ft < 116444736000000000ull) return 0;
    return (int64_t)((ft - 116444736000000000ull) / 10000000ull);
}

static uint64_t to_filetime(int64_t t)
{
    return (uint64_t)t * 10000000ull + 116444736000000000ull;
}

/* ---- The connection --------------------------------------------------- */

static struct share *by_letter(char letter)
{
    int i;

    if (letter >= 'a' && letter <= 'z') letter -= 32;
    for (i = 0; i < SMB_MAX_SHARES; i++)
        if (g_shares[i].used && g_shares[i].letter == letter)
            return &g_shares[i];
    return NULL;
}

static void forget(struct share *sh)
{
    int i;

    for (i = 0; i < LISTS; i++) {
        struct listing *l = &sh->lists[i];

        if (l->key) kfree(l->key);
        if (l->e) kfree(l->e);
        if (l->pool) kfree(l->pool);
        zero(l, sizeof *l);
    }
}

/* The connection, made again once when the server dropped it - open
   files do not survive that, every other operation does. */
static struct smb2_conn *conn(struct share *sh)
{
    uint32_t st;

    if (sh->c && !smb2_dead(sh->c)) return sh->c;
    if (sh->c) {
        kprintf("smb: %c: connection lost, connecting again\n", sh->letter);
        smb2_disconnect(sh->c);
        sh->c = NULL;
        forget(sh);
    }
    sh->c = smb2_connect(sh->ip, sh->port, sh->server, sh->share, &sh->auth,
                         &st);
    return sh->c;
}

/* ---- Names -------------------------------------------------------------- */

static int dos_char(uint32_t c)
{
    static const char ok[] = "!#$%&'()-@^_`{}~";
    int i;

    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
        || (c >= '0' && c <= '9') || (c >= 0x80 && c <= 0xFF))
        return 1;
    for (i = 0; ok[i]; i++) if (c == (uint32_t)ok[i]) return 1;
    return 0;
}

/* The UTF-16 name as the 1252 string a program gets: what has no 1252
   form is an underscore. */
static void name8(const uint8_t *n16, uint32_t nlen, char *out, int max)
{
    uint32_t i;
    int k = 0;

    for (i = 0; i + 1 < nlen && k < max - 1; i += 2) {
        uint32_t c = get16(n16 + i);

        out[k++] = c < 0x100 && !(c >= 0x80 && c < 0xA0) ? (char)c : '_';
    }
    out[k] = 0;
}

/* Whether NAME already fits 8.3, and its capitals into OUT if it does. */
static int fits83(const char *name, char *out)
{
    int i, base = 0, ext = -1, k = 0;

    if (!name[0] || (name[0] == '.' && name[1] == 0)) return 0;
    for (i = 0; name[i]; i++) {
        uint32_t c = (unsigned char)name[i];

        if (c == '.') {
            if (ext >= 0 || i == 0) return 0;
            ext = 0;
        } else if (!dos_char(c)) {
            return 0;
        } else if (ext >= 0) {
            if (++ext > 3) return 0;
        } else if (++base > 8) {
            return 0;
        }
    }
    if (ext == 0) return 0;                 /* "NAME." */
    for (i = 0; name[i]; i++) out[k++] = (char)up16((unsigned char)name[i]);
    out[k] = 0;
    return 1;
}

/* exFAT's name hash over the name in capitals, as milestone 23 uses. */
static uint32_t name_hash(const uint8_t *n16, uint32_t nlen)
{
    uint32_t h = 0, i;

    for (i = 0; i + 1 < nlen; i += 2) {
        uint32_t c = up16(get16(n16 + i));
        uint8_t b[2] = { (uint8_t)c, (uint8_t)(c >> 8) };
        int j;

        for (j = 0; j < 2; j++)
            h = ((h & 1) ? 0x8000u : 0) + (h >> 1) + b[j], h &= 0xFFFF;
    }
    return h;
}

/* The alias's parts and number, as exfat.c's alias_text: two letters and
   four digits, a tilde and ORD, the extension's first three. */
static void alias(const char *longn, uint32_t hash, uint32_t ord, char *out)
{
    static const char hex[] = "0123456789ABCDEF";
    char base[8], ext[4], num[10];
    int n = slen(longn), dot = -1, i, at = 0, e = 0, nd = 0, keep, k = 0;

    for (i = 0; i < n; i++) if (longn[i] == '.') dot = i;
    for (i = 0; i < (dot < 0 ? n : dot) && at < 2; i++)
        if (dos_char((unsigned char)longn[i]))
            base[at++] = (char)up16((unsigned char)longn[i]);
    for (i = 12; i >= 0; i -= 4) base[at++] = hex[(hash >> i) & 15];
    base[at] = 0;
    if (dot >= 0)
        for (i = dot + 1; i < n && e < 3; i++)
            if (dos_char((unsigned char)longn[i]))
                ext[e++] = (char)up16((unsigned char)longn[i]);
    ext[e] = 0;

    do { num[nd++] = (char)('0' + ord % 10); ord /= 10; } while (ord && nd < 7);
    keep = 8 - 1 - nd;
    for (i = 0; base[i] && k < keep; i++) out[k++] = base[i];
    out[k++] = '~';
    while (nd) out[k++] = num[--nd];
    if (ext[0]) {
        out[k++] = '.';
        for (i = 0; ext[i]; i++) out[k++] = ext[i];
    }
    out[k] = 0;
}

static int same_ci(const char *a, const char *b)
{
    while (*a && *b) {
        if (up16((unsigned char)*a) != up16((unsigned char)*b)) return 0;
        a++; b++;
    }
    return *a == *b;
}

/* A component a program spelled against an entry's real name. */
static int same_real(const char *comp, int clen, const uint8_t *n16,
                     uint32_t nlen)
{
    int i;

    if ((uint32_t)clen * 2 != nlen) return 0;
    for (i = 0; i < clen; i++)
        if (up16((unsigned char)comp[i]) != up16(get16(n16 + 2 * i)))
            return 0;
    return 1;
}

/* ---- Listings ------------------------------------------------------------- */

static int pool_add(struct listing *l, const uint8_t *d, uint32_t n)
{
    if (l->plen + n > l->pcap) {
        uint32_t cap = l->pcap ? l->pcap * 2 : 4096;
        uint8_t *p;

        while (cap < l->plen + n) cap *= 2;
        p = kalloc(cap);
        if (!p) return -1;
        if (l->pool) { copy(p, l->pool, l->plen); kfree(l->pool); }
        l->pool = p;
        l->pcap = cap;
    }
    copy(l->pool + l->plen, d, n);
    l->plen += n;
    return (int)(l->plen - n);
}

/* Every entry of the directory at KEY, its short names chosen. */
static int list_fetch(struct share *sh, struct listing *l, const uint8_t *key,
                      uint32_t klen)
{
    struct smb2_conn *c = conn(sh);
    uint8_t fid[16], *buf;
    int r, i, j, first = 1;

    if (!c) return -1;
    if (smb2_create(c, key, klen, SMB_READ_DATA | SMB_READ_ATTRIBUTES, 0,
                    SMB_OPEN, SMB_DIRECTORY_FILE, fid, NULL) < 0)
        return -1;
    buf = kalloc(65536);
    if (!buf) { smb2_close(c, fid); return -1; }

    l->n = 0;
    l->plen = 0;
    while ((r = smb2_query_dir(c, fid, first, buf, 65536)) > 0) {
        uint32_t at = 0;

        first = 0;
        for (;;) {
            uint32_t next, nlen, snl;
            const uint8_t *e = buf + at;
            struct sent *s;
            int off;

            if (at + 94 > (uint32_t)r) break;
            next = get32(e);
            nlen = get32(e + 60);
            snl = e[68];
            if (at + 94 + nlen > (uint32_t)r || nlen > NAME16_MAX) break;
            if (!(nlen == 2 && e[94] == '.')
                && !(nlen == 4 && e[94] == '.' && e[96] == '.')) {
                if (l->n == l->cap) {
                    int cap = l->cap ? l->cap * 2 : 64;
                    struct sent *ne = kalloc(sizeof *ne * (uint32_t)cap);

                    if (!ne) break;
                    if (l->e) {
                        copy(ne, l->e, sizeof *ne * (uint32_t)l->n);
                        kfree(l->e);
                    }
                    l->e = ne;
                    l->cap = cap;
                }
                off = pool_add(l, e + 94, nlen);
                if (off < 0) break;
                s = &l->e[l->n++];
                zero(s, sizeof *s);
                s->noff = (uint32_t)off;
                s->nlen = (uint16_t)nlen;
                s->attr = (uint8_t)(get32(e + 56) & 0x37);
                s->size = get64(e + 40);
                s->mtime = from_filetime(get64(e + 24));
                name8(e + 94, nlen, s->longn, VFS_LONG_LEN);
                if (snl && snl <= 24)
                    name8(e + 70, snl, s->shortn, VFS_NAME_LEN);
                for (j = 0; s->shortn[j]; j++)
                    s->shortn[j] = (char)up16((unsigned char)s->shortn[j]);
            }
            if (!next) break;
            at += next;
        }
    }
    kfree(buf);
    smb2_close(c, fid);
    if (r < 0) return -1;

    /* The names that fit 8.3 are their own; the rest are given an alias,
       numbered past any name the directory already holds. */
    for (i = 0; i < l->n; i++) {
        char full[NAME16_MAX / 2 + 1];

        if (l->e[i].shortn[0]) continue;
        name8(l->pool + l->e[i].noff, l->e[i].nlen, full, sizeof full);
        fits83(full, l->e[i].shortn);
    }
    for (i = 0; i < l->n; i++) {
        struct sent *s = &l->e[i];
        uint32_t ord = 1;
        char full[NAME16_MAX / 2 + 1];
        int busy;

        if (s->shortn[0]) continue;
        name8(l->pool + s->noff, s->nlen, full, sizeof full);
        s->hash = (uint16_t)name_hash(l->pool + s->noff, s->nlen);
        s->aliased = 1;

        /* ~1 for the first name with these parts, ~2 for the next: the
           names before this one that were aliased with the same parts.
           Then past any name the directory already holds. */
        for (j = 0; j < i; j++) {
            char a0[VFS_NAME_LEN], b0[VFS_NAME_LEN], of[NAME16_MAX / 2 + 1];

            if (!l->e[j].aliased || l->e[j].hash != s->hash) continue;
            name8(l->pool + l->e[j].noff, l->e[j].nlen, of, sizeof of);
            alias(of, l->e[j].hash, 1, a0);
            alias(full, s->hash, 1, b0);
            if (same_ci(a0, b0)) ord++;
        }
        do {
            alias(full, s->hash, ord, s->shortn);
            busy = 0;
            for (j = 0; j < l->n && !busy; j++)
                if (j != i && l->e[j].shortn[0]
                    && same_ci(l->e[j].shortn, s->shortn))
                    busy = 1;
            if (busy) ord++;
        } while (busy && ord < 1000000);
    }

    if (l->key) kfree(l->key);
    l->key = kalloc(klen ? klen : 1);
    if (!l->key) { l->used = 0; return -1; }
    copy(l->key, key, klen);
    l->klen = klen;
    l->used = 1;
    l->when = timer_ms();
    return 0;
}

static int same_key(const struct listing *l, const uint8_t *key, uint32_t klen)
{
    uint32_t i;

    if (l->klen != klen) return 0;
    for (i = 0; i < klen; i++) if (l->key[i] != key[i]) return 0;
    return 1;
}

/* The listing of KEY, kept or fetched; FRESH asks for it again. */
static struct listing *listing(struct share *sh, const uint8_t *key,
                               uint32_t klen, int fresh)
{
    struct listing *l = NULL;
    int i;

    for (i = 0; i < LISTS; i++)
        if (sh->lists[i].used && same_key(&sh->lists[i], key, klen)) {
            l = &sh->lists[i];
            break;
        }
    if (l && (fresh || timer_ms() - l->when > LIST_KEEP_MS)) l->used = 0;
    if (!l || !l->used) {
        if (!l) {
            l = &sh->lists[0];
            for (i = 0; i < LISTS; i++) {
                if (!sh->lists[i].used) { l = &sh->lists[i]; break; }
                if (sh->lists[i].lru < l->lru) l = &sh->lists[i];
            }
        }
        if (list_fetch(sh, l, key, klen) != 0) return NULL;
    }
    l->lru = ++sh->lru;
    return l;
}

static void changed(struct share *sh)
{
    int i;

    for (i = 0; i < LISTS; i++) sh->lists[i].used = 0;
}

/* ---- Paths ------------------------------------------------------------------- */

/*
 * PATH as the server's real path into OUT, a component at a time against
 * each parent's listing. LEAF, when not NULL, gets the last component's
 * entry; a path naming the share's root gives none, and *ROOT is set.
 * PARENT_ONLY resolves all but the last component, which is copied as
 * spelled into *TAIL - what create and rename need.
 */
static int resolve(struct share *sh, const char *path, uint8_t *out,
                   uint32_t *olen, struct sent *leaf, int *root,
                   int parent_only, const char **tail)
{
    uint32_t n = 0;
    const char *p = path;

    if (root) *root = 0;
    while (*p == '\\' || *p == '/') p++;
    if (!*p) {
        *olen = 0;
        if (root) *root = 1;
        return parent_only ? -1 : 0;
    }
    for (;;) {
        const char *e = p;
        int clen, i, last;
        struct listing *l;
        struct sent *hit = NULL;

        while (*e && *e != '\\' && *e != '/') e++;
        clen = (int)(e - p);
        last = !*e || (!e[1] && (*e == '\\' || *e == '/'));
        if (clen == 0) return -1;
        if (last && parent_only) {
            if (tail) *tail = p;
            *olen = n;
            return 0;
        }
        l = listing(sh, out, n, 0);
        if (!l) return -1;
        for (i = 0; i < l->n && !hit; i++) {
            struct sent *s = &l->e[i];
            char comp[VFS_NAME_LEN];
            int k;

            if (clen < VFS_NAME_LEN) {
                for (k = 0; k < clen; k++) comp[k] = p[k];
                comp[k] = 0;
                if (same_ci(comp, s->shortn)) { hit = s; break; }
            }
            if (same_real(p, clen, l->pool + s->noff, s->nlen)) hit = s;
        }
        if (!hit) return -1;
        if (n + 2 + hit->nlen > PATH16_MAX) return -1;
        if (n) { out[n++] = '\\'; out[n++] = 0; }
        copy(out + n, l->pool + hit->noff, hit->nlen);
        n += hit->nlen;
        if (last) {
            if (leaf) *leaf = *hit;
            *olen = n;
            return 0;
        }
        if (!(hit->attr & VFS_ATTR_DIRECTORY)) return -1;
        p = e + 1;
    }
}

/* The parent's real path and the last component, the latter as an
   existing entry's real name when one matches it - so creating over a
   file overwrites it by its own name - or as spelled. */
static int resolve_new(struct share *sh, const char *path, uint8_t *out,
                       uint32_t *olen, struct sent *exists)
{
    const char *tail = NULL;
    uint32_t n;
    int clen, i;
    struct listing *l;

    if (resolve(sh, path, out, &n, NULL, NULL, 1, &tail) != 0 || !tail)
        return -1;
    for (clen = 0; tail[clen] && tail[clen] != '\\' && tail[clen] != '/';)
        clen++;
    if (exists) exists->nlen = 0;
    l = listing(sh, out, n, 0);
    if (l) {
        for (i = 0; i < l->n; i++) {
            struct sent *s = &l->e[i];
            char comp[VFS_NAME_LEN];
            int k, hit = same_real(tail, clen, l->pool + s->noff, s->nlen);

            if (!hit && clen < VFS_NAME_LEN) {
                for (k = 0; k < clen; k++) comp[k] = tail[k];
                comp[k] = 0;
                hit = same_ci(comp, s->shortn);
            }
            if (hit) {
                if (n + 2 + s->nlen > PATH16_MAX) return -1;
                if (n) { out[n++] = '\\'; out[n++] = 0; }
                copy(out + n, l->pool + s->noff, s->nlen);
                *olen = n + s->nlen;
                if (exists) *exists = *s;
                return 0;
            }
        }
    }
    if (n + 2 + (uint32_t)clen * 2 > PATH16_MAX) return -1;
    if (n) { out[n++] = '\\'; out[n++] = 0; }
    for (i = 0; i < clen; i++) {
        out[n++] = (uint8_t)tail[i];
        out[n++] = 0;
    }
    *olen = n;
    return 0;
}

static void fill(const struct sent *s, struct vfs_dirent *out)
{
    zero(out, sizeof *out);
    scopy(out->name, s->shortn, VFS_NAME_LEN);
    scopy(out->long_name, s->longn, VFS_LONG_LEN);
    out->attr = s->attr;
    out->size = s->size;
    out->mtime = s->mtime;
}

/* ---- The driver ---------------------------------------------------------------- */

static uint8_t g_p16[PATH16_MAX], g_q16[PATH16_MAX];

static int smb_mount(struct vfs_mount *m)
{
    (void)m;
    return -1;                      /* only ever by smb_use */
}

static int smb_lookup(struct vfs_mount *m, const char *path,
                      struct vfs_dirent *out)
{
    struct share *sh = m->priv;
    struct sent s;
    uint32_t n;
    int root;

    if (resolve(sh, path, g_p16, &n, &s, &root, 0, NULL) != 0) return -1;
    if (root) {
        zero(out, sizeof *out);
        out->attr = VFS_ATTR_DIRECTORY;
        return 0;
    }
    fill(&s, out);
    return 0;
}

static int smb_readdir(struct vfs_mount *m, const char *path, int index,
                       struct vfs_dirent *out)
{
    struct share *sh = m->priv;
    struct listing *l;
    struct sent s;
    uint32_t n;
    int root;

    if (resolve(sh, path, g_p16, &n, &s, &root, 0, NULL) != 0) return -1;
    if (!root && !(s.attr & VFS_ATTR_DIRECTORY)) return -1;
    l = listing(sh, g_p16, n, index == 0);
    if (!l || index < 0 || index >= l->n) return -1;
    fill(&l->e[index], out);
    return 0;
}

static int smb_open(struct vfs_file *f, const char *path)
{
    struct share *sh = f->mount->priv;
    struct smb2_conn *c = conn(sh);
    struct sfile *h;
    struct smb2_info info;
    uint32_t n, access = SMB_READ_DATA | SMB_READ_ATTRIBUTES;
    struct sent s;

    if (!c || resolve(sh, path, g_p16, &n, &s, NULL, 0, NULL) != 0)
        return -1;
    if (f->writable)
        access |= SMB_WRITE_DATA | SMB_APPEND_DATA | SMB_WRITE_ATTRIBUTES;
    h = kalloc(sizeof *h);
    if (!h) return -1;
    h->sh = sh;
    if (smb2_create(c, g_p16, n, access, 0, SMB_OPEN, SMB_NON_DIRECTORY,
                    h->fid, &info) < 0) {
        kfree(h);
        return -1;
    }
    f->size = info.size;
    f->drv = h;
    return 0;
}

static void smb_release(struct vfs_file *f)
{
    struct sfile *h = f->drv;

    if (!h) return;
    if (h->sh->c && !smb2_dead(h->sh->c)) smb2_close(h->sh->c, h->fid);
    if (f->writable) changed(h->sh);
    kfree(h);
    f->drv = NULL;
}

static int smb_read(struct vfs_file *f, void *buf, uint32_t len)
{
    struct sfile *h = f->drv;
    uint8_t *p = buf;
    uint32_t done = 0;

    if (!h || !h->sh->c) return -1;
    while (done < len) {
        int r = smb2_read(h->sh->c, h->fid, f->pos, p + done, len - done);

        if (r < 0) return done ? (int)done : -1;
        if (r == 0) break;
        done += (uint32_t)r;
        f->pos += (uint32_t)r;
    }
    return (int)done;
}

static int smb_write(struct vfs_file *f, const void *buf, uint32_t len)
{
    struct sfile *h = f->drv;
    const uint8_t *p = buf;
    uint32_t done = 0;

    if (!h || !h->sh->c) return -1;
    while (done < len) {
        int r = smb2_write(h->sh->c, h->fid, f->pos, p + done, len - done);

        if (r <= 0) return done ? (int)done : -1;
        done += (uint32_t)r;
        f->pos += (uint32_t)r;
    }
    if (f->pos > f->size) f->size = f->pos;
    f->dirty = 1;
    return (int)done;
}

/* FileBasicInformation: four times and the attributes; a zero time and
   zero attributes leave those as they are. */
static int set_basic(struct smb2_conn *c, const uint8_t fid[16],
                     uint64_t write_time, uint32_t attr)
{
    uint8_t b[40];

    zero(b, sizeof b);
    put64(b + 16, write_time);
    put32(b + 32, attr);
    return smb2_set_info(c, fid, 4, b, sizeof b);
}

static int smb_flush(struct vfs_file *f)
{
    struct sfile *h = f->drv;

    if (!h || !h->sh->c) return -1;
    if (f->stamp && set_basic(h->sh->c, h->fid, to_filetime(f->stamp), 0) < 0)
        return -1;
    f->dirty = 0;
    return 0;
}

static int smb_truncate(struct vfs_file *f)
{
    struct sfile *h = f->drv;
    uint8_t b[8];

    if (!h || !h->sh->c) return -1;
    put64(b, f->pos);
    if (smb2_set_info(h->sh->c, h->fid, 20, b, 8) < 0) return -1;
    f->size = f->pos;
    f->dirty = 1;
    return 0;
}

static int smb_create(struct vfs_mount *m, const char *path, uint8_t attr,
                      struct vfs_dirent *out)
{
    struct share *sh = m->priv;
    struct smb2_conn *c = conn(sh);
    struct smb2_info info;
    struct sent ex;
    uint8_t fid[16];
    uint32_t n;
    int dir = (attr & VFS_ATTR_DIRECTORY) != 0, i;
    const char *leaf;

    if (!c || resolve_new(sh, path, g_p16, &n, &ex) != 0) return -1;
    if (dir ? smb2_create(c, g_p16, n, SMB_READ_ATTRIBUTES,
                          SMB_ATTR_DIRECTORY, SMB_CREATE, SMB_DIRECTORY_FILE,
                          fid, &info)
            : smb2_create(c, g_p16, n,
                          SMB_READ_DATA | SMB_WRITE_DATA | SMB_READ_ATTRIBUTES,
                          (attr & 0x27) ? (attr & 0x27) : SMB_ATTR_NORMAL,
                          SMB_OVERWRITE_IF, SMB_NON_DIRECTORY, fid, &info))
        return -1;
    smb2_close(c, fid);
    changed(sh);

    zero(out, sizeof *out);
    for (leaf = path, i = 0; path[i]; i++)
        if (path[i] == '\\' || path[i] == '/') leaf = path + i + 1;
    if (ex.nlen) {
        scopy(out->name, ex.shortn, VFS_NAME_LEN);
        scopy(out->long_name, ex.longn, VFS_LONG_LEN);
    } else {
        scopy(out->long_name, leaf, VFS_LONG_LEN);
        if (!fits83(leaf, out->name)) scopy(out->name, "", VFS_NAME_LEN);
    }
    out->attr = dir ? VFS_ATTR_DIRECTORY : (uint8_t)(info.attr & 0x37);
    out->size = 0;
    out->mtime = from_filetime(info.write_time);
    return 0;
}

static int smb_unlink(struct vfs_mount *m, const char *path)
{
    struct share *sh = m->priv;
    struct smb2_conn *c = conn(sh);
    struct sent s;
    uint8_t fid[16];
    uint32_t n;
    int root, dir, r;

    if (!c || resolve(sh, path, g_p16, &n, &s, &root, 0, NULL) != 0 || root)
        return -1;
    /* Marked for deletion by FileDispositionInformation rather than
       opened delete-on-close: a server may take the second and then
       fail it quietly at the close, where a folder that is not empty is
       refused by the first, in so many words. */
    dir = (s.attr & VFS_ATTR_DIRECTORY) != 0;
    if (smb2_create(c, g_p16, n, SMB_DELETE | SMB_READ_ATTRIBUTES, 0,
                    SMB_OPEN, dir ? SMB_DIRECTORY_FILE : SMB_NON_DIRECTORY,
                    fid, NULL) < 0)
        return -1;
    {
        uint8_t yes = 1;

        r = smb2_set_info(c, fid, 13, &yes, 1);
    }
    smb2_close(c, fid);
    changed(sh);
    return r;
}

static int smb_rename(struct vfs_mount *m, const char *from, const char *to)
{
    struct share *sh = m->priv;
    struct smb2_conn *c = conn(sh);
    static uint8_t info[20 + PATH16_MAX];
    struct sent s, ex;
    uint8_t fid[16];
    uint32_t n, tn;
    int root, r;

    if (!c || resolve(sh, from, g_p16, &n, &s, &root, 0, NULL) != 0 || root)
        return -1;
    if (resolve_new(sh, to, g_q16, &tn, &ex) != 0 || ex.nlen) return -1;
    if (smb2_create(c, g_p16, n, SMB_DELETE | SMB_READ_ATTRIBUTES, 0,
                    SMB_OPEN, 0, fid, NULL) < 0)
        return -1;
    zero(info, 20);
    put32(info + 16, tn);
    copy(info + 20, g_q16, tn);
    r = smb2_set_info(c, fid, 10, info, 20 + tn);
    smb2_close(c, fid);
    changed(sh);
    return r;
}

static int smb_setattr(struct vfs_mount *m, const char *path, uint8_t attr)
{
    struct share *sh = m->priv;
    struct smb2_conn *c = conn(sh);
    struct sent s;
    uint8_t fid[16];
    uint32_t n, a;
    int root, r;

    if (!c || resolve(sh, path, g_p16, &n, &s, &root, 0, NULL) != 0 || root)
        return -1;
    if (smb2_create(c, g_p16, n, SMB_WRITE_ATTRIBUTES | SMB_READ_ATTRIBUTES,
                    0, SMB_OPEN, 0, fid, NULL) < 0)
        return -1;
    a = (uint32_t)(attr & 0x27) | (s.attr & VFS_ATTR_DIRECTORY);
    r = set_basic(c, fid, 0, a ? a : SMB_ATTR_NORMAL);
    smb2_close(c, fid);
    changed(sh);
    return r;
}

static int smb_space(struct vfs_mount *m, uint32_t *cluster_bytes,
                     uint32_t *total, uint32_t *avail)
{
    struct share *sh = m->priv;
    struct smb2_conn *c = conn(sh);
    uint8_t fid[16], b[24];
    uint64_t t, a, cb;

    if (!c || smb2_create(c, g_p16, 0, SMB_READ_ATTRIBUTES, 0, SMB_OPEN,
                          SMB_DIRECTORY_FILE, fid, NULL) < 0)
        return -1;
    if (smb2_query_fs(c, fid, 3, b, sizeof b) < 24) {
        smb2_close(c, fid);
        return -1;
    }
    smb2_close(c, fid);
    t = get64(b);
    a = get64(b + 8);
    cb = (uint64_t)get32(b + 16) * get32(b + 20);
    if (!cb || cb > 0x80000000ull) return -1;
    *cluster_bytes = (uint32_t)cb;
    *total = t > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)t;
    *avail = a > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)a;
    return 0;
}

static void smb_unmount(struct vfs_mount *m)
{
    struct share *sh = m->priv;

    if (!sh) return;
    forget(sh);
    smb2_disconnect(sh->c);
    sh->c = NULL;
    zero(&sh->auth, sizeof sh->auth);
    sh->used = 0;
}

const struct vfs_ops g_smb_ops = {
    .mount    = smb_mount,
    .lookup   = smb_lookup,
    .readdir  = smb_readdir,
    .read     = smb_read,
    .write    = smb_write,
    .create   = smb_create,
    .unlink   = smb_unlink,
    .flush    = smb_flush,
    .rename   = smb_rename,
    .space    = smb_space,
    .truncate = smb_truncate,
    .setattr  = smb_setattr,
    .unmount  = smb_unmount,
    .open     = smb_open,
    .release  = smb_release,
};

/* ---- Connecting a letter ---------------------------------------------------------- */

int smb_use(char letter, const char *unc, const char *user,
            const char *password, uint32_t *status)
{
    uint8_t h[16];
    int r;

    ntlm_hash(password, h);
    r = smb_use_hash(letter, unc, user, h, status);
    zero(h, sizeof h);
    return r;
}

int smb_use_hash(char letter, const char *unc, const char *user,
                 const uint8_t hash[16], uint32_t *status)
{
    struct share *sh = NULL;
    const char *p = unc, *bs;
    int i, k;

    *status = NT_MULLION_NO_SERVER;
    if (letter >= 'a' && letter <= 'z') letter -= 32;
    if (letter < 'D' || letter > 'Z' || vfs_by_letter(letter)) return -1;
    for (i = 0; i < SMB_MAX_SHARES; i++)
        if (!g_shares[i].used) { sh = &g_shares[i]; break; }
    if (!sh) return -1;
    zero(sh, sizeof *sh);

    while (*p == '\\' || *p == '/') p++;
    for (k = 0; *p && *p != '\\' && *p != '/' && k < 63; ) sh->server[k++] = *p++;
    sh->server[k] = 0;
    while (*p == '\\' || *p == '/') p++;
    for (k = 0; *p && *p != '\\' && *p != '/' && k < 63; ) sh->share[k++] = *p++;
    sh->share[k] = 0;
    if (!sh->server[0] || !sh->share[0]) {
        *status = NT_BAD_NETWORK_NAME;
        return -1;
    }
    sh->port = 445;
    if (netname_resolve(sh->server, &sh->ip) != 0) {
        kprintf("smb: %s is not a name this network knows\n", sh->server);
        return -1;
    }

    bs = user;
    for (i = 0; user[i]; i++) if (user[i] == '\\') bs = user + i;
    if (bs != user) {
        for (k = 0; user + k < bs && k < 63; k++) sh->auth.domain[k] = user[k];
        sh->auth.domain[k] = 0;
        scopy(sh->auth.user, bs + 1, sizeof sh->auth.user);
    } else {
        scopy(sh->auth.user, user, sizeof sh->auth.user);
    }
    copy(sh->auth.nt_hash, hash, 16);
    sh->auth.have_hash = 1;

    sh->c = smb2_connect(sh->ip, sh->port, sh->server, sh->share, &sh->auth,
                         status);
    if (!sh->c) {
        zero(&sh->auth, sizeof sh->auth);
        return -1;
    }
    sh->used = 1;
    sh->letter = letter;
    {
        char label[12];

        for (k = 0; sh->share[k] && k < 11; k++)
            label[k] = (char)up16((unsigned char)sh->share[k]);
        label[k] = 0;
        if (vfs_mount_net(letter, &g_smb_ops, sh, label,
                          smb2_can_write(sh->c)) != 0) {
            smb2_disconnect(sh->c);
            zero(sh, sizeof *sh);
            *status = NT_MULLION_NO_SERVER;
            return -1;
        }
    }
    *status = NT_SUCCESS;
    return 0;
}

int smb_unuse(char letter)
{
    struct share *sh = by_letter(letter);

    if (!sh) return -1;
    return vfs_unmount(sh->letter);
}

int smb_connection(char letter, char *unc, int max)
{
    struct share *sh = by_letter(letter);
    int n = 0, i;

    if (!sh || max < 4) return 0;
    unc[n++] = '\\'; unc[n++] = '\\';
    for (i = 0; sh->server[i] && n < max - 2; i++) unc[n++] = sh->server[i];
    unc[n++] = '\\';
    for (i = 0; sh->share[i] && n < max - 1; i++) unc[n++] = sh->share[i];
    unc[n] = 0;
    return 1;
}

const char *smb_status_text(uint32_t st)
{
    switch (st) {
    case NT_SUCCESS:             return "Connected.";
    case NT_LOGON_FAILURE:       return "The server did not accept that name "
                                        "and password.";
    case NT_ACCOUNT_DISABLED:    return "That account is switched off on the "
                                        "server.";
    case NT_PASSWORD_EXPIRED:    return "That account's password has run out "
                                        "on the server.";
    case NT_ACCOUNT_RESTRICTION: return "That account may not connect from "
                                        "here, or has no password.";
    case NT_ACCESS_DENIED:       return "The server does not let that account "
                                        "use the share.";
    case NT_BAD_NETWORK_NAME:    return "The server has no share by that name.";
    case NT_MULLION_ENCRYPTED:   return "The share wants its traffic "
                                        "encrypted the older way, SMB 3.0's, "
                                        "which Mullion does not do.";
    case NT_MULLION_BAD_REPLY:   return "The server answered in a way Mullion "
                                        "did not understand.";
    case NT_MULLION_NO_SERVER:   return "No file server answered at that "
                                        "address.";
    default:                     return "The server refused the connection.";
    }
}

/* ------------------------------------------------------------------------- */

/*
 * The boot check, run only when a harness names a share through QEMU's
 * firmware configuration - `opt/mullion/smbtest`, "\\HOST\SHARE USER
 * PASSWORD" - which tools/smbtest.sh does against a Samba server it starts
 * with signing required. It reads what the harness put there, writes,
 * renames and deletes its own, and asks to be refused twice.
 */
static void fill_pattern(uint8_t *b, uint32_t n, uint32_t at)
{
    uint32_t i;

    for (i = 0; i < n; i++) b[i] = (uint8_t)((at + i) * 7 + ((at + i) >> 9));
}

void smb_selftest(void)
{
    static char cfg[160], unc[64], user[32], pass[48], what[16];
    static uint8_t buf[8192];
    struct vfs_file *f;
    struct vfs_dirent de;
    uint32_t ok = 0, st, i, cb, tot, av;
    int k, w, j, found_readme = 0, found_long = 0;
    char *p;
    const uint32_t BIG = 150000;

    if (!fwcfg_str("opt/mullion/smbtest", cfg, sizeof cfg)) return;
    p = cfg;
    for (j = 0; *p && *p != ' ' && j < 63; ) unc[j++] = *p++;
    unc[j] = 0;
    while (*p == ' ') p++;
    for (j = 0; *p && *p != ' ' && j < 31; ) user[j++] = *p++;
    user[j] = 0;
    while (*p == ' ') p++;
    for (j = 0; *p && *p != ' ' && j < 47; ) pass[j++] = *p++;
    pass[j] = 0;
    while (*p == ' ') p++;
    for (j = 0; *p && *p != ' ' && j < 15; ) what[j++] = *p++;
    what[j] = 0;

    if (smb_use('N', unc, user, pass, &st) == 0) ok |= 1;
    else kprintf("smb: check could not connect: %s (%x)\n",
                 smb_status_text(st), st);
    if (ok & 1) {
        struct share *sh = by_letter('N');

        /* Signed, or encrypted when the harness made Samba ask for it. */
        if (same_ci(what, "encrypted") ? smb2_encrypted(sh->c)
                                       : smb2_signing(sh->c)) ok |= 2;
        kprintf("smb: check dialect %x\n", smb2_dialect(sh->c));
    }

    /* With impacket the run is for the share listing alone, its server
       differing from Windows in three of the checks below. */
    if (same_ci(what, "list")) goto listing;

    for (k = 0; (ok & 1) && vfs_readdir("N:\\", k, &de) == 0; k++) {
        if (same_ci(de.name, "README.TXT")) found_readme = 1;
        if (same_ci(de.long_name, "A long file name.txt") && de.name[0]
            && !same_ci(de.name, de.long_name))
            found_long = 1;
    }
    if (found_readme) ok |= 4;
    if (found_long) ok |= 8;

    if (vfs_open("N:\\README.TXT", &f) == 0) {
        static const char want[] = "Mullion SMB check\r\n";
        int r = vfs_read(f, buf, sizeof buf);

        if (r == (int)sizeof want - 1) {
            for (j = 0; j < r && buf[j] == (uint8_t)want[j]; j++) ;
            if (j == r) ok |= 16;
        }
        vfs_close(f);
    }

    /* The long name by its alias and by itself. */
    for (k = 0; vfs_readdir("N:\\", k, &de) == 0; k++)
        if (same_ci(de.long_name, "A long file name.txt")) break;
    if (de.name[0]) {
        char path[32] = "N:\\";

        scopy(path + 3, de.name, sizeof path - 3);
        if (vfs_open(path, &f) == 0) {
            if (f->size == 5) ok |= 32;
            vfs_close(f);
        }
    }

    /* A file larger than one read, written, closed and read back. */
    if (vfs_create("N:\\NEWFILE.DAT", &f) == 0) {
        for (i = 0, w = 0; i < BIG; i += sizeof buf) {
            uint32_t n = BIG - i < sizeof buf ? BIG - i : sizeof buf;

            fill_pattern(buf, n, i);
            if (vfs_write(f, buf, n) != (int)n) w = -1;
        }
        vfs_close(f);
        if (w == 0 && vfs_open("N:\\NEWFILE.DAT", &f) == 0) {
            int good = f->size == BIG;
            static uint8_t want[8192];

            for (i = 0; good && i < BIG; i += sizeof buf) {
                uint32_t n = BIG - i < sizeof buf ? BIG - i : sizeof buf;

                fill_pattern(want, n, i);
                if (vfs_read(f, buf, n) != (int)n) good = 0;
                for (j = 0; good && j < (int)n; j++)
                    if (buf[j] != want[j]) good = 0;
            }
            if (good) ok |= 64;
            vfs_close(f);
        }
    }

    if (vfs_rename("N:\\NEWFILE.DAT", "N:\\RENAMED.DAT") == 0
        && vfs_stat("N:\\NEWFILE.DAT", &de) != 0
        && vfs_stat("N:\\RENAMED.DAT", &de) == 0 && de.size == BIG)
        ok |= 128;

    if (vfs_mkdir("N:\\SUBDIR") == 0 && vfs_create("N:\\SUBDIR\\IN.TXT", &f) == 0) {
        vfs_write(f, "x", 1);
        vfs_close(f);
        if (vfs_stat("N:\\SUBDIR\\IN.TXT", &de) == 0 && de.size == 1
            && vfs_unlink("N:\\SUBDIR") != 0        /* not empty */
            && vfs_unlink("N:\\SUBDIR\\IN.TXT") == 0
            && vfs_unlink("N:\\SUBDIR") == 0
            && vfs_stat("N:\\SUBDIR", &de) != 0)
            ok |= 256;
    }

    if (vfs_space('N', &cb, &tot, &av) == 0 && cb && tot && av <= tot)
        ok |= 512;

    if (vfs_setattr("N:\\RENAMED.DAT", VFS_ATTR_READONLY) == 0
        && vfs_stat("N:\\RENAMED.DAT", &de) == 0
        && (de.attr & VFS_ATTR_READONLY)
        && vfs_setattr("N:\\RENAMED.DAT", 0) == 0
        && vfs_stat("N:\\RENAMED.DAT", &de) == 0
        && !(de.attr & VFS_ATTR_READONLY))
        ok |= 1024;

    if (vfs_unlink("N:\\RENAMED.DAT") == 0
        && vfs_stat("N:\\RENAMED.DAT", &de) != 0)
        ok |= 2048;

    if (smb_use('O', unc, user, "not-the-password", &st) != 0
        && st == NT_LOGON_FAILURE)
        ok |= 4096;
    else if (st == NT_SUCCESS)
        smb_unuse('O');
    {
        char bad[80];
        int n = 0;

        for (j = 0; unc[j] && n < 60; j++) bad[n++] = unc[j];
        for (j = 0; "NOSUCH"[j]; j++) bad[n++] = "NOSUCH"[j];
        bad[n] = 0;
        if (smb_use('O', bad, user, pass, &st) != 0
            && st == NT_BAD_NETWORK_NAME)
            ok |= 8192;
        else if (st == NT_SUCCESS)
            smb_unuse('O');
    }

    /*
     * What the server shares, through SRVSVC on its IPC$ pipe - asked
     * only when the harness says "list", because Samba's RPC helper
     * cannot make its sockets under WSL and Samba's own client lists
     * nothing there either. tools/smbtest.sh asks impacket's server.
     */
listing:
    if ((ok & 1) && same_ci(what, "list")) {
        struct share *sh = by_letter('N');
        static struct srvsvc_share list[8];
        struct ntlm a = sh->auth;
        int n = srvsvc_shares(sh->ip, sh->port, sh->server, &a, list, 8,
                              &st), hit = 0;

        for (j = 0; j < n; j++)
            if (same_ci(list[j].name, "TEST")) hit = 1;
        kprintf("smb: share listing selftest %s, %d share(s) on %s\n",
                hit ? "OK" : "WRONG", n, sh->server);
    }

    if ((ok & 1) && smb_unuse('N') == 0 && !vfs_by_letter('N'))
        ok |= 16384;
    if (same_ci(what, "list")) return;

    kprintf("smb: selftest %s, %u of 32767\n", ok == 32767 ? "OK" : "WRONG",
            ok);
}
