/*
 * win16api.c - implementations behind the entry points in spec/win311.spec.
 *
 * These are ordinary C functions. Everything about the 16-bit side - the
 * PASCAL stack layout, the retf size, the AX or DX:AX return - is handled
 * by the generated forwarder, so nothing here has to know it is being
 * called from 1993.
 *
 * The only thing that does leak through is the far pointer: a Win16 caller
 * passes selector:offset, and turning that into something a 32-bit kernel
 * can read means asking the LDT where the selector points.
 */

#include "seg.h"
#include "win16.h"
#include "ldt.h"
#include "serial.h"

/*
 * Windows 3.11 reported itself as 3.10 through GetVersion; the .11 was in
 * the shell, not the API level. The high word is the MS-DOS version, and
 * there is no MS-DOS under us, so it stays zero and says so.
 */
DWORD Win16GetVersion(void)
{
    kprintf("api: GetVersion\n");
    return 0x00000A03ul;
}

WORD Win16TestAdd(WORD a, WORD b)
{
    kprintf("api: TestAdd(%u, %u) = %u\n",
            (uint32_t)a, (uint32_t)b, (uint32_t)(WORD)(a + b));
    return (WORD)(a + b);
}

/*
 * Takes an LPCSTR, which on this side of the boundary is a far pointer.
 * Returns the length, so the caller has something to check.
 */
WORD Win16TestString(DWORD lpsz)
{
    uint16_t sel = (uint16_t)(lpsz >> 16);
    uint16_t off = (uint16_t)lpsz;
    const char *s = (const char *)seg_pointer(ldt_flat(sel, off));
    WORD n = 0;

    if (!s) {
        kprintf("api: TestString(0x%04x:0x%04x) unreachable\n",
                (uint32_t)sel, (uint32_t)off);
        return 0;
    }

    while (s[n] && n < 255) n++;
    kprintf("api: TestString(0x%04x:0x%04x) = \"%s\", %u chars\n",
            (uint32_t)sel, (uint32_t)off, s, (uint32_t)n);
    return n;
}

DWORD Win16TestLong(DWORD v)
{
    kprintf("api: TestLong(0x%08x) = 0x%08x\n", v, v * 2);
    return v * 2;
}

void Win16TestBeep(void)
{
    kprintf("api: TestBeep, no sound device yet\n");
}
