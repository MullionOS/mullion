#ifndef IO_H
#define IO_H

#include "types.h"

static inline void outb(uint16_t port, uint8_t val)
{
    __asm__ volatile ("outb %0, %1" :: "a"(val), "Nd"(port));
}

static inline uint8_t inb(uint16_t port)
{
    uint8_t r;
    __asm__ volatile ("inb %1, %0" : "=a"(r) : "Nd"(port));
    return r;
}

/* Word-width port access, which is how a PIO disk transfer moves data. */
static inline uint16_t inw(uint16_t port)
{
    uint16_t v;
    __asm__ volatile ("inw %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

static inline void outw(uint16_t port, uint16_t v)
{
    __asm__ volatile ("outw %0, %1" :: "a"(v), "Nd"(port));
}

/* A write to the unused POST diagnostic port is the traditional way to
   spend one bus cycle letting a slow device notice the previous one. */
/* Thirty-two bits at a time, which PCI configuration space needs: its
   address and data ports are both dword-wide and a narrower access
   reads the wrong part of the answer. */
static inline uint32_t inl(uint16_t port)
{
    uint32_t v;
    __asm__ volatile ("inl %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

static inline void outl(uint16_t port, uint32_t v)
{
    __asm__ volatile ("outl %0, %1" :: "a"(v), "Nd"(port));
}

static inline void io_wait(void)
{
    outb(0x80, 0);
}

/* Save-and-disable / restore, so a critical section nests correctly instead
   of unconditionally re-enabling interrupts on the way out. */
static inline uint64_t irq_save(void)
{
    uint64_t flags;
    __asm__ volatile ("pushfq; popq %0; cli" : "=r"(flags) :: "memory");
    return flags;
}

static inline void irq_restore(uint64_t flags)
{
    __asm__ volatile ("pushq %0; popfq" :: "r"(flags) : "memory", "cc");
}

#endif
