/*
 * pifedit.c - PIF Editor, written here.
 *
 * Milestone 17.9, the third of its long tail. Program Manager's Main
 * group has started Microsoft's PIFEDIT.EXE since 16.17; it starts this
 * now. A PIF is a program information file - what Windows wanted to
 * know about a DOS program before running it - and nothing here runs
 * DOS programs yet, so this edits a file 18's DOS box will one day read.
 * That is the honest scope: the form, the file, and nothing behind them.
 *
 * **EVERYTHING THAT COULD BE MEASURED WAS MEASURED OUT OF THE REAL
 * PIFEDIT.EXE**, and three instruments did it:
 *
 *   - its RESOURCES: the menu, the accelerator, the three dialog
 *     templates control for control, the strings, and the status line's
 *     table of one line per control - all in pifedit.rc at their ids;
 *   - its CODE, disassembled, for the three things no resource says:
 *     how big the window is, how the status line is drawn, and how the
 *     form scrolls when the window is too short for it. Each rule is
 *     written out where it is used, in the real one's own terms;
 *   - and FILES IT SAVED, on this kernel, driven field by field from
 *     the QEMU monitor - one save per change, each diffed against the
 *     one before - which is where every offset and bit below came from.
 *
 * **THE FILE IS HELD AS AN IMAGE, NOT AS A STRUCTURE.** A PIF is a DOS
 * header of 0x171 bytes followed by named extension blocks, and the
 * real one reads a file into a buffer, edits the bytes the form owns and
 * writes the buffer back. Everything it does not own therefore survives
 * a round trip - including bytes after a string's terminator, which is
 * why a new file's template below has the odd `00 00` the real one's
 * default carries in its parameter field.
 */

#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>

/* SHELL.22, which the vendor's header does not declare. */
int FAR PASCAL ShellAbout(HWND, LPSTR, LPSTR, HICON);

/* ---- the real one's ids, out of its MENU and DIALOG resources ----- */

#define IDM_OPEN        10
#define IDM_SAVE        11
#define IDM_NEW         12
#define IDM_SAVEAS      13
#define IDM_ABOUT       14
#define IDM_EXIT        15
#define IDM_HELPKEY     16      /* the F1 accelerator */
#define IDM_STANDARD    17
#define IDM_ENHANCED    18
#define IDM_HELPSTD     34
#define IDM_HELPENH     35
#define IDM_HELPADV     36
#define IDM_HELPSEARCH  37
#define IDM_CONTENTS    0xFFFF
#define IDM_HOWTOUSE    0xFFFC

#define IDC_PROG        100
#define IDC_TITLE       101
#define IDC_PARAMS      102
#define IDC_DIR         103
#define IDC_KBREQ       104
#define IDC_KBDES       105
#define IDC_ADVANCED    90
#define IDC_HOTKEY      615

/* ---- the file ------------------------------------------------------ */

#define PIF_SIZE        0x221   /* what the real one writes, measured */
#define PIF_DOS         0x171   /* the DOS header, before any block */

/* The DOS header, per the diffs. */
#define O_CSUM          0x01    /* the sum of bytes 2 to 0x170 */
#define O_TITLE         0x02    /* 30, space padded, no terminator */
#define O_MAXMEM        0x20
#define O_MINMEM        0x22
#define O_PROG          0x24    /* 63, upper case */
#define O_FLAGS1        0x63
#define O_DIR           0x65    /* 64, upper case */
#define O_PARAMS        0xA5    /* 64, as typed */
#define O_VIDEO         0xED
#define O_FLAGS2        0x16F

/* The extension blocks: a sixteen-byte name, then the offset of the
   next header, the offset of this block's data and its length. */
#define B_386           "WINDOWS 386 3.0"

/* Inside the 386 block's data, from where the chain says it is. */
#define O386_FLAGS      0x10    /* execution, display, reserved keys */
#define O386_VIDEO      0x14    /* video memory, high nibble */
#define O386_HKSCAN     0x18    /* the shortcut key's scan code */
#define O386_HKMODS     0x1A    /* and its shift state */
#define O386_HKFLAGS    0x1C    /* 0x0F whenever there is one */
#define O386_HKEXT      0x1E    /* the key is an extended one */
#define O386_PARAMS     0x28    /* 64, as typed */
#define B_286           "WINDOWS 286 3.0"

static BYTE g_pif[PIF_SIZE];
static int  g_o386, g_o286;     /* where each block's data is */

/*
 * A new file, which is the real one's own default as it saves it: read
 * off T1.PIF, saved with nothing changed but a program name.
 */
static void fill(int at, int n, BYTE c)
{
    int i;

    for (i = 0; i < n; i++) g_pif[at + i] = c;
}

static void put16(int at, WORD v)
{
    g_pif[at] = (BYTE)v;
    g_pif[at + 1] = (BYTE)(v >> 8);
}

static WORD get16(int at)
{
    return (WORD)(g_pif[at] | (g_pif[at + 1] << 8));
}

static void put_name(int at, const char *name, WORD next, WORD data,
                     WORD len)
{
    int i;

    fill(at, 16, 0);
    for (i = 0; name[i]; i++) g_pif[at + i] = name[i];
    put16(at + 16, next);
    put16(at + 18, data);
    put16(at + 20, len);
}

static void pif_default(void)
{
    static const BYTE e5[10] = { 0x7F, 0x01, 0x00, 0xFF, 0x19, 0x50,
                                 0x00, 0x00, 0x07, 0x00 };
    static const BYTE d386[22] = { 0x80, 0x02, 0x80, 0x00, 0x64, 0x00,
                                   0x32, 0x00, 0x00, 0x04, 0x00, 0x00,
                                   0x00, 0x04, 0x00, 0x00, 0x08, 0x10,
                                   0x02, 0x00, 0x1F, 0x00 };
    int i;

    fill(0, PIF_SIZE, 0);
    fill(O_TITLE, 30, ' ');
    put16(O_MAXMEM, 128);
    put16(O_MINMEM, 128);
    fill(O_PROG + 1, 62, ' ');
    g_pif[O_FLAGS1] = 0x10;
    fill(O_DIR + 1, 63, ' ');
    fill(O_PARAMS + 2, 62, ' ');
    for (i = 0; i < 10; i++) g_pif[0xE5 + i] = e5[i];
    g_pif[O_FLAGS2] = 0xE0;
    g_pif[0x170] = 0x60;

    put_name(0x171, "MICROSOFT PIFEX", 0x0187, 0x0000, PIF_DOS);
    put_name(0x187, B_386, 0x0205, 0x019D, 0x0068);
    for (i = 0; i < 22; i++) g_pif[0x19D + i] = d386[i];
    put_name(0x205, B_286, 0xFFFF, 0x021B, 0x0006);
    g_o386 = 0x19D;
    g_o286 = 0x21B;
}

static void pif_checksum(void)
{
    BYTE sum = 0;
    int i;

    for (i = 2; i < PIF_DOS; i++) sum = (BYTE)(sum + g_pif[i]);
    g_pif[O_CSUM] = sum;
}

/* ---- the fields, as the diffs found them ---------------------------- */

/*
 * One row per control: which mode's form it is on, where its bytes are,
 * and what kind of thing it is. `base` says which part of the file the
 * offset is counted from, because the two blocks can be anywhere a
 * file put them.
 */
#define F_CHECK   1     /* a bit, set when ticked */
#define F_NUM     2     /* a word */
#define F_NUM2    3     /* a word written at two offsets */
#define F_CHECKN  4     /* a bit, set when NOT ticked */

#define M_STD     1
#define M_ENH     2
#define M_ADV     4
#define M_BOTH    (M_STD | M_ENH)

#define B_DOS     0
#define B_X386    1
#define B_X286    2

struct field {
    int  modes, id, kind, base, off, mask, off2;
};

