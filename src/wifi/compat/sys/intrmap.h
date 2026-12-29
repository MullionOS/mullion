/*
 * intrmap(9), which spreads a driver's queues over processors: here one
 * queue, because every MSI-X message goes to the first processor (msi.c)
 * and the stack runs there - igc(4) then asks for that one queue's
 * vector and its link vector, two of msi.c's eight. intrmap_cpu answers
 * NULL, which the glue's pci_intr_establish_cpu takes as "the one there
 * is".
 */
#ifndef MULLION_COMPAT_SYS_INTRMAP_H
#define MULLION_COMPAT_SYS_INTRMAP_H
#include "bsd.h"

#define INTRMAP_POWEROF2    (1 << 0)

struct cpu_info;
struct intrmap { unsigned int count; };

static inline struct intrmap *
intrmap_create(const struct device *dv, unsigned int nintrs,
    unsigned int maxintrs, unsigned int flags)
{
    static struct intrmap one = { 1 };

    (void)dv; (void)nintrs; (void)maxintrs; (void)flags;
    return &one;
}

static inline void intrmap_destroy(struct intrmap *im) { (void)im; }

static inline unsigned int intrmap_count(const struct intrmap *im)
{
    return im->count;
}

static inline struct cpu_info *
intrmap_cpu(const struct intrmap *im, unsigned int ring)
{
    (void)im; (void)ring;
    return (struct cpu_info *)0;
}

#endif
