/*
 * w32res.c - a Win32s program's own resources, stage 3: what a PE's
 * resource section holds, found by type and name, and turned into what the
 * native loaders already understand.
 *
 * Win32 changed the formats as it changed everything else that held a
 * string or a word: strings and menus are UTF-16, a dialog template's
 * header and items are laid out afresh, and an accelerator entry is eight
 * bytes where Win16's is five. Each is converted here into the Win16 shape
 * - a menu built with AppendMenu, a dialog template rewritten for the
 * dialog manager's in-memory loader, an accelerator table registered with
 * Win16's own - and a bitmap, which is a DIB in both, handed to
 * CreateDIBitmap as it is.
 *
 * A resource's name or type is a number when its high word is nought, a
 * string otherwise, and a string "#123" is the number 123, as Windows read
 * it.
 */

#include "win32.h"
#include "pe.h"
#include "user.h"
#include "gdi.h"
#include "dib.h"
#include "dialog.h"
#include "kalloc.h"
#include "serial.h"

const struct pe_image *w32_module_image(uint32_t hmod, uint32_t *at);
uint8_t *w32_base(void);
uint32_t w32_proc_tag(uint32_t addr);
WORD     w16_accel_register(const uint8_t *t, int count);
WORD     W16LoadBitmap(WORD inst, DWORD name);
HCURSOR  W16LoadCursor(WORD inst, DWORD name);
HICON    W16LoadIcon(WORD inst, DWORD name);
WORD     W16GetDC(WORD hwnd);

#define RT_BITMAP_      2
#define RT_MENU_        4
#define RT_DIALOG_      5
#define RT_STRING_      6
#define RT_ACCELERATOR_ 9

static uint32_t rd16(const uint8_t *b) { return (uint32_t)b[0] | (uint32_t)b[1] << 8; }
static uint32_t rd32(const uint8_t *b)
{
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16
         | (uint32_t)b[3] << 24;
}
static void wr16(uint8_t *b, uint32_t v) { b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); }

/* A name or a type as the program gave it: a number, or a string. */
static void res_arg(uint32_t v, uint32_t *id, const char **s)
{
    *id = 0;
    *s = 0;
    if (!(v >> 16)) { *id = v; return; }
    *s = w32_str(v);
    if (*s && (*s)[0] == '#') {
        const char *p = *s + 1;
        uint32_t n = 0;

        while (*p >= '0' && *p <= '9') n = n * 10 + (uint32_t)(*p++ - '0');
        if (!*p) { *id = n; *s = 0; }
    }
}

/* The resource's data as a program address and its size; 0 when there is
   none. */
static uint32_t find(uint32_t hmod, uint32_t type, uint32_t name, uint32_t *size)
{
    const struct pe_image *img;
    uint32_t at, tid, nid, rva, n;
    const char *ts, *ns;

    img = w32_module_image(hmod, &at);
    if (!img) return 0;
    res_arg(type, &tid, &ts);
    res_arg(name, &nid, &ns);
    if ((!tid && !ts) || (!nid && !ns)) return 0;
    if (pe_resource(w32_base(), at, img, tid, ts, nid, ns, &rva, &n) != 0) return 0;
    if (size) *size = n;
    return at + rva;
}

/* ---- the KERNEL32 calls --------------------------------------------- */
/*
 * An HRSRC is the program address of the resource's data entry in its
 * image - its RVA and size - which is what Windows NT handed back:
 * LoadResource adds the RVA to the module's base, SizeofResource reads the
 * size, and nothing has to be kept. A table of them kept here filled once
 * Photoshop had looked over its forty-four plug-ins, and every lookup
 * after that failed, its alerts among them.
 */
void w32_res_start(void) { }

uint32_t W32FindResourceA(const uint32_t *a)
{
    const struct pe_image *img;
    uint32_t at, tid, nid, leaf, rva, n;
    const char *ts, *ns;

    res_arg(a[2], &tid, &ts);
    res_arg(a[1], &nid, &ns);
    img = w32_module_image(a[0], &at);
    if (img && (tid || ts) && (nid || ns)
        && pe_resource_leaf(w32_base(), at, img, tid, ts, nid, ns, &leaf, &rva, &n) == 0)
        return at + leaf;
    {
        const char *mn = w32_module_name(a[0]);

        kprintf("w32: %s has no resource ", mn ? mn : "a module");
        if (ts) kprintf("%s", ts); else kprintf("#%u", tid);
        if (ns) kprintf(" %s\n", ns); else kprintf(" #%u\n", nid);
    }
    return 0;
}

/* The data entry an HRSRC names, checked to be inside the module's own
   resources. */
