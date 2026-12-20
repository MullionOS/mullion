/*
 * PRINTING'S DIALOGS, AND THE PDF PRINTER'S DRIVER - milestone 19.2.
 *
 * **PrintDlg** is COMMDLG's Print and Print Setup, laid out from
 * COMMDLG.DLL's own two templates at 3.1's pixel size, as the Font
 * dialog is: "Print" 225 by 130 dialog units, twenty controls, and
 * "Print Setup" 287 by 122, eighteen. PD_RETURNDEFAULT shows nothing and
 * answers the default printer, which is how Notepad prints.
 *
 * **PDF.DRV** is the four entry points a 3.1 program asks a printer
 * driver for by name after loading it from WIN.INI's driver field -
 * DeviceMode, ExtDeviceMode, DeviceCapabilities, AdvancedSetUpDialog, at
 * the ordinals PSCRIPT.DRV exports them by. Being the driver rather than
 * shipping one is 16.19's answer for LoadLibrary and the MCI section's
 * for MCIWAVE.DRV, a third time.
 *
 * **THE PRINTERS ARE WIN.INI'S [devices]**, since 19.3 brought a second
 * one: Print Setup's Default Printer is [windows] device= and its
 * Specific Printer list is every line this kernel has a driver for, and
 * the choice travels back to the program in DEVNAMES the way 3.1's did,
 * so its next CreateDC names the printer the user picked.
 *
 * What the templates have that this does not:
 *
 * - The Orientation group's picture, a portrait or landscape page
 *   (SS_ICON 1084), is driver artwork nobody has drawn; the slot is
 *   empty, as Exit Windows' icon is.
 * - Options... and Help are greyed: the PDF printer has no options
 *   dialog of its own, and there is no help file for this one.
 * - A program's own hook and template (PD_ENABLE...) are honoured since
 *   Win32s stage 5; ENABLE...TEMPLATEHANDLE, a template in memory the
 *   program loaded itself, is not.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#include "prdlg.h"
#include "prdc.h"
#include "user.h"
#include "dialog.h"
#include "control.h"
#include "commdlg.h"
#include "win16.h"
#include "win16kernel.h"
#include "win16seg.h"
#include "serial.h"
#include "ipp.h"
#include "profile.h"
#include "mdns.h"
#include "timer.h"

#define DU(v)  ((v) * 2)

/* PRINTDLG.Flags */
#define PD_SELECTION        0x00000001ul
#define PD_PAGENUMS         0x00000002ul
#define PD_NOSELECTION      0x00000004ul
#define PD_NOPAGENUMS       0x00000008ul
#define PD_COLLATE          0x00000010ul
#define PD_PRINTTOFILE      0x00000020ul
#define PD_PRINTSETUP       0x00000040ul
#define PD_RETURNDC         0x00000100ul
#define PD_RETURNIC         0x00000200ul
#define PD_RETURNDEFAULT    0x00000400ul
#define PD_SHOWHELP         0x00000800ul
#define PD_HOOKS_TEMPLATES  0x0003F000ul
#define PD_ENABLEPRINTHOOK  0x00001000ul
#define PD_ENABLESETUPHOOK  0x00002000ul
#define PD_ENABLEPRINTTEMPLATE 0x00004000ul
#define PD_ENABLESETUPTEMPLATE 0x00008000ul
#define PD_USEDEVMODECOPIES 0x00040000ul
#define PD_DISABLEPRINTTOFILE 0x00080000ul
#define PD_HIDEPRINTTOFILE  0x00100000ul

/* The controls, by the templates' own ids. */
#define ID_PRINTER     1088
#define ID_RANGE       1072
#define ID_ALL         1056
#define ID_SELECTION   1057
#define ID_PAGES       1058
#define ID_FROM_LBL    1089
#define ID_FROM        1152
#define ID_TO_LBL      1090
#define ID_TO          1153
#define ID_QUAL_LBL    1091
#define ID_QUALITY     1136
#define ID_COPIES_LBL  1092
#define ID_COPIES      1154
#define ID_TOFILE      1040
#define ID_COLLATE     1041
#define ID_SETUP       1024
#define ID_HELP        1038
#define ID_PRINTER_LBL 1093

#define ID_PGROUP      1074
#define ID_DEFAULT     1058
#define ID_SPECIFIC    1059
#define ID_PRINTERS    1136
#define ID_ORIENT      1072
#define ID_ORIENT_PIC  1084
#define ID_PORTRAIT    1056
#define ID_LANDSCAPE   1057
#define ID_PAPER       1073
#define ID_SIZE_LBL    1089
#define ID_SIZE        1137
#define ID_SOURCE_LBL  1090
#define ID_SOURCE      1138
#define ID_OPTIONS     1024

/* DeviceCapabilities' indices */
#define DC_FIELDS      1
#define DC_PAPERS      2
#define DC_PAPERSIZE   3
#define DC_MINEXTENT   4
#define DC_MAXEXTENT   5
#define DC_BINS        6
#define DC_DUPLEX      7
#define DC_SIZE        8
#define DC_EXTRA       9
#define DC_VERSION    10
#define DC_DRIVER     11
#define DC_BINNAMES   12
#define DC_ENUMRESOLUTIONS 13
#define DC_TRUETYPE   15
#define DC_PAPERNAMES 16
#define DC_ORIENTATION 17
#define DC_COPIES     18

/* ExtDeviceMode's wMode */
#define DM_UPDATE  1
#define DM_COPY    2
#define DM_PROMPT  4
#define DM_MODIFY  8

#define DEVMODE_SIZE   68
#define DM_FIELDS      0x1503ul     /* orientation, paper, copies, quality,
                                       duplex */

#define GMEM_MOVEABLE  0x0002
#define GMEM_ZEROINIT  0x0040

static const char *const PAPER_NAME[2] = { "A4 210 x 297 mm",
                                           "Letter 8 1/2 x 11 in" };

/* The settings a DEVMODE carries, as this printer understands them. */
struct prset {
    int paper, landscape, copies;
    int duplex;                 /* DMDUP_: 1 simplex, 2 long, 3 short */
    int quality;                /* DMRES_ word, or 0 the printer's own */
    char source[24];            /* a network printer's media-source */
};

static int is_ipp(const struct prdc_printer *p)
{
    return p->driver[0] == 'I' && p->driver[1] == 'P' && p->driver[2] == 'P'
        && !p->driver[3];
}

/* The printer the open dialog is about. */
static struct prdc_printer g_pr;

static int str_same(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        int x = *a >= 'a' && *a <= 'z' ? *a - 32 : *a;
        int y = *b >= 'a' && *b <= 'z' ? *b - 32 : *b;

        if (x != y) return 0;
    }
    return *a == *b;
}

