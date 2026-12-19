#ifndef WIN311_COMMDLG_H
#define WIN311_COMMDLG_H

#include "types.h"
#include "user.h"

/*
 * COMMDLG: the dialogs every application shared rather than wrote.
 * See commdlg.c.
 *
 * **THE FILE DIALOG IS THE MOST-WANTED ENTRY POINT THIS KERNEL LACKED**,
 * by the measurement that chooses these milestones: thirteen of the
 * twenty-four shipped applications import GetOpenFileName and ten import
 * GetSaveFileName. It is also what 16.16's list box and combo box turned
 * out to be for.
 */

/*
 * The native door, on exactly the terms listbox.c's and combo.c's are: a
 * caller inside this kernel has no far pointer to hand over. `path`
 * carries an initial directory in and the chosen file out, and the
 * answer is non-zero when the user chose one.
 *
 * `filter` is COMMDLG's own format - pairs of NUL-terminated strings,
 * a label and a pattern each, ended by an empty one - because that is
 * what a 16-bit caller passes and two formats would be two parsers.
 */
int file_dialog(HWND owner, const char *caption, const char *filter,
                char *path, int max, int save);
/* The same, appending `defext` to a name typed without an extension -
   which is lpstrDefExt, and the one thing a 16-bit caller adds. */
extern DWORD g_ofn_hook16, g_ofn_lp16;   /* OFN_ENABLEHOOK, see commdlg.c */
extern WORD g_ofn_tmpl_inst, g_ofn_tmpl_id;  /* OFN_ENABLETEMPLATE */
extern const char *g_ofn_tmpl_name;
extern int  g_ofn_hide_readonly;                /* OFN_HIDEREADONLY */
extern int  g_ofn_any_name;                     /* no OFN_FILEMUSTEXIST */

int file_dialog_ext(HWND owner, const char *caption, const char *filter,
                    const char *defext, char *path, int max, int save);

/*
 * The part of a path a person would call the file. Separate from the
 * dialog because a program calls it on a name that came from somewhere
 * else, and in COMMDLG because that is where Microsoft put it.
 *
 * Zero on success; the buffer size needed when `max` is too small.
 */
int   file_title(const char *path, char *out, int max);

/* Why the last call failed, or zero for "the user pressed Cancel" -
   which is the ordinary outcome and is not an error. */
DWORD commdlg_error(void);
void  commdlg_set_error(DWORD e);

/* CDERR_, as the SDK numbers them. Only the ones this can produce. */
#define CDERR_STRUCTSIZE      0x0001
#define CDERR_INITIALIZATION  0x0002
#define CDERR_MEMLOCKFAILURE  0x0009

#endif
