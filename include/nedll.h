/*
 * nedll.h - loading an NE dynamic link library. Milestone 16.24.
 *
 * **16.19 DECIDED NOT TO WRITE THIS, AND THE REASON WAS RIGHT ABOUT THE
 * QUESTION IT WAS ASKED.** That milestone measured what the desktop
 * passes `LoadLibrary` - main.cpl, commdlg.dll, shell.dll, MMSYSTEM.DLL,
 * CARDS.DLL - found every one to be a Microsoft binary this project
 * cannot ship with three of them modules this kernel already IS, and
 * concluded that "a loader that read an NE DLL off the disk would have
 * nothing whatever to read".
 *
 * That is true of LoadLibrary and false in general, which 16.24 found by
 * asking a different question. **RECORDER.EXE and PBRUSH.EXE have
 * STATIC imports from companion DLLs** - `RECORDER.DLL` and
 * `PBRUSH.DLL`, which ship beside them - and a static import is resolved
 * by the LOADER before the program runs rather than by a call the
 * program makes. There is something to read, it is sitting next to the
 * executable, and two of the twenty-four cannot start without it.
 *
 * Twenty-two entry points across those two applications, and they are
 * ONE piece of work rather than twenty-two. That is 16.17's drag-and-drop
 * finding inverted: there, three functions hid behind an unreadable
 * label and looked like a subsystem; here twenty-two names hide behind
 * one loader change.
 *
 * ---------------------------------------------------------------------
 * WHAT A DLL IS, MEASURED AGAINST RECORDER.DLL AND ITS OWN EXE
 *
 *                       RECORDER.DLL        RECORDER.EXE
 *     module type       DLL                 application
 *     program flags     0x8001 SINGLEDATA   0x0302 MULTIPLEDATA
 *     initial SS:SP     seg 0 : 0x0000      seg 8 : 0x0000
 *     stack size        0                   0x1770
 *     entry CS:IP       seg 2 : 0x0000      seg 1 : 0x0013
 *
 * Two of those are the whole difference and both are load-bearing:
 *
 * - **SINGLEDATA: one DGROUP, shared by every task.** An application is
 *   MULTIPLEDATA and gets an instance per task; a library has exactly
 *   one, which is why a DLL's globals are shared and an EXE's are not.
 * - **A DLL HAS NO STACK.** Stack size zero and SS naming segment zero
 *   are not a module asking for the default - they say it runs on
 *   whichever stack its caller is standing on. A loader that applied
 *   the usual "a zero stack segment means DGROUP" rule would hand a
 *   library its own data segment as a stack.
 *
 * And the entry point is **LibMain** rather than WinMain: called once
 * when the library is loaded, with the instance, the data segment, the
 * heap size and a command line, answering non-zero for success.
 */
#ifndef WIN311_NEDLL_H
#define WIN311_NEDLL_H

#include "types.h"
#include "neload.h"

#define NE_DLL_MAX      64      /* Office 4.2 setup loads seven at once; Photoshop 3 offers 44 */
#define NE_DLL_DEPTH    4       /* a library that imports a library */

/*
 * Resolve an import against a loaded library, loading it if this is the
 * first reference. Answers a far address, or zero when there is no such
 * library or no such entry - which the caller reports as a missing
 * entry point rather than papering over, because a segment with an
 * unwritten fixup in it is a far call to nothing.
 */
DWORD ne_dll_by_ordinal(const char *module, int ordinal);
DWORD ne_dll_by_name(const char *module, const char *name);

/* Already loaded? Used by GetModuleHandle and LoadLibrary. */
int   ne_dll_loaded(const char *module);

/* A loaded library's instance, by module name, or 0 - GetModuleHandle's
   answer for one. */
uint16_t ne_dll_hinst(const char *module);

/* Is this the instance of a loaded library? */
int   ne_dll_is_inst(uint16_t hinst);

/*
 * An explicit LoadLibrary, which is the same machinery with a reference
 * the caller holds. Answers the DGROUP selector, which is what an
 * HINSTANCE is here as in 1993, or zero.
 */
uint16_t ne_dll_load(const char *name);
int      ne_dll_in_entry(void);
uint16_t ne_dll_load_path(const char *name, const char *path);
void     ne_dll_task_dir(const char *path, char *saved, int max);
/*
 * One of a loaded library's exports, by name, as a far address - or zero
 * when this handle is not a library of ours or it exports no such name.
 *
 * This is what `GetProcAddress` needs and had no route to: the modules
 * built into this kernel were the only thing it could resolve against.
 * 16.24's two companion libraries are imported STATICALLY and by
 * ORDINAL, which the loader does during relocation, so nothing asked
 * until 17.6 - a `.CPL`'s entry point is found by NAME at run time.
 */
DWORD    ne_dll_proc(uint16_t hinst, const char *name);
DWORD    ne_dll_proc_ord(uint16_t hinst, int ord);

void     ne_dll_free(uint16_t hinst);

/* Everything the ending task caused to be loaded. See nedll.c. */
int   ne_dll_task_ended(int task);

int   ne_dll_selftest(void);

#endif
