#ifndef WIN311_PMGLYPH_H
#define WIN311_PMGLYPH_H

#include "types.h"

/*
 * Print Manager's small pictures, generated from the art in
 * tools/mkpmglyph.py. Each pixel is an index into pm_glyph_pal, nought
 * being transparent.
 */
enum {
    PMT_PAUSEPRINTER, PMT_RESUMEPRINTER, PMT_DEFAULTPRINTER, PMT_PAUSEDOC,
    PMT_RESUMEDOC, PMT_DELETEDOC, PMT_MOVEUP, PMT_MOVEDOWN, PMT_COUNT
};

enum {
    PMG_PRINTER, PMG_PRINTERPAUSED, PMG_PRINTERSTALLED, PMG_DOCUMENT,
    PMG_DOCPAUSED, PMG_COUNT
};

extern const uint32_t pm_glyph_pal[];
extern const uint8_t  pm_tool[PMT_COUNT][15][16];
extern const uint8_t  pm_glyph[PMG_COUNT][16][16];

#endif
