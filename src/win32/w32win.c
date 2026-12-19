/*
 * w32win.c - a Win32 window program, Win32s stage 3: a class with a
 * 32-bit window procedure, a window, painting and a message loop, over
 * the Win16 USER and GDI through USER32 and GDI32's translation. Open
 * Watcom's own runtime underneath, as W32CRT.EXE has.
 *
 * It answers through WinMain's return:
 *
 *   bit 0   WM_CREATE's CREATESTRUCT arrived in its 32-bit shape - the
 *           lpCreateParams it was given, the class name as a string the
 *           program can read, and the width it asked for
 *   bit 1   WM_SIZE told it a client width
 *   bit 2   WM_PAINT: BeginPaint gave a DC and TextOutA drew with it
 *   bit 3   a WM_COMMAND it sent itself came back with the id in the low
 *           word of wParam, the code in the high and the window in
 *           lParam - Win32's packing, through Win16's and back
 *   bit 4   SetWindowTextA and GetWindowTextA agree, which is WM_SETTEXT
 *           and WM_GETTEXT through DefWindowProcA
 *   bit 5   GetClientRect, a RECT of doublewords
 *   bit 6   the message loop ended on the quit the boot posted, with its
 *           code in wParam
 *   bit 7   GetWindowLongA(GWL_WNDPROC) is the procedure's own address
 *
 * And an MDI workspace, as Photoshop 3 has one - bits 8 to 13:
 *
 *   bit 8   WM_MDICREATE reached the client through a 32-bit procedure
 *           that subclassed it and passed it on with CallWindowProcA,
 *           and a child came back
 *   bit 9   the child's WM_CREATE carried the program's own
 *           MDICREATESTRUCTA in lpCreateParams, its lParam intact
 *   bit 10  a second child was told WM_MDIACTIVATE in Win32's packing:
 *           itself, gaining the activation, in lParam and the first,
 *           losing it, in wParam - two windows, because with none
 *           losing it 3.1's packing reads the same
 *   bit 11  WM_MDIGETACTIVE named the child and said "not maximised"
 *           through the BOOL lParam points at
 *   bit 12  and "maximised" once WM_MDIMAXIMIZE had made it so
 *   bit 13  the CLIENTCREATESTRUCT reached the client: its Window menu
 *           gained a line for the child
 */
#include <windows.h>
#include <string.h>

static unsigned g_bits;
static WNDPROC g_client_proc;
static MDICREATESTRUCTA g_mcs;
static int g_saw_create;
static HWND g_kid1;

LRESULT CALLBACK KidProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_CREATE: {
        CREATESTRUCT *cs = (CREATESTRUCT *)l;
        MDICREATESTRUCTA *mc = cs ? (MDICREATESTRUCTA *)cs->lpCreateParams : 0;
        if (mc == &g_mcs && mc->lParam == 0x5678) g_bits |= 0x200;
        break;
    }
    case WM_MDIACTIVATE:
        if ((HWND)l == h && g_kid1 && (HWND)w == g_kid1) g_bits |= 0x400;
        break;
    }
    return DefMDIChildProcA(h, m, w, l);
}

LRESULT CALLBACK ClientSub(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_MDICREATE) g_saw_create = 1;
    return CallWindowProcA(g_client_proc, h, m, w, l);
}

