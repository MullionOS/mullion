/*
 * t1.c - reading a Type 1 font, and running its charstrings.
 *
 * The format is Adobe's published one - "Adobe Type 1 Font Format" - and
 * the multiple master extensions in its supplement. A .PFB is segments:
 * 0x80 0x01 and a length for clear text, 0x80 0x02 for binary, 0x80 0x03
 * for the end. The clear text is PostScript that sets up the font
 * dictionary - FontMatrix, FontBBox, Encoding, and for a multiple master
 * font its WeightVector - and ends with `currentfile eexec`, after which
 * the binary is encrypted: r = 55665, c1 = 52845, c2 = 22719, and four
 * bytes of nothing first. Decrypted it is the Private dictionary: lenIV,
 * the Subrs array and the CharStrings dictionary, each entry
 * `<length> RD <bytes>` and each byte string encrypted again, with
 * r = 4330, and lenIV bytes of nothing first.
 *
 * NOTHING IN HERE IS POSTSCRIPT. The clear text and the Private
 * dictionary are read as the token patterns every Type 1 font writes,
 * which is what a font rasteriser of the era did too: no interpreter
 * runs, and an entry that does not match is skipped rather than guessed.
 */

#include "t1.h"
#include "kalloc.h"

#define T1_STACK    48
#define T1_DEPTH    10
#define T1_MASTERS  16
#define T1_FLEX      8

struct t1 {
    const uint8_t *data;        /* the .PFB, which outlives the face */
    uint32_t  data_len;
    char      fontname[64];
    uint8_t  *buf;              /* the decrypted Private part */
    uint32_t  len;
    int       ng, ns;
    uint32_t *goff;             /* charstring bytes, decrypted, in buf */
    uint16_t *glen;
    uint32_t *gname;            /* the name, in buf */
    uint8_t  *gnlen;
    uint32_t *soff;
    uint16_t *slen;
    int16_t  *width;            /* cache; 0x7FFF is not known yet */
    uint16_t  map[256];         /* code to glyph */
    int       nmaster;
    int32_t   wv[T1_MASTERS];   /* WeightVector, 16.16 */
};

/* ------------------------------------------------------------------ */
/* Encodings                                                           */
/* ------------------------------------------------------------------ */

/*
 * StandardEncoding, from the PostScript Language Reference Manual's
 * appendix: what a font that does not name its own encoding uses, and
 * what `seac` looks its two characters up in whatever the font's own is.
 */
static const char *const g_std_hi[] = {
    /* 0xA1 */ "exclamdown", "cent", "sterling", "fraction", "yen", "florin",
    "section", "currency", "quotesingle", "quotedblleft", "guillemotleft",
    "guilsinglleft", "guilsinglright", "fi", "fl", 0,
    /* 0xB1 */ "endash", "dagger", "daggerdbl", "periodcentered", 0,
    "paragraph", "bullet", "quotesinglbase", "quotedblbase", "quotedblright",
    "guillemotright", "ellipsis", "perthousand", 0, "questiondown", 0,
    /* 0xC1 */ "grave", "acute", "circumflex", "tilde", "macron", "breve",
    "dotaccent", "dieresis", 0, "ring", "cedilla", 0, "hungarumlaut",
    "ogonek", "caron", "emdash",
    /* 0xD1 */ 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    /* 0xE1 */ "AE", 0, "ordfeminine", 0, 0, 0, 0, "Lslash", "Oslash", "OE",
    "ordmasculine", 0, 0, 0, 0, 0,
    /* 0xF1 */ "ae", 0, 0, 0, "dotlessi", 0, 0, "lslash", "oslash", "oe",
    "germandbls", 0, 0, 0, 0
};

/* The printable ASCII range is the same in both encodings but for two. */
static const char *const g_ascii[] = {
    "space", "exclam", "quotedbl", "numbersign", "dollar", "percent",
    "ampersand", "quoteright", "parenleft", "parenright", "asterisk", "plus",
    "comma", "hyphen", "period", "slash", "zero", "one", "two", "three",
    "four", "five", "six", "seven", "eight", "nine", "colon", "semicolon",
    "less", "equal", "greater", "question", "at", "A", "B", "C", "D", "E",
    "F", "G", "H", "I", "J", "K", "L", "M", "N", "O", "P", "Q", "R", "S",
    "T", "U", "V", "W", "X", "Y", "Z", "bracketleft", "backslash",
    "bracketright", "asciicircum", "underscore", "quoteleft", "a", "b", "c",
    "d", "e", "f", "g", "h", "i", "j", "k", "l", "m", "n", "o", "p", "q",
    "r", "s", "t", "u", "v", "w", "x", "y", "z", "braceleft", "bar",
    "braceright", "asciitilde"
};

