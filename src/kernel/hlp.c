/*
 * hlp.c - a Windows 3.1 help file, read. See include/hlp.h.
 *
 * The format is described in `tools/hlpscan.py`, which is where each
 * structure was measured against the forty-one files on the media; this
 * is the same reading in C, and `tools/hlptest.c` holds the two to the
 * same answers.
 */
#include "hlp.h"

#ifndef HLP_HOST
#include "kalloc.h"

void *hlp_alloc(uint32_t n) { return kalloc(n); }
void  hlp_free(void *p)     { if (p) kfree(p); }
#endif

#define FILE_MAGIC  0x00035F3Fu
#define BT_MAGIC    0x293B
#define BLOCK       4096
#define BLOCK_HDR   12
#define INFLATED    0x4000

static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16
         | (uint32_t)p[3] << 24;
}

static void zero(void *p, uint32_t n)
{
    uint8_t *b = (uint8_t *)p;
    while (n--) *b++ = 0;
}

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

static int streq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static void copyn(char *dst, const char *src, int n, int max)
{
    int i;
    if (max <= 0) return;
    for (i = 0; i < n && i < max - 1 && src[i]; i++) dst[i] = src[i];
    dst[i] = 0;
}

/* ---- compressed numbers --------------------------------------------- */

static int32_t comp_long(const uint8_t *b, uint32_t *o)
{
    if (b[*o] & 1) {
        int32_t v = (int32_t)((u32(b + *o) >> 1) - 0x40000000u);
        *o += 4;
        return v;
    }
    {
        int32_t v = (int32_t)(u16(b + *o) >> 1) - 0x4000;
        *o += 2;
        return v;
    }
}

static uint32_t comp_ushort(const uint8_t *b, uint32_t *o)
{
    if (b[*o] & 1) {
        uint32_t v = (uint32_t)u16(b + *o) >> 1;
        *o += 2;
        return v;
    }
    return (uint32_t)b[(*o)++] >> 1;
}

static int32_t comp_short(const uint8_t *b, uint32_t *o)
{
    if (b[*o] & 1) {
        int32_t v = (int32_t)(u16(b + *o) >> 1) - 0x4000;
        *o += 2;
        return v;
    }
    return (int32_t)(b[(*o)++] >> 1) - 0x40;
}

/*
 * LZ77: a flag byte and eight items, a clear bit a literal and a set one
 * a word, its low twelve bits the distance less one and its top four the
 * length less three. A match may overlap what it is copying, so it goes
 * a byte at a time forwards - 12.14's rule for DEFLATE, one format along.
 */
static uint32_t lz77(const uint8_t *src, uint32_t n, uint8_t *out,
                     uint32_t limit)
{
    uint32_t i = 0, o = 0;

    while (i < n && o < limit) {
        int flag = src[i++], bit;

        for (bit = 0; bit < 8 && i < n && o < limit; bit++) {
            if (flag & (1 << bit)) {
                uint32_t w, dist, len;

                if (i + 1 >= n) return o;
                w = (uint32_t)src[i] | (uint32_t)src[i + 1] << 8;
                i += 2;
                dist = (w & 0xFFF) + 1;
                len  = (w >> 12) + 3;
                if (dist > o) return o;         /* a reference before the start */
                while (len-- && o < limit) {
                    out[o] = out[o - dist];
                    o++;
                }
            } else {
                out[o++] = src[i++];
            }
        }
    }
    return o;
}

/* ---- the container -------------------------------------------------- */

struct bt {
    const uint8_t *pages;
    uint16_t       pagesize, root, npages, levels;
    uint32_t       entries;
};

static int internal(const struct hlp *h, uint32_t off, const uint8_t **data,
                    uint32_t *used)
{
    if (off + 9 > h->len) return 0;
    *used = u32(h->d + off + 4);
    if (off + 9 + *used > h->len) return 0;
    *data = h->d + off + 9;
    return 1;
}

static int bt_open(const uint8_t *d, uint32_t len, struct bt *b)
{
    if (len < 38 || u16(d) != BT_MAGIC) return 0;
    b->pagesize = u16(d + 4);
    b->root     = u16(d + 26);
    b->npages   = u16(d + 30);
    b->levels   = u16(d + 32);
    b->entries  = u32(d + 34);
    b->pages    = d + 38;
    if (b->pagesize < 16 || 38u + (uint32_t)b->npages * b->pagesize > len)
        return 0;
    return 1;
}

