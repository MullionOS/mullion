/*
 * mullion.c - ACPICA, started: milestone 40.
 *
 * At every boot, unless the boot line says `acpi=off`: the subsystem
 * initialised, the tables found from the RSDP, the DSDT and every SSDT
 * loaded into the namespace, the firmware switched into ACPI mode - which
 * hands the SCI to this kernel - every device's _STA and _INI run, the
 * GPEs that have methods armed, and the power button armed as a fixed
 * event. A press is counted for Program Manager, whose timer asks for it
 * and puts up Shut Down, as the File menu does. And while ACPI mode is
 * on, switching off goes through ACPICA's sleep-state calls, so the
 * firmware's _PTS runs first and a hardware-reduced machine's sleep
 * register is used.
 *
 * On a self-test boot, more: the tables listed, the namespace walked and
 * every Device named, four devices every PC's firmware describes looked
 * for, and seven bits about the steps above, deferred work among them.
 * Compiled against ACPICA's headers; the kernel calls it through
 * include/acpibridge.h.
 */

#include "acpi.h"
#include "acclib.h"
#include "acpibridge.h"
#include "glue.h"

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

/* ---- ACPI mode, the SCI, the power button ------------------------- */

static int      g_disabled;     /* acpi=off */
static int      g_loaded;       /* the tables are in the namespace */
static int      g_mode;         /* ACPI mode is on: SCI and sleep states */
static unsigned g_bits;         /* what acpica_init managed, for the check */
static ACPI_STATUS g_load_status = AE_OK;

void acpica_disable(void) { g_disabled = 1; }

static volatile int g_ran, g_ran_on_worker;

static void tick(void *ctx)
{
    (void)ctx;
    g_ran++;
    if (AcpiOsGetThreadId() == (ACPI_THREAD_ID)acb_worker_id())
        g_ran_on_worker++;
}

/* The power button is a fixed event: its handler is called from the SCI,
   in the interrupt, so it only counts the press for Program Manager and
   hands the saying of it to the worker - the path a GPE's method takes. */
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
    acb_power_button();
    AcpiOsExecute(OSL_NOTIFY_HANDLER, pb_report, NULL);
    return ACPI_INTERRUPT_HANDLED;
}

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

void acpica_init(void)
{
    ACPI_EVENT_STATUS st = 0;
    ACPI_STATUS s;
    UINT32 sci_en = 0;

    if (g_disabled) {
        AcpiOsPrintf("not started, the boot menu said acpi=off\n");
        return;
    }
    if (!acb_rsdp_phys()) {
        AcpiOsPrintf("not started, no RSDP\n");
        return;
    }
    s = AcpiInitializeSubsystem();
    if (ACPI_SUCCESS(s)) s = AcpiInitializeTables(NULL, 16, FALSE);
    if (ACPI_SUCCESS(s)) s = AcpiLoadTables();
    g_load_status = s;
    if (ACPI_FAILURE(s)) {
        AcpiOsPrintf("the tables would not load, %s - the firmware keeps"
                     " the power button\n", AcpiFormatException(s));
        return;
    }
    g_loaded = 1;

    if (!acb_worker_start()) g_bits |= 1u << 0;
    sci_trigger();
    if (ACPI_SUCCESS(AcpiEnableSubsystem(ACPI_FULL_INITIALIZATION)))
        g_bits |= 1u << 1;
    ec_init();          /* before _INI, which may read the EC */
    if (ACPI_SUCCESS(AcpiInitializeObjects(ACPI_FULL_INITIALIZATION)))
        g_bits |= 1u << 2;
    AcpiUpdateAllGpes();
    power_scan();

    /* A hardware-reduced machine has no SCI_EN: it is always in ACPI
       mode, and has no fixed power button either. */
    if (AcpiGbl_ReducedHardware ||
        (ACPI_SUCCESS(AcpiReadBitRegister(ACPI_BITREG_SCI_ENABLE, &sci_en))
         && sci_en))
        g_bits |= 1u << 3;
    if (acb_sci_irq() == (int)AcpiGbl_FADT.SciInterrupt && acb_sci_level())
        g_bits |= 1u << 4;
    if (AcpiGbl_ReducedHardware ||
        (ACPI_SUCCESS(AcpiInstallFixedEventHandler(ACPI_EVENT_POWER_BUTTON,
                                                   power_button, NULL)) &&
         ACPI_SUCCESS(AcpiGetEventStatus(ACPI_EVENT_POWER_BUTTON, &st)) &&
         (st & ACPI_EVENT_FLAG_ENABLED)))
        g_bits |= 1u << 5;
    g_mode = (g_bits & 0x0A) == 0x0A;

    AcpiOsPrintf("ACPI mode %s, SCI on irq %d, %s-triggered, power button"
                 " %s\n", g_mode ? "on" : "NOT on", acb_sci_irq(),
                 acb_sci_level() ? "level" : "edge",
                 (g_bits & (1u << 5)) ? "armed" : "NOT armed");
}

/*
 * Switching off through ACPICA: _PTS and the rest of the preparation,
 * which may run AML and sleep, then the sleep state itself with
 * interrupts off. Returns only if it did not happen; acpi_poweroff then
 * tries its own way.
 */
void acpica_poweroff(void)
{
    ACPI_STATUS s;

    if (!g_mode) return;
    s = AcpiEnterSleepStatePrep(ACPI_STATE_S5);
    if (ACPI_FAILURE(s)) {
        AcpiOsPrintf("S5 preparation failed, %s\n", AcpiFormatException(s));
        return;
    }
    AcpiOsPrintf("entering S5\n");
    acb_irq_save();
    s = AcpiEnterSleepState(ACPI_STATE_S5);
    AcpiOsPrintf("still running after S5, %s\n", AcpiFormatException(s));
}

/*
 * The self-check: the tables listed, the namespace walked, the four
 * devices looked for, and seven bits - the worker started; ACPI mode
 * entered; the objects initialised; SCI_EN set; the SCI handler on the
 * FADT's line and level-triggered; the power button armed; and three
 * deferred calls run, all on the worker. A failure says which.
 */
void acpica_selftest(void)
{
    static const char *const what[] = {
        "the worker thread", "ACPI mode", "the objects' _INI",
        "SCI_EN", "the SCI handler, level-triggered", "the power button",
        "three deferred calls on the worker",
    };
    ACPI_TABLE_HEADER *t;
    char sigs[200];
    UINT32 i;
    int n = 0, k, found = 0;
    unsigned bits;

    if (g_disabled) {
        AcpiOsPrintf("selftest not run, the boot menu said acpi=off\n");
        return;
    }
    if (!acb_rsdp_phys()) {
        AcpiOsPrintf("selftest not run, no RSDP\n");
        return;
    }
    if (!g_loaded) {
        AcpiOsPrintf("selftest WRONG, %s\n",
                     AcpiFormatException(g_load_status));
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

    for (i = 0; i < 3; i++) AcpiOsExecute(OSL_GPE_HANDLER, tick, NULL);
    AcpiOsWaitEventsComplete();
    bits = g_bits;
    if (g_ran == 3 && g_ran_on_worker == 3) bits |= 1u << 6;

    for (i = 0; i < 7; i++)
        if (!(bits & (1u << i))) AcpiOsPrintf("events: %s WRONG\n", what[i]);
    AcpiOsPrintf("events selftest %s, %u of 127, ACPI mode %s, SCI on irq %d,"
                 " %d of 3 deferred calls on the worker\n",
                 bits == 127 ? "OK" : "WRONG", bits, g_mode ? "on" : "off",
                 acb_sci_irq(), g_ran_on_worker);
    acpica_power_selftest();
}
