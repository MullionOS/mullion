/*
 * win16shell.c - what COMMDLG and SHELL hand a 16-bit program.
 *
 * Milestone 16.17. Two modules that are not USER, GDI or KERNEL and are
 * between them four of the six entry points the most of the twenty-four
 * shipped applications import and could not get:
 *
 *     13  COMMDLG  GetOpenFileName      10  SHELL  DragAcceptFiles
 *     10  COMMDLG  GetSaveFileName       9  SHELL  DragQueryFile
 *                                        9  SHELL  DragFinish
 *
 * **THE SECOND COLUMN LOOKED LIKE A SUBSYSTEM AND IS THREE SMALL
 * FUNCTIONS.** It read as `SHELL.@9`, `@11` and `@12` for two
 * milestones, because the name table was generated out of `windows.lib`
 * and drag and drop is not in it. A number is not a fact, which is the
 * whole reason that table is generated rather than typed - see "The list
 * that chooses the work could not name half of it".
 */

#include "user.h"
#include "window.h"
#include "gdi.h"
#include "dialog.h"
#include "commdlg.h"
#include "prdlg.h"
#include "registry.h"
#include "shellexec.h"
#include "win16seg.h"
#include "win16.h"
#include "win16kernel.h"
#include "serial.h"

/* ------------------------------------------------------------------ */
/* OPENFILENAME                                                       */
/* ------------------------------------------------------------------ */

/*
 * **SEVENTY-TWO BYTES, PACKED, AND THE OFFSETS WERE MEASURED.** Nine
 * far pointers and a fistful of DWORDs around three sixteen-bit fields
 * is exactly the shape that a compiler pads differently from what
 * anybody remembers - the question TEXTMETRIC got wrong in 16.1 and
 * LOGFONT got wrong in 16.15. Open Watcom's own `commdlg.h` was compiled
 * with an assertion on `sizeof(OPENFILENAME) == 72` and on the offsets
 * of lpstrFile, Flags and nFileOffset, and only the right numbers
 * built.
 *
 * They are read field by field rather than through a struct, because
 * the structure belongs to the PROGRAM: it is in the program's data
 * segment, where every pointer in it is a Win16 far pointer and not one
 * of ours. A declaration here would be a second description of a layout
 * the caller already fixed.
 */
#define OFN_SIZE            0
#define OFN_HWNDOWNER       4
#define OFN_HINSTANCE       6
#define OFN_FILTER          8
#define OFN_CUSTFILTER      12
#define OFN_MAXCUSTFILTER   16
#define OFN_FILTERINDEX     20
#define OFN_FILE            24
#define OFN_MAXFILE         28
#define OFN_FILETITLE       32
#define OFN_MAXFILETITLE    36
#define OFN_INITIALDIR      40
#define OFN_TITLE           44
#define OFN_FLAGS           48
#define OFN_FILEOFFSET      52
#define OFN_FILEEXTENSION   54
#define OFN_DEFEXT          56
#define OFN_HOOK            64
#define OFN_TEMPLATENAME    68

#define OFN_ENABLEHOOK_FLAG 0x00000020L
#define OFN_ENABLETEMPLATE_FLAG 0x00000040L
#define OFN_HIDEREADONLY_FLAG   0x00000004L

static WORD rd16(const uint8_t *p, int off)
{
    return (WORD)(p[off] | (p[off + 1] << 8));
}

static DWORD rd32(const uint8_t *p, int off)
{
    return (DWORD)p[off] | ((DWORD)p[off + 1] << 8)
         | ((DWORD)p[off + 2] << 16) | ((DWORD)p[off + 3] << 24);
}

static void wr16(uint8_t *p, int off, WORD v)
{
    p[off] = (uint8_t)v;
    p[off + 1] = (uint8_t)(v >> 8);
}

static int slen16(const char *s)
{
    int n = 0;

    while (s && s[n]) n++;
    return n;
}

