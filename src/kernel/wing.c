/*
 * wing.c - WinG, the fast graphics library of 1994, answered by this
 * kernel. December 2026, for SimCity 2000's Windows edition, which
 * ships WING.DLL beside itself and imports seven of its ten functions.
 *
 * **BE WinG RATHER THAN LOAD IT**, as with ATM, DDEML and MCI: the
 * vendor's WING.DLL reaches past GDI into the display driver (DISPLAY.1,
 * the A000h selector, its own WINGDIB.DRV), which is the one layer this
 * kernel does not have and which is not ours to ship. A built-in module
 * is resolved before a file, so the copy on SimCity's disk is not used.
 *
 * **WHAT WinG IS**, all of it: a DIB of eight bits a pixel in the
 * program's own memory, which it writes into directly, and two blits
 * that put it on the screen fast. Everything else is helping: a DC to
 * select it into, the format to ask for, its colour table, a halftone
 * palette and a dithered brush.
 *
 * **SO A WinG BITMAP IS TWO THINGS KEPT IN STEP.** The eight-bit pixels,
 * in low memory a far pointer describes - tiled when the picture is past
 * 64K, which a 640 by 480 one is - and an ordinary 32-bit GDI bitmap,
 * so that TextOut or Rectangle on a WinG DC needs nothing new. The 32
 * bits are brought up to date from the eight the first time a Win16 call
 * uses the DC (wing_dc_touch, from dc_get), and what GDI drew is folded
 * back when the call returns (wing_after_call, from win16_dispatch): a
 * pixel whose 32 bits no longer match its index's colour is given the
 * nearest index. A blit to the screen expands only the rectangle it
 * copies, because that is what WinG is for.
 *
 * **ON THIS DISPLAY THERE IS NO IDENTITY PALETTE TO MAINTAIN**: the
 * screen is truecolour, so an index means its colour-table entry and
 * nothing else. What is chosen here rather than measured: the halftone
 * palette's order (the twenty static colours, then the 6x6x6 cube at
 * index 10, red slowest) and the dither matrices.
 */

#include "wing.h"
#include "gdi.h"
#include "gdiobj.h"
#include "kalloc.h"
#include "ldt.h"
#include "seg.h"
#include "serial.h"
#include "task.h"
#include "win16seg.h"

#define WING_MAX 32

typedef struct {
    uint8_t b, g, r, x;
} RGBQ;

struct wing {
    HBITMAP  bm;                /* 0 when the slot is free */
    int      task;
    uint16_t sel;               /* the first of the run the program holds */
    uint8_t *bits;              /* the same memory, flat */
    int      w, h, stride, topdown;
    RGBQ     ctab[256];
    uint32_t lut[256];          /* each index as a device pixel */
    int      synced;            /* the 32 bits match the 8 for this call */
};

static struct wing g_wing[WING_MAX];
int g_wing_count;
static int     g_pending;
static HBITMAP g_hold;          /* the source of a WinG blit, expanded already */

/* ---- the two halves --------------------------------------------------- */

static struct wing *wing_of(HBITMAP bm)
{
    int i;

    if (!bm || !g_wing_count) return 0;
    for (i = 0; i < WING_MAX; i++)
        if (g_wing[i].bm == bm) return &g_wing[i];
    return 0;
}

static struct surface *surf_of(struct wing *e)
{
    struct gdi_obj *o = obj_get(e->bm, OBJ_BITMAP);

    return o ? &o->u.bitmap.surf : 0;
}

static void make_lut(struct wing *e)
{
    int i;

    for (i = 0; i < 256; i++)
        e->lut[i] = dev_from_colorref(RGB(e->ctab[i].r, e->ctab[i].g,
                                          e->ctab[i].b));
}

static uint8_t *row8(struct wing *e, int y)
{
    return e->bits + (size_t)(e->topdown ? y : e->h - 1 - y) * e->stride;
}

/* The eight bits into the 32, over a rectangle already clipped. */
static void expand(struct wing *e, int x0, int y0, int x1, int y1)
{
    struct surface *s = surf_of(e);
    int x, y;

    if (!s) return;
    for (y = y0; y < y1; y++) {
        const uint8_t *src = row8(e, y);
        uint32_t *dst = s->bits + (size_t)y * s->pitch;

        for (x = x0; x < x1; x++) dst[x] = e->lut[src[x]];
    }
}

