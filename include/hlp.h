#ifndef WIN311_HLP_H
#define WIN311_HLP_H

/*
 * A Windows 3.1 help file, read.
 *
 * Milestone 17.10. The format was learned from the forty-one files on
 * the 3.11 media rather than from anybody's write-up of it, and
 * `tools/hlpscan.py` is the instrument that did it; this is the same
 * reading in C, for the viewer in winhelp.c. Every structure is
 * described there, with how it was established.
 *
 * **NO WINDOW, NO HANDLE AND NO FILE IN HERE.** The caller hands over
 * the bytes of a whole file and gets back topics, paragraphs and
 * indexes - which is what lets `tools/hlptest.c` compile this file on
 * the host and compare it with hlpscan.py over all forty-one, the way
 * region.c was checked against a pixel grid before GDI used it.
 */

#ifdef HLP_HOST
#include <stdint.h>
#include <stddef.h>
#else
#include "types.h"
#endif

/* The two the host build supplies itself; the kernel's are kalloc. */
void *hlp_alloc(uint32_t n);
void  hlp_free(void *p);

#define HLP_MAX_FACES   16
#define HLP_MAX_FONTS   64
#define HLP_MAX_BUTTONS 4

struct hlp_font {
    uint8_t  attr;          /* 1 bold, 2 italic, 4 underline, 8 strike */
    uint8_t  half;          /* size in half points */
    uint8_t  family;
    uint16_t face;
    uint32_t fg;            /* COLORREF */
};

/* One record of |TOPIC, as the reader indexed it. */
struct hlp_rec {
    uint32_t at;            /* where its header is in the stream      */
    uint32_t off;           /* the topic offset a jump would name     */
    uint8_t  type;          /* 2 topic header, 0x20 text, 0x23 table  */
};

/* A button a startup macro asks for: CreateButton(id, label, macro). */
struct hlp_button {
    char id[32];
    char label[32];
    char macro[128];
};

struct hlp {
    const uint8_t *d;
    uint32_t       len;

    char     title[128];
    uint32_t contents;      /* topic offset; the first topic if unset */
    int      version;
    int      compressed;

    uint8_t  *stream;       /* the topic blocks' data, inflated, end to end */
    uint32_t  stream_len;
    uint32_t *base;         /* each block's start in the stream */
    int       nblocks;

    struct hlp_rec *recs;
    int             nrecs;
    int            *topics; /* index into recs of each topic header */
    int             ntopics;

    uint8_t  *phrases;      /* inflated phrase text */
    uint16_t *phr_off;      /* nphr + 1 offsets into it */
    int       nphr;

    char            faces[HLP_MAX_FACES][32];
    int             nfaces;
    struct hlp_font fonts[HLP_MAX_FONTS];
    int             nfonts;

    struct hlp_button buttons[HLP_MAX_BUTTONS];
    int               nbuttons;
};

/*
 * Opening one. The bytes stay the caller's and must outlive the help
 * file; nought is "not a help file" and a negative number says why, in
 * WINHELP.EXE's own terms: HLP_NOTHELP is its string 1006 and
 * HLP_VERSION 1007.
 */
#define HLP_NOTHELP  -1
#define HLP_VERSION  -2
#define HLP_NOMEM    -3
int  hlp_open(struct hlp *h, const uint8_t *data, uint32_t len);
void hlp_close(struct hlp *h);

/* The internal file `name`, or NULL. */
const uint8_t *hlp_file(const struct hlp *h, const char *name, uint32_t *len);

/* The context string's hash, which is what a jump carries. */
uint32_t hlp_hash(const char *ctx);

/* A topic offset from a hash, a map number or a keyword's n'th topic;
   0xFFFFFFFF where there is none. */
#define HLP_NONE 0xFFFFFFFFu
uint32_t hlp_ctx(const struct hlp *h, uint32_t hash);
uint32_t hlp_map(const struct hlp *h, uint32_t id);

/*
 * The topic a topic offset falls in, as an index into `topics`, and the
 * record within it the offset names - which is a paragraph when a
 * context string is placed in the middle of a topic. -1 when none.
 */
int hlp_find(const struct hlp *h, uint32_t off, int *rec);

/* A topic's title, and its first and one-past-last record. */
const char *hlp_topic_title(const struct hlp *h, int topic, char *buf,
                            int max);
int hlp_topic_recs(const struct hlp *h, int topic, int *first, int *end);

/* The non-scrolling region's records, [first, end), when it has one. */
int hlp_topic_nsr(const struct hlp *h, int topic, int *first, int *end);

/* ---- keywords --------------------------------------------------- */

/* The keywords in order: their count, and the n'th one's text, its
   topic count and where its offsets are in |KWDATA. */
int  hlp_keywords(const struct hlp *h);
int  hlp_keyword(const struct hlp *h, int n, char *buf, int max,
                 int *count);
uint32_t hlp_keyword_topic(const struct hlp *h, int n, int i);