static const struct field g_fields[] = {
    /* Both forms */
    { M_BOTH, 500, F_CHECK, B_DOS,  O_FLAGS1, 0x10, 0 },   /* close */

    /* Standard mode */
    { M_STD, IDC_KBREQ, F_NUM2, B_DOS, O_MINMEM, 0, O_MAXMEM },
    { M_STD, 607, F_NUM,   B_X286, 2, 0, 0 },       /* XMS required */
    { M_STD, 608, F_NUM,   B_X286, 0, 0, 0 },       /* XMS limit */
    { M_STD, 201, F_CHECK, B_DOS,  O_FLAGS1, 0x80, 0 },   /* COM1 */
    { M_STD, 204, F_CHECK, B_DOS,  O_FLAGS1, 0x40, 0 },   /* COM2 */
    { M_STD, 206, F_CHECK, B_X286, 5, 0x40, 0 },          /* COM3 */
    { M_STD, 207, F_CHECK, B_X286, 5, 0x80, 0 },          /* COM4 */
    { M_STD, 203, F_CHECK, B_DOS,  O_FLAGS2, 0x10, 0 },   /* Keyboard */
    { M_STD, 400, F_CHECK, B_DOS,  O_FLAGS1, 0x08, 0 },   /* no exch */
    { M_STD, 300, F_CHECK, B_DOS,  O_FLAGS1, 0x04, 0 },   /* no switch */
    /* The reserved keys and No Save Screen share one byte of the 286
       block, measured one tick at a time. */
    { M_STD, 616, F_CHECK, B_X286, 4, 0x01, 0 },          /* Alt+Tab */
    { M_STD, 617, F_CHECK, B_X286, 4, 0x02, 0 },          /* Alt+Esc */
    { M_STD, 620, F_CHECK, B_X286, 4, 0x04, 0 },          /* Alt+PrtSc */
    { M_STD, 621, F_CHECK, B_X286, 4, 0x08, 0 },          /* PrtSc */
    { M_STD, 622, F_CHECK, B_X286, 4, 0x10, 0 },          /* Ctrl+Esc */
    { M_STD, 308, F_CHECK, B_X286, 4, 0x20, 0 },          /* no save */

    /* 386 enhanced: the numbers are words at the front of its block,
       desired before required as the real one lays them out, and the
       execution flags share a byte with the display usage. */
    { M_ENH, IDC_KBDES, F_NUM, B_X386, 0x00, 0, 0 },
    { M_ENH, IDC_KBREQ, F_NUM, B_X386, 0x02, 0, 0 },
    { M_ENH, 605, F_NUM,   B_X386, 0x08, 0, 0 },      /* EMS limit */
    { M_ENH, 604, F_NUM,   B_X386, 0x0A, 0, 0 },      /* EMS required */
    { M_ENH, 608, F_NUM,   B_X386, 0x0C, 0, 0 },      /* XMS limit */
    { M_ENH, 607, F_NUM,   B_X386, 0x0E, 0, 0 },      /* XMS required */
    { M_ENH, 610, F_CHECK, B_X386, 0x10, 0x02, 0 },   /* Background */
    { M_ENH, 613, F_CHECK, B_X386, 0x10, 0x04, 0 },   /* Exclusive */

    /*
     * Advanced Options, every one measured by ticking it and saving.
     * **THREE ARE STORED THE OTHER WAY ROUND** - the monitor ports and
     * Uses High Memory Area are set when NOT ticked - which no diff can
     * say on its own: the photograph of the dialog afterwards is what
     * settled which way each bit reads.
     */
    { M_ADV, 601, F_NUM,    B_X386, 0x04, 0, 0 },     /* foreground */
    { M_ADV, 602, F_NUM,    B_X386, 0x06, 0, 0 },     /* background */
    { M_ADV, 614, F_CHECK,  B_X386, 0x10, 0x01, 0 },  /* allow close */
    { M_ADV, 616, F_CHECK,  B_X386, 0x10, 0x20, 0 },  /* Alt+Tab */
    { M_ADV, 617, F_CHECK,  B_X386, 0x10, 0x40, 0 },  /* Alt+Esc */
    { M_ADV, 619, F_CHECK,  B_X386, 0x10, 0x80, 0 },  /* Alt+Space */
    { M_ADV, 618, F_CHECK,  B_X386, 0x11, 0x01, 0 },  /* Alt+Enter */
    { M_ADV, 620, F_CHECK,  B_X386, 0x11, 0x02, 0 },  /* Alt+PrtSc */
    { M_ADV, 621, F_CHECK,  B_X386, 0x11, 0x04, 0 },  /* PrtSc */
    { M_ADV, 622, F_CHECK,  B_X386, 0x11, 0x08, 0 },  /* Ctrl+Esc */
    { M_ADV, 603, F_CHECK,  B_X386, 0x11, 0x10, 0 },  /* detect idle */
    { M_ADV, 623, F_CHECKN, B_X386, 0x11, 0x20, 0 },  /* uses HMA */
    { M_ADV, 606, F_CHECK,  B_X386, 0x11, 0x80, 0 },  /* EMS locked */
    { M_ADV, 609, F_CHECK,  B_X386, 0x12, 0x01, 0 },  /* XMS locked */
    { M_ADV, 624, F_CHECK,  B_X386, 0x12, 0x02, 0 },  /* fast paste */
    { M_ADV, 625, F_CHECK,  B_X386, 0x12, 0x04, 0 },  /* lock app */
    { M_ADV, 700, F_CHECK,  B_X386, 0x14, 0x01, 0 },  /* emulate text */
    { M_ADV, 701, F_CHECKN, B_X386, 0x14, 0x02, 0 },  /* monitor text */
    { M_ADV, 702, F_CHECKN, B_X386, 0x14, 0x04, 0 },  /* monitor low */
    { M_ADV, 703, F_CHECKN, B_X386, 0x14, 0x08, 0 },  /* monitor high */
    { M_ADV, 704, F_CHECK,  B_X386, 0x14, 0x80, 0 },  /* retain video */
};

#define NFIELDS (sizeof g_fields / sizeof g_fields[0])

static int field_at(const struct field *f)
{
    switch (f->base) {
    case B_X386: return g_o386 + f->off;
    case B_X286: return g_o286 + f->off;
    }
    return f->off;
}

/* ---- the window's state -------------------------------------------- */

static HANDLE g_inst;
static HWND   g_main, g_dlg, g_adv;  /* g_adv: Advanced Options, modeless */
static int    g_mode;           /* M_STD or M_ENH */
static int    g_enh_running;    /* what INT 2Fh says Windows is in */
static int    g_dirty;
static char   g_file[144];      /* empty means untitled */
static HFONT  g_font;           /* the status line's, "Helv" 10pt */
static int    g_brd;            /* SM_CYBORDER, the real one's unit */
static int    g_band;           /* the status line's height */
static int    g_avgw, g_cyfont; /* the system font's, from an IC */
static int    g_vpos, g_vmax, g_vstep;
static HWND   g_focus;          /* what the status line describes */
static char   g_status[96];

static void str(int id, char *buf, int max, const char *fallback)
{
    if (!LoadString(g_inst, id, buf, max)) lstrcpy(buf, (LPSTR)fallback);
}

/*
 * **AM I IN 386 ENHANCED MODE?** The real one asks INT 2Fh AX=1600h,
 * which is the question its own log line names here, and the true
 * answer on this kernel is no - there is no V86 in long mode. So it
 * opens in standard mode, and so does this.
 */
extern int enh_check(void);
#pragma aux enh_check =         \
    "mov ax, 1600h"             \
    "int 2fh"                   \
    "and ax, 7fh"               \
    value [ax] modify [ax bx cx dx];

/* ---- the status line's text ---------------------------------------- */

/*
 * The real one's resource of type 259: an id and a line, for every
 * control on all three forms, every menu item and the system menu's
 * commands. Here it is RCDATA, a word and a terminated string at a
 * time, ending in a zero id.
 */
static void help_text(int id, char *out, int max)
{
    HANDLE res = FindResource(g_inst, "PIF_HELP", RT_RCDATA);
    HANDLE mem;
    LPSTR p;

    out[0] = '\0';
    if (!res) return;
    mem = LoadResource(g_inst, res);
    if (!mem) return;
    p = LockResource(mem);
    if (p) {
        for (;;) {
            WORD rid = (WORD)((BYTE)p[0] | ((BYTE)p[1] << 8));
            int n;

            if (!rid) break;
            p += 2;
            if (rid == (WORD)id) {
                for (n = 0; p[n] && n < max - 1; n++) out[n] = p[n];
                out[n] = '\0';
                break;
            }
            while (*p) p++;
            p++;
        }
        UnlockResource(mem);
    }
    FreeResource(mem);
}

/* Which window's band a line is for: the main window's, or Advanced
   Options' own, which the real one draws the same way at its foot. */
