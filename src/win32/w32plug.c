/*
 * w32plug.c - what Photoshop 3's plug-ins needed of Win32s, stage 5,
 * checked from a program: a library loaded twice, freed twice and gone,
 * and loaded again fresh; a resource of a named type found by
 * EnumResourceNamesA, as a plug-in's PIPL is, and by FindResourceA as
 * often as a program likes; a Win32 version block read with
 * VerQueryValueA; named file mapping; and the calls a plug-in makes about
 * pointers, semaphores and the processor.
 *
 * Built with no C runtime (-zl), as W32SEH.EXE is, and it answers through
 * its exit code:
 *
 *   bit 0   LoadLibraryA twice gave one handle, and its DllMain ran once
 *   bit 1   one FreeLibrary left it loaded and the second unloaded it
 *   bit 2   loaded again it was a fresh image - DllMain counted one
 *           attach, not two - and its export answered
 *   bit 3   EnumResourceNamesA named the PIPL resource, by number
 *   bit 4   and the two of a numbered type, one by number and one by name
 *   bit 5   FindResourceA, LoadResource and SizeofResource agreed with the
 *           bytes, three hundred times - more than the table that used to
 *           hold an HRSRC had room for
 *   bit 6   a resource that is not there was not found
 *   bit 7   VerQueryValueA read the fixed part and a string out of a
 *           Win32 version block
 *   bit 8   a named mapping asked for twice was one mapping, and two
 *           views of it saw each other's writes
 *   bit 9   the IsBad...Ptr calls told good memory from bad
 *   bit 10  InterlockedExchange, a semaphore's count and GetSystemInfo
 *   bit 11  MapWindowPoints and GetCharWidthA
 *   bit 12  PrintDlgA asked for the default printer's DC answered with
 *           one, and a DEVNAMES and a DEVMODE that name the same printer
 *   bit 13  a DC made with CreateDCA from those names, as Photoshop makes
 *           its own: Escape's page size came back in longs, agreeing with
 *           HORZRES and VERTRES, and it said it is a raster printer
 *   bit 14  PrintDlgA with a hook and a template of the program's own -
 *           what Photoshop 3's Print is: the dialog built from this
 *           file's template, the hook told WM_INITDIALOG with this
 *           file's own PRINTDLG
 *   bit 15  the display says it can blit and stretch a DIB
 *   bit 16  a class this program registered and one of the same name its
 *           library registered both stand - a class is its module's, so
 *           Filter Factory's "Slider" is not refused for Photoshop's -
 *           and the library may not register its own twice
 *   bit 17  and freed and loaded again, the library registers it afresh:
 *           its class went with it, as the plug-in that runs a second
 *           time needs
 *   bit 18  GlobalMemoryStatus agrees with itself: physical and swap add
 *           up to what is free, and none of it is more than the total
 *   bit 19  LoadMenuA of a menu shaped like Photoshop 3's own: a separator
 *           in the middle of one popup and one closing another, MF_END on
 *           it, are both separators - an item with no text and an id of
 *           nought is one, in a PE as in an NE - and the items beside
 *           them are not
 */
#include <windows.h>
#include <commdlg.h>

typedef int (__stdcall *ADD3)(int, int, int);
typedef int (__stdcall *ATTACHED)(void);
typedef int (__stdcall *REGCLASS)(const char *);

static int g_pipl, g_rc_num, g_rc_named, g_calls;

static int same(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static BOOL CALLBACK names(HMODULE m, LPCSTR type, LPSTR name, LONG lp)
{
    (void)m; (void)type;
    g_calls++;
    if (lp == 1 && name == MAKEINTRESOURCE(16000)) g_pipl++;
    if (lp == 2) {
        if (name == MAKEINTRESOURCE(1)) g_rc_num++;
        else if (HIWORD((DWORD)name) && same(name, "NAMED")) g_rc_named++;
    }
    return TRUE;
}

static char g_ver[2048];
static int g_hook_init, g_hook_tmpl;
static PRINTDLG *g_pd;

static UINT CALLBACK print_hook(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)wp;
    if (msg == WM_INITDIALOG) {
        g_hook_init = lp == (LPARAM)g_pd;
        g_hook_tmpl = GetDlgItem(dlg, 2000) != 0;
    }
    return 0;
}