/*
 * **THE FILTER IS PAIRS OF STRINGS ENDED BY AN EMPTY ONE**, which is why
 * it cannot be copied with anything that stops at a NUL. There is no
 * length anywhere: the only way to know how long it is is to walk it,
 * and the only way to walk it is to know the format. A bound is needed
 * anyway, because it is the program's memory and a program with a
 * missing terminator would otherwise walk this kernel off the end of a
 * segment.
 */
static void copy_filter(char *dst, int max, const char *src)
{
    int n = 0;

    dst[0] = 0;
    if (!src) return;

    while (src[n] && n < max - 2) {
        int len = slen16(src + n);

        if (n + len + 2 > max) break;
        while (src[n]) { dst[n] = src[n]; n++; }
        dst[n++] = 0;
    }
    dst[n] = 0;
}

static BOOL ofn_common(DWORD lpofn, int save)
{
    uint8_t *ofn = (uint8_t *)w16_ptr(lpofn);
    char filter[512];
    char path[192];
    char *out;
    const char *title, *initial;
    DWORD size;
    int i;

    commdlg_set_error(0);

    if (!ofn) {
        kprintf("dlg: GetOpenFileName(0x%08x) is not reachable\n", lpofn);
        commdlg_set_error(CDERR_MEMLOCKFAILURE);
        return 0;
    }

    /*
     * lStructSize is the version check, and refusing a wrong one is what
     * it is FOR. A structure from a later SDK has fields after these and
     * a program that passes one is asking for behaviour this does not
     * have; answering as though it were the old one writes into the
     * middle of somebody's memory.
     */
    size = rd32(ofn, OFN_SIZE);
    if (size != 72) {
        kprintf("dlg: OPENFILENAME says it is %u bytes, not 72\n",
                (uint32_t)size);
        commdlg_set_error(CDERR_STRUCTSIZE);
        return 0;
    }

    out = (char *)w16_ptr(rd32(ofn, OFN_FILE));
    if (!out) {
        commdlg_set_error(CDERR_INITIALIZATION);
        return 0;
    }

    copy_filter(filter, (int)sizeof(filter),
                (const char *)w16_ptr(rd32(ofn, OFN_FILTER)));
    title   = (const char *)w16_ptr(rd32(ofn, OFN_TITLE));
    initial = (const char *)w16_ptr(rd32(ofn, OFN_INITIALDIR));

    /*
     * The caller's buffer carries the initial name in as well as the
     * answer out, which is how a Save As dialog comes up with the
     * document's own name in the field. lpstrInitialDir wins when it is
     * there, because it is the more specific statement.
     */
    path[0] = 0;
    if (initial && initial[0]) {
        for (i = 0; initial[i] && i < (int)sizeof(path) - 1; i++)
            path[i] = initial[i];
        path[i] = 0;
    } else {
        for (i = 0; out[i] && i < (int)sizeof(path) - 1; i++)
            path[i] = out[i];
        path[i] = 0;
    }

    if (rd32(ofn, OFN_FLAGS) & OFN_ENABLEHOOK_FLAG) {
        g_ofn_hook16 = rd32(ofn, OFN_HOOK);
        g_ofn_lp16   = lpofn;
    }
    /* A template named by number has zero for its segment, the way
       MAKEINTRESOURCE spells one. */
    if (rd32(ofn, OFN_FLAGS) & OFN_ENABLETEMPLATE_FLAG) {
        DWORD name = rd32(ofn, OFN_TEMPLATENAME);

        g_ofn_tmpl_inst = rd16(ofn, OFN_HINSTANCE);
        if (!(name >> 16)) {
            g_ofn_tmpl_id   = (WORD)name;
            g_ofn_tmpl_name = NULL;
        } else {
            g_ofn_tmpl_id   = 0;
            g_ofn_tmpl_name = (const char *)w16_ptr(name);
        }
    }
    g_ofn_hide_readonly = (rd32(ofn, OFN_FLAGS) & OFN_HIDEREADONLY_FLAG) != 0;
    g_ofn_any_name = !(rd32(ofn, OFN_FLAGS) & 0x1000);      /* OFN_FILEMUSTEXIST */
    i = file_dialog_ext((HWND)rd16(ofn, OFN_HWNDOWNER), title, filter,
                        (const char *)w16_ptr(rd32(ofn, OFN_DEFEXT)),
                        path, (int)sizeof(path), save);
    g_ofn_hook16 = 0;
    g_ofn_lp16   = 0;
    g_ofn_tmpl_inst = 0;
    g_ofn_tmpl_id   = 0;
    g_ofn_tmpl_name = NULL;
    g_ofn_hide_readonly = 0;
    g_ofn_any_name = 0;
    if (!i)
        return 0;                       /* Cancel, and not an error */

    /* Back into the caller's own buffer, bounded by the size it gave. */
    {
        DWORD max = rd32(ofn, OFN_MAXFILE);
        int n = 0;

        if (max == 0 || max > 4096) max = 4096;
        while (path[n] && n < (int)max - 1) { out[n] = path[n]; n++; }
        out[n] = 0;
    }

    /*
     * **nFileOffset AND nFileExtension ARE WHY A CALLER NEED NOT PARSE
     * THE PATH**, and getting them wrong is a program that writes
     * `.TXT` over the middle of a directory name. The offset is past the
     * last backslash; the extension is past the last dot AFTER it, and
     * a name with no dot reports the offset of the terminator rather
     * than zero - because zero is a legal offset.
     */
    {
        int cut = -1, dot = -1;

        for (i = 0; out[i]; i++) {
            if (out[i] == '\\' || out[i] == ':') { cut = i; dot = -1; }
            else if (out[i] == '.') dot = i;
        }
        wr16(ofn, OFN_FILEOFFSET, (WORD)(cut + 1));
        wr16(ofn, OFN_FILEEXTENSION, (WORD)(dot >= 0 ? dot + 1 : i));
    }

    /* lpstrFileTitle is optional and is the name without the path. */
    {
        char *ft = (char *)w16_ptr(rd32(ofn, OFN_FILETITLE));
        DWORD max = rd32(ofn, OFN_MAXFILETITLE);

        if (ft && max > 0) {
            if (max > 4096) max = 4096;
            file_title(out, ft, (int)max);
        }
    }

    return 1;
}

