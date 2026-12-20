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
    (void)h; (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) g_attached++;
    return TRUE;
}
