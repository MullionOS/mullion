/*
 * w32crt.c - Open Watcom's own C runtime over this kernel's KERNEL32,
 * Win32s stage 2.
 *
 * Built for the NT target WITH the vendor's runtime, so nothing here chose
 * what it imports: the startup code's calls - the command line, the
 * environment, the heap through VirtualAlloc, TLS, critical sections, the
 * standard handles, code pages - all have to be answered before WinMain
 * runs a line. And it imports W32DLL.DLL statically, so a library has to
 * be found, moved, relocated and initialised first.
 *
 * It answers through WinMain's return, which the runtime hands to
 * ExitProcess:
 *
 *   bit 0   Add3(1, 2, 3) through the import is 6
 *   bit 1   W32DLL's DllMain was told DLL_PROCESS_ATTACH exactly once
 *   bit 2   GetProcAddress found Add3 in it by name, and calling that is 15
 *   bit 3   300000 bytes from malloc - VirtualAlloc underneath - written
 *           and read back
 *   bit 4   sprintf formats "%d %s %.3f" as the runtime should
 *   bit 5   a file written to C: and read back, through CreateFileA,
 *           WriteFile, ReadFile and DeleteFileA underneath
 *   bit 6   or there was no C: to write to, which the kernel's census says
 *   bit 7   GetVersion has its top bit set: this is Win32s
 *   bit 8   a TLS slot kept what was put in it
 *   bit 9   the command line names the program and WinMain got its
 *           arguments
 *   bit 10  SetLastError and GetLastError agree
 *   bit 11  WinMain's instance is GetModuleHandleA(NULL)
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

__declspec(dllimport) int __stdcall Add3(int a, int b, int c);
__declspec(dllimport) int __stdcall Attached(void);

typedef int (__stdcall *ADD3)(int, int, int);

int PASCAL WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    unsigned code = 0;
    char buf[64], back[64];
    unsigned char *m;
    ADD3 add;
    FILE *f;
    DWORD t;
    int i, ok;

    (void)prev; (void)show;
    if (Add3(1, 2, 3) == 6) code |= 0x1;
    if (Attached() == 1) code |= 0x2;

    add = (ADD3)GetProcAddress(GetModuleHandleA("W32DLL"), "_Add3@12");
    if (!add) add = (ADD3)GetProcAddress(GetModuleHandleA("W32DLL"), "Add3");
    if (add && add(4, 5, 6) == 15) code |= 0x4;

    m = malloc(300000);
    if (m) {
        for (i = 0; i < 300000; i++) m[i] = (unsigned char)(i * 7);
        for (ok = 1, i = 0; i < 300000; i++) if (m[i] != (unsigned char)(i * 7)) ok = 0;
        if (ok) code |= 0x8;
        free(m);
    }

    sprintf(buf, "%d %s %.3f", 42, "x", 2.5);
    if (!strcmp(buf, "42 x 2.500")) code |= 0x10;

    f = fopen("C:\\W32CRT.TMP", "w");
    if (f) {
        fputs(buf, f);
        fclose(f);
        f = fopen("C:\\W32CRT.TMP", "r");
        if (f) {
            back[0] = 0;
            fgets(back, sizeof(back), f);
            fclose(f);
            if (!strcmp(back, buf)) code |= 0x20;
        }
        remove("C:\\W32CRT.TMP");
    } else code |= 0x40;

    if (GetVersion() & 0x80000000u) code |= 0x80;

    t = TlsAlloc();
    if (t != 0xFFFFFFFFu && TlsSetValue(t, (LPVOID)0x1234)
        && TlsGetValue(t) == (LPVOID)0x1234)
        code |= 0x100;
    TlsFree(t);

    if (strstr(GetCommandLineA(), "w32crt") && !strcmp(cmd, "-t")) code |= 0x200;

    SetLastError(1234);
    if (GetLastError() == 1234) code |= 0x400;

    if (inst == GetModuleHandleA(NULL)) code |= 0x800;
    return (int)code;
}
