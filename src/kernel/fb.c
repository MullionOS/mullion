/*
 * fb.c - linear framebuffer primitives.
 *
 * This is the floor that GDI will eventually stand on. Everything here is
 * unclipped except against the screen itself; real clipping belongs in the
 * DC layer, not down here.
 *
 * 32bpp only for now. If GRUB hands back a different depth we refuse rather
 * than painting garbage, because a wrong-depth framebuffer produces a
 * plausible-looking mess that wastes an afternoon.
 */

#include "fb.h"
#include "kalloc.h"
#include "mem.h"
#include "serial.h"
#include "timer.h"
#include "font.h"

/* The panel, and the logical surface everything above actually draws on. */
static uint8_t *g_phys;
static uint32_t g_phys_pitch, g_phys_w, g_phys_h;
static uint32_t g_scale = 1;

static uint8_t *g_bits;
static uint32_t g_pitch, g_w, g_h;
static int      g_ready;
static uint8_t *g_owned;        /* the backbuffer, when there is one */
static volatile int g_hold;     /* something owns the panel itself */

/* The dirty rectangle, exclusive on the right and bottom. Empty when the
   low bound is above the high one, which is what reset leaves. */
int g_fb_dx0, g_fb_dy0, g_fb_dx1, g_fb_dy1;

static void dirty_reset(void)
{
    g_fb_dx0 = (int)g_w;
    g_fb_dy0 = (int)g_h;
    g_fb_dx1 = 0;
    g_fb_dy1 = 0;
}

/*
 * The largest whole-number factor that still leaves a usable amount of
 * logical screen. 800 by 540 is the floor: below that there is less room
 * than a period machine had, and the point of scaling is to look like one
 * rather than to look like a magnifying glass.
 *
 *   1280x720  -> 1x, which is a period 1280x1024 machine's worth of chrome
 *   1920x1080 -> 2x, logical 960x540
 *   2560x1440 -> 2x, logical 1280x720
 *   3840x2160 -> 3x, logical 1280x720
 *
 * Capped at 3, which bounds the backbuffer and stops an 8K panel asking
 * for something absurd.
 */
static uint32_t pick_scale(uint32_t w, uint32_t h)
{
    uint32_t s, best = 1;

    for (s = 1; s <= 3; s++)
        if (w / s >= 800 && h / s >= 540) best = s;
    return best;
}

int fb_init(uint32_t addr, uint32_t pitch, uint32_t w, uint32_t h, uint8_t bpp)
{
    if (bpp != 32) {
        kprintf("fb: unsupported depth %u bpp at %ux%u pitch %u, refusing to paint\n",
                (uint32_t)bpp, w, h, pitch);
        return -1;
    }
    if (!addr || !w || !h) {
        kprintf("fb: bad geometry addr=0x%08x %ux%u\n", addr, w, h);
        return -1;
    }

    /*
     * **THROUGH THE DIRECT MAP, NOT THE IDENTITY MAP.** The identity map
     * exists only in the kernel's own address space, and the screen log
     * paints from wherever kprintf is called - including inside a
     * system call, with a user process's page tables loaded. Through the
     * identity map that write page-faulted, the fault's own screen dump
     * faulted the same way, and the machine triple-faulted, which is
     * what the live log found on its first run. The direct map is shared
     * by every address space; the framebuffer is below 4GB, so it is in
     * it.
     */
    g_phys       = (uint8_t *)phys_to_virt(addr);
    g_phys_pitch = pitch;
    g_phys_w     = w;
    g_phys_h     = h;
    g_scale      = pick_scale(w, h);

    g_w = w / g_scale;
    g_h = h / g_scale;

    /* A second fb_init - virtio-gpu taking over from the firmware's
       display - gives the first one's backbuffer back. */
    if (g_owned) kfree(g_owned);
    g_owned = NULL;

    /*
     * **A BACKBUFFER AT 1x TOO**, which it did not have until the first
     * real machine. Drawing straight into the panel's memory is free
     * under an emulator and is two different costs on silicon: the
     * framebuffer is uncached there, so every READ of it - a save-under,
     * the pointer's, a drop-down's, a BitBlt from the screen - is an
     * uncached read, and every paint is VISIBLE AS IT HAPPENS. A
     * repaint that fills the desktop and then draws the windows back on
     * top showed on that notebook as the whole screen flashing grey.
     *
     * So everything draws into ordinary memory and `fb_present` copies
     * the finished rectangle out, and when it presents is decided above
     * this file - see msg_present. The direct path is kept as the
     * fallback for a machine with no memory to spare.
     */
    g_pitch = g_w * 4;
    boot_tag(0x000000FF);                       /* blue: asking the heap */
    g_bits  = (uint8_t *)kalloc(g_pitch * g_h);
    boot_tag(0x000000FF);                       /* blue: the heap answered */
    if (g_bits) {
        g_owned = g_bits;
    } else {
        kprintf("fb: no room for a %ux%u backbuffer, drawing to the panel\n",
                g_w, g_h);
        g_scale = 1;
        g_w = w; g_h = h;
        g_bits = g_phys;
        g_pitch = pitch;
    }

    g_ready = 1;
    dirty_reset();
    boot_tag(0x00FF0000);                       /* red: about to log */

    kprintf("fb: panel %ux%u %u bpp at 0x%08x, pitch %u\n",
            w, h, (uint32_t)bpp, addr, pitch);
    if (g_scale == 1)
        kprintf("fb: drawing 1:1, no scaling, %s\n",
                g_owned ? "through a backbuffer" : "straight to the panel");
    else
        kprintf("fb: logical %ux%u, scaled %ux to the panel\n",
                g_w, g_h, g_scale);
    return 0;
}