BOOL W16GetOpenFileName(DWORD lpofn)
{
    return ofn_common(lpofn, 0);
}

BOOL W16GetSaveFileName(DWORD lpofn)
{
    return ofn_common(lpofn, 1);
}

int W16GetFileTitle(DWORD lppath, DWORD lpout, WORD max)
{
    const char *path = (const char *)w16_ptr(lppath);
    char *out = (char *)w16_ptr(lpout);

    if (!path || !out) return -1;
    return file_title(path, out, (int)max);
}

DWORD W16CommDlgExtendedError(void)
{
    return commdlg_error();
}

/* PrintDlg is printing's, in prdlg.c, since 19.2. */
BOOL W16PrintDlg(DWORD lppd)
{
    return print_dlg(lppd);
}

/*
 * FindText is a MODELESS dialog that posts a registered message back to
 * its owner every time somebody presses Find Next, and that is a piece
 * of machinery this kernel has no part of yet - not a decision against
 * it, just work nobody has done. It answers the way the user pressing
 * Cancel answers, because the alternative is not "this feature does not
 * work", it is "the program does not start": the loader refuses a module
 * one import short. That is the argument 16.2 made for MessageBox.
 */

WORD W16FindText(DWORD lpfr)
{
    (void)lpfr;
    commdlg_set_error(0);
    kprintf("dlg: FindText needs a modeless dialog that talks back, "
            "reported as not created\n");
    return 0;
}

