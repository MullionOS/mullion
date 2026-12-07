/*
 * THE PDF PRINTER - see prdc.h.
 *
 * **VECTOR, NOT A PICTURE OF THE PAGE.** Decided in December 2026 by the
 * person whose project this is: each GDI call becomes the PDF command
 * that draws the same thing, text as text in the face GDI chose, so a
 * printed page is small, sharp at any size and its words can be found
 * and copied. What PDF cannot say - a raster operation that reads the
 * page, an XOR - is approximated and said so once in the log.
 *
 * **300 DOTS AN INCH, AND THE PROGRAM SEES THEM.** A printer DC's device
 * units are a 300 dpi page, which is what GetDeviceCaps answers and what
 * every program of the era laid a page out against; the PDF writer then
 * scales those pixels to points. So a program's text is placed at the
 * advances it measured, in pixels it counted.
 *
 * **ONE DRAWING CALL IS ONE q...Q.** Each primitive saves the graphics
 * state, sets its own clip, colour and pen, draws and restores - so no
 * state leaks from one call into the next and a clip a program narrowed
 * for one TextOut cannot outlive it. The files are larger for it and
 * every one of them is right.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#include "prdc.h"
#include "gdiobj.h"
#include "pdf.h"
#include "tfont.h"
#include "region.h"
#include "user.h"
#include "dialog.h"
#include "vfs.h"
#include "kalloc.h"
#include "serial.h"
#include "profile.h"
#include "win16kernel.h"
#include "ipp.h"
#include "pwg.h"
#include "mem.h"

#define DPI        300            /* the PDF printer's */

/* What a printer IS, from its driver name. */
#define KIND_PDF   0
#define KIND_IPP   1
#define IPP_DRIVER "IPP"
#define MAX_JOBS   4

/* The escapes a printer answers, by their 3.1 numbers. */
#define NEWFRAME          1
#define ABORTDOC_ESC      2
#define NEXTBAND          3
#define FLUSHOUTPUT       6
#define DRAFTMODE         7
#define QUERYESCSUPPORT   8
#define SETABORTPROC_ESC  9
#define STARTDOC_ESC     10
#define ENDDOC_ESC       11
#define GETPHYSPAGESIZE  12
#define GETPRINTINGOFFSET 13
#define GETSCALINGFACTOR 14
#define SETCOPYCOUNT     17

#define SP_ERROR       (-1)
#define SP_USERABORT   (-3)
#define SP_OUTOFDISK   (-4)
#define SP_OUTOFMEMORY (-5)

/* GetDeviceCaps indices this printer answers itself. */
#define DRIVERVERSION   0
#define TECHNOLOGY      2
#define HORZSIZE        4
#define VERTSIZE        6
#define HORZRES         8
#define VERTRES        10
#define BITSPIXEL      12
#define PLANES         14
#define CURVECAPS      28
#define LINECAPS       30
#define POLYGONALCAPS  32
#define TEXTCAPS       34
#define CLIPCAPS       36
#define RASTERCAPS     38
#define ASPECTX        40
#define ASPECTY        42
#define ASPECTXY       44
#define LOGPIXELSX     88
#define LOGPIXELSY     90
#define DT_RASPRINTER   2

struct prjob {
    int      used, ic;
    HDC      hdc;
    int      kind;           /* KIND_ */
    int      dpi, scale;     /* drawn at dpi, sent at dpi * scale */
    int      w, h, paper, landscape, copies;
    char     device[64];
    char     port[80];
    char     file[VFS_MAX_PATH];
    struct pdf *pdf;

    /*
     * A raster printer's page and its document: the surface GDI draws
     * on, and the PWG Raster the finished pages are encoded into. Both
     * are frames rather than heap - a 600 dpi A4 page is 139MB.
     */
    uint32_t *page;
    uint64_t page_phys;
    uint32_t page_frames;
    struct ipp_buf out;
    char     uri[160];       /* where the document goes */
    int      duplex;         /* DMDUP_: 1 simplex, 2 long edge, 3 short */
    int      quality;        /* DMRES_ draft -1, medium -3, high -4; 0 */
    char     source[24];     /* a media-source keyword, "" the printer's */
    char     back[16];       /* the printer's sheet-back, asked at start */
    char     docname[64];
    int      to_file;        /* the document goes to j->file instead */
    int      pages;
    int      in_doc, in_page, band;
    int      drawn;          /* anything drawn on the open page */
    int      band_ended;     /* NEXTBAND's empty band closed the page */
    DWORD    abort_proc;
};

static struct prjob g_jobs[MAX_JOBS];

HDC  dc_create_printer(void *job, int w, int h);  /* dc.c */
void dc_set_page(HDC hdc, uint32_t *bits, int w, int h);
void dc_clear_page(HDC hdc, int w, int h);
int  blt_src_rgb(struct dc *d, struct dc *s, int sx, int sy, int sw, int sh,
                 uint8_t *rgb);                    /* blt.c */

/* ------------------------------------------------------------------ */

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c; }

static int eq_nocase(const char *a, const char *b)
{
    if (!a || !b) return 0;
    for (; *a && *b; a++, b++) if (lower(*a) != lower(*b)) return 0;
    return *a == *b;
}

static int slen(const char *s) { int n = 0; while (s && s[n]) n++; return n; }

static void scopy(char *d, const char *s, int max)
{
    int i;

    for (i = 0; s && s[i] && i < max - 1; i++) d[i] = s[i];
    d[i] = 0;
}

/* The driver name with any ".DRV" a caller left on it. */
static void driver_base(const char *driver, char *base, int max)
{
    int i;

    for (i = 0; driver && driver[i] && driver[i] != '.' && i < max - 1; i++)
        base[i] = driver[i];
    base[i] = 0;
}

static int kind_of(const char *driver)
{
    char base[16];

    driver_base(driver, base, sizeof base);
    if (eq_nocase(base, PR_DRIVER)) return KIND_PDF;
    if (eq_nocase(base, IPP_DRIVER)) return KIND_IPP;
    return -1;
}

/*
 * **WHICH PRINTERS THERE ARE IS WIN.INI'S [devices]**, "name=driver,port"
 * a line, as 3.1 kept it - so a printer is added the way it was then, by
 * a line in a file, and every program that reads the list itself finds
 * the same ones PrintDlg offers.
 */
static int split_entry(const char *v, char *driver, int dmax, char *port,
                       int pmax)
{
    int i = 0, n = 0;

    while (v[i] == ' ') i++;
    while (v[i] && v[i] != ',' && n < dmax - 1) driver[n++] = v[i++];
    driver[n] = 0;
    while (n && driver[n - 1] == ' ') driver[--n] = 0;
    if (v[i] == ',') i++;
    while (v[i] == ' ') i++;
    n = 0;
    while (v[i] && v[i] != ',' && n < pmax - 1) port[n++] = v[i++];
    port[n] = 0;
    while (n && port[n - 1] == ' ') port[--n] = 0;
    return driver[0] != 0;
}

int prdc_printers(struct prdc_printer *out, int max)
{
    static char keys[1024];
    char val[128];
    int n = 0, at = 0, i;

    profile_get(w16_win_ini(), "devices", NULL, "", keys, sizeof keys);
    while (keys[at] && n < max) {
        struct prdc_printer *p = &out[n];

        scopy(p->device, keys + at, sizeof p->device);
        at += slen(keys + at) + 1;
        profile_get(w16_win_ini(), "devices", p->device, "", val, sizeof val);
        if (!split_entry(val, p->driver, sizeof p->driver, p->port,
                         sizeof p->port))
            continue;
        if (kind_of(p->driver) < 0) continue;   /* nothing here drives it */
        for (i = 0; i < n; i++) if (eq_nocase(out[i].device, p->device)) break;
        if (i == n) n++;
    }
    return n;
}

/* The port in [ports] whose value is `uri`, copied out: 1, or 0. */
int prdc_uri_port(const char *uri, char *port, int max)
{
    static char keys[1024];
    char val[128];
    int at = 0;

    profile_get(w16_win_ini(), "ports", NULL, "", keys, sizeof keys);
    for (; keys[at]; at += slen(keys + at) + 1) {
        profile_get(w16_win_ini(), "ports", keys + at, "", val, sizeof val);
        if (eq_nocase(val, uri)) {
            if (port) scopy(port, keys + at, max);
            return 1;
        }
    }
    return 0;
}

/*
 * A printer mDNS found, installed the way a WIN.INI line installs one:
 * the first free IPPn: in [ports] given its URI, and [devices] and
 * [PrinterPorts] naming it. 3.1's Control Panel wrote the same three.
 */
int prdc_install_ipp(const char *name, const char *uri, struct prdc_printer *out)
{
    char port[8] = "IPP1:", val[64], line[48];
    int n, k;

    if (!prdc_uri_port(uri, port, sizeof port)) {
        for (n = 1; n <= 9; n++) {
            port[3] = (char)('0' + n);
            profile_get(w16_win_ini(), "ports", port, "", val, sizeof val);
            if (!val[0]) break;
        }
        if (n > 9) return 0;
        if (!profile_write(w16_win_ini(), "ports", port, uri)) return 0;
    }
    scopy(line, "IPP,", sizeof line);
    k = slen(line);
    scopy(line + k, port, sizeof line - k);
    profile_write(w16_win_ini(), "devices", name, line);
    k = slen(line);
    scopy(line + k, ",15,45", sizeof line - k);
    profile_write(w16_win_ini(), "PrinterPorts", name, line);
    scopy(out->device, name, sizeof out->device);
    scopy(out->driver, "IPP", sizeof out->driver);
    scopy(out->port, port, sizeof out->port);
    kprintf("prn: installed \"%s\" on %s, %s\n", name, port, uri);
    return 1;
}

