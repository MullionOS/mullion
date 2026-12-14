/*
 * mciavi.c - the picture half of MCI's AVIVideo device, milestone 32.
 * See mciavi.h.
 *
 * **BE THE DRIVER RATHER THAN LOAD THEIRS**, for the third time after
 * waveaudio in 16.29 and the sequencer in 29: Video for Windows 1.1
 * registers `AVIVideo=mciavi.drv` under SYSTEM.INI's [mci], and
 * MCIAVI.DRV is Microsoft's, so a public image cannot carry it. What it
 * answered is measurable instead - its own command table resource lists
 * every command and flag - and VfW 1.1's Media Player, measured with
 * neimports, imports nothing from MSVIDEO at all: it plays video through
 * MCI alone, so this device is all it needs.
 *
 * The codecs are this project's: Cinepak in cvid.c, and uncompressed
 * frames here. A frame of a codec nothing here decodes leaves the
 * picture black while the sound plays, and says so once.
 */

#include "mciavi.h"
#include "avi.h"
#include "cvid.h"
#include "vdec.h"
#include "mci.h"
#include "kalloc.h"
#include "serial.h"
#include "gdi.h"
#include "gdiobj.h"
#include "user.h"
#include "vfs.h"

#define AVI_MAX_FRAMES  65536u

struct mci_video {
    uint8_t  *img;              /* the file; the frames are offsets in it */
    struct avi a;
    struct avi_chunk *frames;
    uint32_t  nframes;

    struct cvid *cv;            /* Cinepak state, for a cvid stream    */
    struct rt21 *rt;            /* Indeo 2.1 state and its planes      */
    void *rtmem;
    struct iv3 *iv;             /* Indeo 3 state, its strips, and the  */
    void *ivmem;                /* planes it decodes into, for an IV31 */
    uint8_t *yvu;               /* or IV32 stream                      */
    uint32_t *pic;              /* the picture, w*h 0x00RRGGBB          */
    struct vdec dec;            /* the codec over `pic`                 */
    int       cur;              /* the frame `pic` holds, -1 for none   */
    int       said;             /* an unknown codec has been named      */

    HWND      own;              /* the default window, ours             */
    HWND      win;              /* where it is drawn: `own` or a program's */
    RECT      src, dst;         /* left, top, width, height             */
    HBITMAP   bmp;              /* the picture as a GDI bitmap          */
};

/* Which video a default window shows. Four devices at most, as mci.c. */
#define AVI_WINDOWS 8
static struct { HWND h; struct mci_video *v; } g_win[AVI_WINDOWS];

static struct mci_video *video_of(HWND h)
{
    int i;

    for (i = 0; i < AVI_WINDOWS; i++)
        if (g_win[i].h == h) return g_win[i].v;
    return 0;
}

static void bind(HWND h, struct mci_video *v)
{
    int i;

    for (i = 0; i < AVI_WINDOWS; i++)
        if (!g_win[i].h) { g_win[i].h = h; g_win[i].v = v; return; }
}

static void unbind(struct mci_video *v)
{
    int i;

    for (i = 0; i < AVI_WINDOWS; i++)
        if (g_win[i].v == v) { g_win[i].h = 0; g_win[i].v = 0; }
}

/* ------------------------------------------------------------------ */
/* Frames                                                             */
/* ------------------------------------------------------------------ */

static int is_cinepak(uint32_t cc)
{
    return cc == AVI_FOURCC('c', 'v', 'i', 'd') ||
           cc == AVI_FOURCC('C', 'V', 'I', 'D');
}

static int is_indeo2(uint32_t cc)
{
    return cc == AVI_FOURCC('R', 'T', '2', '1') ||
           cc == AVI_FOURCC('r', 't', '2', '1');
}

static int is_indeo3(uint32_t cc)
{
    return cc == AVI_FOURCC('I', 'V', '3', '2') ||
           cc == AVI_FOURCC('i', 'v', '3', '2') ||
           cc == AVI_FOURCC('I', 'V', '3', '1') ||
           cc == AVI_FOURCC('i', 'v', '3', '1');
}

/*
 * Indeo 3's tables come from rules (iv3tab_gen.c), which reproduce the
 * driver's but for codebooks 16 to 19 and eight values. If the machine
 * has Intel's IR32.DLL - Video for Windows put it in the system
 * directory - those are taken from it, after iv3_tables has checked the
 * rest against the rules. Asked at each Indeo film until one is found,
 * so a DLL installed later is noticed.
 */