static void band_status(HWND w, char *line, int max, int id)
{
    help_text(id, line, max);
    if (w) {
        RECT rc;

        GetClientRect(w, &rc);
        rc.top = rc.bottom - g_band;
        InvalidateRect(w, &rc, FALSE);
    }
}

static void set_status(int id)
{
    band_status(g_main, g_status, sizeof g_status, id);
}

/*
 * **THE STATUS LINE, IN THE REAL ONE'S OWN TERMS.** Its unit is
 * SM_CYBORDER, g below, and its band is 7g plus the height and external
 * leading of a "Helv" 10 point font - 9g with the two below, which is
 * `g_band`. Read out of PIFEDIT.EXE's paint code at seg 1 0x100:
 *
 *   - a black rule g tall across the top;
 *   - button face round an inset box eight g in from each side;
 *   - the box's shadow on its top and left, its highlight on its bottom
 *     and right, one g each;
 *   - and the text inside it, opaque on the face, two g in from its
 *     left edge.
 *
 * The real one has a second branch for a display whose face and
 * highlight are the same colour - a monochrome screen - which this
 * system does not have.
 */
static void band_fill(HDC dc, int l, int t, int r, int b, HBRUSH br)
{
    RECT x;

    x.left = l; x.top = t; x.right = r; x.bottom = b;
    FillRect(dc, &x, br);
}

static void paint_band(HWND w, HDC dc, const char *line)
{
    RECT rc, tr;
    int g = g_brd, top, R, B;
    HBRUSH face, shadow, hi, frame;
    HFONT old;

    GetClientRect(w, &rc);
    R = rc.right;
    B = rc.bottom;
    top = B - g_band;

    face   = CreateSolidBrush(GetSysColor(COLOR_BTNFACE));
    shadow = CreateSolidBrush(GetSysColor(COLOR_BTNSHADOW));
    hi     = CreateSolidBrush(GetSysColor(COLOR_BTNHIGHLIGHT));
    frame  = CreateSolidBrush(GetSysColor(COLOR_WINDOWFRAME));

    band_fill(dc, 0, top + g, R, top + 3 * g, face);
    band_fill(dc, 0, B - 2 * g, R, B, face);
    band_fill(dc, 0, top + g, 8 * g, B, face);
    band_fill(dc, R - 8 * g, top + g, R, B, face);

    band_fill(dc, 8 * g, top + 3 * g, R - 8 * g, top + 4 * g, shadow);
    band_fill(dc, 8 * g, top + 3 * g, 9 * g, B - 2 * g, shadow);

    band_fill(dc, 8 * g, B - 3 * g, R - 8 * g, B - 2 * g, hi);
    band_fill(dc, R - 9 * g, top + 3 * g, R - 8 * g, B - 2 * g, hi);

    band_fill(dc, 0, top, R, top + g, frame);

    DeleteObject(face);
    DeleteObject(shadow);
    DeleteObject(hi);
    DeleteObject(frame);

    tr.left = 9 * g;
    tr.top = top + 4 * g;
    tr.right = R - 9 * g;
    tr.bottom = B - 3 * g;
    old = g_font ? SelectObject(dc, g_font) : 0;
    SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
    SetBkColor(dc, GetSysColor(COLOR_BTNFACE));
    ExtTextOut(dc, tr.left + 2 * g, tr.top, ETO_OPAQUE | ETO_CLIPPED, &tr,
               (LPSTR)line, lstrlen((LPSTR)line), NULL);
    if (old) SelectObject(dc, old);
}

/* ---- the form and the file ----------------------------------------- */

static void get_text(int id, char *buf, int max, int upper)
{
    GetDlgItemText(g_dlg, id, buf, max);
    if (upper) AnsiUpper(buf);
}

/* A string field is copied over what is there, terminator and all, and
   nothing after it is touched - which is what the real one's saves do. */
static void put_str(int at, int max, const char *s)
{
    int i;

    for (i = 0; s[i] && i < max - 1; i++) g_pif[at + i] = s[i];
    g_pif[at + i] = 0;
}

static void get_str(int at, int max, char *out)
{
    int i;

    for (i = 0; i < max - 1 && g_pif[at + i]; i++) out[i] = g_pif[at + i];
    out[i] = '\0';
}

/*
 * The table's half of a form: every row for this form, from the file
 * into the controls and back. One walk each way, used by the main
 * window's form and by Advanced Options alike, so the two cannot read
 * one byte two ways.
 */
static void fields_load(HWND d, int modes)
{
    unsigned i;

    for (i = 0; i < NFIELDS; i++) {
        const struct field *f = &g_fields[i];
        int at = field_at(f);

        if (!(f->modes & modes)) continue;
        if (f->kind == F_CHECK)
            CheckDlgButton(d, f->id, (g_pif[at] & f->mask) != 0);
        else if (f->kind == F_CHECKN)
            CheckDlgButton(d, f->id, (g_pif[at] & f->mask) == 0);
        else
            SetDlgItemInt(d, f->id, (int)get16(at), TRUE);
    }
}

static void fields_save(HWND d, int modes)
{
    unsigned i;

    for (i = 0; i < NFIELDS; i++) {
        const struct field *f = &g_fields[i];
        int at = field_at(f);

        if (!(f->modes & modes)) continue;
        if (f->kind == F_CHECK || f->kind == F_CHECKN) {
            int on = IsDlgButtonChecked(d, f->id) != 0;

            if (f->kind == F_CHECKN) on = !on;
            if (on) g_pif[at] |= f->mask;
            else    g_pif[at] &= ~f->mask;
        } else {
            BOOL ok;
            int v = (int)GetDlgItemInt(d, f->id, &ok, TRUE);

            put16(at, (WORD)v);
            if (f->kind == F_NUM2) put16(f->off2, (WORD)v);
        }
    }
}

/*
 * **EACH MODE HAS ITS OWN OPTIONAL PARAMETERS**, measured: typed into
 * the 386 enhanced form they go to the 386 block at 0x28 and leave the
 * DOS header's alone, which is how one PIF can carry different command
 * lines for the two modes.
 */
static int params_at(void)
{
    return g_mode == M_ENH ? g_o386 + O386_PARAMS : O_PARAMS;
}

static void form_load(void)
{
    char buf[80];
    int n;

    get_str(O_PROG, 63, buf);
    SetDlgItemText(g_dlg, IDC_PROG, buf);

    /* The title has no terminator: it is thirty characters, and the
       trailing spaces are padding rather than text. */
    for (n = 0; n < 30; n++) buf[n] = g_pif[O_TITLE + n];
    while (n > 0 && buf[n - 1] == ' ') n--;
    buf[n] = '\0';
    SetDlgItemText(g_dlg, IDC_TITLE, buf);

    get_str(params_at(), 64, buf);
    SetDlgItemText(g_dlg, IDC_PARAMS, buf);
    get_str(O_DIR, 64, buf);
    SetDlgItemText(g_dlg, IDC_DIR, buf);

    fields_load(g_dlg, g_mode);

    if (g_mode == M_STD) {
        CheckRadioButton(g_dlg, 301, 302,
                         (g_pif[O_FLAGS1] & 0x02) ? 302 : 301);
    } else {
        BYTE v = g_pif[g_o386 + O386_VIDEO];

        CheckRadioButton(g_dlg, 611, 612,
                         (g_pif[g_o386 + O386_FLAGS] & 0x08) ? 612 : 611);
        CheckRadioButton(g_dlg, 705, 707,
                         (v & 0x40) ? 707 : (v & 0x20) ? 706 : 705);
    }
}

