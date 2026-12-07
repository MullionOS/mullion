#ifndef PROGMAN_H
#define PROGMAN_H

/*
 * Program Manager. `shell.c` names it and starts it; everything it does
 * it does through the same USER API a Win16 application would use.
 *
 * File Manager has had a header since 9.6 and this one did not, so the
 * one declaration there was lived in `shell.c` as a local extern -
 * which is a second copy of a prototype nothing compares.
 */
void progman_init(void);

/*
 * The PROGMAN.INI item format, which is checked on fabricated lines
 * with no filesystem anywhere near it. See progman.c for why that is
 * the half of Save Settings a boot can check at all.
 */
void pm_format_selftest(void);

#endif