static void indeo3_tables(void)
{
    static const char *const sub[] = { "\\SYSTEM\\IR32.DLL", "\\IR32.DLL" };
    static int said;
    char path[VFS_MAX_PATH];
    const char *dir = vfs_system_dir();
    unsigned t;

    if (iv3_tables_loaded()) return;
    for (t = 0; t < 3; t++) {
        const char *a = t < 2 ? dir : "C:\\WINDOWS", *b = t < 2 ? sub[t] : sub[0];
        uint8_t *dll;
        uint32_t len, i = 0, j;

        if (!a) continue;
        for (j = 0; a[j] && i < sizeof(path) - 20; j++) path[i++] = a[j];
        for (j = 0; b[j]; j++) path[i++] = b[j];
        path[i] = 0;
        dll = vfs_read_all(path, 4u * 1024 * 1024, &len, 0);
        if (!dll) continue;
        if (iv3_tables(dll, len) == 0)
            kprintf("mciavi: Indeo 3 tables checked and taken from %s\n", path);
        else
            kprintf("mciavi: %s: %s\n", path, iv3_error());
        kfree(dll);
        if (iv3_tables_loaded()) return;
    }
    if (!said) {
        kprintf("mciavi: no IR32.DLL here, so Indeo 3 has its rules' tables:"
                " codebooks 16 to 19 refused, eight values the rules' own\n");
        said = 1;
    }
}

/*
 * Indeo 2.1's tables are not rules, as far as anyone has found: its delta
 * set and the order of its code look trained. So they come from the
 * machine's own IR21_R.DLL, which Video for Windows put in the system
 * directory, found by their shape and checked (rt21_tables) - and an
 * RT21 film plays nothing without it. Asked at each film until found.
 */
static void indeo2_tables(void)
{
    static const char *const sub[] = { "\\SYSTEM\\IR21_R.DLL", "\\IR21_R.DLL",
                                       "\\SYSTEM\\IR21.DLL" };
    static int said;
    char path[VFS_MAX_PATH];
    const char *dir = vfs_system_dir();
    unsigned t;

    if (rt21_tables_loaded()) return;
    for (t = 0; t < 4; t++) {
        const char *a = t < 3 ? dir : "C:\\WINDOWS", *b = t < 3 ? sub[t] : sub[0];
        uint8_t *dll;
        uint32_t len, i = 0, j;

        if (!a) continue;
        for (j = 0; a[j] && i < sizeof(path) - 20; j++) path[i++] = a[j];
        for (j = 0; b[j]; j++) path[i++] = b[j];
        path[i] = 0;
        dll = vfs_read_all(path, 4u * 1024 * 1024, &len, 0);
        if (!dll) continue;
        if (rt21_tables(dll, len) == 0)
            kprintf("mciavi: Indeo 2.1 tables found in %s and checked\n", path);
        else
            kprintf("mciavi: %s: %s\n", path, rt21_error());
        kfree(dll);
        if (rt21_tables_loaded()) return;
    }
    if (!said) {
        kprintf("mciavi: no IR21_R.DLL here, so an Indeo 2.1 film shows no picture\n");
        said = 1;
    }
}

static void decode_one(struct mci_video *v, uint32_t f)
{
    const struct avi_chunk *c = &v->frames[f];
    const uint8_t *p = v->img + c->off;

    if (vdec_frame(&v->dec, p, c->len) && !v->said) {
        v->said = 1;
        kprintf("mciavi: frame %u in codec 0x%x, %u bit, was not decoded; "
                "the sound plays on\n", f, v->a.compression,
                (unsigned)v->a.bits);
    }
}

/* Bring `pic` to frame `n`, decoding forward from where it is, or from
   the start: an inter frame changes what the one before it drew. */
