/* Guard named apart from ICON_H, which is the icon height below: the two
   collided the first time, as CURSOR_H did in milestone 2. */
#ifndef WIN311_ICON_H
#define WIN311_ICON_H

#include "types.h"
#include "gdi.h"

/*
 * Icons: 32 by 32, sixteen colours plus transparent, drawn for this project
 * as artwork in tools/mkicon.py and generated from there into icon_data.c.
 *
 * An icon on the desktop or in a group window is an icon plus a caption
 * centred under it. The caption is the part that highlights when the item
 * is selected, not the icon: the reference capture shows a selected item
 * with a navy label and white text, and the picture above it unchanged.
 */

#define ICON_W           32
#define ICON_H           32
#define ICON_TRANSPARENT 16

/*
 * The grid a program item sits in, measured from a 640x480 3.11 capture:
 * item centres are 75 px apart, rows are 72 px apart, and the first icon
 * starts 2 px below the top of the group's client area. A caption wraps
 * onto a second line when it does not fit the cell, which is why the row
 * pitch leaves room for two.
 */
#define ICON_CELL_CX     75
#define ICON_CELL_CY     72
#define ICON_CELL_TOP     2
#define ICON_LABEL_LINES  2

/*
 * **AN HICON IS AN OBJECT NOW, AND IT WAS AN INDEX UNTIL 16.27.**
 *
 * 9.4 wrote two icons as artwork and made an HICON the number of one of
 * them, which was honest while there were two; 16.14 wrote a reader for
 * the DIB inside an RT_ICON resource and recorded what was still
 * missing, which was this. A program's own icon is a picture nobody
 * here drew, of a size and a depth the program chose, so it has to be
 * a thing with storage rather than a name for a constant.
 *
 * The handle carries a tag for the reason a GDI handle does: a program
 * passes an HICON straight back, and an untagged small integer would be
 * indistinguishable from the index it used to be. See `hbrBackground`
 * in 16.16, where a handle below the tag is a colour index and cannot be
 * anything else.
 */
/*
 * 512, because PowerPoint 4's New Presentation dialog alone wants more
 * than the 64 this was until Office: its pictures are icons, and every
 * one it had not been given came out as the plain page. A slot is a few
 * words; the pixels are allocated per icon.
 */
#define ICON_MAX         512
#define H_ICON_TAG       0xA000u

/*
 * One word per pixel, because an icon pixel has THREE states rather
 * than two. The mask is ANDed with the screen and the colour XORed onto
 * the result, so mask 1 with colour 0 leaves the screen alone and mask
 * 1 with a non-zero colour INVERTS it - which is how a hollow cursor is
 * drawn over anything and stays visible.
 *
 * Measured before it was implemented, because a third state is only
 * worth carrying if something uses it: of 679 icons in the 3.11
 * distribution **twelve invert**, ten of them inside MORICONS.DLL,
 * which nothing on the desktop loads. The one that settles it is
 * SL.DLL's, where 692 of 1024 pixels invert - a reader that treated
 * invert as transparent would draw that icon as mostly a hole. One
 * branch in the pixel loop, and now it is a fact rather than a guess.
 */
#define ICON_OPAQUE      0x00000000ul   /* low 24 bits are the COLORREF */
#define ICON_CLEAR       0x01000000ul
#define ICON_INVERT      0x02000000ul
#define ICON_STATE       0xFF000000ul

/*
 * **THE TWO DRAWN ONES HAVE FIXED HANDLES**, because Program Manager's
 * table of what is in each group is a STATIC initialiser and a variable
 * cannot appear in one. They are the first two objects `icon_init`
 * makes, which is asserted there rather than assumed here - and they
 * are marked stock, so a program that calls DestroyIcon on what it was
 * handed cannot take the shell's own artwork away.
 */
#define IDI_GROUP        ((HICON)(H_ICON_TAG | 0u))
#define IDI_APP          ((HICON)(H_ICON_TAG | 1u))
#define IDI_HELP         ((HICON)(H_ICON_TAG | 2u))   /* 17.10 */
#define IDI_DOS          ((HICON)(H_ICON_TAG | 3u))   /* 18.1 */
#define IDI_PRINTER      ((HICON)(H_ICON_TAG | 4u))   /* Print Manager */
#define IDI_TASKLIST     ((HICON)(H_ICON_TAG | 5u))   /* the Task List */
#define IDI_NETWORK      ((HICON)(H_ICON_TAG | 6u))   /* Network, 46 */
#define ICON_COUNT       7

