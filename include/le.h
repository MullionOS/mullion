#ifndef WIN311_LE_H
#define WIN311_LE_H

#include "types.h"

/*
 * The LE executable format a 32-bit DOS extender's program is linked as -
 * milestone 18.3. See le.c. Nothing here knows about a VFS, a selector or
 * a running program: it is handed the file's bytes and a block of memory
 * standing for the program's address space, which is what lets it be
 * checked against a file the way riff.c is.
 */

#define LE_MAX_OBJECTS 16

struct le_object {
    uint32_t vsize;             /* bytes in memory, bss included          */
    uint32_t base;              /* where it was loaded, as the program
                                   sees addresses                          */
    uint32_t flags;
    int      code;              /* executable, so a selector fixup to it
                                   is the code selector                    */
    int      big;               /* 32-bit; a 16-bit object is an alias   */
};

struct le_image {
    uint32_t le;                /* offset of the LE header in the file    */
    uint32_t inner;             /* where the linked image began, which the
                                   data-page offset is relative to         */
    int      nobj;
    struct le_object obj[LE_MAX_OBJECTS];
    uint32_t eip, esp;          /* entry and stack, program addresses     */
    uint32_t end;               /* first address past the last object     */
    int      fixups;
};

/*
 * Find the LE in a bound executable - DOS/4GW puts a real-mode stub and a
 * chain of its own images in front - and read its object table. 0 or -1.
 */
int le_probe(const uint8_t *file, uint32_t len, struct le_image *img);

/*
 * Load every object at `at` + its link base in a program address space
 * whose address 0 is `mem`, `memlen` long, zero its bss and apply every
 * fixup. A selector fixup is given `code_sel` or `data_sel`. 0 or -1.
 */
int le_load(const uint8_t *file, uint32_t len, struct le_image *img,
            uint8_t *mem, uint32_t memlen, uint32_t at,
            uint16_t code_sel, uint16_t data_sel);

#endif
