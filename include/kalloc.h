#ifndef KALLOC_H
#define KALLOC_H

#include "types.h"

/*
 * The kernel heap. Not Win16's GlobalAlloc: this is our own storage, for
 * things like bitmap bits and object tables, and it hands back flat 32-bit
 * pointers. GlobalAlloc with its movable, discardable, selector-tiled
 * blocks is a different allocator that lives on top of the LDT and arrives
 * with milestone 6.
 */

void   kalloc_init(void);
void  *kalloc(size_t n);

/*
 * Memory below 4GB, for anything a segment descriptor will point at. A
 * segment base is 32 bits in every processor mode, so a module segment
 * that landed higher could not be described at all. Everything the NE
 * loader allocates comes through here; nothing else needs to.
 */
void  *kalloc_low(size_t n);

void   kfree(void *p);

size_t kalloc_used(void);
size_t kalloc_total(void);

/* What is left of the LOW arena, which is the only memory a Win16
   selector can describe and therefore the only kind GetFreeSpace can
   honestly answer about. */
size_t kalloc_low_free(void);

/* Walk the low arena; nonzero, and one report, when it is broken. An
   instrument for finding which call corrupted it - see kalloc.c. */
int    kalloc_check(const char *where);

#endif
