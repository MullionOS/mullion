/*
 * ttf.c - parsing a TrueType font.
 *
 * A font file is a directory of tables, each a blob with a four-letter
 * name, and the interesting ones are:
 *
 *   head  how many units to the em, and which size the loca entries are
 *   maxp  how many glyphs there are
 *   hhea  ascender, descender, and how many entries hmtx has
 *   hmtx  each glyph's advance width
 *   cmap  code point to glyph number
 *   loca  glyph number to offset within glyf
 *   glyf  the outlines themselves
 *   kern  pairs that should sit closer together than their widths say
 *
 * EVERY OFFSET IN HERE CAME OUT OF THE FILE, and on a browser the file
 * came off the internet. So each one is checked against the length of
 * the table it indexes before it is used, every loop is bounded, and
 * composite glyphs have a recursion limit - a font that references
 * itself is four bytes and would otherwise be a stack overflow.
 */

#include "ttf.h"
#include "t1.h"

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

static int16_t rds16(const uint8_t *p)
{
    return (int16_t)rd16(p);
}

static uint32_t rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
         | ((uint32_t)p[2] << 8) | p[3];
}

static uint32_t tag_of(const char *s)
{
    return ((uint32_t)(uint8_t)s[0] << 24) | ((uint32_t)(uint8_t)s[1] << 16)
         | ((uint32_t)(uint8_t)s[2] << 8) | (uint8_t)s[3];
}

/* A table, checked to lie inside the file. Zero length means absent. */
static int find_table(const struct ttf *f, const char *name,
                      uint32_t *off, uint32_t *len)
{
    uint32_t want = tag_of(name);
    uint16_t n, i;

    if (f->len < 12) return -1;
    n = rd16(f->data + 4);

    if (12 + (uint32_t)n * 16 > f->len) return -1;

    for (i = 0; i < n; i++) {
        const uint8_t *e = f->data + 12 + i * 16;

        if (rd32(e) == want) {
            uint32_t o = rd32(e + 8);
            uint32_t l = rd32(e + 12);

            if (o > f->len || l > f->len - o) return -1;
            *off = o;
            *len = l;
            return 0;
        }
    }

    return -1;
}

/* ------------------------------------------------------------------ */

static void pick_cmap(struct ttf *f, uint32_t cmap, uint32_t cmap_len)
{
    uint16_t n, i;

    if (cmap_len < 4) return;
    n = rd16(f->data + cmap + 2);
    if (4 + (uint32_t)n * 8 > cmap_len) return;

    for (i = 0; i < n; i++) {
        const uint8_t *e = f->data + cmap + 4 + i * 8;
        uint16_t plat = rd16(e);
        uint16_t enc  = rd16(e + 2);
        uint32_t sub  = cmap + rd32(e + 4);
        uint16_t format;

        if (sub + 4 > f->len) continue;
        format = rd16(f->data + sub);

        /*
         * Any Unicode subtable will do and there are usually several
         * saying the same thing - the Microsoft and the Apple ones. A
         * format 12 subtable is preferred because it covers code points
         * above the basic plane, which format 4 cannot express at all.
         */
        if (!((plat == 0) || (plat == 3 && (enc == 1 || enc == 10))))
            continue;

        if (format == 4 && !f->cmap4) f->cmap4 = sub;
        if (format == 12 && !f->cmap12) f->cmap12 = sub;
    }

    /*
     * **A SYMBOL FONT HAS NO UNICODE SUBTABLE**, only a (3,0) one whose
     * codes are a byte at 0xF000 - Monotype Sorts, MS LineDraw, every
     * dingbat face. Taken only when nothing Unicode is there, and
     * ttf_glyph then looks a character up at 0xF000 above itself.
     */
    if (f->cmap4 || f->cmap12) return;
    for (i = 0; i < n; i++) {
        const uint8_t *e = f->data + cmap + 4 + i * 8;
        uint32_t sub = cmap + rd32(e + 4);

        if (rd16(e) != 3 || rd16(e + 2) != 0 || sub + 4 > f->len) continue;
        if (rd16(f->data + sub) != 4) continue;
        f->cmap4 = sub;
        f->symbol = 1;
        return;
    }
}