/* The first leaf: down the leftmost child from the root. */
static int bt_first(const struct bt *b)
{
    int page = b->root, level = b->levels;

    while (level > 1) {
        if (page >= b->npages) return -1;
        page = u16(b->pages + (uint32_t)page * b->pagesize + 4);
        level--;
    }
    return page < b->npages ? page : -1;
}

/*
 * Walking a B-tree's leaves in key order. `next` is called with each
 * entry's bytes and returns how long the entry was, or 0 to stop; the
 * walk ends at the last page or when the callback says so.
 */
typedef uint32_t (*bt_fn)(const uint8_t *e, const uint8_t *end, void *ctx);

static void bt_walk(const struct bt *b, bt_fn fn, void *ctx)
{
    int page = bt_first(b), guard = 0;

    while (page >= 0 && page < b->npages && guard++ < b->npages) {
        const uint8_t *p   = b->pages + (uint32_t)page * b->pagesize;
        const uint8_t *end = p + b->pagesize;
        int n = u16(p + 2), i;
        const uint8_t *e = p + 8;

        for (i = 0; i < n && e < end; i++) {
            uint32_t used = fn(e, end, ctx);
            if (!used) return;
            e += used;
        }
        page = u16(p + 6);
        if (page == 0xFFFF) break;
    }
}

static uint32_t cstrlen(const uint8_t *e, const uint8_t *end)
{
    uint32_t n = 0;
    while (e + n < end && e[n]) n++;
    return n;
}

struct dirfind { const char *name; uint32_t off; int found; };

static uint32_t dir_fn(const uint8_t *e, const uint8_t *end, void *ctx)
{
    struct dirfind *f = (struct dirfind *)ctx;
    uint32_t n = cstrlen(e, end);

    if (e + n + 5 > end) return 0;
    if (streq((const char *)e, f->name)) {
        f->off = u32(e + n + 1);
        f->found = 1;
        return 0;
    }
    return n + 5;
}

const uint8_t *hlp_file(const struct hlp *h, const char *name, uint32_t *len)
{
    const uint8_t *dir, *data;
    uint32_t used;
    struct bt b;
    struct dirfind f;

    if (!internal(h, u32(h->d + 4), &dir, &used)) return NULL;
    if (!bt_open(dir, used, &b)) return NULL;

    f.name = name;
    f.off = 0;
    f.found = 0;
    bt_walk(&b, dir_fn, &f);
    if (!f.found || !internal(h, f.off, &data, &used)) return NULL;
    *len = used;
    return data;
}

/* ---- |SYSTEM, |FONT, |Phrases --------------------------------------- */

/*
 * A startup macro's CreateButton, which is the only one any of the
 * forty-one files has: twenty-eight of twenty-eight are the same
 * Glossary button. Its three arguments are quoted with ", ` and ' in
 * any mixture, and the third holds the other two kinds.
 */
static const char *macro_arg(const char *s, char *out, int max)
{
    int n = 0, depth = 0;
    char open;

    while (*s && *s != '"' && *s != '`' && *s != '\'') s++;
    if (!*s) return NULL;
    open = *s++;
    while (*s) {
        if (open == '"' && *s == '"' && depth == 0) break;
        if (open == '`' && *s == '\'' && depth == 0) break;
        if (open == '\'' && *s == '\'' && depth == 0) break;
        if (*s == '`') depth++;
        else if (*s == '\'' && depth > 0) depth--;
        if (n < max - 1) out[n++] = *s;
        s++;
    }
    out[n] = 0;
    return *s ? s + 1 : s;
}

static void startup_macro(struct hlp *h, const char *m, uint32_t len)
{
    char buf[256];
    const char *s;
    struct hlp_button *b;

    copyn(buf, m, (int)len, (int)sizeof(buf));
    s = buf;
    while (*s == ' ') s++;
    {
        int i;
        const char *cb = "createbutton";
        for (i = 0; cb[i]; i++)
            if (lower((unsigned char)s[i]) != cb[i]) return;
        s += i;
    }
    if (h->nbuttons >= HLP_MAX_BUTTONS) return;
    b = &h->buttons[h->nbuttons];
    if (!(s = macro_arg(s, b->id, (int)sizeof(b->id)))) return;
    if (!(s = macro_arg(s, b->label, (int)sizeof(b->label)))) return;
    if (!macro_arg(s, b->macro, (int)sizeof(b->macro))) return;
    h->nbuttons++;
}