/* Windows-1252 from 0x80, by the glyph names Adobe gives those characters. */
static const char *const g_win_hi[] = {
    "Euro", 0, "quotesinglbase", "florin", "quotedblbase", "ellipsis",
    "dagger", "daggerdbl", "circumflex", "perthousand", "Scaron",
    "guilsinglleft", "OE", 0, "Zcaron", 0,
    0, "quoteleft", "quoteright", "quotedblleft", "quotedblright", "bullet",
    "endash", "emdash", "tilde", "trademark", "scaron", "guilsinglright",
    "oe", 0, "zcaron", "Ydieresis",
    "space", "exclamdown", "cent", "sterling", "currency", "yen",
    "brokenbar", "section", "dieresis", "copyright", "ordfeminine",
    "guillemotleft", "logicalnot", "hyphen", "registered", "macron",
    "degree", "plusminus", "twosuperior", "threesuperior", "acute", "mu",
    "paragraph", "periodcentered", "cedilla", "onesuperior", "ordmasculine",
    "guillemotright", "onequarter", "onehalf", "threequarters",
    "questiondown",
    "Agrave", "Aacute", "Acircumflex", "Atilde", "Adieresis", "Aring", "AE",
    "Ccedilla", "Egrave", "Eacute", "Ecircumflex", "Edieresis", "Igrave",
    "Iacute", "Icircumflex", "Idieresis",
    "Eth", "Ntilde", "Ograve", "Oacute", "Ocircumflex", "Otilde",
    "Odieresis", "multiply", "Oslash", "Ugrave", "Uacute", "Ucircumflex",
    "Udieresis", "Yacute", "Thorn", "germandbls",
    "agrave", "aacute", "acircumflex", "atilde", "adieresis", "aring", "ae",
    "ccedilla", "egrave", "eacute", "ecircumflex", "edieresis", "igrave",
    "iacute", "icircumflex", "idieresis",
    "eth", "ntilde", "ograve", "oacute", "ocircumflex", "otilde",
    "odieresis", "divide", "oslash", "ugrave", "uacute", "ucircumflex",
    "udieresis", "yacute", "thorn", "ydieresis"
};

static const char *std_name(int c)
{
    if (c >= 0x20 && c <= 0x7E) return g_ascii[c - 0x20];
    if (c >= 0xA1 && c <= 0xFF) return g_std_hi[c - 0xA1];
    return 0;
}

static const char *win_name(int c)
{
    if (c == 0x27) return "quotesingle";
    if (c == 0x60) return "grave";
    if (c >= 0x20 && c <= 0x7E) return g_ascii[c - 0x20];
    if (c >= 0x80 && c <= 0xFF) return g_win_hi[c - 0x80];
    return 0;
}

/* ------------------------------------------------------------------ */
/* Tokens                                                              */
/* ------------------------------------------------------------------ */