static void pick_kern(struct ttf *f, uint32_t kern, uint32_t kern_len)
{
    uint16_t n, i;
    uint32_t at;

    if (kern_len < 4) return;
    if (rd16(f->data + kern) != 0) return;      /* only version 0 */
    n = rd16(f->data + kern + 2);
    at = kern + 4;

    for (i = 0; i < n && at + 6 <= kern + kern_len; i++) {
        uint16_t length = rd16(f->data + at + 2);
        uint16_t coverage = rd16(f->data + at + 4);

        /* Format is the high byte; horizontal kerning is coverage bit
           0 set and bit 1 (minimum rather than kerning) clear. */
        if ((coverage >> 8) == 0 && (coverage & 0x03) == 0x01) {
            if (at + 14 <= kern + kern_len) {
                f->kern0 = at + 14;
                f->kern0_pairs = rd16(f->data + at + 6);

                /* Believe the pair count only as far as the table
                   actually extends. */
                if (f->kern0 + (uint32_t)f->kern0_pairs * 6 > f->len)
                    f->kern0_pairs = (f->len - f->kern0) / 6;
                return;
            }
        }

        if (!length) break;
        at += length;
    }
}

int ttf_open(struct ttf *f, const uint8_t *data, uint32_t len)
{
    uint32_t off, tlen;
    uint32_t head, maxp, hhea;
    int i;

    for (i = 0; i < (int)sizeof(*f); i++) ((uint8_t *)f)[i] = 0;
    f->data = data;
    f->len = len;

    if (len < 12) return -1;
    {
        uint32_t ver = rd32(data);

        /* 0x00010000 is TrueType; 'true' is Apple's. 'OTTO' is an
           OpenType font with PostScript outlines, which has no glyf
           table at all and is refused rather than half-parsed. */
        if (ver != 0x00010000 && ver != tag_of("true")) return -1;
    }

    if (find_table(f, "head", &head, &tlen) != 0 || tlen < 54) return -1;
    f->units_per_em = rd16(data + head + 18);
    f->long_loca    = rds16(data + head + 50) != 0;
    if (!f->units_per_em) return -1;

    if (find_table(f, "maxp", &maxp, &tlen) != 0 || tlen < 6) return -1;
    f->num_glyphs = rd16(data + maxp + 4);
    if (!f->num_glyphs) return -1;

    if (find_table(f, "hhea", &hhea, &tlen) != 0 || tlen < 36) return -1;
    f->ascender     = rds16(data + hhea + 4);
    f->descender    = rds16(data + hhea + 6);
    f->line_gap     = rds16(data + hhea + 8);
    f->max_advance  = rd16(data + hhea + 10);
    f->num_hmetrics = rd16(data + hhea + 34);
    if (!f->num_hmetrics) return -1;

    /* The OS/2 table, which is what GDI reports a face as - see ttf.h.
       78 bytes is version 0's length and covers every field read. */
    f->win_ascent  = (uint16_t)(f->ascender > 0 ? f->ascender : 0);
    f->win_descent = (uint16_t)(f->descender < 0 ? -f->descender : 0);
    f->weight      = 400;
    if (find_table(f, "OS/2", &off, &tlen) == 0 && tlen >= 78) {
        f->avg_width   = rds16(data + off + 2);
        f->weight      = rd16(data + off + 4);
        f->strike_size = rds16(data + off + 26);
        f->strike_pos  = rds16(data + off + 28);
        f->win_ascent  = rd16(data + off + 74);
        f->win_descent = rd16(data + off + 76);
    }
    if (find_table(f, "post", &off, &tlen) == 0 && tlen >= 12) {
        f->under_pos  = rds16(data + off + 8);
        f->under_size = rds16(data + off + 10);
    }

    if (find_table(f, "hmtx", &f->hmtx, &f->hmtx_len) != 0) return -1;
    if (find_table(f, "loca", &f->loca, &f->loca_len) != 0) return -1;
    if (find_table(f, "glyf", &f->glyf, &f->glyf_len) != 0) return -1;

    /* loca has one more entry than there are glyphs: each glyph is the
       span between its offset and the next. */
    {
        uint32_t need = ((uint32_t)f->num_glyphs + 1) * (f->long_loca ? 4 : 2);

        if (f->loca_len < need) return -1;
    }

    if (find_table(f, "cmap", &off, &tlen) == 0) pick_cmap(f, off, tlen);
    if (!f->cmap4 && !f->cmap12) return -1;

    if (find_table(f, "kern", &off, &tlen) == 0) pick_kern(f, off, tlen);

    return 0;
}

