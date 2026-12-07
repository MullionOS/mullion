#ifndef WIN311_WIN16SEG_H
#define WIN311_WIN16SEG_H

#include "types.h"
#include "ldt.h"
#include "seg.h"

/*
 * Turning a Win16 far pointer into something the kernel can read.
 *
 * This is the whole of what separates an entry point that can name its
 * implementation directly from one that needs a handler: a 1993 program
 * holds selector:offset, and a selector means nothing without the LDT
 * that describes it. Everything else about the call - the PASCAL order,
 * the retf size, the return in AX or DX:AX - the generated forwarder has
 * already dealt with by the time one of these runs.
 *
 * **A null far pointer is zero and must stay null.** Win16 uses one
 * constantly for an optional argument - InvalidateRect with no rectangle
 * means the whole window - so a conversion that turned 0 into some
 * reachable address would silently change what the call means. Zero in,
 * zero out; anything else that is unreachable is also null, and the
 * caller says so rather than dereferencing it.
 */
static inline void *w16_ptr(DWORD fp)
{
    uint16_t sel = (uint16_t)(fp >> 16);
    uint16_t off = (uint16_t)fp;
    uint32_t flat;

    if (!fp) return NULL;

    flat = ldt_flat(sel, off);
    if (!flat) return NULL;

    return seg_pointer(flat);
}

#endif