/*
 * Replicate the dirty rectangle into the panel. Every logical pixel
 * becomes a scale-by-scale block, so the result is exactly the pixels
 * 3.x drew with nothing interpolated.
 */
static uint32_t g_req_w, g_req_h;
static void (*g_flush)(uint32_t, uint32_t, uint32_t, uint32_t);

void fb_request_mode(uint32_t w, uint32_t h)
{
    g_req_w = w;
    g_req_h = h;
}

int fb_requested_mode(uint32_t *w, uint32_t *h)
{
    if (!g_req_w || !g_req_h) return 0;
    *w = g_req_w;
    *h = g_req_h;
    return 1;
}

void fb_set_flush(void (*flush)(uint32_t, uint32_t, uint32_t, uint32_t))
{
    g_flush = flush;
}

/*
 * **A 65K-COLOUR CARD SHOWS 5-6-5, AND SO DOES THIS.** The display is 16
 * bits a pixel as programs see it - see DISPLAY_BITS - and a 1993 card
 * in that mode kept five bits of red, six of green and five of blue,
 * which its DAC turned back into a full-scale level: white stays white
 * and the button face comes out C6C3C6 rather than C0C0C0, as it did on
 * such a card. Done here, on the way to the panel, so drawing and every
 * pixel a program reads back stay exact; a full-screen DOS game holds
 * the panel and draws to it directly, as it drove the VGA itself then.
 * FB_ROUND_565 at 0 is the one line that puts the exact colours back.
 */
#define FB_ROUND_565 1

static inline uint32_t round565(uint32_t v)
{
    return (v & 0x00F8FCF8u)
         | ((v & 0x00E00000u) >> 5)
         | ((v & 0x0000C000u) >> 6)
         | ((v & 0x000000E0u) >> 5);
}

static inline uint64_t round565x2(uint64_t v)
{
    return (v & 0x00F8FCF800F8FCF8ull)
         | ((v & 0x00E0000000E00000ull) >> 5)
         | ((v & 0x0000C0000000C000ull) >> 6)
         | ((v & 0x000000E0000000E0ull) >> 5);
}

/*
 * The build stamp - see fb.h. Its rectangle is logical, a few pixels in
 * from the corner, and it is drawn only where there is a backbuffer:
 * without one the panel IS the drawing surface, and ink put there would
 * be read back by GetPixel and painted over by the next window.
 */
static char g_stamp[80];
static int  g_stamp_n, g_stx0, g_sty0, g_stx1, g_sty1;

static void stamp_place(void)
{
    int w;

    if (!g_stamp_n) return;
    w = font_text_width(g_stamp, g_stamp_n);
    g_stx1 = (int)g_w - 4;
    g_sty1 = (int)g_h - 3;
    g_stx0 = g_stx1 - w;
    g_sty0 = g_sty1 - FONT_HEIGHT;
}

void fb_set_stamp(const char *text)
{
    int n = 0;

    /* The old corner is drawn again from the backbuffer, and the new
       one with the stamp on it, at the next present. */
    if (g_ready && g_stamp_n) {
        fb_mark(g_stx0, g_sty0);
        fb_mark(g_stx1 - 1, g_sty1 - 1);
    }
    if (text)
        while (text[n] && n < (int)sizeof g_stamp - 1) {
            g_stamp[n] = text[n];
            n++;
        }
    g_stamp[n] = 0;
    g_stamp_n = n;
    stamp_place();
    if (g_ready && n) {
        fb_mark(g_stx0, g_sty0);
        fb_mark(g_stx1 - 1, g_sty1 - 1);
    }
}