/* [windows] device=, "name,driver,port": the printer a program gets. */
int prdc_default_printer(struct prdc_printer *p)
{
    char val[160];
    int i = 0, n = 0;

    profile_get(w16_win_ini(), "windows", "device", "", val, sizeof val);
    while (val[i] && val[i] != ',' && n < (int)sizeof p->device - 1)
        p->device[n++] = val[i++];
    p->device[n] = 0;
    if (val[i] == ',' && p->device[0] &&
        split_entry(val + i + 1, p->driver, sizeof p->driver, p->port,
                    sizeof p->port) && kind_of(p->driver) >= 0)
        return 1;
    scopy(p->device, PR_DEVICE, sizeof p->device);
    scopy(p->driver, PR_DRIVER, sizeof p->driver);
    scopy(p->port, PR_PORT, sizeof p->port);
    return 0;
}

/*
 * [windows] device=, which is what Print Manager's Set Default Printer and
 * Control Panel's Printers wrote: "device,driver,port", read back by every
 * program that asks for the default printer.
 */
void prdc_set_default(const struct prdc_printer *p)
{
    char val[160];
    int n;

    scopy(val, p->device, sizeof val);
    n = slen(val);
    scopy(val + n, ",", (int)sizeof val - n); n = slen(val);
    scopy(val + n, p->driver, (int)sizeof val - n); n = slen(val);
    scopy(val + n, ",", (int)sizeof val - n); n = slen(val);
    scopy(val + n, p->port, (int)sizeof val - n);
    profile_write(w16_win_ini(), "windows", "device", val);
    kprintf("prn: the default printer is now %s on %s\n", p->device, p->port);
}

/* A printer by its name, from [devices]. */
int prdc_find_printer(const char *device, struct prdc_printer *out)
{
    static struct prdc_printer list[16];
    int n = prdc_printers(list, 16), i;

    for (i = 0; i < n; i++)
        if (eq_nocase(list[i].device, device)) { *out = list[i]; return 1; }
    return 0;
}

int prdc_wants(const char *driver, const char *device)
{
    struct prdc_printer p;

    if (kind_of(driver) >= 0) return 1;
    if (device && eq_nocase(device, PR_DEVICE)) return 1;
    return device && prdc_find_printer(device, &p);
}

static struct prjob *job_of(const struct dc *d)
{
    return d ? (struct prjob *)d->pr : NULL;
}

static struct prjob *job_of_hdc(HDC hdc) { return job_of(dc_get(hdc)); }

int prdc_dpi(const struct dc *d)
{
    const struct prjob *j = d ? (const struct prjob *)d->pr : NULL;

    return j ? j->dpi : DPI;
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
           (uint32_t)p[3] << 24;
}

/* The page in device pixels, from the paper and the orientation. */
static void page_size(struct prjob *j)
{
    int w, h;

    if (j->paper == DMPAPER_LETTER) {           /* 8.5 x 11 in */
        w = 85 * j->dpi / 10; h = 11 * j->dpi;
    } else {                                    /* 210 x 297 mm */
        w = j->dpi == 600 ? 4960 : 2480 * j->dpi / 300;
        h = j->dpi == 600 ? 7016 : 3508 * j->dpi / 300;
    }
    if (j->landscape) { j->w = h; j->h = w; }
    else              { j->w = w; j->h = h; }
}

/*
 * **A DEVMODE IS READ BY ITS dmFields**, the one word that says which of
 * the rest a caller filled in: Write hands over the structure the driver
 * gave it back with every field it did not mean left as the driver's
 * defaults, and a structure from somebody else's printer may carry a
 * paper size this printer has no such paper for. Offsets are 3.1's.
 */
static void read_devmode(struct prjob *j, const uint8_t *dm)
{
    uint32_t fields;
    int v;

    if (!dm) return;
    fields = rd32(dm + 40);
    if (fields & 0x0001) j->landscape = rd16(dm + 44) == 2;
    if (fields & 0x0002) {
        v = rd16(dm + 46);
        if (v == DMPAPER_LETTER || v == DMPAPER_A4) j->paper = v;
    }
    if (fields & 0x0100) {
        v = rd16(dm + 54);
        if (v > 0 && v < 100) j->copies = v;
    }
    /* A quality is one of the DMRES_ words, which are negative; a
       positive dmPrintQuality is a resolution, which this printer has
       one of and does not change. */
    if (fields & 0x0400) {
        v = (int16_t)rd16(dm + 58);
        if (v == -1 || v == -2 || v == -3 || v == -4) j->quality = v;
    }
    if (fields & 0x1000) {
        v = rd16(dm + 62);
        if (v >= 1 && v <= 3) j->duplex = v;
    }
}

/*
 * **THE PRINTER'S OWN SETTINGS LIVE IN WIN.INI**, in a section named for
 * the printer and its port the way 3.1's drivers kept theirs - "[PDF
 * Printer,FILE:]" - so Print Setup's choice is the default every program
 * gets afterwards, and survives a boot.
 */
static void section_of(char *sec, int max, const char *device,
                       const char *port)
{
    scopy(sec, device && device[0] ? device : PR_DEVICE, max);
    scopy(sec + slen(sec), ",", max - slen(sec));
    scopy(sec + slen(sec), port && port[0] ? port : PR_PORT, max - slen(sec));
}

void prdc_settings(const char *device, const char *port, int *paper,
                   int *landscape)
{
    char sec[160];
    int p;

    section_of(sec, sizeof sec, device, port);
    p = profile_get_int(w16_win_ini(), sec, "Paper", DMPAPER_A4);
    if (paper) *paper = (p == DMPAPER_LETTER) ? DMPAPER_LETTER : DMPAPER_A4;
    if (landscape)
        *landscape = profile_get_int(w16_win_ini(), sec, "Orientation", 1)
                     == 2;
}

/*
 * **AND A NETWORK PRINTER'S OPTIONS BESIDE THEM**, in the same section:
 * Duplex as DEVMODE spells it (1 simplex, 2 long edge, 3 short edge),
 * Quality as a DMRES_ word or nought for the printer's own, and Source as
 * the printer's own media-source keyword. The key names are this
 * project's; 3.1's drivers each chose their own.
 */
void prdc_options(const char *device, const char *port, int *duplex,
                  int *quality, char *source, int smax)
{
    char sec[160];
    int v;

    section_of(sec, sizeof sec, device, port);
    v = profile_get_int(w16_win_ini(), sec, "Duplex", 1);
    if (duplex) *duplex = (v >= 1 && v <= 3) ? v : 1;
    v = profile_get_int(w16_win_ini(), sec, "Quality", 0);
    if (quality) *quality = (v >= -4 && v <= -1) ? v : 0;
    if (source) profile_get(w16_win_ini(), sec, "Source", "", source, smax);
}

void prdc_save_options(const char *device, const char *port, int duplex,
                       int quality, const char *source)
{
    char sec[160], v[8];

    section_of(sec, sizeof sec, device, port);
    v[0] = (char)('0' + (duplex >= 1 && duplex <= 3 ? duplex : 1)); v[1] = 0;
    profile_write(w16_win_ini(), sec, "Duplex", v);
    if (quality < 0) { v[0] = '-'; v[1] = (char)('0' - quality); v[2] = 0; }
    else { v[0] = '0'; v[1] = 0; }
    profile_write(w16_win_ini(), sec, "Quality", v);
    profile_write(w16_win_ini(), sec, "Source", source && source[0] ? source : NULL);
}

void prdc_save_settings(const char *device, const char *port, int paper,
                        int landscape)
{
    char sec[160];

    section_of(sec, sizeof sec, device, port);
    profile_write(w16_win_ini(), sec, "Paper",
                  paper == DMPAPER_LETTER ? "1" : "9");
    profile_write(w16_win_ini(), sec, "Orientation", landscape ? "2" : "1");
}

/*
 * **A RASTER PAGE IS 600 DPI WHERE THERE IS ROOM FOR ONE**, which is the
 * Brother's own resolution and the only one its PWG Raster takes; a
 * machine of under 768MB - a 256MB test guest - draws at 300 and
 * the encoder doubles every pixel. Decided by the machine rather than
 * by the allocation, so an information context and a DC of the same
 * printer always agree about the page a program lays out against.
 */
static void raster_res(struct prjob *j)
{
    if (mem_total() >= (768ull << 20)) { j->dpi = 600; j->scale = 1; }
    else                             { j->dpi = 300; j->scale = 2; }
}

int prdc_printer_dpi(const char *driver)
{
    struct prjob j;

    if (kind_of(driver) != KIND_IPP) return DPI;
    raster_res(&j);
    return j.dpi;
}

int prdc_printer_copies(const char *driver)
{
    return kind_of(driver) == KIND_IPP ? 99 : 1;
}

/*
 * **THE PAGE EXISTS FROM StartDoc TO EndDoc AND NO LONGER.** A program
 * makes printer DCs to lay a document out against as well as to print
 * it - Word made three at once - and a 600 dpi page is 139MB. Outside a
 * document the DC is the PDF printer's kind, a zero-by-zero surface
 * whose drawing is discarded, which is what a 3.1 driver did with
 * drawing outside a page.
 */
static int page_take(struct prjob *j)
{
    j->page_frames = (uint32_t)(((uint64_t)j->w * j->h * 4 + 4095) / 4096);
    j->page_phys = phys_alloc(j->page_frames, MEM_4GB);
    if (!j->page_phys) {
        kprintf("prn: no %u MB for a %dx%d page\n", j->page_frames / 256,
                j->w, j->h);
        return 0;
    }
    j->page = (uint32_t *)phys_to_virt(j->page_phys);
    dc_set_page(j->hdc, j->page, j->w, j->h);
    return 1;
}

static void page_give(struct prjob *j)
{
    if (!j->page) return;
    dc_clear_page(j->hdc, j->w, j->h);
    phys_free(j->page_phys, j->page_frames);
    j->page = NULL;
}

