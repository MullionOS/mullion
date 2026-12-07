/*
 * OpenBSD's reference count, which iwm uses to wait for its own tasks
 * before it stops the card.
 *
 * Every task here runs to completion on the one Wi-Fi thread, so by the
 * time refcnt_finalize runs nothing else can be holding a reference:
 * iwm_stop deletes its queued tasks first, and the one task that calls
 * it, init_task, is queued without taking one. So finalize drops the
 * initial reference and says so if anything is left, rather than
 * sleeping for a wakeup no other thread could send.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#ifndef WIFI_SYS_REFCNT_H
#define WIFI_SYS_REFCNT_H
#include "bsd.h"

struct refcnt {
    unsigned int r_refs;
};

static inline void refcnt_init(struct refcnt *r)  { r->r_refs = 1; }
static inline void refcnt_take(struct refcnt *r)  { r->r_refs++; }
static inline int  refcnt_rele(struct refcnt *r)  { return --r->r_refs == 0; }
static inline void refcnt_rele_wake(struct refcnt *r)
{
    if (refcnt_rele(r)) wakeup(r);
}
static inline void refcnt_finalize(struct refcnt *r, const char *why)
{
    if (--r->r_refs != 0)
        printf("refcnt %s: %u references outstanding\n", why, r->r_refs);
    r->r_refs = 0;
}

#endif