/* Black ink only, straight onto the panel, each logical pixel a block. */
static void stamp_draw(void)
{
    int i, x = g_stx0, r, c;

    for (i = 0; i < g_stamp_n; i++) {
        int gi = font_glyph_index(g_stamp[i]);

        for (r = 0; r < FONT_HEIGHT; r++) {
            uint8_t b = g_sysfont_bits[gi][r];

            for (c = 0; c < 8; c++)
                if (b & (0x80u >> c))
                    fb_panel_pixel(x + c, g_sty0 + r, 0x000000);
        }
        x += g_sysfont_adv[gi];
    }
}

/*
 * After a copy: if it reached the stamp's corner, the stamp is drawn
 * back over it, and the rectangle a display is told about grows to
 * cover the whole stamp.
 */
static void stamp_over(int *x0, int *y0, int *x1, int *y1)
{
    if (!g_stamp_n || !g_owned) return;
    if (*x1 <= g_stx0 || *x0 >= g_stx1 || *y1 <= g_sty0 || *y0 >= g_sty1)
        return;
    stamp_draw();
    if (g_stx0 < *x0) *x0 = g_stx0;
    if (g_sty0 < *y0) *y0 = g_sty0;
    if (g_stx1 > *x1) *x1 = g_stx1;
    if (g_sty1 > *y1) *y1 = g_sty1;
}

void fb_present(void)
{
    int x0 = g_fb_dx0, y0 = g_fb_dy0, x1 = g_fb_dx1, y1 = g_fb_dy1;
    int x, y;
    uint32_t sx, sy;

    if (!g_ready || g_hold) return;
    if (x1 <= x0 || y1 <= y0) return;           /* nothing changed */

    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int)g_w) x1 = (int)g_w;
    if (y1 > (int)g_h) y1 = (int)g_h;

    /*
     * At 1x with a backbuffer, a row at a time and eight bytes at a
     * store: the panel is uncached on real hardware, so the number of
     * stores is the cost, and nothing here reads it back.
     */
    if (g_scale == 1 && g_bits != g_phys) {
        for (y = y0; y < y1; y++) {
            const uint32_t *src = (const uint32_t *)(g_bits + (uint32_t)y * g_pitch)
                                + x0;
            uint32_t *dst = (uint32_t *)(g_phys + (uint32_t)y * g_phys_pitch)
                          + x0;
            int n = x1 - x0, i = 0;

            /* Pairs only where both ends are eight-byte aligned
               together, which they are whenever the panel's pitch and
               the logical width are even - so always, in practice. */
            if ((((uint64_t)dst ^ (uint64_t)src) & 7) == 0) {
                if (FB_ROUND_565) {
                    if (((uint64_t)dst & 7) && n) { dst[0] = round565(src[0]); i = 1; }
                    for (; i + 1 < n; i += 2)
                        *(uint64_t *)(dst + i) =
                            round565x2(*(const uint64_t *)(src + i));
                } else {
                    if (((uint64_t)dst & 7) && n) { dst[0] = src[0]; i = 1; }
                    for (; i + 1 < n; i += 2)
                        *(uint64_t *)(dst + i) = *(const uint64_t *)(src + i);
                }
            }
            for (; i < n; i++) dst[i] = FB_ROUND_565 ? round565(src[i]) : src[i];
        }
    }

    /*
     * Drawing straight into the panel - the fallback - has nothing to
     * copy, but a display that has to be TOLD still has to be told,
     * which is the one thing the dirty rectangle was never needed for
     * until 14.5.
     */
    if (g_scale == 1) {
        stamp_over(&x0, &y0, &x1, &y1);
        if (g_flush && x1 > x0 && y1 > y0)
            g_flush((uint32_t)x0, (uint32_t)y0, (uint32_t)(x1 - x0),
                    (uint32_t)(y1 - y0));
        dirty_reset();
        return;
    }

    for (y = y0; y < y1; y++) {
        const uint32_t *src = (const uint32_t *)(g_bits + (uint32_t)y * g_pitch);

        for (sy = 0; sy < g_scale; sy++) {
            uint32_t py = (uint32_t)y * g_scale + sy;
            uint32_t *dst = (uint32_t *)(g_phys + py * g_phys_pitch)
                          + (uint32_t)x0 * g_scale;

            for (x = x0; x < x1; x++) {
                uint32_t v = FB_ROUND_565 ? round565(src[x]) : src[x];
                for (sx = 0; sx < g_scale; sx++) *dst++ = v;
            }
        }
    }

    stamp_over(&x0, &y0, &x1, &y1);
    if (g_flush)
        g_flush((uint32_t)x0 * g_scale, (uint32_t)y0 * g_scale,
                (uint32_t)(x1 - x0) * g_scale, (uint32_t)(y1 - y0) * g_scale);
    dirty_reset();
}

