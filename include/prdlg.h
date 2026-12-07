#ifndef PRDLG_H
#define PRDLG_H

#include "types.h"
#include "user.h"

/*
 * Printing's dialogs and the PDF printer's driver - see prdlg.c.
 *
 * PrintDlg is COMMDLG's Print and Print Setup, and the four entry points
 * below are the driver a 3.1 program loads by the name WIN.INI gives -
 * PDF.DRV - to ask it about paper and settings. Both halves read and
 * write one DEVMODE, which is the printer's settings travelling between
 * a program and the device.
 */

/* COMMDLG.PrintDlg, with the PRINTDLG's far pointer. */
BOOL print_dlg(DWORD lppd);

/* Print Manager's Printer Setup: Print Setup, whose choice becomes the
   default printer. 1 when it changed. */
int prdlg_printer_setup(HWND owner);

/* PDF.DRV: the driver's own interface, as PSCRIPT.DRV exports it. */
void  W16PdfDeviceMode(WORD hwnd, WORD hmod, DWORD device, DWORD port);
int   W16PdfExtDeviceMode(WORD hwnd, WORD hdrv, DWORD dmout, DWORD device,
                          DWORD port, DWORD dmin, DWORD profile, WORD mode);
DWORD W16PdfDeviceCapabilities(DWORD device, DWORD port, WORD index,
                               DWORD output, DWORD dm);
LONG  W16PdfAdvancedSetUpDialog(WORD hwnd, WORD hdrv, DWORD dmin,
                                DWORD dmout);

#endif
