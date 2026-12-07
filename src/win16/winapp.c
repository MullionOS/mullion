/*
 * winapp.c - an ordinary Windows 3.x application.
 *
 * NOT a test module. This is the skeleton every book of the era opens
 * with and every real program is a superset of: register a class, make
 * a window, run a message loop, paint in response to WM_PAINT, end on
 * WM_DESTROY. Petzold's first chapter, more or less verbatim in shape.
 *
 * WHY IT EXISTS, which is the whole point and is not "another test".
 * Everything Win16 this project has ever loaded was built against a
 * handful of API entries THIS PROJECT CHOSE - thirteen of them, in a
 * spec file whose own header calls them "entry points for the WIN311
 * test module". So the question "what does a real Windows program
 * actually ask for" has never been answered here; it has been guessed
 * from documentation.
 *
 * This is built with `system windows` rather than `format windows`,
 * which drags in Open Watcom's own startup object and C runtime - so
 * the imports in the finished binary are chosen by the compiler, the
 * runtime and the linker rather than by us. That is what makes the
 * count mean something: nobody here decided what it would need.
 *
 * It is not expected to run yet. It is expected to be READ, by nedump
 * and by the kernel's own loader, and to say what is missing.
 */

#include <windows.h>

static const char g_class[] = "Win311Skeleton";

long FAR PASCAL _export WndProc(HWND hwnd, UINT msg, UINT wParam,
                                LONG lParam)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc;
        RECT r;

        hdc = BeginPaint(hwnd, &ps);
        GetClientRect(hwnd, &r);

        /* Two ways of putting text on the screen, because a real
           program uses both and they land in different parts of GDI. */
        TextOut(hdc, 10, 10, "Hello from 1993", 15);
        DrawText(hdc, "and this is DrawText", -1, &r,
                 DT_SINGLELINE | DT_CENTER | DT_VCENTER);

        /* And something that is not text, so the drawing calls appear
           as well as the text ones. */
        Rectangle(hdc, 10, 40, 120, 80);
        MoveTo(hdc, 10, 40);
        LineTo(hdc, 120, 80);

        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_LBUTTONDOWN:
        MessageBox(hwnd, "You clicked the client area.", "Mullion", MB_OK);
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProc(hwnd, msg, wParam, lParam);
}

int PASCAL WinMain(HANDLE hInstance, HANDLE hPrevInstance,
                   LPSTR lpszCmdLine, int nCmdShow)
{
    WNDCLASS wc;
    HWND hwnd;
    MSG msg;

    if (!hPrevInstance) {
        wc.style         = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc   = WndProc;
        wc.cbClsExtra    = 0;
        wc.cbWndExtra    = 0;
        wc.hInstance     = hInstance;
        wc.hIcon         = LoadIcon(NULL, IDI_APPLICATION);
        wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = GetStockObject(WHITE_BRUSH);
        wc.lpszMenuName  = NULL;
        wc.lpszClassName = g_class;

        if (!RegisterClass(&wc)) return 0;
    }

    hwnd = CreateWindow(g_class, "Mullion skeleton",
                        WS_OVERLAPPEDWINDOW,
                        CW_USEDEFAULT, CW_USEDEFAULT,
                        CW_USEDEFAULT, CW_USEDEFAULT,
                        NULL, NULL, hInstance, NULL);
    if (!hwnd) return 0;

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    while (GetMessage(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    return msg.wParam;
}
