#ifndef WIN311_WINEXEC_H
#define WIN311_WINEXEC_H

#include "types.h"

/*
 * Start a Win16 program. See winexec.c: this does NOT return until the
 * program exits, because Windows 3.x was cooperatively scheduled and a
 * task ran until it asked for a message.
 *
 * Returns above 31 on success, which is what WinExec's return value
 * means - the small values are the error codes DOS used.
 */
int WinExec(const char *file, int show);

/* Whether WinExec would find the program a command line names - a boot
   module or a file, by the same search - without starting it. What
   Program Manager hides an item by, December 2026. */
int winexec_exists(const char *cmdline);

/* A boot module by name, from main.c. */
const uint8_t *mod_image(const char *name, uint32_t *size);

#endif
