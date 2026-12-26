/*
 * KernelExport.h - what ACPICA's platform header asks of the system it
 * runs on. Not Haiku's file: Mullion's stand-in for it.
 *
 * ACPICA picks a platform header by a predefined macro and stops on any
 * platform it does not know, and its files are kept byte-identical (see
 * src/acpica/NOTICE.md). Of the platforms it carries, Haiku's achaiku.h
 * is the one written for a kernel: _KERNEL_MODE, ACPICA's own object
 * cache, mutexes taken from the OS layer, and one include - this one -
 * for a handful of types. So ACPICA is compiled with __HAIKU__ defined
 * and finds this header, and that is the whole of the pretence.
 *
 * Two of the things achaiku.h asks for are taken back here. It wants the
 * system's C library and standard headers; this kernel has neither, so
 * ACPICA uses its own (utclib.c, utprint.c), with its names renamed by
 * the Makefile so that they do not meet the Wi-Fi port's memcpy.
 */

#ifndef MULLION_ACPICA_KERNELEXPORT_H
#define MULLION_ACPICA_KERNELEXPORT_H

#include <stdint.h>

#undef ACPI_USE_STANDARD_HEADERS
#undef ACPI_USE_SYSTEM_CLIBRARY

#define _KERNEL_MODE    1
#define B_HAIKU_64_BIT  1

typedef int64_t   int64;
typedef uint64_t  uint64;

/* ACPI_SEMAPHORE: an integer wide enough to hold a pointer, -1 meaning
   none (ACPI_SEMAPHORE_NULL). */
typedef intptr_t  sem_id;

/* ACPI_SPINLOCK is `spinlock *`, ACPI_CPU_FLAGS the interrupt flags. */
typedef int       spinlock;
typedef uint64_t  cpu_status;

/* ACPI_MUTEX is `struct mutex *`; the structure is osl.c's own. */
struct mutex;

#endif
