#ifndef WIN16NAME_H
#define WIN16NAME_H

#include "types.h"

/*
 * Naming the Win16 API a module asked for and did not get.
 *
 * This is `sysname.c` for the 16-bit side, and it exists for the same
 * reason: 12.15 found that a kernel which NUMBERS what it is missing
 * turns every investigation into archaeology, and one that NAMES it
 * turns the same investigation into a list of work. "no export
 * KERNEL.91" is a fact nobody can act on; "KERNEL.INITTASK" is a
 * morning's work with a name on it.
 *
 * And the second lesson from 12.15 matters more: a module that stops at
 * the FIRST thing it does not get reports what it reached rather than
 * what it needs. So the loader surveys - it resolves everything it can,
 * records everything it cannot, and reports the whole list - and only
 * then refuses to run a module that would jump into nothing.
 *
 * THE TABLE IS GENERATED, out of an import library, by
 * tools/mkwin16names.py. Nothing in it was typed from memory: 972
 * entry points is more than anybody can recall correctly, and the
 * failure mode of trying is a name that looks right beside an ordinal
 * that is not.
 */

struct win16_name {
    const char *module;
    uint16_t    ordinal;
    const char *name;
};

extern const struct win16_name g_win16_names[];
extern const int g_win16_name_count;

/* The documented name of an entry point, or NULL if this is not one the
   table knows - which for a module of our own is every entry. */
const char *win16_name_of(const char *module, int ordinal);

/* Record that a module wanted an import this kernel does not have.
   Called by the loader while it surveys, which is why it must not
   refuse or log on its own. */
void win16_missing(const char *module, int ordinal, const char *name);

/* And print what was wanted, once, at the end of a load. Prints
   nothing when the module asked for nothing it did not get. */
void win16_report(const char *module_name);
void win16_reset_missing(void);

/* How many distinct entry points are still missing after a survey,
   which is what makes the boot log a progress bar rather than a list. */
int  win16_missing_count(void);

/*
 * Check every entry point the spec files declare against the ordinal
 * the vendor's import library publishes for that name. One generated
 * table against another; see win16name.c for what it caught.
 */
void win16_check_ordinals(void);

#endif
