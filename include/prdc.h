#ifndef PRDC_H
#define PRDC_H

#include "gdi.h"

/*
 * THE PDF PRINTER, AS A DEVICE CONTEXT - milestone 19.2.
 *
 * A fourth kind of DC after the screen, memory and a metafile: one whose
 * every drawing call becomes PDF drawing commands rather than pixels, at
 * a printer's resolution, written out as a file when the document ends.
 * Its surface is zero by zero, as a metafile's is, so anything a GDI
 * entry point does not hand here is stopped by the ordinary clip test
 * rather than written through a null pointer.
 *
 * To a program it is a printer called "PDF Printer" on FILE:, driver
 * PDF, which is what WIN.INI's [windows] device= names. The output file
 * is asked for when the document starts, in the dialog 3.1's USER.EXE
 * carried for a printer on FILE:.
 */

#define PR_DEVICE  "PDF Printer"
#define PR_DRIVER  "PDF"
#define PR_PORT    "FILE:"

/* DEVMODE's paper sizes, and the two this printer offers. */
#define DMPAPER_LETTER 1
#define DMPAPER_A4     9

struct dc;
struct tfont;
struct region;
struct gdi_obj;

/*
 * A printer as WIN.INI's [devices] names it, "device=driver,port". Two
 * drivers are answered here: PDF, above, and IPP - a printer on the
 * network, whose port's line in [ports] is its ipp:// address and which
 * is sent PWG Raster (19.3, ipp.c).
 */
struct prdc_printer {
    char device[64];
    char driver[16];
    char port[32];
};

/* The installed printers this kernel can drive, in [devices] order. */
int  prdc_printers(struct prdc_printer *out, int max);

/* The [ports] entry whose value is `uri`: 1 and its name, or 0. */
int  prdc_uri_port(const char *uri, char *port, int max);

/* A network printer added to WIN.INI on the first free IPPn: port. */
int  prdc_install_ipp(const char *name, const char *uri,
                      struct prdc_printer *out);

/* [windows] device=: 1 and the default printer, or 0 and the PDF one. */
int  prdc_default_printer(struct prdc_printer *p);

/* Make `p` the default printer, in [windows] device=. */
void prdc_set_default(const struct prdc_printer *p);

/* One of them by its device name: 1 and the printer, or 0. */
int  prdc_find_printer(const char *device, struct prdc_printer *out);

/* What a printer with this driver draws at, and how many copies it
   makes of a page by itself. */
int  prdc_printer_dpi(const char *driver);
int  prdc_printer_copies(const char *driver);

/* Whether CreateDC's driver or device names a printer here. */
int  prdc_wants(const char *driver, const char *device);

/* A printer DC, or with `ic` an information context that answers
   questions and draws nothing. Any of the names may be NULL; `devmode`
   may be NULL. */
HDC  prdc_create(const char *driver, const char *device, const char *port,
                 const void *devmode, int ic);
void prdc_delete(struct dc *d);

/* GetDeviceCaps for a printer DC: 1 and the answer when the index is
   one a printer answers differently from the display, else 0. */
int  prdc_devcaps(const struct dc *d, int index, int *out);

/* A printer's saved paper and orientation, from its WIN.INI section,
   and saving them - what Print Setup changes and every new DC starts
   from. NULL names are the PDF printer. */
void prdc_settings(const char *device, const char *port, int *paper,
                   int *landscape);
void prdc_save_settings(const char *device, const char *port, int paper,
                        int landscape);

/* A network printer's own options: two-sided, quality and paper source,
   kept beside the paper and the orientation. */
void prdc_options(const char *device, const char *port, int *duplex,
                  int *quality, char *source, int smax);
void prdc_save_options(const char *device, const char *port, int duplex,
                       int quality, const char *source);

/* The printer's resolution, for the mapping modes and default fonts. */
int  prdc_dpi(const struct dc *d);

/* Escape, with the in and out pointers already flat. */
int  prdc_escape(HDC hdc, int esc, int cb, const void *in, void *out);

/* The 3.1 document calls. A negative answer is an SP_ error code. */
int  prdc_start_doc(HDC hdc, const char *name, const char *output);
int  prdc_end_doc(HDC hdc);
int  prdc_start_page(HDC hdc);
int  prdc_end_page(HDC hdc);
int  prdc_abort_doc(HDC hdc);
int  prdc_set_abort_proc(HDC hdc, DWORD proc);

/* The drawing, in the DC's LOGICAL coordinates unless said otherwise. */
void prdc_line(struct dc *d, int x1, int y1, int x2, int y2);
void prdc_rect(struct dc *d, int l, int t, int r, int b);
void prdc_ellipse(struct dc *d, int l, int t, int r, int b);
void prdc_round_rect(struct dc *d, int l, int t, int r, int b, int ew, int eh);
void prdc_polygon(struct dc *d, const POINT *pts, int n);
void prdc_polyline(struct dc *d, const POINT *pts, int n);
void prdc_fill_rect(struct dc *d, const RECT *rc, HBRUSH hbr);
void prdc_frame_rect(struct dc *d, const RECT *rc, HBRUSH hbr);
void prdc_fill_rgn(struct dc *d, const struct region *rg, struct gdi_obj *brush);
void prdc_pixel(struct dc *d, int x, int y, COLORREF c);
int  prdc_patblt(struct dc *d, int x, int y, int w, int h, DWORD rop);
int  prdc_blt(struct dc *d, int x, int y, int w, int h, struct dc *s,
              int sx, int sy, int sw, int sh, DWORD rop);

/* Text in DEVICE coordinates, laid out by shape.c: the pen, the
   baseline, the cell's top and height, and each glyph's advance. */
void prdc_text(struct dc *d, const struct tfont *t, int pen, int base,
               int top, int h, const char *s, int n, const int *adv);

void prdc_selftest(void);

#endif
