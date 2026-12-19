/*
 * commdlg.c - the common File Open and File Save dialogs.
 *
 * Milestone 16.17, and it is the single entry point the most of the
 * twenty-four shipped applications import and could not get:
 * GetOpenFileName is wanted by thirteen of them and GetSaveFileName by
 * ten. See "The list that chooses the work could not name half of it".
 *
 * **16.16 WAS THE PREREQUISITE FOR THIS AND WAS NOT CHOSEN AS ONE**, which
 * is the pleasant part. 16.16 picked the list box and the combo box by
 * decoding every DIALOG resource the twenty-four carry and counting
 * control classes; a File Open dialog is a list box of files, a list box
 * of directories, a combo box of drives, a combo box of filters and an
 * edit control. The measurement that chose the controls and the
 * measurement that chose this milestone agree without having been asked.
 *
 * **IT IS BUILT BY HAND RATHER THAN FROM A TEMPLATE**, the way MessageBox
 * and Program Manager's Run dialog are, and for the same reason: the
 * real COMMDLG.DLL kept its templates in its own resources and we have
 * no COMMDLG.DLL. The machinery underneath is identical either way -
 * dlg_open, a control per item, dlg_run - which is what "a control is a
 * window" bought in 16.8.
 *
 * **AND IT READS THE REAL VFS.** Every name in the list came off a FAT
 * or NTFS volume through `ata.c`, exactly as File Manager's do. A file
 * dialog listing invented names would be a picture of a file dialog.
 *
 * The metrics are CHOSEN rather than measured - there is no capture of
 * the 3.11 File Open dialog on hand - and belong under "Fidelity: still
 * unverified" with the rest of the dialog geometry. The LAYOUT is not a
 * guess: the SDK documents where each control sits relative to the
 * others, and this is that arrangement.
 */

#include "user.h"
#include "window.h"
#include "gdi.h"
#include "font.h"
#include "control.h"
#include "dialog.h"
#include "commdlg.h"
#include "vfs.h"
#include "serial.h"
#include "win16.h"
#include "seg.h"

/* ------------------------------------------------------------------ */
/* Paths, without a libc                                              */
/* ------------------------------------------------------------------ */

static int slen(const char *s)
{
    int n = 0;

    while (s && s[n]) n++;
    return n;
}

