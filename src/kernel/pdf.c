/*
 * A PDF document, built in memory - see pdf.h.
 *
 * **THE FILE IS WRITTEN AT THE END, AND NUMBERED THEN.** A page's drawing
 * commands are compressed the moment the page ends and kept; fonts and
 * images are remembered as they are first used; and pdf_finish lays the
 * objects out in one order whose numbers are known before any is
 * written - the catalogue, the page tree, each page beside its contents,
 * then three objects a font and one an image - so no reference ever has
 * to be patched afterwards.
 *
 * PDF 1.4, because it is the oldest version every reader takes and
 * nothing here needs more: no object streams, no transparency, a classic
 * cross-reference table.
 *
 * **A FONT IS EMBEDDED AS A SUBSET**, a TrueType FontFile2 with WinAnsi
 * encoding and its own widths for codes 32 to 255, holding the outlines
 * of the codes the document drew and none of the rest - see
 * font_subset. Whole, Liberation Sans alone made a one-line letter two
 * hundred kilobytes.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#include "pdf.h"
#include "ttf.h"
#include "t1.h"
#include "deflate.h"
#include "image.h"
#include "kalloc.h"
#include "serial.h"

#define PDF_MAX_FONTS 48

/* The kernel has no C library, so it copies and clears for itself. */
static void mcopy(void *d, const void *s, uint32_t n)
{
    uint8_t *dp = d;
    const uint8_t *sp = s;

    while (n--) *dp++ = *sp++;
}

static void mzero(void *d, uint32_t n)
{
    uint8_t *dp = d;

    while (n--) *dp++ = 0;
}

struct buf {
    uint8_t *p;
    uint32_t n, cap;
    int      bad;
};

struct pdfpage {
    uint8_t *data;
    uint32_t len;
};

struct pdfimg {
    uint8_t *data;
    uint32_t len;
    int      w, h;
    long     key;
};

struct pdffont {
    const struct ttf *face;
    int      family, style;
    int      widths[224];          /* codes 32..255, thousandths of an em */
    uint8_t  used[32];             /* which codes were drawn, a bit each */
};

struct pdf {
    int w, h, dpi;
    struct buf content;
    int in_page;

    struct pdfpage *pages;
    int npages, cap_pages;

    struct pdfimg *imgs;
    int nimgs, cap_imgs;

    struct pdffont fonts[PDF_MAX_FONTS];
    int nfonts;
    int bad;
};

/* ------------------------------------------------------------------ */
/* A growable buffer, and numbers without floating point               */
/* ------------------------------------------------------------------ */

static void bput(struct buf *b, const void *data, uint32_t len)
{
    if (b->bad) return;
    if (b->n + len > b->cap) {
        uint32_t cap = b->cap ? b->cap : 4096;
        uint8_t *np;

        while (cap < b->n + len) cap *= 2;
        np = kalloc(cap);
        if (!np) { b->bad = 1; return; }
        if (b->n) mcopy(np, b->p, b->n);
        if (b->p) kfree(b->p);
        b->p = np;
        b->cap = cap;
    }
    mcopy(b->p + b->n, data, len);
    b->n += len;
}

static void bstr(struct buf *b, const char *s)
{
    uint32_t n = 0;

    while (s[n]) n++;
    bput(b, s, n);
}

static void bint(struct buf *b, long v)
{
    char t[24];
    int i = sizeof t;
    unsigned long u = v < 0 ? (unsigned long)-v : (unsigned long)v;

    do { t[--i] = (char)('0' + u % 10); u /= 10; } while (u);
    if (v < 0) t[--i] = '-';
    bput(b, t + i, (uint32_t)(sizeof t - i));
}

/* A number in thousandths, written with as few decimals as it needs. */
static void bfix(struct buf *b, long v)
{
    long whole, frac;
    char t[4];
    int n = 3;

    if (v < 0) { bput(b, "-", 1); v = -v; }
    whole = v / 1000;
    frac = v % 1000;
    bint(b, whole);
    if (!frac) return;
    t[0] = (char)('0' + frac / 100);
    t[1] = (char)('0' + frac / 10 % 10);
    t[2] = (char)('0' + frac % 10);
    while (n > 0 && t[n - 1] == '0') n--;
    bput(b, ".", 1);
    bput(b, t, (uint32_t)n);
}

static void bsp(struct buf *b) { bput(b, " ", 1); }

static void bfree(struct buf *b)
{
    if (b->p) kfree(b->p);
    b->p = NULL;
    b->n = b->cap = 0;
    b->bad = 0;
}

/* A colour channel 0..255 as a fraction, in thousandths. */
static long chan(int v) { return (long)v * 1000 / 255; }

/* ------------------------------------------------------------------ */
/* The document                                                        */
/* ------------------------------------------------------------------ */

struct pdf *pdf_new(int w_px, int h_px, int dpi)
{
    struct pdf *p = kalloc(sizeof *p);

    if (!p) return NULL;
    mzero(p, sizeof *p);
    p->w = w_px;
    p->h = h_px;
    p->dpi = dpi > 0 ? dpi : 300;
    return p;
}

void pdf_free(struct pdf *p)
{
    int i;

    if (!p) return;
    bfree(&p->content);
    for (i = 0; i < p->npages; i++) if (p->pages[i].data) kfree(p->pages[i].data);
    for (i = 0; i < p->nimgs; i++) if (p->imgs[i].data) kfree(p->imgs[i].data);
    if (p->pages) kfree(p->pages);
    if (p->imgs) kfree(p->imgs);
    kfree(p);
}

int pdf_pages(const struct pdf *p) { return p ? p->npages : 0; }

/* Points per device pixel, and the page's height in points, both in
   thousandths: 72/300 is 0.24. */
static long scale1000(const struct pdf *p) { return 72000L / p->dpi; }
static long pts1000(const struct pdf *p, int px)
{
    return (long)((int64_t)px * 72000 / p->dpi);
}