static int is_ws(int c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

/* Where `pat` first occurs in [p, end), or end. */
static const uint8_t *find(const uint8_t *p, const uint8_t *end, const char *pat)
{
    uint32_t n = 0, i;

    while (pat[n]) n++;
    for (; p + n <= end; p++) {
        for (i = 0; i < n && p[i] == (uint8_t)pat[i]; i++) ;
        if (i == n) return p;
    }
    return end;
}

static const uint8_t *skip_ws(const uint8_t *p, const uint8_t *end)
{
    while (p < end && is_ws(*p)) p++;
    return p;
}

/* An integer; 0 when there is none, and *ok says which. */
static const uint8_t *get_int(const uint8_t *p, const uint8_t *end,
                              int32_t *v, int *ok)
{
    int neg = 0, any = 0;
    int32_t n = 0;

    p = skip_ws(p, end);
    if (p < end && (*p == '-' || *p == '+')) neg = *p++ == '-';
    while (p < end && *p >= '0' && *p <= '9') {
        if (n < 100000000) n = n * 10 + (*p - '0');
        p++;
        any = 1;
    }
    *v = neg ? -n : n;
    *ok = any;
    return p;
}

/* A decimal number in 16.16, for the clear text's arrays. */
static const uint8_t *get_fix(const uint8_t *p, const uint8_t *end,
                              int32_t *v, int *ok)
{
    int32_t ip;
    int neg;
    int64_t frac = 0, div = 1;

    p = skip_ws(p, end);
    neg = p < end && *p == '-';
    p = get_int(p, end, &ip, ok);
    if (ip < 0) ip = -ip;
    if (p < end && *p == '.') {
        p++;
        while (p < end && *p >= '0' && *p <= '9') {
            if (div < 100000000) { frac = frac * 10 + (*p - '0'); div *= 10; }
            p++;
            *ok = 1;
        }
    }
    *v = (int32_t)(((int64_t)ip << 16) + (frac << 16) / div);
    if (neg) *v = -*v;
    return p;
}

static const uint8_t *get_word(const uint8_t *p, const uint8_t *end,
                               const uint8_t **w, int *n)
{
    p = skip_ws(p, end);
    *w = p;
    while (p < end && !is_ws(*p) && *p != '/' && *p != '[' && *p != ']'
           && *p != '{' && *p != '}')
        p++;
    *n = (int)(p - *w);
    return p;
}

static int word_is(const uint8_t *w, int n, const char *s)
{
    int i;

    for (i = 0; i < n && s[i] && w[i] == (uint8_t)s[i]; i++) ;
    return i == n && !s[i];
}

/* ------------------------------------------------------------------ */
/* Opening                                                             */
/* ------------------------------------------------------------------ */

static void decrypt(uint8_t *p, uint32_t n, uint16_t r)
{
    uint32_t i;

    for (i = 0; i < n; i++) {
        uint8_t c = p[i];

        p[i] = (uint8_t)(c ^ (r >> 8));
        r = (uint16_t)((c + r) * 52845u + 22719u);
    }
}

/*
 * One `<length> RD <bytes>` entry, the RD being whatever the font named
 * it - RD or -| - and exactly one space before the bytes, which may be
 * anything at all. The bytes are decrypted where they are.
 */
static const uint8_t *get_bytes(struct t1 *t, const uint8_t *p,
                                const uint8_t *end, int leniv,
                                uint32_t *off, uint16_t *len)
{
    int32_t n;
    int ok, wn;
    const uint8_t *w;

    p = get_int(p, end, &n, &ok);
    if (!ok || n < 0 || n > 65535) return 0;
    p = get_word(p, end, &w, &wn);
    if (!wn || p >= end) return 0;
    p++;                                    /* the one space */
    if (p + n > end) return 0;
    decrypt((uint8_t *)p, (uint32_t)n, 4330);
    if (leniv >= 0 && n >= leniv) {
        *off = (uint32_t)(p - t->buf) + (uint32_t)leniv;
        *len = (uint16_t)(n - leniv);
    } else {
        *off = (uint32_t)(p - t->buf);
        *len = 0;
    }
    return p + n;
}

static void t1_free(struct t1 *t)
{
    if (!t) return;
    kfree(t->buf);
    kfree(t->goff);
    kfree(t->glen);
    kfree(t->gname);
    kfree(t->gnlen);
    kfree(t->soff);
    kfree(t->slen);
    kfree(t->width);
    kfree(t);
}

static uint16_t by_name(const struct t1 *t, const char *name, int n)
{
    int g, i;

    if (!name) return 0;
    if (n < 0) for (n = 0; name[n]; n++) ;
    for (g = 0; g < t->ng; g++) {
        const uint8_t *s = t->buf + t->gname[g];

        if (t->gnlen[g] != n) continue;
        for (i = 0; i < n && s[i] == (uint8_t)name[i]; i++) ;
        if (i == n) return (uint16_t)g;
    }
    return 0;
}

static int read_private(struct t1 *t)
{
    const uint8_t *p = t->buf, *end = t->buf + t->len, *q;
    int32_t n, idx, leniv = 4;
    int ok, i, k;

    q = find(p, end, "/lenIV");
    if (q < find(p, end, "/Subrs")) {
        get_int(q + 6, end, &leniv, &ok);
        if (!ok) leniv = 4;
    }

    /* Subrs: `dup <i> <len> RD <bytes> NP`, until something else. */
    q = find(p, end, "/Subrs");
    if (q < end) {
        p = q;
        p = get_int(p + 6, end, &n, &ok);
        if (!ok || n < 0 || n > 8192) return -1;
        t->ns = (int)n;
        t->soff = kalloc((uint32_t)(n ? n : 1) * 4);
        t->slen = kalloc((uint32_t)(n ? n : 1) * 2);
        if (!t->soff || !t->slen) return -1;
        for (i = 0; i < n; i++) { t->soff[i] = 0; t->slen[i] = 0; }
        p = find(p, end, "dup");
        while (p < end) {
            const uint8_t *w;
            int wn;
            uint32_t off;
            uint16_t len;

            q = get_word(p, end, &w, &wn);
            if (!word_is(w, wn, "dup")) break;
            q = get_int(q, end, &idx, &ok);
            if (!ok) break;
            q = get_bytes(t, q, end, (int)leniv, &off, &len);
            if (!q) return -1;
            if (idx >= 0 && idx < n) { t->soff[idx] = off; t->slen[idx] = len; }
            q = get_word(q, end, &w, &wn);          /* NP, or | */
            if (word_is(w, wn, "noaccess")) q = get_word(q, end, &w, &wn);
            p = q;
        }
    }

    /* CharStrings: `/<name> <len> RD <bytes> ND`, until `end`. */
    p = find(p, end, "/CharStrings");
    if (p >= end) return -1;
    p = get_int(p + 12, end, &n, &ok);
    if (!ok || n <= 0 || n > 4096) return -1;
    n++;                        /* room for a .notdef the font lacks */
    t->goff  = kalloc((uint32_t)n * 4);
    t->glen  = kalloc((uint32_t)n * 2);
    t->gname = kalloc((uint32_t)n * 4);
    t->gnlen = kalloc((uint32_t)n);
    t->width = kalloc((uint32_t)n * 2);
    if (!t->goff || !t->glen || !t->gname || !t->gnlen || !t->width) return -1;

    /* Slot 0 is .notdef, whatever order the font gives them in. */
    t->goff[0] = 0; t->glen[0] = 0; t->gname[0] = 0; t->gnlen[0] = 0;
    k = 1;
    p = find(p, end, "/");
    while (p < end && *p == '/' && k <= n) {
        const uint8_t *nm = p + 1, *w;
        int nl = 0, wn, slot;
        uint32_t off;
        uint16_t len;

        while (nm + nl < end && !is_ws(nm[nl]) && nl < 63) nl++;
        slot = (nl == 7 && word_is(nm, 7, ".notdef")) ? 0 : k;
        if (slot == k && k >= n) break;
        q = get_bytes(t, nm + nl, end, (int)leniv, &off, &len);
        if (!q) return -1;
        t->goff[slot]  = off;
        t->glen[slot]  = len;
        t->gname[slot] = (uint32_t)(nm - t->buf);
        t->gnlen[slot] = (uint8_t)nl;
        if (slot) k++;
        q = get_word(q, end, &w, &wn);              /* ND, or |- */
        if (word_is(w, wn, "noaccess")) q = get_word(q, end, &w, &wn);
        p = skip_ws(q, end);
    }
    t->ng = k;
    for (i = 0; i < k; i++) t->width[i] = 0x7FFF;
    return k > 1 ? 0 : -1;
}

int t1_open(struct ttf *f, const uint8_t *data, uint32_t len)
{
    const uint8_t *clear = 0, *cend, *p, *q;
    uint32_t clen = 0, blen = 0, at = 0, i;
    struct t1 *t;
    int32_t v, bbox[4] = { 0, -200, 1000, 800 };
    int ok, c, symbol;

    for (i = 0; i < sizeof(*f); i++) ((uint8_t *)f)[i] = 0;

    /* The segments: the first clear one, and every binary one after it. */
    while (at + 6 <= len && data[at] == 0x80 && data[at + 1] != 3) {
        uint32_t n = (uint32_t)data[at + 2] | (uint32_t)data[at + 3] << 8
                   | (uint32_t)data[at + 4] << 16 | (uint32_t)data[at + 5] << 24;

        if (n > len - at - 6) return -1;
        if (data[at + 1] == 1 && !clear) { clear = data + at + 6; clen = n; }
        else if (data[at + 1] == 2) blen += n;
        at += 6 + n;
    }
    if (!clear || blen < 4 || clen < 16) return -1;
    if (clear[0] != '%' || clear[1] != '!') return -1;

    t = kalloc(sizeof(*t));
    if (!t) return -1;
    for (i = 0; i < sizeof(*t); i++) ((uint8_t *)t)[i] = 0;
    t->data = data;
    t->data_len = len;
    t->buf = kalloc(blen);
    if (!t->buf) { t1_free(t); return -1; }

    /* The binary, joined and decrypted, without its four leading bytes. */
    at = 0;
    {
        uint32_t o = 0;

        while (at + 6 <= len && data[at] == 0x80 && data[at + 1] != 3) {
            uint32_t n = (uint32_t)data[at + 2] | (uint32_t)data[at + 3] << 8
                       | (uint32_t)data[at + 4] << 16
                       | (uint32_t)data[at + 5] << 24;

            if (data[at + 1] == 2)
                for (i = 0; i < n; i++) t->buf[o++] = data[at + 6 + i];
            at += 6 + n;
        }
    }
    decrypt(t->buf, blen, 55665);
    for (i = 4; i < blen; i++) t->buf[i - 4] = t->buf[i];
    t->len = blen - 4;
    if (read_private(t) != 0) { t1_free(t); return -1; }

    cend = clear + clen;

    /* FontMatrix: the em is the reciprocal of its first number. */
    f->units_per_em = 1000;
    p = find(clear, cend, "/FontMatrix");
    if (p < cend) {
        p = find(p, cend, "[");
        /* Read as a decimal fraction rather than in 16.16, where 0.001
           is 65/65536 and its reciprocal 1008. */
        if (p < cend) {
            uint32_t frac = 0, div = 1;

            p = skip_ws(p + 1, cend);
            if (p + 1 < cend && p[0] == '0' && p[1] == '.') {
                for (p += 2; p < cend && *p >= '0' && *p <= '9' && div < 100000000; p++) {
                    frac = frac * 10 + (uint32_t)(*p - '0');
                    div *= 10;
                }
                if (frac) f->units_per_em = (uint16_t)((div + frac / 2) / frac);
            }
            if (f->units_per_em < 16) f->units_per_em = 1000;
        }
    }

    p = find(clear, cend, "/FontBBox");
    if (p < cend) {
        for (p += 9; p < cend && (is_ws(*p) || *p == '{' || *p == '['); p++) ;
        for (c = 0; c < 4; c++) {
            p = get_fix(p, cend, &v, &ok);
            if (!ok) break;
            bbox[c] = v >> 16;
        }
    }

    p = find(clear, cend, "/FontName");
    if (p < cend) {
        p = skip_ws(p + 9, cend);
        if (p < cend && *p == '/') {
            int k = 0;

            for (p++; p < cend && !is_ws(*p) && k < 63; p++) t->fontname[k++] = (char)*p;
            t->fontname[k] = 0;
        }
    }

    p = find(clear, cend, "/UnderlinePosition");
    if (p < cend) { get_int(p + 18, cend, &v, &ok); if (ok) f->under_pos = (int16_t)v; }
    p = find(clear, cend, "/UnderlineThickness");
    if (p < cend) { get_int(p + 19, cend, &v, &ok); if (ok) f->under_size = (int16_t)v; }

    /* A multiple master font: the instance its WeightVector names. */
    p = find(clear, cend, "/WeightVector");
    if (p < cend) {
        p = find(p, cend, "[");
        for (p++; p < cend && t->nmaster < T1_MASTERS; ) {
            p = get_fix(p, cend, &v, &ok);
            if (!ok) break;
            t->wv[t->nmaster++] = v;
        }
    }

    /* The encoding: StandardEncoding, or `dup <code> /<name> put`s. */
    p = find(clear, cend, "/Encoding");
    q = find(p, cend, "StandardEncoding");
    symbol = p < cend && !(q < cend && q - p < 24);
    for (c = 0; c < 256; c++)
        t->map[c] = symbol ? 0 : by_name(t, win_name(c), -1);
    if (symbol) {
        for (p = find(p, cend, "dup "); p < cend; p = find(p, cend, "dup ")) {
            const uint8_t *nm;
            int nl = 0;

            p = get_int(p + 4, cend, &v, &ok);
            p = skip_ws(p, cend);
            if (!ok || p >= cend || *p != '/' || v < 0 || v > 255) continue;
            nm = ++p;
            while (p < cend && !is_ws(*p) && *p != '/') p++, nl++;
            t->map[v] = by_name(t, (const char *)nm, nl);
        }
    }

    f->t1          = t;
    f->symbol      = symbol;
    f->num_glyphs  = (uint16_t)t->ng;
    f->ascender    = (int16_t)bbox[3];
    f->descender   = (int16_t)bbox[1];
    f->win_ascent  = (uint16_t)(bbox[3] > 0 ? bbox[3] : 0);
    f->win_descent = (uint16_t)(bbox[1] < 0 ? -bbox[1] : 0);
    f->strike_pos  = (int16_t)(f->units_per_em * 3 / 10);
    f->strike_size = f->under_size ? f->under_size : (int16_t)(f->units_per_em / 20);
    f->weight      = 400;

    {
        int32_t sum = 0, cnt = 0, mx = 0, g;

        for (g = 1; g < t->ng; g++) {
            int w = t1_advance(f, (uint16_t)g);

            if (w > mx) mx = w;
            if (w > 0) { sum += w; cnt++; }
        }
        f->avg_width   = (int16_t)(cnt ? sum / cnt : 0);
        f->max_advance = (uint16_t)mx;
    }
    return 0;
}

void t1_close(struct ttf *f)
{
    t1_free((struct t1 *)f->t1);
    f->t1 = 0;
}

uint16_t t1_glyph(const struct ttf *f, uint32_t code)
{
    const struct t1 *t = (const struct t1 *)f->t1;

    if (!t || code > 255) return 0;
    return t->map[code];
}

const char *t1_font_name(const struct ttf *f)
{
    const struct t1 *t = (const struct t1 *)f->t1;

    return t && t->fontname[0] ? t->fontname : "Type1";
}

int t1_file(const struct ttf *f, uint8_t **out, uint32_t *l1, uint32_t *l2,
            uint32_t *l3)
{
    const struct t1 *t = (const struct t1 *)f->t1;
    uint32_t at = 0, o = 0, part[3] = { 0, 0, 0 }, total = 0, i;
    int seen_bin = 0;
    uint8_t *b;

    if (!t) return -1;
    /* Clear text before the binary is Length1, the binary Length2, and
       whatever follows it - the zeros and cleartomark - Length3. */
    for (at = 0; at + 6 <= t->data_len && t->data[at] == 0x80
                 && t->data[at + 1] != 3; ) {
        const uint8_t *d = t->data + at;
        uint32_t n = (uint32_t)d[2] | (uint32_t)d[3] << 8
                   | (uint32_t)d[4] << 16 | (uint32_t)d[5] << 24;

        if (n > t->data_len - at - 6) return -1;
        if (d[1] == 2) { part[1] += n; seen_bin = 1; }
        else part[seen_bin ? 2 : 0] += n;
        at += 6 + n;
    }
    total = part[0] + part[1] + part[2];
    b = kalloc(total ? total : 1);
    if (!b) return -1;
    for (at = 0; at + 6 <= t->data_len && t->data[at] == 0x80
                 && t->data[at + 1] != 3; ) {
        const uint8_t *d = t->data + at;
        uint32_t n = (uint32_t)d[2] | (uint32_t)d[3] << 8
                   | (uint32_t)d[4] << 16 | (uint32_t)d[5] << 24;

        for (i = 0; i < n; i++) b[o++] = d[6 + i];
        at += 6 + n;
    }
    *out = b;
    *l1 = part[0];
    *l2 = part[1];
    *l3 = part[2];
    return 0;
}

const char *t1_glyph_name(const struct ttf *f, uint16_t g, int *len)
{
    const struct t1 *t = (const struct t1 *)f->t1;

    if (!t || g >= t->ng || !t->gnlen[g]) return 0;
    *len = t->gnlen[g];
    return (const char *)t->buf + t->gname[g];
}

/* ------------------------------------------------------------------ */
/* Charstrings                                                         */
/* ------------------------------------------------------------------ */

struct run {
    const struct t1 *t;
    struct ttf_outline *o;      /* NULL when only the width is wanted */
    int64_t st[T1_STACK];
    int     sp;
    int64_t x, y;               /* the current point, 16.16 */
    int64_t ox, oy;             /* where a seac accent is placed */
    int     open;               /* a contour has been started */
    int     width_set;
    int32_t width;
    int64_t sbx;                /* the glyph's own, from its hsbw */
    int     flex, nflex;
    int64_t fx[T1_FLEX], fy[T1_FLEX];
    int     results;            /* othersubr results left for pop */
    int     done;
    int     bad;
};

static int32_t round16(int64_t v)
{
    return (int32_t)((v + 0x8000) >> 16);
}

static void point(struct run *r, int64_t x, int64_t y, uint8_t on)
{
    struct ttf_outline *o = r->o;

    if (!o) return;
    if (o->npoints >= TTF_MAX_POINTS) { r->bad = 1; return; }
    o->x[o->npoints]  = round16(x + r->ox);
    o->y[o->npoints]  = round16(y + r->oy);
    o->on[o->npoints] = on;
    o->npoints++;
}

static void close_contour(struct run *r)
{
    struct ttf_outline *o = r->o;

    if (!r->open) return;
    r->open = 0;
    if (!o) return;
    if (o->ncontours >= TTF_MAX_CONTOURS) { r->bad = 1; return; }
    o->end[o->ncontours++] = (uint16_t)(o->npoints - 1);
}

/* A path operator on a contour that has not been started starts one. */
static void begin(struct run *r)
{
    if (r->open) return;
    r->open = 1;
    point(r, r->x, r->y, 1);
}

static void line_to(struct run *r, int64_t dx, int64_t dy)
{
    begin(r);
    r->x += dx;
    r->y += dy;
    point(r, r->x, r->y, 1);
}

static void curve_to(struct run *r, int64_t x1, int64_t y1, int64_t x2,
                     int64_t y2, int64_t x3, int64_t y3)
{
    begin(r);
    point(r, x1, y1, 2);
    point(r, x2, y2, 2);
    point(r, x3, y3, 1);
    r->x = x3;
    r->y = y3;
}

static void rcurve(struct run *r, int64_t dx1, int64_t dy1, int64_t dx2,
                   int64_t dy2, int64_t dx3, int64_t dy3)
{
    int64_t x1 = r->x + dx1, y1 = r->y + dy1;
    int64_t x2 = x1 + dx2, y2 = y1 + dy2;

    curve_to(r, x1, y1, x2, y2, x2 + dx3, y2 + dy3);
}

static void move_to(struct run *r, int64_t dx, int64_t dy)
{
    r->x += dx;
    r->y += dy;
    if (r->flex) return;                /* a flex point, not a new contour */
    close_contour(r);
}

static int exec(struct run *r, const uint8_t *p, uint32_t n, int depth);

static int run_glyph(struct run *r, uint16_t g, int depth)
{
    const struct t1 *t = r->t;

    if (g >= t->ng || !t->glen[g]) return 0;
    return exec(r, t->buf + t->goff[g], t->glen[g], depth);
}

/*
 * callothersubr: what the font's OtherSubrs would have done in
 * PostScript, for the ones a font may call. Results are left on the
 * operand stack where the arguments were, and each `pop` takes one.
 */
static void othersubr(struct run *r, int which, int nargs)
{
    const struct t1 *t = r->t;
    int base = r->sp - nargs, i, j;

    switch (which) {
    case 0:                             /* flex: two curves */
        if (r->nflex >= 7) {
            curve_to(r, r->fx[1], r->fy[1], r->fx[2], r->fy[2],
                     r->fx[3], r->fy[3]);
            curve_to(r, r->fx[4], r->fy[4], r->fx[5], r->fy[5],
                     r->fx[6], r->fy[6]);
        }
        r->flex = 0;
        if (nargs >= 3) {
            r->sp = base;
            r->st[r->sp++] = r->x;
            r->st[r->sp++] = r->y;
            r->results = 2;
        }
        return;
    case 1:                             /* flex begins */
        begin(r);
        r->flex = 1;
        r->nflex = 0;
        r->results = 0;
        return;
    case 2:                             /* a flex point */
        if (r->nflex < T1_FLEX) {
            r->fx[r->nflex] = r->x;
            r->fy[r->nflex] = r->y;
            r->nflex++;
        }
        r->results = 0;
        return;
    case 14: case 15: case 16: case 17: case 18: {
        static const int counts[] = { 1, 2, 3, 4, 6 };
        int pts = counts[which - 14], k = t->nmaster;

        if (k < 2 || nargs != pts * k) break;
        for (i = 0; i < pts; i++) {
            int64_t v = r->st[base + i];

            for (j = 1; j < k; j++)
                v += (r->st[base + pts + i * (k - 1) + (j - 1)] * t->wv[j]) >> 16;
            r->st[base + i] = v;
        }
        r->sp = base + pts;
        r->results = pts;
        return;
    }
    default:                            /* 3, hint replacement, and the rest */
        break;
    }
    r->results = nargs;
}

static int exec(struct run *r, const uint8_t *p, uint32_t n, int depth)
{
    const uint8_t *end = p + n;
    int64_t *s = r->st;

    if (depth > T1_DEPTH) return -1;

    while (p < end && !r->done && !r->bad) {
        int v = *p++;

        if (v >= 32) {
            int64_t num;

            if (r->sp >= T1_STACK) return -1;
            if (v <= 246) num = v - 139;
            else if (v <= 250) {
                if (p >= end) return -1;
                num = (v - 247) * 256 + *p++ + 108;
            } else if (v <= 254) {
                if (p >= end) return -1;
                num = -(v - 251) * 256 - *p++ - 108;
            } else {
                if (p + 4 > end) return -1;
                num = (int32_t)((uint32_t)p[0] << 24 | (uint32_t)p[1] << 16
                                | (uint32_t)p[2] << 8 | p[3]);
                p += 4;
            }
            s[r->sp++] = num << 16;
            continue;
        }

        switch (v) {
        case 1: case 3:                         /* hstem, vstem */
            r->sp = 0;
            break;
        case 4:                                 /* vmoveto */
            if (r->sp < 1) return -1;
            move_to(r, 0, s[r->sp - 1]);
            r->sp = 0;
            break;
        case 5:                                 /* rlineto */
            if (r->sp < 2) return -1;
            line_to(r, s[r->sp - 2], s[r->sp - 1]);
            r->sp = 0;
            break;
        case 6:                                 /* hlineto */
            if (r->sp < 1) return -1;
            line_to(r, s[r->sp - 1], 0);
            r->sp = 0;
            break;
        case 7:                                 /* vlineto */
            if (r->sp < 1) return -1;
            line_to(r, 0, s[r->sp - 1]);
            r->sp = 0;
            break;
        case 8:                                 /* rrcurveto */
            if (r->sp < 6) return -1;
            rcurve(r, s[r->sp - 6], s[r->sp - 5], s[r->sp - 4],
                   s[r->sp - 3], s[r->sp - 2], s[r->sp - 1]);
            r->sp = 0;
            break;
        case 9:                                 /* closepath */
            close_contour(r);
            r->sp = 0;
            break;
        case 10: {                              /* callsubr */
            int64_t i;

            if (r->sp < 1) return -1;
            i = s[--r->sp] >> 16;
            if (i < 0 || i >= r->t->ns || !r->t->slen[i]) return -1;
            if (exec(r, r->t->buf + r->t->soff[i], r->t->slen[i], depth + 1))
                return -1;
            break;
        }
        case 11:                                /* return */
            return 0;
        case 13:                                /* hsbw */
            if (r->sp < 2) return -1;
            r->x = s[r->sp - 2];
            r->y = 0;
            if (!r->width_set) {
                r->width = round16(s[r->sp - 1]);
                r->sbx = r->x;
                r->width_set = 1;
                if (!r->o) { r->done = 1; return 0; }
            }
            r->sp = 0;
            break;
        case 14:                                /* endchar */
            close_contour(r);
            r->done = 1;
            return 0;
        case 21:                                /* rmoveto */
            if (r->sp < 2) return -1;
            move_to(r, s[r->sp - 2], s[r->sp - 1]);
            r->sp = 0;
            break;
        case 22:                                /* hmoveto */
            if (r->sp < 1) return -1;
            move_to(r, s[r->sp - 1], 0);
            r->sp = 0;
            break;
        case 30:                                /* vhcurveto */
            if (r->sp < 4) return -1;
            rcurve(r, 0, s[r->sp - 4], s[r->sp - 3], s[r->sp - 2],
                   s[r->sp - 1], 0);
            r->sp = 0;
            break;
        case 31:                                /* hvcurveto */
            if (r->sp < 4) return -1;
            rcurve(r, s[r->sp - 4], 0, s[r->sp - 3], s[r->sp - 2],
                   0, s[r->sp - 1]);
            r->sp = 0;
            break;
        case 12: {
            int e;

            if (p >= end) return -1;
            e = *p++;
            switch (e) {
            case 0:                             /* dotsection */
            case 1: case 2:                     /* vstem3, hstem3 */
                r->sp = 0;
                break;
            case 6: {                           /* seac */
                int64_t asb, adx, ady;
                int bc, ac;
                uint16_t bg, ag;

                if (r->sp < 5) return -1;
                asb = s[r->sp - 5];
                adx = s[r->sp - 4];
                ady = s[r->sp - 3];
                bc  = (int)(s[r->sp - 2] >> 16);
                ac  = (int)(s[r->sp - 1] >> 16);
                r->sp = 0;
                bg = by_name(r->t, std_name(bc), -1);
                ag = by_name(r->t, std_name(ac), -1);
                if (run_glyph(r, bg, depth + 1)) return -1;
                close_contour(r);
                r->done = 0;
                /* The accent's sidebearing point goes adx from the
                   composite's, so its origin is asb short of that. */
                r->ox = adx + r->sbx - asb;
                r->oy = ady;
                if (run_glyph(r, ag, depth + 1)) return -1;
                close_contour(r);
                r->done = 1;
                return 0;
            }
            case 7:                             /* sbw */
                if (r->sp < 4) return -1;
                r->x = s[r->sp - 4];
                r->y = s[r->sp - 3];
                if (!r->width_set) {
                    r->width = round16(s[r->sp - 2]);
                    r->sbx = r->x;
                    r->width_set = 1;
                    if (!r->o) { r->done = 1; return 0; }
                }
                r->sp = 0;
                break;
            case 12:                            /* div */
                if (r->sp < 2) return -1;
                if (s[r->sp - 1] == 0) return -1;
                s[r->sp - 2] = (s[r->sp - 2] << 16) / s[r->sp - 1];
                r->sp--;
                break;
            case 16: {                          /* callothersubr */
                int which, nargs;

                if (r->sp < 2) return -1;
                which = (int)(s[--r->sp] >> 16);
                nargs = (int)(s[--r->sp] >> 16);
                if (nargs < 0 || nargs > r->sp) return -1;
                othersubr(r, which, nargs);
                break;
            }
            case 17:                            /* pop */
                if (r->results > 0) r->results--;
                else if (r->sp < T1_STACK) s[r->sp++] = 0;
                break;
            case 33:                            /* setcurrentpoint */
                if (r->sp < 2) return -1;
                r->x = s[r->sp - 2];
                r->y = s[r->sp - 1];
                r->sp = 0;
                break;
            default:
                r->sp = 0;
                break;
            }
            break;
        }
        default:
            r->sp = 0;
            break;
        }
    }
    return r->bad ? -1 : 0;
}

static void run_init(struct run *r, const struct ttf *f, struct ttf_outline *o)
{
    uint32_t i;

    for (i = 0; i < sizeof(*r); i++) ((uint8_t *)r)[i] = 0;
    r->t = (const struct t1 *)f->t1;
    r->o = o;
}

int t1_advance(const struct ttf *f, uint16_t g)
{
    struct t1 *t = (struct t1 *)f->t1;
    struct run r;

    if (!t || g >= t->ng) return 0;
    if (t->width[g] != 0x7FFF) return t->width[g];
    run_init(&r, f, 0);
    if (run_glyph(&r, g, 0) != 0 || !r.width_set) r.width = 0;
    t->width[g] = (int16_t)r.width;
    return r.width;
}

int t1_outline(const struct ttf *f, uint16_t g, struct ttf_outline *out)
{
    struct run r;

    out->npoints = 0;
    out->ncontours = 0;
    if (!f->t1 || g >= ((const struct t1 *)f->t1)->ng) return -1;
    run_init(&r, f, out);
    if (run_glyph(&r, g, 0) != 0) {
        out->npoints = 0;
        out->ncontours = 0;
        return -1;
    }
    close_contour(&r);
    return 0;
}