static void scopy(char *dst, const char *src, int max)
{
    int i = 0;

    if (max <= 0) return;
    while (src && src[i] && i < max - 1) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

static char upper(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
}

static int same_nocase(const char *a, const char *b)
{
    while (*a && upper(*a) == upper(*b)) { a++; b++; }
    return upper(*a) == upper(*b);
}

/*
 * **A DOS WILDCARD IS NOT A GLOB**, and the rule now lives in vfs.c
 * because it has two callers: this dialog and DlgDirList, which is the
 * same listing offered to a program that wants to draw its own. See
 * `vfs_match_dos`, which is where the argument for matching the name and
 * the extension separately is written down.
 */
static int match_pattern(const char *pat, const char *name)
{
    /* **AND A FILTER MAY BE A LIST**, "*.TXT;*.DOC", which 3.1's own
       COMMDLG took: a name is shown when any of them matches it. */
    char one[16];
    int k;

    while (*pat) {
        for (k = 0; *pat && *pat != ';'; pat++)
            if (k < (int)sizeof(one) - 1) one[k++] = *pat;
        one[k] = 0;
        if (*pat == ';') pat++;
        if (one[0] && vfs_match_dos(one, name)) return 1;
    }
    return 0;
}

/* The last backslash, or -1. */
static int last_slash(const char *p)
{
    int i, last = -1;

    for (i = 0; p[i]; i++) if (p[i] == '\\') last = i;
    return last;
}

/* ------------------------------------------------------------------ */
/* The dialog's state                                                 */
/* ------------------------------------------------------------------ */

/*
 * **COMMDLG'S OWN CONTROL IDS**, out of the SDK's dlgs.h, because a
 * program's hook procedure addresses the controls by them: Recorder's
 * reads the File Name field as edt1 and selects its text there (17.9).
 * Our own numbers had matched only for edt1.
 */
#define IDC_NAME    0x0480          /* edt1, the edit control */
#define IDC_FILES   0x0460          /* lst1, the list of files */
#define IDC_DIRS    0x0461          /* lst2, the list of directories */
#define IDC_TYPE    0x0470          /* cmb1, the filter combo */
#define IDC_DRIVE   0x0471          /* cmb2, the drive combo */
#define IDC_PATH    0x0440          /* stc1, the static showing where */

/*
 * **A PROGRAM'S HOOK PROCEDURE**, OFN_ENABLEHOOK's lpfnHook, set by the
 * Win16 entry point around one call and cleared after it - one file
 * dialog is ever open. It sees every message before the dialog does
 * and a TRUE answer means it handled it; WM_INITDIALOG reaches it after
 * the dialog has set itself up, with the caller's own OPENFILENAME as
 * lParam. That is the 3.1 contract, and Recorder's Save As is a hook:
 * without one being called it read an empty name and saved nothing.
 */
DWORD g_ofn_hook16;
DWORD g_ofn_lp16;

/*
 * **AND A PROGRAM'S OWN TEMPLATE**, OFN_ENABLETEMPLATE's hInstance and
 * lpTemplateName, set around one call the same way. The dialog is then
 * built out of the PROGRAM's resource rather than here: COMMDLG's own
 * controls at their own ids, and whatever the program added beside
 * them. TERMINAL.EXE adds a Host File field to its binary transfers and
 * its hook reads that field back on OK - so built here, without it, the
 * hook read an empty name and called every name invalid (17.9). A
 * template named by number has a NULL name.
 */
/* Or a template already in memory, Win16's layout - what Win32s's
   COMDLG32 hands over after converting a program's own (w32misc.c). */
const uint8_t *g_ofn_tmpl_mem;
uint32_t       g_ofn_tmpl_len;
WORD        g_ofn_tmpl_inst;
WORD        g_ofn_tmpl_id;
const char *g_ofn_tmpl_name;
int         g_ofn_hide_readonly;
/* A program's Open that did not ask for OFN_FILEMUSTEXIST takes any name,
   as 3.1's did: Photoshop 3's plug-in directory chooser is an Open whose
   name is never a file. The shell's own dialogs leave it clear. */
int         g_ofn_any_name;

#define OFN_PATH_MAX 128
#define OFN_PATTERNS 8

struct ofn_state {
    HWND  dlg;
    int   save;                         /* Save As rather than Open */
    char  dir[OFN_PATH_MAX];            /* "C:\" or "C:\SUB" */
    char  pattern[48];                  /* the pattern in force */
    char  initname[16];                 /* lpstrFile's name, for the field */
    char  result[OFN_PATH_MAX];         /* what OK produced */
    char  defext[4];                    /* lpstrDefExt, or empty */
    int   done;
    int   tmpl;                         /* built from a program's template */
    const char *caption;                /* lpstrTitle, for a template */

    /* The filter, split into what to show and what to match. Both are
       copied in, because the caller's far pointer is a Win16 one and
       these have to outlive the conversion. */
    int   nfilter;
    char  label[OFN_PATTERNS][40];
    char  spec[OFN_PATTERNS][48];
};

static struct ofn_state g_ofn;

/* ------------------------------------------------------------------ */

/* "C:\SUB" and "FILE.TXT" into "C:\SUB\FILE.TXT". */
static void join(char *out, int max, const char *dir, const char *name)
{
    int n = 0, i;

    for (i = 0; dir[i] && n < max - 1; i++) out[n++] = dir[i];
    if (n > 0 && out[n - 1] != '\\' && n < max - 1) out[n++] = '\\';
    for (i = 0; name[i] && n < max - 1; i++) out[n++] = name[i];
    out[n] = 0;
}

/*
 * Fill both lists from the directory in force. The two are separate
 * controls because 3.x showed them separately, and a directory in the
 * file list is what a program then has to filter back out.
 */
static void fill_lists(struct ofn_state *st)
{
    HWND files = GetDlgItem(st->dlg, IDC_FILES);
    HWND dirs  = GetDlgItem(st->dlg, IDC_DIRS);
    struct vfs_dirent e;
    char entry[VFS_NAME_LEN + 4];
    int i;

    listbox_reset(files);
    listbox_reset(dirs);

    /*
     * **THE PARENT IS AN ENTRY IN THE LIST, NOT A BUTTON.** `[..]` is
     * how 3.x let you go up, and it is only offered when there is
     * somewhere to go: the root of a drive has no parent, and an
     * entry that navigates nowhere is worse than none.
     */
    if (last_slash(st->dir) > 2) listbox_add(dirs, "[..]");

    for (i = 0; i < 512; i++) {
        if (vfs_readdir(st->dir, i, &e) != 0) break;
        if (e.attr & (VFS_ATTR_VOLUME | VFS_ATTR_HIDDEN | VFS_ATTR_SYSTEM))
            continue;
        if (e.name[0] == '.') continue;        /* . and .. are ours to make */

        if (e.attr & VFS_ATTR_DIRECTORY) {
            int n = 0, j;

            entry[n++] = '[';
            for (j = 0; e.name[j] && n < (int)sizeof(entry) - 2; j++)
                entry[n++] = (char)(e.name[j] >= 'A' && e.name[j] <= 'Z'
                                    ? e.name[j] + 32 : e.name[j]);
            entry[n++] = ']';
            entry[n] = 0;
            listbox_add(dirs, entry);
        } else if (match_pattern(st->pattern, e.name)) {
            int j;

            for (j = 0; e.name[j]; j++)
                entry[j] = (char)(e.name[j] >= 'A' && e.name[j] <= 'Z'
                                  ? e.name[j] + 32 : e.name[j]);
            entry[j] = 0;
            listbox_add(files, entry);
        }
    }

    /* The path above the lists, which is the only thing that says where
       the names came from. 3.x showed it lower-cased, as it did the
       names. */
    {
        char shown[OFN_PATH_MAX];
        int j;

        for (j = 0; st->dir[j] && j < OFN_PATH_MAX - 1; j++)
            shown[j] = (char)(st->dir[j] >= 'A' && st->dir[j] <= 'Z'
                              ? st->dir[j] + 32 : st->dir[j]);
        shown[j] = 0;
        SetDlgItemText(st->dlg, IDC_PATH, shown);
    }
}

/* Change directory, by a name out of the directory list. */
static void go_to(struct ofn_state *st, const char *entry)
{
    char name[VFS_NAME_LEN + 4];
    int n = 0, i;

    /* Strip the brackets the list shows them in. */
    for (i = 0; entry[i]; i++)
        if (entry[i] != '[' && entry[i] != ']'
            && n < (int)sizeof(name) - 1)
            name[n++] = upper(entry[i]);
    name[n] = 0;

    if (same_nocase(name, "..")) {
        int cut = last_slash(st->dir);

        if (cut > 2) st->dir[cut] = 0;
        else if (cut == 2) st->dir[3] = 0;     /* back to "C:\" */
    } else {
        char next[OFN_PATH_MAX];

        join(next, (int)sizeof(next), st->dir, name);
        scopy(st->dir, next, (int)sizeof(st->dir));
    }

    fill_lists(st);
}

/*
 * What OK means, which is not always "this is the answer".
 *
 * **A PATTERN TYPED INTO THE FIELD RE-FILTERS RATHER THAN OPENING.**
 * Typing `*.txt` and pressing Enter is how everybody narrowed a listing
 * in 1993, and a dialog that instead tried to open a file called `*.txt`
 * would be a dialog nobody could use. So would one that opened a
 * directory name as a file.
 */
static int accept_name(struct ofn_state *st)
{
    char typed[OFN_PATH_MAX];
    struct vfs_dirent e;
    int i, wild = 0;

    GetDlgItemText(st->dlg, IDC_NAME, typed, (int)sizeof(typed));
    if (!typed[0]) return 0;

    for (i = 0; typed[i]; i++)
        if (typed[i] == '*' || typed[i] == '?') wild = 1;

    if (wild) {
        int cut = last_slash(typed);

        if (cut >= 0) {
            char head[OFN_PATH_MAX];

            scopy(head, typed, cut + 1 > OFN_PATH_MAX ? OFN_PATH_MAX
                                                      : cut + 1);
            if (head[0]) scopy(st->dir, head, (int)sizeof(st->dir));
            scopy(st->pattern, typed + cut + 1, (int)sizeof(st->pattern));
        } else {
            scopy(st->pattern, typed, (int)sizeof(st->pattern));
        }
        fill_lists(st);
        return 0;
    }

    /* An absolute path is taken as given; a bare name is in the
       directory the dialog is showing. */
    if (typed[1] == ':' || typed[0] == '\\')
        scopy(st->result, typed, (int)sizeof(st->result));
    else
        join(st->result, (int)sizeof(st->result), st->dir, typed);

    if (vfs_stat(st->result, &e) == 0 && (e.attr & VFS_ATTR_DIRECTORY)) {
        scopy(st->dir, st->result, (int)sizeof(st->dir));
        SetDlgItemText(st->dlg, IDC_NAME, st->pattern);
        fill_lists(st);
        return 0;
    }

    /*
     * **A NAME TYPED WITH NO EXTENSION GETS THE CALLER'S DEFAULT**, which
     * is what lpstrDefExt is documented to do and what nothing here did
     * until 17.9: CARDFILE.EXE asks for "CRD", a card file saved as
     * `t1` landed on the disk as T1, and its own File Open - which lists
     * `*.CRD` - could not see it. After the directory test, because a
     * directory called T1 is a place to go rather than a file to name;
     * and before Open's existence test, because `t1` in an Open dialog
     * means T1.CRD.
     */
    if (st->defext[0]) {
        int k, dot = -1, len;

        for (k = 0; st->result[k]; k++) {
            if (st->result[k] == '\\' || st->result[k] == ':') dot = -1;
            else if (st->result[k] == '.') dot = k;
        }
        len = k;
        if (dot < 0 && len + 1 + 3 < OFN_PATH_MAX) {
            st->result[len++] = '.';
            for (k = 0; st->defext[k]; k++) st->result[len++] = st->defext[k];
            st->result[len] = 0;
        }
    }

    /*
     * **OPEN REFUSES A NAME THAT IS NOT THERE; SAVE DOES NOT.** That is
     * the whole behavioural difference between the two dialogs, and it
     * is the reason they are one function with a flag rather than two.
     */
    if (!st->save && !g_ofn_any_name && vfs_stat(st->result, &e) != 0) {
        MessageBox(st->dlg, "File not found.", "Open", MB_OK);
        return 0;
    }

    return 1;
}

/* ------------------------------------------------------------------ */

/*
 * What goes in the two combos: the caller's filters and the volumes
 * there are. A dialog built here fills them before it runs and one
 * built from a program's template at WM_INITDIALOG, before the program's
 * hook is told, which is the order a hook expects to find them in.
 */
static void ofn_combos(struct ofn_state *st, HWND dlg)
{
    HWND cb;
    char letter;
    int i;

    cb = GetDlgItem(dlg, IDC_TYPE);
    for (i = 0; i < st->nfilter; i++) combo_add(cb, st->label[i]);
    combo_select(cb, 0);

    cb = GetDlgItem(dlg, IDC_DRIVE);
    for (letter = 'A'; letter <= 'Z'; letter++) {
        struct vfs_mount *m = vfs_by_letter(letter);
        char text[24];
        int k = 0, j;

        if (!m) continue;

        /* "c: mullionf16", the shape 3.x used. */
        text[k++] = (char)(letter + 32);
        text[k++] = ':';
        if (m->label[0]) {
            text[k++] = ' ';
            for (j = 0; m->label[j] && k < (int)sizeof(text) - 1; j++)
                text[k++] = (char)(m->label[j] >= 'A' && m->label[j] <= 'Z'
                                   ? m->label[j] + 32 : m->label[j]);
        }
        text[k] = 0;
        combo_add(cb, text);
        if (upper(st->dir[0]) == letter)
            combo_select(cb, combo_count(cb) - 1);
    }
}

static BOOL ofn_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    struct ofn_state *st = &g_ofn;

    /* A hook answers a BOOL, in AX alone - see DefDlgProc. */
    if (g_ofn_hook16 && msg != WM_INITDIALOG &&
        (WORD)win16_wndproc(g_ofn_hook16, (HANDLE16)dlg, (WORD)msg,
                            (WORD)wp, (LONG)lp))
        return TRUE;

    switch (msg) {
    case WM_INITDIALOG:
        st->dlg = dlg;
        if (st->tmpl) {
            ofn_combos(st, dlg);
            /* COMMDLG's own template carries the Read Only box as
               chx1, 1040, and OFN_HIDEREADONLY hides it - which only
               matters in a program's template, the built dialog having
               no such box. Terminal's Send Text File showed it (17.9). */
            if (g_ofn_hide_readonly && GetDlgItem(dlg, 1040))
                ShowWindow(GetDlgItem(dlg, 1040), SW_HIDE);
            if (st->caption && st->caption[0])
                SetWindowText(dlg, st->caption);
        }
        SetDlgItemText(dlg, IDC_NAME,
                       st->initname[0] ? st->initname : st->pattern);
        fill_lists(st);
        if (g_ofn_hook16)
            return (WORD)win16_wndproc(g_ofn_hook16, (HANDLE16)dlg,
                                       WM_INITDIALOG, 0,
                                       (LONG)g_ofn_lp16) != 0;
        return TRUE;

    /*
     * **COMMDLG'S OWN TEMPLATE HAS OWNER-DRAWN LISTS**, style 0x1053 -
     * the real one drew a folder beside each directory - so a dialog
     * built from a program's copy of that template draws nothing in
     * them until this does. The text is the item's own, which is what
     * the lists this file builds show; the folder pictures are artwork
     * in COMMDLG.DLL and are not drawn.
     */
    case WM_DRAWITEM: {
        const DRAWITEMSTRUCT *d =
            (const DRAWITEMSTRUCT *)seg_pointer((uint32_t)lp);
        char text[OFN_PATH_MAX];
        RECT r;
        HBRUSH b;
        int sel;

        if (!d || (d->CtlID != IDC_FILES && d->CtlID != IDC_DIRS))
            return FALSE;
        if ((int)(int16_t)d->itemID < 0) return TRUE;
        r = d->rcItem;
        sel = (d->itemState & ODS_SELECTED) != 0;
        b = CreateSolidBrush(wm_syscolor(sel ? COLOR_HIGHLIGHT
                                             : COLOR_WINDOW));
        if (b) { FillRect(d->hDC, &r, b); DeleteObject(b); }
        text[0] = 0;
        listbox_text(d->hwndItem, (int)d->itemID, text, (int)sizeof(text));
        SetBkMode(d->hDC, TRANSPARENT);
        SetTextColor(d->hDC, wm_syscolor(sel ? COLOR_HIGHLIGHTTEXT
                                             : COLOR_WINDOWTEXT));
        TextOut(d->hDC, r.left + 2, r.top, text, slen(text));
        if (d->itemState & ODS_FOCUS) DrawFocusRect(d->hDC, &r);
        return TRUE;
    }

    case WM_COMMAND: {
        int id   = (int)wp;
        int code = (int)HIWORD((DWORD)lp);
        char buf[OFN_PATH_MAX];

        switch (id) {
        case IDOK:
            if (accept_name(st)) { st->done = 1; EndDialog(dlg, IDOK); }
            return TRUE;

        case IDCANCEL:
            EndDialog(dlg, IDCANCEL);
            return TRUE;

        case IDC_FILES:
            if (code == LBN_SELCHANGE) {
                int sel = listbox_cursel(GetDlgItem(dlg, IDC_FILES));

                if (sel >= 0) {
                    listbox_text(GetDlgItem(dlg, IDC_FILES), sel,
                                 buf, (int)sizeof(buf));
                    SetDlgItemText(dlg, IDC_NAME, buf);
                }
            } else if (code == LBN_DBLCLK) {
                /* **A DOUBLE CLICK IS A SELECTION AND AN OK**, which is
                   what everybody expects of a file list and what a
                   single click deliberately is not. */
                if (accept_name(st)) { st->done = 1; EndDialog(dlg, IDOK); }
            }
            return TRUE;

        case IDC_DIRS:
            if (code == LBN_DBLCLK) {
                int sel = listbox_cursel(GetDlgItem(dlg, IDC_DIRS));

                if (sel >= 0) {
                    listbox_text(GetDlgItem(dlg, IDC_DIRS), sel,
                                 buf, (int)sizeof(buf));
                    go_to(st, buf);
                }
            }
            return TRUE;

        case IDC_TYPE:
            if (code == CBN_SELCHANGE) {
                int sel = combo_cursel(GetDlgItem(dlg, IDC_TYPE));

                if (sel >= 0 && sel < st->nfilter) {
                    scopy(st->pattern, st->spec[sel],
                          (int)sizeof(st->pattern));
                    SetDlgItemText(dlg, IDC_NAME, st->pattern);
                    fill_lists(st);
                }
            }
            return TRUE;

        case IDC_DRIVE:
            if (code == CBN_SELCHANGE) {
                HWND cb = GetDlgItem(dlg, IDC_DRIVE);
                int sel = combo_cursel(cb);

                if (sel >= 0) {
                    char item[40];

                    if (combo_text(cb, item, (int)sizeof(item)) > 0) {
                        st->dir[0] = upper(item[0]);
                        st->dir[1] = ':';
                        st->dir[2] = '\\';
                        st->dir[3] = 0;
                        fill_lists(st);
                    }
                }
            }
            return TRUE;
        }
        return FALSE;
    }
    }

    return FALSE;
}

