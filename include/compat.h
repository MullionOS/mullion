#ifndef WIN311_COMPAT_H
#define WIN311_COMPAT_H

/*
 * Per-program compatibility fixes, keyed by the NE module's own name -
 * what Windows 3.1 kept in WIN.INI's [Compatibility] section for programs
 * that misbehaved. See compat.c for the table and the rule for adding to
 * it.
 */

/* EnumFonts and EnumFontFamilies also list the Liberation families under
   the TrueType names the font mapper draws them for: Arial, Times New
   Roman and Courier New. */
#define COMPAT_FONT_NAMES   0x0001u

/* The fixes the running task's program is entitled to. */
unsigned compat_flags(void);

#endif
