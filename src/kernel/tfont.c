/*
 * tfont.c - the fonts a program asks for: Liberation, mapped from a
 * LOGFONT, measured in device pixels and drawn bilevel.
 *
 * See tfont.h for the shape and "A font we are allowed to ship" in
 * CLAUDE.md for why these faces. The chrome never comes through here:
 * the system font stays in font.c, at its size, and a font object that
 * maps to it is drawn exactly as it was before this file existed.
 */

#include "tfont.h"
#include "ttf.h"
#include "t1.h"
#include "kalloc.h"
#include "serial.h"
#include "hinttest.h"

const uint8_t *mod_image(const char *name, uint32_t *size);

/* ------------------------------------------------------------------ */
/* The faces                                                           */
/* ------------------------------------------------------------------ */

/* Indexed by family, then by style - TF_BOLD and TF_ITALIC are bits, so
   the four styles are 0 to 3 in that order. These are the boot module
   names, which are the files in fonts/. */
static const char *const g_files[TF_FAMILIES][4] = {
    { "LiberationSans-Regular.ttf",  "LiberationSans-Bold.ttf",
      "LiberationSans-Italic.ttf",   "LiberationSans-BoldItalic.ttf" },
    { "LiberationSerif-Regular.ttf", "LiberationSerif-Bold.ttf",
      "LiberationSerif-Italic.ttf",  "LiberationSerif-BoldItalic.ttf" },
    { "LiberationMono-Regular.ttf",  "LiberationMono-Bold.ttf",
      "LiberationMono-Italic.ttf",   "LiberationMono-BoldItalic.ttf" },
};

static const char *const g_names[TF_FAMILIES] = {
    "Liberation Sans", "Liberation Serif", "Liberation Mono"
};

static struct ttf g_face[TF_FAMILIES][4];
static int        g_state[TF_FAMILIES][4];      /* 0 untried, 1 open, -1 not */

/*
 * **FACES ADDED AT RUN TIME**: by a program through AddFontResource -
 * Office 4.2's setup draws its billboards in its own TrueType files - and
 * by the boot, from WIN.INI's [fonts], which is how 3.1 made an
 * installed font usable by everybody (see gdi_ini_fonts). A face added
 * this way is drawn AS ITSELF; mapping it to Liberation would be a font
 * called one thing drawn as another.
 *
 * **A FILE IS ONE STYLE AND A FAMILY IS UP TO FOUR FILES**, joined by the
 * family name in each file's own name table - Book Antiqua is four files
 * and one family. Which style a file is comes from its head table's
 * macStyle. A family is listed once, and a style it does not have is
 * drawn from one it does, upright, which is the fallback a missing
 * Liberation style gets.
 */
#define TF_ADDED_MAX 32         /* families */
#define TF_FILE_MAX  64         /* files */

static struct {
    int        used;
    int        refs;
    int        fam;
    int        style;
    char       path[128];
    uint8_t   *buf;
    struct ttf face;
} g_file[TF_FILE_MAX];

static struct {
    int  used;
    char name[LF_FACESIZE + 1];
    int  file[4];               /* index into g_file, or -1 */
} g_added[TF_ADDED_MAX];

void gdi_ini_fonts(void);

static int same_path(const char *a, const char *b)
{
    while (*a && *b) {
        int x = *a++, y = *b++;
        if (x >= 'a' && x <= 'z') x -= 32;
        if (y >= 'a' && y <= 'z') y -= 32;
        if (x != y) return 0;
    }
    return !*a && !*b;
}

static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* A table's offset and length out of the directory, or 0. */
static uint32_t table_of(const uint8_t *f, uint32_t len, const char *tag,
                         uint32_t *tlen)
{
    uint32_t n, i;

    if (len < 12) return 0;
    n = be16(f + 4);
    for (i = 0; i < n && 12 + i * 16 + 16 <= len; i++) {
        const uint8_t *r = f + 12 + i * 16;
        if (r[0] == tag[0] && r[1] == tag[1] && r[2] == tag[2] && r[3] == tag[3]) {
            uint32_t t = be32(r + 8), l = be32(r + 12);
            if (t + l > len) return 0;
            *tlen = l;
            return t;
        }
    }
    return 0;
}

/*
 * The family name, name ID 1, out of the `name` table: the Windows
 * record if there is one, its UTF-16 read a byte at a time because a
 * family name a 1993 program asks for is ASCII, and otherwise the
 * Macintosh one, which is ASCII already.
 */