/*
 * The nearest index to a device pixel, by squared distance in RGB. GDI
 * mostly draws in colours the table already holds - a program picks its
 * pens and text out of the palette it set - so a small cache answers
 * nearly every pixel after the first.
 */
static uint32_t g_near_key[512];
static uint8_t  g_near_val[512];
static struct wing *g_near_for;

static uint8_t nearest(struct wing *e, uint32_t dev)
{
    unsigned slot = (dev * 2654435761u) >> 23;
    int i, best = 0;
    long bestd = 0x7FFFFFFFL;

    if (g_near_for != e) {
        for (i = 0; i < 512; i++) g_near_key[i] = 0xFFFFFFFFu;
        g_near_for = e;
    }
    if (g_near_key[slot] == dev) return g_near_val[slot];
    for (i = 0; i < 256; i++) {
        long dr = (long)((dev >> 16) & 0xFF) - (long)((e->lut[i] >> 16) & 0xFF);
        long dg = (long)((dev >> 8) & 0xFF) - (long)((e->lut[i] >> 8) & 0xFF);
        long db = (long)(dev & 0xFF) - (long)(e->lut[i] & 0xFF);
        long d2 = dr * dr + dg * dg + db * db;

        if (d2 < bestd) { bestd = d2; best = i; if (!d2) break; }
    }
    g_near_key[slot] = dev;
    g_near_val[slot] = (uint8_t)best;
    return (uint8_t)best;
}

/* What GDI drew, folded back into the eight bits. */
static void reduce(struct wing *e)
{
    struct surface *s = surf_of(e);
    int x, y;

    if (!s) return;
    for (y = 0; y < e->h; y++) {
        uint8_t *dst = row8(e, y);
        const uint32_t *src = s->bits + (size_t)y * s->pitch;

        for (x = 0; x < e->w; x++)
            if (src[x] != e->lut[dst[x]]) dst[x] = nearest(e, src[x]);
    }
}

void wing_dc_touch(struct dc *d)
{
    struct wing *e;

    if (!d->is_memory || d->bitmap == g_hold) return;
    e = wing_of(d->bitmap);
    if (!e || e->synced) return;
    expand(e, 0, 0, e->w, e->h);
    e->synced = 1;
    g_pending = 1;
}

void wing_after_call(void)
{
    int i;

    if (!g_pending) return;
    g_pending = 0;
    for (i = 0; i < WING_MAX; i++)
        if (g_wing[i].bm && g_wing[i].synced) {
            reduce(&g_wing[i]);
            g_wing[i].synced = 0;
        }
}

/* ---- making and freeing one ------------------------------------------- */

static struct wing *wing_make(int w, int h, int topdown, const RGBQ *ctab,
                              int ncolors)
{
    struct wing *e = 0;
    int i, stride = (w + 3) & ~3;
    uint32_t bytes = (uint32_t)stride * (uint32_t)h;
    void *mem;

    for (i = 0; i < WING_MAX; i++)
        if (!g_wing[i].bm) { e = &g_wing[i]; break; }
    if (!e) {
        kprintf("wing: all %d WinG bitmaps are in use\n", WING_MAX);
        return 0;
    }
    mem = kalloc_low(bytes);
    if (!mem) {
        kprintf("wing: no low memory for a %dx%d bitmap\n", w, h);
        return 0;
    }
    for (i = 0; i < (int)bytes; i++) ((uint8_t *)mem)[i] = 0;
    e->sel = ldt_alloc(seg_linear(mem), bytes, 0);
    if (!e->sel) {
        kfree(mem);
        return 0;
    }
    e->bm = CreateCompatibleBitmap(0, w, h);
    if (!e->bm) {
        ldt_free(e->sel);
        kfree(mem);
        return 0;
    }
    e->bits = (uint8_t *)mem;
    e->w = w;
    e->h = h;
    e->stride = stride;
    e->topdown = topdown;
    e->task = task_cur();
    e->synced = 0;
    for (i = 0; i < 256; i++) {
        if (ctab && i < ncolors) e->ctab[i] = ctab[i];
        else e->ctab[i].r = e->ctab[i].g = e->ctab[i].b = e->ctab[i].x = 0;
    }
    make_lut(e);
    expand(e, 0, 0, w, h);
    g_wing_count++;
    return e;
}