static void form_save(void)
{
    char buf[80];
    int n;

    get_text(IDC_PROG, buf, 63, 1);
    put_str(O_PROG, 63, buf);

    get_text(IDC_TITLE, buf, 31, 0);
    for (n = 0; n < 30; n++) g_pif[O_TITLE + n] = ' ';
    for (n = 0; buf[n] && n < 30; n++) g_pif[O_TITLE + n] = buf[n];

    get_text(IDC_PARAMS, buf, 64, 0);
    put_str(params_at(), 64, buf);
    get_text(IDC_DIR, buf, 64, 1);
    put_str(O_DIR, 64, buf);

    fields_save(g_dlg, g_mode);

    /*
     * **GRAPHICS IS TWO BITS IN TWO PLACES**, measured: bit 1 of the
     * first flags byte and bit 4 of the byte at 0xED, which the real
     * one sets and clears together.
     */
    if (g_mode == M_STD) {
        if (IsDlgButtonChecked(g_dlg, 302)) {
            g_pif[O_FLAGS1] |= 0x02;
            g_pif[O_VIDEO]  |= 0x10;
        } else {
            g_pif[O_FLAGS1] &= ~0x02;
            g_pif[O_VIDEO]  &= ~0x10;
        }
    } else {
        /*
         * 386 enhanced mode's two radio groups: Full Screen is one bit
         * of the execution byte, and the video memory is one of three
         * bits in a byte whose low nibble the form does not own.
         */
        BYTE *v = &g_pif[g_o386 + O386_VIDEO];

        if (IsDlgButtonChecked(g_dlg, 612)) g_pif[g_o386 + O386_FLAGS] |= 0x08;
        else                                g_pif[g_o386 + O386_FLAGS] &= ~0x08;
        *v &= ~0x70;
        *v |= IsDlgButtonChecked(g_dlg, 707) ? 0x40
            : IsDlgButtonChecked(g_dlg, 706) ? 0x20 : 0x10;
    }
}

/* ---- reading and writing it ---------------------------------------- */

static void say(int id, const char *fallback)
{
    char msg[200], cap[32];

    str(id, msg, sizeof msg, fallback);
    str(0, cap, sizeof cap, "PIF Editor");
    MessageBox(g_main, msg, cap, MB_OK | MB_ICONEXCLAMATION);
}

/*
 * The blocks are found by NAME, walking the chain from the PIFEX
 * header, because a file is entitled to put them anywhere - which is
 * also why the offsets above are counted from where each block's data
 * turned out to be.
 */
static int find_blocks(long len)
{
    int at = PIF_DOS;

    g_o386 = g_o286 = 0;
    if (len < PIF_DOS + 22) return 0;
    if (lstrcmp((LPSTR)&g_pif[at], "MICROSOFT PIFEX") != 0) return 0;
    for (;;) {
        WORD next = get16(at + 16), data = get16(at + 18);

        if (lstrcmp((LPSTR)&g_pif[at], B_386) == 0) g_o386 = data;
        if (lstrcmp((LPSTR)&g_pif[at], B_286) == 0) g_o286 = data;
        if (next == 0xFFFF || next <= at || (long)next + 22 > len) break;
        at = next;
    }
    return g_o386 && g_o286;
}

static int load(const char *path)
{
    int h = _lopen((LPSTR)path, OF_READ);
    long len;

    if (h < 0) { say(1, "There is no such file."); return 0; }
    len = _llseek(h, 0, 2);
    _llseek(h, 0, 0);
    if (len > PIF_SIZE) {
        _lclose(h);
        say(20, "This file is too big to be a PIF.");
        return 0;
    }
    pif_default();
    _lread(h, (LPSTR)g_pif, (WORD)len);
    _lclose(h);

    /*
     * **A FILE WITH ONLY A DOS HEADER IS AN OLD WINDOWS PIF**, and the
     * real one says so in string 22 and converts it on save. Converting
     * is putting the default blocks back after what was read.
     */
    if (!find_blocks(len)) {
        BYTE keep[PIF_DOS];
        int i;

        for (i = 0; i < PIF_DOS; i++) keep[i] = g_pif[i];
        pif_default();
        for (i = 0; i < PIF_DOS; i++) g_pif[i] = keep[i];
        say(22, "This PIF was made by an older PIF Editor.");
    }
    return 1;
}

static int store(const char *path)
{
    int h;

    form_save();
    pif_checksum();
    h = _lcreat((LPSTR)path, 0);
    if (h < 0) { say(3, "The PIF could not be created."); return 0; }
    _lwrite(h, (LPSTR)g_pif, PIF_SIZE);
    _lclose(h);
    g_dirty = 0;
    return 1;
}

/* ---- the title ------------------------------------------------------ */

static void retitle(void)
{
    char pre[32], name[32], out[180];
    const char *p = g_file;
    int i;

    str(19, pre, sizeof pre, "PIF Editor - ");
    str(40, name, sizeof name, "(Untitled)");
    for (i = 0; g_file[i]; i++)
        if (g_file[i] == '\\' || g_file[i] == ':') p = g_file + i + 1;
    lstrcpy(out, pre);
    lstrcat(out, (LPSTR)(*p ? p : name));
    SetWindowText(g_main, out);
}

/* ---- the file dialogs ---------------------------------------------- */

static int ask_file(int saving, char *out)
{
    OPENFILENAME ofn;
    char filter[80], tail[32];
    int n, i;

    str(52, filter, sizeof filter, "PIF Files (*.PIF)");
    n = lstrlen(filter) + 1;
    lstrcpy(filter + n, "*.PIF");
    n += 6;
    str(53, tail, sizeof tail, "All Files (*.*)");
    for (i = 0; tail[i]; i++) filter[n + i] = tail[i];
    n += i + 1;
    lstrcpy(filter + n, "*.*");
    n += 4;
    filter[n] = '\0';

    for (i = 0; i < (int)sizeof(OPENFILENAME); i++) ((char *)&ofn)[i] = 0;
    ofn.lStructSize = sizeof(OPENFILENAME);
    ofn.hwndOwner = g_main;
    ofn.lpstrFilter = filter;
    ofn.nFilterIndex = 1;
    ofn.lpstrFile = out;
    ofn.nMaxFile = 144;
    ofn.lpstrDefExt = "PIF";
    ofn.Flags = saving ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST;
    return saving ? GetSaveFileName(&ofn) : GetOpenFileName(&ofn);
}

/* What is typed is checked before it is written, with the real one's
   own words: a name of more than eight characters, and an extension
   that is not one DOS runs. Both offer OK to carry on regardless. */
static int check_program(void)
{
    char buf[80], cap[32], msg[200];
    int i, start = 0, dot = -1;

    get_text(IDC_PROG, buf, sizeof buf, 1);
    for (i = 0; buf[i]; i++) {
        if (buf[i] == '\\' || buf[i] == ':') { start = i + 1; dot = -1; }
        else if (buf[i] == '.') dot = i;
    }
    str(0, cap, sizeof cap, "PIF Editor");
    if (!buf[start] || (dot < 0 ? i : dot) - start > 8) {
        str(15, msg, sizeof msg, "That program name is not allowed.");
        return MessageBox(g_main, msg, cap,
                          MB_OKCANCEL | MB_ICONEXCLAMATION) == IDOK;
    }
    if (dot < 0 || (lstrcmp(buf + dot, ".EXE") && lstrcmp(buf + dot, ".COM")
                    && lstrcmp(buf + dot, ".BAT"))) {
        str(14, msg, sizeof msg, "The program name has the wrong ending.");
        return MessageBox(g_main, msg, cap,
                          MB_OKCANCEL | MB_ICONEXCLAMATION) == IDOK;
    }
    return 1;
}

static int save_as(void)
{
    char path[144];

    lstrcpy(path, g_file);
    if (!check_program()) return 0;
    if (!ask_file(1, path)) return 0;
    /* Upper case, as the real one's _lcreat and its title both are:
       measured, "C:\T1.PIF" for a name typed "t1.pif". */
    AnsiUpper(path);
    if (!store(path)) return 0;
    lstrcpy(g_file, path);
    retitle();
    return 1;
}

/* Answers TRUE if the caller may go on: string 7, and three buttons,
   because Cancel means "do not do what prompted me". */
static int offer_save(void)
{
    char msg[64], cap[32];
    int a;

    if (!g_dirty) return 1;
    str(7, msg, sizeof msg, "Save current changes?");
    str(0, cap, sizeof cap, "PIF Editor");
    a = MessageBox(g_main, msg, cap, MB_YESNOCANCEL | MB_ICONEXCLAMATION);
    if (a == IDCANCEL) return 0;
    if (a == IDNO) return 1;
    if (*g_file) {
        if (!check_program()) return 0;
        return store(g_file);
    }
    return save_as();
}

/* ---- the window's shape --------------------------------------------- */

