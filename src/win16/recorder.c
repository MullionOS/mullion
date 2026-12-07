/*
 * recorder.c - Recorder, written here.
 *
 * Milestone 17.9, the fifth of its long tail. Windows' macro recorder:
 * a list of macros, each a recording of keystrokes and mouse actions
 * that can be played back from the list or from a shortcut key, kept in
 * a .REC file. The hooks that do the recording and the playing are in
 * recdll.c, for the reason that file gives; everything a person sees is
 * here.
 *
 * **EVERYTHING THAT COULD BE MEASURED WAS MEASURED OUT OF THE REAL
 * RECORDER.EXE**, by the three instruments PIF Editor used:
 *
 *   - its RESOURCES: the menu, the accelerator, the seven dialog
 *     templates, the strings and the shortcut key table, all in
 *     recorder.rc at their ids;
 *   - its CODE, disassembled, for what no resource says: the window and
 *     its list, a macro's flag word bit by bit (the Record dialog's own
 *     OK handler), which combo line means which, the list's line format,
 *     and the order a file is written in (its own Save);
 *   - and FILES IT SAVED, on this kernel, driven from the QEMU monitor
 *     one change at a time, which is where the directory entry's layout
 *     and the description block came from.
 *
 * ----------------------------------------------------------------------
 * THE FILE
 * ----------------------------------------------------------------------
 *      WORD 0x1776, WORD 6, DWORD directory, WORD macros
 *      per macro:  WORD 0x1789, the event block (recdll.c)
 *                  and if it has one, WORD 0x1492 and the description
 *      WORD 0x1969, and sixty bytes a macro:
 *          +0  the shortcut's virtual key     +1  the flags
 *          +3  the event block's length       +5  where its 0x1789 is
 *          +9  the description's length       +11 where its 0x1492 is
 *          +15 +17 the screen it was recorded on, if any mouse was
 *          +19 the name
 *
 * Saving writes a scratch file beside the target, deletes the target and
 * renames the scratch file over it - which is how the real one saves,
 * and why INT 21h learned to delete and rename in 17.9.
 *
 * ----------------------------------------------------------------------
 * WHAT IS CHOSEN HERE RATHER THAN MEASURED
 * ----------------------------------------------------------------------
 * Playback is this project's own: the real RECORDER.DLL's is a state
 * machine of several hundred instructions and what it plays is the
 * file, which is what is kept exactly. Same Application finds the
 * window by the name an event carries and Window-relative mouse
 * positions are put back against it; a window that is not there is
 * played to anyway, where the real one stops with "Playback window no
 * longer exists". The text above the Macro Events list, and what the
 * Suspended dialog's top line says, are ours. The About box has no
 * second line: the real one's string 1061 credits the people who wrote
 * that Recorder, which is not this one, so the string is left out.
 *
 * **AND A MACRO PLAYED FROM ITS SHORTCUT LETS GO OF THE KEYS THAT
 * STARTED IT** before its first event - see recdll.c - which no file
 * says the real one did.
 */

#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "recdll.h"

/* SHELL.22, which the vendor's header does not declare. */
int FAR PASCAL ShellAbout(HWND, LPSTR, LPSTR, HICON);

/* ---- the real one's ids, out of its MENU and DIALOG resources ----- */

#define IDM_MERGE       9
#define IDM_NEW         10
#define IDM_OPEN        11
#define IDM_SAVE        12
#define IDM_SAVEAS      13
#define IDM_EXIT        14
#define IDM_ABOUT       15
#define IDM_RECORD      16
#define IDM_RUN         17
#define IDM_DELETE      18
#define IDM_PROPS       20
#define IDM_HOTKEYS     21
#define IDM_PREFS       22
#define IDM_BREAK       23
#define IDM_MINIMIZE    24
#define IDM_SEARCH      33
#define IDM_CONTENTS    0xFFFF
#define IDM_HOWTOUSE    0xFFFC

#define DLG_RECORD      102
#define DLG_PREFS       112
#define DLG_PROPS       109
#define DLG_EVENTS      117
#define DLG_ERROR       114
#define DLG_ABORTED     115
#define DLG_SUSPENDED   116

#define IDC_INFO        11      /* Enable Shortcut Keys */
#define IDC_NAME        12
#define IDC_EVLIST      15
#define IDC_TEXT        17
#define IDC_DESC        18
#define IDC_KEY         19
#define IDC_SHIFT       20
#define IDC_CTRL        21
#define IDC_ALT         22
#define IDC_SPEED       36
#define IDC_LOOP        37
#define IDC_TO          40
#define IDC_RELATIVE    41
#define IDC_MOUSE       42
#define IDC_SAVE        45
#define IDC_RESUME      46
#define IDC_CANCEL      47

#define IDC_LIST        60      /* the main window's list, as created */

/* ---- strings ------------------------------------------------------ */

#define S_EVENT         500     /* 500 to 510, the messages by name */
#define S_FILTER        511
#define S_SAVEAS        512
#define S_MERGE         513
#define S_OPEN          514
#define S_ERROR         1000
#define S_RECORDER      1003
#define S_WARNING       1004
#define S_DELETEQ       1005
#define S_IGNORED       1006
#define S_DUPNAMES      1009
#define S_CHANGED       1011
#define S_SAME          1012
#define S_ANY           1013
#define S_FAST          1014
#define S_RECSPEED      1015
#define S_EVERYTHING    1016
#define S_CLICKS        1017
#define S_WINDOW        1019
#define S_SCREEN        1020
#define S_UNTITLED      1021
#define S_CTRL          1022
#define S_SHIFT         1023
#define S_ALT           1024
#define S_IGNOREMOUSE   1026
#define S_DUPKEYS       1033
#define S_KEYCLEARED    1034
#define S_EVMOUSE       1035
#define S_EVKEY         1036
#define S_DELETEMACRO   1039
#define S_WRONGSCREEN   1050
#define S_RIGHTSCREEN   1051
#define S_NOMOUSE       1052
#define S_EXISTS        1056
#define S_USAGE         1057
#define S_NOMEM         2000
#define S_VERSION       2006
#define S_NESTED        2011
#define S_DAMAGED       2012
#define S_BADKEY        2014
#define S_KEYUSED       2015
#define S_NEEDNAME      2017
#define S_BADCHARS      3000
#define S_CANTCREATE    3001
#define S_CANTWRITE     3002
#define S_CANTOPEN      3003
#define S_CANTREAD      3004
#define S_NOSUCHKEY     3005
#define S_BADPARAM      3006
#define S_FILEDAMAGED   3007
#define S_NOFILE        3008
#define S_NOTFOUND      3009
#define S_NOTREC        3010
#define S_NAMEUSED      3011

/* ---- the file's own numbers ---------------------------------------- */

#define REC_MAGIC       0x1776
#define REC_VERSION     6
#define BLOCK_MAGIC     0x1789
#define DESC_MAGIC      0x1492
#define DIR_MAGIC       0x1969
#define ENTRY_SIZE      60
#define NAME_SIZE       41

#define MAX_MACROS      64