static void wing_free(struct wing *e, int delete_bitmap)
{
    HBITMAP bm = e->bm;

    e->bm = 0;
    g_wing_count--;
    if (g_near_for == e) g_near_for = 0;
    ldt_free(e->sel);
    kfree(e->bits);
    if (delete_bitmap) DeleteObject(bm);
}

/* DeleteObject's: the GDI half is going, so the eight bits go with it. */
void wing_bitmap_gone(HBITMAP bm)
{
    struct wing *e = wing_of(bm);

    if (e) wing_free(e, 0);
}

/*
 * A finished task's WinG bitmaps, the twentieth-odd thing it gives back.
 * The selector is the reason: the program held it, and a descriptor
 * left describing freed memory is the 16.18 fault waiting to happen.
 */
void wing_task_ended(int task)
{
    int i, n = 0;

    for (i = 0; i < WING_MAX; i++)
        if (g_wing[i].bm && g_wing[i].task == task) {
            wing_free(&g_wing[i], 1);
            n++;
        }
    if (n) kprintf("wing: %d bitmap%s of task %d given back\n", n,
                   n == 1 ? "" : "s", task);
}

/* ---- the entry points ------------------------------------------------- */

WORD WinGCreateDC(void)
{
    return CreateCompatibleDC(0);
}

/*
 * **THE FORMAT TO ASK FOR IS TOP-DOWN**, which is what WinG said when a
 * top-down DIB was the faster of the two: biHeight -1. Here neither is
 * faster, and top-down is the one a program's arithmetic is simplest
 * for, which is why it asked.
 */
BOOL W16WinGRecommendDIBFormat(DWORD lpbmi)
{
    uint8_t *p = (uint8_t *)w16_ptr(lpbmi);
    int i;

    if (!p) return 0;
    for (i = 0; i < 40; i++) p[i] = 0;
    p[0] = 40;                          /* biSize */
    p[4] = 1;                           /* biWidth 1 */
    p[8] = 0xFF; p[9] = 0xFF; p[10] = 0xFF; p[11] = 0xFF;  /* biHeight -1 */
    p[12] = 1;                          /* biPlanes */
    p[14] = 8;                          /* biBitCount */
    return 1;
}

static int32_t rd32le(const uint8_t *p)
{
    return (int32_t)(p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24));
}

WORD W16WinGCreateBitmap(WORD hdc, DWORD lpbmi, DWORD lplpbits)
{
    const uint8_t *p = (const uint8_t *)w16_ptr(lpbmi);
    struct wing *e;
    int32_t w, h, size, nc;
    int bits;

    (void)hdc;
    if (!p) return 0;
    size = rd32le(p);
    w = rd32le(p + 4);
    h = rd32le(p + 8);
    bits = p[14] | (p[15] << 8);
    nc = rd32le(p + 32);
    if (size < 40 || w <= 0 || h == 0 || bits != 8 || rd32le(p + 16) != 0) {
        kprintf("wing: WinGCreateBitmap refused %dx%d at %d bits, "
                "compression %d - WinG made 8-bit uncompressed DIBs only\n",
                (int)w, (int)h, bits, (int)rd32le(p + 16));
        return 0;
    }
    if (nc <= 0 || nc > 256) nc = 256;
    e = wing_make((int)w, h < 0 ? (int)-h : (int)h, h < 0,
                  (const RGBQ *)(p + size), (int)nc);
    if (!e) return 0;
    if (lplpbits) {
        uint8_t *pp = (uint8_t *)w16_ptr(lplpbits);
        if (pp) {
            pp[0] = 0; pp[1] = 0;
            pp[2] = (uint8_t)e->sel; pp[3] = (uint8_t)(e->sel >> 8);
        }
    }
    kprintf("wing: %dx%d %s bitmap 0x%04x, its pixels at %04x:0000\n",
            e->w, e->h, e->topdown ? "top-down" : "bottom-up",
            (unsigned)e->bm, (unsigned)e->sel);
    return e->bm;
}