/* ------------------------------------------------------------------ */

static uint16_t cmap4_lookup(const struct ttf *f, uint32_t c)
{
    const uint8_t *t = f->data + f->cmap4;
    uint16_t segs, i;
    const uint8_t *ends, *starts, *deltas, *ranges;

    if (c > 0xFFFF) return 0;
    if (f->cmap4 + 14 > f->len) return 0;

    segs = (uint16_t)(rd16(t + 6) / 2);
    if (!segs) return 0;
    if (f->cmap4 + 16 + (uint32_t)segs * 8 > f->len) return 0;

    ends   = t + 14;
    starts = ends + segs * 2 + 2;               /* a reserved pad between */
    deltas = starts + segs * 2;
    ranges = deltas + segs * 2;

    for (i = 0; i < segs; i++) {
        uint16_t end = rd16(ends + i * 2);

        if (c > end) continue;
        if (c < rd16(starts + i * 2)) return 0;

        {
            uint16_t ro = rd16(ranges + i * 2);
            uint16_t delta = rd16(deltas + i * 2);

            if (!ro) return (uint16_t)(c + delta);

            /*
             * The range offset is a byte offset FROM ITS OWN ADDRESS,
             * which is the strangest thing in the format and the only
             * reason the glyph array needs no length of its own.
             */
            {
                const uint8_t *p = ranges + i * 2 + ro
                                 + (c - rd16(starts + i * 2)) * 2;
                uint16_t g;

                if (p + 2 > f->data + f->len) return 0;
                g = rd16(p);
                return g ? (uint16_t)(g + delta) : 0;
            }
        }
    }

    return 0;
}

static uint16_t cmap12_lookup(const struct ttf *f, uint32_t c)
{
    const uint8_t *t = f->data + f->cmap12;
    uint32_t groups, lo, hi;

    if (f->cmap12 + 16 > f->len) return 0;
    groups = rd32(t + 12);
    if (f->cmap12 + 16 + groups * 12 > f->len) return 0;

    lo = 0;
    hi = groups;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        const uint8_t *g = t + 16 + mid * 12;
        uint32_t first = rd32(g);
        uint32_t last  = rd32(g + 4);

        if (c < first) hi = mid;
        else if (c > last) lo = mid + 1;
        else return (uint16_t)(rd32(g + 8) + (c - first));
    }

    return 0;
}

int ttf_table(const struct ttf *f, const char *tag, uint32_t *off,
              uint32_t *len)
{
    return find_table(f, tag, off, len);
}

uint16_t ttf_glyph(const struct ttf *f, uint32_t codepoint)
{
    uint16_t g = 0;

    if (f->t1) return t1_glyph(f, codepoint);

    if (f->symbol && codepoint < 0x100)
        g = cmap4_lookup(f, 0xF000 + codepoint);
    if (!g && f->cmap12) g = cmap12_lookup(f, codepoint);
    if (!g && f->cmap4) g = cmap4_lookup(f, codepoint);

    return g < f->num_glyphs ? g : 0;
}