static void read_system(struct hlp *h)
{
    uint32_t len, o;
    const uint8_t *s = hlp_file(h, "|SYSTEM", &len);

    if (!s || len < 12 || u16(s) != 0x036C) return;
    h->version    = u16(s + 2);
    h->compressed = h->version > 16 && (u16(s + 10) & 4);

    /* 3.0's file is a header and the title; 3.1's is typed records. */
    if (h->version <= 16) {
        copyn(h->title, (const char *)s + 12, (int)(len - 12),
              (int)sizeof(h->title));
        return;
    }
    for (o = 12; o + 4 <= len;) {
        uint16_t type = u16(s + o), n = u16(s + o + 2);
        const uint8_t *d = s + o + 4;

        if (o + 4 + n > len) break;
        if (type == 1) copyn(h->title, (const char *)d, n,
                             (int)sizeof(h->title));
        else if (type == 3 && n >= 4) h->contents = u32(d);
        else if (type == 4) startup_macro(h, (const char *)d, n);
        o += 4 + (uint32_t)n;
    }
}

static void read_fonts(struct hlp *h)
{
    uint32_t len, i;
    const uint8_t *f = hlp_file(h, "|FONT", &len);
    uint16_t nf, nd, fo, dof;

    if (!f || len < 8) return;
    nf = u16(f); nd = u16(f + 2); fo = u16(f + 4); dof = u16(f + 6);

    for (i = 0; i < nf && i < HLP_MAX_FACES; i++) {
        if (fo + 20 * (i + 1) > len) break;
        copyn(h->faces[i], (const char *)f + fo + 20 * i, 20,
              (int)sizeof(h->faces[i]));
        h->nfaces++;
    }
    for (i = 0; i < nd && i < HLP_MAX_FONTS; i++) {
        const uint8_t *p = f + dof + 11 * i;

        if (dof + 11 * (i + 1) > len) break;
        h->fonts[i].attr   = p[0];
        h->fonts[i].half   = p[1];
        h->fonts[i].family = p[2];
        h->fonts[i].face   = u16(p + 3);
        h->fonts[i].fg     = (uint32_t)p[5] | (uint32_t)p[6] << 8
                           | (uint32_t)p[7] << 16;
        h->nfonts++;
    }
}

static int read_phrases(struct hlp *h)
{
    uint32_t len, size, i, first;
    const uint8_t *p = hlp_file(h, "|Phrases", &len);
    int n;

    if (!p || len < 8) return 1;
    n    = u16(p);
    size = u32(p + 4);
    if (8u + 2u * (uint32_t)(n + 1) > len || size > 0x100000) return 1;

    h->phr_off = (uint16_t *)hlp_alloc(2u * (uint32_t)(n + 1));
    h->phrases = (uint8_t *)hlp_alloc(size + 1);
    if (!h->phr_off || !h->phrases) return 0;

    first = u16(p + 8);
    for (i = 0; i <= (uint32_t)n; i++)
        h->phr_off[i] = (uint16_t)(u16(p + 8 + 2 * i) - first);
    if (8 + first > len) return 1;
    lz77(p + 8 + first, len - 8 - first, h->phrases, size);
    h->nphr = n;
    return 1;
}

/* A record's text, with each phrase reference expanded. */
static uint32_t expand(const struct hlp *h, const uint8_t *s, uint32_t n,
                       char *out, uint32_t max)
{
    uint32_t i = 0, o = 0;

    while (i < n && o + 1 < max) {
        int c = s[i];

        if (h->nphr && c > 0 && c < 16 && i + 1 < n) {
            uint32_t idx = 256u * (uint32_t)(c - 1) + s[i + 1], k, a, e;

            i += 2;
            if ((idx >> 1) >= (uint32_t)h->nphr) continue;
            a = h->phr_off[idx >> 1];
            e = h->phr_off[(idx >> 1) + 1];
            for (k = a; k < e && o + 1 < max; k++)
                out[o++] = (char)h->phrases[k];
            if ((idx & 1) && o + 1 < max) out[o++] = ' ';
        } else {
            out[o++] = (char)c;
            i++;
        }
    }
    out[o] = 0;
    return o;
}

/* ---- |TOPIC ----------------------------------------------------------- */

/* Where in the stream a topic position is: 0x4000 a block, plus an
   offset that counts the block's twelve-byte header. */