DWORD W16WinGGetDIBPointer(WORD hbm, DWORD lpbmi)
{
    struct wing *e = wing_of(hbm);

    if (!e) return 0;
    if (lpbmi) {
        uint8_t *p = (uint8_t *)w16_ptr(lpbmi);
        int32_t h = e->topdown ? -e->h : e->h;
        int i;

        if (p) {
            for (i = 0; i < 40; i++) p[i] = 0;
            p[0] = 40;
            p[4] = (uint8_t)e->w; p[5] = (uint8_t)(e->w >> 8);
            p[8] = (uint8_t)h; p[9] = (uint8_t)(h >> 8);
            p[10] = (uint8_t)(h >> 16); p[11] = (uint8_t)(h >> 24);
            p[12] = 1;
            p[14] = 8;
            for (i = 0; i < 256; i++) ((RGBQ *)(p + 40))[i] = e->ctab[i];
        }
    }
    return (DWORD)e->sel << 16;
}

static struct wing *wing_of_dc(WORD hdc)
{
    struct dc *d = dc_get(hdc);

    return d && d->is_memory ? wing_of(d->bitmap) : 0;
}

WORD W16WinGGetDIBColorTable(WORD hdc, WORD start, WORD n, DWORD lprgb)
{
    struct wing *e = wing_of_dc(hdc);
    RGBQ *q = (RGBQ *)w16_ptr(lprgb);
    int i;

    if (!e || !q || start >= 256) return 0;
    if (start + n > 256) n = (WORD)(256 - start);
    for (i = 0; i < n; i++) q[i] = e->ctab[start + i];
    return n;
}

/*
 * A new colour table changes what every pixel MEANS, so the 32-bit half
 * is stale everywhere - which needs nothing done: it is expanded afresh
 * whenever a call next uses it, and a blit expands its rectangle anyway.
 */
WORD W16WinGSetDIBColorTable(WORD hdc, WORD start, WORD n, DWORD lprgb)
{
    struct wing *e = wing_of_dc(hdc);
    const RGBQ *q = (const RGBQ *)w16_ptr(lprgb);
    int i;

    if (!e || !q || start >= 256) return 0;
    if (start + n > 256) n = (WORD)(256 - start);
    for (i = 0; i < n; i++) e->ctab[start + i] = q[i];
    make_lut(e);
    if (g_near_for == e) g_near_for = 0;
    if (e->synced) expand(e, 0, 0, e->w, e->h);
    return n;
}

/* The halftone palette: the twenty static colours at either end, as
   3.1's default system palette has them, and the 6x6x6 cube between. */
static const uint8_t g_static[20][3] = {
    {0x00,0x00,0x00},{0x80,0x00,0x00},{0x00,0x80,0x00},{0x80,0x80,0x00},
    {0x00,0x00,0x80},{0x80,0x00,0x80},{0x00,0x80,0x80},{0xC0,0xC0,0xC0},
    {0xC0,0xDC,0xC0},{0xA6,0xCA,0xF0},
    {0xFF,0xFB,0xF0},{0xA0,0xA0,0xA4},{0x80,0x80,0x80},{0xFF,0x00,0x00},
    {0x00,0xFF,0x00},{0xFF,0xFF,0x00},{0x00,0x00,0xFF},{0xFF,0x00,0xFF},
    {0x00,0xFF,0xFF},{0xFF,0xFF,0xFF},
};

static void halftone_entry(int i, uint8_t *r, uint8_t *g, uint8_t *b)
{
    if (i < 10 || i >= 246) {
        const uint8_t *c = g_static[i < 10 ? i : i - 236];
        *r = c[0]; *g = c[1]; *b = c[2];
    } else if (i < 226) {
        int k = i - 10;
        *r = (uint8_t)(51 * (k / 36));
        *g = (uint8_t)(51 * ((k / 6) % 6));
        *b = (uint8_t)(51 * (k % 6));
    } else {
        *r = *g = *b = 0;
    }
}

WORD W16WinGCreateHalftonePalette(void)
{
    static uint8_t buf[4 + 256 * 4];
    LOGPALETTE16 *lp = (LOGPALETTE16 *)buf;
    int i;

    lp->palVersion = 0x300;
    lp->palNumEntries = 256;
    for (i = 0; i < 256; i++) {
        PALETTEENTRY *pe = &lp->palPalEntry[i];
        halftone_entry(i, &pe->peRed, &pe->peGreen, &pe->peBlue);
        pe->peFlags = 0;
    }
    return CreatePalette(lp);
}

