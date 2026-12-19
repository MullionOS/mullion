/*
 * cardfile.c - Cardfile, written here.
 *
 * Milestone 17.9, the second of its long tail after Character Map, and
 * on 17.1's method: **everything that could be measured was measured
 * out of the real CARDFILE.EXE**, a binary this machine's owner
 * lawfully holds, running on this kernel under the trace.
 *
 * Measured:
 *
 *   - the MENU, item for item, its twelve ACCELERATORS, its STRINGS and
 *     four of its eleven DIALOG templates, with the tools this project
 *     already had;
 *   - **the card, as a rule rather than a picture.** Its own code at
 *     segment 1 0x85e reads the system font's metrics and computes
 *
 *         card     40 * tmAveCharWidth + 3   by   12 * line + 5
 *         body     40 * tmAveCharWidth + 1   by   11 * line
 *         band     line + 1, where line is tmHeight + tmExternalLeading
 *
 *     which over this kernel's font is 243 by 161, a 241 by 143 body
 *     and a 14-pixel index band - the very rectangles its FillRect and
 *     FrameRect calls were caught drawing;
 *   - **the window, as a multiple of the card**: card width times 4/3
 *     by card height times 7/4 (segment 1 0x325), which is 324 by 281;
 *   - **the stack**: the front card's top left at (8, height - card -
 *     8), never above 8 (segment 3 0x799), and each card behind it two
 *     characters right and one band up, in index order from the front
 *     and wrapping. Each card behind fills only the part of itself the
 *     card in front leaves showing - its band and a right-hand strip
 *     two characters wide - then frames the whole of itself and writes
 *     its index line at (left + 1, top + 1). The front card's band is
 *     followed by a three-pixel double rule, filled and then framed;
 *   - **the status strip**: SM_CYHSCROLL tall with a rule under it,
 *     "Card View" centred in the left half less SM_CXBORDER +
 *     SM_CXHSCROLL, a 34-pixel horizontal scroll bar centred under the
 *     middle that flips the cards, and the count centred in the rest;
 *   - **the file**: MGC, read off a file the real one saved here - a
 *     three-byte signature and a count, then 52 bytes an index entry
 *     (six reserved, a four-byte offset, a flag byte and forty-one of
 *     text), then per card a word of picture size, a word of text
 *     length and the text. A deck with no pictures is written in that
 *     form, which is what the real one did;
 *   - and the body's own control: an EDIT of style 0x50000104 limited
 *     to 451 characters, which is eleven lines of forty and a CRLF.
 *
 * Chosen here, and recorded: the Find dialog is modal where COMMDLG's
 * FindText is modeless (Notepad's 17.2 reason); a card window smaller
 * than a card scrolls by a position counted from the card's own margin;
 * double-clicking a line in List view opens the Index dialog; and a
 * card's PICTURE is not drawn, so a file carrying one loads its text
 * and loses the picture, and the Picture item is greyed. RRG files -
 * 3.1's format for a deck with OLE objects - are refused with the real
 * one's own "not in the correct format" message, because no such file
 * is on hand to measure the format from.
 */

#include <windows.h>
#include <commdlg.h>
#include "prt.h"

/* ---- the real one's own ids, out of its MENU resource ------------- */

#define IDM_ABOUT        100
#define IDM_NEW          101
#define IDM_OPEN         102
#define IDM_SAVE         103
#define IDM_SAVEAS       104
#define IDM_MERGE        107
#define IDM_EXIT         108
#define IDM_INDEX        111
#define IDM_RESTORE      112
#define IDM_CUT          113
#define IDM_COPY         114
#define IDM_PASTE        115
#define IDM_TEXT         116
#define IDM_UNDO         118
#define IDM_ADD          121
#define IDM_DELETE       122
#define IDM_DUPLICATE    123
#define IDM_GOTO         131
#define IDM_FIND         132
#define IDM_FINDNEXT     133
#define IDM_CARDVIEW     141
#define IDM_LISTVIEW     142
#define IDM_HELPCONTENTS 301
#define IDM_HELPSEARCH   302
#define IDM_HELPHOW      303

/* Its children, at the ids its CreateWindow calls push. */
#define ID_EDIT          200
#define ID_VIEWNAME      201
#define ID_COUNT         202
#define ID_ARROWS        203
#define ID_LIST          204
#define ID_CARDS         205

/* The dialogs' own control ids. */
#define ID_DLGEDIT       301
#define ID_FINDTEXT      1152
#define ID_FINDCASE      1041
#define ID_FINDUP        1056
#define ID_FINDDOWN      1057
#define ID_FINDHELP      1038

#define MAXFILE    144
#define INDEX_MAX  40           /* the index line, measured */
#define TEXT_MAX   451          /* EM_LIMITTEXT, measured */
#define SLOT       452          /* a card's text and its terminator */
#define MAX_CARDS  512
#define PER_BLOCK  128          /* cards a global block holds */
#define BLOCKS     (MAX_CARDS / PER_BLOCK)
#define ENTRY      52           /* one MGC index entry, measured */

/* ---- the deck ------------------------------------------------------- */

/*
 * The index lines are near, in DGROUP, because every paint and every
 * search reads them. A card's body is up to 451 bytes, so five hundred
 * of them do not fit beside the rest of DGROUP: they are slots in four
 * global blocks, allocated as the deck grows and locked once.
 */
static char   g_idx[MAX_CARDS][INDEX_MAX + 1];
static BYTE   g_used[MAX_CARDS];
static int    g_order[MAX_CARDS];      /* slots, in index order */
static int    g_n;                     /* cards */
static int    g_cur;                   /* position of the front card */
static HANDLE g_blk[BLOCKS];
static char FAR *g_blkp[BLOCKS];

static char g_file[MAXFILE];
static int  g_dirty;
static int  g_list;                    /* List view rather than Card */
static char g_find[80];
static int  g_findcase, g_findup;
static char g_buf[SLOT + 1];
static char g_dlgtext[INDEX_MAX + 1];

static HANDLE g_inst;
static HWND g_main, g_cards, g_edit, g_lbox, g_viewname, g_count, g_arrows;
static FARPROC g_editproc;

/* ---- the metrics, which are the whole layout ----------------------- */

static int g_cw, g_line, g_ext;        /* average width, line, leading */
static int g_cardw, g_cardh, g_band;
static int g_bodyw, g_bodyh;
static int g_strip, g_half;            /* the status strip */
static int g_fx, g_fy;                 /* the front card's top left */
static int g_hpos, g_vpos;             /* scrolled, when it does not fit */