/* ------------------------------------------------------------------ */
/* Laying it out                                                      */
/* ------------------------------------------------------------------ */

#define OFN_MARGIN   10
#define OFN_ROW      (FONT_HEIGHT + 8)
#define OFN_LABEL    13
#define OFN_COL      140            /* the width of each list */
#define OFN_LIST_H   96
#define OFN_BTN_W    56
#define OFN_BTN_H    22
#define OFN_GAP      10

struct item {
    const char *cls;
    const char *text;
    DWORD       style;
    int         x, y, w, h, id;
};

/*
 * Split the caller's filter, which is pairs of NUL-terminated strings
 * ended by an empty one:
 *
 *     "Text Files (*.TXT)\0*.TXT\0All Files (*.*)\0*.*\0\0"
 *
 * **THE PAIRS ARE WHAT MAKES IT UNREADABLE AS A C STRING**, and that is
 * the point of the format rather than an accident: the label is for the
 * person and the specification is for the machine, and neither is
 * derivable from the other. A parser that reads to the first NUL gets
 * the label and nothing to match with.
 */
static void split_filter(struct ofn_state *st, const char *filter)
{
    st->nfilter = 0;

    while (filter && filter[0] && st->nfilter < OFN_PATTERNS) {
        int n = st->nfilter;

        scopy(st->label[n], filter, (int)sizeof(st->label[n]));
        filter += slen(filter) + 1;
        if (!filter[0]) break;              /* a label with no pattern */
        scopy(st->spec[n], filter, (int)sizeof(st->spec[n]));
        filter += slen(filter) + 1;
        st->nfilter++;
    }

    if (st->nfilter == 0) {
        scopy(st->label[0], "All Files (*.*)", (int)sizeof(st->label[0]));
        scopy(st->spec[0], "*.*", (int)sizeof(st->spec[0]));
        st->nfilter = 1;
    }
}