/*
 * **THE PANEL ITSELF, FOR SOMETHING THAT IS NOT THE DESKTOP.** The
 * Ctrl+Alt+Del screen is drawn from an interrupt, over whatever the
 * machine was doing - including a program that has stopped pumping
 * messages, which is the case it exists for. So it goes straight onto
 * the panel and leaves the backbuffer alone, nothing is presented over
 * it while it is held, and letting go puts the whole backbuffer back:
 * the screen returns as it was without a single window being asked to
 * repaint. Without a backbuffer there is nothing to put back, which
 * `fb_has_backbuffer` lets the caller ask.
 */
int fb_has_backbuffer(void) { return g_owned != NULL; }

void fb_hold(int on)
{
    g_hold = on;
    if (!on) {
        g_fb_dx0 = 0;
        g_fb_dy0 = 0;
        g_fb_dx1 = (int)g_w;
        g_fb_dy1 = (int)g_h;
        fb_present();
    }
}

void fb_panel_pixel(int x, int y, uint32_t rgb)
{
    uint32_t sx, sy;

    if (!g_ready) return;
    if (x < 0 || y < 0 || (uint32_t)x >= g_w || (uint32_t)y >= g_h) return;
    for (sy = 0; sy < g_scale; sy++) {
        uint32_t *dst = (uint32_t *)(g_phys + ((uint32_t)y * g_scale + sy)
                                     * g_phys_pitch) + (uint32_t)x * g_scale;
        for (sx = 0; sx < g_scale; sx++) dst[sx] = rgb;
    }
}

void fb_panel_fill(uint32_t rgb)
{
    uint32_t x, y;

    if (!g_ready) return;
    for (y = 0; y < g_phys_h; y++) {
        uint32_t *row = (uint32_t *)(g_phys + y * g_phys_pitch);
        for (x = 0; x < g_phys_w; x++) row[x] = rgb;
    }
}

/*
 * An eight-bit picture onto the held panel, scaled by the largest whole
 * factor that fits and centred - a full-screen DOS program's video memory
 * (18.3), linear and `w` bytes a row. Whole factors for the reason
 * "Scaling on modern panels" gives: nothing is interpolated, so nothing
 * blurs.
 */
/* One scaled row, in ordinary memory: four thousand pixels is the
   widest panel anybody has. */
#define FB_ROW_MAX  4096u
static uint32_t g_row[FB_ROW_MAX];
static uint32_t g_blits, g_blit_ms;

void fb_panel_blit8(const uint8_t *pix, int w, int h, const uint32_t *pal)
{
    uint32_t k, ox, oy, x, y, s;
    DWORD t0;

    if (!g_ready || w <= 0 || h <= 0) return;
    k = g_phys_w / (uint32_t)w;
    if (g_phys_h / (uint32_t)h < k) k = g_phys_h / (uint32_t)h;
    if (k < 1) k = 1;
    if ((uint32_t)w * k > FB_ROW_MAX) k = FB_ROW_MAX / (uint32_t)w;
    if (k < 1) return;
    ox = (g_phys_w - (uint32_t)w * k) / 2;
    oy = (g_phys_h - (uint32_t)h * k) / 2;

    /*
     * **THE PANEL IS NEVER READ.** Each scaled row is built in ordinary
     * memory and written out k times, eight bytes at a store. This used
     * to build the first copy on the panel and READ IT BACK for the
     * others, which is free under an emulator and on the first notebook
     * was a third of a second a frame at three times over: the panel is
     * uncached there, both DOS paths present every 20 to 28 ms, and so a
     * DOS game spent its whole life being presented - Wolfenstein 3D's
     * sign-on took a minute, DOOM's card went unfed and its picture was
     * caught between two of its four plane copies.
     */
    t0 = timer_ms();
    for (y = 0; y < (uint32_t)h; y++) {
        const uint8_t *src = pix + y * (uint32_t)w;
        uint32_t n = (uint32_t)w * k;

        for (x = 0; x < (uint32_t)w; x++) {
            uint32_t c = pal[src[x]];
            for (s = 0; s < k; s++) g_row[x * k + s] = c;
        }
        for (s = 0; s < k; s++) {
            uint32_t *dst = (uint32_t *)(g_phys + (oy + y * k + s) * g_phys_pitch)
                          + ox;
            uint32_t i = 0;

            /* An aligned eight-byte store made of two pixels, so the
               row in memory never has to be read unaligned. */
            if (((uint64_t)dst & 7) && n) { dst[0] = g_row[0]; i = 1; }
            for (; i + 1 < n; i += 2)
                *(uint64_t *)(dst + i) = (uint64_t)g_row[i]
                                       | (uint64_t)g_row[i + 1] << 32;
            for (; i < n; i++) dst[i] = g_row[i];
        }
    }
    if (g_flush) g_flush(0, 0, g_phys_w, g_phys_h);

    /* What one costs, measured once: the number the notebook needed
       and the log did not have. */
    if (g_blits < 64) {
        g_blit_ms += timer_ms() - t0;
        if (++g_blits == 64)
            kprintf("fb: a full-screen present at %ux is %u.%02u ms\n", k,
                    g_blit_ms / 64, (g_blit_ms * 100 / 64) % 100);
    }
}