struct macro {
    char    name[NAME_SIZE];
    BYTE    vk;                 /* the shortcut's key, 0 for none */
    WORD    flags;              /* REC_SHIFT ... REC_F_LOOP */
    HGLOBAL ev;                 /* the event block */
    WORD    evlen;
    HGLOBAL desc;               /* the description, NUL included */
    WORD    desclen;
    WORD    scrw, scrh;         /* the screen, when it has mouse events */
};

static HINSTANCE g_inst;
static HWND     g_main;
static HWND     g_list;

static struct macro g_m[MAX_MACROS];
static int      g_n;
static char     g_file[144];    /* "" for (Untitled) */
static BOOL     g_dirty;

static BOOL     g_opt_break = TRUE;
static BOOL     g_opt_hot = TRUE;
static BOOL     g_opt_min = TRUE;

/* The defaults Preferences sets: [Recorder] in WIN.INI, read the way
   the real one reads it - playback= with 0x58 when there is none,
   record= with nothing. */
static WORD     g_pref;
static WORD     g_pref_mouse;

/* The macro being recorded, between the Record dialog and its end. */
static struct macro g_new;
static WORD     g_new_mouse;
static BOOL     g_recording;
static BOOL     g_props_mode;   /* the Record dialog's procedure, as Properties */
static int      g_props_at;
static int      g_events_at;
static int      g_played;       /* the macro playing, for its error box */

/* ---- small helpers ------------------------------------------------- */

static void str(int id, char *buf, int size, const char *dflt)
{
    if (LoadString(g_inst, id, buf, size) <= 0) lstrcpy(buf, (LPSTR)dflt);
}

static int box(int id, UINT flags, const char *arg)
{
    char fmt[300], text[400], cap[40];

    str(id, fmt, sizeof fmt, "");
    if (arg) sprintf(text, fmt, arg);
    else     lstrcpy(text, fmt);
    str((flags & MB_ICONEXCLAMATION) ? S_WARNING : S_RECORDER,
        cap, sizeof cap, "Recorder");
    return MessageBox(g_main, text, cap, flags);
}

static void file_title(char *out)
{
    char *p = g_file;
    int i;

    for (i = 0; g_file[i]; i++)
        if (g_file[i] == '\\' || g_file[i] == ':') p = g_file + i + 1;
    if (*p) {
        lstrcpy(out, p);
        AnsiUpper(out);
    } else {
        str(S_UNTITLED, out, 40, "(Untitled)");
    }
}

static void retitle(void)
{
    char pre[40], name[40], out[90];

    str(S_RECORDER, pre, sizeof pre, "Recorder");
    file_title(name);
    sprintf(out, "%s - %s", pre, name);
    SetWindowText(g_main, out);
}

static int lbsel(void)
{
    int i = (int)SendMessage(g_list, LB_GETCURSEL, 0, 0L);

    return (i < 0 || i >= g_n) ? -1 : i;
}

/* ---- the shortcut key table, RCDATA 4 ------------------------------ */

static char     g_keys[300];
static int      g_keylen;

static void keys_load(void)
{
    HRSRC r = FindResource(g_inst, MAKEINTRESOURCE(4), RT_RCDATA);
    HGLOBAL h;
    LPSTR p;
    int n;

    g_keylen = 0;
    if (!r || !(h = LoadResource(g_inst, r))) return;
    p = LockResource(h);
    /*
     * The table ends where an entry would begin with a NUL, which is how
     * the real one walks it - it imports no SizeofResource, and the
     * resource's own length is rounded up to its alignment anyway.
     */
    n = 0;
    if (p)
        while (n < (int)sizeof(g_keys) - 1 && (p[n] || (n && p[n - 1])))
            g_keys[n] = p[n], n++;
    g_keylen = n;
    g_keys[n] = 0;
    UnlockResource(h);
    FreeResource(h);
}

/* Walk the table: each entry is a name, its key in one byte, and a NUL.
   Calls back with the name (NUL in place of the key) and the key. */
static int key_next(int at, char *name, BYTE *vk)
{
    int n = 0;

    if (at >= g_keylen || !g_keys[at]) return -1;
    while (at < g_keylen && g_keys[at]) name[n++] = g_keys[at++];
    if (n < 1) return -1;
    *vk = (BYTE)name[n - 1];
    name[n - 1] = 0;
    return at + 1;
}

static void key_name(BYTE vk, char *out)
{
    char nm[24];
    BYTE k;
    int at = 0;

    while ((at = key_next(at, nm, &k)) >= 0)
        if (k == vk) { lstrcpy(out, nm); return; }
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) {
        out[0] = (char)vk;
        out[1] = 0;
        return;
    }
    out[0] = (char)vk;
    out[1] = 0;
}

/* What is typed into the shortcut combo, as a virtual key: 0 for
   nothing, or a string id saying why it is not one. */
static int key_parse(const char *in, BYTE *vk)
{
    char s[40], nm[24];
    BYTE k;
    int at = 0, i, n;

    while (*in == ' ') in++;
    lstrcpy(s, (LPSTR)in);
    n = lstrlen(s);
    while (n && s[n - 1] == ' ') s[--n] = 0;
    *vk = 0;
    if (!n) return 0;

    for (i = 0; i < n; i++)
        if (s[i] == '%' || s[i] == '*' || s[i] == '^') return S_BADCHARS;

    while ((at = key_next(at, nm, &k)) >= 0)
        if (!lstrcmpi(nm, s)) { *vk = k; return 0; }

    if (n == 1) {
        int c = s[0];

        if (c >= 'a' && c <= 'z') c -= 32;
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
            *vk = (BYTE)c;
            return 0;
        }
        i = VkKeyScan(c) & 0xFF;
        if (i != 0xFF && i) { *vk = (BYTE)i; return 0; }
    }
    return S_BADKEY;
}

/* "ctrl+shift+alt+key", the real one's own line format (17.9). */
static void shortcut_text(const struct macro *m, char *out)
{
    char t[24];

    out[0] = 0;
    if (!m->vk) return;
    if (m->flags & REC_CTRL) {
        str(S_CTRL, t, sizeof t, "ctrl");
        lstrcat(out, t);
    }
    if (m->flags & REC_SHIFT) {
        if (out[0]) lstrcat(out, "+");
        str(S_SHIFT, t, sizeof t, "shift");
        lstrcat(out, t);
    }
    if (m->flags & REC_ALT) {
        if (out[0]) lstrcat(out, "+");
        str(S_ALT, t, sizeof t, "alt");
        lstrcat(out, t);
    }
    if (out[0]) lstrcat(out, "+");
    key_name(m->vk, t);
    lstrcat(out, t);
}

/* ---- the list, and the shortcut keys the library watches ---------- */

static void hot_update(void)
{
    WORD keys[MAX_MACROS], ids[MAX_MACROS];
    int i, n = 0;

    for (i = 0; i < g_n; i++)
        if (g_m[i].vk) {
            keys[n] = (WORD)(g_m[i].vk | ((g_m[i].flags & 7) << 8));
            ids[n] = (WORD)i;
            n++;
        }
    HotSet(g_main, keys, ids, n);
    HotEnable(g_opt_hot);
}