/*
 * The native door. A caller inside this kernel has no far pointer to
 * hand over, exactly as it has none for a list box - see control.h.
 * `path` carries the initial directory in and the answer out.
 */
int file_dialog(HWND owner, const char *caption, const char *filter,
                char *path, int max, int save)
{
    return file_dialog_ext(owner, caption, filter, NULL, path, max, save);
}

int file_dialog_ext(HWND owner, const char *caption, const char *filter,
                    const char *defext, char *path, int max, int save)
{
    struct ofn_state *st = &g_ofn;
    struct item item[16];
    HWND dlg;
    int n = 0, i, y, right, answer;
    char letter;

    /* ---- where to start ---------------------------------------- */

    /* Three letters at most, the way an 8.3 name has room for. */
    st->defext[0] = 0;
    if (defext && defext[0] != '.') {
        for (i = 0; defext[i] && i < 3; i++) st->defext[i] = defext[i];
        st->defext[i] = 0;
    }

    st->save = save;
    st->done = 0;
    st->result[0] = 0;
    split_filter(st, filter);
    scopy(st->pattern, st->spec[0], (int)sizeof(st->pattern));

    /*
     * **lpstrFile IS A FILE, NOT A DIRECTORY**, unless it names one.
     * PIFEDIT.EXE's Save As hands back the full path of the file it has
     * open - "C:\S.PIF" - and that was taken whole as the directory to
     * list, so the next name typed was saved as "C:\S.PIF\S.PIF" and
     * refused. The directory is what comes before the last separator and
     * the name after it goes in the File Name field, which is what the
     * buffer carrying a name IN is for. A bare name with no drive keeps
     * the default directory and still fills the field. A wildcard is a
     * filter rather than a name and is left to the pattern.
     */
    st->dir[0] = 0;
    st->initname[0] = 0;
    if (path && path[0]) {
        struct vfs_dirent pe;
        int cut = last_slash(path), w = 0;

        if (cut < 0 && path[1] == ':') cut = 1;
        for (i = cut + 1; path[i]; i++)
            if (path[i] == '*' || path[i] == '?') w = 1;

        if (path[1] == ':' && vfs_stat(path, &pe) == 0
            && (pe.attr & VFS_ATTR_DIRECTORY)) {
            scopy(st->dir, path, (int)sizeof(st->dir));
        } else {
            if (path[1] == ':' && cut >= 1) {
                /* "C:\SUB\X" keeps "C:\SUB"; "C:\X" and "C:X" keep the
                   root, which is "C:\" with its backslash. */
                scopy(st->dir, path, (int)sizeof(st->dir));
                if (cut <= 2) { st->dir[2] = '\\'; st->dir[3] = 0; }
                else          st->dir[cut] = 0;
            }
            if (!w) scopy(st->initname, path + cut + 1,
                          (int)sizeof(st->initname));
            else    scopy(st->pattern, path + cut + 1,
                          (int)sizeof(st->pattern));
        }
    }

    if (!st->dir[0]) {
        /* The first volume there is, which is what a program with no
           opinion should be shown. */
        for (letter = 'A'; letter <= 'Z'; letter++)
            if (vfs_by_letter(letter)) break;
        if (letter > 'Z') {
            kprintf("dlg: a file dialog with no volume mounted\n");
            return 0;
        }
        st->dir[0] = letter; st->dir[1] = ':';
        st->dir[2] = '\\';  st->dir[3] = 0;
    }

    /* ---- a program's own template ----------------------------- */

    st->tmpl = 0;
    st->caption = caption;
    if (g_ofn_tmpl_inst || g_ofn_tmpl_mem) {
        st->tmpl = 1;
        if (g_ofn_tmpl_mem)
            answer = dlg_box_mem(0, g_ofn_tmpl_mem, g_ofn_tmpl_len, owner, ofn_proc, 0);
        else
            answer = DialogBoxParam(g_ofn_tmpl_inst, g_ofn_tmpl_id,
                                    g_ofn_tmpl_name, owner, ofn_proc, 0);
        st->tmpl = 0;
        if (answer == -1)
            kprintf("dlg: the program's file dialog template would not "
                    "build\n");
        if (answer != IDOK || !st->done) return 0;
        scopy(path, st->result, max);
        return 1;
    }

    /* ---- the controls ------------------------------------------ */

    y = OFN_MARGIN;

    item[n].cls = "STATIC"; item[n].text = "File &Name:";
    item[n].style = SS_LEFT;
    item[n].x = OFN_MARGIN; item[n].y = y;
    item[n].w = OFN_COL; item[n].h = OFN_LABEL; item[n].id = -1; n++;

    item[n].cls = "STATIC"; item[n].text = "&Directories:";
    item[n].style = SS_LEFT;
    item[n].x = OFN_MARGIN + OFN_COL + OFN_GAP; item[n].y = y;
    item[n].w = OFN_COL; item[n].h = OFN_LABEL; item[n].id = -1; n++;
    y += OFN_LABEL + 3;

    item[n].cls = "EDIT"; item[n].text = "";
    item[n].style = WS_BORDER | WS_TABSTOP | WS_GROUP | ES_AUTOHSCROLL;
    item[n].x = OFN_MARGIN; item[n].y = y;
    item[n].w = OFN_COL; item[n].h = OFN_ROW; item[n].id = IDC_NAME; n++;

    /* The path sits where the second column's edit would be: it is a
       label rather than a field, because a directory is chosen from the
       list under it and not typed twice. */
    item[n].cls = "STATIC"; item[n].text = "";
    item[n].style = SS_LEFT;
    item[n].x = OFN_MARGIN + OFN_COL + OFN_GAP;
    item[n].y = y + 4;
    item[n].w = OFN_COL; item[n].h = OFN_LABEL; item[n].id = IDC_PATH; n++;
    y += OFN_ROW + 6;

    item[n].cls = "LISTBOX"; item[n].text = "";
    item[n].style = WS_BORDER | WS_VSCROLL | WS_TABSTOP | LBS_NOTIFY;
    item[n].x = OFN_MARGIN; item[n].y = y;
    item[n].w = OFN_COL; item[n].h = OFN_LIST_H; item[n].id = IDC_FILES; n++;

    item[n].cls = "LISTBOX"; item[n].text = "";
    item[n].style = WS_BORDER | WS_VSCROLL | WS_TABSTOP | LBS_NOTIFY;
    item[n].x = OFN_MARGIN + OFN_COL + OFN_GAP; item[n].y = y;
    item[n].w = OFN_COL; item[n].h = OFN_LIST_H; item[n].id = IDC_DIRS; n++;
    y += OFN_LIST_H + OFN_GAP;

    item[n].cls = "STATIC"; item[n].text = "List Files of &Type:";
    item[n].style = SS_LEFT;
    item[n].x = OFN_MARGIN; item[n].y = y;
    item[n].w = OFN_COL; item[n].h = OFN_LABEL; item[n].id = -1; n++;

    item[n].cls = "STATIC"; item[n].text = "Dri&ves:";
    item[n].style = SS_LEFT;
    item[n].x = OFN_MARGIN + OFN_COL + OFN_GAP; item[n].y = y;
    item[n].w = OFN_COL; item[n].h = OFN_LABEL; item[n].id = -1; n++;
    y += OFN_LABEL + 3;

    item[n].cls = "COMBOBOX"; item[n].text = "";
    item[n].style = CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP | WS_GROUP;
    item[n].x = OFN_MARGIN; item[n].y = y;
    item[n].w = OFN_COL; item[n].h = OFN_ROW + 60; item[n].id = IDC_TYPE; n++;

    item[n].cls = "COMBOBOX"; item[n].text = "";
    item[n].style = CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP;
    item[n].x = OFN_MARGIN + OFN_COL + OFN_GAP; item[n].y = y;
    item[n].w = OFN_COL; item[n].h = OFN_ROW + 60; item[n].id = IDC_DRIVE; n++;

    /* The buttons, in their own column down the right. */
    right = OFN_MARGIN + OFN_COL * 2 + OFN_GAP * 2;

    item[n].cls = "BUTTON"; item[n].text = save ? "OK" : "OK";
    item[n].style = BS_DEFPUSHBUTTON | WS_TABSTOP | WS_GROUP;
    item[n].x = right; item[n].y = OFN_MARGIN + OFN_LABEL + 3;
    item[n].w = OFN_BTN_W; item[n].h = OFN_BTN_H; item[n].id = IDOK; n++;

    item[n].cls = "BUTTON"; item[n].text = "Cancel";
    item[n].style = BS_PUSHBUTTON | WS_TABSTOP;
    item[n].x = right;
    item[n].y = OFN_MARGIN + OFN_LABEL + 3 + OFN_BTN_H + 8;
    item[n].w = OFN_BTN_W; item[n].h = OFN_BTN_H; item[n].id = IDCANCEL; n++;

    y += OFN_ROW + OFN_MARGIN;

    dlg = dlg_open(caption && caption[0] ? caption
                                         : (save ? "Save As" : "Open"),
                   right + OFN_BTN_W + OFN_MARGIN, y, owner, ofn_proc);
    if (!dlg) return 0;

    for (i = 0; i < n; i++)
        CreateWindow(item[i].cls, item[i].text,
                     item[i].style | WS_CHILD | WS_VISIBLE,
                     item[i].x, item[i].y, item[i].w, item[i].h,
                     dlg, (HMENU)(UINT)(item[i].id < 0 ? 0xFFFF
                                                       : item[i].id),
                     0, NULL);

    ofn_combos(st, dlg);

    answer = dlg_run(dlg, 0);

    if (answer != IDOK || !st->done) return 0;

    scopy(path, st->result, max);
    return 1;
}

