/*
 * w32dll.c - a Win32 library of our own, Win32s stage 2: imported by
 * W32CRT.EXE statically, so that the loader has a check that needs nobody's
 * install media - apidll.dll's reason, one bitness along.
 *
 * Its default base is Watcom's 0x10000000, which is outside the region a
 * Win32s program gets here, so it is always moved and its relocations are
 * always applied. Attached says how many times DllMain was told
 * DLL_PROCESS_ATTACH, which must be once.
 */
#include <windows.h>

static int g_attached;
static int g_twelve = 12;       /* a static the relocations must reach */
static HINSTANCE g_self;

static LRESULT CALLBACK DllProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    return DefWindowProcA(h, m, w, l);
}

/* A class registered as this library, under the caller's name: what a
   Photoshop plug-in does each time it runs. W32PLUG.EXE's bits 16 and
   17 - a class of the program's own may share the name, and the
   library's goes when the library is freed. */
__declspec(dllexport) int __stdcall RegClass(const char *name)
{
    WNDCLASSA wc;

    wc.style = 0;
    wc.lpfnWndProc = DllProc;
    wc.cbClsExtra = 0;
    wc.cbWndExtra = 0;
    wc.hInstance = g_self;
    wc.hIcon = 0;
    wc.hCursor = 0;
    wc.hbrBackground = 0;
    wc.lpszMenuName = 0;
    wc.lpszClassName = name;
    return RegisterClassA(&wc) != 0;
}

__declspec(dllexport) int __stdcall Add3(int a, int b, int c)
{
    return a + b + c + g_twelve - 12;
}

__declspec(dllexport) int __stdcall Attached(void)
{
    return g_attached;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) { g_attached++; g_self = h; }
    return TRUE;
}
