/*
 * atm.c - ATM, Adobe Type Manager's client interface, answered by this
 * kernel.
 *
 * Acrobat 2.0 will not run without ATM: ACROCORE.DLL asks GetModuleHandle
 * for "ATM", then "ATM32", then "ATM16", calls ATMIsUp through
 * GetProcAddress and requires a non-zero answer, and then fetches 46 more
 * of ATM's functions by name. In 1993 the module was ATMSYS.DRV, loaded in
 * place of the system driver from SYSTEM.INI's [boot] section, hooking
 * GDI's text output and the display driver underneath it - and this kernel
 * has no driver layer under GDI for it to hook. So the interface is
 * answered here instead, the way MCI's drivers and LoadLibrary's built-in
 * modules are: be the driver rather than load theirs.
 *
 * **WHAT EACH FUNCTION TAKES WAS READ, NOT REMEMBERED.** ACROCORE wraps
 * every one in an exported function that pushes its own arguments
 * straight through, so the number of words each takes is the number of
 * pushes in front of its one call site. Which of them a program actually
 * calls is measured as it goes: every call is logged with its arguments,
 * and what is not implemented yet answers "no error".
 *
 * Answered so far: ATMIsUp, ATMGetVersion (ATM.INI's own Version=) and
 * ATMEnumFonts, from the font database below. Drawing text in a Type 1
 * font is not here yet.
 */

#include "types.h"
#include "idt.h"
#include "seg.h"
#include "ldt.h"
#include "serial.h"
#include "win16.h"
#include "win16seg.h"
#include "win16kernel.h"
#include "gdi.h"
#include "vfs.h"
#include "profile.h"
#include "gdiobj.h"

static WORD rd16p(const uint8_t *p) { return (WORD)(p[0] | (p[1] << 8)); }