extern const uint32_t g_icon_palette[16];
extern const uint8_t  g_icon_bits[ICON_COUNT][ICON_W * ICON_H];

void icon_init(void);

/* The SDK's spelling. Transparent pixels leave the background alone. */
BOOL DrawIcon(HDC hdc, int x, int y, HICON icon);

/*
 * **AN ICON IS TWO RESOURCES AND THE PROGRAM NAMES THE FIRST.**
 * RT_GROUP_ICON is a DIRECTORY of sizes and depths, each naming an
 * RT_ICON by id, and choosing between them is the whole of what this
 * does beyond decoding a DIB. Measured across the distribution: 470
 * directories with one, two or three entries, all 32x32 but for seven,
 * and **133 of them monochrome ONLY** - so "take the colour one" is not
 * a rule and the entries have to be compared. The order is not fixed
 * either; both 1-then-4 and 4-then-1 occur.
 *
 * `cursor` picks RT_GROUP_CURSOR and RT_CURSOR instead, which differ in
 * two ways that both produce a plausible wrong picture: a cursor's
 * directory entry stores its width and height as WORDS where an icon's
 * are BYTES, and its resource carries the hotspot in two words in front
 * of the DIB.
 */
HICON icon_from_res(WORD inst, WORD id, const char *name, int cursor);

/*
 * The same, out of a file nobody loaded - ExtractIcon's case, where the
 * module has no selector and never runs. `index` is a POSITION among the
 * RT_GROUP_ICON resources rather than an id; see ne_image_res_enum.
 */
struct ne_image;
HICON icon_from_image(const struct ne_image *im, int index);

/*
 * **THE POINTER'S OWN ARROW IS AN ORDINARY OBJECT**, built from the
 * same pair of one-bit planes a .CUR carries: the AND mask says whether
 * the screen survives and the XOR image says what replaces it, and the
 * four combinations are the three states above plus INVERT.
 *
 * Measured across the distribution, which is why this is the only
 * cursor path there is: **all 119 cursors are 32x32 monochrome and
 * every directory offers exactly one entry**, so a cursor never needs
 * the chooser or the colour table an icon does. Rows run top down,
 * because artwork is written the way it looks.
 */
HICON icon_from_planes(int w, int h, int hx, int hy,
                       const uint8_t *andm, const uint8_t *xorm,
                       int stride, int stock);

/* The SDK's pair. DestroyIcon refuses a stock one and says it
   succeeded, the way DeleteObject does. */
BOOL  DestroyIcon(HICON icon);
HICON CopyIcon(HICON icon);

/* Where a cursor's hotspot is, which is the only thing a caller can ask
   about an icon that is not a pixel. */
void  icon_hotspot(HICON icon, int *x, int *y);
DWORD icon_lock16(HICON icon);      /* its CURSORICONINFO, as a far pointer */
int   icon_width(HICON icon);
int   icon_height(HICON icon);

/* Which task's LoadIcon is running, so that its icons go with it. */


/*
 * **THE SWEEP, BESIDE THE TABLE RATHER THAN AFTER THE BUG.** An icon
 * loaded from a module points at nothing the module owns - the pixels
 * are copied out at load - but the SLOT is the eighth instance of the
 * shape this project keeps recording, and 16.23 settled that the sweep
 * goes in when the table does.
 */
void  icon_task_ended(int task);

/*
 * An icon with its caption, the way a program item is drawn. cx is the
 * centre of the item rather than its left edge, because the caption is
 * centred under the icon and is usually wider than it. A caption too wide
 * for maxw breaks at a space onto a second line, and is truncated after
 * that rather than growing the cell.
 */
void icon_draw_item(HDC hdc, int cx, int y, HICON icon,
                    const char *label, BOOL selected, int maxw);

/* How tall a drawn item is: the icon, the gap, and room for both caption
   lines whether or not this particular caption uses them. */
int  icon_item_height(void);
void icon_draw_label(HDC hdc, int cx, int y, const char *label,
                     BOOL selected, int maxw);

#endif
