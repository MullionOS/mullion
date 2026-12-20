/*
 * w32misc.c - the small modules a Win32s program imports beside the big
 * three, stage 3: COMDLG32's file dialogs over the Win16 ones, ADVAPI32's
 * registry calls over 3.1's one-tree database, and SHELL32's DragQueryFile.
 *
 * Win32s answered these by thunking down, and so does this: an
 * OPENFILENAMEA is rebuilt as Win16's OPENFILENAME in Win16 memory, every
 * string it points at copied there too, the Win16 dialog run, and what it
 * wrote copied back. A hook or a template of the program's own is 32-bit
 * code and a 32-bit resource, which the Win16 dialog cannot use, so both
 * are left off and the dialog is the standard one.
 */

#include "win32.h"
#include "registry.h"
#include "win16seg.h"
#include "win16kernel.h"
#include "serial.h"
#include "kalloc.h"
#include "prdlg.h"

BOOL W16GetOpenFileName(DWORD);
uint32_t w32_heap_alloc(uint32_t n, int zero);
uint32_t w32_heap_size(uint32_t p);
int      w32_heap_free(uint32_t p);
void w32_free16(WORD h);
uint32_t w32_proc_tag(uint32_t addr);
uint8_t *w32_dialog_template(uint32_t hmod, uint32_t name, uint32_t *len);
extern const uint8_t *g_ofn_tmpl_mem;
extern uint32_t g_ofn_tmpl_len;
extern uint32_t g_w32_lp_from, g_w32_lp_to;
BOOL W16GetSaveFileName(DWORD);
WORD W16DragQueryFile(WORD, WORD, DWORD, WORD);

static uint32_t rd32(const uint8_t *b)
{
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16
         | (uint32_t)b[3] << 24;
}
static uint32_t rd16(const uint8_t *b) { return (uint32_t)b[0] | (uint32_t)b[1] << 8; }
static void wr16(uint8_t *b, uint32_t v) { b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16); b[3] = (uint8_t)(v >> 24);
}

/* ---- Win16 blocks for a dialog's strings -------------------------- */

#define MAX_BLOCKS 8
struct blocks { WORD h[MAX_BLOCKS]; int n; };

static DWORD block(struct blocks *b, uint32_t n)
{
    WORD h;

    if (b->n == MAX_BLOCKS) return 0;
    h = W16GlobalAlloc(0x0042, n ? n : 1);
    if (!h) return 0;
    b->h[b->n++] = h;
    return W16GlobalLock(h);
}

static void blocks_free(struct blocks *b)
{
    int i;

    for (i = 0; i < b->n; i++) w32_free16(b->h[i]);
    b->n = 0;
}

/* A string - or, for a filter, a list of them ending in an empty one -
   from the program into a block; nought for a null pointer. */
static DWORD copy_in(struct blocks *b, uint32_t at, int list, uint32_t room)
{
    const char *s = at ? w32_str(at) : 0;
    uint32_t n = 0, i;
    DWORD fp;
    char *d;

    if (!at) return 0;
    if (!s && !room) return 0;
    if (s) {
        if (list) {
            const char *p = (const char *)w32_mem(at, 1);
            while (w32_mem(at + n, 2) && (p[n] || p[n + 1])) n++;
            n += 2;
        } else {
            while (s[n]) n++;
            n++;
        }
    }
    if (room < n) room = n;
    fp = block(b, room);
    if (!fp) return 0;
    d = (char *)w16_ptr(fp);
    for (i = 0; i < n && s; i++) d[i] = s[i];
    return fp;
}

static void copy_out(DWORD fp, uint32_t at, uint32_t max)
{
    const char *s = fp ? (const char *)w16_ptr(fp) : 0;
    char *d = at && max ? (char *)w32_mem(at, max) : 0;
    uint32_t i;

    if (!s || !d) return;
    for (i = 0; i + 1 < max && s[i]; i++) d[i] = s[i];
    d[i] = 0;
}

/*
 * OPENFILENAMEA, 76 bytes of doublewords and program addresses, into
 * Win16's 72: the window and instance narrowed to words, every pointer a
 * far one into a block.
 */
