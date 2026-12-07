#ifndef WIN311_WINHELP_H
#define WIN311_WINHELP_H

/*
 * Windows Help, the viewer - milestone 17.10. Native rather than a Win16
 * binary, because WinExec here does not return until the program it
 * started exits, and help has to stay open beside the program that asked
 * for it. See winhelp.c.
 */
#include "types.h"

/* At boot: the classes and the hand cursor, made outside any task. */
void winhelp_init(void);

/*
 * WinHelp's work. `file` may be NULL for "the file already open"; `key`
 * is the string HELP_KEY, HELP_PARTIALKEY and HELP_COMMAND carry, already
 * made into a flat pointer. TRUE when the help is shown.
 */
int  winhelp_request(const char *file, UINT cmd, DWORD data, const char *key);

/* The shells' Help menus: a file's contents. */
int  winhelp_show(const char *file);

#endif
