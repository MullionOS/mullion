#ifndef PDF_H
#define PDF_H

#include "types.h"
#include "gdi.h"
#include "tfont.h"

/*
 * A PDF DOCUMENT BUILT IN MEMORY, for the PDF printer (prdc.c).
 *
 * **EVERYTHING IS IN DEVICE PIXELS.** The kernel has no floating point,
 * and a printer DC's coordinates are already whole pixels at its own
 * resolution - so each page opens with one transform that scales those
 * pixels to points and turns the y axis over, and every number after it
 * is an integer in the same space GDI drew in. Text is placed glyph by
 * glyph at the advances GDI measured with, so a program's own layout
 * and the PDF agree to the pixel.
 *
 * Fonts are the TrueType faces GDI realized, embedded whole; images are
 * 24-bit RGB. Every stream is FlateDecode through deflate.c.
 */

struct pdf;

struct pdf *pdf_new(int w_px, int h_px, int dpi);
void pdf_free(struct pdf *p);

int  pdf_page_begin(struct pdf *p);
int  pdf_page_end(struct pdf *p);
/* Drop the open page unwritten: a page started and never drawn on. */
void pdf_page_discard(struct pdf *p);
int  pdf_pages(const struct pdf *p);

/* Graphics state */
void pdf_save(struct pdf *p);
void pdf_restore(struct pdf *p);
void pdf_fill_color(struct pdf *p, COLORREF c);
void pdf_stroke_color(struct pdf *p, COLORREF c);
void pdf_line_width(struct pdf *p, int px);
/* A dash pattern in device pixels; n = 0 is solid. Round caps when the
   pattern is dots, butt otherwise. */
void pdf_dash(struct pdf *p, const int *pattern, int n);

/* Paths */
void pdf_move(struct pdf *p, int x, int y);
void pdf_line(struct pdf *p, int x, int y);
void pdf_curve(struct pdf *p, int x1, int y1, int x2, int y2, int x3, int y3);
void pdf_rect(struct pdf *p, int x, int y, int w, int h);
void pdf_close(struct pdf *p);

#define PDF_FILL      1
#define PDF_STROKE    2
#define PDF_EVENODD   4
void pdf_paint(struct pdf *p, int how);       /* how 0 ends the path */
void pdf_clip(struct pdf *p, int evenodd);     /* the current path */

/* An ellipse in the box, as four Bezier quarters, closed. */
void pdf_ellipse(struct pdf *p, int l, int t, int r, int b);

/*
 * Text: `n` bytes of Windows-1252 from (x, base) - base being the
 * baseline - each glyph `adv[i]` device pixels after the last, in the
 * face `t` at its own em.
 */
void pdf_text(struct pdf *p, const struct tfont *t, int x, int base,
              const uint8_t *s, int n, const int *adv);

/* A picture of w x h RGB pixels, top row first, into a device box.
   `key` is a colour 0xRRGGBB that is left unpainted, or -1 for none -
   which is how a blit that ANDs or ORs onto the page prints. */
int  pdf_image(struct pdf *p, int w, int h, const uint8_t *rgb,
               int x, int y, int dw, int dh, long key);

/* The whole file: kalloc'd, the caller kfree's it. Zero on success. */
int  pdf_finish(struct pdf *p, uint8_t **out, uint32_t *len);

void pdf_selftest(void);

#endif
