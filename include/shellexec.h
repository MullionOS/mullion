/*
 * shellexec.h - ShellExecute and the icon extractors, milestone 16.36.
 *
 * **ShellExecute WAS THE MOST-WANTED ENTRY POINT THIS KERNEL DID NOT
 * ANSWER.** Six of the 245 binaries in the distribution import it and
 * three of those are among the twenty-four desktop applications, which
 * after 16.35 put it at the joint top of the missing list. PACKAGER.EXE
 * is the application it gets running; PROGMAN and WINFILE want it too.
 *
 * It is the registry plus WinExec, which is only true because 16.23 built
 * the first and 16.7 built the second - and the return value is SHARED
 * with WinExec rather than merely similar: above 32 means the program
 * started, and the small codes are WinExec's own. The vendor's own 3.x
 * shellapi.h adds only six of its own, numbered 26 to 31, which is what
 * says the rest were meant to be read as WinExec's.
 *
 * `lpDirectory` is accepted and not honoured, and saying so is better
 * than pretending: the working directory a program starts in is the
 * current directory, which 16.22 made per-task and `ne_run` saves and
 * restores around a run. Changing it for the child means changing it for
 * the parent for the length of a WinExec that does not return until the
 * child has exited, which is a different thing from what the argument
 * asks for. No caller in the distribution passes one.
 */
#ifndef WIN311_SHELLEXEC_H
#define WIN311_SHELLEXEC_H

#include "types.h"
#include "icon.h"

/*
 * The six SHELL-specific failures, from the vendor's own shellapi.h -
 * which starts them at 26 precisely because everything below is
 * WinExec's. **31 is the one that matters**: PACKAGER compares the
 * result against 32 and then tests for 31 specifically, so "no
 * application is associated with this file" is the one failure a 1993
 * program distinguished - and it is exactly what a machine with an empty
 * registry produces.
 */
#define SE_ERR_SHARE            26
#define SE_ERR_ASSOCINCOMPLETE  27
#define SE_ERR_DDETIMEOUT       28
#define SE_ERR_DDEFAIL          29
#define SE_ERR_DDEBUSY          30
#define SE_ERR_NOASSOC          31

/*
 * The command line registered for a file's extension and a verb, with
 * its `%1` still in it. A NULL or empty verb means "open".
 */
int   shell_find_command(const char *file, const char *verb,
                         char *out, int max);

WORD  ShellExecuteA(HWND hwnd, const char *op, const char *file,
                    const char *params, const char *dir, int show);

/* ShellExecute's first half without the second: which program handles
   this file, without starting it. */
WORD  FindExecutableA(const char *file, const char *dir, char *result);

/*
 * An icon out of a file that is not loaded and never will be. **An index
 * of -1 asks how many icons the file has**, which is the one thing about
 * the call that cannot be guessed from its arguments and is exactly how
 * PACKAGER uses it. 0 means the file could not be read, 1 means it has
 * no icons, and anything else is a real handle.
 */
HICON ExtractIconA(const char *file, int index);
HICON module_icon(const char *name);

/*
 * **AND AN ICON CHOOSER'S VIEW OF THE SAME FILE**, milestone 16.53,
 * which is a different question from ExtractIcon's and wants a different
 * shape. ExtractIcon reads the whole file per call and makes one icon;
 * a strip of them would be one read and one icon object per cell, and
 * PROGMAN.EXE offers 46 against a table of 64. So the image is opened
 * once and each cell is decoded on demand - **the dialog holds the FILE
 * and not the icons.**
 *
 * `iconfile_icon` hands out an icon the CALLER destroys, which is what
 * keeps one alive at a time. One file open at a time, which is not a
 * limit: the dialog that uses this is modal.
 */
int   iconfile_open(const char *file);
HICON iconfile_icon(int index);
void  iconfile_close(void);

/*
 * The same, falling back to whatever OPENS the file - and both arguments
 * are IN AND OUT, which is what distinguishes it: the caller is told
 * which file the icon actually came from. `path` is a 128-byte buffer,
 * which is what PACKAGER supplies.
 */
HICON ExtractAssociatedIconA(char *path, int *index);

#endif