/*
 * **A DITHERED BRUSH, IN THE CUBE'S SIX LEVELS.** Each channel is placed
 * between two of 0, 51 ... 255 and the threshold matrix decides which,
 * pixel by pixel - so a colour the cube holds exactly is a solid brush
 * and one between is a pattern of its two neighbours. The three types:
 * dispersed 4x4 and 8x8 (Bayer), and clustered 4x4.
 */
static const uint8_t g_bayer8[64] = {
     0,32, 8,40, 2,34,10,42, 48,16,56,24,50,18,58,26,
    12,44, 4,36,14,46, 6,38, 60,28,52,20,62,30,54,22,
     3,35,11,43, 1,33, 9,41, 51,19,59,27,49,17,57,25,
    15,47, 7,39,13,45, 5,37, 63,31,55,23,61,29,53,21,
};
static const uint8_t g_bayer4[16] = {
     0, 8, 2,10,  12, 4,14, 6,   3,11, 1, 9,  15, 7,13, 5,
};
static const uint8_t g_cluster4[16] = {
    12, 5, 6,13,  4, 0, 1, 7,  11, 3, 2, 8,  15,10, 9,14,
};

static int dither_level(int v, int x, int y, int type)
{
    int scaled = v * 5, base = scaled / 255, frac = scaled % 255;
    int t;

    if (type == 1) t = (g_bayer8[(y & 7) * 8 + (x & 7)] * 255 + 128) / 64;
    else if (type == 2) t = (g_cluster4[(y & 3) * 4 + (x & 3)] * 255 + 128) / 16;
    else t = (g_bayer4[(y & 3) * 4 + (x & 3)] * 255 + 128) / 16;
    return base + (frac > t ? 1 : 0);
}

WORD W16WinGCreateHalftoneBrush(WORD hdc, DWORD color, WORD dither)
{
    HBITMAP bm = CreateCompatibleBitmap(0, 8, 8);
    struct gdi_obj *o;
    HBRUSH br;
    int x, y;

    (void)hdc;
    if (!bm) return 0;
    o = obj_get(bm, OBJ_BITMAP);
    for (y = 0; y < 8; y++)
        for (x = 0; x < 8; x++) {
            int r = dither_level(GetRValue(color), x, y, dither);
            int g = dither_level(GetGValue(color), x, y, dither);
            int b = dither_level(GetBValue(color), x, y, dither);

            o->u.bitmap.surf.bits[y * o->u.bitmap.surf.pitch + x] =
                dev_from_colorref(RGB(51 * r, 51 * g, 51 * b));
        }
    br = CreatePatternBrush(bm);
    DeleteObject(bm);           /* the brush keeps a copy of its own */
    return br;
}

/*
 * The source rectangle, in the bitmap's pixels and clipped to them,
 * expanded before the blit; g_hold keeps dc_get from expanding the
 * whole picture again for a call that reads only this much.
 */
static struct wing *prepare_src(WORD src, int xs, int ys, int ws, int hs)
{
    struct wing *e = wing_of_dc(src);
    int x0, y0, x1, y1;

    if (!e || e->synced) return e;
    if (ws < 0) { xs += ws; ws = -ws; }
    if (hs < 0) { ys += hs; hs = -hs; }
    x0 = xs < 0 ? 0 : xs;
    y0 = ys < 0 ? 0 : ys;
    x1 = xs + ws > e->w ? e->w : xs + ws;
    y1 = ys + hs > e->h ? e->h : ys + hs;
    if (x1 > x0 && y1 > y0) expand(e, x0, y0, x1, y1);
    g_hold = e->bm;
    return e;
}

BOOL W16WinGBitBlt(WORD dst, int x, int y, int w, int h,
                   WORD src, int xs, int ys)
{
    int r;

    prepare_src(src, xs, ys, w, h);
    r = BitBlt(dst, x, y, w, h, src, xs, ys, SRCCOPY);
    g_hold = 0;
    return r ? 1 : 0;
}

BOOL W16WinGStretchBlt(WORD dst, int x, int y, int w, int h,
                       WORD src, int xs, int ys, int ws, int hs)
{
    int r;

    prepare_src(src, xs, ys, ws, hs);
    r = StretchBlt(dst, x, y, w, h, src, xs, ys, ws, hs, SRCCOPY);
    g_hold = 0;
    return r ? 1 : 0;
}

/* ---- the check -------------------------------------------------------- */

