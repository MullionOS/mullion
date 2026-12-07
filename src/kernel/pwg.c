/*
 * PWG RASTER - see pwg.h.
 *
 * **THE HEADER WAS READ OFF GHOSTSCRIPT'S, NOT OFF THE PAGE NUMBERS IN
 * THE STANDARD.** Its pwgraster device was asked for a page of sgray_8 at
 * 600 dpi and the file decoded field by field: every offset here is one
 * that held the value it should, and the rows decoded to exactly the end
 * of the file with the ink pdftoppm draws for the same PDF, to 0.4 per
 * cent. A field this writer leaves zero is one that file left zero.
 *
 * **A ROW IS RUNS, AND A RUN OF WHITE TO THE END IS ONE BYTE.** 0 to 127
 * repeat the next pixel that many times plus one; 129 to 255 are 257
 * less that many literal pixels; 128 fills the rest of the row with
 * white. A page of text is mostly white margins and whole white rows,
 * which the line repeat in front of each row takes up to 256 at a time.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#include "pwg.h"

static void be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void str64(uint8_t *p, const char *s)
{
    int i;

    for (i = 0; s && s[i] && i < 63; i++) p[i] = (uint8_t)s[i];
}

uint32_t pwg_sync(uint8_t *out)
{
    out[0] = 'R'; out[1] = 'a'; out[2] = 'S'; out[3] = '2';
    return PWG_SYNC_LEN;
}

/* A row's worst: every pixel a literal, 129 bytes a 128, and its repeat
   byte in front. */
uint32_t pwg_row_bound(int w)
{
    return 1 + (uint32_t)w + ((uint32_t)w + 127) / 128;
}

uint32_t pwg_bound(int w, int h)
{
    return PWG_HEADER_LEN + pwg_row_bound(w) * (uint32_t)h;
}

static void header(uint8_t *h, const struct pwg_page *pg)
{
    int i;

    for (i = 0; i < PWG_HEADER_LEN; i++) h[i] = 0;
    str64(h + 0, "PwgRaster");
    be32(h + 272, (uint32_t)(pg->duplex ? 1 : 0)); /* Duplex */
    be32(h + 276, (uint32_t)pg->dpi);            /* HWResolution */
    be32(h + 280, (uint32_t)pg->dpi);
    be32(h + 340, (uint32_t)(pg->copies > 0 ? pg->copies : 1));
    be32(h + 352, (uint32_t)pg->pts_w);          /* PageSize, points */
    be32(h + 356, (uint32_t)pg->pts_h);
    be32(h + 368, (uint32_t)(pg->duplex && pg->tumble ? 1 : 0)); /* Tumble */
    be32(h + 372, (uint32_t)pg->w);              /* Width */
    be32(h + 376, (uint32_t)pg->h);              /* Height */
    be32(h + 384, 8);                            /* BitsPerColor */
    be32(h + 388, 8);                            /* BitsPerPixel */
    be32(h + 392, (uint32_t)pg->w);              /* BytesPerLine */
    be32(h + 400, 18);                           /* ColorSpace sgray */
    be32(h + 420, 1);                            /* NumColors */
    be32(h + 452, (uint32_t)pg->total);          /* TotalPageCount */
    be32(h + 456, pg->cross_rev ? 0xFFFFFFFFu : 1); /* CrossFeedTransform */
    be32(h + 460, pg->feed_rev ? 0xFFFFFFFFu : 1);  /* FeedTransform */
    be32(h + 472, (uint32_t)pg->w);              /* ImageBoxRight */
    be32(h + 476, (uint32_t)pg->h);              /* ImageBoxBottom */
    be32(h + 480, 0xFFFFFF);                     /* AlternatePrimary */
    str64(h + 1732, pg->media);                  /* PageSizeName */
}

/*
 * A source row as the grey row it is SENT as: doubled when scaled, and
 * when rotated a COLUMN of the surface - sent row `sy` is the surface's
 * column w - 1 - sy read top to bottom, so the landscape page's top edge
 * runs up the sheet's left side - the usual turn, and a recorded choice.
 */
static void grey_row(const struct pwg_enc *e, uint8_t *g, int sy)
{
    const uint32_t *px;
    int i, w = e->pg->w, s = e->pg->scale;

    /* A back page reversed along the feed is sent last row first. */
    if (e->pg->feed_rev) sy = e->pg->h / s - 1 - sy;
    px = e->px + sy * e->pitch;

    if (e->pg->rotate) {
        int col = e->pg->h / s - 1 - sy;

        for (i = 0; i < w; i++) g[i] = pwg_grey(e->px[(i / s) * e->pitch + col]);
    } else if (s == 2) {
        for (i = 0; i < w; i++) g[i] = pwg_grey(px[i >> 1]);
    } else {
        for (i = 0; i < w; i++) g[i] = pwg_grey(px[i]);
    }

    /* And across it, each row back to front. */
    if (e->pg->cross_rev)
        for (i = 0; i < w / 2; i++) {
            uint8_t t = g[i];
            g[i] = g[w - 1 - i];
            g[w - 1 - i] = t;
        }
}