static void page_white(struct prjob *j)
{
    uint32_t i, n = (uint32_t)j->w * (uint32_t)j->h;

    for (i = 0; i < n; i++) j->page[i] = 0xFFFFFF;
}

static int page_blank(const struct prjob *j)
{
    uint32_t i, n = (uint32_t)j->w * (uint32_t)j->h;

    for (i = 0; i < n; i++) if ((j->page[i] & 0xFFFFFF) != 0xFFFFFF) return 0;
    return 1;
}

HDC prdc_create(const char *driver, const char *device, const char *port,
                const void *devmode, int ic)
{
    struct prjob *j = NULL;
    struct prdc_printer pr;
    int i;

    /* Which printer: the name's [devices] line, then what the caller
       spelled out over it - CreateDC's output argument is the port. */
    pr.device[0] = pr.driver[0] = pr.port[0] = 0;
    if (device && device[0] && !prdc_find_printer(device, &pr))
        scopy(pr.device, device, sizeof pr.device);
    if (kind_of(driver) >= 0) scopy(pr.driver, driver, sizeof pr.driver);
    if (kind_of(pr.driver) < 0) scopy(pr.driver, PR_DRIVER, sizeof pr.driver);
    if (!pr.device[0]) {
        if (kind_of(pr.driver) == KIND_PDF) {
            scopy(pr.device, PR_DEVICE, sizeof pr.device);
        } else {
            static struct prdc_printer list[16];
            int n = prdc_printers(list, 16);

            for (i = 0; i < n; i++)
                if (kind_of(list[i].driver) == kind_of(pr.driver)) {
                    pr = list[i];
                    break;
                }
        }
    }
    if (port && port[0]) scopy(pr.port, port, sizeof pr.port);
    if (!pr.port[0] && kind_of(pr.driver) == KIND_PDF)
        scopy(pr.port, PR_PORT, sizeof pr.port);

    for (i = 0; i < MAX_JOBS; i++)
        if (!g_jobs[i].used) { j = &g_jobs[i]; break; }
    if (!j) {
        kprintf("prn: all %d printer DCs are in use\n", MAX_JOBS);
        return 0;
    }
    for (i = 0; i < (int)sizeof *j; i++) ((uint8_t *)j)[i] = 0;
    j->used = 1;
    j->ic = ic;
    j->kind = kind_of(pr.driver);
    scopy(j->device, pr.device, sizeof j->device);
    scopy(j->port, pr.port, sizeof j->port);
    if (j->kind == KIND_IPP) raster_res(j);
    else { j->dpi = DPI; j->scale = 1; }
    prdc_settings(j->device, j->port, &j->paper, &j->landscape);
    j->copies = 1;
    if (j->kind == KIND_IPP)
        prdc_options(j->device, j->port, &j->duplex, &j->quality, j->source,
                     (int)sizeof j->source);
    read_devmode(j, (const uint8_t *)devmode);
    page_size(j);

    j->hdc = dc_create_printer(j, j->w, j->h);
    if (!j->hdc) { j->used = 0; return 0; }
    kprintf("prn: %s %s on %s, %s %s, %dx%d at %d dpi\n", j->device,
            ic ? "information context" : "DC", j->port,
            j->paper == DMPAPER_LETTER ? "Letter" : "A4",
            j->landscape ? "landscape" : "portrait", j->w, j->h, j->dpi);
    return j->hdc;
}

void prdc_delete(struct dc *d)
{
    struct prjob *j = job_of(d);

    if (!j) return;
    if (j->pdf) {
        kprintf("prn: a DC deleted with its document open, discarded\n");
        pdf_free(j->pdf);
    }
    j->pdf = NULL;
    if (j->out.data) {
        kprintf("prn: a DC deleted with its document open, discarded\n");
        ipp_buf_free(&j->out);
    }
    page_give(j);
    j->used = 0;
    d->pr = NULL;
}

