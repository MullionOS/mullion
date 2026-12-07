/*
 * splash.c - the boot splash.
 *
 * What is on the screen from the moment the kernel has a framebuffer
 * until the shell's message loop: Mullion's emblem and wordmark on white,
 * and a groove that fills as the boot goes - in the spirit of the logo
 * screen 3.1 showed while it loaded, and in its sixteen colours. The
 * artwork is tools/mksplash.py's, generated into splash_data.c.
 *
 * Underneath it the boot is unchanged: the self-checks and every boot
 * module still run and draw into the backbuffer, and the panel is HELD
 * (fb_hold) so that none of it shows until splash_done lets go - which
 * presents the backbuffer whole, the way the Ctrl+Alt+Del screen does.
 *
 * The progress is REAL rather than a timer: it moves only when a boot
 * stage completes, so a boot that hangs leaves a bar that has stopped,
 * which is a bug report in a photograph. Not with `log=screen`, where
 * the log is what the screen is for; and a kernel fault paints over it,
 * as it paints over anything.
 */
#include "splash.h"
#include "fb.h"
#include "kalloc.h"
#include "serial.h"

static uint8_t *g_pix;
static int      g_up;
static uint32_t g_done;                 /* permille already drawn */

int splash_up(void) { return g_up; }

static void draw(void)
{
    fb_panel_blit8(g_pix, (int)splash_w, (int)splash_h, splash_pal);
}

void splash_show(void)
{
    uint32_t i, o = 0;

    if (g_up || !fb_ready()) return;
    g_pix = (uint8_t *)kalloc(splash_w * splash_h);
    if (!g_pix) return;
    for (i = 0; i + 1 < splash_rle_len && o < splash_w * splash_h; i += 2) {
        uint32_t n = splash_rle[i];
        while (n-- && o < splash_w * splash_h) g_pix[o++] = splash_rle[i + 1];
    }
    if (o != splash_w * splash_h) {
        kprintf("splash: the artwork decoded to %u of %u pixels, not shown\n",
                o, splash_w * splash_h);
        kfree(g_pix);
        g_pix = 0;
        return;
    }
    g_up = 1;
    g_done = 0;
    fb_hold(1);
    fb_panel_fill(splash_pal[15]);
    draw();
}

void splash_progress(uint32_t permille)
{
    uint32_t x0 = splash_bar[0], y0 = splash_bar[1];
    uint32_t x1 = splash_bar[2], y1 = splash_bar[3];
    uint32_t to, from, x, y;

    if (!g_up) return;
    if (permille > 1000) permille = 1000;
    if (permille <= g_done) return;
    from = x0 + (x1 - x0 + 1) * g_done / 1000;
    to   = x0 + (x1 - x0 + 1) * permille / 1000;
    g_done = permille;
    if (to == from) return;
    for (y = y0; y <= y1; y++)
        for (x = from; x < to; x++) g_pix[y * splash_w + x] = 4;    /* navy */
    draw();
}

void splash_done(void)
{
    if (!g_up) return;
    splash_progress(1000);
    g_up = 0;
    kfree(g_pix);
    g_pix = 0;
    fb_hold(0);                         /* the backbuffer, whole */
}
