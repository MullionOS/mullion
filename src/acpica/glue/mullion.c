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
}