/* ---- a paragraph ------------------------------------------------- */

/*
 * One paragraph record, parsed: its format, then its items in order.
 * The format values are what the file says, in half points; a viewer
 * turns them into pixels.
 */
enum {
    HI_TEXT = 1,    /* text, len bytes at s */
    HI_FONT,        /* n is the descriptor */
    HI_BREAK,       /* a line break */
    HI_PARA,        /* end of a paragraph */
    HI_TAB,
    HI_HOT,         /* a hotspot starts: kind and hash, or a macro */
    HI_HOTEND,
    HI_PICTURE,     /* n the |bmN, hot where: HP_INLINE, HP_LEFT, HP_RIGHT */
    HI_NBSP,        /* a space that does not break */
    HI_NBHYPHEN,
    HI_CELL         /* a table's cell starts: n indexes cells[] */
};

/* What a hotspot does. */
enum {
    HK_JUMP = 1, HK_POPUP, HK_MACRO,
    HK_JUMPFILE, HK_POPUPFILE
};

struct hlp_item {
    uint8_t     kind;
    uint8_t     hot;        /* HK_ for HI_HOT */
    uint8_t     plain;      /* a hotspot drawn with no colour change */
    uint16_t    len;
    uint16_t    n;
    uint32_t    hash;
    const char *s;          /* text, macro text or file name */
};

#define HLP_MAX_ITEMS 512
#define HLP_MAX_TABS  32
#define HLP_MAX_COLS  32
#define HLP_MAX_CELLS 64

/*
 * A cell of a table: which column it is in and its own paragraph format.
 * A column's text may run over several cells - each a run of one format,
 * its text ending in HI_PARA or just where the next cell starts.
 */
struct hlp_cell {
    uint8_t col;
    int16_t above, below, lines, left, right, first;
    int     border;
    int     ntabs;
    int16_t tabs[HLP_MAX_TABS];
    uint8_t tabtype[HLP_MAX_TABS];
};

struct hlp_para {
    int16_t above, below, lines, left, right, first;
    int     ntabs;
    int16_t tabs[HLP_MAX_TABS];
    uint8_t tabtype[HLP_MAX_TABS];
    int     border;

    /*
     * A TABLE, type 0x23, is one row: ncols columns, nought for a
     * paragraph. Kind 0 or 2 has a minimum width and its column widths
     * are shares of 32767; kind 1 or 3 has none and its widths are half
     * points. Each column is a width and a gap, as the file gives them.
     */
    int     ncols, tkind;
    int16_t minw;
    int16_t colw[HLP_MAX_COLS], gap[HLP_MAX_COLS];
    int     ncells;
    struct hlp_cell cells[HLP_MAX_CELLS];

    int     nitems;
    struct hlp_item items[HLP_MAX_ITEMS];
    char    text[4096];     /* the record's text, phrases expanded */
};

/*
 * Parse record `rec` into `p`: a paragraph, or a table's row. 0 when it
 * is neither - a topic header.
 */
int hlp_para(const struct hlp *h, int rec, struct hlp_para *p);

/* ---- pictures ---------------------------------------------------- */

/* Where a picture goes: in the line as a character, or at a margin. */
#define HP_INLINE 0
#define HP_LEFT   1
#define HP_RIGHT  2

/* A hotspot in a picture: the command byte a text hotspot would carry,
   its rectangle in the picture's own units, and the context string -
   the macro, for a macro hotspot. */
struct hlp_pichot {
    uint8_t  cmd;
    int16_t  x, y, w, h;
    uint32_t hash;
    char     ctx[128];
};

/*
 * One picture of |bmN. A bitmap comes back as a PACKED DIB in `dib` -
 * a BITMAPINFOHEADER, the colour table and the bits, bottom up - which
 * is what StretchDIBits takes with a null bits pointer, a DDB having
 * been turned into one; a metafile as its words from the 9-word header
 * on, with its mapping mode and extent. `dib`, `mf` and `hot` are the
 * caller's to give back with hlp_picture_free.
 */
#define HLP_PIC_BITMAP   1
#define HLP_PIC_METAFILE 2
struct hlp_pic {
    int      kind;
    int      type;          /* the file's: 5 DDB, 6 DIB, 8 metafile */
    int      xdpi, ydpi;    /* a bitmap's; nought for a metafile */
    int      width, height; /* pixels, or the metafile's extent */
    int      bits;
    int      mapmode;
    uint8_t *dib;
    uint32_t dib_len;
    uint16_t *mf;
    uint32_t mf_words;
    int      nhot;
    struct hlp_pichot *hot;
};

/* How many pictures |bmN holds; 0 when there is no such file. */
int  hlp_pictures(const struct hlp *h, int n);
/* The i'th, into `pic`: 1, or 0 when it cannot be read. */
int  hlp_picture(const struct hlp *h, int n, int i, struct hlp_pic *pic);
void hlp_picture_free(struct hlp_pic *pic);

#endif
