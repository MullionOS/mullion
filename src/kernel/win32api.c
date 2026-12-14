/*
 * win32api.c - what a Win32 program's calls are answered with, Win32s
 * stage 1: the four entry points HELLO32.EXE imports, over the native
 * USER this kernel already has. Each handler is given the caller's
 * arguments as 32-bit words, first argument first, straight off its
 * stack; a pointer among them is a program address, which w32_mem and
 * w32_str turn into memory or refuse.
 *
 * A window handle here is the 16-bit one USER hands out, zero-extended:
 * Win32s did exactly that, a Win32 HWND on Windows 3.1 being the Win16
 * one with nothing in its top half.
 */

#include "win32.h"
#include "dialog.h"
#include "user.h"

extern unsigned short W16GetSystemMetrics(int index);

uint32_t W32MessageBoxA(const uint32_t *a)
{
    const char *text = a[1] ? w32_str(a[1]) : "";
    const char *caption = a[2] ? w32_str(a[2]) : "Error";

    if (!text || !caption) return 0;
    return (uint32_t)MessageBox((HWND)(a[0] & 0xFFFF), text, caption,
                                (UINT)a[3]);
}

/*
 * One letter or a string, told apart as Windows did: a value whose high
 * word is nought is a character. A to Z only, as AnsiUpper here, and for
 * the same reason - see win16user.c.
 */
static char up(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

uint32_t W32CharUpperA(const uint32_t *a)
{
    char *s;

    if ((a[0] >> 16) == 0) return (uint32_t)(uint8_t)up((char)a[0]);
    s = (char *)w32_str(a[0]);
    if (!s) return a[0];
    for (; *s; s++) *s = up(*s);
    return a[0];
}

uint32_t W32GetSystemMetrics(const uint32_t *a)
{
    return (uint32_t)(int32_t)(int16_t)W16GetSystemMetrics((int)a[0]);
}

uint32_t W32ExitProcess(const uint32_t *a)
{
    w32_exit(a[0]);
}