static void list_fill(int select)
{
    char line[100];
    int i;

    SendMessage(g_list, WM_SETREDRAW, FALSE, 0L);
    SendMessage(g_list, LB_RESETCONTENT, 0, 0L);
    for (i = 0; i < g_n; i++) {
        shortcut_text(&g_m[i], line);
        lstrcat(line, "\t");
        lstrcat(line, g_m[i].name);
        SendMessage(g_list, LB_ADDSTRING, 0, (LONG)(LPSTR)line);
    }
    if (g_n) {
        if (select < 0) select = 0;
        if (select >= g_n) select = g_n - 1;
        SendMessage(g_list, LB_SETCURSEL, select, 0L);
    }
    SendMessage(g_list, WM_SETREDRAW, TRUE, 0L);
    InvalidateRect(g_list, NULL, TRUE);
    hot_update();
}

static void macro_free(struct macro *m)
{
    if (m->ev) GlobalFree(m->ev);
    if (m->desc) GlobalFree(m->desc);
    m->ev = m->desc = 0;
}

static void macros_clear(void)
{
    int i;

    for (i = 0; i < g_n; i++) macro_free(&g_m[i]);
    g_n = 0;
}

static HGLOBAL desc_make(const char *s, WORD *len)
{
    HGLOBAL h;
    int n = lstrlen((LPSTR)s);

    *len = 0;
    if (!n) return 0;
    h = GlobalAlloc(GMEM_MOVEABLE, (DWORD)n + 1);
    if (!h) return 0;
    lstrcpy((LPSTR)GlobalLock(h), (LPSTR)s);
    GlobalUnlock(h);
    *len = (WORD)(n + 1);
    return h;
}

/* ---- reading and writing a file ------------------------------------- */

static WORD rd16(LPSTR p) { return *(WORD FAR *)p; }
static DWORD rd32(LPSTR p) { return *(DWORD FAR *)p; }

static HGLOBAL copy_block(LPSTR src, WORD len)
{
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (DWORD)len);

    if (!h) return 0;
    _fmemcpy(GlobalLock(h), src, len);
    GlobalUnlock(h);
    return h;
}

/*
 * Read a .REC into `out`, which has room for `max`. A string id comes
 * back on a refusal, saying which: the real one's own messages, in the
 * order its loader tests them.
 */
static int file_read(const char *path, struct macro *out, int max, int *count)
{
    OFSTRUCT of;
    HFILE f;
    HGLOBAL hb;
    LPSTR b;
    long size;
    DWORD dir;
    WORD n, i;
    int got = 0, err = 0;

    *count = 0;
    f = OpenFile((LPSTR)path, &of, OF_READ);
    if (f == HFILE_ERROR) return S_NOTFOUND;
    size = _llseek(f, 0L, 2);
    _llseek(f, 0L, 0);
    if (size < 10 || size > 65000L) {
        _lclose(f);
        return size < 10 ? S_NOTREC : S_CANTREAD;
    }
    hb = GlobalAlloc(GMEM_MOVEABLE, (DWORD)size);
    if (!hb) { _lclose(f); return S_NOMEM; }
    b = (LPSTR)GlobalLock(hb);
    if (_lread(f, b, (UINT)size) != (UINT)size) err = S_CANTREAD;
    _lclose(f);

    if (!err && rd16(b) != REC_MAGIC) err = S_NOTREC;
    if (!err && rd16(b + 2) != REC_VERSION) err = S_VERSION;
    if (!err) {
        dir = rd32(b + 4);
        n = rd16(b + 8);
        if (dir + 2 + (DWORD)n * ENTRY_SIZE > (DWORD)size
            || rd16(b + (WORD)dir) != DIR_MAGIC)
            err = S_FILEDAMAGED;
    }
    for (i = 0; !err && i < n && got < max; i++) {
        LPSTR e = b + (WORD)dir + 2 + i * ENTRY_SIZE;
        struct macro *m = &out[got];
        DWORD off = rd32(e + 5), doff = rd32(e + 11);
        WORD len = rd16(e + 3), dlen = rd16(e + 9);
        int k;

        _fmemset(m, 0, sizeof(*m));
        m->vk = (BYTE)e[0];
        m->flags = rd16(e + 1);
        for (k = 0; k < NAME_SIZE - 1 && e[19 + k]; k++) m->name[k] = e[19 + k];
        m->name[k] = 0;
        m->scrw = rd16(e + 15);
        m->scrh = rd16(e + 17);

        if (off + 2 + len > (DWORD)size || rd16(b + (WORD)off) != BLOCK_MAGIC
            || len < 20) {
            err = S_FILEDAMAGED;
            break;
        }
        m->ev = copy_block(b + (WORD)off + 2, len);
        m->evlen = len;
        if (dlen) {
            if (doff + 2 + dlen > (DWORD)size
                || rd16(b + (WORD)doff) != DESC_MAGIC) {
                err = S_FILEDAMAGED;
                macro_free(m);
                break;
            }
            m->desc = copy_block(b + (WORD)doff + 2, dlen);
            m->desclen = dlen;
        }
        if (!m->ev) { err = S_NOMEM; break; }
        got++;
    }
    GlobalUnlock(hb);
    GlobalFree(hb);
    if (err) {
        while (got) macro_free(&out[--got]);
        return err;
    }
    *count = got;
    return 0;
}

static BOOL put(HFILE f, const void FAR *p, WORD n)
{
    return _lwrite(f, (LPSTR)p, n) == n;
}

/* A scratch name beside the target, the real one's "reXXXXXX". */
static void scratch_name(const char *path, char *out)
{
    int i, cut = 0;

    for (i = 0; path[i]; i++)
        if (path[i] == '\\' || path[i] == ':') cut = i + 1;
    _fmemcpy(out, path, cut);
    sprintf(out + cut, "re%06u", (unsigned)GetCurrentTask() % 1000000u);
}

static int file_write(const char *path)
{
    char tmp[150];
    HFILE f;
    WORD hdr[5], w;
    DWORD pos = 10, dir;
    DWORD off[MAX_MACROS], doff[MAX_MACROS];
    BYTE e[ENTRY_SIZE];
    int i, ok = 1;

    scratch_name(path, tmp);
    f = _lcreat(tmp, 0);
    if (f == HFILE_ERROR) return S_CANTCREATE;

    hdr[0] = REC_MAGIC;
    hdr[1] = REC_VERSION;
    hdr[2] = hdr[3] = 0;
    hdr[4] = (WORD)g_n;
    ok = put(f, hdr, 10);

    for (i = 0; ok && i < g_n; i++) {
        struct macro *m = &g_m[i];
        LPSTR p;

        off[i] = pos;
        w = BLOCK_MAGIC;
        ok = put(f, &w, 2);
        p = (LPSTR)GlobalLock(m->ev);
        *(WORD FAR *)p = m->flags;          /* slot 0 carries the flags */
        if (ok) ok = put(f, p, m->evlen);
        GlobalUnlock(m->ev);
        pos += 2 + m->evlen;

        doff[i] = 0;
        if (ok && m->desc && m->desclen) {
            doff[i] = pos;
            w = DESC_MAGIC;
            ok = put(f, &w, 2);
            p = (LPSTR)GlobalLock(m->desc);
            if (ok) ok = put(f, p, m->desclen);
            GlobalUnlock(m->desc);
            pos += 2 + m->desclen;
        }
    }

    dir = pos;
    w = DIR_MAGIC;
    if (ok) ok = put(f, &w, 2);
    for (i = 0; ok && i < g_n; i++) {
        struct macro *m = &g_m[i];
        int k;

        _fmemset(e, 0, sizeof e);
        e[0] = m->vk;
        *(WORD *)(e + 1) = m->flags;
        *(WORD *)(e + 3) = m->evlen;
        *(DWORD *)(e + 5) = off[i];
        *(WORD *)(e + 9) = m->desc ? m->desclen : 0;
        *(DWORD *)(e + 11) = doff[i];
        *(WORD *)(e + 15) = m->scrw;
        *(WORD *)(e + 17) = m->scrh;
        for (k = 0; m->name[k] && k < NAME_SIZE - 1; k++) e[19 + k] = m->name[k];
        ok = put(f, e, ENTRY_SIZE);
    }

    if (ok) {
        _llseek(f, 4L, 0);
        ok = put(f, &dir, 4);
    }
    _lclose(f);
    if (!ok) {
        remove(tmp);
        return S_CANTWRITE;
    }
    remove(path);
    if (rename(tmp, path) != 0) return S_CANTWRITE;
    return 0;
}