static int32_t at(const struct hlp *h, uint32_t pos)
{
    uint32_t b = pos / INFLATED, r = pos % INFLATED;

    if ((int)b >= h->nblocks || r < BLOCK_HDR) return -1;
    return (int32_t)(h->base[b] + r - BLOCK_HDR);
}

static int read_topics(struct hlp *h)
{
    uint32_t len, nb, b, o;
    const uint8_t *t = hlp_file(h, "|TOPIC", &len);
    int32_t so;
    int cap, block = -1;
    uint32_t chars = 0;

    if (!t || len < BLOCK_HDR) return HLP_NOTHELP;
    nb = (len + BLOCK - 1) / BLOCK;

    h->base   = (uint32_t *)hlp_alloc(4 * nb);
    h->stream = (uint8_t *)hlp_alloc(nb * (h->compressed ? INFLATED : BLOCK));
    if (!h->base || !h->stream) return HLP_NOMEM;

    for (b = 0; b < nb; b++) {
        uint32_t lo = b * BLOCK + BLOCK_HDR;
        uint32_t hi = (b + 1) * BLOCK < len ? (b + 1) * BLOCK : len;

        h->base[b] = h->stream_len;
        if (lo >= hi) continue;
        if (h->compressed) {
            h->stream_len += lz77(t + lo, hi - lo,
                                  h->stream + h->stream_len, INFLATED);
        } else {
            for (o = lo; o < hi; o++) h->stream[h->stream_len++] = t[o];
        }
    }
    h->nblocks = (int)nb;

    /* The records, in the order their links give. */
    cap = 256;
    h->recs = (struct hlp_rec *)hlp_alloc(cap * (uint32_t)sizeof(struct hlp_rec));
    if (!h->recs) return HLP_NOMEM;

    so = at(h, u32(t + 4));
    {
        uint32_t pos = u32(t + 4);

        while (so >= 0 && (uint32_t)so + 21 <= h->stream_len
               && h->nrecs < 200000) {
            const uint8_t *r = h->stream + so;
            uint32_t size = u32(r), l1 = u32(r + 16);
            int32_t  next = (int32_t)u32(r + 12);
            uint8_t  type = r[20];
            struct hlp_rec *rec;

            if (size < 21 || l1 < 21 || l1 > size
                || (uint32_t)so + size > h->stream_len)
                break;

            if (h->nrecs == cap) {
                struct hlp_rec *n2 = (struct hlp_rec *)hlp_alloc(
                    2 * cap * (uint32_t)sizeof(struct hlp_rec));
                int i;
                if (!n2) return HLP_NOMEM;
                for (i = 0; i < cap; i++) n2[i] = h->recs[i];
                hlp_free(h->recs);
                h->recs = n2;
                cap *= 2;
            }

            /*
             * **A TOPIC OFFSET IS 0x8000 A BLOCK PLUS THE PARAGRAPH
             * COUNTS BEFORE IT IN THAT BLOCK** - the count field of each
             * text record, not the length of its text, which differ
             * once phrases are in play. Measured on all forty-one.
             */
            if ((int)(pos / INFLATED) != block) {
                block = (int)(pos / INFLATED);
                chars = 0;
            }
            rec = &h->recs[h->nrecs++];
            rec->at   = (uint32_t)so;
            rec->off  = (uint32_t)block * 0x8000u + chars;
            rec->type = type;
            if (type == 0x20 || type == 0x23) {
                uint32_t q = 0;
                const uint8_t *d1 = r + 21;
                comp_long(d1, &q);
                chars += comp_ushort(d1, &q);
            }

            if (next <= 0) break;
            pos = (uint32_t)next;
            so  = at(h, pos);
        }
    }

    {
        int i, n = 0;
        for (i = 0; i < h->nrecs; i++) if (h->recs[i].type == 2) n++;
        h->topics = (int *)hlp_alloc(4u * (uint32_t)(n ? n : 1));
        if (!h->topics) return HLP_NOMEM;
        for (i = 0; i < h->nrecs; i++)
            if (h->recs[i].type == 2) h->topics[h->ntopics++] = i;
    }
    return h->ntopics ? 0 : HLP_NOTHELP;
}

