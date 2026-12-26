/*
 * osl.c - ACPICA's OS services layer for Mullion, milestone 40.
 *
 * ACPICA asks an operating system for a fixed set of AcpiOs functions -
 * memory, locks, ports, PCI configuration, time, output - and this is
 * that set. It is compiled against ACPICA's headers alone and reaches the
 * kernel only through include/acpibridge.h (src/kernel/acpibridge.c),
 * because the two sets of headers cannot meet in one file.
 *
 * What it rests on, stated once: ACPICA runs on the first processor,
 * under the kernel lock (37.2), so its locks here keep out an interrupt
 * on the same processor and nothing else needs to. Its mutexes and
 * semaphores are counts that a waiter yields round, because with one
 * caller at a time they are only ever contended by ACPICA re-entering
 * itself, which its own code already orders.
 *
 * Work ACPICA defers (AcpiOsExecute) - a GPE's method, a Notify - goes
 * to a kernel thread of its own, because the SCI that finds it is an
 * interrupt and AML may sleep; before there is a scheduler it runs at
 * once.
 */

#include "acpi.h"
#include "acclib.h"
#include "acpibridge.h"

/* ---- start and stop ------------------------------------------------ */

ACPI_STATUS AcpiOsInitialize(void) { return AE_OK; }
ACPI_STATUS AcpiOsTerminate(void)  { return AE_OK; }

ACPI_PHYSICAL_ADDRESS AcpiOsGetRootPointer(void)
{
    return (ACPI_PHYSICAL_ADDRESS)acb_rsdp_phys();
}

ACPI_STATUS AcpiOsPredefinedOverride(const ACPI_PREDEFINED_NAMES *InitVal,
                                     ACPI_STRING *NewVal)
{
    (void)InitVal;
    *NewVal = NULL;
    return AE_OK;
}

ACPI_STATUS AcpiOsTableOverride(ACPI_TABLE_HEADER *ExistingTable,
                                ACPI_TABLE_HEADER **NewTable)
{
    (void)ExistingTable;
    *NewTable = NULL;
    return AE_OK;
}

ACPI_STATUS AcpiOsPhysicalTableOverride(ACPI_TABLE_HEADER *ExistingTable,
                                        ACPI_PHYSICAL_ADDRESS *NewAddress,
                                        UINT32 *NewTableLength)
{
    (void)ExistingTable;
    *NewAddress = 0;
    *NewTableLength = 0;
    return AE_OK;
}

/* ---- memory ------------------------------------------------------- */

void *AcpiOsAllocate(ACPI_SIZE Size) { return acb_alloc(Size); }
void  AcpiOsFree(void *Memory)       { if (Memory) acb_free(Memory); }

void *AcpiOsMapMemory(ACPI_PHYSICAL_ADDRESS Where, ACPI_SIZE Length)
{
    return acb_map(Where, Length);
}

/* The direct map is permanent, and so is what vm_mmio maps. */
void AcpiOsUnmapMemory(void *LogicalAddress, ACPI_SIZE Size)
{
    (void)LogicalAddress;
    (void)Size;
}

ACPI_STATUS AcpiOsGetPhysicalAddress(void *LogicalAddress,
                                     ACPI_PHYSICAL_ADDRESS *PhysicalAddress)
{
    if (!LogicalAddress || !PhysicalAddress) return AE_BAD_PARAMETER;
    *PhysicalAddress = acb_virt_to_phys(LogicalAddress);
    return AE_OK;
}

ACPI_STATUS AcpiOsReadMemory(ACPI_PHYSICAL_ADDRESS Address, UINT64 *Value,
                             UINT32 Width)
{
    volatile void *p = acb_map(Address, Width / 8);

    switch (Width) {
    case 8:  *Value = *(volatile UINT8 *)p;  break;
    case 16: *Value = *(volatile UINT16 *)p; break;
    case 32: *Value = *(volatile UINT32 *)p; break;
    case 64: *Value = *(volatile UINT64 *)p; break;
    default: return AE_BAD_PARAMETER;
    }
    return AE_OK;
}

ACPI_STATUS AcpiOsWriteMemory(ACPI_PHYSICAL_ADDRESS Address, UINT64 Value,
                              UINT32 Width)
{
    volatile void *p = acb_map(Address, Width / 8);

    switch (Width) {
    case 8:  *(volatile UINT8 *)p  = (UINT8)Value;  break;
    case 16: *(volatile UINT16 *)p = (UINT16)Value; break;
    case 32: *(volatile UINT32 *)p = (UINT32)Value; break;
    case 64: *(volatile UINT64 *)p = Value;         break;
    default: return AE_BAD_PARAMETER;
    }
    return AE_OK;
}

/* ---- ports and PCI ------------------------------------------------ */

ACPI_STATUS AcpiOsReadPort(ACPI_IO_ADDRESS Address, UINT32 *Value,
                           UINT32 Width)
{
    if (Width != 8 && Width != 16 && Width != 32) return AE_BAD_PARAMETER;
    *Value = acb_port_read((UINT16)Address, (int)Width);
    return AE_OK;
}