static const uint8_t *entry(uint32_t hmod, uint32_t h, uint32_t *base)
{
    const struct pe_image *img = w32_module_image(hmod, base);

    if (!img || !img->rsrc_rva || h < *base + img->rsrc_rva
        || h + 8 > *base + img->rsrc_rva + img->rsrc_size) return 0;
    return (const uint8_t *)w32_mem(h, 8);
}

uint32_t W32LoadResource(const uint32_t *a)
{
    uint32_t base;
    const uint8_t *e = entry(a[0], a[1], &base);

    return e ? base + rd32(e) : 0;
}

uint32_t W32LockResource(const uint32_t *a) { return a[0]; }
uint32_t W32FreeResource(const uint32_t *a) { (void)a; return 0; }

uint32_t W32SizeofResource(const uint32_t *a)
{
    uint32_t base;
    const uint8_t *e = entry(a[0], a[1], &base);

    return e ? rd32(e + 4) : 0;
}

/*
 * EnumResourceNamesA(module, type, proc, lParam): PROC called with each
 * name the type has - a number as MAKEINTRESOURCE, a string copied onto
 * the program's stack - until it answers FALSE. This is how Photoshop 3
 * finds a plug-in's PIPL resource, which says what the plug-in is and
 * where in the menus it goes.
 */
uint32_t W32EnumResourceNamesA(const uint32_t *a)
{
    const struct pe_image *img;
    uint32_t at, tid, idx, id, any = 0;
    const char *ts;
    char name[64];

    img = w32_module_image(a[0], &at);
    if (!img || !a[2]) return 0;
    res_arg(a[1], &tid, &ts);
    if (!tid && !ts) return 0;
    for (idx = 0; pe_res_name(w32_base(), at, img, tid, ts, idx, &id, name,
                              (int)sizeof(name)) == 0; idx++) {
        uint32_t mark = w32_esp(), arg = id, args[4], r;

        if (!id) {
            uint32_t n = 0;
            char *d;

            while (name[n]) n++;
            arg = w32_push(n + 1);
            d = (char *)w32_mem(arg, n + 1);
            if (!d) { w32_set_esp(mark); break; }
            for (id = 0; id <= n; id++) d[id] = name[id];
        }
        args[0] = a[0]; args[1] = a[1]; args[2] = arg; args[3] = a[3];
        r = w32_call(a[2], args, 4);
        w32_set_esp(mark);
        any = 1;
        if (!r) break;
    }
    return any;
}

/* ---- strings --------------------------------------------------------- */

/* Sixteen to a block, each a count and that many UTF-16 characters. */
uint32_t W32LoadStringA(const uint32_t *a)
{
    uint32_t size, at = find(a[0], RT_STRING_, (a[1] >> 4) + 1, &size), i, k, len;
    const uint8_t *p;
    char *out;

    if (!a[3]) return 0;
    out = (char *)w32_mem(a[2], a[3]);
    if (!out) return 0;
    out[0] = 0;
    p = at ? (const uint8_t *)w32_mem(at, size) : 0;
    if (!p) return 0;
    for (i = 0, k = 0; i < (a[1] & 15); i++) {
        if (k + 2 > size) return 0;
        k += 2 + 2 * rd16(p + k);
    }
    if (k + 2 > size) return 0;
    len = rd16(p + k);
    if (len > a[3] - 1) len = a[3] - 1;
    for (i = 0; i < len && k + 4 + 2 * i <= size; i++) {
        uint32_t c = rd16(p + k + 2 + 2 * i);
        out[i] = (char)(c < 256 ? c : '?');
    }
    out[i] = 0;
    return i;
}

/* ---- bitmaps --------------------------------------------------------- */

static uint32_t dib_colours(const uint8_t *h)
{
    uint32_t hs = rd32(h), bpp, used;

    if (hs == 12) { bpp = rd16(h + 10); return bpp <= 8 ? (1u << bpp) * 3 : 0; }
    bpp = rd16(h + 14);
    used = rd32(h + 32);
    if (!used && bpp <= 8) used = 1u << bpp;
    if (rd32(h + 16) == 3) used = 3;
    return used * 4;
}

uint32_t W32LoadBitmapA(const uint32_t *a)
{
    uint32_t size, at;
    const uint8_t *h;
    HDC dc;
    uint32_t r;

    if (!a[0]) return W16LoadBitmap(0, a[1]);       /* the system's own */
    at = find(a[0], RT_BITMAP_, a[1], &size);
    h = at ? (const uint8_t *)w32_mem(at, size) : 0;
    if (!h || size < 12) return 0;
    dc = (HDC)W16GetDC(0);
    r = (uint32_t)CreateDIBitmap(dc, h, 4, h + rd32(h) + dib_colours(h), h, 0);
    ReleaseDC(0, dc);
    return r;
}