static uint32_t file_dialog(const uint32_t *a, int save)
{
    uint8_t *o = (uint8_t *)w32_mem(a[0], 76);
    struct blocks b;
    DWORD f16, file, title;
    uint8_t *p;
    uint32_t flags, r;

    if (!o) return 0;
    b.n = 0;
    f16 = block(&b, 72);
    if (!f16) return 0;
    p = (uint8_t *)w16_ptr(f16);
    flags = rd32(o + 52) & ~0xE0u;          /* the template is handed over below */
    file = copy_in(&b, rd32(o + 28), 0, rd32(o + 32));
    title = copy_in(&b, rd32(o + 36), 0, rd32(o + 40));
    wr32(p + 0, 72);
    wr16(p + 4, rd32(o + 4));
    wr16(p + 6, 0);
    wr32(p + 8, copy_in(&b, rd32(o + 12), 1, 0));
    wr32(p + 12, 0); wr32(p + 16, 0);
    wr32(p + 20, rd32(o + 24));             /* nFilterIndex */
    wr32(p + 24, file); wr32(p + 28, rd32(o + 32));
    wr32(p + 32, title); wr32(p + 36, rd32(o + 40));
    wr32(p + 40, copy_in(&b, rd32(o + 44), 0, 0));
    wr32(p + 44, copy_in(&b, rd32(o + 48), 0, 0));
    wr32(p + 48, flags);
    wr16(p + 52, 0); wr16(p + 54, 0);
    wr32(p + 56, copy_in(&b, rd32(o + 60), 0, 0));
    wr32(p + 60, rd32(o + 64));
    wr32(p + 64, 0); wr32(p + 68, 0);
    /* a hook of its own is 32-bit code, called through a tag as a window
       procedure is, and handed the program's own OPENFILENAMEA */
    if ((rd32(o + 52) & 0x20) && rd32(o + 68)) {
        wr32(p + 48, flags | 0x20);
        wr32(p + 64, w32_proc_tag(rd32(o + 68)));
        g_w32_lp_from = f16;
        g_w32_lp_to = a[0];
    }
    /* and a template of its own, from its module's resources, converted */
    if (rd32(o + 52) & 0x40) {
        g_ofn_tmpl_mem = w32_dialog_template(rd32(o + 8), rd32(o + 72), &g_ofn_tmpl_len);
        if (!g_ofn_tmpl_mem) kprintf("w32: a file dialog template that would not convert\n");
    }

    r = save ? W16GetSaveFileName(f16) : W16GetOpenFileName(f16);
    if (g_ofn_tmpl_mem) kfree((void *)g_ofn_tmpl_mem);
    g_ofn_tmpl_mem = 0;
    g_w32_lp_from = g_w32_lp_to = 0;
    if (r) {
        copy_out(file, rd32(o + 28), rd32(o + 32));
        copy_out(title, rd32(o + 36), rd32(o + 40));
        wr32(o + 24, rd32(p + 20));
        wr32(o + 52, (rd32(o + 52) & 0x60u) | rd32(p + 48));
        wr16(o + 56, rd16(p + 52));
        wr16(o + 58, rd16(p + 54));
    }
    blocks_free(&b);
    return r;
}

uint32_t W32GetOpenFileNameA(const uint32_t *a) { return file_dialog(a, 0); }
uint32_t W32GetSaveFileNameA(const uint32_t *a) { return file_dialog(a, 1); }

/* Choosing a colour and printing are not offered here yet: the dialog is
   answered as though the person pressed Cancel, which every caller has to
   handle. */
uint32_t W32ChooseColorA(const uint32_t *a) { (void)a; return 0; }
/*
 * PRINTDLGA, 66 bytes packed, thunked down to Win16's 52: the window and
 * the instance narrowed, the DEVMODE and DEVNAMES copied from the
 * program's global memory into Win16 blocks and back - their layouts are
 * the same in both - and the DC it hands back is the printer DC every
 * GDI32 call here already takes. Its hooks and templates are its own:
 * the templates converted out of its module, the hooks called through a
 * tag, as the file dialogs' are.
 */
#define PD_HOOKS 0x0003F000u
#define PD_TMPL_HANDLES 0x00030000u     /* ENABLE...TEMPLATEHANDLE: not here */
extern const uint8_t *g_pd_tmpl_mem[2];
extern uint32_t       g_pd_tmpl_len[2];

static WORD dm16(uint32_t h)
{
    uint32_t n = h ? w32_heap_size(h) : 0xFFFFFFFFu, i;
    const uint8_t *s;
    WORD k;
    DWORD fp;

    if (!h || n == 0xFFFFFFFFu || !n || n > 0xFFF0 || !(s = (const uint8_t *)w32_mem(h, n)))
        return 0;
    k = W16GlobalAlloc(0x0042, n);
    fp = k ? W16GlobalLock(k) : 0;
    if (!fp) return 0;
    for (i = 0; i < n; i++) ((uint8_t *)w16_ptr(fp))[i] = s[i];
    W16GlobalUnlock(k);
    return k;
}