uint32_t fb_phys_width(void)  { return g_phys_w; }
uint32_t fb_phys_height(void) { return g_phys_h; }
uint32_t fb_scale(void)       { return g_scale; }

int      fb_ready(void)  { return g_ready; }
uint32_t fb_width(void)  { return g_w; }
uint32_t fb_height(void) { return g_h; }
uint8_t *fb_bits(void)   { return g_bits; }
uint32_t fb_pitch(void)  { return g_pitch; }

void fb_pixel(int x, int y, uint32_t rgb)
{
    if (!g_ready) return;
    if (x < 0 || y < 0 || (uint32_t)x >= g_w || (uint32_t)y >= g_h) return;
    *(uint32_t *)(g_bits + (uint32_t)y * g_pitch + (uint32_t)x * 4) = rgb;
    fb_mark(x, y);
}

void fb_fill(int x, int y, int w, int h, uint32_t rgb)
{
    int row, col;

    if (!g_ready) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > (int)g_w) w = (int)g_w - x;
    if (y + h > (int)g_h) h = (int)g_h - y;
    if (w <= 0 || h <= 0) return;

    fb_mark(x, y);
    fb_mark(x + w - 1, y + h - 1);

    for (row = 0; row < h; row++) {
        uint32_t *p = (uint32_t *)(g_bits + (uint32_t)(y + row) * g_pitch + (uint32_t)x * 4);
        for (col = 0; col < w; col++) p[col] = rgb;
    }
}

void fb_invert_pixel(int x, int y)
{
    uint32_t *p;

    if (!g_ready) return;
    if (x < 0 || y < 0 || (uint32_t)x >= g_w || (uint32_t)y >= g_h) return;
    p = (uint32_t *)(g_bits + (uint32_t)y * g_pitch + (uint32_t)x * 4);
    *p ^= 0x00FFFFFFu;
}

uint32_t fb_peek(int x, int y)
{
    if (!g_ready) return 0;
    if (x < 0 || y < 0 || (uint32_t)x >= g_w || (uint32_t)y >= g_h) return 0;
    return *(uint32_t *)(g_bits + (uint32_t)y * g_pitch + (uint32_t)x * 4);
}

void fb_hline(int x, int y, int w, uint32_t rgb) { fb_fill(x, y, w, 1, rgb); }
void fb_vline(int x, int y, int h, uint32_t rgb) { fb_fill(x, y, 1, h, rgb); }

void fb_frame(int x, int y, int w, int h, uint32_t rgb)
{
    fb_hline(x, y, w, rgb);
    fb_hline(x, y + h - 1, w, rgb);
    fb_vline(x, y, h, rgb);
    fb_vline(x + w - 1, y, h, rgb);
}

void fb_bevel(int x, int y, int w, int h, int depth)
{
    uint32_t tl = depth > 0 ? C_HILIGHT : C_SHADOW;
    uint32_t br = depth > 0 ? C_SHADOW  : C_HILIGHT;
    int i, n = depth < 0 ? -depth : depth;

    for (i = 0; i < n; i++) {
        fb_hline(x + i, y + i, w - i * 2, tl);
        fb_vline(x + i, y + i, h - i * 2, tl);
        fb_hline(x + i, y + h - 1 - i, w - i * 2, br);
        fb_vline(x + w - 1 - i, y + i, h - i * 2, br);
    }
}