/* ---- the file dialogs ---------------------------------------------- */

static int ask_file(int saving, int title, char *out)
{
    OPENFILENAME ofn;
    char filter[80], cap[32];
    int i;

    str(S_FILTER, filter, sizeof filter,
        "Recorder files(*.REC)#*.REC#All files(*.*)#*.*#");
    for (i = 0; filter[i]; i++) if (filter[i] == '#') filter[i] = 0;
    str(title, cap, sizeof cap, "");

    _fmemset(&ofn, 0, sizeof ofn);
    ofn.lStructSize = sizeof(OPENFILENAME);
    ofn.hwndOwner = g_main;
    ofn.lpstrFilter = filter;
    ofn.nFilterIndex = 1;
    ofn.lpstrFile = out;
    ofn.nMaxFile = 144;
    ofn.lpstrTitle = cap;
    ofn.lpstrDefExt = "REC";
    ofn.Flags = saving ? OFN_HIDEREADONLY
                       : OFN_FILEMUSTEXIST | OFN_HIDEREADONLY;
    return saving ? GetSaveFileName(&ofn) : GetOpenFileName(&ofn);
}

/* ---- saving and asking to ------------------------------------------ */

static BOOL save_as(void);

static BOOL save(void)
{
    int err;

    if (!g_file[0]) return save_as();
    err = file_write(g_file);
    if (err) {
        box(err, MB_OK | MB_ICONEXCLAMATION, g_file);
        return FALSE;
    }
    g_dirty = FALSE;
    return TRUE;
}

static BOOL save_as(void)
{
    char path[144];
    OFSTRUCT of;

    lstrcpy(path, g_file);
    if (!ask_file(1, S_SAVEAS, path)) return FALSE;
    if (OpenFile(path, &of, OF_EXIST) != HFILE_ERROR
        && lstrcmpi(path, g_file)
        && box(S_EXISTS, MB_YESNO | MB_ICONEXCLAMATION, path) != IDYES)
        return FALSE;
    lstrcpy(g_file, path);
    retitle();
    return save();
}

/* TRUE when it is all right to throw the list away. */
static BOOL may_discard(void)
{
    char name[40];
    int r;

    if (!g_dirty) return TRUE;
    file_title(name);
    r = box(S_CHANGED, MB_YESNOCANCEL | MB_ICONEXCLAMATION, name);
    if (r == IDCANCEL) return FALSE;
    if (r == IDYES) return save();
    return TRUE;
}

static void open_path(const char *path)
{
    static struct macro tmp[MAX_MACROS];
    int n, err;

    err = file_read(path, tmp, MAX_MACROS, &n);
    if (err) {
        box(err, MB_OK | MB_ICONEXCLAMATION, path);
        return;
    }
    macros_clear();
    _fmemcpy(g_m, tmp, sizeof(struct macro) * n);
    g_n = n;
    lstrcpy(g_file, (LPSTR)path);
    AnsiUpper(g_file);
    g_dirty = FALSE;
    retitle();
    list_fill(0);
}

/* Merge: a second file's macros after this one's. A name used twice is
   said once; a shortcut key used twice is taken away from the newcomer
   and the description says so, as strings 1033 and 1034 do. */
static void merge_path(const char *path)
{
    static struct macro tmp[MAX_MACROS];
    char why[80];
    int n, err, i, j;
    BOOL dupname = FALSE, dupkey = FALSE;

    err = file_read(path, tmp, MAX_MACROS - g_n, &n);
    if (err) {
        box(err, MB_OK | MB_ICONEXCLAMATION, path);
        return;
    }
    for (i = 0; i < n; i++) {
        for (j = 0; j < g_n; j++) {
            if (tmp[i].name[0] && !lstrcmpi(tmp[i].name, g_m[j].name))
                dupname = TRUE;
            if (tmp[i].vk && tmp[i].vk == g_m[j].vk
                && (tmp[i].flags & 7) == (g_m[j].flags & 7)) {
                tmp[i].vk = 0;
                if (!tmp[i].desc) {
                    str(S_KEYCLEARED, why, sizeof why, "");
                    tmp[i].desc = desc_make(why, &tmp[i].desclen);
                }
                dupkey = TRUE;
            }
        }
        g_m[g_n++] = tmp[i];
    }
    if (n) g_dirty = TRUE;
    list_fill(lbsel());
    if (dupname) box(S_DUPNAMES, MB_OK | MB_ICONEXCLAMATION, NULL);
    if (dupkey) box(S_DUPKEYS, MB_OK | MB_ICONEXCLAMATION, NULL);
}

/* ---- the combos the Record, Properties and Preferences dialogs share - */

static void combo2(HWND dlg, int id, int s0, int s1, int sel)
{
    char t[40];

    SendDlgItemMessage(dlg, id, CB_RESETCONTENT, 0, 0L);
    str(s0, t, sizeof t, "");
    SendDlgItemMessage(dlg, id, CB_ADDSTRING, 0, (LONG)(LPSTR)t);
    str(s1, t, sizeof t, "");
    SendDlgItemMessage(dlg, id, CB_ADDSTRING, 0, (LONG)(LPSTR)t);
    SendDlgItemMessage(dlg, id, CB_SETCURSEL, sel, 0L);
}

static int cursel(HWND dlg, int id)
{
    return (int)SendDlgItemMessage(dlg, id, CB_GETCURSEL, 0, 0L);
}

/* The mouse combo's three lines, and the library's three numbers for
   them, which run the other way (17.9, the real one's 0x3e6). */