static int family_name(const uint8_t *f, uint32_t len, char *out, int max)
{
    uint32_t i, tlen = 0, t = table_of(f, len, "name", &tlen);
    int best = -1, k;

    if (!t || t + 6 > len) return 0;

    {
        uint32_t count = be16(f + t + 2), strs = t + be16(f + t + 4);

        for (i = 0; i < count && t + 6 + i * 12 + 12 <= len; i++) {
            const uint8_t *r = f + t + 6 + i * 12;
            uint16_t plat = be16(r), id = be16(r + 6);
            uint16_t l = be16(r + 8), o = be16(r + 10);
            int j = 0;

            if (id != 1 || strs + o + l > len) continue;
            if (plat == 3) {
                for (k = 1; k < l && j < max - 1; k += 2) out[j++] = (char)f[strs + o + k];
                out[j] = 0;
                return j;
            }
            if (plat == 1 && best < 0) {
                for (k = 0; k < l && j < max - 1; k++) out[j++] = (char)f[strs + o + k];
                out[j] = 0;
                best = j;
            }
        }
    }
    return best > 0 ? best : 0;
}

/* head.macStyle: bit 0 bold, bit 1 italic - TF_BOLD and TF_ITALIC. */
static int file_style(const uint8_t *f, uint32_t len)
{
    uint32_t tlen = 0, t = table_of(f, len, "head", &tlen);

    if (!t || tlen < 46) return 0;
    return be16(f + t + 44) & (TF_BOLD | TF_ITALIC);
}

static int name_eq(const char *a, const char *b);

static int add_face(const char *path, const uint8_t *data, uint32_t len,
                    const char *t1name, int t1style);

int tfont_add(const char *path, const uint8_t *data, uint32_t len)
{
    return add_face(path, data, len, NULL, 0);
}

/*
 * A Type 1 font, which ATM made usable by every program - so its name is
 * the one ATM.INI gives it, out of the .PFM beside it, rather than
 * anything in the font file, and its style is the .PFM's too.
 */
int tfont_add_type1(const char *path, const uint8_t *data, uint32_t len,
                    const char *name, int style)
{
    return add_face(path, data, len, name, style);
}

static int add_face(const char *path, const uint8_t *data, uint32_t len,
                    const char *t1name, int t1style)
{
    char name[LF_FACESIZE + 1];
    int i, k, fi = -1, fam = -1, style;

    for (i = 0; i < TF_FILE_MAX; i++) {
        if (g_file[i].used && same_path(g_file[i].path, path)) {
            g_file[i].refs++;
            return 1;
        }
        if (!g_file[i].used && fi < 0) fi = i;
    }
    if (fi < 0) {
        kprintf("tfont: all %d added font files are taken\n", TF_FILE_MAX);
        return 0;
    }
    if (t1name) {
        for (i = 0; t1name[i] && i < LF_FACESIZE; i++) name[i] = t1name[i];
        name[i] = 0;
        if (t1_open(&g_file[fi].face, data, len) != 0) {
            kprintf("tfont: \"%s\" is not a Type 1 font this can read\n", path);
            return 0;
        }
        style = t1style & (TF_BOLD | TF_ITALIC);
    } else {
        if (!family_name(data, len, name, (int)sizeof(name)) ||
            ttf_open(&g_file[fi].face, data, len) != 0) {
            kprintf("tfont: \"%s\" is not a TrueType font this can read\n", path);
            return 0;
        }
        style = file_style(data, len);
    }

    for (k = 0; k < TF_ADDED_MAX; k++)
        if (g_added[k].used && name_eq(g_added[k].name, name)) { fam = k; break; }
    if (fam < 0) {
        for (k = 0; k < TF_ADDED_MAX; k++) if (!g_added[k].used) { fam = k; break; }
        if (fam < 0) {
            kprintf("tfont: all %d added families are taken\n", TF_ADDED_MAX);
            return 0;
        }
        g_added[fam].used = 1;
        for (i = 0; name[i] && i < LF_FACESIZE; i++) g_added[fam].name[i] = name[i];
        g_added[fam].name[i] = 0;
        for (i = 0; i < 4; i++) g_added[fam].file[i] = -1;
    }
    if (g_added[fam].file[style] >= 0) {
        kprintf("tfont: \"%s\" style %d is already here, from %s\n",
                name, style, g_file[g_added[fam].file[style]].path);
        if (g_file[fi].face.t1) t1_close(&g_file[fi].face);
        return 0;
    }

    for (i = 0; path[i] && i < (int)sizeof(g_file[fi].path) - 1; i++)
        g_file[fi].path[i] = path[i];
    g_file[fi].path[i] = 0;
    g_file[fi].buf   = (uint8_t *)data;
    g_file[fi].refs  = 1;
    g_file[fi].fam   = fam;
    g_file[fi].style = style;
    g_file[fi].used  = 1;
    g_added[fam].file[style] = fi;
    kprintf("tfont: \"%s\"%s%s added from %s\n", name,
            (style & TF_BOLD) ? " bold" : "",
            (style & TF_ITALIC) ? " italic" : "", path);
    return 1;
}