int hlp_open(struct hlp *h, const uint8_t *data, uint32_t len)
{
    int r;

    zero(h, (uint32_t)sizeof(*h));
    h->d = data;
    h->len = len;

    if (len < 16 || u32(data) != FILE_MAGIC) return HLP_NOTHELP;
    if (u32(data + 12) > len) return HLP_NOTHELP;

    read_system(h);
    if (h->version && h->version < 15) return HLP_VERSION;
    read_fonts(h);
    if (!read_phrases(h)) { hlp_close(h); return HLP_NOMEM; }
    r = read_topics(h);
    if (r < 0) { hlp_close(h); return r; }
    return 1;
}

void hlp_close(struct hlp *h)
{
    hlp_free(h->stream);
    hlp_free(h->base);
    hlp_free(h->recs);
    hlp_free(h->topics);
    hlp_free(h->phrases);
    hlp_free(h->phr_off);
    h->stream = NULL; h->base = NULL; h->recs = NULL; h->topics = NULL;
    h->phrases = NULL; h->phr_off = NULL;
    h->ntopics = h->nrecs = 0;
}

/* ---- finding things --------------------------------------------------- */

uint32_t hlp_hash(const char *s)
{
    uint32_t hv = 0;

    for (; *s; s++) {
        int c = (signed char)*s, v;

        if (c == '!') v = 11;
        else if (c == '.') v = 12;
        else if (c == '_') v = 13;
        else if (c == '0') v = 10;
        else if (c <= 'Z') v = c - 0x30;
        else v = c - 0x50;
        hv = hv * 43u + (uint32_t)v;
    }
    return hv ? hv : 1;
}

struct ctxfind { uint32_t hash, off; };

static uint32_t ctx_fn(const uint8_t *e, const uint8_t *end, void *ctx)
{
    struct ctxfind *f = (struct ctxfind *)ctx;

    if (e + 8 > end) return 0;
    if (u32(e) == f->hash) { f->off = u32(e + 4); return 0; }
    return 8;
}

uint32_t hlp_ctx(const struct hlp *h, uint32_t hash)
{
    uint32_t len;
    const uint8_t *c = hlp_file(h, "|CONTEXT", &len);
    struct bt b;
    struct ctxfind f;

    if (!c || !bt_open(c, len, &b)) return HLP_NONE;
    f.hash = hash;
    f.off = HLP_NONE;
    bt_walk(&b, ctx_fn, &f);
    return f.off;
}

uint32_t hlp_map(const struct hlp *h, uint32_t id)
{
    uint32_t len, i, n;
    const uint8_t *m = hlp_file(h, "|CTXOMAP", &len);

    if (!m || len < 2) return HLP_NONE;
    n = u16(m);
    for (i = 0; i < n && 2 + 8 * (i + 1) <= len; i++)
        if (u32(m + 2 + 8 * i) == id) return u32(m + 6 + 8 * i);
    return HLP_NONE;
}

int hlp_find(const struct hlp *h, uint32_t off, int *rec)
{
    int i, topic = -1, best = -1;

    for (i = 0; i < h->nrecs; i++) {
        if (h->recs[i].off > off) break;
        if (h->recs[i].type == 2) topic = i;
        best = i;
    }
    if (topic < 0) return -1;
    if (rec) *rec = best;
    for (i = 0; i < h->ntopics; i++) if (h->topics[i] == topic) return i;
    return -1;
}

int hlp_topic_recs(const struct hlp *h, int topic, int *first, int *end)
{
    if (topic < 0 || topic >= h->ntopics) return 0;
    *first = h->topics[topic] + 1;
    *end   = topic + 1 < h->ntopics ? h->topics[topic + 1] : h->nrecs;
    return 1;
}

const char *hlp_topic_title(const struct hlp *h, int topic, char *buf,
                            int max)
{
    const uint8_t *r;
    uint32_t size, l1;

    if (max > 0) buf[0] = 0;
    if (topic < 0 || topic >= h->ntopics) return buf;
    r    = h->stream + h->recs[h->topics[topic]].at;
    size = u32(r);
    l1   = u32(r + 16);
    {
        static char tmp[512];
        expand(h, r + l1, size - l1, tmp, (uint32_t)sizeof(tmp));
        copyn(buf, tmp, max, max);
    }
    return buf;
}

/*
 * The topic header's own fields: the position of its non-scrolling
 * region and of its scrolling one. Records from the first to the second
 * are the non-scrolling region; -1 is none.
 */