ACPI_STATUS AcpiOsWritePort(ACPI_IO_ADDRESS Address, UINT32 Value,
                            UINT32 Width)
{
    if (Width != 8 && Width != 16 && Width != 32) return AE_BAD_PARAMETER;
    acb_port_write((UINT16)Address, Value, (int)Width);
    return AE_OK;
}

ACPI_STATUS AcpiOsReadPciConfiguration(ACPI_PCI_ID *PciId, UINT32 Reg,
                                       UINT64 *Value, UINT32 Width)
{
    unsigned long long v;

    if (PciId->Segment) return AE_SUPPORT;
    if (acb_pci_read(PciId->Bus, PciId->Device, PciId->Function,
                     (int)Reg, (int)Width, &v)) return AE_BAD_PARAMETER;
    *Value = v;
    return AE_OK;
}

ACPI_STATUS AcpiOsWritePciConfiguration(ACPI_PCI_ID *PciId, UINT32 Reg,
                                        UINT64 Value, UINT32 Width)
{
    if (PciId->Segment) return AE_SUPPORT;
    return acb_pci_write(PciId->Bus, PciId->Device, PciId->Function,
                         (int)Reg, (int)Width, Value) ? AE_BAD_PARAMETER
                                                      : AE_OK;
}

/* ---- locks, semaphores, mutexes ----------------------------------- */

ACPI_STATUS AcpiOsCreateLock(ACPI_SPINLOCK *OutHandle)
{
    spinlock *l = acb_alloc(sizeof *l);

    if (!l) return AE_NO_MEMORY;
    *l = 0;
    *OutHandle = l;
    return AE_OK;
}

void AcpiOsDeleteLock(ACPI_SPINLOCK Handle) { acb_free(Handle); }

ACPI_CPU_FLAGS AcpiOsAcquireLock(ACPI_SPINLOCK Handle)
{
    (void)Handle;
    return acb_irq_save();
}

void AcpiOsReleaseLock(ACPI_SPINLOCK Handle, ACPI_CPU_FLAGS Flags)
{
    (void)Handle;
    acb_irq_restore(Flags);
}

struct sem {
    UINT32 units;
    UINT32 max;
};

/* Take `units` from *have, waiting up to `timeout` milliseconds - 0 is
   "do not wait", ACPI_WAIT_FOREVER is what it says. */
static ACPI_STATUS take(UINT32 *have, UINT32 units, UINT16 timeout)
{
    UINT64 t0 = acb_ms();

    for (;;) {
        UINT64 fl = acb_irq_save();

        if (*have >= units) {
            *have -= units;
            acb_irq_restore(fl);
            return AE_OK;
        }
        acb_irq_restore(fl);
        if (!timeout) return AE_TIME;
        if (timeout != ACPI_WAIT_FOREVER && acb_ms() - t0 >= timeout)
            return AE_TIME;
        acb_yield();
    }
}

ACPI_STATUS AcpiOsCreateSemaphore(UINT32 MaxUnits, UINT32 InitialUnits,
                                  ACPI_SEMAPHORE *OutHandle)
{
    struct sem *s = acb_alloc(sizeof *s);

    if (!s) return AE_NO_MEMORY;
    s->units = InitialUnits;
    s->max = MaxUnits;
    *OutHandle = (ACPI_SEMAPHORE)(intptr_t)s;
    return AE_OK;
}

ACPI_STATUS AcpiOsDeleteSemaphore(ACPI_SEMAPHORE Handle)
{
    if (Handle == ACPI_SEMAPHORE_NULL) return AE_BAD_PARAMETER;
    acb_free((void *)(intptr_t)Handle);
    return AE_OK;
}

ACPI_STATUS AcpiOsWaitSemaphore(ACPI_SEMAPHORE Handle, UINT32 Units,
                                UINT16 Timeout)
{
    struct sem *s = (struct sem *)(intptr_t)Handle;

    if (Handle == ACPI_SEMAPHORE_NULL) return AE_BAD_PARAMETER;
    return take(&s->units, Units, Timeout);
}

ACPI_STATUS AcpiOsSignalSemaphore(ACPI_SEMAPHORE Handle, UINT32 Units)
{
    struct sem *s = (struct sem *)(intptr_t)Handle;
    UINT64 fl;

    if (Handle == ACPI_SEMAPHORE_NULL) return AE_BAD_PARAMETER;
    fl = acb_irq_save();
    s->units += Units;
    if (s->max && s->units > s->max) s->units = s->max;
    acb_irq_restore(fl);
    return AE_OK;
}

struct mutex {
    UINT32 free;
};

ACPI_STATUS AcpiOsCreateMutex(ACPI_MUTEX *OutHandle)
{
    struct mutex *m = acb_alloc(sizeof *m);

    if (!m) return AE_NO_MEMORY;
    m->free = 1;
    *OutHandle = m;
    return AE_OK;
}