static void forget_face(const struct ttf *f);

int tfont_remove(const char *path)
{
    int i, k;

    for (i = 0; i < TF_FILE_MAX; i++)
        if (g_file[i].used && same_path(g_file[i].path, path)) {
            if (--g_file[i].refs <= 0) {
                int fam = g_file[i].fam;

                kprintf("tfont: \"%s\" style %d removed\n",
                        g_added[fam].name, g_file[i].style);
                g_added[fam].file[g_file[i].style] = -1;
                if (g_file[i].face.t1) t1_close(&g_file[i].face);
                forget_face(&g_file[i].face);
                kfree(g_file[i].buf);
                g_file[i].used = 0;
                for (k = 0; k < 4 && g_added[fam].file[k] < 0; k++) ;
                if (k == 4) g_added[fam].used = 0;
            }
            return 1;
        }
    return 0;
}

int tfont_family_count(void)
{
    gdi_ini_fonts();
    return TF_FAMILIES + TF_ADDED_MAX;
}

/* An added family's face in a style, exactly: no fallback. */
static const struct ttf *added_face(int k, int style)
{
    int f;

    if (!g_added[k].used || style < 0 || style > 3) return NULL;
    f = g_added[k].file[style];
    return f >= 0 ? &g_file[f].face : NULL;
}

static const struct ttf *face_of(int family, int style)
{
    if (family >= TF_FAMILIES && family < TF_FAMILIES + TF_ADDED_MAX) {
        int k = family - TF_FAMILIES, s;
        const struct ttf *t = added_face(k, style);

        /* The nearest style it has: the regular, then any. */
        if (!t) t = added_face(k, 0);
        for (s = 1; !t && s < 4; s++) t = added_face(k, s);
        return t;
    }
    if (family < 0 || family >= TF_FAMILIES || style < 0 || style > 3)
        return NULL;

    if (!g_state[family][style]) {
        uint32_t len = 0;
        const uint8_t *img = mod_image(g_files[family][style], &len);

        g_state[family][style] =
            (img && ttf_open(&g_face[family][style], img, len) == 0) ? 1 : -1;
        if (g_state[family][style] < 0)
            kprintf("tfont: %s is not here\n", g_files[family][style]);
    }
    if (g_state[family][style] > 0) return &g_face[family][style];

    /* A missing style falls back to the regular face, which is a real
       face drawn upright rather than nothing at all. */
    if (style) return face_of(family, 0);
    return NULL;
}

int tfont_available(int family)
{
    return face_of(family, 0) != NULL;
}

int tfont_has_style(int family, int style)
{
    if (family >= TF_FAMILIES && family < TF_FAMILIES + TF_ADDED_MAX)
        return added_face(family - TF_FAMILIES, style) != NULL;
    return tfont_available(family);
}

const char *tfont_family_name(int family)
{
    if (family >= TF_FAMILIES && family < TF_FAMILIES + TF_ADDED_MAX)
        return g_added[family - TF_FAMILIES].used
             ? g_added[family - TF_FAMILIES].name : NULL;
    return (family >= 0 && family < TF_FAMILIES) ? g_names[family] : NULL;
}

/* ------------------------------------------------------------------ */
/* The mapper                                                          */
/* ------------------------------------------------------------------ */

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

static int name_is(const char *a, const char *b)
{
    while (*a && *b && lower((uint8_t)*a) == lower((uint8_t)*b)) { a++; b++; }
    return !*a && !*b;
}

static int name_eq(const char *a, const char *b) { return name_is(a, b); }

/*
 * **WHICH NAMES ARE WHICH WAS MEASURED**, by logging every CreateFont the
 * shipped desktop makes in one boot: Clock asks for "arial", Windows
 * Tutorial for "Times New Roman" - the two TrueType requests - and
 * CHARMAP, PIFEDIT, CONTROL, WINHELP, PACKAGER and MPLAYER ask for
 * "Helv", "MS Sans Serif" and "System", which in 3.1 were RASTER fonts.
 * TERMINAL asks for "Fixedsys", raster too.
 *
 * So the raster names stay on the system font, which is this project's
 * recreation of exactly that face and what those programs have drawn in
 * since they first ran here; the TrueType names and their metric twins
 * go to Liberation; and a name nobody here knows is decided by the
 * family bits the program set, which is what 3.1's mapper fell back on.
 * A serif or fixed raster face has no system-font equivalent, so those
 * go to the Liberation family of the same kind.
 */
