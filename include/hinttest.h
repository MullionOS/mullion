#ifndef HINTTEST_H
#define HINTTEST_H

#include "ttf.h"
#include "tfont.h"

/* One hinted glyph as FreeType's interpreter left it: which face, which
   glyph, at what size, how many points and the FNV-1a hash of them all.
   See tools/mkhinttest.py, and hinttest.c, which asks ttfhint.c. */
struct hinttest_row {
    int16_t  family;
    uint16_t glyph;
    uint16_t ppem;
    uint16_t npoints;
    uint32_t hash;
};

extern const struct hinttest_row hinttest_rows[];
extern const int hinttest_nrows;

/* The three Liberation regular faces, indexed by TF_SANS..TF_MONO. */
void hinttest_run(const struct ttf *face[TF_FAMILIES]);

#endif