static void decode_to(struct mci_video *v, uint32_t n)
{
    uint32_t f;

    if (n >= v->nframes) n = v->nframes ? v->nframes - 1 : 0;
    if (!v->nframes || (int)n == v->cur) return;
    if (v->cur < 0 || (int)n < v->cur) {
        vdec_reset(&v->dec);
        f = 0;
    } else {
        f = (uint32_t)v->cur + 1;
    }
    for (; f <= n; f++) decode_one(v, f);
    v->cur = (int)n;

    /* Into the bitmap the blit reads, row by row: its pitch is its own. */
    {
        struct gdi_obj *o = obj_get(v->bmp, OBJ_BITMAP);
        uint32_t y, x;

        if (!o) return;
        for (y = 0; y < v->a.height; y++)
            for (x = 0; x < v->a.width; x++)
                o->u.bitmap.surf.bits[y * o->u.bitmap.surf.pitch + x] =
                    v->pic[y * v->a.width + x];
    }
}

/* ------------------------------------------------------------------ */
/* Drawing                                                            */
/* ------------------------------------------------------------------ */

void mciavi_paint(struct mci_video *v, HDC hdc)
{
    HDC mem;
    HGDIOBJ old;

    if (!v || !hdc || !v->bmp) return;
    if (v->cur < 0) decode_to(v, 0);
    mem = CreateCompatibleDC(hdc);
    if (!mem) return;
    old = SelectObject(mem, v->bmp);
    StretchBlt(hdc, v->dst.left, v->dst.top, v->dst.right, v->dst.bottom,
               mem, v->src.left, v->src.top, v->src.right, v->src.bottom,
               SRCCOPY);
    SelectObject(mem, old);
    DeleteDC(mem);
}

static void draw_now(struct mci_video *v)
{
    HDC hdc;

    if (!v->win || !IsWindow(v->win) || !IsWindowVisible(v->win)) return;
    hdc = GetDC(v->win);
    if (!hdc) return;
    mciavi_paint(v, hdc);
    ReleaseDC(v->win, hdc);
}

void mciavi_show(struct mci_video *v, uint32_t frame)
{
    if (!v) return;
    if (frame >= v->nframes && v->nframes) frame = v->nframes - 1;
    if ((int)frame == v->cur) return;
    decode_to(v, frame);
    draw_now(v);
}

/* The default window: a frame round the picture, the picture its client
   area, and closing it hides it rather than closing the device. */
static LRESULT avi_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(h, &ps);

        mciavi_paint(video_of(h), hdc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_CLOSE:
        ShowWindow(h, SW_HIDE);
        return 0;
    }
    return DefWindowProc(h, msg, wp, lp);
}

void mciavi_init(void)
{
    WNDCLASS wc;

    wc.style         = 0;
    wc.lpfnWndProc   = avi_proc;
    wc.cbClsExtra    = 0;
    wc.cbWndExtra    = 0;
    wc.hInstance     = 0;
    wc.hIcon         = 0;
    wc.hCursor       = 0;
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszMenuName  = NULL;
    wc.lpszClassName = "AVIWnd";
    RegisterClass(&wc);
}

/* ------------------------------------------------------------------ */
/* The sound                                                          */
/* ------------------------------------------------------------------ */

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

/*
 * The sound stream's chunks, in order, as one PCM buffer long enough for
 * the picture too: Microsoft ADPCM is decoded the way 31 decodes a .WAV,
 * and anything else - a codec nothing here has, or no sound at all - is
 * silence, which still gives the device its clock.
 */