static const struct { const char *name; int family; } g_known[] = {
    { "system",          TF_SYSTEM }, { "helv",            TF_SYSTEM },
    { "ms sans serif",   TF_SYSTEM }, { "fixedsys",        TF_SYSTEM },
    { "terminal",        TF_SYSTEM }, { "small fonts",     TF_SYSTEM },

    { "arial",           TF_SANS   }, { "liberation sans", TF_SANS   },
    { "arimo",           TF_SANS   }, { "helvetica",       TF_SANS   },

    { "times new roman", TF_SERIF  }, { "liberation serif", TF_SERIF },
    { "tinos",           TF_SERIF  }, { "times",           TF_SERIF  },
    { "tms rmn",         TF_SERIF  }, { "ms serif",        TF_SERIF  },

    { "courier new",     TF_MONO   }, { "liberation mono", TF_MONO   },
    { "cousine",         TF_MONO   }, { "courier",         TF_MONO   },
};

#define FF_MASK      0xF0
#define FF_ROMAN_    0x10
#define FF_SWISS_    0x20
#define FF_MODERN_   0x30
#define PITCH_MASK   0x03
#define FIXED_PITCH_ 0x01

void tfont_map(const LOGFONT16 *lf, struct tfont_map *out)
{
    char name[LF_FACESIZE + 1];
    int i, family = TF_SYSTEM, found = 0;

    for (i = 0; i < LF_FACESIZE && lf->lfFaceName[i]; i++)
        name[i] = lf->lfFaceName[i];
    name[i] = 0;

    /* A face a program added asks for itself by name, and wins over the
       table below: it is what the program meant. */
    gdi_ini_fonts();
    for (i = 0; i < TF_ADDED_MAX; i++)
        if (g_added[i].used && name_is(name, g_added[i].name)) {
            out->family = TF_FAMILIES + i;
            out->style  = (lf->lfWeight >= 600 ? TF_BOLD : 0) |
                          (lf->lfItalic ? TF_ITALIC : 0);
            return;
        }

    for (i = 0; i < (int)(sizeof g_known / sizeof g_known[0]); i++)
        if (name_is(name, g_known[i].name)) {
            family = g_known[i].family;
            found = 1;
            break;
        }

    if (!found) {
        int pf = lf->lfPitchAndFamily;

        if ((pf & FF_MASK) == FF_ROMAN_)                 family = TF_SERIF;
        else if ((pf & FF_MASK) == FF_SWISS_)            family = TF_SANS;
        else if ((pf & FF_MASK) == FF_MODERN_)           family = TF_MONO;
        else if ((pf & PITCH_MASK) == FIXED_PITCH_)      family = TF_MONO;
    }

    /* A family whose files are not on this boot is the system font, the
       way a raster face is - never a refusal. */
    if (family != TF_SYSTEM && !tfont_available(family)) family = TF_SYSTEM;

    out->family = family;
    out->style  = (lf->lfWeight >= 600 ? TF_BOLD : 0) |
                  (lf->lfItalic ? TF_ITALIC : 0);
}

/* ------------------------------------------------------------------ */
/* Realizing a size                                                    */
/* ------------------------------------------------------------------ */

static int scale(int units, int px, int upem)
{
    int64_t v = (int64_t)units * px;

    return (int)(v >= 0 ? (v + upem / 2) / upem : -((-v + upem / 2) / upem));
}

/*
 * The default height when a program asks for nought is a CHOICE, recorded
 * as one: 3.1 picked a face's nominal size and no capture on hand says
 * what that came to on screen. Sixteen pixels is twelve points at the
 * ninety-six dots to the inch GetDeviceCaps reports.
 */
#define TF_DEFAULT_CELL 16

