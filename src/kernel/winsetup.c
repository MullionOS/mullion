/*
 * winsetup.c - Windows Setup, Main's sixth item.
 *
 * Native, for File Manager's reason: it is the shell's, and what it shows
 * is this machine rather than anything a program could tell it.
 *
 * **ITS SHAPE IS WINSETUP.EXE's OWN**, read out of the binary: the main
 * window is a DIALOG of its own class, 220 by 46 dialog units, holding
 * four labels - Display, Keyboard, Mouse, Network - beside four values
 * the program filled in at run time, and MENU 268, an Options popup and
 * a Help popup. Caption string 305 is "Windows Setup".
 *
 * **THE VALUES ARE THIS MACHINE.** The display is the 65K-colour mode
 * programs are told about - see DISPLAY_BITS - named the way 3.1's own
 * SETUP.INF named its Super VGA entries, at the resolution the boot
 * chose; 3.11 shipped no 65K driver of its own, so the cards that had
 * one named it themselves. The keyboard and mouse are SETUP.INF's own
 * strings for the 101-key keyboard and the PS/2 mouse, which is what
 * this kernel drives whatever the wire.
 *
 * **AND THE NETWORK IS THE ONE THIS MACHINE HAS**, which said "No Network
 * Installed" until a Wi-Fi card joined a network beside it. 3.1's
 * SETUP.INF named a network by its software and its version - "Microsoft
 * Windows Network (version 3.11)" - and this one is TCP/IP of our own
 * over whichever card the network layer took, so that is what it says.
 *
 * Every Options item but Exit is greyed, because each changes something
 * this system settles at boot or does not have: the display mode is
 * chosen in the boot menu and setting up applications writes groups this
 * shell already offers File - New for. The exception is Change Network
 * Settings when the card is a wireless one, which opens Wireless
 * Networks - the program that does change them.
 */

#include "icon.h"
#include "user.h"
#include "gdi.h"
#include "dialog.h"
#include "window.h"
#include "fb.h"
#include "serial.h"
#include "net.h"
#include "winexec.h"

#define IDM_SETTINGS    111     /* WINSETUP.EXE's own ids, MENU 268 */
#define IDM_NETWORK     119
#define IDM_APPS        113
#define IDM_COMPONENTS  118
#define IDM_EXIT        101
#define IDM_CONTENTS    114
#define IDM_SEARCH      33
#define IDM_HOWTO       115
#define IDM_ABOUT       103

static HWND g_setup;
static int  g_width;      /* the value column, in pixels */

/* The Wi-Fi drivers name their interface after themselves - iwn0, iwm0 -
   and every other device here is wired. */
static int net_is_wireless(const struct net_dev *d)
{
    return d && d->name && d->name[0] == 'i' && d->name[1] == 'w';
}

static const char *network_text(void)
{
    const struct net_dev *d = net_device();

    if (!d) return "No Network Installed";
    return net_is_wireless(d) ? "TCP/IP over Wireless"
                              : "TCP/IP over Ethernet";
}

static int du_x(int v) { return v * (int)LOWORD(GetDialogBaseUnits()) / 4; }
static int du_y(int v) { return v * (int)HIWORD(GetDialogBaseUnits()) / 8; }

static LRESULT setup_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_COMMAND:
        switch (wp) {
        case IDM_EXIT:
            DestroyWindow(h);
            return 0;
        case IDM_NETWORK:
            kprintf("setup: Change Network Settings opens Wireless "
                    "Networks\n");
            WinExec("wwifi.exe", SW_SHOWNORMAL);
            return 0;
        case IDM_ABOUT:
            MessageBox(h, "Mullion Setup\n\nThe display, keyboard, mouse "
                       "and network this machine is running with.",
                       "About Setup", MB_OK);
            return 0;
        }
        break;
    case WM_DESTROY:
        g_setup = 0;
        break;
    }
    return DefWindowProc(h, msg, wp, lp);
}

void winsetup_init(void)
{
    WNDCLASS wc;

    wc.style         = 0;
    wc.lpfnWndProc   = setup_proc;
    wc.cbClsExtra    = 0;
    wc.cbWndExtra    = 0;
    wc.hInstance     = 0;
    wc.hIcon         = IDI_APP;
    wc.hCursor       = 0;
    /* A dialog is white in 3.x - see "Looking like 1993, not 1995". */
    wc.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
    wc.lpszMenuName  = NULL;
    wc.lpszClassName = "WinSetup";
    RegisterClass(&wc);
}

static void num(char *out, int *n, unsigned v)
{
    char t[12];
    int k = 0;

    do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (k) out[(*n)++] = t[--k];
}