static void metrics(void)
{
    TEXTMETRIC tm;
    HDC hdc = GetDC(NULL);

    GetTextMetrics(hdc, &tm);
    ReleaseDC(NULL, hdc);

    g_cw    = tm.tmAveCharWidth;
    g_ext   = tm.tmExternalLeading;
    g_line  = tm.tmHeight + tm.tmExternalLeading;
    g_band  = g_line + 1;
    g_cardw = INDEX_MAX * g_cw + 3;
    g_cardh = 12 * g_line + 5;
    g_bodyw = INDEX_MAX * g_cw + 1;
    g_bodyh = 11 * g_line;

    g_strip = GetSystemMetrics(SM_CYHSCROLL);
    g_half  = GetSystemMetrics(SM_CXBORDER) + GetSystemMetrics(SM_CXHSCROLL);
}

/* ---- the strings, at the ids the real one uses -------------------- */

static void str(int id, char *buf, int max, const char *fallback)
{
    if (!LoadString(g_inst, id, buf, max)) lstrcpy(buf, (LPSTR)fallback);
}

/* `%%` is the real one's own placeholder for a name, measured. */
static int say(int id, const char *name, const char *fallback, UINT style)
{
    char raw[256], out[320], cap[32];
    int i = 0, o = 0;

    str(id, raw, sizeof raw, fallback);
    str(9, cap, sizeof cap, "Cardfile");
    while (raw[i] && o < (int)sizeof out - MAXFILE - 2) {
        if (raw[i] == '%' && raw[i + 1] == '%') {
            const char *p = name;

            while (*p && o < (int)sizeof out - 2) out[o++] = *p++;
            i += 2;
        } else {
            out[o++] = raw[i++];
        }
    }
    out[o] = '\0';
    return MessageBox(g_main, out, cap, style);
}

/* ---- slots ---------------------------------------------------------- */

static char FAR *text_of(int slot)
{
    int b = slot / PER_BLOCK;

    if (!g_blkp[b]) {
        g_blk[b] = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT,
                               (DWORD)PER_BLOCK * SLOT);
        if (!g_blk[b]) return NULL;
        g_blkp[b] = GlobalLock(g_blk[b]);
        if (!g_blkp[b]) return NULL;
    }
    return g_blkp[b] + (slot % PER_BLOCK) * SLOT;
}

static int slot_new(const char *index, const char FAR *text)
{
    int s;
    char FAR *t;

    for (s = 0; s < MAX_CARDS; s++) if (!g_used[s]) break;
    if (s == MAX_CARDS) return -1;
    t = text_of(s);
    if (!t) return -1;

    g_used[s] = 1;
    lstrcpyn(g_idx[s], (LPSTR)index, INDEX_MAX + 1);
    if (text) lstrcpyn(t, (LPSTR)text, SLOT);
    else      t[0] = '\0';
    return s;
}

/* ---- the order ------------------------------------------------------ */

static int upper(int c)
{
    return (c >= 'a' && c <= 'z') ? c - 'a' + 'A' : c;
}

/* An index line compared the way a person reads it: case folded, and
   an empty line before everything, which is where the real one's blank
   card sat in the file it saved. */
static int idx_cmp(const char *a, const char *b)
{
    while (*a && upper(*a) == upper(*b)) { a++; b++; }
    return upper((unsigned char)*a) - upper((unsigned char)*b);
}

/* Put a slot where its index line belongs, after any equal to it, and
   answer the position it landed at. */
static int order_insert(int slot)
{
    int i, at = g_n;

    for (i = 0; i < g_n; i++)
        if (idx_cmp(g_idx[slot], g_idx[g_order[i]]) < 0) { at = i; break; }
    for (i = g_n; i > at; i--) g_order[i] = g_order[i - 1];
    g_order[at] = slot;
    g_n++;
    return at;
}

static void order_remove(int at)
{
    int i;

    for (i = at; i < g_n - 1; i++) g_order[i] = g_order[i + 1];
    g_n--;
}

static void deck_clear(void)
{
    int i;

    for (i = 0; i < MAX_CARDS; i++) g_used[i] = 0;
    g_n = 0;
    g_cur = 0;
}

/* ---- the front card and the edit control on it ------------------- */

/* What the body says goes back into the card it is on. */
static void flush(void)
{
    if (!g_n || !g_edit) return;
    if (!SendMessage(g_edit, EM_GETMODIFY, 0, 0)) return;

    GetWindowText(g_edit, g_buf, SLOT);
    lstrcpyn(text_of(g_order[g_cur]), g_buf, SLOT);
    SendMessage(g_edit, EM_SETMODIFY, 0, 0);
    g_dirty = 1;
}

static void place_body(void)
{
    if (g_edit)
        MoveWindow(g_edit, g_fx + 1, g_fy + g_line + 4, g_bodyw, g_bodyh,
                   TRUE);
}

static void show_count(void)
{
    char s[32], tail[16];

    if (g_n == 1) {
        str(5, s, sizeof s, " 1 Card");
    } else {
        str(3, tail, sizeof tail, " Cards");
        wsprintf(s, "%d", g_n);
        lstrcat(s, tail);
    }
    SetWindowText(g_count, s);
}