int hlp_topic_nsr(const struct hlp *h, int topic, int *first, int *end)
{
    const uint8_t *r;
    int32_t ns, sc;
    int i, f, e, a = -1, z = -1;

    if (!hlp_topic_recs(h, topic, &f, &e)) return 0;
    r  = h->stream + h->recs[h->topics[topic]].at + 21;
    ns = (int32_t)u32(r + 16);
    sc = (int32_t)u32(r + 20);
    if (ns == -1) return 0;
    for (i = f; i < e; i++) {
        int32_t s = at(h, (uint32_t)ns);
        if ((int32_t)h->recs[i].at == s) a = i;
        if (sc != -1 && (int32_t)h->recs[i].at == at(h, (uint32_t)sc)) z = i;
    }
    if (a < 0) return 0;
    *first = a;
    *end   = z > a ? z : e;
    return 1;
}

/* ---- keywords --------------------------------------------------------- */

struct kwfind {
    int n, want;
    char *buf;
    int max;
    int count;
    uint32_t data;
    int found;
};

static uint32_t kw_fn(const uint8_t *e, const uint8_t *end, void *ctx)
{
    struct kwfind *f = (struct kwfind *)ctx;
    uint32_t n = cstrlen(e, end);

    if (e + n + 7 > end) return 0;
    if (f->n == f->want) {
        if (f->buf) copyn(f->buf, (const char *)e, (int)n, f->max);
        f->count = u16(e + n + 1);
        f->data  = u32(e + n + 3);
        f->found = 1;
        return 0;
    }
    f->n++;
    return n + 7;
}

int hlp_keywords(const struct hlp *h)
{
    uint32_t len;
    const uint8_t *k = hlp_file(h, "|KWBTREE", &len);
    struct bt b;

    if (!k || !bt_open(k, len, &b)) return 0;
    return (int)b.entries;
}

static int kw_get(const struct hlp *h, int n, struct kwfind *f)
{
    uint32_t len;
    const uint8_t *k = hlp_file(h, "|KWBTREE", &len);
    struct bt b;

    if (!k || !bt_open(k, len, &b)) return 0;
    f->n = 0;
    f->want = n;
    f->found = 0;
    bt_walk(&b, kw_fn, f);
    return f->found;
}

int hlp_keyword(const struct hlp *h, int n, char *buf, int max, int *count)
{
    struct kwfind f;

    f.buf = buf;
    f.max = max;
    if (!kw_get(h, n, &f)) return 0;
    if (count) *count = f.count;
    return 1;
}

uint32_t hlp_keyword_topic(const struct hlp *h, int n, int i)
{
    struct kwfind f;
    uint32_t len;
    const uint8_t *d;

    f.buf = NULL;
    f.max = 0;
    if (!kw_get(h, n, &f) || i < 0 || i >= f.count) return HLP_NONE;
    d = hlp_file(h, "|KWDATA", &len);
    if (!d || f.data + 4u * (uint32_t)(i + 1) > len) return HLP_NONE;
    return u32(d + f.data + 4u * (uint32_t)i);
}

/* ---- a paragraph ------------------------------------------------------ */

static void item(struct hlp_para *p, int kind, const char *s, int len)
{
    struct hlp_item *it;

    if (p->nitems >= HLP_MAX_ITEMS) return;
    it = &p->items[p->nitems++];
    zero(it, (uint32_t)sizeof(*it));
    it->kind = (uint8_t)kind;
    it->s    = s;
    it->len  = (uint16_t)len;
}

/* The text before command i: up to the NUL that ends its segment. */
static const char *segment(struct hlp_para *p, uint32_t *pos, uint32_t tlen,
                           int *len)
{
    const char *s = p->text + *pos;
    int n = 0;

    while (*pos + (uint32_t)n < tlen && s[n]) n++;
    *len = n;
    *pos += (uint32_t)n + 1;
    return s;
}