int ttf_advance(const struct ttf *f, uint16_t glyph)
{
    uint32_t at;

    if (f->t1) return t1_advance(f, glyph);

    /*
     * Fonts with a long tail of equal-width glyphs store the advance
     * once: past numberOfHMetrics there are only left side bearings,
     * and the width is the last one in the table.
     */
    if (glyph >= f->num_hmetrics) glyph = (uint16_t)(f->num_hmetrics - 1);

    at = f->hmtx + (uint32_t)glyph * 4;
    if (at + 2 > f->hmtx + f->hmtx_len) return 0;
    return rd16(f->data + at);
}

int ttf_kern(const struct ttf *f, uint16_t left, uint16_t right)
{
    uint32_t want = ((uint32_t)left << 16) | right;
    uint32_t lo = 0, hi = f->kern0_pairs;

    if (!f->kern0) return 0;

    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        const uint8_t *p = f->data + f->kern0 + mid * 6;
        uint32_t key = ((uint32_t)rd16(p) << 16) | rd16(p + 2);

        if (want < key) hi = mid;
        else if (want > key) lo = mid + 1;
        else return rds16(p + 4);
    }

    return 0;
}

/* ------------------------------------------------------------------ */

static int glyph_span(const struct ttf *f, uint16_t glyph,
                      uint32_t *off, uint32_t *len)
{
    uint32_t a, b;

    if (glyph >= f->num_glyphs) return -1;

    if (f->long_loca) {
        a = rd32(f->data + f->loca + (uint32_t)glyph * 4);
        b = rd32(f->data + f->loca + (uint32_t)glyph * 4 + 4);
    } else {
        a = (uint32_t)rd16(f->data + f->loca + (uint32_t)glyph * 2) * 2;
        b = (uint32_t)rd16(f->data + f->loca + (uint32_t)glyph * 2 + 2) * 2;
    }

    /* Equal offsets mean an empty glyph - a space - which is normal. */
    if (b < a) return -1;
    if (b > f->glyf_len) return -1;

    *off = f->glyf + a;
    *len = b - a;
    return 0;
}

#define FLAG_ON_CURVE   0x01
#define FLAG_X_SHORT    0x02
#define FLAG_Y_SHORT    0x04
#define FLAG_REPEAT     0x08
#define FLAG_X_SAME     0x10
#define FLAG_Y_SAME     0x20

static int simple_outline(const struct ttf *f, uint32_t off, uint32_t len,
                          int ncont, struct ttf_outline *out, int base,
                          int32_t dx, int32_t dy)
{
    const uint8_t *p = f->data + off;
    const uint8_t *end = p + len;
    uint8_t flags[TTF_MAX_POINTS];
    int npoints, i, c;
    uint32_t at;

    if (ncont <= 0 || base + ncont > TTF_MAX_CONTOURS) return -1;
    if (len < 10 + (uint32_t)ncont * 2 + 2) return -1;

    at = 10;
    npoints = rd16(p + at + (ncont - 1) * 2) + 1;
    if (npoints <= 0 || out->npoints + npoints > TTF_MAX_POINTS) return -1;

    for (c = 0; c < ncont; c++)
        out->end[base + c] = (uint16_t)(out->npoints
                                        + rd16(p + at + c * 2));
    at += (uint32_t)ncont * 2;

    /* Hinting bytecode, which is skipped rather than run. */
    if (at + 2 > len) return -1;
    at += 2 + rd16(p + at);
    if (at > len) return -1;

    /* The flags, which are run-length compressed: a flag with the
       repeat bit set is followed by a count of extra copies. */
    for (i = 0; i < npoints; ) {
        uint8_t fl;

        if (p + at >= end) return -1;
        fl = p[at++];
        flags[i++] = fl;

        if (fl & FLAG_REPEAT) {
            int n;

            if (p + at >= end) return -1;
            n = p[at++];
            while (n-- > 0 && i < npoints) flags[i++] = fl;
        }
    }

    /* Coordinates are deltas from the previous point, and the width of
       each one is in its flags - which is why they cannot be found
       without walking every point before them. */
    {
        int32_t v = 0;

        for (i = 0; i < npoints; i++) {
            uint8_t fl = flags[i];

            if (fl & FLAG_X_SHORT) {
                if (p + at >= end) return -1;
                {
                    int32_t d = p[at++];

                    v += (fl & FLAG_X_SAME) ? d : -d;
                }
            } else if (!(fl & FLAG_X_SAME)) {
                if (p + at + 2 > end) return -1;
                v += rds16(p + at);
                at += 2;
            }
            out->x[out->npoints + i] = v + dx;
        }

        v = 0;
        for (i = 0; i < npoints; i++) {
            uint8_t fl = flags[i];

            if (fl & FLAG_Y_SHORT) {
                if (p + at >= end) return -1;
                {
                    int32_t d = p[at++];

                    v += (fl & FLAG_Y_SAME) ? d : -d;
                }
            } else if (!(fl & FLAG_Y_SAME)) {
                if (p + at + 2 > end) return -1;
                v += rds16(p + at);
                at += 2;
            }
            out->y[out->npoints + i] = v + dy;
            out->on[out->npoints + i] = (uint8_t)(fl & FLAG_ON_CURVE);
        }
    }

    out->npoints += npoints;
    out->ncontours = base + ncont;
    return 0;
}

