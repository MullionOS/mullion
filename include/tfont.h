#ifndef TFONT_H
#define TFONT_H

#include "types.h"
#include "gdi.h"

/*
 * The fonts a program can ASK FOR, as against the one the chrome is drawn
 * in - see "A font we are allowed to ship" in CLAUDE.md for why there are
 * two kinds and why the second kind is Liberation.
 *
 * A LOGFONT is MAPPED once, when the font object is created, to one of
 * two things: the system font - which is what 3.1's raster faces become
 * here, because the system font is this project's stand-in for MS Sans
 * Serif - or one of three TrueType families in one of four styles. That
 * mapping is `tfont_map`, and it is the one place a face name is read.
 *
 * It is REALIZED against a DC whenever text is measured or drawn, which
 * is when the size becomes pixels: a LOGFONT's height is in the DC's
 * logical units, and the same font object selected into two DCs with two
 * mapping modes is two sizes. `struct tfont` is the realized form, and
 * every number it answers with is in DEVICE pixels.
 *
 * Bilevel, because 3.1 drew TrueType in black and white. And unhinted,
 * because 12.13 has no bytecode interpreter - so small sizes are rougher
 * than 3.1 made them, which is a stated difference rather than a choice.
 */

#define TF_SYSTEM   (-1)
#define TF_SANS     0           /* Liberation Sans, for Arial */
#define TF_SERIF    1           /* Liberation Serif, for Times New Roman */
#define TF_MONO     2           /* Liberation Mono, for Courier New */
#define TF_FAMILIES 3

#define TF_BOLD     1
#define TF_ITALIC   2

/* What a LOGFONT maps to; stored in the font object. */
struct tfont_map {
    int family;                 /* TF_SYSTEM or TF_SANS..TF_MONO */
    int style;                  /* TF_BOLD | TF_ITALIC */
};

void tfont_map(const LOGFONT16 *lf, struct tfont_map *out);

/* The family's own name, which is what GetTextFace and the enumerations
   answer: a request for Arial gets Liberation Sans, and says so. */
const char *tfont_family_name(int family);

/* Whether the family's faces are actually here - a boot without the font
   modules maps every request to the system font rather than failing. */
int tfont_available(int family);

/* Whether a family has this style as a face of its own - an added family
   may have only some; the Liberation ones answer as tfont_available. */
int tfont_has_style(int family, int style);

/* The TrueType fonts WIN.INI's [fonts] lists, added once on first use.
   In win16gdi.c, beside AddFontResource. */
void gdi_ini_fonts(void);

/* A TrueType file a program adds with AddFontResource: its bytes, kept
   until tfont_remove gives them back (kfree). 1 when added, 0 when it is
   not a face this can read or there is no room. Families from
   TF_FAMILIES up to tfont_family_count() are these. */
int tfont_add(const char *path, const uint8_t *data, uint32_t len);

/* A Type 1 .PFB, named and styled by the .PFM ATM.INI pairs it with -
   ATM's fonts, added by atm.c. As tfont_add otherwise. */
int tfont_add_type1(const char *path, const uint8_t *data, uint32_t len,
                    const char *name, int style);
int tfont_remove(const char *path);
int tfont_family_count(void);

/* A font as it will be drawn, in device pixels. */
struct tfont {
    int sys;                    /* the system font: none of the rest */
    int bold;                   /* the system font's bold smear */
    int family, style;
    int px;                     /* the em, in device pixels */
    int ascent, descent;        /* the cell, rounded from usWin* */
    int underline, strike;
    const void *face;           /* the struct ttf, opaque here */
};

/* The em in device pixels for a LOGFONT height already converted to
   device units: negative is the character height, positive the cell
   height, zero the default. */
void tfont_realize(const struct tfont_map *m, int dev_height,
                   int underline, int strike, struct tfont *out);

int  tfont_advance(const struct tfont *t, uint8_t c);

/* The glyph a Windows-1252 byte draws in a face - the struct ttf a
   tfont's `face` names - by the one mapping drawing and measuring use.
   The PDF printer asks it for the widths it embeds. */
uint16_t tfont_glyph_index(const void *face, uint8_t c);
void tfont_metrics(const struct tfont *t, TEXTMETRIC *tm);
void tfont_abc(const struct tfont *t, uint8_t c, int *a, int *b, int *cw);

/* Where an underline and a strike-out go: offsets ABOVE the baseline
   (an underline's is negative) and thicknesses, in device pixels, from
   the face's own post and OS/2 tables. Each thickness is at least one. */
void tfont_lines(const struct tfont *t, int *ul_y, int *ul_h,
                 int *st_y, int *st_h);

/*
 * One character's ink at a device position: `x` is the pen and `base`
 * the baseline. `plot` is called for every pixel that is ink, so the DC
 * keeps its clipping and raster operation without this file knowing
 * what a DC is.
 */
void tfont_draw(const struct tfont *t, int x, int base, uint8_t c,
                void (*plot)(void *ctx, int x, int y), void *ctx);

void tfont_selftest(void);

#endif