static void str_append(char *d, const char *s, int max)
{
    int n = 0;

    while (d[n] && n < max - 1) n++;
    while (*s && n < max - 1) d[n++] = *s++;
    d[n] = 0;
}

static int is_default(const struct prdc_printer *p)
{
    struct prdc_printer d;

    prdc_default_printer(&d);
    return str_same(d.device, p->device) && str_same(d.port, p->port);
}

/* "device on port", what both dialogs show a printer as. */
static void printer_name(const struct prdc_printer *p, char *out, int max)
{
    const char *parts[3];
    int i, k, n = 0;

    parts[0] = p->device; parts[1] = " on "; parts[2] = p->port;
    for (i = 0; i < 3; i++)
        for (k = 0; parts[i][k] && n < max - 1; k++) out[n++] = parts[i][k];
    out[n] = 0;
}

/* A driver entry point's printer: the device it was given, else the
   default, with the port it was given over either. */
static void printer_of(DWORD device, DWORD port, struct prdc_printer *p)
{
    const char *dev = (const char *)w16_ptr(device);
    const char *prt = (const char *)w16_ptr(port);
    int i;

    if (!dev || !prdc_find_printer(dev, p)) prdc_default_printer(p);
    if (prt && prt[0]) {
        for (i = 0; prt[i] && i < (int)sizeof p->port - 1; i++)
            p->port[i] = prt[i];
        p->port[i] = 0;
    }
}

/* ------------------------------------------------------------------ */

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
           (uint32_t)p[3] << 24;
}
static void wr16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void put_str(uint8_t *d, const char *s, int max)
{
    int i;

    for (i = 0; i < max - 1 && s[i]; i++) d[i] = (uint8_t)s[i];
    for (; i < max; i++) d[i] = 0;
}

static void put_int(char *out, int v)
{
    char t[12];
    int n = 0, i = 0;

    if (v < 0) { out[i++] = '-'; v = -v; }
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n) out[i++] = t[--n];
    out[i] = 0;
}

static int get_int(const char *s, int *out)
{
    int v = 0, any = 0;

    while (*s == ' ') s++;
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s++ - '0'); any = 1; }
    while (*s == ' ') s++;
    if (!any || *s) return 0;
    *out = v;
    return 1;
}

static void defaults(struct prset *s, const struct prdc_printer *p)
{
    prdc_settings(p->device, p->port, &s->paper, &s->landscape);
    s->copies = 1;
    s->duplex = 1;
    s->quality = 0;
    s->source[0] = 0;
    if (is_ipp(p))
        prdc_options(p->device, p->port, &s->duplex, &s->quality, s->source,
                     (int)sizeof s->source);
}

/* Read what a DEVMODE's dmFields says it carries. */
static void from_devmode(struct prset *s, const uint8_t *dm)
{
    uint32_t f;
    int v;

    if (!dm) return;
    f = rd32(dm + 40);
    if (f & 0x0001) s->landscape = rd16(dm + 44) == 2;
    if (f & 0x0002) {
        v = rd16(dm + 46);
        if (v == DMPAPER_A4 || v == DMPAPER_LETTER) s->paper = v;
    }
    if (f & 0x0100) {
        v = rd16(dm + 54);
        if (v > 0 && v < 1000) s->copies = v;
    }
    if (f & 0x0400) {
        v = (int16_t)rd16(dm + 58);
        if (v >= -4 && v <= -1) s->quality = v;
    }
    if (f & 0x1000) {
        v = rd16(dm + 62);
        if (v >= 1 && v <= 3) s->duplex = v;
    }
}

/* A 3.1 DEVMODE: dmSpecVersion 0x30A, 68 bytes, no driver extra. */
static void to_devmode(const struct prset *s, uint8_t *dm,
                       const struct prdc_printer *p)
{
    int i, dpi = prdc_printer_dpi(p->driver);

    for (i = 0; i < DEVMODE_SIZE; i++) dm[i] = 0;
    put_str(dm, p->device, 32);
    wr16(dm + 32, 0x030A);
    wr16(dm + 34, 0x0300);
    wr16(dm + 36, DEVMODE_SIZE);
    wr16(dm + 38, 0);
    wr32(dm + 40, DM_FIELDS);
    wr16(dm + 44, s->landscape ? 2 : 1);
    wr16(dm + 46, (unsigned)s->paper);
    wr16(dm + 54, (unsigned)s->copies);
    /* dmPrintQuality: a DMRES_ word when one was chosen, else the dpi. */
    wr16(dm + 58, s->quality < 0 ? (unsigned)(uint16_t)s->quality
                                 : (unsigned)dpi);
    wr16(dm + 60, 2);                   /* dmColor: DMCOLOR_COLOR */
    wr16(dm + 62, (unsigned)(s->duplex >= 1 && s->duplex <= 3
                             ? s->duplex : 1));          /* dmDuplex */
    wr16(dm + 64, (unsigned)dpi);       /* dmYResolution */
    wr16(dm + 66, 3);                   /* dmTTOption: DMTT_DOWNLOAD */
}

static uint8_t *block(WORD h) { return h ? (uint8_t *)w16_ptr((DWORD)h << 16) : NULL; }

/* A global block of at least `size` for a DEVMODE or DEVNAMES: the
   caller's own if it is big enough, else a new one in its place. */
static WORD reuse_or_alloc(WORD h, uint32_t size)
{
    if (h && W16GlobalSize(h) >= size) return h;
    if (h) W16GlobalFree(h);
    return W16GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, size);
}

/* DEVNAMES: three offsets and a flag, then the driver, device and port. */
#define DEVNAMES_SIZE 128

static int put_name(uint8_t *dn, int at, const char *s)
{
    int i;

    for (i = 0; s[i]; i++) dn[at + i] = (uint8_t)s[i];
    dn[at + i] = 0;
    return at + i + 1;
}

static void to_devnames(uint8_t *dn, const struct prdc_printer *p)
{
    int at = 8;

    wr16(dn + 0, (unsigned)at);
    at = put_name(dn, at, p->driver);
    wr16(dn + 2, (unsigned)at);
    at = put_name(dn, at, p->device);
    wr16(dn + 4, (unsigned)at);
    put_name(dn, at, p->port);
    wr16(dn + 6, is_default(p) ? 1 : 0);            /* DN_DEFAULTPRN */
}

/* The printer a program's DEVNAMES names, if it is one of ours. */
static int from_devnames(const uint8_t *dn, struct prdc_printer *p)
{
    unsigned dev;

    if (!dn) return 0;
    dev = rd16(dn + 2);
    if (dev < 8 || dev >= DEVNAMES_SIZE) return 0;
    return prdc_find_printer((const char *)dn + dev, p);
}