/*
 * What can go wrong quietly: the rows the wrong way up, an index read
 * through the wrong table, GDI's drawing not reaching the eight bits or
 * reaching them as the wrong index, and a dither that is not solid for a
 * colour the cube holds. Each is a bit.
 */
void wing_selftest(void)
{
    static RGBQ ctab[4] = {
        /* blue, green, red, reserved: black, blue, green, red */
        {0x00,0x00,0x00,0}, {0xFF,0x00,0x00,0}, {0x00,0xFF,0x00,0}, {0x00,0x00,0xFF,0},
    };
    unsigned score = 0, full = 0x7F;
    struct wing *e;
    HDC wdc, mdc;
    HBITMAP mbm, old1, old2;
    struct gdi_obj *o;
    int x, y, ok;

    /* A 4 by 2 bottom-up bitmap: row 0 in memory is the BOTTOM row. */
    e = wing_make(4, 2, 0, ctab, 4);
    if (!e) { kprintf("wing: selftest could not make a bitmap\n"); return; }
    for (x = 0; x < 4; x++) {
        e->bits[x] = (uint8_t)x;                 /* bottom row: 0 1 2 3 */
        e->bits[e->stride + x] = (uint8_t)(3 - x); /* top row: 3 2 1 0 */
    }
    wdc = CreateCompatibleDC(0);
    old1 = (HBITMAP)SelectObject(wdc, e->bm);
    mdc = CreateCompatibleDC(0);
    mbm = CreateCompatibleBitmap(0, 4, 2);
    old2 = (HBITMAP)SelectObject(mdc, mbm);

    /* Bit 0: the blit puts the TOP row at y 0, through the table. */
    BitBlt(mdc, 0, 0, 4, 2, wdc, 0, 0, SRCCOPY);
    wing_after_call();
    o = obj_get(mbm, OBJ_BITMAP);
    ok = 1;
    for (x = 0; x < 4; x++)
        if (o->u.bitmap.surf.bits[x] != e->lut[3 - x]
            || o->u.bitmap.surf.bits[o->u.bitmap.surf.pitch + x] != e->lut[x])
            ok = 0;
    if (ok) score |= 1;

    /* Bit 1: the table is RGBQUAD, blue first - index 3 is red. */
    if (GetPixel(mdc, 0, 0) == RGB(0xFF, 0, 0)) score |= 2;

    /* Bit 2: GDI drawing on the WinG DC reaches the eight bits as the
       index of the colour drawn - red at the bottom left. */
    SetPixel(wdc, 0, 1, RGB(0xFF, 0, 0));
    wing_after_call();
    if (e->bits[0] == 3) score |= 4;

    /* Bit 3: and a pixel GDI did not touch keeps its index. */
    if (e->bits[1] == 1 && e->bits[e->stride + 3] == 0) score |= 8;

    /* Bit 4: a colour the table lacks goes to the nearest. */
    SetPixel(wdc, 1, 0, RGB(0x10, 0xE0, 0x20));
    wing_after_call();
    if (e->bits[e->stride + 1] == 2) score |= 16;

    /* Bit 5: a new colour table changes what a blit shows. */
    {
        RGBQ blue = {0xFF, 0x00, 0x00, 0};
        e->ctab[3] = blue;
        make_lut(e);
        BitBlt(mdc, 0, 0, 4, 2, wdc, 0, 0, SRCCOPY);
        wing_after_call();
        if (GetPixel(mdc, 0, 0) == RGB(0, 0, 0xFF)) score |= 32;
    }

    /* Bit 6: a cube colour dithers solid, a colour between does not. */
    {
        int same = 1, mixed = 0, first = dither_level(102, 0, 0, 0);
        int lo = dither_level(128, 0, 0, 1), k;

        for (k = 0; k < 64; k++) {
            if (dither_level(102, k & 7, k >> 3, 1) != first) same = 0;
            if (dither_level(128, k & 7, k >> 3, 1) != lo) mixed = 1;
        }
        if (same && first == 2 && mixed) score |= 64;
    }

    SelectObject(mdc, old2);
    DeleteObject(mbm);
    DeleteDC(mdc);
    SelectObject(wdc, old1);
    DeleteDC(wdc);
    wing_free(e, 1);
    (void)y;
    kprintf("wing: selftest %s, %u of %u\n", score == full ? "OK" : "WRONG",
            score, full);
}