/*
 * **WHAT A PRINTER DOES TO A SHEET'S SECOND SIDE IS ITS OWN AFFAIR**, and
 * PWG 5102.4 lets it say so in four words: "normal" takes the back page
 * as it takes the front, "flipped" turns the sheet over its feed edge
 * (so a long-edge back is sent last row first, a short-edge one each row
 * reversed), "rotated" turns it end for end (a long-edge back both ways),
 * and "manual-tumble" is rotated for short-edge binding. The rule is the
 * standard's, written as the transforms a raster generator applies.
 */
void pwg_back(struct pwg_page *pg, const char *back, int page)
{
    int even = pg->duplex && page > 0 && (page % 2) == 0;
    int i, f = 0, r = 0, m = 0;
    const char *b = back ? back : "";

    pg->cross_rev = pg->feed_rev = 0;
    if (!even) return;
    for (i = 0; "flipped"[i] && b[i] == "flipped"[i]; i++) ;
    f = !"flipped"[i] && !b[i];
    for (i = 0; "rotated"[i] && b[i] == "rotated"[i]; i++) ;
    r = !"rotated"[i] && !b[i];
    for (i = 0; "manual-tumble"[i] && b[i] == "manual-tumble"[i]; i++) ;
    m = !"manual-tumble"[i] && !b[i];

    if (f) {
        if (pg->tumble) pg->cross_rev = 1;
        else pg->feed_rev = 1;
    } else if (r && !pg->tumble) {
        pg->cross_rev = pg->feed_rev = 1;
    } else if (m && pg->tumble) {
        pg->cross_rev = pg->feed_rev = 1;
    }
}

static int rows_equal(const uint8_t *a, const uint8_t *b, int w)
{
    int i;

    for (i = 0; i < w; i++) if (a[i] != b[i]) return 0;
    return 1;
}

/* One row's runs; the count of bytes, which pwg_row_bound has room for. */
static uint32_t runs(uint8_t *o, const uint8_t *g, int w)
{
    uint32_t n = 0;
    int last = w - 1, i = 0;

    while (last >= 0 && g[last] == 255) last--;
    while (i < w) {
        int run = 1, lit;

        if (i > last) { o[n++] = 0x80; break; }
        while (i + run < w && run < 128 && g[i + run] == g[i]) run++;
        if (run >= 2) {
            o[n++] = (uint8_t)(run - 1);
            o[n++] = g[i];
            i += run;
            continue;
        }
        /* Literals up to the next pair of equal pixels. */
        lit = 1;
        while (i + lit < w && lit < 128 &&
               !(i + lit + 1 < w && g[i + lit] == g[i + lit + 1]))
            lit++;
        if (lit == 1) {
            o[n++] = 0;
            o[n++] = g[i];
        } else {
            int k;

            o[n++] = (uint8_t)(257 - lit);
            for (k = 0; k < lit; k++) o[n++] = g[i + k];
        }
        i += lit;
    }
    return n;
}

uint32_t pwg_begin(struct pwg_enc *e, uint8_t *out, const struct pwg_page *pg,
                   const uint32_t *px, int pitch, uint8_t *scratch)
{
    e->pg = pg;
    e->px = px;
    e->pitch = pitch;
    e->y = 0;
    e->cur = scratch;
    e->next = scratch + pg->w;
    header(out, pg);
    return PWG_HEADER_LEN;
}

/*
 * **ROWS ARE COMPARED AT THE SOURCE'S RESOLUTION AND REPEATED AT THE
 * PAGE'S.** A doubled row is sent twice, so a run of equal source rows
 * is `scale` times as many sent rows, and the repeat byte - 256 at most
 * - caps the source run at 256 / scale.
 */
uint32_t pwg_rows(struct pwg_enc *e, uint8_t *out, uint32_t cap)
{
    const struct pwg_page *pg = e->pg;
    int sh = pg->h / pg->scale, max = 256 / pg->scale;
    uint32_t n = 0, need = pwg_row_bound(pg->w);

    while (e->y < sh && cap - n >= need) {
        int rep = 1;
        uint8_t *t;

        grey_row(e, e->cur, e->y);
        while (e->y + rep < sh && rep < max) {
            grey_row(e, e->next, e->y + rep);
            if (!rows_equal(e->cur, e->next, pg->w)) break;
            rep++;
        }
        out[n++] = (uint8_t)(rep * pg->scale - 1);
        n += runs(out + n, e->cur, pg->w);
        e->y += rep;
        t = e->cur; e->cur = e->next; e->next = t;
    }
    return n;
}
