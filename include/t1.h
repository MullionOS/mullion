#ifndef T1_H
#define T1_H

#include "types.h"
#include "ttf.h"

/*
 * Type 1 fonts: what Adobe Type Manager put on a Windows 3.1 screen.
 *
 * A Type 1 font opens into the same `struct ttf` a TrueType one does, so
 * that everything above it - the font mapper, the glyph cache, the
 * rasteriser and GDI - draws one exactly as it draws the other. The face
 * carries a `t1` of its own, and the few functions in ttf.c that read a
 * TrueType table ask it instead when it is there. An outline comes out as
 * a `struct ttf_outline` whose curve points are CUBIC - `on` is 2 for
 * them - which glyph.c draws as such.
 *
 * WHAT THIS READS: a .PFB, the binary form ATM installed: the clear text
 * with the font's encoding, matrix and box, the eexec-encrypted Private
 * dictionary with its Subrs and CharStrings, and every charstring
 * operator, flex and hint replacement included, plus the blend operators
 * of a multiple master font, at the instance its WeightVector names. No
 * hints are applied: the stems are ignored, as TrueType's bytecode is in
 * ttf.c, and small sizes are rougher than ATM made them.
 *
 * A FONT IS UNTRUSTED INPUT here as in ttf.c: every length came out of
 * the file and is checked, and subroutine calls have a depth limit.
 */

/* 0, or -1 when the data is not a Type 1 font this reads. The data must
   outlive the face; t1_close gives back what t1_open allocated. */
int  t1_open(struct ttf *f, const uint8_t *data, uint32_t len);
void t1_close(struct ttf *f);

/* A glyph for a CHARACTER CODE: the font's own encoding for a symbol
   font, Windows-1252 by glyph name for any other. 0 is .notdef. */
uint16_t t1_glyph(const struct ttf *f, uint32_t code);

int t1_advance(const struct ttf *f, uint16_t glyph);
int t1_outline(const struct ttf *f, uint16_t glyph, struct ttf_outline *out);

/* The font's PostScript name, /FontName - "Symbol". */
const char *t1_font_name(const struct ttf *f);

/* The whole font as a PDF's /FontFile wants it: the clear text, the
   binary part and the trailer, joined, in a kalloc'd block, with each
   part's length. 0, or -1 when there is not the memory. */
int t1_file(const struct ttf *f, uint8_t **out, uint32_t *l1, uint32_t *l2,
            uint32_t *l3);

/* The glyph's PostScript name, or NULL; `len` its length. */
const char *t1_glyph_name(const struct ttf *f, uint16_t glyph, int *len);

/* The boot check, against tools/mkt1.py's font: t1test.c. */
void t1_selftest(void);

#endif