static uint32_t dm32(WORD k)
{
    uint32_t n = k ? W16GlobalSize(k) : 0, p, i;
    DWORD fp;
    uint8_t *d;

    if (!n || !(fp = W16GlobalLock(k))) return 0;
    p = w32_heap_alloc(n, 0);
    d = p ? (uint8_t *)w32_mem(p, n) : 0;
    for (i = 0; d && i < n; i++) d[i] = ((const uint8_t *)w16_ptr(fp))[i];
    W16GlobalUnlock(k);
    return p;
}

uint32_t W32PrintDlgA(const uint32_t *a)
{
    uint8_t *p = (uint8_t *)w32_mem(a[0], 66), *q;
    struct blocks b;
    WORD hdm, hdn;
    DWORD fp;
    BOOL r;
    int i;

    b.n = 0;
    if (!p || rd32(p) < 66 || !(fp = block(&b, 52))) return 0;
    q = (uint8_t *)w16_ptr(fp);
    for (i = 0; i < 52; i++) q[i] = 0;
    wr32(q, 52);
    wr16(q + 4, rd32(p + 4));
    hdm = dm16(rd32(p + 8));
    hdn = dm16(rd32(p + 12));
    wr16(q + 6, hdm);
    wr16(q + 8, hdn);
    wr32(q + 12, rd32(p + 20) & ~PD_TMPL_HANDLES);
    for (i = 0; i < 10; i++) q[16 + i] = p[24 + i];  /* the five page words */
    wr32(q + 28, rd32(p + 38));
    /* its hooks are 32-bit code, called through a tag as a window
       procedure is, and handed the program's own PRINTDLGA */
    if ((rd32(p + 20) & 0x1000) && rd32(p + 42)) wr32(q + 32, w32_proc_tag(rd32(p + 42)));
    else wr32(q + 12, rd32(q + 12) & ~0x1000u);
    if ((rd32(p + 20) & 0x2000) && rd32(p + 46)) wr32(q + 36, w32_proc_tag(rd32(p + 46)));
    else wr32(q + 12, rd32(q + 12) & ~0x2000u);
    g_w32_lp_from = fp;
    g_w32_lp_to = a[0];
    /* and its templates, from its module's resources, converted */
    for (i = 0; i < 2; i++)
        if (rd32(p + 20) & (0x4000u << i)) {
            g_pd_tmpl_mem[i] = w32_dialog_template(rd32(p + 34), rd32(p + 50 + 4 * i),
                                                   &g_pd_tmpl_len[i]);
            if (!g_pd_tmpl_mem[i])
                kprintf("w32: a print dialog template that would not convert\n");
        }
    r = print_dlg(fp);
    for (i = 0; i < 2; i++) {
        if (g_pd_tmpl_mem[i]) kfree((void *)g_pd_tmpl_mem[i]);
        g_pd_tmpl_mem[i] = 0;
    }
    g_w32_lp_from = g_w32_lp_to = 0;
    if (r) {
        uint32_t odm = rd32(p + 8), odn = rd32(p + 12);

        hdm = rd16(q + 6);
        hdn = rd16(q + 8);
        if (odm) w32_heap_free(odm);
        if (odn) w32_heap_free(odn);
        wr32(p + 8, dm32(hdm));
        wr32(p + 12, dm32(hdn));
        wr32(p + 16, rd16(q + 10));
        wr32(p + 20, (rd32(q + 12) & ~PD_HOOKS) | (rd32(p + 20) & PD_HOOKS));
        /* nCopies and the rest were Win16's words, and so are Win32's */
        for (i = 0; i < 10; i++) p[24 + i] = q[16 + i];
    }
    if (hdm) W16GlobalFree(hdm);
    if (hdn && hdn != hdm) W16GlobalFree(hdn);
    blocks_free(&b);
    return r ? 1 : 0;
}
uint32_t W32CommDlgExtendedError(const uint32_t *a) { (void)a; return 0; }

/* ---- the registry ---------------------------------------------------- */
/*
 * 3.1's registry is one tree, HKEY_CLASSES_ROOT, and a key holds one
 * unnamed string. A Win32 program asks of the other roots too, which Win32s
 * answered as not found, and of a named value, likewise.
 */
#define HKCR32 0x80000000u
#define E_FILE_NOT_FOUND 2u

uint32_t W32RegOpenKeyExA(const uint32_t *a)
{
    uint8_t *out = (uint8_t *)w32_mem(a[4], 4);
    HKEY k;
    LONG r;

    if (!out) return 87;
    if (a[0] == HKCR32) r = RegOpenKey(HKEY_CLASSES_ROOT, a[1] ? w32_str(a[1]) : 0, &k);
    else if (a[0] < 0x80000000u) r = RegOpenKey((HKEY)a[0], a[1] ? w32_str(a[1]) : 0, &k);
    else return E_FILE_NOT_FOUND;
    if (r == 0) wr32(out, (uint32_t)k);
    return (uint32_t)r;
}