static void mouse_combo(HWND dlg, WORD mode)
{
    char t[40];

    SendDlgItemMessage(dlg, IDC_MOUSE, CB_RESETCONTENT, 0, 0L);
    str(S_IGNOREMOUSE, t, sizeof t, "Ignore Mouse");
    SendDlgItemMessage(dlg, IDC_MOUSE, CB_ADDSTRING, 0, (LONG)(LPSTR)t);
    str(S_EVERYTHING, t, sizeof t, "Everything");
    SendDlgItemMessage(dlg, IDC_MOUSE, CB_ADDSTRING, 0, (LONG)(LPSTR)t);
    str(S_CLICKS, t, sizeof t, "Clicks + Drags");
    SendDlgItemMessage(dlg, IDC_MOUSE, CB_ADDSTRING, 0, (LONG)(LPSTR)t);
    SendDlgItemMessage(dlg, IDC_MOUSE, CB_SETCURSEL, 2 - mode, 0L);
}

static WORD mouse_read(HWND dlg)
{
    int s = cursel(dlg, IDC_MOUSE);

    return (WORD)(s == 0 ? REC_MOUSE_IGNORE
                         : s == 1 ? REC_MOUSE_ALL : REC_MOUSE_CLICKS);
}

/* ---- the Record dialog, which is also Properties ------------------- */

static void props_mouse_text(HWND dlg, const struct macro *m)
{
    char fmt[100], t[120], r[20];

    str((m->flags & REC_F_WINDOW) ? S_WINDOW : S_SCREEN, r, sizeof r, "");
    SetDlgItemText(dlg, IDC_RELATIVE, r);
    if (!m->scrw) {
        str(S_NOMOUSE, t, sizeof t, "");
    } else {
        int same = m->scrw == (WORD)GetSystemMetrics(SM_CXSCREEN)
                && m->scrh == (WORD)GetSystemMetrics(SM_CYSCREEN);

        str(same ? S_RIGHTSCREEN : S_WRONGSCREEN, fmt, sizeof fmt, "");
        sprintf(t, fmt, m->scrw, m->scrh);
    }
    SetDlgItemText(dlg, IDC_TEXT, t);
}

static BOOL record_init(HWND dlg)
{
    const struct macro *m = g_props_mode ? &g_m[g_props_at] : NULL;
    WORD flags = m ? m->flags : (WORD)(g_pref | REC_CTRL);
    char nm[24], t[24];
    BYTE k;
    int at = 0;

    SendDlgItemMessage(dlg, IDC_NAME, EM_LIMITTEXT, NAME_SIZE - 1, 0L);
    while ((at = key_next(at, nm, &k)) >= 0)
        SendDlgItemMessage(dlg, IDC_KEY, CB_ADDSTRING, 0, (LONG)(LPSTR)nm);

    if (m) {
        SetDlgItemText(dlg, IDC_NAME, (LPSTR)m->name);
        if (m->vk) {
            key_name(m->vk, t);
            SetDlgItemText(dlg, IDC_KEY, t);
        }
        if (m->desc) {
            SetDlgItemText(dlg, IDC_DESC, (LPSTR)GlobalLock(m->desc));
            GlobalUnlock(m->desc);
        }
        props_mouse_text(dlg, m);
    } else {
        mouse_combo(dlg, g_pref_mouse);
        combo2(dlg, IDC_RELATIVE, S_SCREEN, S_WINDOW,
               (flags & REC_F_WINDOW) ? 1 : 0);
    }
    CheckDlgButton(dlg, IDC_CTRL, (flags & REC_CTRL) != 0);
    CheckDlgButton(dlg, IDC_SHIFT, (flags & REC_SHIFT) != 0);
    CheckDlgButton(dlg, IDC_ALT, (flags & REC_ALT) != 0);
    combo2(dlg, IDC_TO, S_ANY, S_SAME, (flags & REC_F_SAME) ? 1 : 0);
    combo2(dlg, IDC_SPEED, S_FAST, S_RECSPEED, (flags & REC_F_RECSPEED) ? 1 : 0);
    CheckDlgButton(dlg, IDC_LOOP, (flags & REC_F_LOOP) != 0);
    CheckDlgButton(dlg, IDC_INFO, (flags & REC_F_SHORTCUTS) != 0);
    return TRUE;
}

/* The flag word out of the dialog: the real one's own OK handler, bit
   for bit (17.9). */
static WORD record_flags(HWND dlg, WORD old)
{
    WORD f = old & (WORD)~(REC_SHIFT | REC_CTRL | REC_ALT | REC_F_LOOP
                           | REC_F_SHORTCUTS | REC_F_SAME | REC_F_RECSPEED);

    if (IsDlgButtonChecked(dlg, IDC_CTRL))  f |= REC_CTRL;
    if (IsDlgButtonChecked(dlg, IDC_SHIFT)) f |= REC_SHIFT;
    if (IsDlgButtonChecked(dlg, IDC_ALT))   f |= REC_ALT;
    if (IsDlgButtonChecked(dlg, IDC_LOOP))  f |= REC_F_LOOP;
    if (IsDlgButtonChecked(dlg, IDC_INFO))  f |= REC_F_SHORTCUTS;
    if (cursel(dlg, IDC_TO) == 1)    f |= REC_F_SAME;
    if (cursel(dlg, IDC_SPEED) == 1) f |= REC_F_RECSPEED;
    if (!g_props_mode) {
        f &= ~REC_F_WINDOW;
        if (cursel(dlg, IDC_RELATIVE) == 1) f |= REC_F_WINDOW;
        if (mouse_read(dlg) == REC_MOUSE_IGNORE) f |= REC_F_WINDOW;
    }
    return f;
}

static BOOL record_ok(HWND dlg)
{
    char name[NAME_SIZE], key[40], desc[300];
    WORD flags;
    BYTE vk;
    int err, i;

    GetDlgItemText(dlg, IDC_NAME, name, sizeof name);
    GetDlgItemText(dlg, IDC_KEY, key, sizeof key);
    err = key_parse(key, &vk);
    if (err) {
        box(err, MB_OK | MB_ICONEXCLAMATION, key);
        SetFocus(GetDlgItem(dlg, IDC_KEY));
        return FALSE;
    }
    if (!name[0] && !vk) {
        box(S_NEEDNAME, MB_OK | MB_ICONEXCLAMATION, NULL);
        SetFocus(GetDlgItem(dlg, IDC_NAME));
        return FALSE;
    }
    flags = record_flags(dlg, g_props_mode ? g_m[g_props_at].flags
                                           : (WORD)(g_pref | REC_CTRL));
    for (i = 0; i < g_n; i++) {
        if (g_props_mode && i == g_props_at) continue;
        if (vk && g_m[i].vk == vk && (g_m[i].flags & 7) == (flags & 7)) {
            box(S_KEYUSED, MB_OK | MB_ICONEXCLAMATION, NULL);
            SetFocus(GetDlgItem(dlg, IDC_KEY));
            return FALSE;
        }
        if (name[0] && !lstrcmpi(g_m[i].name, name) && !vk) {
            box(S_NAMEUSED, MB_OK | MB_ICONEXCLAMATION, NULL);
            SetFocus(GetDlgItem(dlg, IDC_NAME));
            return FALSE;
        }
    }
    GetDlgItemText(dlg, IDC_DESC, desc, sizeof desc);

    if (g_props_mode) {
        struct macro *m = &g_m[g_props_at];

        lstrcpy(m->name, name);
        m->vk = vk;
        m->flags = flags;
        if (m->desc) GlobalFree(m->desc);
        m->desc = desc_make(desc, &m->desclen);
    } else {
        _fmemset(&g_new, 0, sizeof g_new);
        lstrcpy(g_new.name, name);
        g_new.vk = vk;
        g_new.flags = flags;
        g_new.desc = desc_make(desc, &g_new.desclen);
        g_new_mouse = mouse_read(dlg);
    }
    return TRUE;
}