int hlp_para(const struct hlp *h, int rec, struct hlp_para *p)
{
    const uint8_t *r, *d1;
    uint32_t size, l1, o, n1, tlen, tpos = 0;
    uint16_t flags;
    int bit;

    if (rec < 0 || rec >= h->nrecs || h->recs[rec].type != 0x20) return 0;
    r    = h->stream + h->recs[rec].at;
    size = u32(r);
    l1   = u32(r + 16);
    d1   = r + 21;
    n1   = l1 - 21;

    p->above = p->below = p->lines = p->left = p->right = p->first = 0;
    p->ntabs = p->border = p->nitems = 0;
    tlen = expand(h, r + l1, size - l1, p->text, (uint32_t)sizeof(p->text));

    o = 0;
    comp_long(d1, &o);
    comp_ushort(d1, &o);
    o += 4;
    if (o + 2 > n1) return 0;
    flags = u16(d1 + o);
    o += 2;

    for (bit = 1; bit < 8; bit++) {
        int32_t v;
        if (!(flags & (1 << bit))) continue;
        v = comp_short(d1, &o);
        switch (bit) {
        case 1: p->above = (int16_t)v; break;
        case 2: p->below = (int16_t)v; break;
        case 3: p->lines = (int16_t)v; break;
        case 4: p->left  = (int16_t)v; break;
        case 5: p->right = (int16_t)v; break;
        case 6: p->first = (int16_t)v; break;
        default: break;
        }
    }
    if (flags & 0x100) { p->border = d1[o]; o += 3; }
    if (flags & 0x200) {
        int32_t cnt = comp_short(d1, &o), i;
        for (i = 0; i < cnt && o < n1; i++) {
            uint32_t pos = comp_ushort(d1, &o), type = 0;
            if (pos & 0x4000) type = comp_ushort(d1, &o);
            if (p->ntabs < HLP_MAX_TABS) {
                p->tabs[p->ntabs]    = (int16_t)(pos & 0x3FFF);
                p->tabtype[p->ntabs] = (uint8_t)type;
                p->ntabs++;
            }
        }
    }

    while (o < n1) {
        int c = d1[o++], len;
        const char *seg = segment(p, &tpos, tlen, &len);

        if (len) item(p, HI_TEXT, seg, len);

        switch (c) {
        case 0x80:
            item(p, HI_FONT, NULL, 0);
            p->items[p->nitems - 1].n = u16(d1 + o);
            o += 2;
            break;
        case 0x81: item(p, HI_BREAK, NULL, 0); break;
        case 0x82: item(p, HI_PARA, NULL, 0); break;
        case 0x83: item(p, HI_TAB, NULL, 0); break;
        case 0x89: item(p, HI_HOTEND, NULL, 0); break;
        case 0x8B: item(p, HI_NBSP, NULL, 0); break;
        case 0x8C: item(p, HI_NBHYPHEN, NULL, 0); break;
        case 0xFF: return 1;

        case 0xE2: case 0xE3: case 0xE6: case 0xE7:
            item(p, HI_HOT, NULL, 0);
            p->items[p->nitems - 1].hot   = (c & 1) ? HK_JUMP : HK_POPUP;
            p->items[p->nitems - 1].plain = (c & 4) != 0;
            p->items[p->nitems - 1].hash  = u32(d1 + o);
            o += 4;
            break;

        case 0xC8: case 0xCC: {
            uint32_t n = u16(d1 + o);
            item(p, HI_HOT, (const char *)d1 + o + 2, (int)n);
            p->items[p->nitems - 1].hot   = HK_MACRO;
            p->items[p->nitems - 1].plain = (c == 0xCC);
            o += 2 + n;
            break;
        }

        /*
         * A hotspot to another file: a word length, a type byte, the
         * hash and then the file name - with a window name after a '>'
         * when the target is a secondary window.
         */
        case 0xEA: case 0xEB: case 0xEE: case 0xEF: {
            uint32_t n = u16(d1 + o);
            const uint8_t *q = d1 + o + 2;
            struct hlp_item *it;

            item(p, HI_HOT, n > 5 ? (const char *)q + 5 : "",
                 n > 5 ? (int)cstrlen(q + 5, q + n) : 0);
            it = &p->items[p->nitems - 1];
            it->hot   = (c & 1) ? HK_JUMPFILE : HK_POPUPFILE;
            it->plain = (c & 4) != 0;
            it->hash  = n >= 5 ? u32(q + 1) : 0;
            o += 2 + n;
            break;
        }

        /* A picture: 0x22, a compressed length, and that many bytes and
           one more - the shape all 2,509 on the media have. */
        case 0x86: case 0x87: case 0x88: {
            int32_t sz;
            if (d1[o] != 0x22) return 1;
            o++;
            sz = comp_long(d1, &o);
            if (sz < 0) return 1;
            item(p, HI_PICTURE, NULL, 0);
            o += (uint32_t)sz + 1;
            break;
        }

        default:
            return 1;           /* a command this reader does not know */
        }
    }
    return 1;
}
