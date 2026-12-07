#ifndef WIN311_CLIPBOARD_H
#define WIN311_CLIPBOARD_H

#include "types.h"
#include "user.h"

/*
 * The clipboard. See clipboard.c: it is one table of format to global
 * handle, owned by whichever window opened it, and the memory in it
 * belongs to the SYSTEM rather than to the program that put it there.
 */

/* The predefined formats, with the SDK's numbering. Only text is
   understood here; the rest are numbers a program may still register
   data under, because the clipboard does not look inside. */
#define CF_TEXT            1
#define CF_BITMAP          2
#define CF_METAFILEPICT    3
#define CF_SYLK            4
#define CF_DIF             5
#define CF_TIFF            6
#define CF_OEMTEXT         7
#define CF_DIB             8
#define CF_PALETTE         9

void clipboard_init(void);

BOOL     OpenClipboard(HWND hwnd);
BOOL     CloseClipboard(void);
BOOL     EmptyClipboard(void);
HANDLE16 SetClipboardData(UINT format, HANDLE16 data);
HANDLE16 GetClipboardData(UINT format);
BOOL     IsClipboardFormatAvailable(UINT format);
int      CountClipboardFormats(void);
UINT     EnumClipboardFormats(UINT after);
UINT     RegisterClipboardFormat(const char *name);
int      GetClipboardFormatName(UINT format, char *buf, int max);
HWND     GetOpenClipboardWindow(void);
HWND     GetClipboardOwner(void);

/* The viewer chain, 17.9 - see clipboard.c. The system holds the first
   viewer; each viewer holds the next. */
#define WM_DRAWCLIPBOARD   0x0308
#define WM_CHANGECBCHAIN   0x030D
HWND     SetClipboardViewer(HWND hwnd);
HWND     GetClipboardViewer(void);
BOOL     ChangeClipboardChain(HWND remove, HWND next);
void     clip_window_gone(HWND h);

/* Each format released the way of its own kind: a bitmap by
   DeleteObject, everything else by GlobalFree. */
int      clip_selftest(void);

#endif