BOOL FAR PASCAL _export RecordDlgProc(HWND dlg, UINT msg, UINT wp, LONG lp)
{
    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        return record_init(dlg);
    case WM_COMMAND:
        if (wp == IDOK) {
            if (record_ok(dlg)) EndDialog(dlg, IDOK);
            return TRUE;
        }
        if (wp == IDCANCEL) {
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

/* ---- Preferences ---------------------------------------------------- */

BOOL FAR PASCAL _export PrefsDlgProc(HWND dlg, UINT msg, UINT wp, LONG lp)
{
    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        combo2(dlg, IDC_TO, S_ANY, S_SAME, (g_pref & REC_F_SAME) ? 1 : 0);
        combo2(dlg, IDC_SPEED, S_FAST, S_RECSPEED,
               (g_pref & REC_F_RECSPEED) ? 1 : 0);
        mouse_combo(dlg, g_pref_mouse);
        combo2(dlg, IDC_RELATIVE, S_SCREEN, S_WINDOW,
               (g_pref & REC_F_WINDOW) ? 1 : 0);
        return TRUE;
    case WM_COMMAND:
        if (wp == IDOK) {
            char v[16];

            g_pref &= (WORD)~(REC_F_SAME | REC_F_RECSPEED | REC_F_WINDOW);
            if (cursel(dlg, IDC_TO) == 1)       g_pref |= REC_F_SAME;
            if (cursel(dlg, IDC_SPEED) == 1)    g_pref |= REC_F_RECSPEED;
            if (cursel(dlg, IDC_RELATIVE) == 1) g_pref |= REC_F_WINDOW;
            g_pref_mouse = mouse_read(dlg);
            sprintf(v, "0x%x", g_pref);
            WriteProfileString("Recorder", "playback", v);
            sprintf(v, "0x%x", g_pref_mouse);
            WriteProfileString("Recorder", "record", v);
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if (wp == IDCANCEL) {
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

/* ---- Macro Events, which Shift+Properties shows -------------------- */

static void events_fill(HWND dlg, const struct macro *m)
{
    char fmt[60], line[160], what[24], key[24];
    LPSTR base;
    WORD n, i;

    SetDlgItemText(dlg, IDC_TEXT, (LPSTR)m->name);
    base = (LPSTR)GlobalLock(m->ev);
    if (!base) return;
    n = ((WORD FAR *)base)[1];
    for (i = 1; i < n && (DWORD)i * 10 + 10 <= m->evlen; i++) {
        WORD FAR *s = (WORD FAR *)(base + i * 10);
        WORD msg = s[0] & 0x3FFF;
        char win[64];
        int idx = -1;

        win[0] = 0;
        if (s[4] && s[4] < m->evlen) {
            int k;

            for (k = 0; k < 63 && base[s[4] + k]; k++) win[k] = base[s[4] + k];
            win[k] = 0;
            if (win[0] == '\r') win[0] = 0;
        }
        switch (msg) {
        case WM_LBUTTONDOWN: idx = 0; break;
        case WM_MBUTTONDOWN: idx = 1; break;
        case WM_RBUTTONDOWN: idx = 2; break;
        case WM_LBUTTONUP:   idx = 3; break;
        case WM_MBUTTONUP:   idx = 4; break;
        case WM_RBUTTONUP:   idx = 5; break;
        case WM_MOUSEMOVE:   idx = 6; break;
        case WM_KEYDOWN:     idx = 7; break;
        case WM_KEYUP:       idx = 8; break;
        case WM_SYSKEYDOWN:  idx = 9; break;
        case WM_SYSKEYUP:    idx = 10; break;
        }
        what[0] = 0;
        if (idx >= 0) str(S_EVENT + idx, what, sizeof what, "");
        if (idx >= 7) {
            str(S_EVKEY, fmt, sizeof fmt, "%4.4d %s, %s, %s, %ld msec");
            key_name((BYTE)(s[1] & 0xFF), key);
            sprintf(line, fmt, i, what, key, win, (long)s[3] * 55);
        } else {
            str(S_EVMOUSE, fmt, sizeof fmt, "%4.4d %s (%u,%u) %s, %ld msec");
            sprintf(line, fmt, i, what, s[1], s[2], win, (long)s[3] * 55);
        }
        SendDlgItemMessage(dlg, IDC_EVLIST, LB_ADDSTRING, 0, (LONG)(LPSTR)line);
    }
    GlobalUnlock(m->ev);
}

BOOL FAR PASCAL _export EventsDlgProc(HWND dlg, UINT msg, UINT wp, LONG lp)
{
    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        events_fill(dlg, &g_m[g_events_at]);
        return TRUE;
    case WM_COMMAND:
        if (wp == IDOK || wp == IDCANCEL) {
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

/* ---- the end of a recording, and the end of a playback -------------- */

BOOL FAR PASCAL _export SuspendDlgProc(HWND dlg, UINT msg, UINT wp, LONG lp)
{
    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        /* Resume is what an Enter means, as the real one's is. */
        CheckRadioButton(dlg, IDC_SAVE, IDC_CANCEL, IDC_RESUME);
        SetDlgItemText(dlg, IDC_TEXT, (LPSTR)g_new.name);
        return TRUE;
    case WM_COMMAND:
        if (wp == IDOK) {
            int r = IsDlgButtonChecked(dlg, IDC_SAVE) ? IDC_SAVE
                  : IsDlgButtonChecked(dlg, IDC_CANCEL) ? IDC_CANCEL
                  : IDC_RESUME;

            EndDialog(dlg, r);
            return TRUE;
        }
        if (wp == IDCANCEL) {
            EndDialog(dlg, IDC_RESUME);
            return TRUE;
        }
        if (wp >= IDC_SAVE && wp <= IDC_CANCEL) {
            CheckRadioButton(dlg, IDC_SAVE, IDC_CANCEL, wp);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

BOOL FAR PASCAL _export AbortDlgProc(HWND dlg, UINT msg, UINT wp, LONG lp)
{
    (void)lp;
    if (msg == WM_INITDIALOG) return TRUE;
    if (msg == WM_COMMAND && (wp == IDOK || wp == IDCANCEL)) {
        EndDialog(dlg, IDOK);
        return TRUE;
    }
    return FALSE;
}

static int dialog(int id, FARPROC proc)
{
    FARPROC inst = MakeProcInstance(proc, g_inst);
    int r = DialogBox(g_inst, MAKEINTRESOURCE(id), g_main, (DLGPROC)inst);

    FreeProcInstance(inst);
    return r;
}

static void recording_stopped(void)
{
    BOOL mouse = FALSE;
    WORD len = 0;
    HGLOBAL h = RecStop(TRUE, &len, &mouse);

    g_recording = FALSE;
    if (!h) {
        macro_free(&g_new);
        if (g_new_mouse == REC_MOUSE_IGNORE)
            box(S_IGNORED, MB_OK | MB_ICONEXCLAMATION, NULL);
        return;
    }
    if (g_n >= MAX_MACROS) {
        GlobalFree(h);
        macro_free(&g_new);
        box(S_NOMEM, MB_OK | MB_ICONEXCLAMATION, NULL);
        return;
    }
    g_new.ev = h;
    g_new.evlen = len;
    if (mouse) {
        g_new.scrw = (WORD)GetSystemMetrics(SM_CXSCREEN);
        g_new.scrh = (WORD)GetSystemMetrics(SM_CYSCREEN);
    }
    g_m[g_n] = g_new;
    _fmemset(&g_new, 0, sizeof g_new);
    g_n++;
    g_dirty = TRUE;
    list_fill(g_n - 1);
}

static void on_break(void)
{
    int r;

    if (!g_recording) return;
    r = dialog(DLG_SUSPENDED, (FARPROC)SuspendDlgProc);
    if (r == IDC_SAVE) {
        recording_stopped();
    } else if (r == IDC_CANCEL) {
        RecStop(FALSE, NULL, NULL);
        g_recording = FALSE;
        macro_free(&g_new);
    } else {
        RecResume();
    }
}

static void do_record(void)
{
    g_props_mode = FALSE;
    if (dialog(DLG_RECORD, (FARPROC)RecordDlgProc) != IDOK) return;
    if (g_opt_min) ShowWindow(g_main, SW_MINIMIZE);
    if (!RecStart(g_main, g_new_mouse, (g_new.flags & REC_F_WINDOW) != 0)) {
        macro_free(&g_new);
        return;
    }
    g_recording = TRUE;
}

static void run(int i)
{
    int r;

    if (i < 0 || i >= g_n || !g_m[i].ev) return;
    g_played = i;
    if (!PlayPlaying() && g_opt_min) ShowWindow(g_main, SW_MINIMIZE);
    PlayBreakCheck(g_opt_break);
    r = PlayStart(g_main, g_m[i].ev, g_m[i].flags);
    if (r == RP_NESTED) box(S_NESTED, MB_OK | MB_ICONEXCLAMATION, NULL);
    else if (r == RP_BAD) box(S_DAMAGED, MB_OK | MB_ICONEXCLAMATION, NULL);
}

static void do_delete(void)
{
    int i = lbsel();

    if (i < 0) return;
    {
        char fmt[80], text[120], cap[40];

        str(S_DELETEQ, fmt, sizeof fmt, "");
        sprintf(text, fmt, (LPSTR)g_m[i].name);
        str(S_DELETEMACRO, cap, sizeof cap, "");
        if (MessageBox(g_main, text, cap, MB_YESNO | MB_ICONQUESTION) != IDYES)
            return;
    }
    macro_free(&g_m[i]);
    for (; i + 1 < g_n; i++) g_m[i] = g_m[i + 1];
    g_n--;
    g_dirty = TRUE;
    list_fill(lbsel());
}

static void do_props(void)
{
    int i = lbsel();

    if (i < 0) return;
    if (GetKeyState(VK_SHIFT) < 0) {
        g_events_at = i;
        dialog(DLG_EVENTS, (FARPROC)EventsDlgProc);
        return;
    }
    g_props_mode = TRUE;
    g_props_at = i;
    if (dialog(DLG_PROPS, (FARPROC)RecordDlgProc) == IDOK) {
        g_dirty = TRUE;
        list_fill(i);
    }
    g_props_mode = FALSE;
}

static void help(UINT cmd, DWORD data)
{
    WinHelp(g_main, "recorder.hlp", cmd, data);
}

/* ---- the main window ------------------------------------------------ */

static void sel_move(int to)
{
    if (!g_n) return;
    if (to < 0) to = 0;
    if (to >= g_n) to = g_n - 1;
    SendMessage(g_list, LB_SETCURSEL, to, 0L);
}

static int item_at(int y)
{
    int top = (int)SendMessage(g_list, LB_GETTOPINDEX, 0, 0L);
    int h = (int)SendMessage(g_list, LB_GETITEMHEIGHT, 0, 0L);
    int i;

    if (h <= 0) h = 16;
    i = top + (y + 1) / h;
    return (i >= 0 && i < g_n) ? i : -1;
}

static void init_menu(HMENU m)
{
    UINT has = (g_n && !g_recording) ? MF_ENABLED : MF_GRAYED;

    EnableMenuItem(m, IDM_RUN, has);
    EnableMenuItem(m, IDM_DELETE, has);
    EnableMenuItem(m, IDM_PROPS, has);
    EnableMenuItem(m, IDM_RECORD, g_recording ? MF_GRAYED : MF_ENABLED);
    CheckMenuItem(m, IDM_BREAK, g_opt_break ? MF_CHECKED : MF_UNCHECKED);
    CheckMenuItem(m, IDM_HOTKEYS, g_opt_hot ? MF_CHECKED : MF_UNCHECKED);
    CheckMenuItem(m, IDM_MINIMIZE, g_opt_min ? MF_CHECKED : MF_UNCHECKED);
}

static void command(WORD id)
{
    char path[144];

    switch (id) {
    case IDM_NEW:
        if (!may_discard()) return;
        macros_clear();
        g_file[0] = 0;
        g_dirty = FALSE;
        retitle();
        list_fill(0);
        break;
    case IDM_OPEN:
        if (!may_discard()) return;
        path[0] = 0;
        if (ask_file(0, S_OPEN, path)) open_path(path);
        break;
    case IDM_SAVE:   save(); break;
    case IDM_SAVEAS: save_as(); break;
    case IDM_MERGE:
        path[0] = 0;
        if (ask_file(0, S_MERGE, path)) merge_path(path);
        break;
    case IDM_EXIT:
        SendMessage(g_main, WM_CLOSE, 0, 0L);
        break;
    case IDM_RUN:    run(lbsel()); break;
    case IDM_RECORD: do_record(); break;
    case IDM_DELETE: do_delete(); break;
    case IDM_PROPS:  do_props(); break;
    case IDM_BREAK:
        g_opt_break = !g_opt_break;
        PlayBreakCheck(g_opt_break);
        break;
    case IDM_HOTKEYS:
        g_opt_hot = !g_opt_hot;
        HotEnable(g_opt_hot);
        break;
    case IDM_MINIMIZE:
        g_opt_min = !g_opt_min;
        break;
    case IDM_PREFS:
        dialog(DLG_PREFS, (FARPROC)PrefsDlgProc);
        break;
    case IDM_CONTENTS: help(HELP_CONTENTS, 0L); break;
    case IDM_SEARCH:   help(HELP_PARTIALKEY, (DWORD)(LPSTR)""); break;
    case IDM_HOWTOUSE: help(HELP_HELPONHELP, 0L); break;
    case IDM_ABOUT: {
        char name[40];

        str(S_RECORDER, name, sizeof name, "Recorder");
        ShellAbout(g_main, name, "", LoadIcon(g_inst, "REC_ICON"));
        break;
    }
    }
}

LONG FAR PASCAL _export RecWndProc(HWND hwnd, UINT msg, UINT wp, LONG lp)
{
    switch (msg) {
    case WM_CREATE: {
        int tab = 0x70;

        /*
         * **THE LIST IS DISABLED**, style 0x58A30181 as the real one
         * creates it: a list box that cannot take the mouse or the
         * focus, so that every click on a line comes to this window,
         * which selects it, and every key is this window's.
         */
        g_list = CreateWindow("ListBox", NULL, 0x58A30181L, 0, 0, 0, 0,
                              hwnd, (HMENU)IDC_LIST, g_inst, NULL);
        SendMessage(g_list, LB_SETTABSTOPS, 1, (LONG)(LPINT)&tab);
        return 0;
    }
    case WM_SIZE:
        /* the list's border lies on the menu rule and the frame */
        MoveWindow(g_list, -1, -1, LOWORD(lp) + 2, HIWORD(lp) + 2, TRUE);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        int i = item_at(HIWORD(lp));

        if (i >= 0) {
            SendMessage(g_list, LB_SETCURSEL, i, 0L);
            if (msg == WM_LBUTTONDBLCLK && !g_recording) run(i);
        }
        return 0;
    }
    case WM_KEYDOWN: {
        int i = lbsel();

        switch (wp) {
        case VK_UP:     sel_move(i - 1); break;
        case VK_DOWN:   sel_move(i + 1); break;
        case VK_HOME:   sel_move(0); break;
        case VK_END:    sel_move(g_n - 1); break;
        case VK_PRIOR:  sel_move(i - 8); break;
        case VK_NEXT:   sel_move(i + 8); break;
        case VK_RETURN: if (!g_recording) run(i); break;
        case VK_DELETE: if (!g_recording) do_delete(); break;
        }
        return 0;
    }
    case WM_INITMENU:
        init_menu((HMENU)wp);
        return 0;
    case WM_COMMAND:
        command(wp);
        return 0;
    case RM_BREAK:
        on_break();
        return 0;
    case RM_PLAYED:
        if (wp == RP_BREAK)
            dialog(DLG_ABORTED, (FARPROC)AbortDlgProc);
        return 0;
    case RM_HOTKEY:
        if (!g_recording) run((int)wp);
        return 0;
    case WM_CLOSE:
        if (g_recording) return 0;
        if (!may_discard()) return 0;
        DestroyWindow(hwnd);
        return 0;
    case WM_QUERYENDSESSION:
        return may_discard();
    case WM_DESTROY:
        if (g_recording) RecStop(FALSE, NULL, NULL);
        PlayStop();
        HotEnable(FALSE);
        help(HELP_QUIT, 0L);
        macros_clear();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProc(hwnd, msg, wp, lp);
}

/* ---- the command line: RECORDER [-h shortcutkey] [file] ------------ */

/* "ctrl+shift+t" back into a key and its modifiers. */
static int hotkey_parse(const char *s, BYTE *vk, WORD *mods)
{
    char part[40], c[24], sh[24], al[24];
    int n;

    str(S_CTRL, c, sizeof c, "ctrl");
    str(S_SHIFT, sh, sizeof sh, "shift");
    str(S_ALT, al, sizeof al, "alt");
    *mods = 0;
    for (;;) {
        n = 0;
        while (*s && *s != '+' && n < 39) part[n++] = *s++;
        part[n] = 0;
        if (*s != '+' || !part[0]) break;
        s++;
        if (!lstrcmpi(part, c))       *mods |= REC_CTRL;
        else if (!lstrcmpi(part, sh)) *mods |= REC_SHIFT;
        else if (!lstrcmpi(part, al)) *mods |= REC_ALT;
        else return S_BADKEY;
    }
    return key_parse(part, vk);
}

static void command_line(LPSTR cmd)
{
    char file[144], key[40], word[144];
    int n;

    file[0] = key[0] = 0;
    while (*cmd) {
        while (*cmd == ' ') cmd++;
        n = 0;
        while (*cmd && *cmd != ' ' && n < 143) word[n++] = *cmd++;
        word[n] = 0;
        if (!n) break;
        if ((word[0] == '-' || word[0] == '/') && (word[1] | 32) == 'h'
            && !word[2]) {
            while (*cmd == ' ') cmd++;
            n = 0;
            while (*cmd && *cmd != ' ' && n < 39) key[n++] = *cmd++;
            key[n] = 0;
        } else if (word[0] == '-' || word[0] == '/') {
            box(S_BADPARAM, MB_OK | MB_ICONEXCLAMATION, word);
            box(S_USAGE, MB_OK, NULL);
            return;
        } else {
            lstrcpy(file, word);
        }
    }
    if (key[0] && !file[0]) {
        box(S_NOFILE, MB_OK | MB_ICONEXCLAMATION, key);
        return;
    }
    if (file[0]) open_path(file);
    if (key[0] && g_file[0]) {
        BYTE vk;
        WORD mods;
        int i;

        if (hotkey_parse(key, &vk, &mods) == 0)
            for (i = 0; i < g_n; i++)
                if (g_m[i].vk == vk && (g_m[i].flags & 7) == mods) {
                    run(i);
                    return;
                }
        box(S_NOSUCHKEY, MB_OK | MB_ICONEXCLAMATION, key);
    }
}

int PASCAL WinMain(HANDLE inst, HANDLE prev, LPSTR cmdline, int show)
{
    WNDCLASS wc;
    MSG m;
    HANDLE accel;
    char title[40];

    g_inst = inst;
    keys_load();
    g_pref = (WORD)(GetProfileInt("Recorder", "playback", 0x58) & 0xFF);
    g_pref_mouse = (WORD)(GetProfileInt("Recorder", "record", 0) & 0xFF);
    if (g_pref_mouse > REC_MOUSE_IGNORE) g_pref_mouse = REC_MOUSE_CLICKS;

    if (!prev) {
        wc.style         = CS_DBLCLKS;
        wc.lpfnWndProc   = RecWndProc;
        wc.cbClsExtra    = 0;
        wc.cbWndExtra    = 0;
        wc.hInstance     = inst;
        wc.hIcon         = LoadIcon(inst, "REC_ICON");
        wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
        wc.lpszMenuName  = "REC_MENU";
        wc.lpszClassName = "Recorder";
        if (!RegisterClass(&wc)) return 0;
    }

    str(S_RECORDER, title, sizeof title, "Recorder");
    g_main = CreateWindow("Recorder", title, WS_OVERLAPPEDWINDOW,
                          CW_USEDEFAULT, 0, CW_USEDEFAULT, 0,
                          NULL, NULL, inst, NULL);
    if (!g_main) return 0;
    retitle();
    list_fill(0);
    ShowWindow(g_main, show);
    UpdateWindow(g_main);
    if (cmdline && *cmdline) command_line(cmdline);

    accel = LoadAccelerators(inst, "REC_ACCEL");
    while (GetMessage(&m, NULL, 0, 0)) {
        if (accel && TranslateAccelerator(g_main, accel, &m)) continue;
        TranslateMessage(&m);
        DispatchMessage(&m);
    }
    return m.wParam;
}
