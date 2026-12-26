/*
 * mullion.c - ACPICA, started: milestone 40's first step.
 *
 * ACPICA is loaded and its namespace walked: the subsystem initialised,
 * the tables found from the RSDP and listed, the DSDT and every SSDT
 * parsed into the namespace - which runs the tables' module-level AML -
 * and every Device object named, with its hardware id. Nothing more:
 * ACPI mode is not switched on, so the firmware keeps the power button
 * and there is no SCI to take; no _INI runs; no driver is bound. Those
 * are the next steps, and they change what the machine does where this
 * one only reads.
 *
 * Run on a self-test boot. The check is that the devices every PC's
 * firmware describes are there to be found - the PCI root bridge, the
 * keyboard and mouse controller, the real-time clock - by hardware id or
 * by compatible id, because a q35 root is PNP0A08 compatible with
 * PNP0A03. Compiled against ACPICA's headers; the kernel calls it through
 * include/acpibridge.h.
 */

#include "acpi.h"
#include "acclib.h"
#include "acpibridge.h"

static const struct {
    const char *id;
    const char *what;
} g_want[] = {
    { "PNP0A03", "the PCI root bridge" },
    { "PNP0303", "the keyboard"        },
    { "PNP0F13", "the PS/2 mouse"      },
    { "PNP0B00", "the real-time clock" },
};
#define WANT (int)(sizeof g_want / sizeof g_want[0])

static int g_devices, g_named, g_seen[WANT];

static void match(const char *id)
{
    int i;

    for (i = 0; i < WANT; i++)
        if (!strcmp(id, g_want[i].id)) g_seen[i] = 1;
}

static ACPI_STATUS one_device(ACPI_HANDLE h, UINT32 level, void *ctx,
                              void **ret)
{
    ACPI_DEVICE_INFO *info = NULL;
    ACPI_BUFFER path = { ACPI_ALLOCATE_BUFFER, NULL };
    const char *hid = "";
    UINT32 i;

    (void)level; (void)ctx; (void)ret;
    g_devices++;

    if (ACPI_SUCCESS(AcpiGetObjectInfo(h, &info)) && info) {
        if (info->Valid & ACPI_VALID_HID) {
            hid = info->HardwareId.String;
            match(hid);
        }
        if (info->Valid & ACPI_VALID_CID)
            for (i = 0; i < info->CompatibleIdList.Count; i++)
                match(info->CompatibleIdList.Ids[i].String);
    }

    /* The first sixty named devices into the log: what a real machine's
       firmware describes is the point of running this on one. */
    if (g_named < 60 && ACPI_SUCCESS(AcpiGetName(h, ACPI_FULL_PATHNAME,
                                                  &path))) {
        AcpiOsPrintf("device %s%s%s\n", (char *)path.Pointer,
                     hid[0] ? " " : "", hid);
        g_named++;
    }
    if (path.Pointer) AcpiOsFree(path.Pointer);
    if (info) AcpiOsFree(info);
    return AE_OK;
}

/* ---- ACPI mode, the SCI and deferred work ------------------------- */

static volatile int g_ran, g_ran_on_worker;

static void tick(void *ctx)
{
    (void)ctx;
    g_ran++;
    if (AcpiOsGetThreadId() == (ACPI_THREAD_ID)acb_worker_id())
        g_ran_on_worker++;
}

/* The power button is a fixed event: its handler is called from the SCI,
   in the interrupt, so it only counts and hands the saying of it to the
   worker - which is the path a GPE's method takes as well. */
static volatile UINT32 g_presses;

static void pb_report(void *ctx)
{
    (void)ctx;
    AcpiOsPrintf("the power button, pressed %u time%s, %u SCI%s so far\n",
                 g_presses, g_presses == 1 ? "" : "s",
                 (UINT32)acb_sci_count(), acb_sci_count() == 1 ? "" : "s");
}

static UINT32 power_button(void *ctx)
{
    (void)ctx;
    g_presses++;
    AcpiOsExecute(OSL_NOTIFY_HANDLER, pb_report, NULL);
    return ACPI_INTERRUPT_HANDLED;
}

/*
 * The second stage: switch the firmware into ACPI mode, which hands the
 * SCI to the operating system, run every device's _INI, arm the GPEs that
 * have methods, and arm the power button. Seven bits, each one thing a
 * later step stands on; a failure says which.
 */
/* The SCI's trigger, from the MADT's interrupt source override for it if
   there is one; level otherwise, which is the specification's default. */
