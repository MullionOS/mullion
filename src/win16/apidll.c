/*
 * apidll.c - a dynamic link library of our own. Milestone 16.24.
 *
 * **THE POINT IS THAT SOMEBODY ELSE LAID THE BYTES OUT.** RECORDER.DLL
 * is what 16.24 was built for and it is Microsoft's, so decision 9 keeps
 * it out of this repository - and a milestone whose only check needs
 * somebody's install media is a milestone nobody else can reproduce.
 *
 * So this is a library built by Open Watcom's own linker, imported
 * STATICALLY by `apitest.exe`, on exactly the terms the vendor's runtime
 * is used everywhere else in this directory: a format we generate
 * ourselves is a format we can be consistently wrong about. The NE
 * header, the SINGLEDATA flag, the missing stack, the entry table and
 * the export names below were all arranged by `wlink` rather than by
 * anything here.
 *
 * What each export is for, because a check that only proves the loader
 * found the file proves very little:
 *
 *   ApiDllAdd      the ordinary case - the loader resolved an ordinal
 *                  against another module's entry table and the call
 *                  went somewhere that could do arithmetic.
 *   ApiDllCount    a STATIC, which is the one that says LibMain ran and
 *                  that DS was right when it did. A library called with
 *                  a null data segment faults on its first write to one
 *                  of these, which is what happened the first time this
 *                  milestone called LibMain.
 *   ApiDllHeap     a LocalAlloc out of the library's OWN local heap,
 *                  which is what LocalInit had to exist for: the loader
 *                  sets an application's heap up and a library asks.
 *   ApiDllInst     the instance LibMain was handed, which has to be the
 *                  library's own DGROUP and not its caller's.
 */

#define NULL16  ((void __far *)0)

typedef unsigned short WORD;
typedef unsigned long  DWORD;

extern WORD __far __pascal LOCALINIT(WORD seg, WORD start, WORD end);
extern WORD __far __pascal LOCALALLOC(WORD flags, WORD bytes);

/*
 * **A LIBRARY'S GLOBALS ARE WHAT MAKE IT ONE.** SINGLEDATA means there
 * is exactly one copy of these however many tasks call in, which is the
 * difference from an application's DGROUP and is why a DLL can hold
 * state on everybody's behalf.
 */
static WORD g_calls;
static WORD g_inst;
static WORD g_heap_ok;
static WORD g_heap;

/*
 * **A STATICALLY INITIALISED CONSTANT, WHICH IS THE ONE CHECK THAT CAN
 * SEE A WRONG DS.** Every other static here is written by LibMain and
 * read back afterwards - and that is consistent whichever data segment
 * the library runs with, because both the write and the read go to the
 * same wrong place. 16.24's checks all had that shape and all passed
 * while RECORDER.DLL's sixteen exported entries and this library's six
 * were running with their CALLER's DS.
 *
 * This one is in the library's own DGROUP IMAGE. Read through anybody
 * else's data segment it is whatever that program happens to keep at
 * the same offset, and the odds of that being 0x5A5A are the odds worth
 * having.
 */
static WORD g_magic = 0x5A5A;

/*
 * **THE ENTRY POINT TAKES ITS ARGUMENTS IN REGISTERS**, which 16.24
 * measured by disassembling RECORDER.DLL's rather than reading it
 * anywhere: DI is the instance, DS the data segment, CX the heap size
 * and ES:SI the command line, and the `retf` pops nothing because
 * nothing was pushed.
 *
 * A C runtime of the era supplied exactly this stub and called a PASCAL
 * LibMain out of it, which is why almost nobody had to know. A library
 * built with no runtime - which is what `format windows dll` gives, on
 * the same terms `format windows` gives apitest.exe no WinMain - has to
 * be that stub itself.
 *
 * Declared with no arguments on purpose: that is what makes the compiler
 * emit `retf` with no immediate, which is what the disassembly shows
 * and what the caller requires, since it pushed nothing to be cleaned.
 */
int __far __pascal ApiDllStart(void)
{
    WORD inst, heap;

    _asm {
        mov inst, di
        mov heap, cx
    }

    g_inst = inst;
    g_heap = heap;
    g_calls = 0;

    /*
     * Segment zero means "the one DS names" and the range is the heap
     * the header asked for. The loader has already registered it - a
     * DLL with a non-zero heap in its header gets one from `ne_load` -
     * so what this checks is that LocalInit answers TRUE for a heap
     * that is already there rather than calling it an error, which is
     * what every C runtime of the era depended on.
     */
    g_heap_ok = heap ? LOCALINIT(0, 0, heap) : 1;

    return g_heap_ok ? 1 : 0;
}

int __far __pascal ApiDllAdd(int a, int b)
{
    g_calls++;
    return a + b;
}

WORD __far __pascal ApiDllCount(void)
{
    return g_calls;
}

WORD __far __pascal ApiDllInst(void)
{
    return g_inst;
}

/*
 * The constant above, read through whatever DS this function was entered
 * with. See g_magic: this is what says the loader gave an exported entry
 * the LIBRARY's data segment rather than leaving it with the caller's.
 */
WORD __far __pascal ApiDllMagic(void)
{
    return g_magic;
}

/*
 * A block out of the library's own local heap. Zero would mean either
 * that LocalInit never ran or that it initialised somebody else's
 * segment, and both are failures worth telling apart from "the call
 * was not reached at all".
 */
WORD __far __pascal ApiDllHeap(void)
{
    WORD h = LOCALALLOC(0, 32);

    return h;
}

/* Windows called this when the library was unloaded. Nothing here needs
   it, and a library that exports it has to mean it. */
int __far __pascal WEP(int fSystemExit)
{
    (void)fSystemExit;
    return 1;
}