void tfont_realize(const struct tfont_map *m, int dev_height,
                   int underline, int strike, struct tfont *out)
{
    const struct ttf *f;
    int i, cell;

    for (i = 0; i < (int)sizeof(*out); i++) ((uint8_t *)out)[i] = 0;
    out->underline = underline;
    out->strike    = strike;
    out->family    = m->family;
    out->style     = m->style;

    f = (m->family == TF_SYSTEM) ? NULL : face_of(m->family, m->style);
    if (!f) {
        out->sys  = 1;
        out->bold = (m->style & TF_BOLD) != 0;
        return;
    }
    out->face = f;

    /*
     * Negative is the CHARACTER height, which is the em; positive is the
     * CELL, ascent plus descent, which is the em scaled up by the face's
     * own proportions. That distinction is the documented one and it is
     * what makes "-11" and "11" two different sizes.
     */
    cell = f->win_ascent + f->win_descent;
    if (dev_height < 0)       out->px = -dev_height;
    else if (dev_height == 0) out->px = scale(TF_DEFAULT_CELL, f->units_per_em, cell);
    else                      out->px = scale(dev_height, f->units_per_em, cell);
    if (out->px < 1) out->px = 1;

    out->ascent  = scale(f->win_ascent,  out->px, f->units_per_em);
    out->descent = scale(f->win_descent, out->px, f->units_per_em);
}

/* ------------------------------------------------------------------ */
/* Characters                                                          */
/* ------------------------------------------------------------------ */

/*
 * A Win16 string is in the ANSI code page, which is Windows-1252: Latin-1
 * except for 0x80 to 0x9F, where Microsoft put the euro, curly quotes and
 * dashes. Those are code points published by the Unicode consortium, and
 * the five holes in the range map to nothing.
 */
static const uint16_t g_cp1252[32] = {
    0x20AC, 0,      0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
    0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0,      0x017D, 0,
    0,      0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0,      0x017E, 0x0178
};

static uint16_t glyph_of(const struct ttf *f, uint8_t c)
{
    uint32_t cp = c;

    /* A Type 1 face maps the byte itself, by glyph name. */
    if (f->t1) return ttf_glyph(f, c);

    /* A symbol font's codes are the bytes themselves, not Windows-1252. */
    if (f->symbol) return ttf_glyph(f, cp);
    if (c >= 0x80 && c < 0xA0) cp = g_cp1252[c - 0x80];
    if (!cp) return 0;
    return ttf_glyph(f, cp);
}

uint16_t tfont_glyph_index(const void *face, uint8_t c)
{
    return face ? glyph_of((const struct ttf *)face, c) : 0;
}

int tfont_advance(const struct tfont *t, uint8_t c)
{
    const struct ttf *f = (const struct ttf *)t->face;

    if (!f) return 0;
    return scale(ttf_advance(f, glyph_of(f, c)), t->px, f->units_per_em);
}

/* ------------------------------------------------------------------ */
/* Glyphs, bilevel and cached                                          */
/* ------------------------------------------------------------------ */

/*
 * Direct-mapped: a slot holds one glyph at one size of one face, and a
 * collision replaces it. Measuring never comes here - an advance is
 * arithmetic - so the cache is only ever as warm as what is on screen.
 */
#define GC_SLOTS 1024

struct gslot {
    const struct ttf *face;
    uint16_t glyph;
    uint16_t px;
    int16_t  w, h, left, top;
    uint8_t *bits;              /* w * h bytes, each 0 or 1 */
};

static struct gslot g_cache[GC_SLOTS];

/*
 * **BLACK AND WHITE AT HALF COVERAGE.** 12.13's rasteriser answers
 * coverage from 0 to 255, which is antialiasing; a pixel here is ink
 * when the outline covers at least half of it, which is the area form of
 * the centre-sample rule a bilevel rasteriser uses. The outline is the
 * hinted one where the face has hinting, ttfhint.c, so its stems are
 * fitted to the grid as 3.1's were.
 *
 * **AND DROPOUT CONTROL, DONE ON THE COVERAGE.** Half coverage alone
 * loses any stroke thinner than half a pixel, and at the ten to twelve
 * pixel Times New Roman SimCity 2000 sets its story headlines in, that
 * is every serif and most hairlines: the words came out as broken stems.
 * 3.1's rasteriser had dropout control for exactly this - a stroke that
 * crosses a row or a column without lighting a pixel lights the one
 * nearest its middle. Here a crossing is a strict local maximum of the
 * coverage along the row or the column, covered at least a quarter, with
 * no ink on either side of it along that line or across it. The second
 * condition is what keeps the flat, partly covered edge of a thick bar
 * from being taken for a thin stroke. Nothing that was ink stops being
 * ink, so a glyph only gains the pixels it was missing.
 */
#define DROP_MIN 64

static int cov_at(const uint8_t *cov, int w, int h, int x, int y)
{
    return x < 0 || y < 0 || x >= w || y >= h ? 0 : cov[y * w + x];
}

