#ifndef WIN311_DIALOG_H
#define WIN311_DIALOG_H

#include "types.h"
#include "gdi.h"
#include "user.h"

/*
 * Dialogs. See dialog.c: what makes one modal is a message loop of its
 * own, so the call does not return until it is answered - and because
 * there is one message queue, the rest of the system goes on painting
 * behind it.
 */

/*
 * How many controls one dialog may have, and how many dialogs may be
 * open at once. Both are refusals rather than growth, which is what the
 * rest of this kernel does with fixed tables - but a template with more
 * controls than this says so in the log rather than losing the last few
 * silently.
 */
/*
 * **THIRTY-TWO WAS NOT ENOUGH FOR A REAL TEMPLATE.** PIFEDIT.EXE's PIF
 * form is thirty-five controls, and the refusal - which said so in the
 * log rather than losing them silently, which is the rule this file
 * already followed - lost the last three. A dialog that a shipped
 * application ships is the measurement, not a number chosen here.
 *
 * **AND FORTY-EIGHT WAS NOT EITHER**: Andromeda's 3-D filter, a 16-bit
 * Photoshop plug-in, has fifty-six, and the eight lost were two fields,
 * four sliders, its wireframe and its preview.
 * A Win16 template counts its controls in a byte, so 255 is every
 * template there can be and no number is being chosen any more.
 */
#define DLG_ITEM_MAX   255
#define DLG_MAX        32      /* several tasks, each with its own */

/*
 * A dialog procedure returns TRUE when it handled the message, which is
 * the one way it differs from a window procedure - and the difference
 * matters: returning TRUE from WM_INITDIALOG means "put the focus where
 * I left it", and returning FALSE means "put it on the first tabstop".
 */
typedef BOOL (*DLGPROC)(HWND dlg, UINT msg, WPARAM wp, LPARAM lp);

int  MessageBox(HWND owner, const char *text, const char *caption,
                UINT style);

/* ---- built from a DIALOG resource in a module ---------------------- */

/*
 * `inst` is the module's DGROUP selector, as everywhere resources are
 * concerned; the template is named by `id` or by `name`, exactly as
 * LoadMenu names a menu.
 */
HWND CreateDialogParam(WORD inst, WORD id, const char *name, HWND owner,
                       DLGPROC proc, LPARAM param);
int  DialogBoxParam(WORD inst, WORD id, const char *name, HWND owner,
                    DLGPROC proc, LPARAM param);

/*
 * The same two for a SIXTEEN-BIT dialog procedure, which is a far
 * address rather than a function pointer. Separate entry points rather
 * than a flag, because the two are entered in completely different ways
 * and a single argument that is sometimes one and sometimes the other is
 * the kind of thing that works until it does not.
 */
HWND dlg_create16(WORD inst, WORD id, const char *name, HWND owner,
                  DWORD proc16, LPARAM param);
int  dlg_box16(WORD inst, WORD id, const char *name, HWND owner,
               DWORD proc16, LPARAM param);

/* The same from a template in memory - the Indirect calls. */
/* A template in memory with a NATIVE procedure - the file dialog built
   from a Win32s program's own template. */
int  dlg_box_mem(WORD inst, const uint8_t *tmpl, uint32_t len, HWND owner,
                 DLGPROC proc, LPARAM param);
int  dlg_box16_mem(WORD inst, const uint8_t *tmpl, uint32_t len, HWND owner,
                   DWORD proc16, LPARAM param);
HWND dlg_create16_mem(WORD inst, const uint8_t *tmpl, uint32_t len,
                      HWND owner, DWORD proc16, LPARAM param);

BOOL EndDialog(HWND dlg, int result);

/*
 * The `#32770` class's window procedure, and the thing a dialog built on
 * a class of its own must pass everything it declines to - because this
 * is what calls the dialog procedure. See dialog.c.
 */
LRESULT DefDlgProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp);