uint32_t W32RegQueryValueExA(const uint32_t *a)
{
    const char *name = a[1] ? w32_str(a[1]) : 0;
    uint8_t *cbp = a[5] ? (uint8_t *)w32_mem(a[5], 4) : 0;
    uint8_t *type = a[3] ? (uint8_t *)w32_mem(a[3], 4) : 0;
    char *data;
    LONG cb, r;

    if (name && name[0]) return E_FILE_NOT_FOUND;
    if (!cbp) return 87;
    cb = (LONG)rd32(cbp);
    data = a[4] ? (char *)w32_mem(a[4], cb > 0 ? (uint32_t)cb : 1) : 0;
    {
        char tmp[256];
        LONG n = sizeof(tmp);

        r = RegQueryValue((HKEY)(a[0] == HKCR32 ? HKEY_CLASSES_ROOT : a[0]), 0, tmp, &n);
        if (r == 0) {
            LONG i;

            if (type) wr32(type, 1);                            /* REG_SZ */
            if (data && n <= cb) for (i = 0; i < n; i++) data[i] = tmp[i];
            else if (data) r = 234;                             /* ERROR_MORE_DATA */
            wr32(cbp, (uint32_t)n);
        }
    }
    return (uint32_t)r;
}

uint32_t W32RegCloseKey(const uint32_t *a) { return (uint32_t)RegCloseKey((HKEY)a[0]); }

/* ---- SHELL32 ------------------------------------------------------------- */

uint32_t W32DragQueryFileA(const uint32_t *a)
{
    WORD h;
    DWORD fp;
    uint32_t r, max = a[3] > 0xFFF0 ? 0xFFF0 : a[3];

    if (!a[2] || !max) return W16DragQueryFile((WORD)a[0], (WORD)a[1], 0, 0);
    h = W16GlobalAlloc(0x0042, max);
    fp = h ? W16GlobalLock(h) : 0;
    if (!fp) return 0;
    r = W16DragQueryFile((WORD)a[0], (WORD)a[1], fp, (WORD)max);
    copy_out(fp, a[2], max);
    w32_free16(h);
    return r;
}

/* ---- the clipboard ------------------------------------------------------ */
/*
 * A Win32 HGLOBAL here is memory in the program's region, and the
 * clipboard's is a Win16 block, so the data is copied across in each
 * direction. A bitmap or a palette is a GDI handle and travels as it is.
 */
#include "clipboard.h"

uint32_t w32_heap_alloc(uint32_t n, int zero);
uint32_t w32_heap_size(uint32_t p);

#define CF_BITMAP_  2
#define CF_PALETTE_ 9

uint32_t W32SetClipboardData(const uint32_t *a)
{
    uint32_t n, i;
    const uint8_t *s;
    WORD h;
    DWORD fp;

    if (a[0] == CF_BITMAP_ || a[0] == CF_PALETTE_ || !a[1])
        return (uint32_t)SetClipboardData((UINT)a[0], (HANDLE16)a[1]);
    n = w32_heap_size(a[1]);
    s = n != 0xFFFFFFFFu ? (const uint8_t *)w32_mem(a[1], n ? n : 1) : 0;
    if (!s || n > 0xFFF0) return 0;
    h = W16GlobalAlloc(0x2042, n);                  /* GMEM_DDESHARE too */
    fp = h ? W16GlobalLock(h) : 0;
    if (!fp) return 0;
    for (i = 0; i < n; i++) ((uint8_t *)w16_ptr(fp))[i] = s[i];
    W16GlobalUnlock(h);
    return SetClipboardData((UINT)a[0], h) ? a[1] : 0;
}

uint32_t W32GetClipboardData(const uint32_t *a)
{
    HANDLE16 h = GetClipboardData((UINT)a[0]);
    DWORD fp;
    uint32_t n, p, i;
    const uint8_t *s;
    uint8_t *d;

    if (!h || a[0] == CF_BITMAP_ || a[0] == CF_PALETTE_) return h;
    n = W16GlobalSize(h);
    fp = W16GlobalLock(h);
    if (!fp || !n) return 0;
    s = (const uint8_t *)w16_ptr(fp);
    p = w32_heap_alloc(n, 0);
    d = p ? (uint8_t *)w32_mem(p, n) : 0;
    for (i = 0; d && i < n; i++) d[i] = s[i];
    W16GlobalUnlock(h);
    return p;
}