/* ------------------------------------------------------------------ */
/* Print Setup                                                         */
/* ------------------------------------------------------------------ */

struct ctl {
    const char *cls;
    DWORD style;
    const char *text;
    int x, y, w, h, id;
};

#define LBL   "STATIC", SS_LEFT
#define GRP   "BUTTON", BS_GROUPBOX
#define RAD   "BUTTON", BS_AUTORADIOBUTTON
#define RADG  "BUTTON", BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP
#define CHK   "BUTTON", BS_AUTOCHECKBOX | WS_GROUP | WS_TABSTOP
#define BTN   "BUTTON", BS_PUSHBUTTON | WS_GROUP | WS_TABSTOP
#define DEF   "BUTTON", BS_DEFPUSHBUTTON | WS_GROUP | WS_TABSTOP
#define NUM   "EDIT",   ES_RIGHT | ES_AUTOHSCROLL | WS_BORDER | WS_GROUP | WS_TABSTOP
#define CMB   "COMBOBOX", CBS_DROPDOWNLIST | WS_VSCROLL | WS_GROUP | WS_TABSTOP

static const struct ctl SETUP[] = {
    { GRP,  "Printer",            4,   6, 224, 66, ID_PGROUP },
    { LBL,  "(No Default Printer)", 18, 30, 208, 9, ID_PRINTER },
    { RADG, "&Default Printer",   8,  16, 218, 12, ID_DEFAULT },
    { RAD,  "Specific &Printer:", 8,  42, 218, 12, ID_SPECIFIC },
    { CMB,  "",                  18,  56, 208, 80, ID_PRINTERS },
    { GRP,  "Orientation",        4,  74,  91, 46, ID_ORIENT },
    { LBL,  "",                  12,  92,  24, 16, ID_ORIENT_PIC },
    { RADG, "Po&rtrait",         40,  86,  53, 12, ID_PORTRAIT },
    { RAD,  "&Landscape",        40, 102,  53, 12, ID_LANDSCAPE },
    { GRP,  "Paper",            100,  74, 128, 46, ID_PAPER },
    { LBL,  "Si&ze:",           104,  88,  26,  9, ID_SIZE_LBL },
    { CMB,  "",                 134,  86,  92, 80, ID_SIZE },
    { LBL,  "&Source:",         104, 104,  28,  9, ID_SOURCE_LBL },
    { CMB,  "",                 134, 102,  92, 80, ID_SOURCE },
    { DEF,  "OK",               232,   4,  50, 14, IDOK },
    { BTN,  "Cancel",           232,  20,  50, 14, IDCANCEL },
    { BTN,  "&Options...",      232,  40,  50, 14, ID_OPTIONS },
    { BTN,  "&Help",            232,  56,  50, 14, ID_HELP },
};

static struct prset g_set;              /* what the open dialog edits */

#define MAX_LISTED 16
static struct prdc_printer g_list[MAX_LISTED];
static int g_nlist;

/*
 * The printers mDNS found that WIN.INI does not have yet, listed after
 * the installed ones as "NAME on Network". Choosing one with OK, or
 * opening its Options, installs it - see prdc_install_ipp. Asked again
 * at most once a minute, because a browse waits for the answers.
 */
#define MAX_FOUND 4
static struct mdns_printer g_found[MAX_FOUND];
static struct prdc_printer g_fpr[MAX_FOUND];
static int   g_nfound, g_found_ok;
static DWORD g_found_at;

static void browse_network(void)
{
    static struct mdns_printer all[MAX_FOUND * 2];
    int n, i, k;

    if (g_found_ok && (int32_t)(timer_ms() - g_found_at) < 60000) return;
    n = mdns_browse(all, MAX_FOUND * 2, 600);
    g_nfound = 0;
    for (i = 0; i < n && g_nfound < MAX_FOUND; i++) {
        if (prdc_uri_port(all[i].uri, NULL, 0)                /* installed */
            || prdc_uri_port(all[i].host_uri, NULL, 0)) continue;
        g_found[g_nfound] = all[i];
        for (k = 0; all[i].name[k] && k < 63; k++)
            g_fpr[g_nfound].device[k] = all[i].name[k];
        g_fpr[g_nfound].device[k] = 0;
        g_fpr[g_nfound].driver[0] = 'I'; g_fpr[g_nfound].driver[1] = 'P';
        g_fpr[g_nfound].driver[2] = 'P'; g_fpr[g_nfound].driver[3] = 0;
        g_fpr[g_nfound].port[0] = 0;
        g_nfound++;
    }
    g_found_ok = 1;
    g_found_at = timer_ms();
}

/* The chosen entry, if it is one mDNS found, installed: 1 when it now
   is, 0 when it is not one of those or could not be. */
static int install_choice(HWND dlg)
{
    int i = combo_cursel(GetDlgItem(dlg, ID_PRINTERS)) - g_nlist;

    if (!IsDlgButtonChecked(dlg, ID_SPECIFIC) || i < 0 || i >= g_nfound)
        return 0;
    if (g_fpr[i].port[0]) return 1;
    /* By its name, so that a new address from the router is found. */
    return prdc_install_ipp(g_found[i].name, g_found[i].host_uri, &g_fpr[i]);
}

static HWND build(const char *caption, int w, int h, HWND owner,
                  DLGPROC proc, const struct ctl *c, int n)
{
    HWND dlg = dlg_open(caption, DU(w), DU(h), owner, proc);
    int i;

    if (!dlg) return 0;
    for (i = 0; i < n; i++)
        CreateWindow(c[i].cls, c[i].text, c[i].style | WS_CHILD | WS_VISIBLE,
                     DU(c[i].x), DU(c[i].y), DU(c[i].w), DU(c[i].h),
                     dlg, (HMENU)(UINT)c[i].id, 0, NULL);
    return dlg;
}

/*
 * **A NETWORK PRINTER'S OPTIONS ARE WHAT THE PRINTER SAYS IT HAS.** 3.1's
 * drivers each drew an Options dialog of their own, so there is no one
 * shape to copy: this one is this project's, in Print Setup's terms - a
 * line naming the printer and its state, two-sided printing, and the
 * paper sources - and what it offers is asked of the printer with
 * Get-Printer-Attributes as it opens. Two-sided is greyed when the
 * printer says it is one-sided, and left alone when it does not answer,
 * the job asking again before it encodes a back page.
 */
#define ID_OPT_MODEL   200
#define ID_OPT_STATE   201
#define ID_OPT_SIDES   202
#define ID_OPT_ONE     203
#define ID_OPT_LONG    204
#define ID_OPT_SHORT   205
#define ID_OPT_SRC_LBL 206
#define ID_OPT_SRC     207