/*
 * **HOW BIG THE WINDOW IS, IN THE REAL ONE'S OWN TERMS**, read out of
 * PIFEDIT.EXE's code at seg 1 0x1212: wide enough for the right edge of
 * one control plus one average character, and tall enough for the
 * bottom of another plus a third of its own height and the status
 * band. Which two it measures is the mode: the Start-up Directory field
 * and Alt+PrtSc in standard mode, Background and Close Window on Exit
 * in 386 enhanced. Then the frame, the caption and the menu bar, and no
 * taller than the screen less two lines of the system font.
 */
static void wanted_client(int *w, int *h)
{
    RECT d, a, b;
    int ida = g_mode == M_STD ? IDC_DIR : 610;
    int idb = g_mode == M_STD ? 620 : 500;

    GetWindowRect(g_dlg, &d);
    GetWindowRect(GetDlgItem(g_dlg, ida), &a);
    GetWindowRect(GetDlgItem(g_dlg, idb), &b);
    *w = g_avgw + a.right - d.left;
    *h = (b.bottom - b.top) / 3 + b.bottom - d.top + g_band;
}

/* The window height the form asks for, before the screen's cap. */
static int wanted_cy(void)
{
    int w, h;

    wanted_client(&w, &h);
    return h + GetSystemMetrics(SM_CYCAPTION) + GetSystemMetrics(SM_CYMENU)
             + 2 * GetSystemMetrics(SM_CYFRAME);
}