/* ------------------------------------------------------------------ */
/* What a 16-bit caller gets                                          */
/* ------------------------------------------------------------------ */

/*
 * **THE ERROR IS A GLOBAL AND THAT IS THE INTERFACE.** GetOpenFileName
 * answers FALSE both for "the user pressed Cancel" and for "the
 * structure was wrong", and CommDlgExtendedError is how a program tells
 * them apart - zero meaning the first. A caller that does not ask gets
 * the ordinary Cancel behaviour, which is what every program of the era
 * did with it.
 */
static DWORD g_cdlg_error;

DWORD commdlg_error(void)
{
    return g_cdlg_error;
}

void commdlg_set_error(DWORD e)
{
    g_cdlg_error = e;
}

/*
 * GetFileTitle: the part of a path a person would call the file. It is
 * separate from the dialog because a program calls it on a name it got
 * from somewhere else - a command line, a dropped file - and it is in
 * COMMDLG because that is where Microsoft put it.
 */
int file_title(const char *path, char *out, int max)
{
    int cut = last_slash(path);
    int start = cut + 1;

    if (!path || !out) return -1;
    if (start < 2 && path[1] == ':') start = 2;

    if (slen(path + start) + 1 > max) return slen(path + start) + 1;
    scopy(out, path + start, max);
    return 0;
}
