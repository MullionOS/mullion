#ifndef LOGON_H
#define LOGON_H

#include "types.h"
#include "gdi.h"

/*
 * logon.c - the boxes that open and make the password list (pwl.h): the
 * logon box at startup, as WfW 3.11 had, and the one that makes a list
 * the first time a password is saved or when the old plain-text ones
 * are found. Their look is WfW's; their words are this project's.
 */
#define LOGON_SAVE      0       /* a password is being saved */
#define LOGON_PROTECT   1       /* plain-text passwords were found */

int  logon_unlock(HWND owner);          /* 1 if the list was opened */
int  logon_create(HWND owner, int why); /* 1 if a list was made */
int  logon_pending(void);                /* the startup box is still up */
void logon_boot(void);                  /* from the message loop, once */

#endif