static void dropout(uint8_t *bits, const uint8_t *cov, int w, int h)
{
    int x, y;

    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            int v = cov[y * w + x];
            int l = cov_at(cov, w, h, x - 1, y), r = cov_at(cov, w, h, x + 1, y);
            int u = cov_at(cov, w, h, x, y - 1), d = cov_at(cov, w, h, x, y + 1);

            if (v < DROP_MIN || v >= 128) continue;
            if (l >= 128 || r >= 128 || u >= 128 || d >= 128) continue;
            if ((v > l && v >= r) || (v > u && v >= d))
                bits[y * w + x] = 1;
        }
}

static const struct gslot *glyph_bits(const struct ttf *f, uint16_t g, int px)
{
    static struct ttf_bitmap bm;
    struct gslot *s = &g_cache[((uint32_t)g * 31u + (uint32_t)px * 7u +
                                (uint32_t)((uint64_t)f >> 4)) % GC_SLOTS];
    int i;

    if (s->face == f && s->glyph == g && s->px == px) return s;

    if (s->bits) kfree(s->bits);
    s->bits = NULL;
    s->face = f;
    s->glyph = g;
    s->px = (uint16_t)px;
    s->w = s->h = s->left = s->top = 0;

    if (px > TTF_MAX_H || ttf_render_hinted(f, g, px, &bm) != 0) return s;
    if (bm.w <= 0 || bm.h <= 0) return s;

    s->bits = (uint8_t *)kalloc((size_t)bm.w * bm.h);
    if (!s->bits) return s;
    for (i = 0; i < bm.w * bm.h; i++) s->bits[i] = bm.pixels[i] >= 128;
    dropout(s->bits, bm.pixels, bm.w, bm.h);
    s->w = (int16_t)bm.w;
    s->h = (int16_t)bm.h;
    s->left = (int16_t)bm.left;
    s->top = (int16_t)bm.top;
    return s;
}

/*
 * **A FACE GIVEN BACK TAKES ITS GLYPHS AND ITS SIZES WITH IT.** The
 * cache is keyed by the face's address, and the next font added may be
 * given the same slot - so a glyph left behind would be drawn for a
 * different font.
 */
static void forget_face(const struct ttf *f)
{
    int i;

    for (i = 0; i < GC_SLOTS; i++)
        if (g_cache[i].face == f) {
            if (g_cache[i].bits) kfree(g_cache[i].bits);
            g_cache[i].bits = NULL;
            g_cache[i].face = NULL;
        }
    ttf_hint_forget(f);
}

/*
 * **A GLYPH PAST A BITMAP'S 256 PIXELS IS DRAWN AS IT IS SWEPT**, and
 * not cached: only a printer page asks for one - 36 points at 600 dpi is
 * 300 pixels - and a cache of glyphs that size would be the heap.
 */
struct big {
    int x, base;
    void (*plot)(void *ctx, int x, int y);
    void *ctx;
};

static void big_row(void *ctx, int y, int x0, int w, const uint8_t *cov)
{
    struct big *b = (struct big *)ctx;
    int i;

    for (i = 0; i < w; i++)
        if (cov[i] >= 128) b->plot(b->ctx, b->x + x0 + i, b->base + y);
}

void tfont_draw(const struct tfont *t, int x, int base, uint8_t c,
                void (*plot)(void *ctx, int x, int y), void *ctx)
{
    const struct ttf *f = (const struct ttf *)t->face;
    const struct gslot *s;
    int row, col;

    if (!f) return;
    if (t->px > TTF_MAX_H) {
        struct big b;

        b.x = x; b.base = base; b.plot = plot; b.ctx = ctx;
        ttf_sweep(f, glyph_of(f, c), t->px, big_row, &b);
        return;
    }
    s = glyph_bits(f, glyph_of(f, c), t->px);
    if (!s->bits) return;

    for (row = 0; row < s->h; row++)
        for (col = 0; col < s->w; col++)
            if (s->bits[row * s->w + col])
                plot(ctx, x + s->left + col, base - s->top + row);
}

void tfont_abc(const struct tfont *t, uint8_t c, int *a, int *b, int *cw)
{
    const struct ttf *f = (const struct ttf *)t->face;
    const struct gslot *s;
    int adv;

    *a = *b = *cw = 0;
    if (!f) return;
    adv = tfont_advance(t, c);
    s = glyph_bits(f, glyph_of(f, c), t->px);

    /* A blank glyph is all B, so A + B + C is still the advance. */
    if (!s->bits) { *b = adv; return; }
    *a = s->left;
    *b = s->w;
    *cw = adv - s->left - s->w;
}

