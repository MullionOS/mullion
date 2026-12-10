#ifndef ATM_H
#define ATM_H

/*
 * ATM, the kernel's own Adobe Type Manager: the client API a program
 * reaches through the built-in module "ATM" (spec/atm.spec), and the
 * Type 1 fonts ATM.INI lists, made usable by every program the way ATM
 * made them - see atm.c.
 */

/* Every font in ATM.INI's [Fonts] given to the font mapper. Called once,
   from gdi_ini_fonts, the first time anything asks about fonts. */
void atm_add_fonts(void);

#endif