/* ---- menus ----------------------------------------------------------- */

#define MF_POPUP_ 0x0010
#define MF_END_   0x0080

static uint32_t utf16_to(const uint8_t *p, uint32_t room, char *out, int max)
{
    uint32_t k = 0;
    int n = 0;

    while (k + 2 <= room) {
        uint32_t c = rd16(p + k);

        k += 2;
        if (!c) break;
        if (n < max - 1) out[n++] = (char)(c < 256 ? c : '?');
    }
    out[n] = 0;
    return k;
}

static uint32_t menu_items(const uint8_t *p, uint32_t size, uint32_t k, HMENU into, int depth)
{
    char text[128];

    while (k + 2 <= size) {
        uint32_t flags = rd16(p + k), id = 0;

        k += 2;
        if (!(flags & MF_POPUP_)) { if (k + 2 > size) break; id = rd16(p + k); k += 2; }
        k += utf16_to(p + k, size - k, text, sizeof(text));
        if (flags & MF_POPUP_) {
            HMENU sub = CreatePopupMenu();

            if (depth < 4) k = menu_items(p, size, k, sub, depth + 1);
            AppendMenu(into, (flags & ~MF_END_) | MF_POPUP_, (UINT)sub, text);
        } else {
            /* A separator in a resource carries no flag, in a PE as in an
             * NE: no text and an id of nought is the whole of it - which is
             * 16.44's finding for neres.c. Without the rule every separator
             * in Photoshop 3's menus was a blank row that could be clicked,
             * and the one closing its Filter menu, which also carries
             * MF_END, stood alone above the plug-in cascades. */
            if (!text[0] && id == 0) flags |= 0x800;
            AppendMenu(into, flags & ~MF_END_, (UINT)id, (flags & 0x800) || !text[0] ? 0 : text);
        }
        if (flags & MF_END_) break;
    }
    return k;
}

uint32_t W32LoadMenuA(const uint32_t *a)
{
    uint32_t size, at = find(a[0], RT_MENU_, a[1], &size);
    const uint8_t *p = at ? (const uint8_t *)w32_mem(at, size) : 0;
    HMENU bar;

    if (!p || size < 4 || rd16(p) != 0) return 0;      /* the old form */
    bar = CreateMenu();
    if (bar) menu_items(p, size, 4 + rd16(p + 2), bar, 0);
    return (uint32_t)bar;
}

/* ---- accelerators ------------------------------------------------------ */

/* Eight bytes - flags, key, command, padding - into Win16's five. */
uint32_t W32LoadAcceleratorsA(const uint32_t *a)
{
    uint32_t size, at = find(a[0], RT_ACCELERATOR_, a[1], &size), n, i, t;
    const uint8_t *p = at ? (const uint8_t *)w32_mem(at, size) : 0;
    uint8_t *d;

    if (!p || size < 8) return 0;
    n = size / 8;
    t = w32_kdata(5 * n);
    d = t ? (uint8_t *)w32_mem(t, 5 * n) : 0;
    if (!d) return 0;
    for (i = 0; i < n; i++) {
        d[5 * i] = (uint8_t)rd16(p + 8 * i);
        wr16(d + 5 * i + 1, rd16(p + 8 * i + 2));
        wr16(d + 5 * i + 3, rd16(p + 8 * i + 4));
    }
    return (uint32_t)w16_accel_register(d, (int)n);
}

/* ---- dialogs ------------------------------------------------------------ */

/*
 * A Win32 DLGTEMPLATE rewritten as Win16's. The header loses its extended
 * style and narrows its item count to a byte; every string becomes ANSI;
 * an ordinal is 0xFFFF then a word in Win32 and 0xFF then a word in Win16;
 * and each item, aligned to a doubleword in Win32, puts its style after
 * its position and its id where Win16 puts it.
 */
struct out { uint8_t *b; uint32_t n, max; };

static void o8(struct out *o, uint32_t v) { if (o->n < o->max) o->b[o->n] = (uint8_t)v; o->n++; }
static void o16(struct out *o, uint32_t v) { o8(o, v); o8(o, v >> 8); }
static void o32(struct out *o, uint32_t v) { o16(o, v); o16(o, v >> 16); }

/* A sz_Or_Ord field: nought, an ordinal, or a string. CLS says it is a
   control's class, whose ordinal Win16 writes as one byte. */