static void fill_list(void)
{
    int i;

    SendMessage(g_lbox, WM_SETREDRAW, FALSE, 0);
    SendMessage(g_lbox, LB_RESETCONTENT, 0, 0);
    for (i = 0; i < g_n; i++)
        SendMessage(g_lbox, LB_ADDSTRING, 0, (LONG)(LPSTR)g_idx[g_order[i]]);
    SendMessage(g_lbox, LB_SETCURSEL, g_cur, 0);
    SendMessage(g_lbox, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(g_lbox, NULL, TRUE);
}

/* Bring the card at position `at` to the front, and everything that
   shows which card that is with it. */
static void front(int at)
{
    if (!g_n) return;
    flush();
    g_cur = ((at % g_n) + g_n) % g_n;

    lstrcpyn(g_buf, text_of(g_order[g_cur]), SLOT);
    SetWindowText(g_edit, g_buf);
    SendMessage(g_edit, EM_SETMODIFY, 0, 0);

    show_count();
    if (g_list) fill_list();
    InvalidateRect(g_cards, NULL, TRUE);
}

/* The deck changed shape: one blank card if there is none, and every
   view of it brought up to date. */
static void reshown(void)
{
    if (!g_n) {
        int s = slot_new("", NULL);

        if (s >= 0) order_insert(s);
    }
    if (g_cur >= g_n) g_cur = g_n - 1;
    if (g_cur < 0) g_cur = 0;
    SendMessage(g_edit, EM_SETMODIFY, 0, 0);
    front(g_cur);
}

/* ---- the title ----------------------------------------------------- */

static const char *name_part(const char *path)
{
    const char *name = path;
    int i;

    for (i = 0; path[i]; i++)
        if (path[i] == '\\' || path[i] == ':') name = path + i + 1;
    return name;
}

static void retitle(void)
{
    char cap[24], untitled[24], out[MAXFILE + 40];

    str(9, cap, sizeof cap, "Cardfile");
    str(6, untitled, sizeof untitled, "(Untitled)");
    lstrcpy(out, cap);
    lstrcat(out, " - ");
    lstrcat(out, (LPSTR)(*g_file ? name_part(g_file) : untitled));
    SetWindowText(g_main, out);
}

/* ---- the file ------------------------------------------------------ */

static WORD rd16(const BYTE *p) { return (WORD)(p[0] | (p[1] << 8)); }

/*
 * Read a deck into the cards already here: Open clears first, Merge
 * does not, and the rest is the same. Answers how many cards came in,
 * or -1 and has said why.
 */
static int read_deck(const char *path)
{
    BYTE hdr[5], ent[ENTRY];
    DWORD *offs = NULL;
    int *slots;
    HANDLE ho;
    int h, n, i, got = 0;

    h = _lopen((LPSTR)path, OF_READ);
    if (h < 0) {
        say(56, path, "%%\nThe file could not be opened.", MB_OK);
        return -1;
    }
    if (_lread(h, (LPSTR)hdr, 5) != 5 ||
        hdr[0] != 'M' || hdr[1] != 'G' || hdr[2] != 'C') {
        _lclose(h);
        say(33, path, "This is not a card file.",
            MB_OK);
        return -1;
    }
    n = rd16(hdr + 3);
    if (n > MAX_CARDS - g_n) {
        _lclose(h);
        say(21, path, "Cardfile has run out of memory for that.",
            MB_OK);
        return -1;
    }

    /* Each entry's offset and the slot it took, side by side: a merge
       puts cards into whatever slots are free, so they need not be
       consecutive. */
    ho = LocalAlloc(LMEM_FIXED, n * (sizeof(DWORD) + sizeof(int)) + 1);
    offs = (DWORD *)LocalLock(ho);
    if (!offs) { _lclose(h); return -1; }
    slots = (int *)(offs + n);

    /* The index first: all of it, because the cards' own data follows. */
    for (i = 0; i < n; i++) {
        int s;

        if (_lread(h, (LPSTR)ent, ENTRY) != ENTRY) break;
        offs[i] = (DWORD)rd16(ent + 6) | ((DWORD)rd16(ent + 8) << 16);
        ent[11 + INDEX_MAX] = 0;
        s = slot_new((const char *)ent + 11, NULL);
        if (s < 0) break;
        order_insert(s);
        slots[i] = s;
        got++;
    }

    /*
     * Then each card's own data. A picture is a word of size and, when
     * that is not nought, four words of width, height and position and
     * then its bits - read past here, because a picture is not drawn.
     */
    for (i = 0; i < got; i++) {
        BYTE w[2];
        WORD pic, len;
        char FAR *t;

        _llseek(h, (LONG)offs[i], 0);
        if (_lread(h, (LPSTR)w, 2) != 2) break;
        pic = rd16(w);
        if (pic) _llseek(h, 8L + pic, 1);
        if (_lread(h, (LPSTR)w, 2) != 2) break;
        len = rd16(w);
        if (len > TEXT_MAX) len = TEXT_MAX;
        if (len && (WORD)_lread(h, (LPSTR)g_buf, len) != len) break;
        g_buf[len] = '\0';

        t = text_of(slots[i]);
        if (t) lstrcpy(t, g_buf);
    }

    _lclose(h);
    LocalUnlock(ho);
    LocalFree(ho);
    return got;
}

static void wr16(BYTE *p, WORD v) { p[0] = (BYTE)v; p[1] = (BYTE)(v >> 8); }

static int write_deck(const char *path)
{
    BYTE ent[ENTRY], w[4];
    DWORD at;
    int h, i, k;

    flush();
    h = _lcreat((LPSTR)path, 0);
    if (h < 0) {
        say(40, path, "%%\nCardfile could not save it.", MB_OK);
        return 0;
    }

    ent[0] = 'M'; ent[1] = 'G'; ent[2] = 'C';
    wr16(ent + 3, (WORD)g_n);
    _lwrite(h, (LPSTR)ent, 5);

    at = 5 + (DWORD)ENTRY * g_n;
    for (i = 0; i < g_n; i++) {
        int s = g_order[i];

        for (k = 0; k < ENTRY; k++) ent[k] = 0;
        wr16(ent + 6, (WORD)at);
        wr16(ent + 8, (WORD)(at >> 16));
        lstrcpyn((LPSTR)ent + 11, g_idx[s], INDEX_MAX + 1);
        _lwrite(h, (LPSTR)ent, ENTRY);
        at += 4 + lstrlen(text_of(s));
    }
    for (i = 0; i < g_n; i++) {
        char FAR *t = text_of(g_order[i]);
        int len = lstrlen(t);

        wr16(w, 0);                     /* no picture */
        wr16(w + 2, (WORD)len);
        _lwrite(h, (LPSTR)w, 4);
        if (len) _lwrite(h, t, len);
    }
    _lclose(h);

    lstrcpy(g_file, (LPSTR)path);
    g_dirty = 0;
    retitle();
    return 1;
}

static int ask_file(int caption, char *out, int saving)
{
    OPENFILENAME ofn;
    char filter[80], tail[32], cap[32], ext[8];
    int n, i;

    str(768, filter, sizeof filter, "Card File (*.CRD)");
    n = lstrlen(filter) + 1;
    lstrcpy(filter + n, "*.CRD");
    n += 6;
    str(774, tail, sizeof tail, "All Files (*.*)");
    for (i = 0; tail[i]; i++) filter[n + i] = tail[i];
    n += i + 1;
    lstrcpy(filter + n, "*.*");
    n += 4;
    filter[n] = '\0';

    str(caption, cap, sizeof cap, saving ? "Save As" : "Open");
    str(44, ext, sizeof ext, "CRD");

    for (i = 0; i < (int)sizeof(OPENFILENAME); i++) ((char *)&ofn)[i] = 0;
    ofn.lStructSize = sizeof(OPENFILENAME);
    ofn.hwndOwner   = g_main;
    ofn.lpstrFilter = filter;
    ofn.nFilterIndex = 1;
    ofn.lpstrFile   = out;
    ofn.nMaxFile    = MAXFILE;
    ofn.lpstrTitle  = cap;
    ofn.lpstrDefExt = ext;
    /* Open asks for a file that is there */
    if (!saving) ofn.Flags |= OFN_FILEMUSTEXIST;
    return saving ? GetSaveFileName(&ofn) : GetOpenFileName(&ofn);
}

static int save_as(void)
{
    char path[MAXFILE];

    path[0] = '\0';
    if (!ask_file(770, path, 1)) return 0;
    return write_deck(path);
}

/* Yes, No or Cancel, and TRUE when the caller may go on. */
static int offer_save(void)
{
    char untitled[24];
    int answer;

    flush();
    if (!g_dirty) return 1;
    str(6, untitled, sizeof untitled, "(Untitled)");
    answer = say(2, *g_file ? name_part(g_file) : untitled,
                 "%%\nThis file has been edited.\n\nDo you want to keep the edits?",
                 MB_YESNOCANCEL);
    if (answer == IDCANCEL) return 0;
    if (answer == IDNO) return 1;
    return *g_file ? write_deck(g_file) : save_as();
}

static void open_deck(const char *path)
{
    deck_clear();
    g_file[0] = '\0';
    if (read_deck(path) > 0) lstrcpy(g_file, (LPSTR)path);
    else deck_clear();
    g_dirty = 0;
    retitle();
    reshown();
}

/* ---- the dialogs ---------------------------------------------------- */

/* Add, Index and Go To are one field and two buttons each; the text
   comes and goes through g_dlgtext. */
BOOL FAR PASCAL _export LineProc(HWND dlg, UINT msg, UINT wParam,
                                 LONG lParam)
{
    (void)lParam;
    switch (msg) {
    case WM_INITDIALOG:
        SendDlgItemMessage(dlg, ID_DLGEDIT, EM_LIMITTEXT, INDEX_MAX, 0);
        SetDlgItemText(dlg, ID_DLGEDIT, g_dlgtext);
        return TRUE;
    case WM_COMMAND:
        if (wParam == IDOK) {
            GetDlgItemText(dlg, ID_DLGEDIT, g_dlgtext, sizeof g_dlgtext);
            EndDialog(dlg, 1);
            return TRUE;
        }
        if (wParam == IDCANCEL) { EndDialog(dlg, 0); return TRUE; }
        break;
    }
    return FALSE;
}

static int ask_line(const char *tmpl, const char *initial)
{
    lstrcpyn(g_dlgtext, (LPSTR)initial, sizeof g_dlgtext);
    return DialogBox(g_inst, (LPSTR)tmpl, g_main, LineProc);
}

BOOL FAR PASCAL _export FindProc(HWND dlg, UINT msg, UINT wParam,
                                 LONG lParam)
{
    (void)lParam;
    switch (msg) {
    case WM_INITDIALOG:
        SetDlgItemText(dlg, ID_FINDTEXT, g_find);
        CheckDlgButton(dlg, ID_FINDCASE, g_findcase);
        CheckRadioButton(dlg, ID_FINDUP, ID_FINDDOWN,
                         g_findup ? ID_FINDUP : ID_FINDDOWN);
        return TRUE;
    case WM_COMMAND:
        if (wParam == IDOK) {
            GetDlgItemText(dlg, ID_FINDTEXT, g_find, sizeof g_find);
            g_findcase = IsDlgButtonChecked(dlg, ID_FINDCASE);
            g_findup   = IsDlgButtonChecked(dlg, ID_FINDUP);
            EndDialog(dlg, 1);
            return TRUE;
        }
        if (wParam == IDCANCEL) { EndDialog(dlg, 0); return TRUE; }
        if (wParam == ID_FINDHELP) {
            WinHelp(dlg, "cardfile.hlp", HELP_INDEX, 0L);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

/* ---- searching ------------------------------------------------------ */

static int same(char a, char b, int matchcase)
{
    return matchcase ? a == b : upper((unsigned char)a) == upper((unsigned char)b);
}

/* Where `what` is in `in` at or after `from`, or before it going up;
   -1 when it is not. */
static int find_in(const char FAR *in, int len, int from, int up,
                   const char *what, int matchcase)
{
    int n = lstrlen((LPSTR)what), i, j;

    if (!n) return -1;
    if (up) {
        for (i = from - n; i >= 0; i--) {
            for (j = 0; j < n && same(in[i + j], what[j], matchcase); j++) ;
            if (j == n) return i;
        }
    } else {
        for (i = from; i + n <= len; i++) {
            for (j = 0; j < n && same(in[i + j], what[j], matchcase); j++) ;
            if (j == n) return i;
        }
    }
    return -1;
}

/* Find, in the bodies: on from the selection in the front card, then
   through the cards behind it in the direction asked, wrapping. */
static void find_next(void)
{
    DWORD sel;
    int k, at;

    if (!g_find[0] || g_list) return;
    flush();
    sel = SendMessage(g_edit, EM_GETSEL, 0, 0);

    for (k = 0; k <= g_n; k++) {
        int pos = (g_cur + (g_findup ? -k : k) + g_n * 2) % g_n;
        char FAR *t = text_of(g_order[pos]);
        int len = lstrlen(t), from;

        if (k == 0) from = g_findup ? LOWORD(sel) : HIWORD(sel);
        else        from = g_findup ? len : 0;

        at = find_in(t, len, from, g_findup, g_find, g_findcase);
        if (at >= 0) {
            if (pos != g_cur) front(pos);
            SendMessage(g_edit, EM_SETSEL, 0,
                        MAKELONG(at, at + lstrlen(g_find)));
            SetFocus(g_edit);
            return;
        }
    }
    say(34, g_find, "Cannot find %%.", MB_OK);
}

/* Go To, in the index lines: the first card after the front one whose
   line contains the text, case folded. */
static void go_to(const char *what)
{
    int k;

    for (k = 1; k <= g_n; k++) {
        int pos = (g_cur + k) % g_n;
        const char *s = g_idx[g_order[pos]];

        if (find_in((const char FAR *)s, lstrlen((LPSTR)s), 0, 0, what, 0)
            >= 0) {
            front(pos);
            return;
        }
    }
    say(34, what, "Cannot find %%.", MB_OK);
}

/* The first card after the front one whose index line begins with
   the letter - Ctrl+Shift+letter. */
static void go_letter(int c)
{
    int k;

    for (k = 1; k <= g_n; k++) {
        int pos = (g_cur + k) % g_n;

        if (upper((unsigned char)g_idx[g_order[pos]][0]) == upper(c)) {
            front(pos);
            return;
        }
    }
}

/* ---- the commands that change the deck ----------------------------- */

static void add_card(void)
{
    int s;

    if (!ask_line("ADDDLG", "")) return;
    flush();
    s = slot_new(g_dlgtext, NULL);
    if (s < 0) { say(21, "", "Not enough memory.", MB_OK); return; }
    g_cur = order_insert(s);
    g_dirty = 1;
    SendMessage(g_edit, EM_SETMODIFY, 0, 0);
    front(g_cur);
    if (!g_list) SetFocus(g_edit);
}

static void index_card(void)
{
    int s;

    flush();
    s = g_order[g_cur];
    if (!ask_line("INDEXDLG", g_idx[s])) return;
    lstrcpyn(g_idx[s], g_dlgtext, INDEX_MAX + 1);
    order_remove(g_cur);
    g_cur = order_insert(s);
    g_dirty = 1;
    SendMessage(g_edit, EM_SETMODIFY, 0, 0);
    front(g_cur);
}

static void delete_card(void)
{
    int s = g_order[g_cur];

    if (say(0, g_idx[s], "Delete \"%%\"?", MB_OKCANCEL) != IDOK) return;
    SendMessage(g_edit, EM_SETMODIFY, 0, 0);
    g_used[s] = 0;
    order_remove(g_cur);
    g_dirty = 1;
    reshown();
}

static void duplicate_card(void)
{
    int s, from;

    flush();
    from = g_order[g_cur];
    s = slot_new(g_idx[from], text_of(from));
    if (s < 0) { say(21, "", "Not enough memory.", MB_OK); return; }
    g_cur = order_insert(s);
    g_dirty = 1;
    front(g_cur);
}

static void set_view(int list)
{
    flush();
    g_list = list;
    if (list) {
        fill_list();
        ShowWindow(g_cards, SW_HIDE);
        ShowWindow(g_lbox, SW_SHOW);
        SetFocus(g_lbox);
    } else {
        ShowWindow(g_lbox, SW_HIDE);
        ShowWindow(g_cards, SW_SHOW);
        SetFocus(g_edit);
    }
    {
        char s[24];

        str(list ? 16 : 15, s, sizeof s, list ? "List View" : "Card View");
        SetWindowText(g_viewname, s);
    }
}

/* ---- the card window ------------------------------------------------ */

/* Card `i` counted from the front: two characters right and one band up
   for each one behind it. */
static void card_rect(int i, RECT *r)
{
    r->left   = g_fx + i * 2 * g_cw;
    r->top    = g_fy - i * g_band;
    r->right  = r->left + g_cardw;
    r->bottom = r->top + g_cardh;
}

/* How many cards there is room to show: every one whose band is still
   in the window. */
static int shown(void)
{
    int i;
    RECT r;

    for (i = 0; i < g_n; i++) {
        card_rect(i, &r);
        if (r.top + g_band <= 0 && i > 0) break;
    }
    return i;
}

static void paint_cards(HDC hdc)
{
    HBRUSH white = GetStockObject(WHITE_BRUSH);
    HBRUSH black = GetStockObject(BLACK_BRUSH);
    int i, n = shown();
    RECT r, s;

    for (i = n - 1; i >= 0; i--) {
        const char *idx = g_idx[g_order[(g_cur + i) % g_n]];

        card_rect(i, &r);

        /* What the card in front leaves of this one: the strip down its
           right side and its band. */
        s.left = r.right - 2 * g_cw; s.top = r.top + g_band;
        s.right = r.right;           s.bottom = r.bottom;
        FillRect(hdc, &s, white);
        s.left = r.left; s.top = r.top; s.bottom = r.top + g_band;
        FillRect(hdc, &s, white);
        FrameRect(hdc, &r, black);
        TextOut(hdc, r.left + 1, r.top + 1 + g_ext / 2, (LPSTR)idx,
                lstrlen((LPSTR)idx));

        if (i == 0) {
            /* The double rule under the front card's band. */
            s.left = r.left; s.top = r.top + g_line + 1;
            s.right = r.right; s.bottom = r.top + g_line + 4;
            FillRect(hdc, &s, white);
            FrameRect(hdc, &s, black);
        }
    }
}

/* Which card a point is on, counted from the front, or -1. A card is
   only where it shows: its band and its right-hand strip. */
static int card_at(int x, int y)
{
    int i, n = shown();
    RECT r;

    for (i = 0; i < n; i++) {
        card_rect(i, &r);
        if (x < r.left || x >= r.right || y < r.top || y >= r.bottom)
            continue;
        if (i == 0) return 0;
        if (y < r.top + g_band || x >= r.right - 2 * g_cw) return i;
    }
    return -1;
}

/*
 * The front card's place, from the card window's size: eight in from
 * the left and eight up from the bottom, never above eight - measured.
 * When the window is smaller than a card it scrolls, and the position
 * is counted back from that margin.
 */
/*
 * Showing or hiding a bar changes the client area and sends WM_SIZE,
 * which lands back here from inside the call - so the outer pass does
 * nothing while one is running, and goes round again until what the
 * window says its size is agrees with the bars it has.
 */
static void layout_cards(void)
{
    static int busy;
    int pass;
    RECT c;

    if (busy) return;
    busy = 1;
    for (pass = 0; pass < 3; pass++) {
        int hr, vr, changed = 0;
        DWORD before = GetWindowLong(g_cards, GWL_STYLE);

        GetClientRect(g_cards, &c);
        hr = g_cardw + 16 - c.right;
        vr = g_cardh + 16 - c.bottom;

        if (hr > 0) {
            if (g_hpos > hr) g_hpos = hr;
            SetScrollRange(g_cards, SB_HORZ, 0, hr, FALSE);
            SetScrollPos(g_cards, SB_HORZ, g_hpos, TRUE);
        } else {
            g_hpos = 0;
        }
        if (vr > 0) {
            if (g_vpos > vr) g_vpos = vr;
            SetScrollRange(g_cards, SB_VERT, 0, vr, FALSE);
            SetScrollPos(g_cards, SB_VERT, g_vpos, TRUE);
        } else {
            g_vpos = 0;
        }
        ShowScrollBar(g_cards, SB_HORZ, hr > 0);
        ShowScrollBar(g_cards, SB_VERT, vr > 0);
        if (GetWindowLong(g_cards, GWL_STYLE) != before) changed = 1;
        if (!changed) break;
    }
    GetClientRect(g_cards, &c);

    g_fx = 8 - g_hpos;
    g_fy = c.bottom - g_cardh - 8;
    if (g_fy < 8) g_fy = 8;
    g_fy -= g_vpos;
    place_body();
    busy = 0;
}

static void scroll_cards(int bar, UINT code, int pos)
{
    int lo, hi, p = bar == SB_HORZ ? g_hpos : g_vpos;

    GetScrollRange(g_cards, bar, &lo, &hi);
    switch (code) {
    case SB_LINEUP:        p -= 8;   break;
    case SB_LINEDOWN:      p += 8;   break;
    case SB_PAGEUP:        p -= 64;  break;
    case SB_PAGEDOWN:      p += 64;  break;
    case SB_THUMBPOSITION:
    case SB_THUMBTRACK:    p = pos;  break;
    default:               return;
    }
    if (p < lo) p = lo;
    if (p > hi) p = hi;
    if (bar == SB_HORZ) g_hpos = p; else g_vpos = p;
    SetScrollPos(g_cards, bar, p, TRUE);
    layout_cards();
    InvalidateRect(g_cards, NULL, TRUE);
}

long FAR PASCAL _export CardsWndProc(HWND hwnd, UINT msg, UINT wParam,
                                     LONG lParam)
{
    switch (msg) {
    case WM_SIZE:
        layout_cards();
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);

        if (g_n) paint_cards(hdc);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_LBUTTONDOWN: {
        int i = card_at((int)LOWORD(lParam), (int)HIWORD(lParam));

        if (i > 0) front(g_cur + i);
        SetFocus(g_edit);
        return 0;
    }

    case WM_LBUTTONDBLCLK: {
        RECT r;

        card_rect(0, &r);
        if (card_at((int)LOWORD(lParam), (int)HIWORD(lParam)) == 0 &&
            (int)HIWORD(lParam) < r.top + g_band)
            index_card();
        return 0;
    }

    case WM_HSCROLL:
        scroll_cards(SB_HORZ, wParam, LOWORD(lParam));
        return 0;
    case WM_VSCROLL:
        scroll_cards(SB_VERT, wParam, LOWORD(lParam));
        return 0;

    case WM_SETFOCUS:
        SetFocus(g_edit);
        return 0;
    }
    return DefWindowProc(hwnd, msg, wParam, lParam);
}

/*
 * The body's own keys, which flip the cards rather than move the caret:
 * Page Up and Page Down, Ctrl+Home and Ctrl+End, and Ctrl+Shift with a
 * letter. The control is subclassed for them, as the real one's is -
 * its trace shows its own procedure on the EDIT through SetWindowLong.
 */
long FAR PASCAL _export EditSubProc(HWND hwnd, UINT msg, UINT wParam,
                                    LONG lParam)
{
    int ctrl = GetKeyState(VK_CONTROL) < 0;
    int shift = GetKeyState(VK_SHIFT) < 0;

    if (msg == WM_KEYDOWN) {
        if (wParam == VK_NEXT && !ctrl)  { front(g_cur + 1); return 0; }
        if (wParam == VK_PRIOR && !ctrl) { front(g_cur - 1); return 0; }
        if (wParam == VK_HOME && ctrl)   { front(0); return 0; }
        if (wParam == VK_END && ctrl)    { front(g_n - 1); return 0; }
        if (ctrl && shift && wParam >= 'A' && wParam <= 'Z') {
            go_letter((int)wParam);
            return 0;
        }
    }
    /* The character a Ctrl+Shift+letter would type is no character. */
    if (msg == WM_CHAR && ctrl && shift) return 0;

    return CallWindowProc(g_editproc, hwnd, msg, wParam, lParam);
}

/* ---- the main window ----------------------------------------------- */

static void layout_main(int w, int h)
{
    int mid = w / 2;

    MoveWindow(g_viewname, 0, 0, mid - g_half, g_strip, TRUE);
    MoveWindow(g_arrows, mid - g_half, 0, 2 * g_half, g_strip, TRUE);
    MoveWindow(g_count, mid + g_half, 0, w - (mid + g_half) + 1, g_strip,
               TRUE);
    MoveWindow(g_lbox, 0, g_strip + 1, w, h - g_strip - 1, FALSE);
    MoveWindow(g_cards, 0, g_strip + 1, w + 1, h - g_strip - 1, TRUE);
}

static void make_children(HWND hwnd)
{
    char s[24];

    g_lbox = CreateWindow("LISTBOX", "", WS_CHILD | WS_VSCROLL |
                          LBS_NOTIFY, 0, 0, 0, 0, hwnd, (HMENU)ID_LIST,
                          g_inst, NULL);
    g_cards = CreateWindow("Card", "", WS_CHILD | WS_VISIBLE |
                           WS_CLIPCHILDREN | WS_HSCROLL | WS_VSCROLL,
                           0, 0, 0, 0, hwnd, (HMENU)ID_CARDS, g_inst,
                           NULL);
    g_edit = CreateWindow("EDIT", "", WS_CHILD | WS_VISIBLE |
                          ES_MULTILINE | ES_NOHIDESEL, 0, 0, 0, 0,
                          g_cards, (HMENU)ID_EDIT, g_inst, NULL);
    SendMessage(g_edit, EM_LIMITTEXT, TEXT_MAX, 0);
    g_editproc = (FARPROC)GetWindowLong(g_edit, GWL_WNDPROC);
    SetWindowLong(g_edit, GWL_WNDPROC, (LONG)(FARPROC)EditSubProc);

    str(15, s, sizeof s, "Card View");
    g_viewname = CreateWindow("STATIC", s, WS_CHILD | WS_VISIBLE |
                              SS_CENTER, 0, 0, 0, 0, hwnd,
                              (HMENU)ID_VIEWNAME, g_inst, NULL);
    g_count = CreateWindow("STATIC", "", WS_CHILD | WS_VISIBLE | SS_CENTER,
                           0, 0, 0, 0, hwnd, (HMENU)ID_COUNT, g_inst, NULL);
    /* Its own style word, WS_HSCROLL and all - measured. */
    g_arrows = CreateWindow("SCROLLBAR", "", WS_CHILD | WS_VISIBLE |
                            WS_HSCROLL | SBS_HORZ, 0, 0, 0, 0, hwnd,
                            (HMENU)ID_ARROWS, g_inst, NULL);
}

/* ---- Print and Print All, milestone 19.2 --------------------------- */

#define IDM_PRINT       105
#define IDM_PRINTALL    106
#define IDM_PAGESETUP   109
#define IDM_PRINTSETUP  110

static struct prt_page g_page;

/* One line of a card's body, broken at its last space where it is
   wider than the card - the body control's own word wrap, at the
   printer's metrics. */
static int body_line(HDC dc, const char FAR *t, int *at, int width,
                     char *out, int max)
{
    int i = *at, n = 0, brk = -1, brk_at = 0;

    while (t[i] && t[i] != '\r' && t[i] != '\n' && n < max - 1) {
        int col = n;

        out[n++] = t[i] == '\t' ? ' ' : t[i];
        if (LOWORD(GetTextExtent(dc, out, n)) > (UINT)width && col > 0) {
            if (brk > 0) { n = brk; i = brk_at; } else n = col;
            while (t[i] == ' ') i++;
            *at = i;
            return n;
        }
        if (t[i] == ' ') { brk = col; brk_at = i + 1; }
        i++;
    }
    if (t[i] == '\r') i++;
    if (t[i] == '\n') i++;
    *at = i;
    return n;
}

/*
 * **A PRINTED CARD IS THE SCREEN'S CARD AT THE PRINTER'S METRICS** -
 * forty average widths plus three across and twelve lines plus five
 * down, the rule read out of the real one's code - with its index line,
 * the double rule under it and eleven lines of body. The pixel-sized
 * parts of that rule are screen pixels, so they are scaled by the
 * printer's resolution over the screen's ninety-six.
 */
static void print_card(HDC dc, int slot, int x, int y, int cw, int lh,
                       int ext, int px)
{
    HBRUSH black = GetStockObject(BLACK_BRUSH);
    int cardw = INDEX_MAX * cw + 3 * px, cardh = 12 * lh + 5 * px;
    const char FAR *t = text_of(slot);
    char line[INDEX_MAX * 2 + 2];
    RECT r;
    int at = 0, k, n;

    SetRect(&r, x, y, x + cardw, y + cardh);
    FrameRect(dc, &r, black);
    TextOut(dc, x + px, y + px + ext / 2, (LPSTR)g_idx[slot],
            lstrlen((LPSTR)g_idx[slot]));
    SetRect(&r, x, y + lh + px, x + cardw, y + lh + 2 * px);
    FillRect(dc, &r, black);
    SetRect(&r, x, y + lh + 3 * px, x + cardw, y + lh + 4 * px);
    FillRect(dc, &r, black);

    for (k = 0; t && t[at] && k < 11; k++) {
        n = body_line(dc, t, &at, INDEX_MAX * cw + px, line, sizeof line);
        if (n) TextOut(dc, x + px, y + lh + 4 * px + k * lh, line, n);
    }
}

/*
 * Print is the front card and Print All every card in index order, as
 * many to a page as there is room for between the margins, a line apart.
 * Chosen rather than measured: that spacing, and one card to a row.
 */
static void print_cards(int all)
{
    char name[48], doc[MAXFILE + 16], cap[16];
    TEXTMETRIC tm;
    HDC dc;
    int lh, px, left, right, top, bottom, ph, cardh, y, i, page = 1, ok = 1;
    int first = all ? 0 : g_cur, count = all ? g_n : 1;

    flush();
    str(9, cap, sizeof cap, "Cardfile");
    if (*g_file) lstrcpy(name, (LPSTR)name_part(g_file));
    else str(6, name, sizeof name, "(Untitled)");

    dc = prt_default_dc(g_main);
    if (!dc) {
        say(36, name, "Cannot print.", MB_OK);
        return;
    }
    lstrcpy(doc, cap);
    lstrcat(doc, " - ");
    lstrcat(doc, name);
    if (!prt_begin(dc, g_main, g_inst, "CF_PRINTING", 110, doc, name)) {
        say(36, name, "Cannot print.", MB_OK);
        return;
    }

    GetTextMetrics(dc, &tm);
    lh = tm.tmHeight + tm.tmExternalLeading;
    px = GetDeviceCaps(dc, LOGPIXELSY) / 96;
    if (px < 1) px = 1;
    cardh = 12 * lh + 5 * px;
    ph = GetDeviceCaps(dc, VERTRES);
    left = prt_margin(dc, &g_page, 0);
    right = GetDeviceCaps(dc, HORZRES) - prt_margin(dc, &g_page, 1);
    top = prt_margin(dc, &g_page, 2);
    bottom = ph - prt_margin(dc, &g_page, 3);
    if (bottom - top < cardh || right - left < INDEX_MAX * tm.tmAveCharWidth) {
        prt_end(dc, g_main, 0);
        say(12, name, "The margins are out of range.", MB_OK);
        return;
    }

    for (i = 0; i < count && ok; ) {
        if (StartPage(dc) <= 0) { ok = 0; break; }
        if (g_page.head[0])
            prt_line(dc, g_page.head, name, page, left, right,
                     (top - lh) / 2);
        for (y = top; i < count && y + cardh <= bottom; i++) {
            print_card(dc, g_order[(first + i) % g_n], left, y,
                       tm.tmAveCharWidth, lh, tm.tmExternalLeading, px);
            y += cardh + lh;
        }
        if (g_page.foot[0])
            prt_line(dc, g_page.foot, name, page, left, right,
                     bottom + (ph - bottom - lh) / 2);
        if (EndPage(dc) <= 0 || prt_cancelled()) ok = 0;
        page++;
    }
    if (prt_end(dc, g_main, ok) <= 0 && ok)
        say(36, name, "Cannot print.", MB_OK);
}

static void initmenu(HMENU m)
{
    DWORD sel = SendMessage(g_edit, EM_GETSEL, 0, 0);
    int has_sel = LOWORD(sel) != HIWORD(sel);
    int card = !g_list;

    EnableMenuItem(m, IDM_UNDO, MF_BYCOMMAND |
                   (card && SendMessage(g_edit, EM_CANUNDO, 0, 0)
                    ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_CUT, MF_BYCOMMAND |
                   (card && has_sel ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_COPY, MF_BYCOMMAND |
                   (card && has_sel ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_PASTE, MF_BYCOMMAND |
                   (card && IsClipboardFormatAvailable(CF_TEXT)
                    ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_RESTORE, MF_BYCOMMAND |
                   (card && SendMessage(g_edit, EM_GETMODIFY, 0, 0)
                    ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_FINDNEXT, MF_BYCOMMAND |
                   (card && g_find[0] ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, IDM_FIND, MF_BYCOMMAND |
                   (card ? MF_ENABLED : MF_GRAYED));
    CheckMenuItem(m, IDM_CARDVIEW, MF_BYCOMMAND |
                  (g_list ? MF_UNCHECKED : MF_CHECKED));
    CheckMenuItem(m, IDM_LISTVIEW, MF_BYCOMMAND |
                  (g_list ? MF_CHECKED : MF_UNCHECKED));
}

static void command(UINT id)
{
    switch (id) {
    case IDM_PRINT:     if (g_n) print_cards(0); return;
    case IDM_PRINTALL:  if (g_n) print_cards(1); return;
    case IDM_PAGESETUP: {
        char cap[16];

        str(9, cap, sizeof cap, "Cardfile");
        prt_page_dialog(g_main, g_inst, "CF_PAGESETUP", 310, 12, cap,
                        &g_page);
        return;
    }
    case IDM_PRINTSETUP: prt_setup(g_main); return;

    case IDM_NEW:
        if (!offer_save()) return;
        deck_clear();
        g_file[0] = '\0';
        g_dirty = 0;
        retitle();
        reshown();
        return;

    case IDM_OPEN: {
        char path[MAXFILE];

        if (!offer_save()) return;
        path[0] = '\0';
        if (ask_file(769, path, 0)) open_deck(path);
        return;
    }

    case IDM_SAVE:
        if (*g_file) write_deck(g_file); else save_as();
        return;

    case IDM_SAVEAS:
        save_as();
        return;

    case IDM_MERGE: {
        char path[MAXFILE];

        path[0] = '\0';
        flush();
        if (ask_file(772, path, 0) && read_deck(path) > 0) {
            g_dirty = 1;
            reshown();
        }
        return;
    }

    case IDM_EXIT:
        SendMessage(g_main, WM_CLOSE, 0, 0);
        return;

    case IDM_UNDO:    SendMessage(g_edit, EM_UNDO, 0, 0); return;
    case IDM_CUT:     SendMessage(g_edit, WM_CUT, 0, 0);  return;
    case IDM_COPY:    SendMessage(g_edit, WM_COPY, 0, 0); return;
    case IDM_PASTE:   SendMessage(g_edit, WM_PASTE, 0, 0); return;

    case IDM_RESTORE:
        /* The body as the card holds it, which is as it was when the
           card came to the front. */
        lstrcpyn(g_buf, text_of(g_order[g_cur]), SLOT);
        SetWindowText(g_edit, g_buf);
        SendMessage(g_edit, EM_SETMODIFY, 0, 0);
        return;

    case IDM_INDEX:     index_card();     return;
    case IDM_ADD:       add_card();       return;
    case IDM_DELETE:    delete_card();    return;
    case IDM_DUPLICATE: duplicate_card(); return;

    case IDM_CARDVIEW:  if (g_list) set_view(0);  return;
    case IDM_LISTVIEW:  if (!g_list) set_view(1); return;

    case IDM_GOTO:
        if (ask_line("GOTODLG", "") && g_dlgtext[0]) go_to(g_dlgtext);
        return;

    case IDM_FIND:
        if (!g_list && DialogBox(g_inst, "FINDDLG", g_main, FindProc))
            find_next();
        return;

    case IDM_FINDNEXT:
        find_next();
        return;

    case IDM_HELPCONTENTS:
    case IDM_HELPSEARCH:
    case IDM_HELPHOW: {
        char hlp[24];

        str(18, hlp, sizeof hlp, "cardfile.hlp");
        WinHelp(g_main, hlp, HELP_INDEX, 0L);
        return;
    }

    case IDM_ABOUT:
        MessageBox(g_main, "Cardfile\n\nMullion - a clean-room desktop",
                   "About Cardfile", MB_OK);
        return;
    }
}

long FAR PASCAL _export CardfileWndProc(HWND hwnd, UINT msg, UINT wParam,
                                        LONG lParam)
{
    switch (msg) {
    case WM_CREATE:
        g_main = hwnd;
        make_children(hwnd);
        reshown();
        retitle();
        return 0;

    case WM_SIZE:
        if (wParam != SIZEICONIC) layout_main(LOWORD(lParam), HIWORD(lParam));
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        RECT c;
        HDC hdc = BeginPaint(hwnd, &ps);

        /* The rule under the status strip, the full width. */
        GetClientRect(hwnd, &c);
        MoveTo(hdc, 0, g_strip);
        LineTo(hdc, c.right, g_strip);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_SETFOCUS:
        SetFocus(g_list ? g_lbox : g_edit);
        return 0;

    case WM_HSCROLL:
        /* The status strip's arrows: the card behind, or the one at the
           back. */
        if (wParam == SB_LINEDOWN || wParam == SB_PAGEDOWN)
            front(g_cur + 1);
        else if (wParam == SB_LINEUP || wParam == SB_PAGEUP)
            front(g_cur - 1);
        return 0;

    case WM_INITMENU:
        initmenu((HMENU)wParam);
        return 0;

    case WM_COMMAND:
        if (wParam == ID_LIST) {
            WORD code = HIWORD(lParam);

            if (code == LBN_SELCHANGE) {
                int sel = (int)SendMessage(g_lbox, LB_GETCURSEL, 0, 0);

                if (sel >= 0 && sel != g_cur) front(sel);
            } else if (code == LBN_DBLCLK) {
                index_card();
            }
            return 0;
        }
        command(wParam);
        return 0;

    case WM_QUERYENDSESSION:
        return offer_save();

    case WM_CLOSE:
        if (!offer_save()) return 0;
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        WinHelp(hwnd, "cardfile.hlp", HELP_QUIT, 0L);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProc(hwnd, msg, wParam, lParam);
}

int PASCAL WinMain(HANDLE inst, HANDLE prev, LPSTR cmdline, int show)
{
    WNDCLASS wc;
    HWND hwnd;
    MSG msg;
    HANDLE accel;

    g_inst = inst;
    metrics();
    prt_page_defaults(g_inst, 45, &g_page);

    if (!prev) {
        wc.style         = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc   = CardfileWndProc;
        wc.cbClsExtra    = 0;
        wc.cbWndExtra    = 0;
        wc.hInstance     = inst;
        wc.hIcon         = LoadIcon(inst, "CF_ICON");
        wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = GetStockObject(WHITE_BRUSH);
        wc.lpszMenuName  = "CF_MENU";
        wc.lpszClassName = "Cardfile";
        if (!RegisterClass(&wc)) return 0;

        wc.style         = CS_DBLCLKS;
        wc.lpfnWndProc   = CardsWndProc;
        wc.hIcon         = NULL;
        wc.lpszMenuName  = NULL;
        wc.lpszClassName = "Card";
        if (!RegisterClass(&wc)) return 0;
    }

    /* A multiple of the card: four thirds of its width by seven
       quarters of its height - measured. */
    hwnd = CreateWindow("Cardfile", "Cardfile", WS_OVERLAPPEDWINDOW,
                        CW_USEDEFAULT, 0, g_cardw * 4 / 3, g_cardh * 7 / 4,
                        NULL, NULL, inst, NULL);
    if (!hwnd) return 0;

    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);

    /* A deck named on the command line, copied near first because the
       small model would truncate the pointer. */
    if (cmdline && *cmdline) {
        char path[MAXFILE];
        int i = 0;

        while (*cmdline == ' ') cmdline++;
        while (cmdline[i] && i < MAXFILE - 1) { path[i] = cmdline[i]; i++; }
        path[i] = '\0';
        if (path[0]) open_deck(path);
    }

    accel = LoadAccelerators(inst, "CF_ACCEL");
    while (GetMessage(&msg, NULL, 0, 0)) {
        if (accel && TranslateAccelerator(hwnd, accel, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    return msg.wParam;
}