/* ------------------------------------------------------------------ */
/* Drag and drop                                                      */
/* ------------------------------------------------------------------ */

/*
 * **THREE FUNCTIONS AND ONE MESSAGE, AND THE HANDLE'S LAYOUT IS OURS.**
 *
 * That last part is the useful fact rather than a liberty taken: the
 * SDK declares DragAcceptFiles, DragQueryFile, DragQueryPoint and
 * DragFinish and does NOT declare what an HDROP contains. Open Watcom's
 * own `shellapi.h` has the four prototypes and no structure, because in
 * 3.x the inside of a drop belonged to SHELL.DLL. A program never looks
 * in one - it cannot - so what is in it is a decision here rather than a
 * value to be measured or guessed.
 *
 * Ours is a count, a point, whether the drop was in the client area, and
 * the names one after another. It is reached only through the three
 * calls below.
 */
#define MAX_DROP   4
#define DROP_FILES 16
#define DROP_NAME  80

struct drop {
    int  in_use;
    int  count;
    int  x, y;
    int  nonclient;
    char name[DROP_FILES][DROP_NAME];
};

static struct drop g_drop[MAX_DROP];

static struct drop *drop_of(WORD h)
{
    int i = (int)h - 1;

    if (i < 0 || i >= MAX_DROP || !g_drop[i].in_use) return NULL;
    return &g_drop[i];
}

/*
 * Build a drop. The caller is whatever is doing the dragging - File
 * Manager here, and nothing else yet - and the handle it gets back is
 * what goes in a WM_DROPFILES.
 */
WORD drop_create(int x, int y, int nonclient)
{
    int i;

    for (i = 0; i < MAX_DROP; i++) {
        if (g_drop[i].in_use) continue;
        g_drop[i].in_use = 1;
        g_drop[i].count = 0;
        g_drop[i].x = x;
        g_drop[i].y = y;
        g_drop[i].nonclient = nonclient;
        return (WORD)(i + 1);
    }

    kprintf("shell: no room for another drop, all %d in use\n", MAX_DROP);
    return 0;
}

int drop_add(WORD h, const char *path)
{
    struct drop *d = drop_of(h);
    int n, i;

    if (!d || d->count >= DROP_FILES) return 0;
    n = d->count;
    for (i = 0; path[i] && i < DROP_NAME - 1; i++) d->name[n][i] = path[i];
    d->name[n][i] = 0;
    d->count++;
    return 1;
}

/*
 * **DragAcceptFiles IS A FLAG ON THE WINDOW AND NOTHING ELSE.** In
 * Windows it set WS_EX_ACCEPTFILES; there are no extended styles here,
 * so `struct window` carries the bit - which is the same answer for the
 * same reason the control id is a field rather than a table.
 */
void W16DragAcceptFiles(WORD hwnd, BOOL accept)
{
    struct window *w = win_get((HWND)hwnd);

    if (!w) return;
    w->accept_files = accept ? 1 : 0;
}

/*
 * **0xFFFF ASKS HOW MANY THERE ARE**, which is the one thing about this
 * call that cannot be guessed from its arguments: the same function
 * answers a count and copies a name depending on an index that is not
 * an index. A caller passing a null buffer is asking for the LENGTH of
 * that name instead, which is how a program sizes an allocation before
 * it asks for the string.
 */
WORD W16DragQueryFile(WORD hdrop, WORD index, DWORD lpbuf, WORD cb)
{
    struct drop *d = drop_of(hdrop);
    char *out;
    int n = 0;

    if (!d) return 0;
    if (index == 0xFFFF) return (WORD)d->count;
    if ((int)index >= d->count) return 0;

    out = (char *)w16_ptr(lpbuf);
    if (!out || cb == 0) return (WORD)slen16(d->name[index]);

    while (d->name[index][n] && n < (int)cb - 1) {
        out[n] = d->name[index][n];
        n++;
    }
    out[n] = 0;
    return (WORD)n;
}