static const struct ctl OPTIONS[] = {
    { LBL,  "",                    6,   6, 170,  9, ID_OPT_MODEL },
    { LBL,  "",                    6,  17, 170,  9, ID_OPT_STATE },
    { GRP,  "Two-Sided Printing",  4,  30, 172, 50, ID_OPT_SIDES },
    { RADG, "&None",              10,  42, 100, 12, ID_OPT_ONE },
    { RAD,  "&Long Edge",         10,  54, 100, 12, ID_OPT_LONG },
    { RAD,  "&Short Edge",        10,  66, 100, 12, ID_OPT_SHORT },
    { LBL,  "Paper S&ource:",      6,  88,  50,  9, ID_OPT_SRC_LBL },
    { CMB,  "",                   58,  86, 118, 80, ID_OPT_SRC },
    { DEF,  "OK",                182,   4,  50, 14, IDOK },
    { BTN,  "Cancel",            182,  20,  50, 14, IDCANCEL },
};

static struct prdc_printer g_opt_pr;
static struct ipp_caps g_caps;
static int g_caps_ok;

/* A media-source keyword as words: "tray-1" is "Tray 1". */
static void source_name(const char *k, char *out, int max)
{
    int i, up = 1;

    if (!k[0] || str_same(k, "auto")) {
        const char *a = "Auto Select";
        for (i = 0; a[i] && i < max - 1; i++) out[i] = a[i];
        out[i] = 0;
        return;
    }
    for (i = 0; k[i] && i < max - 1; i++) {
        char c = k[i] == '-' ? ' ' : k[i];
        if (up && c >= 'a' && c <= 'z') c = (char)(c - 32);
        up = c == ' ';
        out[i] = c;
    }
    out[i] = 0;
}