/*
 * Every dialog whose dialog procedure belongs to a 16-bit task that has
 * ended, destroyed. Called from win_task_ended, which cannot see them
 * itself: a `#32770` window's own procedure is ours. See dialog.c.
 */
int dlg_task_ended(int task);

/* WM_GETDLGCODE as buttons and statics answer it, and the widening a
   template's check boxes and radio buttons get - checked at boot. */
void dlg_marks_selftest(void);

/*
 * A dialog's window has been destroyed, so its slot goes with it - the
 * third of these DestroyWindow calls, after the caret and the scroll
 * state, and for the same reason. See dialog.c.
 */
void dlg_window_gone(HWND dlg);

/* Whether a dialog's procedure is 16-bit: a #32770 window's own procedure
   is ours, so its procedure, not its window, decides how a pointer in a
   message to it must be spelled. */
int dlg_proc_is16(HWND hwnd);

/*
 * **A DIALOG BUILT BY ITS CALLER RATHER THAN FROM A TEMPLATE.**
 *
 * `dlg_open` creates the window and returns it; the caller then makes
 * its controls with ordinary CreateWindow calls, and `dlg_run` sends
 * WM_INITDIALOG and does not come back until EndDialog. `cw` and `ch`
 * are the CLIENT size, because that is the one the contents are laid out
 * in - the window is grown to fit it.
 *
 * MessageBox is built this way and so is Program Manager's Run dialog,
 * for the same reason: the size depends on what goes in, and native code
 * has no resource file to keep a template in. The machinery underneath
 * is the same either way.
 */
HWND dlg_open(const char *caption, int cw, int ch, HWND owner,
              DLGPROC proc);
int  dlg_run(HWND dlg, LPARAM param);

/* ---- reaching into one --------------------------------------------- */

HWND    GetDlgItem(HWND dlg, int id);
int     GetDlgCtrlID(HWND ctl);
LRESULT SendDlgItemMessage(HWND dlg, int id, UINT msg, WPARAM wp,
                           LPARAM lp);
BOOL    SetDlgItemText(HWND dlg, int id, const char *text);
int     GetDlgItemText(HWND dlg, int id, char *buf, int max);
BOOL    SetDlgItemInt(HWND dlg, int id, UINT value, BOOL sign);
UINT    GetDlgItemInt(HWND dlg, int id, BOOL *translated, BOOL sign);
BOOL    CheckDlgButton(HWND dlg, int id, UINT check);
UINT    IsDlgButtonChecked(HWND dlg, int id);
BOOL    CheckRadioButton(HWND dlg, int first, int last, int check);
HWND    GetNextDlgTabItem(HWND dlg, HWND ctl, BOOL previous);
HWND    GetNextDlgGroupItem(HWND dlg, HWND ctl, BOOL previous);

/*
 * Dialog units into pixels. Horizontal units are quarters of the average
 * character width and vertical ones eighths of its height, which is what
 * makes a template independent of the font it is laid out in.
 */
BOOL    MapDialogRect(HWND dlg, RECT *r);
DWORD   GetDialogBaseUnits(void);

/*
 * Whether this message belongs to the dialog's own keyboard handling -
 * Tab, Enter and Escape. A modeless dialog's owner calls this from its
 * message loop; the modal loop in dialog.c calls it itself.
 */
BOOL    IsDialogMessage(HWND dlg, MSG *msg);

/*
 * Filling a list box from the disk, which is what USER did for the four
 * applications that draw their own File Open dialog. `spec` is MODIFIED
 * in place: the directory part is consumed and what comes back is the
 * file specification alone.
 *
 * DlgDirSelect's return value says WHICH KIND of thing was selected -
 * TRUE for a directory or a drive, FALSE for a file - and not whether it
 * worked.
 */
int     DlgDirList(HWND dlg, char *spec, int idList, int idPath,
                   UINT filetype);
BOOL    DlgDirSelect(HWND dlg, char *out, int idList);

#endif