static void label(HWND parent, int x, int y, int w, const char *text,
                  DWORD style)
{
    int px = (style & SS_NOPREFIX) && g_width ? g_width : du_x(w);

    CreateWindow("STATIC", text, WS_CHILD | WS_VISIBLE | style,
                 du_x(x), du_y(y), px, du_y(8), parent, 0, 0, NULL);
}

void winsetup_open(void)
{
    HMENU bar, opt, help;
    RECT wr, cr;
    char disp[64];
    const char *a = "Super VGA (", *b = ", 65K colors)";
    int n = 0, i;

    if (g_setup) {
        SetActiveWindow(g_setup);
        return;
    }

    bar  = CreateMenu();
    opt  = CreatePopupMenu();
    help = CreatePopupMenu();
    AppendMenu(opt, MF_GRAYED, IDM_SETTINGS, "&Change System Settings...");
    AppendMenu(opt, net_is_wireless(net_device()) ? 0 : MF_GRAYED,
               IDM_NETWORK, "Change &Network Settings...");
    AppendMenu(opt, MF_SEPARATOR, 0, NULL);
    AppendMenu(opt, MF_GRAYED, IDM_APPS, "&Set Up Applications...");
    AppendMenu(opt, MF_GRAYED, IDM_COMPONENTS,
               "&Add/Remove Mullion Components...");
    AppendMenu(opt, MF_SEPARATOR, 0, NULL);
    AppendMenu(opt, 0, IDM_EXIT, "E&xit");
    AppendMenu(help, MF_GRAYED, IDM_CONTENTS, "&Contents");
    AppendMenu(help, MF_GRAYED, IDM_SEARCH, "&Search for Help On...");
    AppendMenu(help, MF_GRAYED, IDM_HOWTO, "&How to Use Help");
    AppendMenu(help, MF_SEPARATOR, 0, NULL);
    AppendMenu(help, 0, IDM_ABOUT, "&About Setup...");
    AppendMenu(bar, MF_POPUP, (UINT)opt, "&Options");
    AppendMenu(bar, MF_POPUP, (UINT)help, "&Help");

    g_setup = CreateWindow("WinSetup", "Mullion Setup",
                           WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                           du_x(3) + 40, du_y(15) + 40,
                           du_x(220) + 8, du_y(46) + 60, 0, bar, 0, NULL);
    if (!g_setup) return;

    /*
     * The client the template's 220 by 46 - or wider, when the longest
     * line will not fit: dialog units follow our font, which is narrower
     * than the system font a 1993 template was laid out against, and a
     * value cut off mid-word says less than a window a little wider.
     */
    {
        HDC dc = GetDC(0);
        const char *kb = "Enhanced 101 or 102 key keyboard, any layout";
        int i, cw = du_x(220), need;

        for (i = 0; kb[i]; i++) {}
        need = du_x(65) + (int)LOWORD(GetTextExtent(dc, kb, i)) + du_x(6);
        ReleaseDC(0, dc);
        if (need > cw) cw = need;
        g_width = cw - du_x(65) - du_x(4);

        GetWindowRect(g_setup, &wr);
        GetClientRect(g_setup, &cr);
        MoveWindow(g_setup, wr.left, wr.top,
                   (wr.right - wr.left) + cw - cr.right,
                   (wr.bottom - wr.top) + du_y(46) - cr.bottom, TRUE);
    }

    for (i = 0; a[i]; i++) disp[n++] = a[i];
    num(disp, &n, fb_width());
    disp[n++] = 'x';
    num(disp, &n, fb_height());
    for (i = 0; b[i]; i++) disp[n++] = b[i];
    disp[n] = 0;

    label(g_setup, 10, 4,  50, "Display:", 0);
    label(g_setup, 65, 4, 150, disp, SS_NOPREFIX);
    label(g_setup, 10, 14, 50, "Keyboard:", 0);
    label(g_setup, 65, 14, 150,
          "Enhanced 101 or 102 key keyboard, any layout", SS_NOPREFIX);
    label(g_setup, 10, 24, 50, "Mouse:", 0);
    label(g_setup, 65, 24, 150, "Microsoft, or IBM PS/2", SS_NOPREFIX);
    label(g_setup, 10, 34, 50, "Network:", 0);
    label(g_setup, 65, 34, 150, network_text(), SS_NOPREFIX);

    ShowWindow(g_setup, SW_SHOWNORMAL);
    SetActiveWindow(g_setup);
    kprintf("setup: Mullion Setup opened, display %s, network %s\n", disp,
            network_text());
}