static BOOL opt_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    char t[96];
    int i, sel = 0;

    (void)lp;
    switch (msg) {
    case WM_INITDIALOG: {
        char uri[160];

        profile_get(w16_win_ini(), "ports", g_opt_pr.port, "", uri,
                    (int)sizeof uri);
        g_caps_ok = ipp_is_uri(uri) && ipp_query(uri, &g_caps) == 0;
        if (g_caps_ok) {
            SetDlgItemText(dlg, ID_OPT_MODEL, g_caps.model[0] ? g_caps.model
                                                             : g_opt_pr.device);
            ipp_state_text(&g_caps, t, (int)sizeof t);
        } else {
            SetDlgItemText(dlg, ID_OPT_MODEL, g_opt_pr.device);
            for (i = 0; "The printer does not answer."[i]; i++)
                t[i] = "The printer does not answer."[i];
            t[i] = 0;
        }
        {
            char line[110];
            const char *a = "Status: ";
            int n = 0, k;

            for (k = 0; a[k]; k++) line[n++] = a[k];
            for (k = 0; t[k] && n < (int)sizeof line - 1; k++) line[n++] = t[k];
            line[n] = 0;
            SetDlgItemText(dlg, ID_OPT_STATE, line);
        }
        CheckDlgButton(dlg, g_set.duplex == 3 ? ID_OPT_SHORT
                          : g_set.duplex == 2 ? ID_OPT_LONG : ID_OPT_ONE, 1);
        if (g_caps_ok && !g_caps.duplex) {
            EnableWindow(GetDlgItem(dlg, ID_OPT_LONG), FALSE);
            EnableWindow(GetDlgItem(dlg, ID_OPT_SHORT), FALSE);
            CheckDlgButton(dlg, ID_OPT_LONG, 0);
            CheckDlgButton(dlg, ID_OPT_SHORT, 0);
            CheckDlgButton(dlg, ID_OPT_ONE, 1);
        }
        combo_add(GetDlgItem(dlg, ID_OPT_SRC), "Auto Select");
        for (i = 0; g_caps_ok && i < g_caps.nsources; i++) {
            if (str_same(g_caps.sources[i], "auto")) continue;
            source_name(g_caps.sources[i], t, (int)sizeof t);
            combo_add(GetDlgItem(dlg, ID_OPT_SRC), t);
            if (str_same(g_caps.sources[i], g_set.source))
                sel = (int)SendMessage(GetDlgItem(dlg, ID_OPT_SRC),
                                       CB_GETCOUNT, 0, 0) - 1;
        }
        combo_select(GetDlgItem(dlg, ID_OPT_SRC), sel);
        return TRUE;
    }
    case WM_COMMAND:
        if ((int)wp == IDOK) {
            int k = combo_cursel(GetDlgItem(dlg, ID_OPT_SRC)), n = 0;

            g_set.duplex = IsDlgButtonChecked(dlg, ID_OPT_SHORT) ? 3
                         : IsDlgButtonChecked(dlg, ID_OPT_LONG) ? 2 : 1;
            g_set.source[0] = 0;
            for (i = 0; g_caps_ok && i < g_caps.nsources; i++) {
                if (str_same(g_caps.sources[i], "auto")) continue;
                if (++n == k) {
                    int c;
                    for (c = 0; g_caps.sources[i][c] && c < 23; c++)
                        g_set.source[c] = g_caps.sources[i][c];
                    g_set.source[c] = 0;
                }
            }
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if ((int)wp == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
        break;
    }
    return FALSE;
}

static void options_dialog(HWND owner, const struct prdc_printer *p)
{
    struct prset keep = g_set;
    HWND dlg;

    g_opt_pr = *p;
    dlg = build(p->device, 238, 106, owner, opt_proc, OPTIONS,
                (int)(sizeof OPTIONS / sizeof OPTIONS[0]));
    if (!dlg || dlg_run(dlg, 0) != IDOK) g_set = keep;
}

/* Print Setup's chosen printer, while the dialog is open. */
static struct prdc_printer *setup_choice(HWND dlg)
{
    static struct prdc_printer d;
    int i = combo_cursel(GetDlgItem(dlg, ID_PRINTERS));

    if (IsDlgButtonChecked(dlg, ID_SPECIFIC) && i >= 0 && i < g_nlist)
        return &g_list[i];
    if (IsDlgButtonChecked(dlg, ID_SPECIFIC) && i >= g_nlist &&
        i < g_nlist + g_nfound)
        return &g_fpr[i - g_nlist];
    prdc_default_printer(&d);
    return &d;
}

/* Options only for a printer that has any; the source line says the
   network printer's saved choice. */
static void setup_printer_changed(HWND dlg, int reread)
{
    struct prdc_printer *p = setup_choice(dlg);
    char t[40];

    if (reread) {
        struct prset keep = g_set;

        defaults(&g_set, p);
        g_set.paper = keep.paper;
        g_set.landscape = keep.landscape;
        g_set.copies = keep.copies;
    }
    EnableWindow(GetDlgItem(dlg, ID_OPTIONS), is_ipp(p));
    SendMessage(GetDlgItem(dlg, ID_SOURCE), CB_RESETCONTENT, 0, 0);
    source_name(is_ipp(p) ? g_set.source : "", t, (int)sizeof t);
    combo_add(GetDlgItem(dlg, ID_SOURCE), t);
    combo_select(GetDlgItem(dlg, ID_SOURCE), 0);
}

/*
 * **A PROGRAM'S OWN HOOKS AND TEMPLATES**, PD_ENABLE...: the Print and the
 * Setup dialog each built from the program's template when it gives one -
 * COMMDLG's controls at their own ids and whatever it added beside them -
 * and its hook shown every message first, WM_INITDIALOG last with the
 * caller's own PRINTDLG, which is 3.1's contract. Photoshop 3 asks for
 * all four, and its hook is what notes that OK was pressed: with none
 * called it printed nothing. [0] is Print and [1] Setup. A Win32s
 * program's come through w32misc.c, the template already converted and
 * the hook a tag.
 */
static DWORD g_pd_hook[2], g_pd_lp16;
const uint8_t *g_pd_tmpl_mem[2];
uint32_t       g_pd_tmpl_len[2];
static WORD        g_pd_inst;
static DWORD       g_pd_tmpl16[2];

static int hooked(int which, HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    return g_pd_hook[which] && msg != WM_INITDIALOG &&
           (WORD)win16_wndproc(g_pd_hook[which], (HANDLE16)dlg, (WORD)msg,
                               (WORD)wp, (LONG)lp);
}

static BOOL hook_init(int which, HWND dlg)
{
    if (!g_pd_hook[which]) return TRUE;
    return (WORD)win16_wndproc(g_pd_hook[which], (HANDLE16)dlg, WM_INITDIALOG,
                               0, (LONG)g_pd_lp16) != 0;
}

/* The dialog, from the program's template when there is one. */
static int run_dialog(int which, const char *caption, int w, int h, HWND owner,
                      DLGPROC proc, const struct ctl *c, int n)
{
    HWND dlg;

    if (g_pd_tmpl_mem[which])
        return dlg_box_mem(0, g_pd_tmpl_mem[which], g_pd_tmpl_len[which], owner, proc, 0);
    if (g_pd_tmpl16[which]) {
        DWORD t = g_pd_tmpl16[which];

        return DialogBoxParam(g_pd_inst, (t >> 16) ? 0 : (WORD)t,
                              (t >> 16) ? (const char *)w16_ptr(t) : 0, owner, proc, 0);
    }
    dlg = build(caption, w, h, owner, proc, c, n);
    return dlg ? dlg_run(dlg, 0) : IDCANCEL;
}

static BOOL setup_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    if (hooked(1, dlg, msg, wp, lp)) return TRUE;
    switch (msg) {
    case WM_INITDIALOG: {
        struct prdc_printer d;
        char name[112];
        int i, sel = 0, dflt = is_default(&g_pr);

        prdc_default_printer(&d);
        name[0] = '(';
        printer_name(&d, name + 1, (int)sizeof name - 2);
        for (i = 0; name[i]; i++) ;
        name[i] = ')'; name[i + 1] = 0;
        SetDlgItemText(dlg, ID_PRINTER, name);
        g_nlist = prdc_printers(g_list, MAX_LISTED);
        for (i = 0; i < g_nlist; i++) {
            printer_name(&g_list[i], name, sizeof name);
            combo_add(GetDlgItem(dlg, ID_PRINTERS), name);
            if (str_same(g_list[i].device, g_pr.device)) sel = i;
        }
        browse_network();
        for (i = 0; i < g_nfound; i++) {
            int k;

            for (k = 0; g_found[i].name[k] && k < 80; k++)
                name[k] = g_found[i].name[k];
            name[k] = 0;
            str_append(name, " on Network", (int)sizeof name);
            combo_add(GetDlgItem(dlg, ID_PRINTERS), name);
        }
        combo_select(GetDlgItem(dlg, ID_PRINTERS), sel);
        CheckDlgButton(dlg, dflt ? ID_DEFAULT : ID_SPECIFIC, 1);
        EnableWindow(GetDlgItem(dlg, ID_PRINTERS), !dflt);
        CheckDlgButton(dlg, g_set.landscape ? ID_LANDSCAPE : ID_PORTRAIT, 1);
        combo_add(GetDlgItem(dlg, ID_SIZE), PAPER_NAME[0]);
        combo_add(GetDlgItem(dlg, ID_SIZE), PAPER_NAME[1]);
        combo_select(GetDlgItem(dlg, ID_SIZE),
                     g_set.paper == DMPAPER_LETTER ? 1 : 0);
        setup_printer_changed(dlg, 0);
        EnableWindow(GetDlgItem(dlg, ID_HELP), FALSE);
        return hook_init(1, dlg);
    }

    case WM_COMMAND:
        switch ((int)wp) {
        case ID_DEFAULT:
        case ID_SPECIFIC:
            EnableWindow(GetDlgItem(dlg, ID_PRINTERS),
                         IsDlgButtonChecked(dlg, ID_SPECIFIC));
            setup_printer_changed(dlg, 1);
            return TRUE;
        case ID_PRINTERS:
            if (HIWORD(lp) == CBN_SELCHANGE) setup_printer_changed(dlg, 1);
            return TRUE;
        case ID_OPTIONS:
            install_choice(dlg);
            options_dialog(dlg, setup_choice(dlg));
            setup_printer_changed(dlg, 0);
            return TRUE;
        case IDOK: {
            int i = combo_cursel(GetDlgItem(dlg, ID_PRINTERS));

            if (IsDlgButtonChecked(dlg, ID_SPECIFIC) && i >= 0 && i < g_nlist)
                g_pr = g_list[i];
            else if (install_choice(dlg))
                g_pr = g_fpr[i - g_nlist];
            else
                prdc_default_printer(&g_pr);
        }
            g_set.landscape = IsDlgButtonChecked(dlg, ID_LANDSCAPE) != 0;
            g_set.paper = combo_cursel(GetDlgItem(dlg, ID_SIZE)) == 1
                          ? DMPAPER_LETTER : DMPAPER_A4;
            EndDialog(dlg, IDOK);
            return TRUE;
        case IDCANCEL:
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

/* Print Setup over `owner`, editing g_set: IDOK or IDCANCEL. */
static int setup_dialog(HWND owner)
{
    return run_dialog(1, "Print Setup", 287, 122, owner, setup_proc, SETUP,
                      (int)(sizeof SETUP / sizeof SETUP[0]));
}

/*
 * **PRINT MANAGER'S Options - Printer Setup**, which in WfW opened Control
 * Panel's Printers dialog: here it is Print Setup over the default
 * printer, and a printer chosen in it - one found on the network
 * included, which it installs - becomes the default, which is the one
 * thing Printers did that Print Setup does not. 1 when it changed.
 */
int prdlg_printer_setup(HWND owner)
{
    prdc_default_printer(&g_pr);
    defaults(&g_set, &g_pr);
    if (setup_dialog(owner) != IDOK) return 0;
    prdc_save_settings(g_pr.device, g_pr.port, g_set.paper, g_set.landscape);
    if (is_ipp(&g_pr))
        prdc_save_options(g_pr.device, g_pr.port, g_set.duplex,
                          g_set.quality, g_set.source);
    prdc_set_default(&g_pr);
    return 1;
}

/* ------------------------------------------------------------------ */
/* Print                                                               */
/* ------------------------------------------------------------------ */

static const struct ctl PRINT[] = {
    { LBL,  "Printer:",          4,   4,  40,  8, ID_PRINTER_LBL },
    { LBL,  "System Default",   44,   4, 120, 18, ID_PRINTER },
    { GRP,  "Print Range",       4,  27, 132, 67, ID_RANGE },
    { RADG, "&All",             10,  39,  76, 12, ID_ALL },
    { RAD,  "S&election",       10,  52,  76, 12, ID_SELECTION },
    { RAD,  "&Pages",           10,  65,  76, 12, ID_PAGES },
    { "STATIC", SS_RIGHT, "&From:", 24, 80, 24, 9, ID_FROM_LBL },
    { NUM,  "",                 52,  78,  26, 12, ID_FROM },
    { "STATIC", SS_RIGHT, "&To:", 82, 80, 16,  9, ID_TO_LBL },
    { NUM,  "",                102,  78,  26, 12, ID_TO },
    { LBL,  "Print &Quality:",   4, 100,  50,  9, ID_QUAL_LBL },
    { CMB,  "",                 55,  98,  81, 36, ID_QUALITY },
    { LBL,  "&Copies:",        153, 100,  29,  9, ID_COPIES_LBL },
    { NUM,  "",                184,  98,  26, 12, ID_COPIES },
    { CHK,  "Print to Fi&le",    4, 113, 120, 12, ID_TOFILE },
    { CHK,  "Collate Cop&ies", 153, 113,  67, 12, ID_COLLATE },
    { DEF,  "OK",              170,   4,  50, 14, IDOK },
    { BTN,  "Cancel",          170,  21,  50, 14, IDCANCEL },
    { BTN,  "&Setup...",       170,  41,  50, 14, ID_SETUP },
    { BTN,  "&Help",           170,  75,  50, 14, ID_HELP },
};

struct pd_io {
    uint32_t flags;
    int from, to, min, max, copies;
};

static struct pd_io g_pd;

static void pages_enable(HWND dlg)
{
    int on = IsDlgButtonChecked(dlg, ID_PAGES) != 0;

    EnableWindow(GetDlgItem(dlg, ID_FROM), on);
    EnableWindow(GetDlgItem(dlg, ID_TO), on);
    EnableWindow(GetDlgItem(dlg, ID_FROM_LBL), on);
    EnableWindow(GetDlgItem(dlg, ID_TO_LBL), on);
}

static int print_accept(HWND dlg)
{
    char t[16];
    int from = g_pd.from, to = g_pd.to, copies = 1;

    GetDlgItemText(dlg, ID_COPIES, t, sizeof t);
    if (!get_int(t, &copies) || copies < 1 || copies > 999) {
        MessageBox(dlg, "The number of copies must be between 1 and 999.",
                   "Print", MB_OK);
        SetFocus(GetDlgItem(dlg, ID_COPIES));
        return 0;
    }
    if (IsDlgButtonChecked(dlg, ID_PAGES)) {
        GetDlgItemText(dlg, ID_FROM, t, sizeof t);
        if (!get_int(t, &from)) from = g_pd.min;
        GetDlgItemText(dlg, ID_TO, t, sizeof t);
        if (!get_int(t, &to)) to = g_pd.max;
        if (from < g_pd.min || to > g_pd.max || from > to) {
            char msg[80], a[8], b[8];

            put_int(a, g_pd.min);
            put_int(b, g_pd.max);
            msg[0] = 0;
            {
                const char *parts[] = { "The page range must be between ",
                                        a, " and ", b, "." };
                int i, k, n = 0;

                for (i = 0; i < 5; i++)
                    for (k = 0; parts[i][k] && n < (int)sizeof msg - 1; k++)
                        msg[n++] = parts[i][k];
                msg[n] = 0;
            }
            MessageBox(dlg, msg, "Print", MB_OK);
            SetFocus(GetDlgItem(dlg, ID_FROM));
            return 0;
        }
    }
    g_pd.flags &= ~(PD_SELECTION | PD_PAGENUMS | PD_PRINTTOFILE | PD_COLLATE);
    if (IsDlgButtonChecked(dlg, ID_SELECTION)) g_pd.flags |= PD_SELECTION;
    if (IsDlgButtonChecked(dlg, ID_PAGES))     g_pd.flags |= PD_PAGENUMS;
    if (IsDlgButtonChecked(dlg, ID_TOFILE))    g_pd.flags |= PD_PRINTTOFILE;
    if (IsDlgButtonChecked(dlg, ID_COLLATE))   g_pd.flags |= PD_COLLATE;
    g_pd.from = from;
    g_pd.to = to;
    g_pd.copies = copies;
    if (is_ipp(&g_pr)) {
        int q = combo_cursel(GetDlgItem(dlg, ID_QUALITY));

        g_set.quality = q == 1 ? -4 : q == 2 ? -3 : q == 3 ? -1 : 0;
    }
    return 1;
}

static void printer_line(HWND dlg)
{
    char name[128], t[12];
    int n = 0;

    if (is_default(&g_pr)) {
        const char *d = "System Default (";

        while (d[n]) { name[n] = d[n]; n++; }
    }
    printer_name(&g_pr, name + n, (int)sizeof name - n - 1);
    if (n) {
        while (name[n]) n++;
        name[n] = ')'; name[n + 1] = 0;
    }
    SetDlgItemText(dlg, ID_PRINTER, name);
    SendMessage(GetDlgItem(dlg, ID_QUALITY), CB_RESETCONTENT, 0, 0);
    put_int(t, prdc_printer_dpi(g_pr.driver));
    for (n = 0; t[n]; n++) ;
    t[n] = ' '; t[n + 1] = 'd'; t[n + 2] = 'p'; t[n + 3] = 'i'; t[n + 4] = 0;
    combo_add(GetDlgItem(dlg, ID_QUALITY), t);
    /*
     * **A NETWORK PRINTER ALSO OFFERS THE DMRES_ WORDS**, which is how 3.1's
     * Print dialog listed a driver's qualities - High, Medium, Draft - and
     * which go to the printer as print-quality 5, 4 and 3. The page is
     * drawn at the one resolution either way; what changes is how the
     * printer puts it on paper.
     */
    if (is_ipp(&g_pr)) {
        combo_add(GetDlgItem(dlg, ID_QUALITY), "High");
        combo_add(GetDlgItem(dlg, ID_QUALITY), "Medium");
        combo_add(GetDlgItem(dlg, ID_QUALITY), "Draft");
    }
    combo_select(GetDlgItem(dlg, ID_QUALITY),
                 !is_ipp(&g_pr) ? 0 : g_set.quality == -4 ? 1
                 : g_set.quality == -3 ? 2 : g_set.quality == -1 ? 3 : 0);
}

static BOOL print_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    char t[12];

    if (hooked(0, dlg, msg, wp, lp)) return TRUE;
    switch (msg) {
    case WM_INITDIALOG:
        printer_line(dlg);
        CheckDlgButton(dlg, (g_pd.flags & PD_SELECTION) ? ID_SELECTION
                          : (g_pd.flags & PD_PAGENUMS) ? ID_PAGES : ID_ALL, 1);
        if (g_pd.flags & PD_NOSELECTION)
            EnableWindow(GetDlgItem(dlg, ID_SELECTION), FALSE);
        if (g_pd.flags & PD_NOPAGENUMS)
            EnableWindow(GetDlgItem(dlg, ID_PAGES), FALSE);
        if (g_pd.flags & PD_PAGENUMS) {
            put_int(t, g_pd.from); SetDlgItemText(dlg, ID_FROM, t);
            put_int(t, g_pd.to);   SetDlgItemText(dlg, ID_TO, t);
        }
        pages_enable(dlg);
        put_int(t, g_pd.copies > 0 ? g_pd.copies : 1);
        SetDlgItemText(dlg, ID_COPIES, t);
        if (g_pd.flags & PD_HIDEPRINTTOFILE)
            ShowWindow(GetDlgItem(dlg, ID_TOFILE), SW_HIDE);
        if (g_pd.flags & PD_DISABLEPRINTTOFILE)
            EnableWindow(GetDlgItem(dlg, ID_TOFILE), FALSE);
        CheckDlgButton(dlg, ID_TOFILE, (g_pd.flags & PD_PRINTTOFILE) != 0);
        CheckDlgButton(dlg, ID_COLLATE, (g_pd.flags & PD_COLLATE) != 0);
        if (!(g_pd.flags & PD_SHOWHELP))
            ShowWindow(GetDlgItem(dlg, ID_HELP), SW_HIDE);
        EnableWindow(GetDlgItem(dlg, ID_HELP), FALSE);
        return hook_init(0, dlg);

    case WM_COMMAND:
        switch ((int)wp) {
        case ID_ALL:
        case ID_SELECTION:
        case ID_PAGES:
            pages_enable(dlg);
            return TRUE;
        case ID_SETUP: {
            struct prset keep = g_set;
            struct prdc_printer was = g_pr;

            if (setup_dialog(dlg) != IDOK) { g_set = keep; g_pr = was; }
            printer_line(dlg);
            return TRUE;
        }
        case IDOK:
            if (print_accept(dlg)) EndDialog(dlg, IDOK);
            return TRUE;
        case IDCANCEL:
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

/* ------------------------------------------------------------------ */
/* PrintDlg                                                            */
/* ------------------------------------------------------------------ */

/*
 * PRINTDLG, as 3.1 laid it out: 52 bytes - the size, the owner, the
 * DEVMODE and DEVNAMES handles, the DC, the flags, five page and copy
 * words, the instance, the custom data, two hooks, two template names
 * and two template handles.
 */
BOOL print_dlg(DWORD lppd)
{
    uint8_t *pd = (uint8_t *)w16_ptr(lppd);
    WORD hdm, hdn;
    HWND owner;
    int answer = IDOK, from_setup;
    uint8_t *dm;

    commdlg_set_error(0);
    if (!pd) return FALSE;
    if (rd32(pd) < 52) {
        commdlg_set_error(1);               /* CDERR_STRUCTSIZE */
        return FALSE;
    }
    owner = (HWND)rd16(pd + 4);
    hdm = rd16(pd + 6);
    hdn = rd16(pd + 8);
    g_pd.flags = rd32(pd + 12);
    g_pd.from = rd16(pd + 16);
    g_pd.to = rd16(pd + 18);
    g_pd.min = rd16(pd + 20);
    g_pd.max = rd16(pd + 22);
    g_pd.copies = rd16(pd + 24);
    if (g_pd.max < g_pd.min) g_pd.max = g_pd.min;
    if (g_pd.copies < 1) g_pd.copies = 1;
    g_pd_lp16 = lppd;
    g_pd_inst = rd16(pd + 26);
    g_pd_hook[0] = (g_pd.flags & PD_ENABLEPRINTHOOK) ? rd32(pd + 32) : 0;
    g_pd_hook[1] = (g_pd.flags & PD_ENABLESETUPHOOK) ? rd32(pd + 36) : 0;
    g_pd_tmpl16[0] = (g_pd.flags & PD_ENABLEPRINTTEMPLATE) && !g_pd_tmpl_mem[0]
                     ? rd32(pd + 40) : 0;
    g_pd_tmpl16[1] = (g_pd.flags & PD_ENABLESETUPTEMPLATE) && !g_pd_tmpl_mem[1]
                     ? rd32(pd + 44) : 0;

    if (!from_devnames(block(hdn), &g_pr)) prdc_default_printer(&g_pr);
    defaults(&g_set, &g_pr);
    from_devmode(&g_set, block(hdm));
    if (g_pd.flags & PD_USEDEVMODECOPIES) g_pd.copies = g_set.copies;
    from_setup = (g_pd.flags & PD_PRINTSETUP) != 0;

    if (!(g_pd.flags & PD_RETURNDEFAULT)) {
        if (from_setup)
            answer = setup_dialog(owner);
        else
            answer = run_dialog(0, "Print", 225, 130, owner, print_proc, PRINT,
                                (int)(sizeof PRINT / sizeof PRINT[0]));
        g_pd_hook[0] = g_pd_hook[1] = 0;
        g_pd_tmpl16[0] = g_pd_tmpl16[1] = 0;
        if (answer != IDOK) return FALSE;
        if (from_setup) {
            prdc_save_settings(g_pr.device, g_pr.port, g_set.paper,
                               g_set.landscape);
            if (is_ipp(&g_pr))
                prdc_save_options(g_pr.device, g_pr.port, g_set.duplex,
                                  g_set.quality, g_set.source);
        }
    }

    if (g_pd.flags & PD_USEDEVMODECOPIES) g_set.copies = g_pd.copies;
    hdm = reuse_or_alloc(hdm, DEVMODE_SIZE);
    hdn = reuse_or_alloc(hdn, DEVNAMES_SIZE);
    if (!hdm || !hdn) {
        commdlg_set_error(0x1007);          /* CDERR_MEMALLOCFAILURE */
        return FALSE;
    }
    to_devmode(&g_set, block(hdm), &g_pr);
    to_devnames(block(hdn), &g_pr);
    wr16(pd + 6, hdm);
    wr16(pd + 8, hdn);
    wr32(pd + 12, g_pd.flags);
    wr16(pd + 16, (unsigned)g_pd.from);
    wr16(pd + 18, (unsigned)g_pd.to);
    wr16(pd + 24, (g_pd.flags & PD_USEDEVMODECOPIES) ? 1u
                                                       : (unsigned)g_pd.copies);

    dm = block(hdm);
    wr16(pd + 10, 0);
    if (g_pd.flags & (PD_RETURNDC | PD_RETURNIC))
        wr16(pd + 10, (WORD)prdc_create(g_pr.driver, g_pr.device, g_pr.port,
                                        dm, !(g_pd.flags & PD_RETURNDC)));
    kprintf("dlg: PrintDlg%s answered %s, %s %s, %d cop%s\n",
            (g_pd.flags & PD_RETURNDEFAULT) ? " (default)"
            : from_setup ? " (setup)" : "", g_pr.device,
            g_set.paper == DMPAPER_LETTER ? "Letter" : "A4",
            g_set.landscape ? "landscape" : "portrait", g_pd.copies,
            g_pd.copies == 1 ? "y" : "ies");
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* PDF.DRV and IPP.DRV                                                 */
/* ------------------------------------------------------------------ */

/*
 * One set of entry points for both drivers: everything a driver is
 * asked is asked about a device by name, and the name says which
 * printer and so which driver.
 */

/* The driver's settings dialog, which IS Print Setup's lower half in
   3.1's own drivers; here it is Print Setup. */
void W16PdfDeviceMode(WORD hwnd, WORD hmod, DWORD device, DWORD port)
{
    (void)hmod;
    printer_of(device, port, &g_pr);
    defaults(&g_set, &g_pr);
    if (setup_dialog((HWND)hwnd) == IDOK) {
        prdc_save_settings(g_pr.device, g_pr.port, g_set.paper,
                           g_set.landscape);
        if (is_ipp(&g_pr))
            prdc_save_options(g_pr.device, g_pr.port, g_set.duplex,
                              g_set.quality, g_set.source);
    }
}

/*
 * ExtDeviceMode: the size of a DEVMODE when wMode is nought; otherwise
 * start from the saved settings, MODIFY them by the input DEVMODE,
 * PROMPT with the setup dialog, COPY the result out and UPDATE the
 * saved settings - in that order, as the 3.1 DDK describes.
 */
int W16PdfExtDeviceMode(WORD hwnd, WORD hdrv, DWORD dmout, DWORD device,
                        DWORD port, DWORD dmin, DWORD profile, WORD mode)
{
    struct prset s;
    int answer = IDOK;

    (void)hdrv; (void)profile;
    if (mode == 0) return DEVMODE_SIZE;
    printer_of(device, port, &g_pr);
    defaults(&s, &g_pr);
    if ((mode & DM_MODIFY) && dmin) from_devmode(&s, w16_ptr(dmin));
    if (mode & DM_PROMPT) {
        g_set = s;
        answer = setup_dialog((HWND)hwnd);
        if (answer == IDOK) s = g_set;
    }
    if ((mode & DM_COPY) && dmout && w16_ptr(dmout))
        to_devmode(&s, w16_ptr(dmout), &g_pr);
    if ((mode & DM_UPDATE) && answer == IDOK)
        prdc_save_settings(g_pr.device, g_pr.port, s.paper, s.landscape);
    return answer;
}

/* The paper sizes in tenths of a millimetre, and their names. */
DWORD W16PdfDeviceCapabilities(DWORD device, DWORD port, WORD index,
                               DWORD output, DWORD dm)
{
    uint8_t *o = (uint8_t *)w16_ptr(output);
    struct prdc_printer p;
    int i, dpi;

    (void)dm;
    printer_of(device, port, &p);
    dpi = prdc_printer_dpi(p.driver);
    switch (index) {
    case DC_FIELDS:     return DM_FIELDS;
    case DC_PAPERS:
        if (o) { wr16(o, DMPAPER_A4); wr16(o + 2, DMPAPER_LETTER); }
        return 2;
    case DC_PAPERSIZE:
        if (o) {
            wr16(o + 0, 2100); wr16(o + 2, 2970);      /* POINT, 0.1 mm */
            wr16(o + 4, 2159); wr16(o + 6, 2794);
        }
        return 2;
    case DC_PAPERNAMES:
        for (i = 0; o && i < 2; i++) put_str(o + i * 64, PAPER_NAME[i], 64);
        return 2;
    case DC_MINEXTENT:  return ((DWORD)2794 << 16) | 2100;
    case DC_MAXEXTENT:  return ((DWORD)2970 << 16) | 2159;
    case DC_BINS:
        if (o) wr16(o, 7);                             /* DMBIN_AUTO */
        return 1;
    case DC_BINNAMES:
        if (o) put_str(o, "Auto Select", 24);
        return 1;
    case DC_DUPLEX:     return 0;
    case DC_SIZE:       return DEVMODE_SIZE;
    case DC_EXTRA:      return 0;
    case DC_VERSION:    return 0x030A;
    case DC_DRIVER:     return 0x0300;
    case DC_ENUMRESOLUTIONS:
        if (o) { wr32(o, (uint32_t)dpi); wr32(o + 4, (uint32_t)dpi); }
        return 1;
    case DC_TRUETYPE:   return 1;                       /* DCTT_BITMAP */
    case DC_ORIENTATION: return 90;
    case DC_COPIES:     return (DWORD)prdc_printer_copies(p.driver);
    }
    return (DWORD)-1;
}

LONG W16PdfAdvancedSetUpDialog(WORD hwnd, WORD hdrv, DWORD dmin, DWORD dmout)
{
    (void)hwnd; (void)hdrv;
    if (dmin && dmout && w16_ptr(dmin) && w16_ptr(dmout)) {
        struct prset s;
        struct prdc_printer p;
        const uint8_t *in = (const uint8_t *)w16_ptr(dmin);

        if (!prdc_find_printer((const char *)in, &p)) prdc_default_printer(&p);
        defaults(&s, &p);
        from_devmode(&s, in);
        to_devmode(&s, w16_ptr(dmout), &p);
    }
    return IDOK;
}