void tfont_lines(const struct tfont *t, int *ul_y, int *ul_h,
                 int *st_y, int *st_h)
{
    const struct ttf *f = (const struct ttf *)t->face;
    int upem;

    *ul_y = -1; *ul_h = 1; *st_y = t->ascent / 3; *st_h = 1;
    if (!f) return;
    upem = f->units_per_em;

    if (f->under_size) {
        *ul_y = scale(f->under_pos, t->px, upem);
        *ul_h = scale(f->under_size, t->px, upem);
    }
    if (f->strike_size) {
        *st_y = scale(f->strike_pos, t->px, upem);
        *st_h = scale(f->strike_size, t->px, upem);
    }
    if (*ul_h < 1) *ul_h = 1;
    if (*st_h < 1) *st_h = 1;
    if (*ul_y > -1) *ul_y = -1;          /* never on the baseline itself */
}

/* ------------------------------------------------------------------ */
/* Metrics                                                             */
/* ------------------------------------------------------------------ */

void tfont_metrics(const struct tfont *t, TEXTMETRIC *tm)
{
    const struct ttf *f = (const struct ttf *)t->face;
    int i, ext, avg;

    for (i = 0; i < (int)sizeof(*tm); i++) ((uint8_t *)tm)[i] = 0;
    if (!f) return;

    tm->tmAscent  = (int16_t)t->ascent;
    tm->tmDescent = (int16_t)t->descent;
    tm->tmHeight  = (int16_t)(t->ascent + t->descent);
    tm->tmInternalLeading = (int16_t)(t->ascent + t->descent > t->px
                                      ? t->ascent + t->descent - t->px : 0);

    /* The line gap hhea asks for beyond what the usWin cell already
       covers - which is what Windows reported as external leading. */
    ext = f->line_gap - ((f->win_ascent + f->win_descent) -
                         (f->ascender - f->descender));
    tm->tmExternalLeading = (int16_t)(ext > 0 ? scale(ext, t->px, f->units_per_em) : 0);

    avg = f->avg_width ? scale(f->avg_width, t->px, f->units_per_em)
                       : tfont_advance(t, 'x');
    tm->tmAveCharWidth = (int16_t)avg;
    tm->tmMaxCharWidth = (int16_t)scale(f->max_advance, t->px, f->units_per_em);
    tm->tmWeight       = (int16_t)((t->style & TF_BOLD) ? 700 : 400);
    tm->tmItalic       = (uint8_t)((t->style & TF_ITALIC) != 0);
    tm->tmUnderlined   = (uint8_t)(t->underline != 0);
    tm->tmStruckOut    = (uint8_t)(t->strike != 0);
    tm->tmFirstChar    = 0x20;
    tm->tmLastChar     = 0xFF;
    tm->tmDefaultChar  = 0x1F;
    tm->tmBreakChar    = 0x20;

    /*
     * TMPF_FIXED_PITCH reads backwards - SET is variable pitch - and the
     * two bits above it say vector and TrueType, which is how a program
     * of the era told an outline font from a raster one.
     */
    tm->tmPitchAndFamily = (uint8_t)((t->family == TF_MONO ? 0 : 0x01) |
                                     0x02 | 0x04 |
                                     (t->family == TF_SERIF ? FF_ROMAN_ :
                                      t->family == TF_MONO  ? FF_MODERN_ :
                                                              FF_SWISS_));
    tm->tmCharSet = 0;
    tm->tmDigitizedAspectX = 96;
    tm->tmDigitizedAspectY = 96;
}

/* ------------------------------------------------------------------ */