static void sci_trigger(void)
{
    ACPI_TABLE_HEADER *t;
    UINT8 *p, *end;
    int level = 1;

    if (ACPI_SUCCESS(AcpiGetTable(ACPI_SIG_MADT, 1, &t))) {
        p = (UINT8 *)t + sizeof(ACPI_TABLE_MADT);
        end = (UINT8 *)t + t->Length;
        while (p + sizeof(ACPI_SUBTABLE_HEADER) <= end) {
            ACPI_SUBTABLE_HEADER *h = (ACPI_SUBTABLE_HEADER *)p;
            if (h->Length < sizeof *h) break;
            if (h->Type == ACPI_MADT_TYPE_INTERRUPT_OVERRIDE &&
                p + sizeof(ACPI_MADT_INTERRUPT_OVERRIDE) <= end) {
                ACPI_MADT_INTERRUPT_OVERRIDE *o =
                    (ACPI_MADT_INTERRUPT_OVERRIDE *)p;
                if (o->SourceIrq == AcpiGbl_FADT.SciInterrupt &&
                    (o->IntiFlags & ACPI_MADT_TRIGGER_MASK) ==
                        ACPI_MADT_TRIGGER_EDGE)
                    level = 0;
            }
            p += h->Length;
        }
    }
    acb_sci_trigger(level);
}

static void events_selftest(void)
{
    static const char *const what[] = {
        "the worker thread", "ACPI mode", "the objects' _INI",
        "SCI_EN", "the SCI handler, level-triggered", "the power button",
        "three deferred calls on the worker",
    };
    ACPI_EVENT_STATUS st = 0;
    UINT32 sci_en = 0;
    unsigned bits = 0, i;

    if (!acb_worker_start()) bits |= 1u << 0;
    sci_trigger();
    if (ACPI_SUCCESS(AcpiEnableSubsystem(ACPI_FULL_INITIALIZATION)))
        bits |= 1u << 1;
    if (ACPI_SUCCESS(AcpiInitializeObjects(ACPI_FULL_INITIALIZATION)))
        bits |= 1u << 2;
    AcpiUpdateAllGpes();

    /* A hardware-reduced machine has no SCI_EN: it is always in ACPI
       mode, and has no fixed power button either. */
    if (AcpiGbl_ReducedHardware ||
        (ACPI_SUCCESS(AcpiReadBitRegister(ACPI_BITREG_SCI_ENABLE, &sci_en))
         && sci_en))
        bits |= 1u << 3;
    if (acb_sci_irq() == (int)AcpiGbl_FADT.SciInterrupt && acb_sci_level())
        bits |= 1u << 4;
    if (AcpiGbl_ReducedHardware ||
        (ACPI_SUCCESS(AcpiInstallFixedEventHandler(ACPI_EVENT_POWER_BUTTON,
                                                   power_button, NULL)) &&
         ACPI_SUCCESS(AcpiGetEventStatus(ACPI_EVENT_POWER_BUTTON, &st)) &&
         (st & ACPI_EVENT_FLAG_ENABLED)))
        bits |= 1u << 5;

    for (i = 0; i < 3; i++) AcpiOsExecute(OSL_GPE_HANDLER, tick, NULL);
    AcpiOsWaitEventsComplete();
    if (g_ran == 3 && g_ran_on_worker == 3) bits |= 1u << 6;

    for (i = 0; i < 7; i++)
        if (!(bits & (1u << i))) AcpiOsPrintf("events: %s WRONG\n", what[i]);
    AcpiOsPrintf("events selftest %s, %u of 127, ACPI mode %s, SCI on irq %d,"
                 " %d of 3 deferred calls on the worker\n",
                 bits == 127 ? "OK" : "WRONG", bits,
                 sci_en || AcpiGbl_ReducedHardware ? "on" : "off",
                 acb_sci_irq(), g_ran_on_worker);
}

void acpica_selftest(void)
{
    ACPI_TABLE_HEADER *t;
    ACPI_STATUS s;
    char sigs[200];
    UINT32 i;
    int n = 0, k, found = 0;

    if (!acb_rsdp_phys()) {
        AcpiOsPrintf("selftest not run, no RSDP\n");
        return;
    }
    s = AcpiInitializeSubsystem();
    if (ACPI_SUCCESS(s)) s = AcpiInitializeTables(NULL, 16, FALSE);
    if (ACPI_SUCCESS(s)) s = AcpiLoadTables();
    if (ACPI_FAILURE(s)) {
        AcpiOsPrintf("selftest WRONG, %s\n", AcpiFormatException(s));
        return;
    }

    for (i = 0; ACPI_SUCCESS(AcpiGetTableByIndex(i, &t)) && n < 190; i++) {
        if (n) sigs[n++] = ' ';
        for (k = 0; k < 4; k++) sigs[n++] = t->Signature[k];
    }
    sigs[n] = 0;
    AcpiOsPrintf("%u tables: %s\n", i, sigs);

    AcpiWalkNamespace(ACPI_TYPE_DEVICE, ACPI_ROOT_OBJECT, ACPI_UINT32_MAX,
                      one_device, NULL, NULL, NULL);

    for (k = 0; k < WANT; k++) {
        if (g_seen[k]) found++;
        else AcpiOsPrintf("no %s (%s) in the namespace\n",
                          g_want[k].what, g_want[k].id);
    }
    AcpiOsPrintf("selftest %s, %d devices in the namespace, %d of %d"
                 " expected found\n", found == WANT ? "OK" : "WRONG",
                 g_devices, found, WANT);
    events_selftest();
}
