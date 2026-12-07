/*
 * shell.c - what runs at boot.
 *
 * 3.x read the shell out of SYSTEM.INI and started it; there is no
 * SYSTEM.INI and no filesystem to keep one in, so the shell is named here
 * instead. Everything it does it does through the same USER API a Win16
 * application would use.
 *
 * The demonstration windows that used to live here are gone. They proved
 * classes, z-order, activation and the paint bracket at a time when
 * nothing else used them; Program Manager uses all of it and looks like
 * 1993 while doing so, which the demonstration windows did not.
 */

#include "user.h"
#include "progman.h"
#include "serial.h"

void shell_init(void)
{
    kprintf("shl: starting the shell\n");

    /*
     * The control classes are NOT registered here. They were until 16.8,
     * and that was too late: the Win16 modules run before the shell
     * does. They belong to USER - see user_init.
     */
    progman_init();
}