void AcpiOsDeleteMutex(ACPI_MUTEX Handle) { acb_free(Handle); }

ACPI_STATUS AcpiOsAcquireMutex(ACPI_MUTEX Handle, UINT16 Timeout)
{
    return take(&Handle->free, 1, Timeout);
}

void AcpiOsReleaseMutex(ACPI_MUTEX Handle)
{
    UINT64 fl = acb_irq_save();
    Handle->free = 1;
    acb_irq_restore(fl);
}

/*
 * The firmware's Global Lock, shared with whatever runs in SMM: the
 * algorithm is the one the ACPI specification gives (5.2.10.1). Bit 1 is
 * Owned and bit 0 Pending; taking it sets Owned, or Pending if it was
 * already owned, and the answer is whether we own it. achaiku.h's macros
 * want non-zero for "acquired" and, on release, whether Pending was set.
 */
int AcpiOsAcquireGlobalLock(volatile uint32_t *lock)
{
    uint32_t old, new;

    do {
        old = *lock;
        new = ((old & ~3u) | 2u) | ((old >> 1) & 1u);
    } while (!__sync_bool_compare_and_swap(lock, old, new));
    return (new & 3u) == 2u;
}

int AcpiOsReleaseGlobalLock(volatile uint32_t *lock)
{
    uint32_t old, new;

    do {
        old = *lock;
        new = old & ~3u;
    } while (!__sync_bool_compare_and_swap(lock, old, new));
    return (int)(old & 1u);
}

/* ---- interrupts, threads, time ------------------------------------ */

ACPI_STATUS AcpiOsInstallInterruptHandler(UINT32 InterruptNumber,
                                          ACPI_OSD_HANDLER ServiceRoutine,
                                          void *Context)
{
    return acb_irq_install(InterruptNumber, ServiceRoutine, Context)
           ? AE_ALREADY_EXISTS : AE_OK;
}

ACPI_STATUS AcpiOsRemoveInterruptHandler(UINT32 InterruptNumber,
                                         ACPI_OSD_HANDLER ServiceRoutine)
{
    (void)ServiceRoutine;
    acb_irq_remove(InterruptNumber);
    return AE_OK;
}

ACPI_THREAD_ID AcpiOsGetThreadId(void)
{
    return (ACPI_THREAD_ID)acb_thread_id();
}

ACPI_STATUS AcpiOsExecute(ACPI_EXECUTE_TYPE Type,
                          ACPI_OSD_EXEC_CALLBACK Function, void *Context)
{
    (void)Type;
    return acb_defer(Function, Context) ? AE_NO_MEMORY : AE_OK;
}

void AcpiOsWaitEventsComplete(void) { acb_defer_wait(); }

void AcpiOsSleep(UINT64 Milliseconds)  { acb_sleep_ms(Milliseconds); }
void AcpiOsStall(UINT32 Microseconds)  { acb_stall_us(Microseconds); }

/* In hundreds of nanoseconds; a millisecond's resolution is what the
   kernel's clock has, and AML's Timer asks only that it moves. */
UINT64 AcpiOsGetTimer(void) { return acb_ms() * 10000u; }

ACPI_STATUS AcpiOsSignal(UINT32 Function, void *Info)
{
    (void)Info;
    if (Function == ACPI_SIGNAL_FATAL)
        AcpiOsPrintf("the firmware's AML signalled a fatal error\n");
    return AE_OK;
}

ACPI_STATUS AcpiOsEnterSleep(UINT8 SleepState, UINT32 RegaValue,
                             UINT32 RegbValue)
{
    (void)SleepState;
    (void)RegaValue;
    (void)RegbValue;
    return AE_OK;
}

/* ---- output ------------------------------------------------------- */

/* ACPICA prints in pieces; the log wants whole lines, each marked. */
static char g_line[240];
static int  g_len;

static void flush_line(void)
{
    char out[sizeof g_line + 16];
    int i = 0, k;

    for (k = 0; "acpica: "[k]; k++) out[i++] = "acpica: "[k];
    for (k = 0; k < g_len; k++) out[i++] = g_line[k];
    out[i++] = '\n';
    out[i] = 0;
    acb_print(out);
    g_len = 0;
}

void AcpiOsVprintf(const char *Format, va_list Args)
{
    char buf[256];
    int i;

    vsnprintf(buf, sizeof buf, Format, Args);
    for (i = 0; buf[i]; i++) {
        if (buf[i] == '\n') { flush_line(); continue; }
        if (g_len == (int)sizeof g_line) flush_line();
        g_line[g_len++] = buf[i];
    }
}

void ACPI_INTERNAL_VAR_XFACE AcpiOsPrintf(const char *Format, ...)
{
    va_list ap;

    va_start(ap, Format);
    AcpiOsVprintf(Format, ap);
    va_end(ap);
}

void AcpiOsRedirectOutput(void *Destination) { (void)Destination; }
