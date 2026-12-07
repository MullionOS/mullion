#ifndef WIN311_FWCFG_H
#define WIN311_FWCFG_H

/* Whether QEMU's firmware configuration names this file with a '1' in
   it. Zero on real hardware, which is never asked - see fwcfg.c. */
int fwcfg_flag(const char *name);

/* The number such a file holds, decimal; nought when there is none. */
int fwcfg_int(const char *name);

#endif
