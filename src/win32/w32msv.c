/*
 * w32msv.c - the C runtimes Win32s programs shipped with, Win32s stage 2.
 *
 * Photoshop 3's disc carries MSVCRT10.DLL and CRTDLL.DLL, Microsoft's,
 * which no public image here may contain. A builder who holds the disc
 * puts them in build/ and they reach the ISO the way build/calc.exe does;
 * this program then loads each, which runs its DllMain - the runtime's
 * whole startup over this kernel's KERNEL32 - and calls its sprintf.
 *
 *   bit 0   MSVCRT10.DLL loaded and its DllMain agreed
 *   bit 1   its sprintf formatted "%d-%s-%.2f"
 *   bit 2   CRTDLL.DLL loaded
 *   bit 3   its sprintf too
 *
 * With neither there it answers nought, which is what the kernel expects
 * of a machine without them.
 */
#include <windows.h>
#include <string.h>

typedef int (__cdecl *SPRINTF)(char *, const char *, ...);

static unsigned try_one(const char *dll)
{
    HMODULE h = LoadLibraryA(dll);
    SPRINTF f;
    char buf[40];

    if (!h) return 0;
    f = (SPRINTF)GetProcAddress(h, "sprintf");
    if (!f) return 1;
    buf[0] = 0;
    f(buf, "%d-%s-%.2f", 7, "ok", 1.25);
    return strcmp(buf, "7-ok-1.25") ? 1 : 3;
}

int PASCAL WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    (void)inst; (void)prev; (void)cmd; (void)show;
    return (int)(try_one("MSVCRT10.DLL") | try_one("CRTDLL.DLL") << 2);
}