BOOL W16DragQueryPoint(WORD hdrop, DWORD lppt)
{
    struct drop *d = drop_of(hdrop);
    POINT *pt = (POINT *)w16_ptr(lppt);

    if (!d || !pt) return 0;
    pt->x = (int16_t)d->x;
    pt->y = (int16_t)d->y;

    /* TRUE means the drop was in the CLIENT area, which is the answer a
       program acts on: a drop on the caption is not a drop on anything
       the program drew. */
    return d->nonclient ? 0 : 1;
}

/*
 * **THE PROGRAM FREES THE DROP, NOT THE SYSTEM.** That is the contract
 * and it is why a program that forgets leaks in Windows too. Four at a
 * time here rather than a leak, and the refusal says so - which is the
 * countdown rule from 16.14 and 16.15 applied before it can bite rather
 * than after.
 */
void W16DragFinish(WORD hdrop)
{
    struct drop *d = drop_of(hdrop);

    if (d) d->in_use = 0;
}

void drop_release_all(void)
{
    int i;

    for (i = 0; i < MAX_DROP; i++) g_drop[i].in_use = 0;
}

/* ------------------------------------------------------------------ */

/*
 * **THE DROP IS CHECKED HERE RATHER THAN IN apitest.exe, AND THE REASON
 * IS THE SAME ONE 12.10 GAVE FOR SOUND.** Nothing at a boot self-check
 * drags a file, so there is no drop for a 16-bit program to read, and a
 * check that built one through a back door of its own would be checking
 * the back door.
 *
 * So it is built through the door File Manager will use and read back
 * through the SAME far-pointer path a program takes - a real Win16
 * global block, because `W16DragQueryFile` converts a far pointer and a
 * kernel pointer handed to it would be read at a plausible wrong
 * address rather than refused. That is the mistake 16.9 recorded twice
 * in one afternoon.
 */
void drop_selftest(void)
{
    static const char *const names[2] = {
        "C:\\ONE.TXT", "C:\\TWO.TXT"
    };
    WORD sel, drop;
    DWORD far_buf;
    char *buf;
    int score = 0, i;

    sel = W16GlobalAlloc(0x0040 /* GMEM_ZEROINIT */, 64);
    if (!sel) { kprintf("shell: drop selftest has no memory\n"); return; }

    far_buf = (DWORD)sel << 16;
    buf = (char *)w16_ptr(far_buf);
    if (!buf) { kprintf("shell: drop selftest, selector 0x%04x is not ours\n", (unsigned)sel); W16GlobalFree(sel); return; }

    drop = drop_create(17, 23, 0);
    if (!drop) { kprintf("shell: drop selftest could not make a drop\n"); W16GlobalFree(sel); return; }

    if (drop_add(drop, names[0]) && drop_add(drop, names[1])) score += 1;

    /* 0xFFFF asks how many, which is the one thing about this call that
       cannot be guessed from its arguments. */
    if (W16DragQueryFile(drop, 0xFFFF, 0, 0) == 2) score += 2;

    for (i = 0; i < 2; i++) {
        buf[0] = 0;
        if (W16DragQueryFile(drop, (WORD)i, far_buf, 64) == 10
            && buf[3] == names[i][3] && buf[9] == 'T')
            score += (i == 0) ? 4 : 8;
    }

    /* A null buffer asks for the LENGTH rather than the name, which is
       how a program sizes an allocation before it asks for the string. */
    if (W16DragQueryFile(drop, 0, 0, 0) == 10) score += 16;

    /* An index past the end is nothing, not the last one. */
    if (W16DragQueryFile(drop, 2, far_buf, 64) == 0) score += 32;

    /* Where it landed, and that it was in the client area. */
    {
        POINT *pt = (POINT *)buf;

        pt->x = pt->y = -1;
        if (W16DragQueryPoint(drop, far_buf) && pt->x == 17 && pt->y == 23)
            score += 64;
    }

    /*
     * **AND A FREED DROP ANSWERS NOTHING**, which is what says the
     * handle was really given back rather than merely forgotten - the
     * countdown rule from 16.14 and 16.15, checked rather than asserted.
     */
    W16DragFinish(drop);
    if (W16DragQueryFile(drop, 0xFFFF, 0, 0) == 0) score += 128;

    W16GlobalFree(sel);

    kprintf("shell: drop selftest %s, %d of 255\n",
            score == 255 ? "OK" : "FAILED", score);
}

