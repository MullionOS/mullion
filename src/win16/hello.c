/*
 * hello.c - a Win16 program compiled by Open Watcom.
 *
 * Milestone 8. Everything before this was our own assembly wrapped in NE
 * headers by our own generator, which knows what our loader expects. This
 * is the first module built by a toolchain that has never heard of this
 * project: Open Watcom's 16-bit compiler decides the code, and its linker
 * decides the segment layout, the fixup records and the chains.
 *
 * The imports are the handful we control, declared __pascal and __far so
 * that Watcom emits the uppercase names and the callee-cleans-the-stack
 * convention Win16 uses, which is what our thunks were generated for.
 * There is no C runtime: the entry point is ours, nothing calls a library
 * function, and so nothing drags in the startup code that would want a
 * real KERNEL to talk to.
 */

typedef unsigned short WORD;
typedef unsigned long  DWORD;

/* spec/win311.spec, as a C program sees it. */
extern DWORD __far __pascal GETVERSION(void);
extern WORD  __far __pascal TESTADD(WORD a, WORD b);
extern WORD  __far __pascal TESTSTRING(const char __far *s);
extern DWORD __far __pascal TESTLONG(DWORD v);
extern void  __far __pascal TESTBEEP(void);

/* The file API, milestone 11. A program from 1993 reaching a FAT volume
   through exactly the calls it would have used. */
extern WORD  __far __pascal LOPEN(const char __far *name, WORD mode);
extern WORD  __far __pascal LCLOSE(WORD handle);
extern WORD  __far __pascal LREAD(WORD handle, void __far *buf, WORD count);
extern DWORD __far __pascal LLSEEK(WORD handle, DWORD off, WORD origin);
extern WORD  __far __pascal GETDRIVETYPE(WORD drive);

/*
 * In DGROUP, so reaching it needs the data selector the loader supplies.
 * Watcom will emit whatever fixups that takes; the point is that we did
 * not choose them.
 */
static const char message[] = "hello from Open Watcom";

/* Both in DGROUP, so the read lands through the module's own data
   selector rather than anywhere the kernel chose. */
static const char filename[] = "C:\\HELLO.TXT";
static char       filebuf[80];

/*
 * Returns a number that can only come out right if every part worked:
 * the arithmetic proves the imports and the PASCAL convention, the string
 * length proves DGROUP and far pointer translation, and the version proves
 * a DWORD came back in DX:AX rather than just AX.
 */
WORD __far __pascal hello_main(void)
{
    WORD total;
    DWORD version;

    version = GETVERSION();
    total = TESTADD(100, 1000);
    total = TESTADD(total, (WORD)TESTSTRING(message));
    total = (WORD)(total + (WORD)(TESTLONG(7) & 0xFFFF));
    TESTBEEP();

    /*
     * Milestone 11: open a file on a FAT volume and read it, using the
     * calls a 1993 program would have used. The bytes land in DGROUP, so
     * a wrong selector shows up as a failed read rather than as damage
     * somewhere else, and the length is checked because a short read is
     * the failure a cluster chain bug produces.
     */
    if (GETDRIVETYPE(3) == 3) {          /* 3 is C:, and 3 is DRIVE_FIXED */
        WORD fh = LOPEN(filename, 0);

        if (fh != 0xFFFF) {
            WORD got;

            LLSEEK(fh, 7, 0);            /* past "win311 " */
            got = LREAD(fh, filebuf, 7);
            LCLOSE(fh);

            /* "storage" is what sits at offset 7, and TESTSTRING both
               proves it arrived and reports it in the log. */
            if (got == 7) {
                filebuf[7] = 0;
                total = (WORD)(total + TESTSTRING(filebuf));
            }
        }
    }

    /* The low byte of the version is the major number, 3. */
    return (WORD)(total + (WORD)(version & 0xFF));
}