static DWORD make_sound(struct mci_video *v, struct riff_wave *fmt,
                        uint8_t **pcm, uint32_t *pcm_len)
{
    const struct avi *a = &v->a;
    uint64_t usec = (uint64_t)v->nframes * a->usec_frame;
    uint32_t want, have = 0, i;
    uint8_t *raw = 0, *buf;
    struct avi_chunk *ch = 0;
    int pcm_ok = a->astream >= 0 && a->a_format == 1
                 && (a->a_bits == 8 || a->a_bits == 16)
                 && (a->a_channels == 1 || a->a_channels == 2);
    int adpcm = a->astream >= 0 && a->a_format == RIFF_MS_ADPCM
                && a->a_fmt_len >= 22;

    for (i = 0; i < sizeof *fmt; i++) ((uint8_t *)fmt)[i] = 0;
    fmt->format = RIFF_PCM;
    if (pcm_ok || adpcm) {
        fmt->channels = a->a_channels;
        fmt->rate     = a->a_rate;
        fmt->bits     = adpcm ? 16 : a->a_bits;
    } else {
        if (a->astream >= 0)
            kprintf("mciavi: sound in format %u is not played here\n",
                    (unsigned)a->a_format);
        fmt->channels = 1;
        fmt->rate = 11025;
        fmt->bits = 8;
    }
    if (fmt->rate < 1000 || fmt->rate > 96000) fmt->rate = 11025;
    fmt->align = (uint16_t)(fmt->channels * fmt->bits / 8);
    fmt->avg_bytes = fmt->rate * fmt->align;
    want = (uint32_t)(usec * fmt->avg_bytes / 1000000u);
    want -= want % fmt->align;

    /* The chunks, gathered. */
    if ((pcm_ok || adpcm) && a->a_chunks) {
        ch = (struct avi_chunk *)kalloc(a->a_chunks * sizeof *ch);
        raw = (uint8_t *)kalloc(a->a_bytes ? a->a_bytes : 1);
        if (!ch || !raw) {
            if (ch) kfree(ch);
            if (raw) kfree(raw);
            return MCIERR_OUT_OF_MEMORY;
        }
        avi_index(v->img, a, 0, 0, ch, a->a_chunks);
        for (i = 0; i < a->a_chunks; i++) {
            uint32_t k;

            for (k = 0; k < ch[i].len && have < a->a_bytes; k++)
                raw[have++] = v->img[ch[i].off + k];
        }
        kfree(ch);
    }

    if (adpcm && raw) {
        struct riff_wave w;
        uint32_t n, k;

        for (k = 0; k < sizeof w; k++) ((uint8_t *)&w)[k] = 0;
        w.format = RIFF_MS_ADPCM;
        w.channels = a->a_channels;
        w.rate = a->a_rate;
        w.align = a->a_align;
        w.bits = 4;
        w.spb = rd16(a->a_fmt + 18);
        w.ncoef = rd16(a->a_fmt + 20);
        if (w.ncoef > RIFF_ADPCM_COEFS) w.ncoef = RIFF_ADPCM_COEFS;
        if (22u + 4u * w.ncoef > a->a_fmt_len) w.ncoef = 0;
        for (k = 0; k < w.ncoef; k++) {
            w.coef[k][0] = (int16_t)rd16(a->a_fmt + 22 + 4 * k);
            w.coef[k][1] = (int16_t)rd16(a->a_fmt + 24 + 4 * k);
        }
        w.data_off = 0;
        w.data_len = have;
        n = w.ncoef ? riff_adpcm_samples(&w) : 0;
        buf = (uint8_t *)kalloc((n * 2 > want ? n * 2 : want) + 2);
        if (!buf) { kfree(raw); return MCIERR_OUT_OF_MEMORY; }
        n = n ? riff_adpcm_decode(raw, &w, (int16_t *)buf, n) : 0;
        kfree(raw);
        have = n * 2;
    } else {
        buf = (uint8_t *)kalloc((have > want ? have : want) + 2);
        if (!buf) { if (raw) kfree(raw); return MCIERR_OUT_OF_MEMORY; }
        for (i = 0; i < have; i++) buf[i] = raw[i];
        if (raw) kfree(raw);
    }

    /* Silence after the sound, to the end of the picture. */
    for (i = have; i < want; i++) buf[i] = fmt->bits == 8 ? 0x80 : 0;
    if (want > have) have = want;
    have -= have % fmt->align;
    fmt->data_off = 0;
    fmt->data_len = have;
    *pcm = buf;
    *pcm_len = have;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Opening and closing                                                */
/* ------------------------------------------------------------------ */

static const char *base_name(const char *p)
{
    const char *b = p;

    for (; p && *p; p++)
        if (*p == '\\' || *p == '/' || *p == ':') b = p + 1;
    return b;
}

DWORD mciavi_load(uint8_t *img, uint32_t size, const char *title,
                  DWORD parent, struct mci_video **out,
                  struct riff_wave *fmt, uint8_t **pcm, uint32_t *pcm_len)
{
    struct mci_video *v;
    int err;
    DWORD r;

    v = (struct mci_video *)kalloc(sizeof *v);
    if (!v) return MCIERR_OUT_OF_MEMORY;
    {
        uint32_t i;

        for (i = 0; i < sizeof *v; i++) ((uint8_t *)v)[i] = 0;
    }
    v->img = img;
    v->cur = -1;

    err = avi_parse(img, size, &v->a);
    if (err) {
        kprintf("mciavi: \"%s\" is %s\n", title, avi_error(err));
        kfree(v);
        return MCIERR_INVALID_FILE;
    }
    if (!v->a.width || !v->a.height || v->a.width > 1024
        || v->a.height > 768 || v->a.frames > AVI_MAX_FRAMES) {
        kprintf("mciavi: \"%s\" is %ux%u in %u frames, past what is "
                "played here\n", title, v->a.width, v->a.height,
                v->a.frames);
        kfree(v);
        return MCIERR_INVALID_FILE;
    }
    v->nframes = v->a.frames;
    v->frames = (struct avi_chunk *)kalloc((v->nframes ? v->nframes : 1)
                                           * sizeof *v->frames);
    v->pic = (uint32_t *)kalloc(v->a.width * v->a.height * 4);
    if (is_cinepak(v->a.compression))
        v->cv = (struct cvid *)kalloc(sizeof *v->cv);
    if (is_indeo3(v->a.compression) && iv3_size(v->a.width, v->a.height)) {
        indeo3_tables();
        v->iv = (struct iv3 *)kalloc(sizeof *v->iv);
        v->ivmem = kalloc(iv3_size(v->a.width, v->a.height));
        v->yvu = (uint8_t *)kalloc(v->a.width * v->a.height
                                   + 2 * (v->a.width / 4) * (v->a.height / 4));
    }
    if (is_indeo2(v->a.compression) && rt21_size(v->a.width, v->a.height)) {
        indeo2_tables();
        v->rt = (struct rt21 *)kalloc(sizeof *v->rt);
        v->rtmem = kalloc(rt21_size(v->a.width, v->a.height));
        v->yvu = (uint8_t *)kalloc(v->a.width * v->a.height
                                   + 2 * (v->a.width / 4) * (v->a.height / 4));
    }
    if (!v->frames || !v->pic || (is_cinepak(v->a.compression) && !v->cv)
        || (v->iv && (!v->ivmem || !v->yvu))
        || (v->rt && (!v->rtmem || !v->yvu))) {
        mciavi_free(v);
        return MCIERR_OUT_OF_MEMORY;
    }
    avi_index(img, &v->a, v->frames, v->nframes, 0, 0);
    v->dec.w = v->a.width;
    v->dec.h = v->a.height;
    v->dec.compression = v->a.compression;
    v->dec.bits = v->a.bits;
    v->dec.topdown = v->a.topdown;
    v->dec.palette = v->a.palette;
    v->dec.colours = v->a.colours;
    v->dec.cv = v->cv;
    v->dec.iv = v->iv;
    v->dec.ivmem = v->ivmem;
    v->dec.yvu = v->yvu;
    v->dec.rt = v->rt;
    v->dec.rtmem = v->rtmem;
    v->dec.pic = v->pic;
    if (!vdec_supported(v->a.compression, v->a.bits))
        kprintf("mciavi: \"%s\" is in codec 0x%x at %u bit, which is not "
                "decoded here; its sound plays\n", title, v->a.compression,
                (unsigned)v->a.bits);

    r = make_sound(v, fmt, pcm, pcm_len);
    if (r) {
        v->img = 0;             /* the caller still owns it on failure */
        mciavi_free(v);
        return r;
    }

    v->src.left = v->src.top = 0;
    v->src.right = (int16_t)v->a.width;
    v->src.bottom = (int16_t)v->a.height;
    v->dst = v->src;
    v->bmp = CreateCompatibleBitmap(0, (int)v->a.width, (int)v->a.height);

    /*
     * **THE DEFAULT WINDOW IS MADE AT OPEN AND SHOWN AT PLAY**, its client
     * area the picture's size and its caption the file's name, which is
     * what a program that never says MCI_WINDOW gets - VfW's own Media
     * Player among them.
     */
    {
        RECT r2;

        r2.left = 0; r2.top = 0;
        r2.right = (int16_t)v->a.width; r2.bottom = (int16_t)v->a.height;
        AdjustWindowRect(&r2, WS_OVERLAPPEDWINDOW, FALSE);
        v->own = CreateWindow("AVIWnd", base_name(title),
                              WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                              CW_USEDEFAULT, r2.right - r2.left,
                              r2.bottom - r2.top, (HWND)(WORD)parent, 0, 0, 0);
        if (v->own) bind(v->own, v);
        v->win = v->own;
    }

    {
        /* kprintf has no precision, so a four-character code is copied
           out with its terminator first (12.13's gotcha). */
        char cc[5];
        uint32_t k = v->a.compression;
        int i;

        for (i = 0; i < 4; i++) {
            char ch = (char)(k >> (8 * i));

            cc[i] = (ch >= ' ' && ch < 127) ? ch : '?';
        }
        cc[4] = 0;
        kprintf("mciavi: \"%s\", %ux%u, %u frames of %u us, codec %s %u "
                "bit; sound stream %d in format %u at %u Hz, %u bytes as "
                "PCM\n", title, v->a.width, v->a.height, v->nframes,
                v->a.usec_frame, k ? cc : "none", (unsigned)v->a.bits,
                v->a.astream, (unsigned)v->a.a_format, v->a.a_rate,
                *pcm_len);
    }
    *out = v;
    return 0;
}

void mciavi_free(struct mci_video *v)
{
    if (!v) return;
    unbind(v);
    if (v->own && IsWindow(v->own)) DestroyWindow(v->own);
    if (v->bmp) DeleteObject(v->bmp);
    if (v->frames) kfree(v->frames);
    if (v->pic) kfree(v->pic);
    if (v->cv) kfree(v->cv);
    if (v->iv) kfree(v->iv);
    if (v->ivmem) kfree(v->ivmem);
    if (v->yvu) kfree(v->yvu);
    if (v->rt) kfree(v->rt);
    if (v->rtmem) kfree(v->rtmem);
    if (v->img) kfree(v->img);
    kfree(v);
}

uint32_t mciavi_frames(const struct mci_video *v) { return v ? v->nframes : 0; }
uint32_t mciavi_usec(const struct mci_video *v)
{
    return v && v->a.usec_frame ? v->a.usec_frame : 66666;
}
uint32_t mciavi_width(const struct mci_video *v) { return v ? v->a.width : 0; }
uint32_t mciavi_height(const struct mci_video *v) { return v ? v->a.height : 0; }
uint32_t mciavi_codec(const struct mci_video *v) { return v ? v->a.compression : 0; }

void mciavi_started(struct mci_video *v)
{
    if (!v) return;
    if (v->win == v->own && v->own && !IsWindowVisible(v->own))
        ShowWindow(v->own, SW_SHOW);
}

/* ------------------------------------------------------------------ */
/* MCI_WINDOW, MCI_PUT, MCI_WHERE                                     */
/* ------------------------------------------------------------------ */

HWND mciavi_window(const struct mci_video *v) { return v ? v->win : 0; }

void mciavi_set_window(struct mci_video *v, HWND h)
{
    if (!v) return;
    if (!h) h = v->own;
    if (h == v->win) return;
    v->win = h;
    /* A new window shows the picture at its own size, from its corner. */
    v->dst.left = v->dst.top = 0;
    v->dst.right = (int16_t)v->a.width;
    v->dst.bottom = (int16_t)v->a.height;
    if (h != v->own && v->own && IsWindowVisible(v->own))
        ShowWindow(v->own, SW_HIDE);
    if (h) InvalidateRect(h, NULL, TRUE);
}

void mciavi_window_state(struct mci_video *v, int cmd)
{
    if (v && v->win && IsWindow(v->win)) ShowWindow(v->win, cmd);
}

void mciavi_window_text(struct mci_video *v, const char *text)
{
    if (v && v->own && text) SetWindowText(v->own, text);
}

void mciavi_put(struct mci_video *v, int which, const RECT *r)
{
    if (!v || !r) return;
    if (which == MCIAVI_SOURCE) v->src = *r;
    else if (which == MCIAVI_DESTINATION) v->dst = *r;
    else if (which == MCIAVI_WINDOW && v->win) {
        RECT f = *r;

        AdjustWindowRect(&f, WS_OVERLAPPEDWINDOW, FALSE);
        MoveWindow(v->win, r->left, r->top, f.right - f.left,
                   f.bottom - f.top, TRUE);
        return;
    }
    if (v->win) InvalidateRect(v->win, NULL, TRUE);
}

void mciavi_where(const struct mci_video *v, int which, RECT *r)
{
    if (!v || !r) return;
    if (which == MCIAVI_SOURCE) { *r = v->src; return; }
    if (which == MCIAVI_DESTINATION) { *r = v->dst; return; }
    r->left = r->top = 0;
    r->right = (int16_t)v->a.width;
    r->bottom = (int16_t)v->a.height;
    if (v->win) {
        RECT c;

        GetWindowRect(v->win, &c);
        r->left = c.left;
        r->top = c.top;
        r->right = (int16_t)(c.right - c.left);
        r->bottom = (int16_t)(c.bottom - c.top);
    }
}

/* ------------------------------------------------------------------ */
/* The check                                                          */
/*                                                                    */
/* Cinepak written by hand: a 4x4 key frame of one V1 block, then one  */
/* of one V4 block, each pixel's colour worked out on paper from the   */
/* entry it comes from. The host compares whole films with ffmpeg      */
/* (tools/avicheck.sh); this asks the kernel's own build the two       */
/* block kinds and Cinepak's colour rule.                              */
/* ------------------------------------------------------------------ */

static uint32_t paper(int y, int u, int v)
{
    /* R = Y + 2V, G = Y - U/2 - V, B = Y + 2U, as cvid.c's header says. */
    int r = y + 2 * v, g = y - u / 2 - v, b = y + 2 * u;

    r = r < 0 ? 0 : r > 255 ? 255 : r;
    g = g < 0 ? 0 : g > 255 ? 255 : g;
    b = b < 0 ? 0 : b > 255 ? 255 : b;
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

void mciavi_selftest(void)
{
    /* One strip, a V1 codebook of one entry (Y 10 20 30 40, U 5, V -3)
       and a key frame whose one flag bit says V1, index 0. */
    static const uint8_t v1f[] = {
        0x00, 0x00, 0x00, 0x29, 0x00, 0x04, 0x00, 0x04, 0x00, 0x01,
        0x10, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04,
        0x00, 0x04,
        0x22, 0x00, 0x00, 0x0A, 10, 20, 30, 40, 5, 0xFD,
        0x30, 0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    /* And a V4 frame over it: four entries, the flag bit set. */
    static const uint8_t v4f[] = {
        0x00, 0x00, 0x00, 0x3E, 0x00, 0x04, 0x00, 0x04, 0x00, 0x01,
        0x10, 0x00, 0x00, 0x34, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04,
        0x00, 0x04,
        0x20, 0x00, 0x00, 0x1C,
        100, 101, 102, 103, 0, 0,
        50, 60, 70, 80, 0xF6, 20,
        200, 210, 220, 230, 30, 0xE2,
        5, 6, 7, 8, 0x80, 0x7F,
        0x30, 0x00, 0x00, 0x0C, 0x80, 0x00, 0x00, 0x00, 0, 1, 2, 3,
    };
    struct cvid *c = (struct cvid *)kalloc(sizeof *c);
    uint32_t pic[16];
    int score = 0, i;

    if (!c) { kprintf("mciavi: selftest has no memory\n"); return; }
    cvid_init(c, 4, 4);
    for (i = 0; i < 16; i++) pic[i] = 0xDEAD;

    if (cvid_decode(c, v1f, sizeof v1f, pic) == 0) score |= 1;
    /* Each luminance a 2x2 square, under one colour. */
    if (pic[0] == paper(10, 5, -3) && pic[5] == paper(10, 5, -3)) score |= 2;
    if (pic[2] == paper(20, 5, -3) && pic[11] == paper(40, 5, -3)
        && pic[8] == paper(30, 5, -3)) score |= 4;

    if (cvid_decode(c, v4f, sizeof v4f, pic) == 0) score |= 8;
    /* Four entries, a 2x2 square each, each its own colour. */
    if (pic[0] == paper(100, 0, 0) && pic[1] == paper(101, 0, 0)
        && pic[5] == paper(103, 0, 0)) score |= 16;
    if (pic[2] == paper(50, -10, 20) && pic[7] == paper(80, -10, 20))
        score |= 32;
    if (pic[8] == paper(200, 30, -30) && pic[15] == paper(8, -128, 127))
        score |= 64;
    /* And the clamp: R is 8 + 254, past 255; G is 8 + 64 - 127 and
       B is 8 - 256, both below nought. */
    if (pic[15] == 0x00FF0000u) score |= 128;

    kfree(c);
    kprintf("mciavi: Cinepak selftest %s, %d of 255\n",
            score == 255 ? "OK" : "WRONG", score);
}
