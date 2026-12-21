#ifndef LDT_H
#define LDT_H

#include "types.h"
#include "seg.h"

/*
 * The LDT and the selector allocator.
 *
 * Allocation is in 64K tiles from the start, because that is what a
 * segmented 16-bit address space needs and because retrofitting it later is
 * miserable (decision 4). A block larger than 64K gets consecutive
 * descriptors, each covering the next 64K of the same allocation, so that
 * 16-bit code can walk it by adding 8 to the selector - which is exactly
 * what GlobalAlloc's callers did with huge blocks.
 */

#define LDT_ENTRIES   8192   /* the processor's own ceiling: Word 6 and OLE 2 need hundreds */
#define TILE_SIZE     0x10000u

void     ldt_init(void);

/*
 * Describe an existing flat block with as many tiles as it needs, and
 * return the selector of the first. Returns 0 when there is no room.
 */
uint16_t ldt_alloc(uint32_t base, uint32_t bytes, int code);

/* The same, without granting ring 3 access to the memory. Only the
   tiling self-test wants it: see ldt.c. */
uint16_t ldt_alloc_raw(uint32_t base, uint32_t bytes, int code);
void     ldt_free(uint16_t sel);

/* 32-bit descriptors for a DOS extender's program - see ldt.c. */
uint16_t ldt_alloc32(uint32_t base, uint32_t bytes, int code);
uint16_t ldt_alloc_desc(void);
int      ldt_set_desc(uint16_t sel, uint32_t base, uint32_t bytes, int code);
/* Repoint a one-tile selector at other memory, keeping the selector. */
int      ldt_move(uint16_t sel, uint32_t base, uint32_t bytes);
int      ldt_set16(uint16_t sel, uint32_t base, uint32_t bytes, int code);

/* The flat address a far pointer refers to, or 0 if the selector is not
   one of ours. seg:off is packed the Win16 way: selector in the high word. */
uint32_t ldt_flat(uint16_t sel, uint16_t off);
uint32_t ldt_base(uint16_t sel);
uint32_t ldt_limit(uint16_t sel);

/* A descriptor's eight bytes as the processor reads them, and written
   back - for DPMI's 000Bh and 000Ch. The write refuses anything but a
   present ring 3 code or data descriptor that is not 64-bit. */
int      ldt_get_raw(uint16_t sel, uint8_t out[8]);
int      ldt_set_raw(uint16_t sel, const uint8_t in[8]);

/* Whether a selector names a descriptor this kernel allocated. */
int      ldt_valid(uint16_t sel);
int      ldt_is_code(uint16_t sel);

/* Checks the 64K tiling maths at boot; see the note in ldt.c. */
void     ldt_selftest(void);

/* That the identity map denies ring 3 what no selector covers. */
void     ldt_guard_selftest(void);

int      ldt_used(void);

#endif