static void fit_window(void)
{
    int w, h, cx, cy, cap;

    wanted_client(&w, &h);
    cx = w + 2 * GetSystemMetrics(SM_CXFRAME);
    cy = wanted_cy();
    cap = GetSystemMetrics(SM_CYSCREEN) + 2 * GetSystemMetrics(SM_CYFRAME)
          - 2 * g_cyfont;
    if (cy > cap) cy = cap;
    SetWindowPos(g_main, 0, 0, 0, cx, cy,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

/*
 * **AND WHEN THE WINDOW IS TOO SHORT, THE FORM SCROLLS IN ROWS** - the
 * pitch between the first two fields, which is what the real one steps
 * by - and the scroll bar goes when there is nothing to scroll: the
 * real one says so with SetScrollRange(0, 0), which in 3.x removes it,
 * and it has no other way to.
 */
/*
 * **COUNTED IN WINDOW TERMS, NOT CLIENT TERMS**, which is what a window
 * the rule sized never scrolling needs. Counted against the client it
 * was one pixel short on every form - SM_CYMENU here is the bar without
 * the rule under it, so the client a rule-sized window gets is a pixel
 * less than the sum it was sized from - and the form scrolled by one
 * row. The real one, measured on this kernel with the same metrics,
 * shows no bar; comparing the window's height with the height the rule
 * asks for is the comparison that agrees with it.
 */
static void layout(void)
{
    RECT rc, a, b, wr;
    int avail, excess, n;

    if (!g_dlg) return;
    GetClientRect(g_main, &rc);
    avail = rc.bottom - g_band;
    GetWindowRect(GetDlgItem(g_dlg, IDC_PROG), &a);
    GetWindowRect(GetDlgItem(g_dlg, IDC_TITLE), &b);
    g_vstep = b.top - a.top;
    if (g_vstep <= 0) g_vstep = 1;

    GetWindowRect(g_main, &wr);
    excess = wanted_cy() - (wr.bottom - wr.top);
    n = excess > 0 ? (excess + g_vstep - 1) / g_vstep : 0;
    /*
     * EVERY time, as the real one does: the window is created with
     * WS_VSCROLL, and it is this call with an empty range that takes
     * the bar away - so a version that called it only on a change left
     * an empty bar on a form that fits. Showing or hiding the bar sends
     * WM_SIZE back here, which the guard turns into one pass.
     */
    {
        static int busy;

        if (busy) return;
        busy = 1;
        g_vmax = n;
        if (g_vpos > n) g_vpos = n;
        SetScrollRange(g_main, SB_VERT, 0, n, FALSE);
        if (n) SetScrollPos(g_main, SB_VERT, g_vpos, TRUE);
        busy = 0;
        GetClientRect(g_main, &rc);
        avail = rc.bottom - g_band;
    }
    SetWindowPos(g_dlg, 0, 0, -g_vpos * g_vstep, rc.right,
                 avail + g_vpos * g_vstep, SWP_NOZORDER | SWP_NOACTIVATE);
}

/* ---- the shortcut key ----------------------------------------------- */

/*
 * **"PifHKy" IS THE REAL ONE'S OWN CLASS NAME**, out of template 3, for
 * a field that shows a key combination rather than text. One per
 * process is ever open - Advanced Options is one window - so its state is
 * here rather than in window words.
 */
#define HK_SHIFT  0x01
#define HK_CTRL   0x02
#define HK_ALT    0x04

static WORD g_hk_vk;            /* zero is None */
static WORD g_hk_scan;
static BYTE g_hk_mods;
static BYTE g_hk_ext;           /* an extended key, E0-prefixed */
static HWND g_hk_wnd;

/* One key's own name, which is the keyboard driver's word for it rather
   than anything spelled here. */
static int key_name(WORD scan, char *out, int max)
{
    int n = GetKeyNameText((LONG)scan << 16, out, max);

    if (n <= 0) out[0] = '\0';
    return n > 0;
}

/*
 * **THE TEXT IS BUILT THE WAY THE REAL ONE BUILDS IT**, out of its own
 * code at seg 1 0x2804: Alt, then Ctrl, then Shift, then the key, each
 * modifier's NAME asked of GetKeyNameText through MapVirtualKey rather
 * than typed, and joined by string 32, "+". So the photograph's
 * "Alt+Ctrl+Z" is the order, and the words are the keyboard's. A key
 * with no name, or no Alt or Ctrl, is not a shortcut, and the real one
 * says so in string 25 and goes back to None.
 */
static int hk_text(char *out, int max)
{
    char part[24], plus[4];
    int any = 0;

    out[0] = '\0';
    if (!g_hk_vk) {
        str(24, out, max, "None");
        return 1;
    }
    str(32, plus, sizeof plus, "+");
    if (g_hk_mods & HK_ALT) {
        key_name((WORD)MapVirtualKey(VK_MENU, 0), part, sizeof part);
        lstrcat(out, part);
        any = 1;
    }
    if (g_hk_mods & HK_CTRL) {
        if (any) lstrcat(out, plus);
        key_name((WORD)MapVirtualKey(VK_CONTROL, 0), part, sizeof part);
        lstrcat(out, part);
        any = 1;
    }
    if (g_hk_mods & HK_SHIFT) {
        if (any) lstrcat(out, plus);
        key_name((WORD)MapVirtualKey(VK_SHIFT, 0), part, sizeof part);
        lstrcat(out, part);
        any = 1;
    }
    if (any) lstrcat(out, plus);
    if (!key_name((WORD)(g_hk_scan | (g_hk_ext ? 0x100 : 0)), part,
                  sizeof part)
        || !(g_hk_mods & (HK_ALT | HK_CTRL)))
        return 0;
    lstrcat(out, part);
    return 1;
}

static void hk_load(HWND h)
{
    int at = g_o386;

    g_hk_wnd = h;
    g_hk_scan = get16(at + O386_HKSCAN);
    g_hk_mods = 0;
    if (get16(at + O386_HKMODS) & 0x08) g_hk_mods |= HK_ALT;
    if (get16(at + O386_HKMODS) & 0x04) g_hk_mods |= HK_CTRL;
    if (get16(at + O386_HKMODS) & 0x03) g_hk_mods |= HK_SHIFT;
    g_hk_ext = g_pif[at + O386_HKEXT];
    g_hk_vk = g_hk_scan ? 1 : 0;
    if (h) InvalidateRect(h, NULL, TRUE);
}

/*
 * **THE KEY IS FOUR FIELDS AND A BIT**, read out of the real one's own
 * code at seg 1 0x27a1, which copies them to and from the 386 block
 * together: the scan code at 0x18, the shift state at 0x1A - Alt 0x08,
 * Ctrl 0x04, Shift 0x03 - a word at 0x1C that is 0x0F whenever there is
 * a key, and a byte at 0x1E saying the key is an extended one. Bit 6 of
 * the byte at 0x11 says there is a key at all, measured by setting one.
 */
static void hk_save(void)
{
    int at = g_o386;
    WORD mods = 0;

    if (g_hk_mods & HK_ALT)   mods |= 0x08;
    if (g_hk_mods & HK_CTRL)  mods |= 0x04;
    if (g_hk_mods & HK_SHIFT) mods |= 0x03;
    put16(at + O386_HKSCAN, g_hk_vk ? g_hk_scan : 0);
    put16(at + O386_HKMODS, g_hk_vk ? mods : 0);
    put16(at + O386_HKFLAGS, g_hk_vk ? 0x0F : 0);
    g_pif[at + O386_HKEXT] = g_hk_vk ? g_hk_ext : 0;
    if (g_hk_vk) g_pif[at + 0x11] |= 0x40;
    else         g_pif[at + 0x11] &= ~0x40;
}

long FAR PASCAL _export HotKeyProc(HWND hwnd, UINT msg, UINT wParam,
                                   LONG lParam)
{
    switch (msg) {
    case WM_GETDLGCODE:
        return DLGC_WANTCHARS | DLGC_WANTARROWS;

    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        InvalidateRect(hwnd, NULL, TRUE);
        if (msg == WM_SETFOCUS) {
            CreateCaret(hwnd, 0, 1, g_cyfont);
        } else {
            DestroyCaret();
        }
        return 0;

    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
        BYTE mods = 0;

        if (wParam == VK_SHIFT || wParam == VK_CONTROL || wParam == VK_MENU)
            return 0;
        if (GetKeyState(VK_SHIFT) < 0)   mods |= HK_SHIFT;
        if (GetKeyState(VK_CONTROL) < 0) mods |= HK_CTRL;
        if (GetKeyState(VK_MENU) < 0)    mods |= HK_ALT;

        /*
         * **MEASURED ON THE REAL ONE**, both of them: Backspace on its
         * own changes nothing - the file saved afterwards still carried
         * the key - and any other key without Alt or Ctrl is refused
         * with string 25, "That shortcut key cannot be used.", leaving None. The
         * second is the validity test the text builder makes, which is
         * why it is that function's answer that decides it here.
         */
        if (!mods && wParam == VK_BACK) {
            return 0;
        } else {
            char buf[48];

            g_hk_vk = wParam;
            g_hk_scan = (WORD)((lParam >> 16) & 0xFF);
            g_hk_ext = (BYTE)((lParam >> 24) & 1);
            g_hk_mods = mods;
            if (!hk_text(buf, sizeof buf)) {
                say(25, "That shortcut key cannot be used.");
                g_hk_vk = 0;
                g_hk_scan = 0;
                g_hk_mods = 0;
                g_hk_ext = 0;
            }
        }
        InvalidateRect(hwnd, NULL, TRUE);
        SendMessage(GetParent(hwnd), WM_COMMAND, GetDlgCtrlID(hwnd),
                    MAKELONG(hwnd, EN_CHANGE));
        return 0;
    }

    case WM_CHAR:
    case WM_SYSCHAR:
        return 0;

    case WM_LBUTTONDOWN:
        SetFocus(hwnd);
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        char buf[48];
        DWORD ext;

        hk_text(buf, sizeof buf);
        SetBkMode(dc, TRANSPARENT);
        TextOut(dc, 2, 0, buf, lstrlen(buf));
        if (GetFocus() == hwnd) {
            ext = GetTextExtent(dc, buf, lstrlen(buf));
            SetCaretPos(2 + LOWORD(ext), 0);
            ShowCaret(hwnd);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    }
    return DefWindowProc(hwnd, msg, wParam, lParam);
}

/* ---- the forms ------------------------------------------------------ */

BOOL FAR PASCAL _export FormProc(HWND, UINT, UINT, LONG);

static void make_form(void)
{
    /* Advanced Options describes the file the form was made from, and
       is 386 enhanced mode's alone: a new form closes it. */
    if (g_adv) {
        DestroyWindow(g_adv);
        g_adv = 0;
    }
    if (g_dlg) {
        form_save();
        DestroyWindow(g_dlg);
        g_dlg = 0;
    }
    g_vpos = 0;
    g_dlg = CreateDialog(g_inst, g_mode == M_STD ? "PIF_STD" : "PIF_386",
                         g_main, FormProc);
    if (!g_dlg) return;
    form_load();
    fit_window();
    layout();
    ShowWindow(g_dlg, SW_SHOW);
    SetFocus(GetDlgItem(g_dlg, IDC_PROG));
    g_focus = 0;
}

/*
 * **A CHECK BOX HERE IS NOT AUTOMATIC**: the templates ask for style 2
 * and 4 rather than 3 and 9, so the program ticks them itself, which is
 * what this does with every one it is told was clicked. Answers TRUE if
 * it changed something.
 */
static int click(HWND dlg, UINT id)
{
    HWND c = GetDlgItem(dlg, id);
    DWORD st = c ? GetWindowLong(c, GWL_STYLE) & 0x0F : 0;

    if (st == BS_CHECKBOX) {
        CheckDlgButton(dlg, id, !IsDlgButtonChecked(dlg, id));
        return 1;
    }
    if (st == BS_RADIOBUTTON) {
        if (id == 301 || id == 302)
            CheckRadioButton(dlg, 301, 302, id);
        else if (id >= 705 && id <= 707)
            CheckRadioButton(dlg, 705, 707, id);
        else if (id == 611 || id == 612)
            CheckRadioButton(dlg, 611, 612, id);
        return 1;
    }
    return 0;
}

BOOL FAR PASCAL _export AdvProc(HWND, UINT, UINT, LONG);

BOOL FAR PASCAL _export FormProc(HWND dlg, UINT msg, UINT wParam,
                                 LONG lParam)
{
    switch (msg) {
    case WM_INITDIALOG:
        return FALSE;

    case WM_COMMAND:
        if (wParam == IDC_ADVANCED) {
            /*
             * **MODELESS, AS THE REAL ONE'S IS**: the trace names it
             * `modeless` when PIFEDIT.EXE opens it, so the main window
             * stays live behind it - and what stops a second one being
             * opened is that the real one DISABLES ITS OWN BUTTON first,
             * EnableWindow(Advanced, FALSE) immediately before the
             * CreateDialog, and enables it again once the dialog is gone.
             */
            if (g_adv) return TRUE;
            EnableWindow(GetDlgItem(dlg, IDC_ADVANCED), FALSE);
            g_adv = CreateDialog(g_inst, "PIF_ADV", g_main, AdvProc);
            if (!g_adv) EnableWindow(GetDlgItem(dlg, IDC_ADVANCED), TRUE);
            /* The template is not WS_VISIBLE, the real one's either. */
            else ShowWindow(g_adv, SW_SHOW);
            return TRUE;
        }
        if (HIWORD(lParam) == BN_CLICKED) {
            if (click(dlg, wParam)) g_dirty = 1;
            return TRUE;
        }
        if (HIWORD(lParam) == EN_CHANGE) g_dirty = 1;
        return TRUE;
    }
    return FALSE;
}

/* ---- Advanced Options ----------------------------------------------- */

/*
 * The real one's own modal dialog, template 3, out of the 386 enhanced
 * form's Advanced button. Its caption is string 18 and its second
 * button starts as Close: the real one's strings carry both "Cancel"
 * and "Close" at 41 and 42, and which it shows when is the screenshot
 * in the record for 17.9.
 */
static int g_adv_changed;
static HWND g_adv_focus;          /* what its status line describes */
static char g_adv_status[96];

static void adv_changed(HWND dlg)
{
    char buf[16];

    if (g_adv_changed) return;
    g_adv_changed = 1;
    str(41, buf, sizeof buf, "Cancel");
    SetDlgItemText(dlg, IDCANCEL, buf);
}

/*
 * **AND IT CLOSES THE WAY THE REAL ONE DOES**, in the order its trace
 * shows: the focus back into the main window - which is what moves the
 * activation there, a modeless dialog having nobody else to hand it to
 * - then the dialog destroyed, then the Advanced button enabled again.
 * Destroyed first, it would take the activation with it and the next
 * Alt+F would reach no menu bar.
 */
static void adv_close(HWND dlg)
{
    SetFocus(g_main);
    DestroyWindow(dlg);
    g_adv = 0;
    if (g_dlg) EnableWindow(GetDlgItem(g_dlg, IDC_ADVANCED), TRUE);
}

static int adv_valid(HWND dlg)
{
    static const int pri[2] = { 601, 602 };
    int i;

    for (i = 0; i < 2; i++) {
        BOOL ok;
        int v = (int)GetDlgItemInt(dlg, pri[i], &ok, TRUE);

        if (!ok || v < 1 || v > 10000) {
            say(33, "A priority is from 1 to 10000.");
            SetFocus(GetDlgItem(dlg, pri[i]));
            return 0;
        }
    }
    return 1;
}

BOOL FAR PASCAL _export AdvProc(HWND dlg, UINT msg, UINT wParam,
                                LONG lParam)
{
    switch (msg) {
    case WM_INITDIALOG: {
        char buf[32];

        str(18, buf, sizeof buf, "Advanced Options");
        SetWindowText(dlg, buf);
        g_adv_changed = 0;
        fields_load(dlg, M_ADV);
        hk_load(GetDlgItem(dlg, IDC_HOTKEY));

        /*
         * **IT HAS A STATUS LINE OF ITS OWN, AND IT IS SIZED TO FIT**,
         * neither of which the template says. The photograph shows the
         * band; the trace shows SetWindowPos(dialog, 399, 378) after a
         * GetWindowRect of the Other Options group, and the code at seg
         * 1 0xbfc is the rule: the group's right edge plus an average
         * character, and its bottom plus half a line of the system font
         * plus the band, in the same terms the main window's own size is
         * worked out in. Over our font that is the 399 by 378 the real
         * one asked for here.
         */
        {
            RECT d, g;
            int cx, cy;

            GetWindowRect(dlg, &d);
            GetWindowRect(GetDlgItem(dlg, 600), &g);
            cx = g.right - d.left + g_avgw + GetSystemMetrics(SM_CXFRAME);
            cy = g.bottom - d.top + g_cyfont / 2 + g_band
                 + GetSystemMetrics(SM_CYFRAME) - GetSystemMetrics(SM_CYBORDER);
            SetWindowPos(dlg, 0, 0, 0, cx, cy,
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        /*
         * And its system menu loses the four commands a fixed dialog
         * cannot carry out - Restore, Size, Minimize and Maximize - which
         * the trace shows as four ChangeMenu(MF_DELETE) calls on it.
         */
        {
            HMENU sys = GetSystemMenu(dlg, FALSE);

            DeleteMenu(sys, SC_RESTORE, MF_BYCOMMAND);
            DeleteMenu(sys, SC_SIZE, MF_BYCOMMAND);
            DeleteMenu(sys, SC_MINIMIZE, MF_BYCOMMAND);
            DeleteMenu(sys, SC_MAXIMIZE, MF_BYCOMMAND);
        }
        g_adv_focus = 0;
        g_adv_status[0] = '\0';
        return TRUE;
    }

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(dlg, &ps);

        paint_band(dlg, dc, g_adv_status);
        EndPaint(dlg, &ps);
        return TRUE;
    }

    case WM_COMMAND:
        switch (wParam) {
        case IDOK:
            if (!adv_valid(dlg)) return TRUE;
            fields_save(dlg, M_ADV);
            hk_save();
            if (g_adv_changed) g_dirty = 1;
            adv_close(dlg);
            return TRUE;
        case IDCANCEL:
            adv_close(dlg);
            return TRUE;
        }
        if (HIWORD(lParam) == BN_CLICKED) {
            /*
             * Allow Close When Active asks first, in string 23, and only
             * when it is being TURNED ON - turning a risk off needs no
             * warning.
             */
            if (wParam == 614 && !IsDlgButtonChecked(dlg, 614)) {
                char msgs[200], cap[32];

                str(23, msgs, sizeof msgs, "Are you sure?");
                str(0, cap, sizeof cap, "PIF Editor");
                if (MessageBox(dlg, msgs, cap,
                               MB_YESNO | MB_ICONEXCLAMATION) != IDYES)
                    return TRUE;
            }
            if (click(dlg, wParam)) adv_changed(dlg);
            return TRUE;
        }
        if (HIWORD(lParam) == EN_CHANGE) adv_changed(dlg);
        return TRUE;
    }
    return FALSE;
}

/* ---- the main window ------------------------------------------------ */

/*
 * **FIVE RESERVED KEYS ARE ONE SETTING IN TWO PLACES.** Standard mode
 * keeps Alt+Tab, Alt+Esc, Alt+PrtSc, PrtSc and Ctrl+Esc in the 286
 * block and 386 enhanced mode keeps them in its own, and the real one
 * carries them across when the mode is switched: a file saved with all
 * five ticked in standard mode and then saved again in 386 enhanced
 * mode has all five there too, and nothing else of the form came with
 * them. Measured in that direction; the other is the same table read
 * backwards, chosen.
 */
static const struct { BYTE off286, bit286, off386, bit386; } g_keys[5] = {
    { 4, 0x01, 0x10, 0x20 },        /* Alt+Tab */
    { 4, 0x02, 0x10, 0x40 },        /* Alt+Esc */
    { 4, 0x04, 0x11, 0x02 },        /* Alt+PrtSc */
    { 4, 0x08, 0x11, 0x04 },        /* PrtSc */
    { 4, 0x10, 0x11, 0x08 },        /* Ctrl+Esc */
};

static void carry_keys(int to)
{
    int i;

    for (i = 0; i < 5; i++) {
        BYTE *s = &g_pif[g_o286 + g_keys[i].off286];
        BYTE *e = &g_pif[g_o386 + g_keys[i].off386];

        if (to == M_ENH) {
            if (*s & g_keys[i].bit286) *e |= g_keys[i].bit386;
            else                       *e &= ~g_keys[i].bit386;
        } else {
            if (*e & g_keys[i].bit386) *s |= g_keys[i].bit286;
            else                       *s &= ~g_keys[i].bit286;
        }
    }
}

static void switch_mode(int mode)
{
    if (mode == g_mode) return;
    if ((mode == M_ENH) != (g_enh_running != 0)) {
        char msg[200], cap[32];

        str(mode == M_ENH ? 16 : 17, msg, sizeof msg,
            "These settings may not suit Mullion.");
        str(0, cap, sizeof cap, "PIF Editor");
        if (MessageBox(g_main, msg, cap,
                       MB_YESNO | MB_ICONQUESTION) != IDYES)
            return;
    }
    form_save();
    DestroyWindow(g_dlg);
    g_dlg = 0;
    g_mode = mode;
    carry_keys(mode);

    /*
     * A file that has never been edited in 386 enhanced mode has its
     * parameter field all zero, and the real one's first save in that
     * mode leaves it as the DOS header's is: two terminators and the
     * rest spaces. Measured, by switching and saving a new file.
     */
    if (mode == M_ENH) {
        int i, at = g_o386 + O386_PARAMS;

        for (i = 0; i < 64 && !g_pif[at + i]; i++)
            ;
        if (i == 64) fill(at + 2, 62, ' ');
    }
    make_form();
}

static void help(UINT cmd, DWORD data)
{
    char hlp[32];

    str(26, hlp, sizeof hlp, "PIFEDIT");
    lstrcat(hlp, ".HLP");
    WinHelp(g_main, hlp, cmd, data);
}

static void open_path(const char *path)
{
    if (!load(path)) return;
    lstrcpy(g_file, path);
    AnsiUpper(g_file);
    DestroyWindow(g_dlg);
    g_dlg = 0;
    make_form();
    g_dirty = 0;
    retitle();
}

long FAR PASCAL _export PifWndProc(HWND hwnd, UINT msg, UINT wParam,
                                   LONG lParam)
{
    switch (msg) {
    case WM_CREATE:
        g_main = hwnd;
        DragAcceptFiles(hwnd, TRUE);
        return 0;

    case WM_DROPFILES: {
        /* A PIF dropped from File Manager opens, the first of them if
           several were - which is what the real one's SHELL.9, 11 and
           12 are imported for. */
        char path[144];

        DragQueryFile((HDROP)wParam, 0, path, sizeof path);
        DragFinish((HDROP)wParam);
        if (offer_save()) open_path(path);
        return 0;
    }

    case WM_SIZE:
        layout();
        return 0;

    case WM_VSCROLL: {
        int p = g_vpos;

        switch (wParam) {
        case SB_LINEUP:        p--; break;
        case SB_LINEDOWN:      p++; break;
        case SB_PAGEUP:        p -= 4; break;
        case SB_PAGEDOWN:      p += 4; break;
        case SB_THUMBPOSITION:
        case SB_THUMBTRACK:    p = LOWORD(lParam); break;
        case SB_TOP:           p = 0; break;
        case SB_BOTTOM:        p = g_vmax; break;
        }
        if (p < 0) p = 0;
        if (p > g_vmax) p = g_vmax;
        if (p != g_vpos) {
            g_vpos = p;
            SetScrollPos(hwnd, SB_VERT, p, TRUE);
            layout();
        }
        return 0;
    }

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);

        paint_band(hwnd, dc, g_status);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_SETFOCUS:
        if (g_dlg) SetFocus(GetDlgItem(g_dlg, IDC_PROG));
        return 0;

    case WM_MENUSELECT:
        /*
         * The status line names the menu item under the bar, by id; a
         * popup has none, so the real one's table carries the popups at
         * 20 onwards by position, with the system menu at 19.
         */
        if (LOWORD(lParam) & MF_POPUP) {
            if (LOWORD(lParam) & MF_SYSMENU) set_status(19);
            else                             set_status(20 + wParam);
        } else if (LOWORD(lParam) == 0xFFFF && HIWORD(lParam) == 0) {
            g_focus = 0;                     /* the menu closed */
        } else {
            set_status(wParam);
        }
        return 0;

    case WM_INITMENU:
        CheckMenuItem((HMENU)wParam, IDM_STANDARD, MF_BYCOMMAND |
                      (g_mode == M_STD ? MF_CHECKED : MF_UNCHECKED));
        CheckMenuItem((HMENU)wParam, IDM_ENHANCED, MF_BYCOMMAND |
                      (g_mode == M_ENH ? MF_CHECKED : MF_UNCHECKED));
        return 0;

    case WM_COMMAND:
        switch (wParam) {
        case IDM_NEW:
            if (!offer_save()) return 0;
            pif_default();
            g_file[0] = '\0';
            DestroyWindow(g_dlg);
            g_dlg = 0;
            make_form();
            g_dirty = 0;
            retitle();
            return 0;

        case IDM_OPEN: {
            char path[144];

            if (!offer_save()) return 0;
            path[0] = '\0';
            if (ask_file(0, path)) open_path(path);
            return 0;
        }

        case IDM_SAVE:
            if (!*g_file) { save_as(); return 0; }
            if (check_program()) store(g_file);
            return 0;

        case IDM_SAVEAS:
            save_as();
            return 0;

        case IDM_EXIT:
            SendMessage(hwnd, WM_CLOSE, 0, 0);
            return 0;

        case IDM_STANDARD:
            switch_mode(M_STD);
            return 0;

        case IDM_ENHANCED:
            switch_mode(M_ENH);
            return 0;

        case IDM_CONTENTS:
            help(HELP_INDEX, 0L);
            return 0;
        case IDM_HELPSEARCH:
            help(HELP_PARTIALKEY, (DWORD)(LPSTR)"");
            return 0;
        case IDM_HELPSTD:
        case IDM_HELPENH:
        case IDM_HELPADV:
        case IDM_HELPKEY:
            help(HELP_INDEX, 0L);
            return 0;
        case IDM_HOWTOUSE:
            help(HELP_HELPONHELP, 0L);
            return 0;

        case IDM_ABOUT: {
            /* SHELL's own About box, which is what the real one
               imports SHELL.22 for. */
            char name[32];

            str(0, name, sizeof name, "PIF Editor");
            ShellAbout(hwnd, name, "", LoadIcon(g_inst, "PIF_ICON"));
            return 0;
        }
        }
        return DefWindowProc(hwnd, msg, wParam, lParam);

    case WM_CLOSE:
        if (!offer_save()) return 0;
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        if (g_font) DeleteObject(g_font);
        help(HELP_QUIT, 0L);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProc(hwnd, msg, wParam, lParam);
}

/*
 * The fonts and metrics the real one takes at startup, out of its own
 * code at seg 1 0x2C60: SM_CYBORDER as the status line's unit, the
 * system font's height and average width off an information context on
 * the display, and the status line's own "Helv" at ten points.
 */
static void metrics(void)
{
    TEXTMETRIC tm;
    HDC ic = CreateIC("DISPLAY", NULL, NULL, NULL);
    HFONT old;

    g_brd = GetSystemMetrics(SM_CYBORDER);
    if (!ic) return;
    GetTextMetrics(ic, &tm);
    g_cyfont = tm.tmHeight;
    g_avgw = tm.tmAveCharWidth;

    g_font = CreateFont(-MulDiv(10, GetDeviceCaps(ic, LOGPIXELSY), 72),
                        0, 0, 0, FW_NORMAL, 0, 0, 0, 0, 0, 0, 0,
                        VARIABLE_PITCH | FF_SWISS, "Helv");
    old = g_font ? SelectObject(ic, g_font) : 0;
    GetTextMetrics(ic, &tm);
    g_band = 9 * g_brd + tm.tmHeight + tm.tmExternalLeading;
    if (old) SelectObject(ic, old);
    DeleteDC(ic);
}

int PASCAL WinMain(HANDLE inst, HANDLE prev, LPSTR cmdline, int show)
{
    WNDCLASS wc;
    MSG m;
    HANDLE accel;
    HWND hwnd;

    g_inst = inst;
    metrics();
    g_enh_running = enh_check() != 0;
    g_mode = g_enh_running ? M_ENH : M_STD;
    pif_default();

    if (!prev) {
        wc.style         = 0;
        wc.lpfnWndProc   = PifWndProc;
        wc.cbClsExtra    = 0;
        wc.cbWndExtra    = 0;
        wc.hInstance     = inst;
        wc.hIcon         = LoadIcon(inst, "PIF_ICON");
        wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = GetStockObject(WHITE_BRUSH);
        wc.lpszMenuName  = "PIF_MENU";
        wc.lpszClassName = "Pif";
        if (!RegisterClass(&wc)) return 0;

        wc.style         = 0;
        wc.lpfnWndProc   = HotKeyProc;
        wc.hIcon         = 0;
        wc.hCursor       = LoadCursor(NULL, IDC_ARROW);   /* the trace: 0x7F00 */
        wc.hbrBackground = GetStockObject(WHITE_BRUSH);
        wc.lpszMenuName  = NULL;
        wc.lpszClassName = "PifHKy";
        if (!RegisterClass(&wc)) return 0;
    }

    /*
     * Created where the real one creates it - two average characters in
     * and three lines down - at no size, and sized once the form is in
     * it. WS_VSCROLL from the start, which is what a form too tall for
     * the window scrolls with.
     */
    hwnd = CreateWindow("Pif", "", WS_OVERLAPPEDWINDOW | WS_VSCROLL,
                        2 * g_avgw, 3 * g_cyfont, 0, 0,
                        NULL, NULL, inst, NULL);
    if (!hwnd) return 0;
    g_main = hwnd;
    retitle();
    make_form();
    set_status(IDC_PROG);
    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);

    if (cmdline && *cmdline) {
        char path[144];
        int i = 0;

        while (*cmdline == ' ') cmdline++;
        while (cmdline[i] && i < 143) { path[i] = cmdline[i]; i++; }
        path[i] = '\0';
        if (path[0]) open_path(path);
    }

    accel = LoadAccelerators(inst, "PIF_ACCEL");
    while (GetMessage(&m, NULL, 0, 0)) {
        if (accel && TranslateAccelerator(hwnd, accel, &m)) continue;
        if (g_adv && IsDialogMessage(g_adv, &m)) {
            /* Advanced Options' keys, and its own status line below. */
        } else if (g_dlg && IsDialogMessage(g_dlg, &m)) {
            /* The status line follows the focus, which moves inside
               IsDialogMessage as often as it does anywhere. */
        } else {
            TranslateMessage(&m);
            DispatchMessage(&m);
        }
        {
            HWND f = GetFocus();

            if (f != g_focus && f && GetParent(f) == g_dlg) {
                g_focus = f;
                set_status(GetDlgCtrlID(f));
            }
            if (g_adv && f != g_adv_focus && f && GetParent(f) == g_adv) {
                g_adv_focus = f;
                band_status(g_adv, g_adv_status, sizeof g_adv_status,
                            GetDlgCtrlID(f));
            }
        }
    }
    return m.wParam;
}