static uint32_t sz_or_ord(const uint8_t *p, uint32_t k, uint32_t size, struct out *o, int cls, int ord_ff)
{
    uint32_t c;

    if (k + 2 > size) return size;
    c = rd16(p + k);
    if (c == 0xFFFF) {
        uint32_t v = k + 4 <= size ? rd16(p + k + 2) : 0;

        if (cls) o8(o, v);                  /* 0x80 BUTTON ... 0x85 COMBOBOX */
        else if (ord_ff) { o8(o, 0xFF); o16(o, v); }
        else o8(o, 0);
        return k + 4;
    }
    while (k + 2 <= size) {
        c = rd16(p + k);
        k += 2;
        if (!c) break;
        o8(o, c < 256 ? c : '?');
    }
    o8(o, 0);
    return k;
}

static int dlg_convert(const uint8_t *p, uint32_t size, struct out *o)
{
    uint32_t style, n, k, i;

    if (size < 18) return -1;
    if (rd16(p) == 1 && rd16(p + 2) == 0xFFFF) {
        kprintf("w32: an extended dialog template, not read yet\n");
        return -1;
    }
    style = rd32(p);
    n = rd16(p + 8);
    o32(o, style);
    o8(o, n);
    o16(o, rd16(p + 10)); o16(o, rd16(p + 12));
    o16(o, rd16(p + 14)); o16(o, rd16(p + 16));
    k = sz_or_ord(p, 18, size, o, 0, 1);         /* menu */
    k = sz_or_ord(p, k, size, o, 0, 0);          /* class */
    k = sz_or_ord(p, k, size, o, 0, 0);          /* caption */
    if (style & 0x40) {                          /* DS_SETFONT */
        o16(o, k + 2 <= size ? rd16(p + k) : 8);
        k = sz_or_ord(p, k + 2, size, o, 0, 0);
    }
    for (i = 0; i < n; i++) {
        uint32_t ist, x, y, cx, cy, id, extra;

        k = (k + 3) & ~3u;
        if (k + 18 > size) return -1;
        ist = rd32(p + k);
        x = rd16(p + k + 8); y = rd16(p + k + 10);
        cx = rd16(p + k + 12); cy = rd16(p + k + 14);
        id = rd16(p + k + 16);
        o16(o, x); o16(o, y); o16(o, cx); o16(o, cy); o16(o, id); o32(o, ist);
        k = sz_or_ord(p, k + 18, size, o, 1, 0);  /* class */
        k = sz_or_ord(p, k, size, o, 0, 1);       /* text */
        extra = k + 2 <= size ? rd16(p + k) : 0;
        k += 2;
        o8(o, 0);                                 /* creation data dropped */
        k += extra;
    }
    return o->n <= o->max ? 0 : -1;
}

/* A module's dialog template in Win16's layout, in kalloc memory the
   caller frees - for COMDLG32's OFN_ENABLETEMPLATE. */
uint8_t *w32_dialog_template(uint32_t hmod, uint32_t name, uint32_t *len)
{
    uint32_t size, at = find(hmod, RT_DIALOG_, name, &size);
    const uint8_t *p = at ? (const uint8_t *)w32_mem(at, size) : 0;
    struct out o;

    if (!p) return 0;
    o.max = size + 256;
    o.n = 0;
    o.b = (uint8_t *)kalloc(o.max);
    if (!o.b) return 0;
    if (dlg_convert(p, size, &o) != 0) { kfree(o.b); return 0; }
    *len = o.n;
    return o.b;
}

static uint32_t dialog(const uint32_t *a, int modal)
{
    uint32_t size, at = find(a[0], RT_DIALOG_, a[1], &size);
    const uint8_t *p = at ? (const uint8_t *)w32_mem(at, size) : 0;
    struct out o;
    uint32_t r = modal ? 0xFFFFFFFFu : 0;

    if (!p) return r;
    o.max = size + 256;
    o.n = 0;
    o.b = (uint8_t *)kalloc(o.max);
    if (!o.b) return r;
    if (dlg_convert(p, size, &o) == 0) {
        DWORD proc = a[3] ? w32_proc_tag(a[3]) : 0;

        if (modal) r = (uint32_t)dlg_box16_mem(w32_module_word(a[0]), o.b, o.n, (HWND)a[2], proc, (LPARAM)a[4]);
        else r = (uint32_t)dlg_create16_mem(w32_module_word(a[0]), o.b, o.n, (HWND)a[2], proc, (LPARAM)a[4]);
    }
    kfree(o.b);
    return r;
}

uint32_t W32DialogBoxParamA(const uint32_t *a) { return dialog(a, 1); }
uint32_t W32CreateDialogParamA(const uint32_t *a) { return dialog(a, 0); }