void __cdecl start(void)
{
    unsigned r = 0;
    HMODULE me = GetModuleHandleA(NULL), h1, h2;
    ATTACHED att;
    ADD3 add;
    int i;

    /* ---- a library loaded, freed and loaded again ---- */
    h1 = LoadLibraryA("W32DLL.DLL");
    h2 = LoadLibraryA("W32DLL.DLL");
    att = h1 ? (ATTACHED)GetProcAddress(h1, "_Attached@0") : 0;
    if (h1 && h1 == h2 && att && att() == 1) r |= 1 << 0;
    if (h1 && FreeLibrary(h1) && GetModuleHandleA("W32DLL.DLL") == h1
        && FreeLibrary(h1) && !GetModuleHandleA("W32DLL.DLL")) r |= 1 << 1;
    h1 = LoadLibraryA("W32DLL.DLL");
    att = h1 ? (ATTACHED)GetProcAddress(h1, "_Attached@0") : 0;
    add = h1 ? (ADD3)GetProcAddress(h1, "_Add3@12") : 0;
    if (att && add && att() == 1 && add(1, 2, 3) == 6) r |= 1 << 2;
    if (h1) FreeLibrary(h1);

    /* ---- resources ---- */
    g_calls = 0;
    if (EnumResourceNamesA(me, "PIPL", (ENUMRESNAMEPROC)names, 1)
        && g_pipl == 1 && g_calls == 1) r |= 1 << 3;
    g_calls = 0;
    if (EnumResourceNamesA(me, RT_RCDATA, (ENUMRESNAMEPROC)names, 2)
        && g_rc_num == 1 && g_rc_named == 1 && g_calls == 2) r |= 1 << 4;
    {
        HRSRC first = FindResourceA(me, MAKEINTRESOURCE(16000), "PIPL"), f;
        int ok = first != 0;

        for (i = 0; ok && i < 300; i++) {
            const char *p;

            f = FindResourceA(me, MAKEINTRESOURCE(16000), "PIPL");
            p = f ? (const char *)LockResource(LoadResource(me, f)) : 0;
            if (f != first || !p || SizeofResource(me, f) < 6
                || p[0] != 'p' || p[3] != 'g') ok = 0;
        }
        if (ok) r |= 1 << 5;
    }
    if (!FindResourceA(me, MAKEINTRESOURCE(77), "PIPL")
        && !FindResourceA(me, MAKEINTRESOURCE(16000), RT_RCDATA)) r |= 1 << 6;

    /* ---- a Win32 version block, copied as GetFileVersionInfoA would
       have, with the room beside it VerQueryValueA writes a string to ---- */
    {
        HRSRC f = FindResourceA(me, MAKEINTRESOURCE(1), RT_VERSION);
        const char *p = f ? (const char *)LockResource(LoadResource(me, f)) : 0;
        DWORD n = f ? SizeofResource(me, f) : 0;
        VS_FIXEDFILEINFO *fi;
        char *s;
        UINT len;

        if (p && n && 2 * n <= sizeof(g_ver)) {
            for (i = 0; i < (int)n; i++) g_ver[i] = p[i];
            if (VerQueryValueA(g_ver, "\\", (LPVOID *)&fi, &len)
                && fi->dwSignature == 0xFEEF04BD && fi->dwFileVersionMS == 0x00010002
                && fi->dwFileVersionLS == 0x00030004
                && VerQueryValueA(g_ver, "\\StringFileInfo\\040904E4\\ProductName",
                                  (LPVOID *)&s, &len)
                && same(s, "Mullion check")
                && !VerQueryValueA(g_ver, "\\StringFileInfo\\040904E4\\Nothing",
                                   (LPVOID *)&s, &len))
                r |= 1 << 7;
        }
    }

    /* ---- named shared memory ---- */
    {
        HANDLE m1 = CreateFileMappingA((HANDLE)0xFFFFFFFF, NULL, PAGE_READWRITE,
                                       0, 8192, "W32PLUG"), m2;
        DWORD err;
        char *v1, *v2;

        m2 = CreateFileMappingA((HANDLE)0xFFFFFFFF, NULL, PAGE_READWRITE,
                                0, 8192, "W32PLUG");
        err = GetLastError();
        v1 = m1 ? (char *)MapViewOfFile(m1, FILE_MAP_WRITE, 0, 0, 0) : 0;
        v2 = m2 ? (char *)MapViewOfFile(m2, FILE_MAP_READ, 0, 4096, 0) : 0;
        if (m1 && m1 == m2 && err == 183 && v1 && v2) {
            v1[4096] = 'M';
            if (v2[0] == 'M' && v1[0] == 0 && UnmapViewOfFile(v1)) r |= 1 << 8;
        }
    }

    /* ---- pointers ---- */
    {
        int local = 5;

        if (IsBadReadPtr(0, 4) && !IsBadReadPtr(&local, 4)
            && IsBadWritePtr((void *)0xF0000000, 4) && !IsBadWritePtr(&local, 4)
            && !IsBadStringPtrA("abc", 100) && !IsBadCodePtr((FARPROC)start)
            && !IsBadReadPtr(&local, 0))
            r |= 1 << 9;
    }

    /* ---- the processor, and a count ---- */
    {
        LONG v = 3, prev = -1;
        HANDLE sem = CreateSemaphoreA(NULL, 1, 5, NULL);
        SYSTEM_INFO si;

        GetSystemInfo(&si);
        if (InterlockedExchange(&v, 7) == 3 && v == 7 && sem
            && ReleaseSemaphore(sem, 2, &prev) && prev == 1
            && ReleaseSemaphore(sem, 1, &prev) && prev == 3 && CloseHandle(sem)
            && si.dwPageSize == 4096 && si.dwAllocationGranularity == 65536
            && si.dwNumberOfProcessors == 1)
            r |= 1 << 10;
    }

    /* ---- and two of USER32 and GDI32's ---- */
    {
        POINT pt[2];
        INT w = 0;
        HDC dc = GetDC(NULL);

        pt[0].x = 10; pt[0].y = 20; pt[1].x = -5; pt[1].y = 7;
        if (MapWindowPoints(NULL, NULL, pt, 2) == 0 && pt[0].x == 10
            && pt[1].y == 7 && dc && GetCharWidthA(dc, 'W', 'W', &w) && w > 0)
            r |= 1 << 11;
        if (dc) ReleaseDC(NULL, dc);
    }

    /* ---- printing ---- */
    {
        static PRINTDLG pd;
        HDC dc;

        pd.lStructSize = sizeof pd;
        pd.Flags = PD_RETURNDEFAULT | PD_RETURNDC;
        if (PrintDlgA(&pd) && pd.hDC && pd.hDevNames && pd.hDevMode) {
            const DEVNAMES *dn = (const DEVNAMES *)GlobalLock(pd.hDevNames);
            const DEVMODE *dm = (const DEVMODE *)GlobalLock(pd.hDevMode);

            if (dn && dm && same((const char *)dn + dn->wDeviceOffset,
                                 (const char *)dm->dmDeviceName))
                r |= 1 << 12;
            DeleteDC(pd.hDC);
            /* made again from what the dialog named, as Photoshop makes
               its own */
            dc = dn && dm ? CreateDCA((const char *)dn + dn->wDriverOffset,
                                      (const char *)dn + dn->wDeviceOffset,
                                      (const char *)dn + dn->wOutputOffset, dm) : 0;
            if (dc) {
                POINT pg;
                int q = GETPHYSPAGESIZE;

                pg.x = pg.y = -1;
                if (Escape(dc, QUERYESCSUPPORT, sizeof q, (LPCSTR)&q, NULL) > 0
                    && Escape(dc, GETPHYSPAGESIZE, 0, NULL, &pg) > 0
                    && pg.x == GetDeviceCaps(dc, HORZRES) && pg.y == GetDeviceCaps(dc, VERTRES)
                    && pg.x > 1000 && GetDeviceCaps(dc, TECHNOLOGY) == DT_RASPRINTER)
                    r |= 1 << 13;
                DeleteDC(dc);
            }
            GlobalFree(pd.hDevNames);
            GlobalFree(pd.hDevMode);
        }

        /* the dialog, which ends at once: a self-test boot has a quit
           posted at every program, and what is checked is what its hook
           was told as it opened */
        pd.lStructSize = sizeof pd;
        pd.hDevMode = pd.hDevNames = 0;
        pd.Flags = PD_ENABLEPRINTHOOK | PD_ENABLEPRINTTEMPLATE | PD_RETURNDC;
        pd.hInstance = (HINSTANCE)me;
        pd.lpPrintTemplateName = MAKEINTRESOURCE(300);
        pd.lpfnPrintHook = (LPPRINTHOOKPROC)print_hook;
        g_pd = &pd;
        PrintDlgA(&pd);
        if (pd.hDC) DeleteDC(pd.hDC);
        if (g_hook_init && g_hook_tmpl) r |= 1 << 14;
    }
    {
        HDC s = GetDC(NULL);
        int rc = s ? GetDeviceCaps(s, RASTERCAPS) : 0;

        if ((rc & RC_BITBLT) && (rc & RC_STRETCHDIB) && (rc & RC_DI_BITMAP)) r |= 1 << 15;
        if (s) ReleaseDC(NULL, s);
    }

    /* ---- a class is its module's, and goes with a library ---- */
    {
        WNDCLASSA wc;
        REGCLASS reg;

        wc.style = 0;
        wc.lpfnWndProc = (WNDPROC)DefWindowProcA;
        wc.cbClsExtra = 0;
        wc.cbWndExtra = 0;
        wc.hInstance = me;
        wc.hIcon = 0;
        wc.hCursor = 0;
        wc.hbrBackground = 0;
        wc.lpszMenuName = 0;
        wc.lpszClassName = "W32PSLID";
        h1 = LoadLibraryA("W32DLL.DLL");
        reg = h1 ? (REGCLASS)GetProcAddress(h1, "_RegClass@4") : 0;
        if (RegisterClassA(&wc) && reg && reg("W32PSLID") && !reg("W32PSLID"))
            r |= 1 << 16;
        if (h1) FreeLibrary(h1);
        h1 = LoadLibraryA("W32DLL.DLL");
        reg = h1 ? (REGCLASS)GetProcAddress(h1, "_RegClass@4") : 0;
        if (reg && reg("W32PSLID")) r |= 1 << 17;
        if (h1) FreeLibrary(h1);
    }
    {
        MEMORYSTATUS ms;

        ms.dwLength = sizeof(ms);
        GlobalMemoryStatus(&ms);
        if (ms.dwTotalPhys && ms.dwAvailVirtual
            && ms.dwAvailPhys + ms.dwAvailPageFile == ms.dwAvailVirtual
            && ms.dwAvailVirtual <= ms.dwTotalVirtual
            && ms.dwAvailPhys <= ms.dwTotalPhys && ms.dwMemoryLoad <= 100)
            r |= 1 << 18;
    }

    {
        HMENU bar = LoadMenuA(me, MAKEINTRESOURCE(400));
        HMENU f = bar ? GetSubMenu(bar, 0) : 0;
        HMENU sel = bar ? GetSubMenu(bar, 1) : 0;

        if (f && sel && GetMenuItemCount(f) == 2 && GetMenuItemCount(sel) == 3
            && !(GetMenuState(f, 0, MF_BYPOSITION) & MF_SEPARATOR)
            && (GetMenuState(f, 1, MF_BYPOSITION) & MF_SEPARATOR)
            && !(GetMenuState(sel, 0, MF_BYPOSITION) & MF_SEPARATOR)
            && (GetMenuState(sel, 1, MF_BYPOSITION) & MF_SEPARATOR)
            && !(GetMenuState(sel, 2, MF_BYPOSITION) & MF_SEPARATOR))
            r |= 1 << 19;
        if (bar) DestroyMenu(bar);
    }

    ExitProcess(r);
}
