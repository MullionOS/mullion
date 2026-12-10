#ifndef NELOAD_H
#define NELOAD_H

#include "types.h"

/*
 * The in-kernel NE loader.
 *
 * tools/ne.c reads the same format and is the reference for the parsing;
 * this is the half that has to be right rather than merely careful, because
 * it hands the result to the processor. Everything is bounds-checked
 * against the image the same way, because a malformed module should be
 * refused with a reason rather than crash the machine.
 */

/*
 * **MEASURED RATHER THAN CHOSEN**, which is the difference between a
 * ceiling and a guess. It was 16, and WINTUTOR.EXE has 22 - so the
 * loader refused a shipped application for a number somebody picked.
 *
 * Asked of the whole distribution, the answer is 102: WINHELP.EXE, with
 * WRITE at 84 and SCHDPLUS at 93 behind it. 128 is the next round
 * number above what exists, and the cost of being generous is one array
 * in a structure there are eight of.
 *
 * Third instance of the shape - DLG_ITEM_MAX was 32 against a 35-control
 * dialog in 16.17, and a window's text was 128 against a 130-character
 * message box in 16.19. **A limit chosen here is not a measurement**, and
 * the way to tell them apart is to ask the binaries.
 *
 * **AND THEN OFFICE 4.2 ASKED**: WINWORD.EXE has 235 segments and
 * EXCEL.EXE 245, so 128 refused Word at the loader. 512 is the round
 * number above those, and WinExec keeps its modules off the stack for
 * it.
 */
#define NE_MAX_SEGMENTS 512

struct ne_segment {
    uint32_t file_off;
    uint32_t file_len;
    uint16_t flags;
    uint32_t alloc;
    uint8_t *mem;
    uint16_t sel;
    uint8_t  global;    /* a global block, placed by the module's own loader */
};

struct ne_module {
    const uint8_t *image;
    uint32_t       size;
    uint32_t       hdr;                 /* file offset of the NE header */

    int            nsegments;
    struct ne_segment seg[NE_MAX_SEGMENTS];

    int            dgroup;              /* 1-based, 0 if none */
    uint16_t       heap_base;           /* where DGROUP's local heap starts */
    uint16_t       heap_top;            /* and the highest it may ever reach */
    uint16_t       cs, ip;
    uint16_t       ss, sp;
    uint16_t       heap, stack;
    uint16_t       default_sp;          /* the stack area's top, data | stack | heap */
    uint16_t       stub_sel;            /* a resource-only library's instance */
    uint8_t       *stub_mem;

    /*
     * **A LIBRARY, WHICH IS TWO DIFFERENCES AND NOT A SECOND LOADER.**
     * Read from the header's module type rather than from the file's
     * name, because a file called something.DLL that is an application
     * is an application - see nedll.c, which refuses one.
     */
    int            is_dll;

    char           name[16];

    /* A self-loading module's database, the in-memory header its own
       loader reads - see selfload.c. */
    uint16_t       db_sel;
    uint8_t       *db_mem;
};

/* Segment flags, as the format defines them. */
#define NESEG_DATA        0x0001
#define NESEG_MOVEABLE    0x0010
#define NESEG_PRELOAD     0x0040
#define NESEG_RELOCINFO   0x0100
#define NESEG_DISCARDABLE 0x1000

int   ne_load(struct ne_module *m, const uint8_t *image, uint32_t size);

/* The DGROUP an application's code selector runs with, or 0 for code
   that brings its own - a library's, or the kernel's. */
uint16_t ne_code_ds(uint16_t code_sel);
/* A self-loading module's own loader, run once its first segment is in
   place - see selfload.c. 0 when there is nothing to do or it finished. */
int ne_selfload(struct ne_module *m, const char *path);
void ne_patch_code(struct ne_module *m, int segno);
/* Run a loaded module as task `task` - see task.h - and return what it
   left in DX:AX. */
DWORD ne_run(struct ne_module *m, int task);

/* How many tasks are running. GetNumTasks is the caller. */
int   ne_running(void);

/*
 * Give back everything ne_load took: the segments, their selectors, the
 * local heap slot and the resource table entry. Called once the task has
 * ended - which is a different thing from discarding a segment of a
 * module that is still running, and that is still not coming.
 */
void  ne_unload(struct ne_module *m);

/*
 * An ordinal turned into the far address its entry table names, and a
 * name turned into an ordinal. Both are what a library's exports ARE:
 * the entry table is the single place that records where an exported
 * function currently lives, which is the indirection 16.3 implemented
 * for internal calls and this is the same walk reached from outside.
 */
DWORD    ne_entry_addr(struct ne_module *m, uint16_t ordinal);
uint16_t ne_export_ordinal(struct ne_module *m, const char *name);

#endif
