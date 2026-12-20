#ifndef WIN311_PE_H
#define WIN311_PE_H

/*
 * pe.h - a Win32 PE image, read and laid out (Win32s stage 1).
 *
 * The format only: no VFS, no selector and no allocation, so the host can
 * build it as le.c is built. The caller hands over the file and the memory
 * the program will see as its address space, and gets back the layout and
 * a walk of the imports. See win32.c for what runs it.
 */

#include "types.h"

struct pe_image {
    uint32_t base;              /* where the image asks to be           */
    uint32_t size;              /* SizeOfImage                          */
    uint32_t entry;             /* AddressOfEntryPoint, an RVA          */
    uint32_t stack;             /* SizeOfStackReserve                   */
    uint32_t headers;           /* SizeOfHeaders                        */
    uint16_t subsystem;         /* 2 a window program, 3 a console one  */
    uint16_t dll;               /* IMAGE_FILE_DLL                       */
    uint32_t import_rva, import_size;
    uint32_t reloc_rva, reloc_size;
    uint32_t export_rva, export_size;
    uint32_t rsrc_rva, rsrc_size;
    uint32_t sections;          /* file offset of the section table     */
    uint16_t nsect;
};

/*
 * Whether FILE is a 32-bit PE for the 386 and what it says about itself.
 * 0 when it is, -1 when it is not a PE at all, -2 when it is one this
 * loader refuses - pe_error says why.
 */
int pe_probe(const uint8_t *file, uint32_t len, struct pe_image *img);

/*
 * Lay the image out at program address AT in MEM, MEMSIZE bytes: headers,
 * every section zero-filled to its virtual size, and the base relocations
 * applied when AT is not where the image asked to be.
 */
int pe_load(const uint8_t *file, uint32_t len, const struct pe_image *img,
            uint8_t *mem, uint32_t memsize, uint32_t at);

/*
 * Every import, in order: RESOLVE is asked for each and writes the program
 * address the call should land on into *ADDR, answering 0, or -1 when it
 * has nothing - in which case the IAT slot is left as the file had it.
 * NAME is null for an import by ordinal. Returns the count unresolved, or
 * -1 when the table itself is broken.
 */
typedef int (*pe_resolve_fn)(void *ctx, const char *dll, const char *name,
                             uint32_t ordinal, uint32_t *addr);
int pe_imports(uint8_t *mem, uint32_t memsize, uint32_t at,
               const struct pe_image *img, pe_resolve_fn fn, void *ctx);

/*
 * An export of the image laid out at AT, by NAME or, when NAME is null,
 * by ORDINAL: its RVA into *RVA, answering 0, or -1 when there is no such
 * export. A forwarder - an RVA inside the export directory, naming
 * another module's function - is refused, which no Win32s module needs.
 */
int pe_export(const uint8_t *mem, uint32_t at, const struct pe_image *img,
              const char *name, uint32_t ordinal, uint32_t *rva);

/*
 * A resource of the image laid out at AT: a TYPE and a NAME, each a
 * number - TSTR or NSTR null - or a string, matched without regard to
 * case. The first language there is. Its data's RVA and size, answering
 * 0, or -1 when there is no such resource.
 */
int pe_resource(const uint8_t *mem, uint32_t at, const struct pe_image *img,
                uint32_t type, const char *tstr, uint32_t name, const char *nstr,
                uint32_t *rva, uint32_t *size);

/* The same, and the RVA of the resource's data entry - its RVA and size,
   which is what Windows NT's HRSRC was the address of. */
int pe_resource_leaf(const uint8_t *mem, uint32_t at, const struct pe_image *img,
                     uint32_t type, const char *tstr, uint32_t name, const char *nstr,
                     uint32_t *leaf, uint32_t *rva, uint32_t *size);

/*
 * The INDEX-th name a resource TYPE has: a number into *ID, or - *ID left
 * nought - a string into NAME. 0, or -1 when there are no more.
 */
int pe_res_name(const uint8_t *mem, uint32_t at, const struct pe_image *img,
                uint32_t type, const char *tstr, uint32_t index,
                uint32_t *id, char *name, int max);

const char *pe_error(void);

#endif
