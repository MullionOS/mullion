#ifndef WIN311_ATOM_H
#define WIN311_ATOM_H

#include "types.h"

/*
 * Atoms: a string turned into a sixteen-bit number that compares in one
 * instruction, with a count so that the last holder taking it away is
 * what frees it.
 *
 * Six of the twenty-four want them, which is second only to metafiles
 * on the subsystem list after 16.23 - and unlike metafiles they are a
 * table and a hash rather than a format. What they are FOR is the part
 * worth knowing: DDE names every conversation with a global atom, and a
 * program registers its own window class and its own clipboard format
 * the same way, so an atom is how two programs agree about a string
 * without either of them owning it.
 *
 * **THE COMPARISON IGNORES CASE**, which is not a convenience: 16.18
 * recorded that a window class name, a window's text and a registered
 * message are all atoms and that the table has never been
 * case-sensitive, and `window.c` was made to agree there. This is the
 * other half of the same statement.
 *
 * **THERE ARE TWO TABLES AND THEY ARE DIFFERENT THINGS.** A LOCAL atom
 * belongs to the program that made it and dies with it; a GLOBAL atom
 * is the system's and outlives every task that holds one, which is
 * exactly why DDE uses them. One implementation, two tables, and the
 * local one is swept when a task ends.
 *
 * **AN INTEGER ATOM IS NOT IN EITHER TABLE.** `MAKEINTATOM(n)` is the
 * number itself with the top bit clear, below 0xC000; a string atom is
 * 0xC000 or above. A caller passes one where a string atom would go and
 * every call has to tell them apart by value alone - which is what
 * makes the split at 0xC000 part of the interface rather than a choice.
 */

#define ATOM_FIRST     0xC000       /* below this, an atom IS a number */
#define ATOM_MAX       128          /* per table */
#define ATOM_LEN       64

typedef WORD ATOM;

ATOM atom_add(int global, const char *name);
ATOM atom_find(int global, const char *name);
ATOM atom_delete(int global, ATOM a);
UINT atom_name(int global, ATOM a, char *buf, int max);

/* The local table is the task's, so it goes when the task does - the
   rule this project has now recorded eight times. */
void atom_task_ended(int task);

int  atom_selftest(void);

#endif
