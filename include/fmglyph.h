#ifndef WIN311_FMGLYPH_H
#define WIN311_FMGLYPH_H

#include "types.h"

/*
 * File Manager's small pictures, generated from the art in
 * tools/mkfmglyph.py. Each pixel is an index into fm_glyph_pal, nought
 * being transparent.
 */
enum {
    FMG_PROGRAM, FMG_DOCUMENT, FMG_FILE, FMG_SYSFILE, FMG_PARENT,
    FMG_FOLDER, FMG_FOLDEROPEN, FMG_COUNT
};

enum { FMD_HARDDISK, FMD_FLOPPY, FMD_CDROM, FMD_NETWORK, FMD_COUNT };

enum {
    FMT_BYNAME, FMT_DETAILS, FMT_SORTNAME, FMT_SORTTYPE, FMT_SORTSIZE,
    FMT_SORTDATE, FMT_NETCON, FMT_NETDIS, FMT_COUNT
};

extern const uint32_t fm_glyph_pal[];
extern const uint8_t  fm_glyph[FMG_COUNT][16][16];
extern const uint8_t  fm_drive[FMD_COUNT][14][23];
extern const uint8_t  fm_tool[FMT_COUNT][15][16];

#endif