#define COMP_ARGS_WORDS     0x0001
#define COMP_ARGS_XY        0x0002
#define COMP_SCALE          0x0008
#define COMP_MORE           0x0020
#define COMP_XY_SCALE       0x0040
#define COMP_2X2            0x0080

static int build_outline(const struct ttf *f, uint16_t glyph,
                         struct ttf_outline *out, int32_t dx, int32_t dy,
                         int depth)
{
    uint32_t off, len, at;
    int ncont;

    if (depth > 4) return -1;                   /* a font that recurses */
    if (glyph_span(f, glyph, &off, &len) != 0) return -1;
    if (!len) return 0;                         /* a space is a glyph too */
    if (len < 10) return -1;

    ncont = rds16(f->data + off);

    if (ncont >= 0)
        return simple_outline(f, off, len, ncont, out, out->ncontours,
                              dx, dy);

    /* A composite: one or more other glyphs, each shifted. Accents are
       built this way, which is why a font has one acute and not one per
       vowel. */
    at = 10;
    for (;;) {
        uint16_t flags, index;
        int32_t ax, ay;

        if (at + 4 > len) return -1;
        flags = rd16(f->data + off + at);
        index = rd16(f->data + off + at + 2);
        at += 4;

        if (flags & COMP_ARGS_WORDS) {
            if (at + 4 > len) return -1;
            ax = rds16(f->data + off + at);
            ay = rds16(f->data + off + at + 2);
            at += 4;
        } else {
            if (at + 2 > len) return -1;
            ax = (int8_t)f->data[off + at];
            ay = (int8_t)f->data[off + at + 1];
            at += 2;
        }

        /*
         * Scaling is parsed only far enough to be skipped. Every
         * composite in a text font is a plain offset; a scaled
         * component would come out the wrong size, which is visible,
         * rather than corrupt, which is not.
         */
        if (flags & COMP_SCALE) at += 2;
        else if (flags & COMP_XY_SCALE) at += 4;
        else if (flags & COMP_2X2) at += 8;
        if (at > len) return -1;

        if (!(flags & COMP_ARGS_XY)) { ax = 0; ay = 0; }   /* point match */

        if (build_outline(f, index, out, dx + ax, dy + ay, depth + 1) != 0)
            return -1;

        if (!(flags & COMP_MORE)) break;
    }

    return 0;
}

int ttf_outline(const struct ttf *f, uint16_t glyph, struct ttf_outline *out)
{
    if (f->t1) return t1_outline(f, glyph, out);
    out->npoints = 0;
    out->ncontours = 0;

    return build_outline(f, glyph, out, 0, 0, 0);
}