int prdc_devcaps(const struct dc *d, int index, int *out)
{
    struct prjob *j = job_of(d);

    if (!j) return 0;
    switch (index) {
    case DRIVERVERSION: *out = 0x0300; break;
    case TECHNOLOGY:    *out = DT_RASPRINTER; break;
    case HORZSIZE:      *out = j->w * 254 / (j->dpi * 10); break;
    case VERTSIZE:      *out = j->h * 254 / (j->dpi * 10); break;
    case HORZRES:       *out = j->w; break;
    case VERTRES:       *out = j->h; break;
    /* A PDF page is truecolour, so the printer says so itself rather
       than passing the display's sixteen bits through. */
    case BITSPIXEL:     *out = 24; break;
    case PLANES:        *out = 1; break;
    case LOGPIXELSX:
    case LOGPIXELSY:    *out = j->dpi; break;
    case ASPECTX:
    case ASPECTY:       *out = j->dpi; break;
    case ASPECTXY:      *out = j->dpi * 1414 / 1000; break;  /* sqrt 2 */
    case CURVECAPS:     *out = 0x00FF; break;
    case LINECAPS:      *out = 0x00FE; break;
    case POLYGONALCAPS: *out = 0x00FF; break;
    /* Character and stroke precision, underline and strike-out - and no
       raster fonts, so a program enumerates the TrueType ones. */
    case TEXTCAPS:      *out = 0x1807; break;
    case CLIPCAPS:      *out = 1; break;            /* CP_RECTANGLE */
    /* BITBLT, BITMAP64, GDI20_OUTPUT, DI_BITMAP, DIBTODEV, BIGFONT,
       STRETCHBLT, STRETCHDIB - and not BANDING, so a program of the era
       draws the whole page at once rather than asking NEXTBAND. */
    case RASTERCAPS:    *out = 0x2E99; break;
    default:            return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* Print To File                                                       */
/* ------------------------------------------------------------------ */

static char g_ptf_name[VFS_MAX_PATH];

/* 3.1's dialog base units, two pixels a unit each way, as fontdlg.c
   explains: the template's controls land where they were in pixels. */
static int du_x(int v) { return v * 2; }
static int du_y(int v) { return v * 2; }

static BOOL ptf_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        SendDlgItemMessage(dlg, 10, EM_LIMITTEXT, VFS_MAX_PATH - 8, 0);
        SetFocus(GetDlgItem(dlg, 10));
        return FALSE;
    case WM_COMMAND:
        if ((int)wp == IDOK) {
            GetDlgItemText(dlg, 10, g_ptf_name, (int)sizeof g_ptf_name);
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if ((int)wp == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
        break;
    }
    return FALSE;
}

/*
 * **THE DIALOG IS USER.EXE's OWN**, read out of its resources: 200 by 52
 * dialog units, "&Output File Name:" over an edit field 140 wide, OK and
 * Cancel down the right. 3.1 put it up for any printer connected to
 * FILE:, which this one always is unless WIN.INI names a file instead.
 */
static int ask_file(char *out, int max)
{
    struct ctl { const char *cls, *text; DWORD style; int x, y, w, h, id; };
    static const struct ctl c[] = {
        { "STATIC", "&Output File Name:", SS_LEFTNOWORDWRAP,   8,  6,  63, 10, 101 },
        { "EDIT",   "", WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, 9, 18, 140, 12, 10 },
        { "BUTTON", "OK",     BS_DEFPUSHBUTTON | WS_TABSTOP | WS_GROUP, 160,  6, 35, 14, IDOK },
        { "BUTTON", "Cancel", BS_PUSHBUTTON | WS_TABSTOP,        160, 25, 35, 14, IDCANCEL },
    };
    HWND dlg = dlg_open("Print To File", du_x(200), du_y(52),
                        GetActiveWindow(), ptf_proc);
    int i;

    if (!dlg) return 0;
    for (i = 0; i < (int)(sizeof c / sizeof c[0]); i++)
        CreateWindow(c[i].cls, c[i].text, c[i].style | WS_CHILD | WS_VISIBLE,
                     du_x(c[i].x), du_y(c[i].y), du_x(c[i].w), du_y(c[i].h),
                     dlg, (HMENU)(UINT)c[i].id, 0, NULL);
    g_ptf_name[0] = 0;
    if (dlg_run(dlg, 0) != IDOK || !g_ptf_name[0]) return 0;
    scopy(out, g_ptf_name, max);
    return 1;
}

/*
 * A name somebody typed, made into a path the VFS takes: a drive in
 * front when there is none, and .PDF behind when there is no extension.
 */
static void full_name(const char *in, char *out, int max, const char *ext)
{
    int n = 0, i, dot = 0;

    while (*in == ' ') in++;
    if (!(in[0] && in[1] == ':')) {
        scopy(out, in[0] == '\\' ? "C:" : "C:\\", max);
        n = slen(out);
    }
    for (i = 0; in[i] && n < max - 1; i++) {
        out[n++] = in[i] >= 'a' && in[i] <= 'z' ? (char)(in[i] - 32) : in[i];
        if (in[i] == '.') dot = 1;
        if (in[i] == '\\') dot = 0;
    }
    out[n] = 0;
    while (n > 0 && out[n - 1] == ' ') out[--n] = 0;
    if (!dot && n + 4 < max) scopy(out + n, ext, max - n);
}

/* ------------------------------------------------------------------ */
/* The document                                                        */
/* ------------------------------------------------------------------ */

static void say(const char *a, const char *b, const char *c)
{
    char msg[VFS_MAX_PATH + 160];

    scopy(msg, a, sizeof msg);
    scopy(msg + slen(msg), b, (int)sizeof msg - slen(msg));
    scopy(msg + slen(msg), c, (int)sizeof msg - slen(msg));
    MessageBox(GetActiveWindow(), msg, "Print", MB_OK);
}

/*
 * **A RASTER PRINTER'S ADDRESS IS ITS PORT'S LINE IN [ports]**, the
 * section where 3.1 kept a port's settings: "IPP1:=ipp://192.0.2.10/
 * ipp/print". Anything there that is not an ipp:// address is taken as
 * a file to write the PWG Raster into, which is how the pages a printer
 * would get can be looked at.
 *
 * **A PORT NAME AS StartDoc's OUTPUT IS THE PRINTER'S OWN PORT**, not a
 * file: Word fills DOCINFO's lpszOutput with the port it found in WIN.INI,
 * "IPP1:", and taken as a name that was C:\IPP1:.PDF. A name with a colon
 * at its end and no backslash in it is a port.
 */
static int is_port(const char *s)
{
    int n = slen(s), i;

    if (n < 2 || s[n - 1] != ':') return 0;
    for (i = 0; i < n; i++) if (s[i] == '\\') return 0;
    return 1;
}

static int raster_start(struct prjob *j, const char *name, const char *output)
{
    char uri[160];

    j->to_file = 0;
    j->uri[0] = 0;
    if (output && output[0] && !is_port(output)) {
        full_name(output, j->file, sizeof j->file, ".PWG");
        j->to_file = 1;
    } else {
        profile_get(w16_win_ini(), "ports", j->port, "", uri, sizeof uri);
        if (ipp_is_uri(uri)) {
            scopy(j->uri, uri, sizeof j->uri);
            /*
             * **TWO-SIDED PAGES NEED THE PRINTER'S SHEET-BACK BEFORE THE
             * FIRST BACK IS ENCODED**, so it is asked here, once a
             * document, and only when two sides were chosen. A printer
             * that cannot be asked gets "normal", which is what most say.
             */
            j->back[0] = 0;
            if (j->duplex > 1) {
                struct ipp_caps c;

                if (ipp_query(j->uri, &c) == 0) {
                    scopy(j->back, c.back, sizeof j->back);
                    if (!c.duplex) {
                        kprintf("prn: %s is one-sided; printing one-sided\n",
                                j->device);
                        j->duplex = 1;
                    }
                }
            }
        } else if (uri[0]) {
            full_name(uri, j->file, sizeof j->file, ".PWG");
            j->to_file = 1;
        } else {
            say("There is no address for ", j->port,
                ". Add one under [ports] in WIN.INI.");
            kprintf("prn: %s has no address in [ports]\n", j->port);
            return SP_ERROR;
        }
    }
    if (j->to_file && !vfs_writable(j->file)) {
        say("Cannot write to ", j->file, ".");
        kprintf("prn: %s is not writable\n", j->file);
        return SP_ERROR;
    }
    if (!page_take(j)) {
        say("There is not enough memory to print to ", j->device, ".");
        return SP_OUTOFMEMORY;
    }
    if (!ipp_buf_reserve(&j->out, PWG_SYNC_LEN)) {
        page_give(j);
        return SP_OUTOFMEMORY;
    }
    j->out.len = pwg_sync(j->out.data);
    scopy(j->docname, name ? name : "", sizeof j->docname);
    page_white(j);
    j->pages = 0;
    j->in_doc = 1;
    j->in_page = 0;
    j->band = 0;
    j->band_ended = 0;
    kprintf("prn: document \"%s\" to %s\n", j->docname,
            j->to_file ? j->file : j->uri);
    return (int)(j - g_jobs) + 1;
}

/*
 * The page, encoded onto the end of the document and cleared. Turned to
 * portrait when the program drew it landscape, because a raster is sent
 * the way the sheet goes through the printer.
 */
static int raster_end_page(struct prjob *j)
{
    struct pwg_page pg;
    struct pwg_enc e;
    uint8_t *scr;
    uint32_t need;
    int sh, letter = j->paper == DMPAPER_LETTER;

    pg.scale = j->scale;
    pg.dpi = j->dpi * j->scale;
    pg.rotate = j->landscape;
    pg.w = (j->landscape ? j->h : j->w) * j->scale;
    pg.h = (j->landscape ? j->w : j->h) * j->scale;
    pg.pts_w = letter ? 612 : 595;
    pg.pts_h = letter ? 792 : 842;
    pg.media = letter ? "na_letter_8.5x11in" : "iso_a4_210x297mm";
    pg.copies = 1;
    pg.total = 0;
    pg.duplex = j->duplex > 1;
    pg.tumble = j->duplex == 3;
    pwg_back(&pg, j->back, j->pages + 1);

    scr = (uint8_t *)kalloc((size_t)pg.w * 2);
    if (!scr || !ipp_buf_reserve(&j->out, PWG_HEADER_LEN)) {
        if (scr) kfree(scr);
        return SP_OUTOFMEMORY;
    }
    j->out.len += pwg_begin(&e, j->out.data + j->out.len, &pg, j->page, j->w,
                            scr);
    need = pwg_row_bound(pg.w) * 64;
    sh = pg.h / pg.scale;
    while (e.y < sh) {
        if (!ipp_buf_reserve(&j->out, need)) {
            kfree(scr);
            return SP_OUTOFMEMORY;
        }
        j->out.len += pwg_rows(&e, j->out.data + j->out.len,
                               j->out.cap - j->out.len);
    }
    kfree(scr);
    j->pages++;
    page_white(j);
    return 1;
}

static int raster_end_doc(struct prjob *j)
{
    struct vfs_file *f;
    int rc = 1;

    /* A page started and never drawn on is not printed, as for PDF. */
    if (j->in_page) {
        j->in_page = 0;
        if (!page_blank(j)) rc = raster_end_page(j);
    }
    j->in_doc = 0;
    if (rc == 1 && !j->pages) {
        kprintf("prn: nothing was drawn, nothing sent\n");
    } else if (rc == 1 && j->to_file) {
        if (vfs_create(j->file, &f) != 0) {
            rc = SP_ERROR;
        } else {
            if (vfs_write(f, j->out.data, j->out.len) != (int)j->out.len)
                rc = SP_OUTOFDISK;
            vfs_close(f);
        }
        kprintf("prn: %s, %d page%s of PWG Raster, %u bytes%s\n", j->file,
                j->pages, j->pages == 1 ? "" : "s", j->out.len,
                rc == 1 ? "" : " - NOT WRITTEN");
    } else if (rc == 1) {
        kprintf("prn: %d page%s for %s\n", j->pages, j->pages == 1 ? "" : "s",
                j->device);
        struct ipp_opts o;

        o.copies = j->copies;
        o.sides = j->duplex == 2 ? IPP_SIDES_LONG
                : j->duplex == 3 ? IPP_SIDES_SHORT : IPP_SIDES_ONE;
        o.quality = j->quality == -1 || j->quality == -2 ? 3
                  : j->quality == -3 ? 4 : j->quality == -4 ? 5 : 0;
        scopy(o.source, j->source, sizeof o.source);
        if (ipp_submit(j->uri, j->device, j->port, j->docname, &o,
                       &j->out) != 0)
            rc = SP_ERROR;
    }
    ipp_buf_free(&j->out);
    page_give(j);
    return rc;
}

int prdc_start_doc(HDC hdc, const char *name, const char *output)
{
    struct prjob *j = job_of_hdc(hdc);
    char typed[VFS_MAX_PATH];

    if (!j || j->ic) return SP_ERROR;
    if (j->in_doc) {
        kprintf("prn: StartDoc with a document already open\n");
        return SP_ERROR;
    }
    if (j->kind == KIND_IPP) return raster_start(j, name, output);
    if (output && output[0]) {
        scopy(typed, output, sizeof typed);
    } else if (eq_nocase(j->port, PR_PORT)) {
        if (!ask_file(typed, sizeof typed)) {
            kprintf("prn: Print To File cancelled\n");
            return SP_USERABORT;
        }
    } else {
        scopy(typed, j->port, sizeof typed);
    }
    full_name(typed, j->file, sizeof j->file, ".PDF");
    if (!vfs_writable(j->file)) {
        char msg[VFS_MAX_PATH + 48];

        scopy(msg, "Cannot write to ", sizeof msg);
        scopy(msg + slen(msg), j->file, (int)sizeof msg - slen(msg));
        scopy(msg + slen(msg), ".", (int)sizeof msg - slen(msg));
        MessageBox(GetActiveWindow(), msg, PR_DEVICE, MB_OK);
        kprintf("prn: %s is not writable\n", j->file);
        return SP_ERROR;
    }
    j->pdf = pdf_new(j->w, j->h, DPI);
    if (!j->pdf) return SP_OUTOFMEMORY;
    j->in_doc = 1;
    j->in_page = 0;
    j->band = 0;
    j->band_ended = 0;
    kprintf("prn: document \"%s\" to %s\n", name ? name : "", j->file);
    return (int)(j - g_jobs) + 1;
}

static int page_open(struct prjob *j)
{
    if (!j->in_doc || (!j->pdf && !j->page)) return 0;
    if (!j->in_page) {
        if (j->pdf && pdf_page_begin(j->pdf) != 0) return 0;
        j->in_page = 1;
        j->drawn = 0;
        j->band_ended = 0;
    }
    return 1;
}

int prdc_start_page(HDC hdc)
{
    struct prjob *j = job_of_hdc(hdc);

    if (!j || !j->in_doc) return SP_ERROR;
    return page_open(j) ? 1 : SP_ERROR;
}

int prdc_end_page(HDC hdc)
{
    struct prjob *j = job_of_hdc(hdc);

    if (!j || !j->in_doc) return SP_ERROR;
    /*
     * **AN EndPage AFTER NEXTBAND HAS FINISHED THE PAGE IS THAT PAGE'S.**
     * Excel bands inside StartPage and EndPage: the empty band closes
     * the page, and the EndPage behind it was making a blank second one.
     */
    if (!j->in_page && j->band_ended) {
        j->band_ended = 0;
        return 1;
    }
    if (!page_open(j)) return SP_ERROR;          /* an empty page is a page */
    j->in_page = 0;
    if (!j->pdf) return raster_end_page(j);
    return pdf_page_end(j->pdf) == 0 ? 1 : SP_OUTOFMEMORY;
}

int prdc_abort_doc(HDC hdc)
{
    struct prjob *j = job_of_hdc(hdc);

    if (!j || !j->in_doc) return SP_ERROR;
    pdf_free(j->pdf);
    j->pdf = NULL;
    ipp_buf_free(&j->out);
    page_give(j);
    j->in_doc = j->in_page = 0;
    kprintf("prn: document abandoned\n");
    return 1;
}

int prdc_end_doc(HDC hdc)
{
    struct prjob *j = job_of_hdc(hdc);
    struct vfs_file *f;
    uint8_t *data = NULL;
    uint32_t len = 0;
    int pages, rc = 1;

    if (!j || !j->in_doc) return SP_ERROR;
    if (j->kind == KIND_IPP) return raster_end_doc(j);
    /*
     * **A PAGE STARTED AND NEVER DRAWN ON IS NOT PRINTED AT EndDoc.** A
     * driver ejected paper at EndPage, and Word calls StartPage once more
     * after its last page, which here was a second, empty one. A blank
     * page a program ENDS with EndPage still prints.
     */
    if (j->in_page) {
        j->in_page = 0;
        if (j->drawn) pdf_page_end(j->pdf);
        else pdf_page_discard(j->pdf);
    }
    pages = pdf_pages(j->pdf);
    if (pdf_finish(j->pdf, &data, &len) != 0) {
        rc = SP_OUTOFMEMORY;
    } else if (vfs_create(j->file, &f) != 0) {
        rc = SP_ERROR;
    } else {
        if (vfs_write(f, data, len) != (int)len) rc = SP_OUTOFDISK;
        vfs_close(f);
    }
    kprintf("prn: %s, %d page%s, %u bytes%s\n", j->file, pages,
            pages == 1 ? "" : "s", len, rc == 1 ? "" : " - NOT WRITTEN");
    if (data) kfree(data);
    pdf_free(j->pdf);
    j->pdf = NULL;
    j->in_doc = 0;
    return rc;
}

int prdc_set_abort_proc(HDC hdc, DWORD proc)
{
    struct prjob *j = job_of_hdc(hdc);

    if (!j) return SP_ERROR;
    j->abort_proc = proc;          /* never called: nothing here spools */
    return 1;
}

static int esc_supported(int e)
{
    switch (e) {
    case NEWFRAME: case ABORTDOC_ESC: case NEXTBAND: case FLUSHOUTPUT:
    case DRAFTMODE: case QUERYESCSUPPORT: case SETABORTPROC_ESC:
    case STARTDOC_ESC: case ENDDOC_ESC: case GETPHYSPAGESIZE:
    case GETPRINTINGOFFSET: case GETSCALINGFACTOR: case SETCOPYCOUNT:
        return 1;
    }
    return 0;
}

/*
 * **Escape IS HOW A 3.0 PROGRAM PRINTS**, and five of the shipped
 * applications still do: STARTDOC, drawing, NEWFRAME per page, ENDDOC.
 * The structures are Win16's - a POINT and a RECT are pairs and quads of
 * sixteen-bit integers - and the pointers arrive flat.
 */
int prdc_escape(HDC hdc, int esc, int cb, const void *in, void *out)
{
    struct prjob *j = job_of_hdc(hdc);
    int16_t *o = (int16_t *)out;
    static uint8_t told[64];

    (void)cb;
    if (!j) return 0;
    switch (esc) {
    case QUERYESCSUPPORT:
        return in ? esc_supported(*(const int16_t *)in) : 0;
    case STARTDOC_ESC: {
        int r = prdc_start_doc(hdc, (const char *)in, NULL);
        return r > 0 ? 1 : r;
    }
    case NEWFRAME:      return prdc_end_page(hdc);
    case ENDDOC_ESC:    return prdc_end_doc(hdc);
    case ABORTDOC_ESC:  return prdc_abort_doc(hdc);
    case SETABORTPROC_ESC:
        return prdc_set_abort_proc(hdc, in ? *(const DWORD *)in : 0);
    case GETPHYSPAGESIZE:
        if (o) { o[0] = (int16_t)j->w; o[1] = (int16_t)j->h; }
        return 1;
    case GETPRINTINGOFFSET:
    case GETSCALINGFACTOR:
        if (o) { o[0] = 0; o[1] = 0; }
        return 1;
    case SETCOPYCOUNT:
        if (in) {
            int c = *(const int16_t *)in;

            j->copies = c < 1 ? 1 : c > 99 ? 99 : c;
        }
        /* A file holds one copy; the Brother makes up to 99. */
        if (o) o[0] = (int16_t)(j->kind == KIND_IPP ? j->copies : 1);
        return 1;
    case FLUSHOUTPUT:
    case DRAFTMODE:
        return 1;
    case NEXTBAND:
        /* Not a banding device, so one band: the page, then an empty
           rectangle, which is the end of it. */
        if (!o) return SP_ERROR;
        if (!j->band) {
            o[0] = 0; o[1] = 0; o[2] = (int16_t)j->w; o[3] = (int16_t)j->h;
            j->band = 1;
            page_open(j);
        } else {
            o[0] = o[1] = o[2] = o[3] = 0;
            j->band = 0;
            prdc_end_page(hdc);
            j->band_ended = 1;
        }
        return 1;
    }
    if (esc >= 0 && esc < (int)sizeof told * 8 &&
        !(told[esc / 8] & (1 << (esc % 8)))) {
        told[esc / 8] |= (uint8_t)(1 << (esc % 8));
        kprintf("prn: Escape(%d) is not one this printer has\n", esc);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Drawing                                                             */
/* ------------------------------------------------------------------ */

static int X(const struct dc *d, int x) { return dc_dev_x(d, x); }
static int Y(const struct dc *d, int y) { return dc_dev_y(d, y); }

static void order(int *a, int *b)
{
    if (*a > *b) { int t = *a; *a = *b; *b = t; }
}

/* A logical length along x in device pixels, never negative. */
static int len_x(const struct dc *d, int v)
{
    int n = X(d, v) - X(d, 0);
    return n < 0 ? -n : n;
}

static void told_once(const char *what)
{
    static const char *seen[16];
    int i;

    for (i = 0; i < 16 && seen[i]; i++) if (seen[i] == what) return;
    if (i < 16) seen[i] = what;
    kprintf("prn: %s - approximated on the page\n", what);
}

/*
 * The page, opened if this is its first mark, and the clip the DC has:
 * its own rectangle and an application's region, as a PDF clip path.
 * NULL is "draw nothing": an information context, or a call outside a
 * document, which a printer of the era discarded too.
 */
static struct pdf *begin(struct dc *d)
{
    struct prjob *j = job_of(d);
    RECT c;
    int i;

    if (!j || j->ic || !page_open(j)) return NULL;
    j->drawn = 1;
    pdf_save(j->pdf);
    c = d->clip;
    if (d->has_cliprgn) {
        int any = 0;

        for (i = 0; i < d->cliprgn.count; i++) {
            RECT r = d->cliprgn.rects[i];

            if (r.left < c.left) r.left = c.left;
            if (r.top < c.top) r.top = c.top;
            if (r.right > c.right) r.right = c.right;
            if (r.bottom > c.bottom) r.bottom = c.bottom;
            if (r.right <= r.left || r.bottom <= r.top) continue;
            pdf_rect(j->pdf, r.left, r.top, r.right - r.left, r.bottom - r.top);
            any = 1;
        }
        if (!any) pdf_rect(j->pdf, 0, 0, 0, 0);
        pdf_clip(j->pdf, 0);
    } else if (c.left > 0 || c.top > 0 || c.right < j->w || c.bottom < j->h) {
        pdf_rect(j->pdf, c.left, c.top, c.right - c.left, c.bottom - c.top);
        pdf_clip(j->pdf, 0);
    }
    return j->pdf;
}

static void end(struct pdf *p) { pdf_restore(p); }

/* The colour a raster operation leaves a pen or a fill: COPYPEN's own,
   or black or white for the two that ignore it; -1 for NOP. */
static long rop2_color(const struct dc *d, COLORREF c)
{
    switch (d->rop2) {
    case R2_BLACK: return RGB(0, 0, 0);
    case R2_WHITE: return RGB(255, 255, 255);
    case R2_NOP:   return -1;
    case R2_COPYPEN: return (long)c;
    default:
        told_once("a pen raster operation that reads the page");
        return (long)c;
    }
}

/*
 * The pen, set up for a stroke: 0 when there is nothing to draw. A styled
 * pen is styled only one pixel wide, as GDI drew it, and its dashes are
 * the screen's own lengths scaled to the page, so a dotted line prints
 * as dotted rather than as a grey haze of 300 dpi dots.
 */
static int pen_set(struct pdf *p, struct dc *d, int *inside)
{
    struct gdi_obj *pen = obj_get(d->pen, OBJ_PEN);
    int w, s = DPI / 96;
    long c;

    if (inside) *inside = 0;
    if (!pen || pen->u.pen.style == PS_NULL) return 0;
    c = rop2_color(d, pen->u.pen.color);
    if (c < 0) return 0;
    w = len_x(d, pen->u.pen.width);
    if (w < 1) w = 1;
    pdf_stroke_color(p, (COLORREF)c);
    pdf_line_width(p, w);
    if (w == 1) {
        static const int dash[] = { 18, 6 }, dot[] = { 3, 3 },
                         dashdot[] = { 9, 6, 3, 6 },
                         dashdotdot[] = { 9, 3, 3, 3, 3, 3 };
        const int *pat = NULL;
        int n = 0, k, sc[6];

        switch (pen->u.pen.style) {
        case PS_DASH:       pat = dash;       n = 2; break;
        case PS_DOT:        pat = dot;        n = 2; break;
        case PS_DASHDOT:    pat = dashdot;    n = 4; break;
        case PS_DASHDOTDOT: pat = dashdotdot; n = 6; break;
        }
        if (n) {
            for (k = 0; k < n; k++) sc[k] = pat[k] * s;
            pdf_dash(p, sc, n);
        }
    }
    if (inside && pen->u.pen.style == PS_INSIDEFRAME) *inside = w;
    return 1;
}

/* A shape, in device pixels, which is what a brush fills and a pen
   follows: the path is emitted once for the fill and again for the
   stroke, because PDF consumes a path when it paints it. */
struct shape {
    int kind;
    int l, t, r, b, rx, ry;
    const POINT *pts;          /* device points, for a polygon */
    int n;
    const struct region *rg;   /* logical rectangles, for a region */
    const struct dc *d;
    int evenodd;
};

#define SH_RECT    1
#define SH_ELLIPSE 2
#define SH_RRECT   3
#define SH_POLY    4
#define SH_REGION  5

static void emit(struct pdf *p, const struct shape *s, int inset)
{
    int l = s->l + inset, t = s->t + inset, r = s->r - inset, b = s->b - inset;
    int i;

    switch (s->kind) {
    case SH_RECT:
        pdf_rect(p, l, t, r - l, b - t);
        break;
    case SH_ELLIPSE:
        pdf_ellipse(p, l, t, r, b);
        break;
    case SH_RRECT: {
        int rx = s->rx, ry = s->ry, kx, ky;

        if (rx > (r - l) / 2) rx = (r - l) / 2;
        if (ry > (b - t) / 2) ry = (b - t) / 2;
        kx = rx * 5523 / 10000;
        ky = ry * 5523 / 10000;
        pdf_move(p, l + rx, t);
        pdf_line(p, r - rx, t);
        pdf_curve(p, r - rx + kx, t, r, t + ry - ky, r, t + ry);
        pdf_line(p, r, b - ry);
        pdf_curve(p, r, b - ry + ky, r - rx + kx, b, r - rx, b);
        pdf_line(p, l + rx, b);
        pdf_curve(p, l + rx - kx, b, l, b - ry + ky, l, b - ry);
        pdf_line(p, l, t + ry);
        pdf_curve(p, l, t + ry - ky, l + rx - kx, t, l + rx, t);
        pdf_close(p);
        break;
    }
    case SH_POLY:
        pdf_move(p, s->pts[0].x, s->pts[0].y);
        for (i = 1; i < s->n; i++) pdf_line(p, s->pts[i].x, s->pts[i].y);
        pdf_close(p);
        break;
    case SH_REGION:
        for (i = 0; i < s->rg->count; i++) {
            const RECT *q = &s->rg->rects[i];
            int ql = X(s->d, q->left), qr = X(s->d, q->right);
            int qt = Y(s->d, q->top), qb = Y(s->d, q->bottom);

            order(&ql, &qr);
            order(&qt, &qb);
            pdf_rect(p, ql, qt, qr - ql, qb - qt);
        }
        break;
    }
}

static void bbox(const struct shape *s, int *l, int *t, int *r, int *b)
{
    int i;

    if (s->kind == SH_POLY) {
        *l = *r = s->pts[0].x;
        *t = *b = s->pts[0].y;
        for (i = 1; i < s->n; i++) {
            if (s->pts[i].x < *l) *l = s->pts[i].x;
            if (s->pts[i].x > *r) *r = s->pts[i].x;
            if (s->pts[i].y < *t) *t = s->pts[i].y;
            if (s->pts[i].y > *b) *b = s->pts[i].y;
        }
    } else if (s->kind == SH_REGION) {
        *l = X(s->d, s->rg->box.left);   *r = X(s->d, s->rg->box.right);
        *t = Y(s->d, s->rg->box.top);    *b = Y(s->d, s->rg->box.bottom);
        order(l, r);
        order(t, b);
    } else {
        *l = s->l; *t = s->t; *r = s->r; *b = s->b;
    }
}

/* What an 8x8 pattern brush looks like from a distance: its average. */
static COLORREF pattern_average(struct gdi_obj *brush)
{
    struct gdi_obj *bm = obj_get(brush->u.brush.pattern, OBJ_BITMAP);
    uint32_t r = 0, g = 0, b = 0, n = 0;
    int x, y;

    if (!bm || !bm->u.bitmap.surf.bits) return brush->u.brush.color;
    for (y = 0; y < 8 && y < bm->u.bitmap.surf.h; y++)
        for (x = 0; x < 8 && x < bm->u.bitmap.surf.w; x++) {
            uint32_t v = bm->u.bitmap.surf.bits[y * bm->u.bitmap.surf.pitch + x];

            r += (v >> 16) & 255; g += (v >> 8) & 255; b += v & 255; n++;
        }
    if (!n) return brush->u.brush.color;
    return RGB(r / n, g / n, b / n);
}

/*
 * A brush over a shape. Solid is a fill; a hatch is the shape as a clip
 * with lines across it on the brush origin's grid, spaced as the screen
 * spaces them; a pattern brush is its average, which is said once.
 */
static void brush_fill(struct pdf *p, struct dc *d, struct gdi_obj *brush,
                       const struct shape *s)
{
    int how = PDF_FILL | (s->evenodd ? PDF_EVENODD : 0);
    long c;

    if (!brush || brush->u.brush.style == BS_NULL) return;
    if (brush->u.brush.style == BS_HATCHED) {
        int l, t, r, b, sp = 8 * DPI / 96, k, h = brush->u.brush.hatch;

        if (d->bk_mode == OPAQUE) {
            pdf_fill_color(p, d->bk_color);
            emit(p, s, 0);
            pdf_paint(p, how);
        }
        bbox(s, &l, &t, &r, &b);
        pdf_save(p);
        emit(p, s, 0);
        pdf_clip(p, s->evenodd);
        pdf_stroke_color(p, brush->u.brush.color);
        pdf_line_width(p, DPI / 150 > 0 ? DPI / 150 : 1);
        if (h == HS_HORIZONTAL || h == HS_CROSS)
            for (k = t - t % sp; k <= b; k += sp) { pdf_move(p, l, k); pdf_line(p, r, k); }
        if (h == HS_VERTICAL || h == HS_CROSS)
            for (k = l - l % sp; k <= r; k += sp) { pdf_move(p, k, t); pdf_line(p, k, b); }
        if (h == HS_FDIAGONAL || h == HS_DIAGCROSS)        /* rising, / */
            for (k = l + t - (l + t) % sp - (b - t); k <= r + b; k += sp) {
                pdf_move(p, k - t, t); pdf_line(p, k - b, b);
            }
        if (h == HS_BDIAGONAL || h == HS_DIAGCROSS)        /* falling, \ */
            for (k = l - t - (l - t) % sp - (b - t); k <= r + b; k += sp) {
                pdf_move(p, k + t, t); pdf_line(p, k + b, b);
            }
        pdf_paint(p, PDF_STROKE);
        pdf_restore(p);
        return;
    }
    if (brush->u.brush.style == BS_PATTERN) {
        told_once("a pattern brush, printed as its average colour");
        c = (long)pattern_average(brush);
    } else {
        c = (long)brush->u.brush.color;
    }
    c = rop2_color(d, (COLORREF)c);
    if (c < 0) return;
    pdf_fill_color(p, (COLORREF)c);
    emit(p, s, 0);
    pdf_paint(p, how);
}

static void paint(struct dc *d, struct shape *s, int fill, int stroke)
{
    struct pdf *p = begin(d);
    int inside;

    if (!p) return;
    s->d = d;
    if (fill) brush_fill(p, d, obj_get(d->brush, OBJ_BRUSH), s);
    if (stroke && pen_set(p, d, &inside)) {
        emit(p, s, inside / 2);
        pdf_paint(p, PDF_STROKE);
    }
    end(p);
}

/* A logical box in device pixels, right and bottom exclusive as GDI's. */
static void box(const struct dc *d, struct shape *s, int l, int t, int r, int b)
{
    s->l = X(d, l); s->r = X(d, r);
    s->t = Y(d, t); s->b = Y(d, b);
    order(&s->l, &s->r);
    order(&s->t, &s->b);
}

void prdc_line(struct dc *d, int x1, int y1, int x2, int y2)
{
    struct pdf *p = begin(d);

    if (!p) return;
    if (pen_set(p, d, NULL)) {
        pdf_move(p, X(d, x1), Y(d, y1));
        pdf_line(p, X(d, x2), Y(d, y2));
        pdf_paint(p, PDF_STROKE);
    }
    end(p);
}

void prdc_rect(struct dc *d, int l, int t, int r, int b)
{
    struct shape s = { 0 };

    s.kind = SH_RECT;
    box(d, &s, l, t, r, b);
    paint(d, &s, 1, 1);
}

void prdc_ellipse(struct dc *d, int l, int t, int r, int b)
{
    struct shape s = { 0 };

    s.kind = SH_ELLIPSE;
    box(d, &s, l, t, r, b);
    paint(d, &s, 1, 1);
}

void prdc_round_rect(struct dc *d, int l, int t, int r, int b, int ew, int eh)
{
    struct shape s = { 0 };

    s.kind = SH_RRECT;
    box(d, &s, l, t, r, b);
    s.rx = len_x(d, ew) / 2;
    s.ry = (Y(d, eh) - Y(d, 0)) / 2;
    if (s.ry < 0) s.ry = -s.ry;
    paint(d, &s, 1, 1);
}

static POINT *dev_points(const struct dc *d, const POINT *pts, int n)
{
    POINT *q = kalloc(sizeof *q * (uint32_t)n);
    int i;

    if (!q) return NULL;
    for (i = 0; i < n; i++) {
        q[i].x = (int16_t)X(d, pts[i].x);
        q[i].y = (int16_t)Y(d, pts[i].y);
    }
    return q;
}

void prdc_polygon(struct dc *d, const POINT *pts, int n)
{
    struct shape s = { 0 };
    POINT *q;

    if (n < 2 || !(q = dev_points(d, pts, n))) return;
    s.kind = SH_POLY;
    s.pts = q;
    s.n = n;
    s.evenodd = d->poly_fill == ALTERNATE;
    paint(d, &s, 1, 1);
    kfree(q);
}

void prdc_polyline(struct dc *d, const POINT *pts, int n)
{
    struct pdf *p;
    int i;

    if (n < 2 || !(p = begin(d))) return;
    if (pen_set(p, d, NULL)) {
        pdf_move(p, X(d, pts[0].x), Y(d, pts[0].y));
        for (i = 1; i < n; i++) pdf_line(p, X(d, pts[i].x), Y(d, pts[i].y));
        pdf_paint(p, PDF_STROKE);
    }
    end(p);
}

void prdc_fill_rect(struct dc *d, const RECT *rc, HBRUSH hbr)
{
    struct shape s = { 0 };
    struct pdf *p;

    if (!rc || !(p = begin(d))) return;
    s.kind = SH_RECT;
    s.d = d;
    box(d, &s, rc->left, rc->top, rc->right, rc->bottom);
    brush_fill(p, d, obj_get(hbr, OBJ_BRUSH), &s);
    end(p);
}

/* One logical unit wide, in the brush's colour, as FrameRect drew it. */
void prdc_frame_rect(struct dc *d, const RECT *rc, HBRUSH hbr)
{
    struct gdi_obj *brush = obj_get(hbr, OBJ_BRUSH);
    struct shape s = { 0 };
    struct pdf *p;
    int w;

    if (!rc || !brush || brush->u.brush.style == BS_NULL || !(p = begin(d)))
        return;
    box(d, &s, rc->left, rc->top, rc->right, rc->bottom);
    w = len_x(d, 1);
    if (w < 1) w = 1;
    pdf_fill_color(p, brush->u.brush.color);
    pdf_rect(p, s.l, s.t, s.r - s.l, s.b - s.t);
    pdf_rect(p, s.l + w, s.t + w, s.r - s.l - 2 * w, s.b - s.t - 2 * w);
    pdf_paint(p, PDF_FILL | PDF_EVENODD);
    end(p);
}

void prdc_fill_rgn(struct dc *d, const struct region *rg,
                   struct gdi_obj *brush)
{
    struct shape s = { 0 };
    struct pdf *p;

    if (!rg || !rg->count || !(p = begin(d))) return;
    s.kind = SH_REGION;
    s.rg = rg;
    s.d = d;
    brush_fill(p, d, brush, &s);
    end(p);
}

void prdc_pixel(struct dc *d, int x, int y, COLORREF c)
{
    struct pdf *p = begin(d);

    if (!p) return;
    pdf_fill_color(p, c);
    pdf_rect(p, X(d, x), Y(d, y), 1, 1);
    pdf_paint(p, PDF_FILL);
    end(p);
}

void prdc_text(struct dc *d, const struct tfont *t, int pen, int base,
               int top, int h, const char *s, int n, const int *adv)
{
    struct pdf *p;
    int i, w = 0;

    if (n <= 0) return;
    if (t->sys) { told_once("text in the system font"); return; }
    if (!(p = begin(d))) return;
    for (i = 0; i < n; i++) w += adv[i];
    if (d->bk_mode == OPAQUE) {
        pdf_fill_color(p, d->bk_color);
        pdf_rect(p, pen, top, w, h);
        pdf_paint(p, PDF_FILL);
    }
    pdf_fill_color(p, d->text_color);
    pdf_text(p, t, pen, base, (const uint8_t *)s, n, adv);
    if (t->underline || t->strike) {
        int uy, uh, sy, sh;

        tfont_lines(t, &uy, &uh, &sy, &sh);
        if (t->underline) pdf_rect(p, pen, base - uy, w, uh);
        if (t->strike)    pdf_rect(p, pen, base - sy - sh / 2, w, sh);
        pdf_paint(p, PDF_FILL);
    }
    end(p);
}

/*
 * PatBlt on paper: the brush, black or white over the box. A raster
 * operation that reads the page - DSTINVERT, PATINVERT - has nothing to
 * read on a page that is a description, and draws nothing.
 */
int prdc_patblt(struct dc *d, int x, int y, int w, int h, DWORD rop)
{
    uint8_t t = (uint8_t)(rop >> 16);
    struct shape s = { 0 };
    struct pdf *p;

    if (t == 0xAA) return 1;                       /* D: nothing */
    if (t != 0xF0 && t != 0x00 && t != 0xFF && t != 0x0F) {
        told_once("a PatBlt that reads the page");
        return 1;
    }
    if (!(p = begin(d))) return 1;
    s.kind = SH_RECT;
    s.d = d;
    box(d, &s, x, y, x + w, y + h);
    if (t == 0xF0) {
        brush_fill(p, d, obj_get(d->brush, OBJ_BRUSH), &s);
    } else {
        pdf_fill_color(p, t == 0xFF ? RGB(255, 255, 255) : RGB(0, 0, 0));
        emit(p, &s, 0);
        pdf_paint(p, PDF_FILL);
    }
    end(p);
    return 1;
}

/*
 * A bitmap onto the page, as a picture. SRCCOPY is the picture; NOTSRC
 * the picture inverted. The two halves of the era's transparent blit -
 * AND a mask, then OR or XOR the image - become a picture with the
 * colour that would have left the page alone keyed out, which is what
 * the pair was for.
 */
int prdc_blt(struct dc *d, int x, int y, int w, int h, struct dc *s,
             int sx, int sy, int sw, int sh, DWORD rop)
{
    uint8_t t = (uint8_t)(rop >> 16);
    int fx = 0, fy = 0, dl, dt, dr, db, i, row;
    long key = -1;
    uint8_t *rgb;
    struct pdf *p;

    if (!s || !s->surf.bits) return 0;
    if (w < 0) { x += w; w = -w; fx ^= 1; }
    if (h < 0) { y += h; h = -h; fy ^= 1; }
    if (sw < 0) { sx += sw; sw = -sw; fx ^= 1; }
    if (sh < 0) { sy += sh; sh = -sh; fy ^= 1; }
    if (!w || !h || !sw || !sh) return 1;

    switch (t) {
    case 0xCC: case 0x33: case 0xC0: break;        /* SRCCOPY, NOTSRC, MERGECOPY */
    case 0x88: key = 0xFFFFFF; break;              /* SRCAND */
    case 0xEE: case 0x66: key = 0; break;          /* SRCPAINT, SRCINVERT */
    default:
        told_once("a blit raster operation that reads the page");
        break;
    }

    rgb = kalloc((uint32_t)sw * (uint32_t)sh * 3);
    if (!rgb) return 0;
    blt_src_rgb(d, s, sx, sy, sw, sh, rgb);
    if (t == 0x33)
        for (i = 0; i < sw * sh * 3; i++) rgb[i] = (uint8_t)~rgb[i];
    if (fx)
        for (row = 0; row < sh; row++)
            for (i = 0; i < sw / 2; i++) {
                uint8_t *a = rgb + (row * sw + i) * 3;
                uint8_t *b = rgb + (row * sw + sw - 1 - i) * 3;
                int k;

                for (k = 0; k < 3; k++) { uint8_t c = a[k]; a[k] = b[k]; b[k] = c; }
            }
    if (fy)
        for (row = 0; row < sh / 2; row++)
            for (i = 0; i < sw * 3; i++) {
                uint8_t *a = rgb + row * sw * 3 + i;
                uint8_t *b = rgb + (sh - 1 - row) * sw * 3 + i;
                uint8_t c = *a; *a = *b; *b = c;
            }

    dl = X(d, x); dr = X(d, x + w);
    dt = Y(d, y); db = Y(d, y + h);
    order(&dl, &dr);
    order(&dt, &db);
    if ((p = begin(d)) != NULL) {
        pdf_image(p, sw, sh, rgb, dl, dt, dr - dl, db - dt, key);
        end(p);
    }
    kfree(rgb);
    return 1;
}

/* ------------------------------------------------------------------ */

/*
 * A page through GDI's own entry points into a PDF on the test volume,
 * read back: it says the document lifecycle ran and a file came out.
 * What the page LOOKS like is a rendering question, answered on the
 * host by poppler against C:\PRTEST.PDF - which is why the file is left
 * there, on a volume this project built, rather than removed.
 */
/*
 * A PWG Raster file's pages, decoded only far enough to count ink: the
 * dark pixels of each page, its width, and the first row with any - which
 * is what says which way up the page went, the ink being the same either
 * way. The host's pwgcheck holds the
 * encoder to CUPS's own decoder; this holds the whole road - GDI drawing
 * on a printer's page, the page encoded, the document written - to
 * arithmetic, on every self-test boot.
 */
static int pwg_ink(const uint8_t *f, uint32_t n, uint32_t *ink, int *width,
                   int *top, int max)
{
    uint32_t at = 4;
    int pages = 0;

    if (n < 4 || f[0] != 'R' || f[1] != 'a' || f[2] != 'S' || f[3] != '2')
        return -1;
    while (at + PWG_HEADER_LEN <= n && pages < max) {
        const uint8_t *h = f + at;
        uint32_t w = (uint32_t)h[372] << 24 | h[373] << 16 | h[374] << 8 | h[375];
        uint32_t ht = (uint32_t)h[376] << 24 | h[377] << 16 | h[378] << 8 | h[379];
        uint32_t y = 0;

        width[pages] = (int)w;
        ink[pages] = 0;
        top[pages] = -1;
        at += PWG_HEADER_LEN;
        while (y < ht) {
            uint32_t rep, x = 0, dark = 0;

            if (at >= n) return -1;
            rep = (uint32_t)f[at++] + 1;
            while (x < w) {
                uint32_t c;

                if (at >= n) return -1;
                c = f[at++];
                if (c == 0x80) break;
                if (c < 0x80) {
                    if (at >= n) return -1;
                    if (f[at] < 128) dark += c + 1;
                    at++;
                    x += c + 1;
                } else {
                    uint32_t k, lit = 257 - c;

                    if (at + lit > n) return -1;
                    for (k = 0; k < lit; k++) if (f[at + k] < 128) dark++;
                    at += lit;
                    x += lit;
                }
            }
            if (dark && top[pages] < 0) top[pages] = (int)y;
            ink[pages] += dark * rep;
            y += rep;
        }
        pages++;
    }
    return pages;
}

/* A DEVMODE saying A4 and an orientation, so that what WIN.INI last saved
   for whichever IPP printer the disk names cannot turn the page. */
static void test_devmode(uint8_t *dm, int landscape)
{
    int i;

    for (i = 0; i < 68; i++) dm[i] = 0;
    dm[40] = 0x03;                          /* dmFields: orientation, paper */
    dm[44] = (uint8_t)(landscape ? 2 : 1);
    dm[46] = DMPAPER_A4;
}

static int read_back(uint8_t *buf, int max)
{
    struct vfs_file *f;
    int got = 0;

    if (vfs_open("C:\\PRTEST.PWG", &f) == 0) {
        got = vfs_read(f, buf, max);
        vfs_close(f);
    }
    return got;
}

static void raster_selftest(int *pass, int *total)
{
    static uint8_t buf[256 * 1024];
    uint8_t dm[68];
    LOGFONT16 lf;
    HFONT font, oldf;
    HDC hdc;
    uint32_t ink[4];
    int width[4], top[4], dpi = 0, s, got, pages, i;

    (*total)++;
    test_devmode(dm, 0);
    hdc = prdc_create(IPP_DRIVER, NULL, "IPP1:", dm, 0);
    *pass += hdc != 0;
    if (!hdc) return;
    prdc_devcaps(dc_get(hdc), LOGPIXELSX, &dpi);
    s = dpi ? 600 / dpi : 1;

    (*total)++;
    *pass += prdc_start_doc(hdc, "raster self-test", "C:\\PRTEST.PWG") > 0;
    prdc_start_page(hdc);
    SelectObject(hdc, GetStockObject(BLACK_BRUSH));
    Rectangle(hdc, 100, 100, 200, 150);                 /* 100 x 50 */
    prdc_end_page(hdc);
    prdc_start_page(hdc);
    for (i = 0; i < (int)sizeof lf; i++) ((uint8_t *)&lf)[i] = 0;
    lf.lfHeight = (int16_t)-dpi;                        /* 72 points */
    scopy(lf.lfFaceName, "Arial", sizeof lf.lfFaceName);
    font = gdi_create_font(&lf);
    oldf = SelectObject(hdc, font);
    TextOut(hdc, 200, 200, "W", 1);
    SelectObject(hdc, oldf);
    DeleteObject(font);
    (*total)++;
    *pass += prdc_end_doc(hdc) == 1;
    DeleteDC(hdc);

    got = read_back(buf, sizeof buf);
    pages = got > 0 ? pwg_ink(buf, (uint32_t)got, ink, width, top, 4) : -1;
    (*total)++;
    *pass += pages == 2 && width[0] == 4960;
    (*total)++;
    *pass += pages == 2 && ink[0] == (uint32_t)(100 * 50 * s * s) &&
             top[0] == 100 * s;
    /* A glyph past a bitmap's 256 pixels, swept straight to the page. */
    (*total)++;
    *pass += pages == 2 && ink[1] > (uint32_t)(4000 * s * s);
    kprintf("prn: raster at %d dpi sent at 600, %d bytes, %d pages, ink %u "
            "and %u, first ink at row %d\n", dpi, got, pages,
            pages > 0 ? ink[0] : 0, pages > 1 ? ink[1] : 0,
            pages > 0 ? top[0] : -1);

    /*
     * The same rectangle on a LANDSCAPE page, which is sent turned: its
     * left edge, 100 pixels in, becomes rows counted up from the bottom
     * of a 7016-row sheet. The ink is the same either way; the row is
     * not.
     */
    test_devmode(dm, 1);
    hdc = prdc_create(IPP_DRIVER, NULL, "IPP1:", dm, 0);
    if (!hdc) return;
    prdc_start_doc(hdc, "raster self-test, landscape", "C:\\PRTEST.PWG");
    prdc_start_page(hdc);
    SelectObject(hdc, GetStockObject(BLACK_BRUSH));
    Rectangle(hdc, 100, 100, 200, 150);
    prdc_end_page(hdc);
    prdc_end_doc(hdc);
    DeleteDC(hdc);
    got = read_back(buf, sizeof buf);
    pages = got > 0 ? pwg_ink(buf, (uint32_t)got, ink, width, top, 4) : -1;
    (*total)++;
    *pass += pages == 1 && width[0] == 4960 &&
             ink[0] == (uint32_t)(100 * 50 * s * s) &&
             top[0] == 7016 - 200 * s;
    kprintf("prn: landscape turned, first ink at row %d of 7016\n",
            pages > 0 ? top[0] : -1);
}

void prdc_selftest(void)
{
    HDC hdc, mem;
    HBITMAP bm;
    HFONT font, oldf;
    HBRUSH hatch, oldb;
    HPEN dash, oldp;
    LOGFONT16 lf;
    struct vfs_file *f;
    uint8_t head[8];
    POINT tri[3];
    RECT r;
    int pass = 0, total = 0, i, got;
    static const char *const words[] = {
        "The quick brown fox jumps over the lazy dog.",
        "PDF Printer test page - Liberation Sans, 12 point.",
    };

    if (!vfs_writable("C:\\")) {
        kprintf("prn: selftest skipped, C: is not a volume this project built\n");
        return;
    }
    total++;
    hdc = prdc_create(PR_DRIVER, PR_DEVICE, PR_PORT, NULL, 0);
    pass += hdc != 0;
    if (!hdc) goto report;

    total++;
    {
        int dpi = 0;

        pass += prdc_devcaps(dc_get(hdc), LOGPIXELSX, &dpi) && dpi == DPI;
    }
    total++; pass += prdc_start_doc(hdc, "self-test", "C:\\PRTEST.PDF") > 0;
    total++; pass += prdc_start_page(hdc) == 1;

    for (i = 0; i < (int)sizeof lf; i++) ((uint8_t *)&lf)[i] = 0;
    lf.lfHeight = (int16_t)-(12 * DPI / 72);
    scopy(lf.lfFaceName, "Arial", sizeof lf.lfFaceName);
    font = gdi_create_font(&lf);
    oldf = SelectObject(hdc, font);
    SetBkMode(hdc, TRANSPARENT);
    for (i = 0; i < 2; i++)
        TextOut(hdc, 300, 300 + i * 70, words[i], slen(words[i]));

    hatch = CreateHatchBrush(HS_DIAGCROSS, RGB(0, 0, 128));
    oldb = SelectObject(hdc, hatch);
    Rectangle(hdc, 300, 500, 900, 800);
    SelectObject(hdc, GetStockObject(LTGRAY_BRUSH));
    Ellipse(hdc, 1000, 500, 1600, 800);
    tri[0].x = 1700; tri[0].y = 800;
    tri[1].x = 2000; tri[1].y = 500;
    tri[2].x = 2300; tri[2].y = 800;
    Polygon(hdc, tri, 3);
    dash = CreatePen(PS_DASH, 1, RGB(128, 0, 0));
    oldp = SelectObject(hdc, dash);
    MoveTo(hdc, 300, 900);
    LineTo(hdc, 2300, 900);
    SelectObject(hdc, oldp);

    mem = CreateCompatibleDC(0);
    bm = CreateCompatibleBitmap(0, 4, 4);
    if (mem && bm) {
        SelectObject(mem, bm);
        r.left = 0; r.top = 0; r.right = 2; r.bottom = 2;
        FillRect(mem, &r, GetStockObject(BLACK_BRUSH));
        r.left = 2; r.top = 2; r.right = 4; r.bottom = 4;
        FillRect(mem, &r, GetStockObject(BLACK_BRUSH));
        r.left = 2; r.top = 0; r.right = 4; r.bottom = 2;
        FillRect(mem, &r, GetStockObject(WHITE_BRUSH));
        r.left = 0; r.top = 2; r.right = 2; r.bottom = 4;
        FillRect(mem, &r, GetStockObject(WHITE_BRUSH));
        total++;
        pass += StretchBlt(hdc, 300, 1000, 400, 400, mem, 0, 0, 4, 4, SRCCOPY) != 0;
    }
    if (mem) DeleteDC(mem);
    if (bm) DeleteObject(bm);

    SelectObject(hdc, oldb);
    SelectObject(hdc, oldf);
    DeleteObject(hatch);
    DeleteObject(dash);
    DeleteObject(font);

    total++; pass += prdc_end_page(hdc) == 1;
    total++; pass += prdc_end_doc(hdc) == 1;
    DeleteDC(hdc);

    total++;
    got = 0;
    if (vfs_open("C:\\PRTEST.PDF", &f) == 0) {
        got = vfs_read(f, head, sizeof head);
        vfs_close(f);
    }
    pass += got == 8 && head[0] == '%' && head[1] == 'P' && head[4] == '-';

    raster_selftest(&pass, &total);

report:
    kprintf("prn: selftest %s, %d of %d\n", pass == total ? "OK" : "WRONG",
            pass, total);
}
