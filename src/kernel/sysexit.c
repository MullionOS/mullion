/*
 * sysexit.c - ending the session: Exit Windows, and Ctrl+Alt+Del.
 *
 * **THE FIRST REAL MACHINE HAD NO WAY OFF.** Exit Windows had been greyed
 * since 9.6 on the grounds that there was nothing to exit TO - true, and
 * the consequence was a system that could only be left by the power
 * button, taking the last second of the boot log with it.
 *
 * What there is to exit to is the machine being off, which is what
 * every machine since 1996 does when asked, and what this file does.
 * 3.11 went back to the DOS prompt it was started from; there is no
 * DOS here, so the difference is stated rather than dressed up, and the
 * screen goes black the way it did when Windows handed the display back.
 *
 * The session ends the way 3.x ended it: every top-level window is ASKED
 * with WM_QUERYENDSESSION and any one of them may refuse, then all of
 * them are TOLD with WM_ENDSESSION, and only then does anything stop.
 * A program with unsaved work is what the question is for.
 *
 * **RESTART IS CTRL+ALT+DEL, TWICE**, which is what 3.1 in enhanced mode
 * offered: the first press puts up a screen saying what a second will
 * do, and any other key goes back. It is drawn from the keyboard
 * interrupt, straight onto the panel, because the case it exists for is
 * a program that has stopped answering - which is a program that will
 * never pump the message that would draw it. WIN386.EXE's own text for
 * that screen was read; the wording here is this project's own and
 * shorter, and the layout - a blue screen and a reversed title - is from
 * what that screen looked like rather than from a capture of it.
 */

#include "sysexit.h"
#include "acpi.h"
#include "bootlog.h"
#include "registry.h"
#include "profile.h"
#include "dosrm.h"
#include "dpmi.h"
#include "fb.h"
#include "font.h"
#include "serial.h"
#include "user.h"
#include "vk.h"
#include "window.h"

/* ------------------------------------------------------------------ */
/* Off, or round again                                                 */

static void sys_end(int restart)
{
    kprintf("sys: the session has ended, %s\n",
            restart ? "restarting" : "switching off");

    /* Black, the way the screen went when Windows handed it back. */
    fb_hold(1);
    fb_panel_fill(0);

    /* What is not already on a disk: the registry, then the log. */
    reg_flush();
    profile_flush();
    bootlog_flush();

    if (restart) acpi_reset();

    acpi_poweroff();

    /* Still here: the firmware ignored the request, or there was none to
       make. The log says which, and the machine stops where it is. */
    kprintf("sys: the machine did not switch off; it is halted, and the "
            "power button is safe to use\n");
    bootlog_flush();
    for (;;) __asm__ volatile ("cli; hlt");
}

BOOL ExitWindows(LONG code, WORD reserved)
{
    HWND order[MAX_WINDOWS];
    int n = win_paint_order(order, MAX_WINDOWS), i;

    (void)reserved;
    kprintf("sys: ExitWindows(0x%x)\n", code);

    /* Asked first, all of them, before any is told: one refusal leaves
       every program exactly as it was. */
    for (i = n - 1; i >= 0; i--) {
        struct window *w = win_get(order[i]);

        if (!w || (w->style & WS_CHILD)) continue;
        if (!SendMessage(order[i], WM_QUERYENDSESSION, 0, 0)) {
            kprintf("sys: window %u would not let the session end\n",
                    (uint32_t)order[i]);
            return FALSE;
        }
    }

    for (i = n - 1; i >= 0; i--) {
        struct window *w = win_get(order[i]);

        if (w && !(w->style & WS_CHILD))
            SendMessage(order[i], WM_ENDSESSION, TRUE, 0);
    }

    sys_end(code == EW_RESTARTWINDOWS || code == EW_REBOOTSYSTEM);
    return FALSE;                       /* not reached */
}

/* ------------------------------------------------------------------ */
/* Ctrl+Alt+Del                                                        */

#define CAD_COLS   80
#define CAD_ROWS   25
#define CAD_CW     8
#define CAD_CH     16

#define CAD_BLUE   0x0000AAu
#define CAD_GREY   0xAAAAAAu
#define CAD_WHITE  0xFFFFFFu

static volatile int g_cad_up, g_cad_repaint;

