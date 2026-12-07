/*
 * prt.h - printing, shared by the applications written here (19.2).
 *
 * What a 1993 application carried for itself to print: the printer's DC
 * from the common dialog, Print Setup, the "Now Printing" box with an
 * abort procedure behind it, and - for Notepad and Cardfile - a Page
 * Setup of header, footer and four margins. Each application keeps its
 * own TEMPLATES, at its own ids, because the real ones did; this is
 * only the code behind them.
 */
#ifndef PRT_H
#define PRT_H

#include <windows.h>
#include <commdlg.h>

/* The printer's DC. `pd` is the caller's, zeroed, with its own Flags
   and page fields; PD_RETURNDC is added here. NULL if cancelled. */
HDC  prt_dc(HWND owner, PRINTDLG FAR *pd);

/* The default printer's DC, asking nothing - Notepad's and Cardfile's
   Print. NULL if there is none. */
HDC  prt_default_dc(HWND owner);

/* Print Setup, whose choice the next prt_dc starts from. */
void prt_setup(HWND owner);

/* StartDoc with the abort dialog `dlg` up over `owner` and the
   document's name in its control `textid`. 0 if it could not start,
   in which case the DC has been deleted. */
int  prt_begin(HDC dc, HWND owner, HANDLE inst, LPCSTR dlg, int textid,
               LPCSTR docname, LPCSTR shown);

/* Whether Cancel was pressed; the drawing loop asks between pages. */
BOOL prt_cancelled(void);

/* The abort box, for an application whose box has more than one line. */
HWND prt_box(void);

/* The printer's device name and port, for what the box says. */
void prt_device(LPSTR dev, int dmax, LPSTR port, int pmax);

/* EndDoc, or AbortDoc when `ok` is zero; the dialog and DC go too.
   The answer is EndDoc's. */
int  prt_end(HDC dc, HWND owner, int ok);

/* Page Setup: a header and footer with the &-codes, and four margins in
   hundredths of an inch, kept as the strings the dialog shows. */
struct prt_page {
    char head[64], foot[64];
    char margin[4][12];     /* left, right, top, bottom */
};

/* Fill with the defaults out of string ids `first` (header), +1
   (footer), +2 and +3 (left and right), the order both Notepad and
   Cardfile keep them in; top and bottom are an inch. */
void prt_page_defaults(HANDLE inst, int first, struct prt_page *pg);

/* The dialog; `firstid` is the header edit's id, the rest follow. IDOK
   or IDCANCEL. `bad` is the string id of the margin complaint. */
int  prt_page_dialog(HWND owner, HANDLE inst, LPCSTR dlg, int firstid,
                     int bad, LPCSTR caption, struct prt_page *pg);

/* A margin, in device pixels across (`axis` 0) or down (1). */
int  prt_margin(HDC dc, const struct prt_page *pg, int which);

/* A header or footer line, the &-codes expanded: &f the file, &p the
   page, &d the date, &t the time, &l &c &r where what follows goes,
   && an ampersand. Centred unless it says otherwise. */
void prt_line(HDC dc, LPCSTR fmt, LPCSTR file, int page,
              int left, int right, int y);

#endif