/* ------------------------------------------------------------------ */
/* THE REGISTRATION DATABASE                                          */
/* ------------------------------------------------------------------ */

/*
 * Milestone 16.23. Seven entry points, and they are SHELL.DLL's ordinals
 * 1 to 7 - the database is what that library was built around. See
 * registry.c for what the shipped applications keep in it and for why
 * our file is neither named nor shaped like Microsoft's.
 *
 * Every one of these is marshalling and nothing else, which is what a
 * handler in this file is for: an HKEY is a DWORD and travels
 * unchanged, and every string is a far pointer that has to become one
 * the kernel can read.
 *
 * **A NULL SUBKEY IS NOT AN ERROR, IT IS THE COMMON CASE.** Passing
 * zero means "the key I already have", which is how a program that
 * opened `PBrush` reads its own value - so a null far pointer converts
 * to a null `const char *` and `join` treats it as an empty component
 * rather than refusing it.
 */

static const char *reg_str(DWORD lp)
{
    return lp ? (const char *)w16_ptr(lp) : NULL;
}

LONG W16RegOpenKey(DWORD key, DWORD lpsub, DWORD lpout)
{
    HKEY h = 0;
    LONG r;
    uint8_t *out = (uint8_t *)w16_ptr(lpout);

    if (!out) return ERROR_INVALID_PARAMETER;
    reg_owner16(1);
    r = RegOpenKey(key, reg_str(lpsub), &h);
    reg_owner16(0);
    wr16(out, 0, (WORD)(h & 0xFFFF));
    wr16(out, 2, (WORD)(h >> 16));
    return r;
}

LONG W16RegCreateKey(DWORD key, DWORD lpsub, DWORD lpout)
{
    HKEY h = 0;
    LONG r;
    uint8_t *out = (uint8_t *)w16_ptr(lpout);

    if (!out) return ERROR_INVALID_PARAMETER;
    reg_owner16(1);
    r = RegCreateKey(key, reg_str(lpsub), &h);
    reg_owner16(0);
    wr16(out, 0, (WORD)(h & 0xFFFF));
    wr16(out, 2, (WORD)(h >> 16));
    return r;
}

LONG W16RegCloseKey(DWORD key)
{
    return RegCloseKey(key);
}

LONG W16RegDeleteKey(DWORD key, DWORD lpsub)
{
    return RegDeleteKey(key, reg_str(lpsub));
}

LONG W16RegSetValue(DWORD key, DWORD lpsub, DWORD type, DWORD lpval, LONG cb)
{
    return RegSetValue(key, reg_str(lpsub), type, reg_str(lpval), cb);
}

/*
 * The one with an in-and-out length. `lpcb` carries the caller's buffer
 * size in and the bytes copied - INCLUDING the terminator - out, so it
 * is read before the call and written after it.
 */
LONG W16RegQueryValue(DWORD key, DWORD lpsub, DWORD lpout, DWORD lpcb)
{
    uint8_t *pcb = (uint8_t *)w16_ptr(lpcb);
    char *out = (char *)w16_ptr(lpout);
    LONG cb, r;

    if (!pcb) return ERROR_INVALID_PARAMETER;
    cb = (LONG)rd32(pcb, 0);

    /*
     * A null buffer with a length is how a caller asks how much room it
     * needs. Windows answered the size without copying; so does this,
     * and refusing would send it away with nothing to allocate.
     */
    if (!out) {
        char tmp[REG_VALUE_MAX];
        LONG want = (LONG)sizeof tmp;

        r = RegQueryValue(key, reg_str(lpsub), tmp, &want);
        wr16(pcb, 0, (WORD)(want & 0xFFFF));
        wr16(pcb, 2, (WORD)(want >> 16));
        return r;
    }

    r = RegQueryValue(key, reg_str(lpsub), out, &cb);
    wr16(pcb, 0, (WORD)(cb & 0xFFFF));
    wr16(pcb, 2, (WORD)(cb >> 16));
    return r;
}