int pdf_page_begin(struct pdf *p)
{
    if (!p || p->in_page) return -1;
    bfree(&p->content);
    p->in_page = 1;
    /* Device pixels from here on, y down the page as GDI has it. */
    bstr(&p->content, "q ");
    bfix(&p->content, scale1000(p));
    bstr(&p->content, " 0 0 -");
    bfix(&p->content, scale1000(p));
    bstr(&p->content, " 0 ");
    bfix(&p->content, pts1000(p, p->h));
    bstr(&p->content, " cm\n");
    return 0;
}

void pdf_page_discard(struct pdf *p)
{
    if (!p || !p->in_page) return;
    bfree(&p->content);
    p->in_page = 0;
}

int pdf_page_end(struct pdf *p)
{
    struct pdfpage pg;
    uint32_t cap, n;

    if (!p || !p->in_page) return -1;
    bstr(&p->content, "Q\n");
    p->in_page = 0;
    if (p->content.bad) { p->bad = 1; return -1; }

    cap = zlib_bound(p->content.n);
    pg.data = kalloc(cap);
    if (!pg.data) { p->bad = 1; return -1; }
    n = zlib_compress(p->content.p, p->content.n, pg.data, cap);
    if (!n) { kfree(pg.data); p->bad = 1; return -1; }
    pg.len = n;

    if (p->npages == p->cap_pages) {
        int nc = p->cap_pages ? p->cap_pages * 2 : 8;
        struct pdfpage *np = kalloc(sizeof *np * nc);

        if (!np) { kfree(pg.data); p->bad = 1; return -1; }
        if (p->npages) mcopy(np, p->pages, sizeof *np * p->npages);
        if (p->pages) kfree(p->pages);
        p->pages = np;
        p->cap_pages = nc;
    }
    p->pages[p->npages++] = pg;
    bfree(&p->content);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Graphics                                                            */
/* ------------------------------------------------------------------ */

static struct buf *cs(struct pdf *p) { return &p->content; }

static void pt(struct pdf *p, int x, int y)
{
    bint(cs(p), x); bsp(cs(p));
    bint(cs(p), y); bsp(cs(p));
}

void pdf_save(struct pdf *p)    { bstr(cs(p), "q\n"); }
void pdf_restore(struct pdf *p) { bstr(cs(p), "Q\n"); }

static void color(struct pdf *p, COLORREF c, const char *op)
{
    bfix(cs(p), chan(GetRValue(c))); bsp(cs(p));
    bfix(cs(p), chan(GetGValue(c))); bsp(cs(p));
    bfix(cs(p), chan(GetBValue(c))); bsp(cs(p));
    bstr(cs(p), op);
}

void pdf_fill_color(struct pdf *p, COLORREF c)   { color(p, c, "rg\n"); }
void pdf_stroke_color(struct pdf *p, COLORREF c) { color(p, c, "RG\n"); }

void pdf_line_width(struct pdf *p, int px)
{
    bint(cs(p), px < 0 ? 0 : px);
    bstr(cs(p), " w\n");
}

void pdf_dash(struct pdf *p, const int *pattern, int n)
{
    int i, dots = n > 0;

    bstr(cs(p), "[");
    for (i = 0; i < n; i++) {
        if (i) bsp(cs(p));
        bint(cs(p), pattern[i]);
        if (i % 2 == 0 && pattern[i] > 1) dots = 0;
    }
    bstr(cs(p), "] 0 d ");
    bstr(cs(p), dots ? "1 J\n" : "0 J\n");
}

void pdf_move(struct pdf *p, int x, int y) { pt(p, x, y); bstr(cs(p), "m\n"); }
void pdf_line(struct pdf *p, int x, int y) { pt(p, x, y); bstr(cs(p), "l\n"); }

void pdf_curve(struct pdf *p, int x1, int y1, int x2, int y2, int x3, int y3)
{
    pt(p, x1, y1); pt(p, x2, y2); pt(p, x3, y3);
    bstr(cs(p), "c\n");
}

void pdf_rect(struct pdf *p, int x, int y, int w, int h)
{
    pt(p, x, y); pt(p, w, h);
    bstr(cs(p), "re\n");
}

void pdf_close(struct pdf *p) { bstr(cs(p), "h\n"); }

void pdf_paint(struct pdf *p, int how)
{
    int eo = (how & PDF_EVENODD) != 0;

    switch (how & (PDF_FILL | PDF_STROKE)) {
    case PDF_FILL:              bstr(cs(p), eo ? "f*\n" : "f\n"); break;
    case PDF_STROKE:            bstr(cs(p), "S\n"); break;
    case PDF_FILL | PDF_STROKE: bstr(cs(p), eo ? "B*\n" : "B\n"); break;
    default:                    bstr(cs(p), "n\n"); break;
    }
}

void pdf_clip(struct pdf *p, int evenodd)
{
    bstr(cs(p), evenodd ? "W* n\n" : "W n\n");
}

/* 0.5523: how far along each tangent a quarter circle's control points
   sit, as a fraction of the radius. */
void pdf_ellipse(struct pdf *p, int l, int t, int r, int b)
{
    int cx = (l + r) / 2, cy = (t + b) / 2;
    int rx = (r - l) / 2, ry = (b - t) / 2;
    int kx = rx * 5523 / 10000, ky = ry * 5523 / 10000;

    pdf_move(p, cx + rx, cy);
    pdf_curve(p, cx + rx, cy + ky, cx + kx, cy + ry, cx, cy + ry);
    pdf_curve(p, cx - kx, cy + ry, cx - rx, cy + ky, cx - rx, cy);
    pdf_curve(p, cx - rx, cy - ky, cx - kx, cy - ry, cx, cy - ry);
    pdf_curve(p, cx + kx, cy - ry, cx + rx, cy - ky, cx + rx, cy);
    pdf_close(p);
}

/* ------------------------------------------------------------------ */
/* Fonts and text                                                      */
/* ------------------------------------------------------------------ */

static int font_index(struct pdf *p, const struct tfont *t)
{
    const struct ttf *f = (const struct ttf *)t->face;
    int i, c;

    if (!f) return -1;
    for (i = 0; i < p->nfonts; i++)
        if (p->fonts[i].face == f) return i;
    if (p->nfonts == PDF_MAX_FONTS) return -1;

    i = p->nfonts++;
    p->fonts[i].face = f;
    p->fonts[i].family = t->family;
    p->fonts[i].style = t->style;
    for (c = 32; c < 256; c++) {
        uint16_t g = tfont_glyph_index(f, (uint8_t)c);

        p->fonts[i].widths[c - 32] = f->units_per_em
            ? ttf_advance(f, g) * 1000 / f->units_per_em : 0;
    }
    return i;
}

static void text_byte(struct buf *b, uint8_t c)
{
    if (c == '(' || c == ')' || c == '\\') {
        char e[2] = { '\\', (char)c };
        bput(b, e, 2);
    } else if (c < 32 || c > 126) {
        char e[4] = { '\\', (char)('0' + (c >> 6)), (char)('0' + (c >> 3 & 7)),
                      (char)('0' + (c & 7)) };
        bput(b, e, 4);
    } else {
        bput(b, &c, 1);
    }
}

/*
 * **EVERY GLYPH GOES WHERE GDI PUT IT.** The em is a whole number of
 * device pixels and so is each advance GDI measured with; the font's own
 * widths are finer. So each glyph's TJ adjustment is the difference,
 * computed from running totals rather than glyph by glyph, which keeps
 * the rounding from adding up along a line: the PDF's glyph positions
 * are a program's own layout to within a thousandth of an em.
 */
void pdf_text(struct pdf *p, const struct tfont *t, int x, int base,
              const uint8_t *s, int n, const int *adv)
{
    int fi = font_index(p, t), i, open = 0;
    long nat = 0, want = 0, adj_done = 0;
    struct buf *b = cs(p);

    if (fi < 0 || n <= 0 || t->px <= 0) return;
    bstr(b, "BT /F");
    bint(b, fi);
    bsp(b);
    bint(b, t->px);
    bstr(b, " Tf 1 0 0 -1 ");
    pt(p, x, base);
    bstr(b, "Tm [");

    for (i = 0; i < n; i++) {
        long adj;

        if (!open) { bput(b, "(", 1); open = 1; }
        text_byte(b, s[i]);
        p->fonts[fi].used[s[i] >> 3] |= (uint8_t)(1 << (s[i] & 7));
        if (i == n - 1) break;
        nat  += s[i] >= 32 ? p->fonts[fi].widths[s[i] - 32] : 0;
        want += adv[i];
        /* thousandths of an em the pen must be held back by, so far */
        adj = nat - (want * 1000 + t->px / 2) / t->px;
        if (adj != adj_done) {
            bput(b, ")", 1);
            open = 0;
            bint(b, adj - adj_done);
            adj_done = adj;
        }
    }
    if (open) bput(b, ")", 1);
    bstr(b, "] TJ ET\n");
}

/* ------------------------------------------------------------------ */
/* Images                                                              */
/* ------------------------------------------------------------------ */

int pdf_image(struct pdf *p, int w, int h, const uint8_t *rgb,
              int x, int y, int dw, int dh, long key)
{
    struct pdfimg im;
    uint32_t raw = (uint32_t)w * (uint32_t)h * 3, cap;
    int k;

    if (!p || w <= 0 || h <= 0 || !rgb) return -1;
    cap = zlib_bound(raw);
    im.data = kalloc(cap);
    if (!im.data) return -1;
    im.len = zlib_compress(rgb, raw, im.data, cap);
    if (!im.len) { kfree(im.data); return -1; }
    im.w = w;
    im.h = h;
    im.key = key;

    if (p->nimgs == p->cap_imgs) {
        int nc = p->cap_imgs ? p->cap_imgs * 2 : 16;
        struct pdfimg *np = kalloc(sizeof *np * nc);

        if (!np) { kfree(im.data); return -1; }
        if (p->nimgs) mcopy(np, p->imgs, sizeof *np * p->nimgs);
        if (p->imgs) kfree(p->imgs);
        p->imgs = np;
        p->cap_imgs = nc;
    }
    k = p->nimgs++;
    p->imgs[k] = im;

    bstr(cs(p), "q ");
    bint(cs(p), dw);
    bstr(cs(p), " 0 0 ");
    bint(cs(p), -dh);
    bsp(cs(p));
    pt(p, x, y + dh);
    bstr(cs(p), "cm /I");
    bint(cs(p), k);
    bstr(cs(p), " Do Q\n");
    return 0;
}

/* ------------------------------------------------------------------ */
/* The file                                                            */
/* ------------------------------------------------------------------ */

static int rd16s(const uint8_t *q) { return (int16_t)((q[0] << 8) | q[1]); }

/* ------------------------------------------------------------------ */
/* Subsetting                                                          */
/* ------------------------------------------------------------------ */

/*
 * **A SUBSET KEEPS EVERY GLYPH'S PLACE AND EMPTIES THE ONES NOT DRAWN.**
 * The glyph numbers stay what they were, so the cmap and the horizontal
 * metrics are copied unchanged and are still right; only glyf shrinks,
 * which is where nearly all of a font is. A composite glyph - an
 * accented letter built from two others - keeps its components. Of the
 * other tables, the ones a reader drawing a simple WinAnsi font never
 * consults are left out: layout, kerning, device metrics, signatures,
 * and the glyph names, post going down to its format 3 header.
 */
static uint32_t be32(const uint8_t *q)
{
    return ((uint32_t)q[0] << 24) | ((uint32_t)q[1] << 16) |
           ((uint32_t)q[2] << 8) | q[3];
}

static void wbe16(uint8_t *q, uint32_t v)
{
    q[0] = (uint8_t)(v >> 8); q[1] = (uint8_t)v;
}

static void wbe32(uint8_t *q, uint32_t v)
{
    q[0] = (uint8_t)(v >> 24); q[1] = (uint8_t)(v >> 16);
    q[2] = (uint8_t)(v >> 8);  q[3] = (uint8_t)v;
}

/* Where glyph `g` is in glyf and how long, or a length of nought. */
static uint32_t glyph_at(const struct ttf *t, uint16_t g, uint32_t *len)
{
    const uint8_t *l = t->data + t->loca;
    uint32_t a, b;

    *len = 0;
    if (g >= t->num_glyphs) return 0;
    if (t->long_loca) {
        if ((uint32_t)(g + 2) * 4 > t->loca_len) return 0;
        a = be32(l + g * 4); b = be32(l + g * 4 + 4);
    } else {
        if ((uint32_t)(g + 2) * 2 > t->loca_len) return 0;
        a = 2u * ((l[g * 2] << 8) | l[g * 2 + 1]);
        b = 2u * ((l[g * 2 + 2] << 8) | l[g * 2 + 3]);
    }
    if (b <= a || b > t->glyf_len) return 0;
    *len = b - a;
    return a;
}

static void keep_glyph(const struct ttf *t, uint8_t *keep, uint16_t g, int depth)
{
    uint32_t len, at, o;
    const uint8_t *q;

    if (g >= t->num_glyphs || (keep[g >> 3] & (1 << (g & 7)))) return;
    keep[g >> 3] |= (uint8_t)(1 << (g & 7));
    at = glyph_at(t, g, &len);
    if (len < 10 || depth > 8) return;
    q = t->data + t->glyf + at;
    if ((int16_t)((q[0] << 8) | q[1]) >= 0) return;    /* simple */

    for (o = 10; o + 4 <= len; ) {
        uint32_t flags = (uint32_t)(q[o] << 8) | q[o + 1];

        keep_glyph(t, keep, (uint16_t)((q[o + 2] << 8) | q[o + 3]), depth + 1);
        o += 4 + ((flags & 0x0001) ? 4 : 2);
        if (flags & 0x0008) o += 2;
        else if (flags & 0x0040) o += 4;
        else if (flags & 0x0080) o += 8;
        if (!(flags & 0x0020)) break;
    }
}

static int tag_is(const char *a, const char *b)
{
    return a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == b[3];
}

static uint32_t sum32(const uint8_t *q, uint32_t len)
{
    uint32_t s = 0, i;

    for (i = 0; i + 4 <= len; i += 4) s += be32(q + i);
    if (i < len) {
        uint8_t last[4] = { 0, 0, 0, 0 };

        for (; i < len; i++) last[i & 3] = q[i];
        s += be32(last);
    }
    return s;
}

/* A new font file with only `f`'s drawn codes in it, or NULL. */
static uint8_t *font_subset(const struct pdffont *f, uint32_t *outlen)
{
    static const char *const KEEP[] = { "OS/2", "cmap", "cvt ", "fpgm",
        "gasp", "glyf", "head", "hhea", "hmtx", "loca", "maxp", "name",
        "post", "prep" };
    enum { NT = sizeof KEEP / sizeof KEEP[0] };
    const struct ttf *t = f->face;
    uint32_t off[NT], len[NT], glen = 0, total, at, g, gl, ga, adj;
    uint8_t *keep, *out, *q;
    int n = 0, i, c, k, idx[NT];

    if (!t->glyf || !t->loca || !t->num_glyphs) return NULL;
    keep = kalloc((uint32_t)t->num_glyphs / 8 + 1);
    if (!keep) return NULL;
    for (i = 0; i <= t->num_glyphs / 8; i++) keep[i] = 0;
    keep_glyph(t, keep, 0, 0);
    for (c = 0; c < 256; c++)
        if (f->used[c >> 3] & (1 << (c & 7)))
            keep_glyph(t, keep, tfont_glyph_index(t, (uint8_t)c), 0);
    for (g = 0; g < t->num_glyphs; g++)
        if (keep[g >> 3] & (1 << (g & 7))) {
            glyph_at(t, (uint16_t)g, &gl);
            glen += (gl + 3) & ~3u;
        }

    /* what goes in, and how long each one will be */
    for (i = 0; i < NT; i++) {
        if (ttf_table(t, KEEP[i], &off[i], &len[i]) != 0) continue;
        if (tag_is(KEEP[i], "glyf")) len[i] = glen;
        else if (tag_is(KEEP[i], "loca"))
            len[i] = ((uint32_t)t->num_glyphs + 1) * 4;
        else if (tag_is(KEEP[i], "post")) len[i] = 32;
        idx[n++] = i;
    }
    total = 12 + 16 * (uint32_t)n;
    for (k = 0; k < n; k++) total += (len[idx[k]] + 3) & ~3u;
    out = kalloc(total);
    if (!out) { kfree(keep); return NULL; }
    for (at = 0; at < total; at++) out[at] = 0;

    wbe32(out, 0x00010000);
    wbe16(out + 4, (uint32_t)n);
    for (k = 1, c = 0; k * 2 <= n; k *= 2) c++;
    wbe16(out + 6, (uint32_t)k * 16);
    wbe16(out + 8, (uint32_t)c);
    wbe16(out + 10, (uint32_t)n * 16 - (uint32_t)k * 16);

    at = 12 + 16 * (uint32_t)n;
    for (k = 0; k < n; k++) {
        const char *tag = KEEP[idx[k]];
        uint32_t L = len[idx[k]];

        q = out + at;
        if (tag_is(tag, "glyf")) {
            uint32_t o2 = 0;

            for (g = 0; g < t->num_glyphs; g++)
                if (keep[g >> 3] & (1 << (g & 7))) {
                    ga = glyph_at(t, (uint16_t)g, &gl);
                    if (gl) mcopy(q + o2, t->data + t->glyf + ga, gl);
                    o2 += (gl + 3) & ~3u;
                }
        } else if (tag_is(tag, "loca")) {
            uint32_t o2 = 0;

            for (g = 0; g <= t->num_glyphs; g++) {
                wbe32(q + g * 4, o2);
                if (g < t->num_glyphs && (keep[g >> 3] & (1 << (g & 7)))) {
                    glyph_at(t, (uint16_t)g, &gl);
                    o2 += (gl + 3) & ~3u;
                }
            }
        } else if (tag_is(tag, "post")) {
            mcopy(q, t->data + off[idx[k]], 16);
            wbe32(q, 0x00030000);
        } else {
            mcopy(q, t->data + off[idx[k]], L);
            if (tag_is(tag, "head") && L >= 54) {
                wbe32(q + 8, 0);                    /* checkSumAdjustment */
                wbe16(q + 50, 1);                   /* long loca */
            }
        }
        mcopy(out + 12 + 16 * k, tag, 4);
        wbe32(out + 12 + 16 * k + 4, sum32(q, L));
        wbe32(out + 12 + 16 * k + 8, at);
        wbe32(out + 12 + 16 * k + 12, L);
        at += (L + 3) & ~3u;
    }

    /* the whole file sums to the magic number once head says how much */
    adj = 0xB1B0AFBAu - sum32(out, total);
    for (k = 0; k < n; k++)
        if (tag_is(KEEP[idx[k]], "head"))
            wbe32(out + be32(out + 12 + 16 * k + 8) + 8, adj);

    kfree(keep);
    *outlen = total;
    return out;
}

/* The face's PostScript-safe name: a subset's tag, the family without
   its spaces, and the style after a hyphen - "MLNPAA+LiberationSans". */
static void font_name(struct buf *b, const struct pdffont *f)
{
    const char *fam = tfont_family_name(f->family);
    static const char *const SUFFIX[4] = { "", "-Bold", "-Italic",
                                           "-BoldItalic" };
    int i;

    bput(b, "/", 1);
    {
        /* six capitals and a plus: what says a font is a subset */
        int n = f->family * 4 + (f->style & 3);
        char tag[8] = { 'M', 'L', 'N', 'P', (char)('A' + n / 26 % 26),
                        (char)('A' + n % 26), '+', 0 };

        bstr(b, tag);
    }
    for (i = 0; fam && fam[i]; i++) {
        char c = fam[i];

        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-')
            bput(b, &c, 1);
    }
    if (!fam || !fam[0]) bstr(b, "Font");
    bstr(b, SUFFIX[f->style & 3]);
}

static void obj_start(struct buf *b, uint32_t *offs, int num)
{
    offs[num] = b->n;
    bint(b, num);
    bstr(b, " 0 obj\n");
}

static void ref(struct buf *b, int num)
{
    bint(b, num);
    bstr(b, " 0 R");
}

static void stream(struct buf *b, const uint8_t *data, uint32_t len,
                   const char *extra)
{
    bstr(b, "<< /Length ");
    bint(b, (long)len);
    bstr(b, " /Filter /FlateDecode");
    if (extra) bstr(b, extra);
    bstr(b, " >>\nstream\n");
    bput(b, data, len);
    bstr(b, "\nendstream\nendobj\n");
}

static void resources(struct buf *b, const struct pdf *p, int font0, int img0)
{
    int i;

    bstr(b, "<< /ProcSet [/PDF /Text /ImageC]");
    if (p->nfonts) {
        bstr(b, " /Font <<");
        for (i = 0; i < p->nfonts; i++) {
            bstr(b, " /F"); bint(b, i); bsp(b); ref(b, font0 + i * 3);
        }
        bstr(b, " >>");
    }
    if (p->nimgs) {
        bstr(b, " /XObject <<");
        for (i = 0; i < p->nimgs; i++) {
            bstr(b, " /I"); bint(b, i); bsp(b); ref(b, img0 + i);
        }
        bstr(b, " >>");
    }
    bstr(b, " >>");
}

/*
 * A Type 1 face - one of ATM's - goes in as itself: /Subtype /Type1 under
 * its own PostScript name, the .PFB's three parts whole as /FontFile, and
 * a symbol font left in its own encoding. Not cut down to what was drawn,
 * because subsetting a Type 1 font means rewriting its charstrings.
 */
static void font_objects_t1(struct buf *b, uint32_t *offs, int num,
                            const struct pdffont *f)
{
    const struct ttf *t = f->face;
    int i, upem = t->units_per_em ? t->units_per_em : 1000;
    uint8_t *file = NULL, *packed = NULL;
    uint32_t l1 = 0, l2 = 0, l3 = 0, cap, z = 0;
    const char *ps = t1_font_name(t);
    char extra[96];
    struct buf eb = { 0 };

    obj_start(b, offs, num);
    bstr(b, "<< /Type /Font /Subtype /Type1 /BaseFont /");
    bstr(b, ps);
    bstr(b, " /FirstChar 32 /LastChar 255 /Widths [");
    for (i = 0; i < 224; i++) {
        if (i) bsp(b);
        bint(b, f->widths[i]);
    }
    bstr(b, "]");
    if (!t->symbol) bstr(b, " /Encoding /WinAnsiEncoding");
    bstr(b, " /FontDescriptor ");
    ref(b, num + 1);
    bstr(b, " >>\nendobj\n");

    obj_start(b, offs, num + 1);
    bstr(b, "<< /Type /FontDescriptor /FontName /");
    bstr(b, ps);
    bstr(b, " /Flags "); bint(b, t->symbol ? 4 : 32);
    bstr(b, " /FontBBox [0 ");
    bint(b, (long)t->descender * 1000 / upem); bsp(b);
    bint(b, (long)t->max_advance * 1000 / upem); bsp(b);
    bint(b, (long)t->ascender * 1000 / upem);
    bstr(b, "] /ItalicAngle 0 /Ascent "); bint(b, (long)t->win_ascent * 1000 / upem);
    bstr(b, " /Descent "); bint(b, -(long)t->win_descent * 1000 / upem);
    bstr(b, " /CapHeight "); bint(b, (long)t->win_ascent * 700 / upem);
    bstr(b, " /StemV "); bint(b, (f->style & TF_BOLD) ? 140 : 80);
    bstr(b, " /FontFile ");
    ref(b, num + 2);
    bstr(b, " >>\nendobj\n");

    obj_start(b, offs, num + 2);
    if (t1_file(t, &file, &l1, &l2, &l3) == 0) {
        cap = zlib_bound(l1 + l2 + l3);
        packed = kalloc(cap);
        z = packed ? zlib_compress(file, l1 + l2 + l3, packed, cap) : 0;
        kfree(file);
    }
    bstr(&eb, " /Length1 "); bint(&eb, (long)l1);
    bstr(&eb, " /Length2 "); bint(&eb, (long)l2);
    bstr(&eb, " /Length3 "); bint(&eb, (long)l3);
    bput(&eb, "", 1);
    for (i = 0; i < (int)sizeof extra - 1 && eb.p && eb.p[i]; i++)
        extra[i] = (char)eb.p[i];
    extra[i] = 0;
    bfree(&eb);
    if (z) stream(b, packed, z, extra);
    else b->bad = 1;
    if (packed) kfree(packed);
}

static void font_objects(struct buf *b, uint32_t *offs, int num,
                         const struct pdffont *f)
{
    const struct ttf *t = f->face;
    uint32_t off, len, cap, z;
    uint8_t *packed;
    int i, upem = t->units_per_em ? t->units_per_em : 1000;
    long bb[4] = { -500, -300, 1500, 1000 }, angle = 0;
    int flags;
    char extra[48];
    struct buf eb = { 0 };

    if (t->t1) {
        font_objects_t1(b, offs, num, f);
        return;
    }
    if (ttf_table(t, "head", &off, &len) == 0 && len >= 44)
        for (i = 0; i < 4; i++)
            bb[i] = (long)rd16s(t->data + off + 36 + i * 2) * 1000 / upem;
    if (ttf_table(t, "post", &off, &len) == 0 && len >= 8)
        angle = rd16s(t->data + off + 4);

    flags = t->symbol ? 4 : 32;
    if (f->family == TF_SERIF) flags |= 2;
    if (f->family == TF_MONO) flags |= 1;
    if (f->style & TF_ITALIC) flags |= 64;

    /* The font */
    obj_start(b, offs, num);
    bstr(b, "<< /Type /Font /Subtype /TrueType /BaseFont ");
    font_name(b, f);
    bstr(b, " /FirstChar 32 /LastChar 255 /Widths [");
    for (i = 0; i < 224; i++) {
        if (i) bsp(b);
        bint(b, f->widths[i]);
    }
    bstr(b, "]");
    if (!t->symbol) bstr(b, " /Encoding /WinAnsiEncoding");
    bstr(b, " /FontDescriptor ");
    ref(b, num + 1);
    bstr(b, " >>\nendobj\n");

    /* Its descriptor */
    obj_start(b, offs, num + 1);
    bstr(b, "<< /Type /FontDescriptor /FontName ");
    font_name(b, f);
    bstr(b, " /Flags "); bint(b, flags);
    bstr(b, " /FontBBox [");
    for (i = 0; i < 4; i++) { if (i) bsp(b); bint(b, bb[i]); }
    bstr(b, "] /ItalicAngle "); bint(b, angle);
    bstr(b, " /Ascent "); bint(b, (long)t->win_ascent * 1000 / upem);
    bstr(b, " /Descent "); bint(b, -(long)t->win_descent * 1000 / upem);
    bstr(b, " /CapHeight "); bint(b, (long)t->win_ascent * 700 / upem);
    bstr(b, " /StemV "); bint(b, (f->style & TF_BOLD) ? 140 : 80);
    bstr(b, " /FontFile2 ");
    ref(b, num + 2);
    bstr(b, " >>\nendobj\n");

    /* And the face itself, cut down to what was drawn - or whole, if
       there was not the memory to cut it */
    obj_start(b, offs, num + 2);
    {
        uint32_t slen = 0;
        uint8_t *sub = font_subset(f, &slen);
        const uint8_t *src = sub ? sub : t->data;
        uint32_t srclen = sub ? slen : t->len;

        cap = zlib_bound(srclen);
        packed = kalloc(cap);
        z = packed ? zlib_compress(src, srclen, packed, cap) : 0;
        if (sub) kfree(sub);
        len = srclen;
    }
    bstr(&eb, " /Length1 ");
    bint(&eb, (long)len);
    bput(&eb, "", 1);
    for (i = 0; i < (int)sizeof extra - 1 && eb.p && eb.p[i]; i++)
        extra[i] = (char)eb.p[i];
    extra[i] = 0;
    bfree(&eb);
    if (z) {
        stream(b, packed, z, extra);
    } else {
        b->bad = 1;
    }
    if (packed) kfree(packed);
}

int pdf_finish(struct pdf *p, uint8_t **out, uint32_t *outlen)
{
    struct buf b = { 0 };
    int nobj, font0, img0, info, i;
    uint32_t *offs, xref;
    long wpt, hpt;

    if (!p || p->in_page || p->bad) return -1;
    font0 = 3 + 2 * p->npages;
    img0 = font0 + 3 * p->nfonts;
    info = img0 + p->nimgs;
    nobj = info + 1;
    offs = kalloc(sizeof *offs * (uint32_t)nobj);
    if (!offs) return -1;
    mzero(offs, sizeof *offs * (uint32_t)nobj);
    wpt = pts1000(p, p->w);
    hpt = pts1000(p, p->h);

    bstr(&b, "%PDF-1.4\n%\xE2\xE3\xCF\xD3\n");

    obj_start(&b, offs, 1);
    bstr(&b, "<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");

    obj_start(&b, offs, 2);
    bstr(&b, "<< /Type /Pages /Kids [");
    for (i = 0; i < p->npages; i++) { if (i) bsp(&b); ref(&b, 3 + 2 * i); }
    bstr(&b, "] /Count "); bint(&b, p->npages);
    bstr(&b, " >>\nendobj\n");

    for (i = 0; i < p->npages; i++) {
        obj_start(&b, offs, 3 + 2 * i);
        bstr(&b, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 ");
        bfix(&b, wpt); bsp(&b); bfix(&b, hpt);
        bstr(&b, "] /Resources ");
        resources(&b, p, font0, img0);
        bstr(&b, " /Contents ");
        ref(&b, 4 + 2 * i);
        bstr(&b, " >>\nendobj\n");

        obj_start(&b, offs, 4 + 2 * i);
        stream(&b, p->pages[i].data, p->pages[i].len, NULL);
    }

    for (i = 0; i < p->nfonts; i++)
        font_objects(&b, offs, font0 + 3 * i, &p->fonts[i]);

    for (i = 0; i < p->nimgs; i++) {
        obj_start(&b, offs, img0 + i);
        bstr(&b, "<< /Type /XObject /Subtype /Image /Width ");
        bint(&b, p->imgs[i].w);
        bstr(&b, " /Height ");
        bint(&b, p->imgs[i].h);
        bstr(&b, " /ColorSpace /DeviceRGB /BitsPerComponent 8");
        if (p->imgs[i].key >= 0) {
            long k = p->imgs[i].key;
            int c;

            bstr(&b, " /Mask [");
            for (c = 16; c >= 0; c -= 8) {
                bint(&b, (k >> c) & 255); bsp(&b);
                bint(&b, (k >> c) & 255); if (c) bsp(&b);
            }
            bstr(&b, "]");
        }
        bstr(&b, " /Length ");
        bint(&b, (long)p->imgs[i].len);
        bstr(&b, " /Filter /FlateDecode >>\nstream\n");
        bput(&b, p->imgs[i].data, p->imgs[i].len);
        bstr(&b, "\nendstream\nendobj\n");
    }

    obj_start(&b, offs, info);
    bstr(&b, "<< /Producer (Mullion PDF printer) >>\nendobj\n");

    xref = b.n;
    bstr(&b, "xref\n0 ");
    bint(&b, nobj);
    bstr(&b, "\n0000000000 65535 f \n");
    for (i = 1; i < nobj; i++) {
        char e[21];
        uint32_t o = offs[i];
        int k;

        for (k = 9; k >= 0; k--) { e[k] = (char)('0' + o % 10); o /= 10; }
        mcopy(e + 10, " 00000 n \n", 10);
        bput(&b, e, 20);
    }
    bstr(&b, "trailer\n<< /Size ");
    bint(&b, nobj);
    bstr(&b, " /Root 1 0 R /Info ");
    ref(&b, info);
    bstr(&b, " >>\nstartxref\n");
    bint(&b, (long)xref);
    bstr(&b, "\n%%EOF\n");

    kfree(offs);
    if (b.bad) { bfree(&b); return -1; }
    *out = b.p;
    *outlen = b.n;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Checked against the structure the format requires                   */
/* ------------------------------------------------------------------ */

static int at(const uint8_t *f, uint32_t len, uint32_t off, const char *s)
{
    uint32_t i;

    for (i = 0; s[i]; i++)
        if (off + i >= len || f[off + i] != (uint8_t)s[i]) return 0;
    return 1;
}

static uint32_t num_at(const uint8_t *f, uint32_t len, uint32_t off)
{
    uint32_t v = 0;

    while (off < len && f[off] >= '0' && f[off] <= '9')
        v = v * 10 + (uint32_t)(f[off++] - '0');
    return v;
}

static uint32_t find(const uint8_t *f, uint32_t len, uint32_t from,
                     const char *s)
{
    for (; from < len; from++) if (at(f, len, from, s)) return from;
    return len;
}

/*
 * What a reader leans on first: the header, the startxref pointing at
 * the table, every entry in it pointing at "N 0 obj" for its own N, and
 * each page's contents inflating back to the operators that were
 * written. A file passing all of that is one a reader can at least
 * walk; whether it DRAWS right is the printed page's question.
 */
void pdf_selftest(void)
{
    struct pdf *p = pdf_new(2480, 3508, 300);
    uint8_t *f = NULL, rgb[12] = { 255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255 };
    uint32_t len = 0, x, i, n, o;
    struct tfont t;
    struct tfont_map m = { TF_SANS, 0 };
    int pass = 0, total = 0, adv[5] = { 30, 30, 30, 30, 30 };
    static uint8_t back[4096];

    if (!p) { kprintf("pdf: selftest skipped, no memory\n"); return; }
    tfont_realize(&m, -50, 0, 0, &t);

    pdf_page_begin(p);
    pdf_fill_color(p, RGB(0, 0, 128));
    pdf_rect(p, 300, 300, 600, 200);
    pdf_paint(p, PDF_FILL);
    pdf_stroke_color(p, RGB(0, 0, 0));
    pdf_line_width(p, 4);
    pdf_ellipse(p, 300, 600, 900, 900);
    pdf_paint(p, PDF_STROKE);
    if (!t.sys) pdf_text(p, &t, 300, 1200, (const uint8_t *)"Hello", 5, adv);
    pdf_image(p, 2, 2, rgb, 300, 1400, 200, 200, -1);
    pdf_page_end(p);
    pdf_page_begin(p);
    pdf_page_end(p);

    total++;
    pass += pdf_finish(p, &f, &len) == 0;
    pdf_free(p);
    if (!f) goto report;

    total++; pass += at(f, len, 0, "%PDF-1.4");
    total++; pass += len > 6 && at(f, len, len - 6, "%%EOF\n");

    x = find(f, len, len > 40 ? len - 40 : 0, "startxref\n");
    o = num_at(f, len, x + 10);
    total++; pass += x < len && at(f, len, o, "xref\n0 ");
    n = num_at(f, len, o + 7);
    total++;
    {
        uint32_t e = find(f, len, o, "\n0000000000 65535 f \n") + 21;
        int good = n > 3;

        for (i = 1; good && i < n; i++) {
            uint32_t at_obj = num_at(f, len, e + (i - 1) * 20);
            uint32_t got = num_at(f, len, at_obj);

            good = got == i && at(f, len, at_obj + (i < 10 ? 1 : i < 100 ? 2 : 3),
                                  " 0 obj\n");
        }
        pass += good;
    }

    /* the first page's contents, object 4 */
    total++;
    {
        uint32_t s = find(f, len, 0, "4 0 obj\n");
        uint32_t ls = find(f, len, s, "/Length ") + 8, sl = num_at(f, len, ls);
        uint32_t st = find(f, len, s, "stream\n") + 7, got = 0;

        pass += s < len && inflate_zlib(f + st, sl, back, sizeof back - 1,
                                        &got) == 0 &&
                (back[got] = 0, find(back, got, 0, " re\n") < got) &&
                find(back, got, 0, " c\n") < got &&
                find(back, got, 0, "Do Q") < got &&
                (t.sys || find(back, got, 0, "TJ ET") < got);
    }
    total++; pass += t.sys || find(f, len, 0, "/FontFile2") < len;
    total++; pass += find(f, len, 0, "/Count 2") < len;

    /*
     * **THE FONT IS A SUBSET AND STILL A FONT**: the file stream inflates
     * to something ttf_open takes, much smaller than the face, in which
     * the 'H' that was drawn has its outline and the 'Z' that was not has
     * none - and the glyph numbers are the face's own, which is what
     * keeps the cmap right.
     */
    total++;
    if (t.sys) {
        pass++;
    } else {
        const struct ttf *face = (const struct ttf *)t.face;
        uint32_t s = find(f, len, 0, "/Length1 "), st, sl, got = 0;
        uint32_t ls = s;
        uint8_t *sub = kalloc(face->len);
        struct ttf sf;
        static struct ttf_outline o;
        int ok = 0;

        while (ls > 0 && !at(f, len, ls, "/Length ")) ls--;
        sl = num_at(f, len, ls + 8);
        st = find(f, len, s, "stream\n") + 7;
        if (sub && s < len && inflate_zlib(f + st, sl, sub, face->len, &got) == 0
            && got < face->len / 2 && ttf_open(&sf, sub, got) == 0 &&
            sf.num_glyphs == face->num_glyphs) {
            uint16_t gh = ttf_glyph(&sf, 'H'), gz = ttf_glyph(&sf, 'Z');

            ok = gh == ttf_glyph(face, 'H') &&
                 ttf_outline(&sf, gh, &o) == 0 && o.npoints > 0 &&
                 (ttf_outline(&sf, gz, &o) != 0 || o.npoints == 0);
        }
        if (sub) kfree(sub);
        pass += ok;
    }

    kfree(f);

    /*
     * **A TYPE 1 FACE GOES IN AS ITSELF**: t1test.c's MullionTest, drawn
     * and finished, comes out as /Subtype /Type1 under its own PostScript
     * name with no /Encoding, its /FontFile inflating to the .PFB's clear
     * text, binary and trailer - Length1, Length2 and Length3 of them, the
     * first starting where a Type 1 font starts.
     */
    total++;
    {
        extern const uint8_t t1test_font[];
        extern const uint32_t t1test_font_len;
        static struct ttf tf;
        struct tfont tt;
        int ok = 0, k;

        f = NULL;
        len = 0;
        for (k = 0; k < (int)sizeof(tt); k++) ((uint8_t *)&tt)[k] = 0;
        p = pdf_new(2480, 3508, 300);
        if (p && t1_open(&tf, t1test_font, t1test_font_len) == 0) {
            uint32_t l1 = 0, l2 = 0, l3 = 0, fs, st, sl, got = 0;
            uint8_t *back2 = kalloc(t1test_font_len);

            tt.face = &tf;
            tt.family = TF_FAMILIES;
            tt.px = 50;
            tt.ascent = 45;
            tt.descent = 5;
            pdf_page_begin(p);
            pdf_text(p, &tt, 300, 1200, (const uint8_t *)"DDD", 3, adv);
            pdf_page_end(p);
            if (pdf_finish(p, &f, &len) == 0 && f && back2) {
                fs = find(f, len, 0, "/Length1 ");
                l1 = num_at(f, len, fs + 9);
                l2 = num_at(f, len, find(f, len, fs, "/Length2 ") + 9);
                l3 = num_at(f, len, find(f, len, fs, "/Length3 ") + 9);
                for (sl = fs; sl > 0 && !at(f, len, sl, "/Length "); sl--) ;
                st = find(f, len, fs, "stream\n") + 7;
                sl = num_at(f, len, sl + 8);
                ok = find(f, len, 0, "/Subtype /Type1 /BaseFont /MullionTest") < len &&
                     find(f, len, 0, "/Encoding") >= len &&
                     find(f, len, 0, "/FontFile ") < len && fs < len &&
                     inflate_zlib(f + st, sl, back2, t1test_font_len, &got) == 0 &&
                     got == l1 + l2 + l3 && l1 > 0 && l2 > 0 && l3 > 0 &&
                     at(back2, got, 0, "%!PS-AdobeFont-1.0") &&
                     at(back2, got, l1 + l2 + l3 - 12, "cleartomark");
            }
            if (back2) kfree(back2);
            t1_close(&tf);
        }
        if (p) pdf_free(p);
        if (f) kfree(f);
        pass += ok;
    }
report:
    kprintf("pdf: selftest %s, %d of %d, %u bytes\n",
            pass == total ? "OK" : "WRONG", pass, total, len);
}