static int str_same(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

/* ATM.INI, in the Windows directory, which is where ATM's own installer
   put it and where Acrobat reads it from itself. */
static const char *ini_path(void)
{
    static char path[VFS_MAX_PATH];
    const char *dir = vfs_system_dir();
    int i = 0, j;

    for (j = 0; dir && dir[j] && i < (int)sizeof(path) - 10; j++)
        path[i++] = dir[j];
    for (j = 0; "\\ATM.INI"[j]; j++) path[i++] = "\\ATM.INI"[j];
    path[i] = 0;
    return path;
}

/* ATMGetVersion: major in the high byte, as ACROCORE compares it with
   0x300, from ATM.INI's own "Version=3.01". */
static WORD atm_version(void)
{
    char v[16];
    WORD major = 0, minor = 0;
    int i = 0;

    profile_get(ini_path(), "Settings", "Version", "3.01", v, (int)sizeof(v));
    while (v[i] >= '0' && v[i] <= '9') major = (WORD)(major * 10 + v[i++] - '0');
    if (v[i] == '.') i++;
    while (v[i] >= '0' && v[i] <= '9') minor = (WORD)(minor * 10 + v[i++] - '0');
    return (WORD)((major << 8) | minor);
}

/*
 * **THE FONT DATABASE: ATM.INI, AND EACH FONT'S PFM.** A [Fonts] line is
 * "Face=metrics.PFM,outlines.PFB", and the PFM - the Windows metrics file
 * a PostScript font shipped with - holds what a LOGFONT and ATM's name
 * questions want: the face (AdobeSerMM, which is also the key), the
 * PostScript name in its driver info (AdobeSerifMM, which is what ACROCORE
 * recognises a multiple master by), weight, italic, character set and
 * pitch. Read once, the first time a program asks.
 */
#define ATM_FONTS 64

struct atm_font {
    char    face[LF_FACESIZE];
    char    psname[64];
    char    pfm[VFS_MAX_PATH];
    char    pfb[VFS_MAX_PATH];
    int     mm;                 /* listed in [MMFonts] too */
    WORD    weight;
    uint8_t italic, charset, pitch;
};

static struct atm_font g_font[ATM_FONTS];
static int g_nfont = -1;

static void copy_n(char *d, const char *s, int max)
{
    int i;

    for (i = 0; s && s[i] && i < max - 1; i++) d[i] = s[i];
    d[i] = 0;
}

static uint32_t rd32p(const uint8_t *p)
{
    return (uint32_t)rd16p(p) | ((uint32_t)rd16p(p + 2) << 16);
}

/* A NUL-terminated string at `off` in a PFM, or "" past its end. */
static void pfm_str(const uint8_t *d, uint32_t len, uint32_t off, char *out,
                    int max)
{
    int i = 0;

    while (off < len && d[off] && i < max - 1) out[i++] = (char)d[off++];
    out[i] = 0;
}

static int load_pfm(struct atm_font *f)
{
    static uint8_t d[4096];
    struct vfs_file *fp;
    int n;

    if (vfs_open(f->pfm, &fp) != 0) return 0;
    n = vfs_read(fp, d, sizeof(d));
    vfs_close(fp);
    if (n < 0x95 || rd16p(d) != 0x100) return 0;

    f->italic  = d[0x50];
    f->weight  = rd16p(d + 0x53);
    f->charset = d[0x55];
    f->pitch   = d[0x5A];
    pfm_str(d, (uint32_t)n, rd32p(d + 0x69), f->face, (int)sizeof(f->face));
    pfm_str(d, (uint32_t)n, rd32p(d + 0x75 + 2 + 4 * 5), f->psname,
            (int)sizeof(f->psname));
    return f->face[0] != 0;
}

static void load_db(void)
{
    static char keys[2048];
    char line[2 * VFS_MAX_PATH], mm[8];
    const char *k;

    if (g_nfont >= 0) return;
    g_nfont = 0;
    profile_get(ini_path(), "Fonts", NULL, "", keys, (int)sizeof(keys));
    for (k = keys; *k && g_nfont < ATM_FONTS; ) {
        struct atm_font *f = &g_font[g_nfont];
        int len = 0, i, c;

        while (k[len]) len++;
        profile_get(ini_path(), "Fonts", k, "", line, (int)sizeof(line));
        for (c = 0; line[c] && line[c] != ','; c++) ;
        for (i = 0; i < c && i < VFS_MAX_PATH - 1; i++) f->pfm[i] = line[i];
        f->pfm[i] = 0;
        copy_n(f->pfb, line[c] ? line + c + 1 : "", VFS_MAX_PATH);
        f->mm = profile_get(ini_path(), "MMFonts", k, "", mm,
                            (int)sizeof(mm)) > 0;
        if (load_pfm(f)) {
            kprintf("atm: \"%s\", PostScript name \"%s\"%s\n", f->face,
                    f->psname, f->mm ? ", a multiple master" : "");
            g_nfont++;
        } else {
            kprintf("atm: \"%s\" has no metrics at %s\n", k, f->pfm);
        }
        k += len + 1;
    }
}

/*
 * ATMEnumFonts(options, proc, lParam): every font in ATM.INI's [Fonts],
 * handed to a callback that takes (LOGFONT FAR *, LPSTR name, WORD flags,
 * DWORD lParam) and pops fourteen bytes - read off ACROCORE's callback.
 * That callback adds a font when flags has 0x0100 and treats it as a
 * multiple master one when flags has 0x0200, which it then expects to be
 * one of AdobeSanMM and AdobeSerMM; [MMFonts] is what says which.
 */
static WORD enum_fonts(DWORD proc, DWORD data)
{
    struct win16_ctx cc;
    WORD sel, args[7];
    uint8_t *block;
    int n, i;

    if (!proc || !win16_context(&cc)) return 0;
    load_db();

    for (n = 0; n < g_nfont; n++) {
        struct atm_font *f = &g_font[n];
        LOGFONT16 *lf;

        sel = W16GlobalAlloc(0x0040, sizeof(LOGFONT16) + 64);
        if (!sel) break;
        block = (uint8_t *)w16_ptr((DWORD)sel << 16);
        lf = (LOGFONT16 *)block;
        lf->lfWeight = (int16_t)f->weight;
        lf->lfItalic = f->italic;
        lf->lfCharSet = f->charset;
        lf->lfOutPrecision = 3;                 /* OUT_STROKE_PRECIS */
        lf->lfPitchAndFamily = f->pitch;
        copy_n(lf->lfFaceName, f->face, LF_FACESIZE);
        copy_n((char *)block + sizeof(LOGFONT16), f->psname, 64);

        args[0] = sel;
        args[1] = 0;
        args[2] = sel;
        args[3] = (WORD)sizeof(LOGFONT16);
        args[4] = (WORD)(f->mm ? 0x0300 : 0x0100);
        args[5] = (WORD)(data >> 16);
        args[6] = (WORD)data;
        i = (int)(int16_t)win16_call_on(proc, cc.ss, cc.sp, cc.ds, args, 7);
        W16GlobalFree(sel);
        if (!i) break;
    }
    return 0;
}

/*
 * ATMSelectObject(hdc, hfont, options, LPHANDLE old): select the font
 * into the DC and hand back the one it replaced, which is what each of
 * ACROCORE's three callers reads afterwards. 0 is ATM's "no error"; what
 * the options word asks for beyond that is not known yet.
 */
static WORD select_object(WORD hdc, WORD hfont, DWORD lpold)
{
    uint8_t *old = (uint8_t *)w16_ptr(lpold);
    WORD prev = (WORD)SelectObject((HDC)hdc, (HGDIOBJ)hfont);

    if (old) { old[0] = (uint8_t)prev; old[1] = (uint8_t)(prev >> 8); }
    return 0;
}

/*
 * One call: say what it was, with its arguments in the order they were
 * declared, the first pushed first. The thunk's `retf` removes them.
 */
static void atm_call(struct regs *r, const char *name, int words)
{
    const uint8_t *st = (const uint8_t *)seg_pointer(
        ldt_flat((uint16_t)r->ss3, (uint16_t)r->rsp3));
    int i;

    kprintf("atm: %s(", name);
    for (i = words - 1; st && i >= 0; i--)
        kprintf("%04x%s", (uint32_t)rd16p(st + 4 + 2 * i), i ? " " : "");
    kprintf(")\n");
    r->rax &= ~0xFFFFull;
    r->rdx &= ~0xFFFFull;
    if (str_same(name, "ATMIsUp"))
        r->rax |= 1;
    else if (str_same(name, "ATMGetVersion"))
        r->rax |= atm_version();
    else if (str_same(name, "ATMSelectObject") && st)
        r->rax |= select_object(rd16p(st + 4 + 2 * 4), rd16p(st + 4 + 2 * 3),
                                ((DWORD)rd16p(st + 4 + 2) << 16)
                                | rd16p(st + 4));
    else if (str_same(name, "ATMEnumFonts") && st)
        r->rax |= enum_fonts(((DWORD)rd16p(st + 4 + 2 * 3) << 16)
                             | rd16p(st + 4 + 2 * 2),
                             ((DWORD)rd16p(st + 4 + 2 * 1) << 16)
                             | rd16p(st + 4));
}

#include "atm_fns.h"