LONG W16RegEnumKey(DWORD key, DWORD index, DWORD lpout, LONG cb)
{
    char *out = (char *)w16_ptr(lpout);

    if (!out) return ERROR_INVALID_PARAMETER;
    return RegEnumKey(key, index, out, cb);
}

/* ---- ShellExecute and the icon extractors, milestone 16.36 ------------ */

/*
 * **FOUR OF ShellExecute's SIX ARGUMENTS ARE FAR POINTERS AND ANY OF
 * THEM MAY BE NULL**, which is what PACKAGER's two call sites actually
 * pass: a NULL verb meaning "open", a filename, a parameter string at
 * one site and NULL at the other, and a NULL directory. So the
 * conversion is per-argument rather than wholesale, and a null far
 * pointer has to stay null rather than becoming a pointer to whatever is
 * at offset zero of the kernel's own address space.
 */
static const char *shell_str(DWORD lp)
{
    return lp ? (const char *)w16_ptr(lp) : NULL;
}

WORD W16ShellExecute(WORD hwnd, DWORD lpop, DWORD lpfile, DWORD lpparams,
                     DWORD lpdir, int show)
{
    return ShellExecuteA((HWND)hwnd, shell_str(lpop), shell_str(lpfile),
                         shell_str(lpparams), shell_str(lpdir), show);
}

/*
 * **THE RESULT BUFFER IS THE CALLER'S AND ITS SIZE IS NOT AN ARGUMENT**,
 * which is the one hazard in this call: the documentation says the buffer
 * must be at least 128 bytes and there is no way to check. So the write
 * is bounded at 128 here, on the same terms OpenFile's OFSTRUCT is - a
 * fixed field inside a structure the caller supplies, sized for a DOS
 * path because a 1993 program sized it for one.
 */
WORD W16FindExecutable(DWORD lpfile, DWORD lpdir, DWORD lpresult)
{
    char *out = (char *)w16_ptr(lpresult);

    if (!out) return 2;
    return FindExecutableA(shell_str(lpfile), shell_str(lpdir), out);
}

/*
 * The instance is read and not used, which is what it is for: in 1993 it
 * was the module whose memory the icon would be allocated out of, and
 * here an HICON is a GDI-table object that belongs to the task rather
 * than to a module. See icon.c, where the sweep is by task.
 */
WORD W16ExtractIcon(WORD inst, DWORD lpfile, WORD index)
{
    (void)inst;
    return (WORD)ExtractIconA(shell_str(lpfile), (int)(int16_t)index);
}

/*
 * **BOTH OF ITS POINTERS ARE IN AND OUT.** The path comes in naming a
 * document and goes out naming whatever holds the icon; the index comes
 * in as which icon to take and goes out as which one was taken. A
 * version that treated either as read-only would appear to work and
 * would leave PACKAGER drawing an icon it cannot name.
 */
WORD W16ExtractAssociatedIcon(WORD inst, DWORD lppath, DWORD lpindex)
{
    char *path  = (char *)w16_ptr(lppath);
    int16_t *pi = (int16_t *)w16_ptr(lpindex);
    int index;
    HICON h;

    (void)inst;
    if (!path || !pi) return 0;

    index = (int)*pi;
    h = ExtractAssociatedIconA(path, &index);
    *pi = (int16_t)index;
    return (WORD)h;
}