void tfont_selftest(void)
{
    LOGFONT16 lf;
    struct tfont_map m;
    struct tfont t, tm2;
    TEXTMETRIC tm;
    int score = 0, bits = 0, i, a, b, c, ink;

#define TF_REQ(face_, pf_, wt_, it_) do {                           \
        for (i = 0; i < (int)sizeof(lf); i++) ((uint8_t *)&lf)[i] = 0; \
        for (i = 0; (face_)[i]; i++) lf.lfFaceName[i] = (face_)[i];    \
        lf.lfPitchAndFamily = (uint8_t)(pf_);                       \
        lf.lfWeight = (int16_t)(wt_);                               \
        lf.lfItalic = (uint8_t)(it_);                               \
        tfont_map(&lf, &m);                                         \
    } while (0)

    for (i = 0; i < TF_FAMILIES; i++)
        if (!tfont_available(i)) {
            kprintf("tfont: %s is not on this boot, every request maps to "
                    "the system font\n", g_names[i]);
            return;
        }

    /* 0: a TrueType name, case and all, as CLOCK spells it. */
    bits++; TF_REQ("arial", 0x22, 400, 0);
    if (m.family == TF_SANS && m.style == 0) score |= 1 << 0;

    /* 1: a raster name stays on the system font, bold or not. */
    bits++; TF_REQ("Helv", 0x22, 700, 0);
    if (m.family == TF_SYSTEM && m.style == TF_BOLD) score |= 1 << 1;

    /* 2: both style bits reach the face. */
    bits++; TF_REQ("Times New Roman", 0, 700, 1);
    if (m.family == TF_SERIF && m.style == (TF_BOLD | TF_ITALIC)) score |= 1 << 2;

    /* 3: an unknown name goes by its family bits... */
    bits++; TF_REQ("Nobody", 0x31, 400, 0);
    if (m.family == TF_MONO) score |= 1 << 3;

    /* 4: ...and with none it is the system font. */
    bits++; TF_REQ("Nobody", 0, 400, 0);
    if (m.family == TF_SYSTEM) score |= 1 << 4;

    /* 5: a negative height is the em, exactly. */
    bits++; TF_REQ("Arial", 0, 400, 0);
    tfont_realize(&m, -16, 0, 0, &t);
    if (!t.sys && t.px == 16) score |= 1 << 5;

    /* Everything below reads a face, so a mapping that came back as the
       system font is a refusal here rather than a null pointer. */
    if (!t.face) {
        kprintf("tfont: selftest WRONG, %d of %d - Arial did not map to a face\n",
                score, (1 << 12) - 1);
        return;
    }

    /* 6: a positive height is the CELL, so ascent plus descent lands on
          it to within the rounding of two terms. */
    bits++; tfont_realize(&m, 20, 0, 0, &tm2);
    if (tm2.ascent + tm2.descent >= 19 && tm2.ascent + tm2.descent <= 21 &&
        tm2.px < 20) score |= 1 << 6;

    /* 7: proportional - W is wider than i - and the metrics agree with
          the realized cell. */
    bits++; tfont_metrics(&t, &tm);
    if (tfont_advance(&t, 'W') > tfont_advance(&t, 'i') &&
        tm.tmHeight == t.ascent + t.descent && tm.tmAveCharWidth > 0 &&
        (tm.tmPitchAndFamily & 0x05) == 0x05) score |= 1 << 7;

    /* 8: the mono face is one width throughout, and says it is fixed. */
    bits++; TF_REQ("Courier New", 0, 400, 0);
    tfont_realize(&m, -16, 0, 0, &tm2);
    tfont_metrics(&tm2, &tm);
    if (tfont_advance(&tm2, 'i') == tfont_advance(&tm2, 'W') &&
        !(tm.tmPitchAndFamily & 0x01)) score |= 1 << 8;

    /* 9: Windows-1252 reaches real glyphs: the euro at 0x80 and e-acute. */
    bits++;
    if (glyph_of((const struct ttf *)t.face, 0x80) &&
        glyph_of((const struct ttf *)t.face, 0xE9) &&
        !glyph_of((const struct ttf *)t.face, 0x81)) score |= 1 << 9;

    /* 10: a letter has ink, inside its ABC box, and A + B + C is the
           advance. */
    bits++; tfont_abc(&t, 'A', &a, &b, &c);
    {
        const struct gslot *s = glyph_bits((const struct ttf *)t.face,
                                           glyph_of((const struct ttf *)t.face, 'A'),
                                           t.px);
        ink = 0;
        if (s->bits) for (i = 0; i < s->w * s->h; i++) ink += s->bits[i];
        if (ink > 0 && b > 0 && a + b + c == tfont_advance(&t, 'A'))
            score |= 1 << 10;
    }

    /* 11: a space has no ink and is all advance. */
    bits++; tfont_abc(&t, ' ', &a, &b, &c);
    if (a == 0 && c == 0 && b == tfont_advance(&t, ' ') && b > 0)
        score |= 1 << 11;

    if (score == (1 << bits) - 1)
        kprintf("tfont: selftest OK, %d of %d\n", (1 << bits) - 1, (1 << bits) - 1);
    else
        kprintf("tfont: selftest WRONG, %d of %d\n", score, (1 << bits) - 1);
#undef TF_REQ

    /* The hinting interpreter, against FreeType's - see hinttest.c. */
    {
        const struct ttf *faces[TF_FAMILIES];

        for (i = 0; i < TF_FAMILIES; i++) faces[i] = face_of(i, 0);
        hinttest_run(faces);
    }
}
