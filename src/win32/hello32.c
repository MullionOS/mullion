/*
 * hello32.c - the first Win32 program here, Win32s stage 1.
 *
 * Built by Open Watcom for the NT target with no C runtime (-zl), so the
 * only things it imports are the three USER32 calls below and KERNEL32's
 * ExitProcess - which is what stage 1 is: a PE loaded, its imports
 * resolved by name, stdcall arguments read off a 32-bit stack, and the
 * process ended. KERNEL32 proper is stage 2.
 *
 * It answers through its exit code, which only comes out right if the
 * whole path worked:
 *
 *   bits 0-7    what MessageBoxA returned - IDCANCEL in a self-test
 *               boot, where a quit is posted before the program runs
 *   bit 8       CharUpperA turned the string in this program's own
 *               memory into capitals: a pointer in, a write through it
 *   bit 9       and it returned the pointer it was given
 *   bit 10      a scalar CharUpperA - a character in the low word - came
 *               back as a capital, which is the other half of that call
 *   bit 11      ESP was the same after every call as before it: each
 *               stub's `ret N` cleaned exactly the arguments
 *   bits 16-31  GetSystemMetrics(SM_CXSCREEN), which the kernel compares
 *               with its own answer
 *
 * Bit 11 is asked of ESP itself rather than left to locals going wrong,
 * because optimised code keeps these locals in registers and never
 * returns: a stub cleaning four bytes too many passed until it was.
 */
#include <windows.h>

unsigned get_esp(void);
#pragma aux get_esp = "mov eax, esp" value [eax];

void __cdecl start(void)
{
    static char text[] = "hello from win32";
    char *up;
    unsigned code = 0, esp = get_esp(), same = 1;
    int mb, cx;

    mb = MessageBoxA(NULL, "A Win32 program, through USER32.", "hello32",
                     MB_OK);
    if (get_esp() != esp) same = 0;
    code |= (unsigned)mb & 0xFF;

    up = CharUpperA(text);
    if (get_esp() != esp) same = 0;
    if (text[0] == 'H' && text[6] == 'F' && text[11] == 'W' && text[15] == '2')
        code |= 0x100;
    if (up == text) code |= 0x200;
    if ((DWORD)CharUpperA((LPSTR)(DWORD)'q') == 'Q') code |= 0x400;
    if (get_esp() != esp) same = 0;

    cx = GetSystemMetrics(SM_CXSCREEN);
    if (get_esp() != esp) same = 0;
    if (same) code |= 0x800;
    code |= (unsigned)cx << 16;
    ExitProcess(code);
}