static void mdi_check(HINSTANCE inst, HWND frame)
{
    WNDCLASSA wc;
    CLIENTCREATESTRUCT cc;
    HMENU win = CreatePopupMenu();
    HWND client, kid;
    BOOL maxed = 2;

    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = KidProc;
    wc.hInstance = inst;
    wc.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
    wc.lpszClassName = "W32Kid";
    if (!RegisterClassA(&wc)) return;

    cc.hWindowMenu = win;
    cc.idFirstChild = 100;
    client = CreateWindowExA(0, "MDICLIENT", NULL, WS_CHILD | WS_VISIBLE,
                             0, 0, 200, 150, frame, NULL, inst, &cc);
    if (!client) return;
    g_client_proc = (WNDPROC)SetWindowLongA(client, GWL_WNDPROC, (LONG)ClientSub);

    g_mcs.szClass = "W32Kid";
    g_mcs.szTitle = "Kid";
    g_mcs.hOwner = inst;
    g_mcs.x = g_mcs.y = g_mcs.cx = g_mcs.cy = CW_USEDEFAULT;
    g_mcs.style = 0;
    g_mcs.lParam = 0x5678;
    kid = (HWND)SendMessageA(client, WM_MDICREATE, 0, (LPARAM)&g_mcs);
    if (kid && g_saw_create) g_bits |= 0x100;
    if (!kid) return;

    if ((HWND)SendMessageA(client, WM_MDIGETACTIVE, 0, (LPARAM)&maxed) == kid
        && maxed == FALSE)
        g_bits |= 0x800;
    g_kid1 = kid;
    g_mcs.szTitle = "Kid 2";
    kid = (HWND)SendMessageA(client, WM_MDICREATE, 0, (LPARAM)&g_mcs);
    if (!kid) return;
    SendMessageA(client, WM_MDIMAXIMIZE, (WPARAM)kid, 0);
    maxed = 2;
    if ((HWND)SendMessageA(client, WM_MDIGETACTIVE, 0, (LPARAM)&maxed) == kid
        && maxed == TRUE)
        g_bits |= 0x1000;
    if (GetMenuItemCount(win) >= 1) g_bits |= 0x2000;
    SendMessageA(client, WM_MDIDESTROY, (WPARAM)kid, 0);
    SendMessageA(client, WM_MDIDESTROY, (WPARAM)g_kid1, 0);
}

LRESULT CALLBACK WinProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_CREATE: {
        CREATESTRUCT *cs = (CREATESTRUCT *)l;
        if (cs && cs->lpCreateParams == (LPVOID)0x1234
            && cs->lpszClass && !strcmp(cs->lpszClass, "W32Win") && cs->cx == 300)
            g_bits |= 0x1;
        return 0;
    }
    case WM_SIZE:
        if (LOWORD(l) > 0) g_bits |= 0x2;
        break;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (dc && TextOutA(dc, 4, 4, "Win32", 5)) g_bits |= 0x4;
        EndPaint(h, &ps);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(w) == 77 && HIWORD(w) == 5 && (HWND)l == h) g_bits |= 0x8;
        return 0;
    }
    return DefWindowProcA(h, m, w, l);
}

int PASCAL WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    WNDCLASSA wc;
    HWND h;
    MSG msg;
    RECT r;
    char buf[40];

    (void)prev; (void)cmd; (void)show;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = WinProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
    wc.lpszClassName = "W32Win";
    if (!RegisterClassA(&wc)) return 0;

    h = CreateWindowExA(0, "W32Win", "Hello, Win32", WS_OVERLAPPEDWINDOW,
                        40, 40, 300, 200, NULL, NULL, inst, (LPVOID)0x1234);
    if (!h) return (int)g_bits;
    ShowWindow(h, SW_SHOWNORMAL);
    UpdateWindow(h);

    SendMessageA(h, WM_COMMAND, MAKEWPARAM(77, 5), (LPARAM)h);

    SetWindowTextA(h, "Renamed");
    buf[0] = 0;
    GetWindowTextA(h, buf, sizeof(buf));
    if (!strcmp(buf, "Renamed")) g_bits |= 0x10;

    if (GetClientRect(h, &r) && r.right > 0 && r.bottom > 0) g_bits |= 0x20;
    if ((WNDPROC)GetWindowLongA(h, GWL_WNDPROC) == WinProc) g_bits |= 0x80;
    mdi_check(inst, h);

    while (GetMessageA(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    if (msg.wParam == 0x5A) g_bits |= 0x40;
    DestroyWindow(h);
    return (int)g_bits;
}
