#ifndef FONTDLG_H
#define FONTDLG_H

#include "user.h"
#include "gdi.h"

/*
 * The common Font dialog - COMMDLG's ChooseFont - built here, laid out
 * from COMMDLG.DLL's own DIALOG template. See fontdlg.c.
 *
 * In and out: the LOGFONT is read when CF_INITTOLOGFONTSTRUCT says to and
 * always written back on OK; the point size is in TENTHS, as the API
 * has it; the colour is read and written only with CF_EFFECTS. Answers
 * TRUE for OK and FALSE for Cancel, which is the API's own convention.
 */

#define CF_SCREENFONTS          0x00000001L
#define CF_SHOWHELP             0x00000004L
#define CF_ENABLEHOOK           0x00000008L
#define CF_INITTOLOGFONTSTRUCT  0x00000040L
#define CF_USESTYLE             0x00000080L
#define CF_EFFECTS              0x00000100L
#define CF_APPLY                0x00000200L
#define CF_LIMITSIZE            0x00002000L
#define CF_FIXEDPITCHONLY       0x00004000L
#define CF_FORCEFONTEXIST       0x00010000L
#define CF_SCALABLEONLY         0x00020000L
#define CF_TTONLY               0x00040000L

#define BOLD_FONTTYPE           0x0100
#define ITALIC_FONTTYPE         0x0200
#define REGULAR_FONTTYPE        0x0400
#define SCREEN_FONTTYPE         0x2000

struct font_choice {
    LOGFONT16 lf;
    int       points10;
    DWORD     flags;
    COLORREF  color;
    UINT      font_type;
    int       size_min, size_max;
    char      style[32];        /* CF_USESTYLE's name, in and out */
};

BOOL font_dialog(HWND owner, struct font_choice *fc);

#endif