static void cad_text(int col, int row, const char *s, uint32_t fg, uint32_t bg)
{
    int ox = ((int)fb_width()  - CAD_COLS * CAD_CW) / 2;
    int oy = ((int)fb_height() - CAD_ROWS * CAD_CH) / 2;
    int i, r, c;

    if (ox < 0) ox = 0;
    if (oy < 0) oy = 0;

    for (i = 0; s[i]; i++) {
        int gi = font_glyph_index(s[i]);
        int x = ox + (col + i) * CAD_CW, y = oy + row * CAD_CH;

        for (r = 0; r < CAD_CH; r++) {
            int gr = r - 1;
            uint8_t b = (gr >= 0 && gr < FONT_HEIGHT)
                      ? g_sysfont_bits[gi][gr] : 0;
            for (c = 0; c < CAD_CW; c++)
                fb_panel_pixel(x + c, y + r, (b & (0x80u >> c)) ? fg : bg);
        }
    }
}

static void cad_show(void)
{
    static const char *const body[] = {
        "CTRL+ALT+DEL is for an application that has stopped responding,",
        "and this system cannot close one from here. To quit an",
        "application, use its own Exit command, or choose Close from its",
        "Control menu.",
        "",
        "*  Press any key to go back to Mullion.",
        "",
        "*  Press CTRL+ALT+DEL again to restart your computer. Anything",
        "   not yet saved in any application will be lost.",
        0
    };
    /*
     * **AN INTERPRETED DOS PROGRAM CAN BE ENDED FROM HERE**, which is what
     * 3.1's enhanced mode offered for one: its instructions are run by a
     * loop in this kernel, so ending it is a flag that loop reads before
     * the next one. A game with no way out, or one that has hung, is the
     * case. See dosrm.c.
     */
    static const char *const dos[] = {
        "This MS-DOS program has the whole screen and the keyboard.",
        "",
        "*  Press ENTER to end it. Anything it has not saved will be lost.",
        "",
        "*  Press any other key to return to it.",
        "",
        "*  Press CTRL+ALT+DEL again to restart your computer. Anything",
        "   not yet saved in any application will be lost.",
        0
    };
    const char *const *text = dosrm_endable() || dpmi_endable() ? dos : body;
    int i;

    kprintf("sys: Ctrl+Alt+Del - one more restarts the computer\n");
    g_cad_up = 1;
    fb_hold(1);
    fb_panel_fill(CAD_BLUE);
    cad_text((CAD_COLS - 9) / 2, 4, " Mullion ", CAD_BLUE, CAD_GREY);
    for (i = 0; text[i]; i++)
        cad_text(6, 7 + i, text[i], CAD_WHITE, CAD_BLUE);
}

static void cad_hide(void)
{
    g_cad_up = 0;
    /* A DOS program that has the screen paints it again itself. */
    if (dosrm_full_screen() || dpmi_endable()) {
        dosrm_repaint();
        dpmi_repaint();
        kprintf("sys: back to the MS-DOS program\n");
        return;
    }
    /* Letting go puts the backbuffer back whole. With no backbuffer the
       panel WAS the drawing surface, so the desktop has to be repainted -
       which waits for a message loop, and is marked from here. */
    fb_hold(0);
    if (!fb_has_backbuffer()) g_cad_repaint = 1;
    kprintf("sys: back to Mullion\n");
}

int sys_cad_showing(void) { return g_cad_up; }

void sys_poll(void)
{
    if (!g_cad_repaint) return;
    g_cad_repaint = 0;
    InvalidateRect(0, NULL, TRUE);
}

int sys_cad_key(uint8_t vk, int up, int ctrl_alt)
{
    int modifier = vk == VK_CONTROL || vk == VK_MENU || vk == VK_SHIFT;

    if (!g_cad_up) {
        if (up || vk != VK_DELETE || !ctrl_alt) return 0;
        cad_show();
        return 1;
    }

    /* While the screen is up the modifiers still reach the queue, so no
       program is left believing Ctrl is held down for ever. */
    if (modifier) return 0;
    if (up) return 1;

    if (vk == VK_DELETE && ctrl_alt) {
        kprintf("sys: Ctrl+Alt+Del again, restarting\n");
        acpi_reset();
    }
    if (vk == VK_RETURN && (dpmi_endable() || dosrm_endable())) {
        /* the program's exit hands the screen back - an extender's
           program first, which is the child when the interpreter ran it */
        kprintf("sys: ending the MS-DOS program\n");
        g_cad_up = 0;
        if (dpmi_endable()) dpmi_end();
        else dosrm_end();
        return 1;
    }
    cad_hide();
    return 1;
}
