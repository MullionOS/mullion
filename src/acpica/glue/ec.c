/*
 * ec.c - the ACPI embedded controller, milestone 40.
 *
 * A laptop's battery, AC adapter and lid are usually behind its embedded
 * controller: their AML reads fields of an OperationRegion in the
 * EmbeddedControl space, and ACPICA leaves that space to the operating
 * system. Without a handler, _BST fails on most laptops, so this is part
 * of reading a battery rather than a later refinement.
 *
 * Written from the ACPI specification's chapter on the embedded
 * controller interface: two ports from the PNP0C09 device's _CRS - data
 * first, then command and status - and three commands. Read is 80h, the
 * address, and the byte back; write is 81h, the address and the byte;
 * query is 84h and a byte naming the _Qxx method to run. Every byte
 * waits for the input buffer to empty (status bit 1) or the output
 * buffer to fill (bit 0). The EC raises its GPE when it has an event,
 * with SCI_EVT (bit 5) set; the query and its method run on the worker.
 *
 * QEMU's firmware has no EC, so under QEMU this finds nothing and stops:
 * every line past the search has run zero times, and silicon is its
 * check. An ECDT - the table describing an EC before the namespace is
 * loaded - is not read; the namespace EC is found once it is.
 */

#include "acpi.h"
#include "acclib.h"
#include "acpibridge.h"
#include "glue.h"

#define EC_OBF      0x01
#define EC_IBF      0x02
#define EC_SCI_EVT  0x20

#define EC_READ     0x80
#define EC_WRITE    0x81
#define EC_QUERY    0x84

static ACPI_HANDLE g_ec;
static unsigned short g_data, g_cmd;
static int g_nports;
static UINT32 g_gpe = ACPI_UINT32_MAX;
static int g_glk;                           /* _GLK: take the global lock */
static ACPI_MUTEX g_lock;
static unsigned g_timeouts;

static ACPI_STATUS find_ec(ACPI_HANDLE h, UINT32 level, void *ctx, void **ret)
{
    (void)level; (void)ctx; (void)ret;
    if (!g_ec) g_ec = h;
    return AE_OK;
}

static ACPI_STATUS one_resource(ACPI_RESOURCE *r, void *ctx)
{
    unsigned short port = 0;

    (void)ctx;
    if (r->Type == ACPI_RESOURCE_TYPE_IO)
        port = r->Data.Io.Minimum;
    else if (r->Type == ACPI_RESOURCE_TYPE_FIXED_IO)
        port = r->Data.FixedIo.Address;
    else
        return AE_OK;
    if (g_nports == 0) g_data = port;
    else if (g_nports == 1) g_cmd = port;
    g_nports++;
    return AE_OK;
}

/* Up to 100 ms for the bit to reach `want`; a laptop EC answers in tens
   of microseconds, and one that does not is said once and failed. */
static int wait_status(UINT8 mask, UINT8 want)
{
    int i;

    for (i = 0; i < 10000; i++) {
        if (((UINT8)acb_port_read(g_cmd, 8) & mask) == want) return 0;
        acb_stall_us(10);
    }
    if (!g_timeouts++)
        AcpiOsPrintf("ec: no answer at 0x%x, status 0x%02x\n", g_cmd,
                     acb_port_read(g_cmd, 8));
    return -1;
}

static int ec_byte(int write, UINT8 addr, UINT8 *v)
{
    if (wait_status(EC_IBF, 0)) return -1;
    acb_port_write(g_cmd, write ? EC_WRITE : EC_READ, 8);
    if (wait_status(EC_IBF, 0)) return -1;
    acb_port_write(g_data, addr, 8);
    if (write) {
        if (wait_status(EC_IBF, 0)) return -1;
        acb_port_write(g_data, *v, 8);
        return wait_status(EC_IBF, 0);
    }
    if (wait_status(EC_OBF, EC_OBF)) return -1;
    *v = (UINT8)acb_port_read(g_data, 8);
    return 0;
}

static ACPI_STATUS lock(UINT32 *glk)
{
    ACPI_STATUS s = AcpiOsAcquireMutex(g_lock, ACPI_WAIT_FOREVER);

    if (ACPI_FAILURE(s)) return s;
    if (g_glk && ACPI_FAILURE(AcpiAcquireGlobalLock(1000, glk))) {
        AcpiOsReleaseMutex(g_lock);
        return AE_TIME;
    }
    return AE_OK;
}

static void unlock(UINT32 glk)
{
    if (g_glk) AcpiReleaseGlobalLock(glk);
    AcpiOsReleaseMutex(g_lock);
}

/* The EmbeddedControl address space: byte addresses 0 to 255, accessed a
   byte at a time whatever width the field asks for. */
static ACPI_STATUS ec_space(UINT32 Function, ACPI_PHYSICAL_ADDRESS Address,
                            UINT32 BitWidth, UINT64 *Value,
                            void *HandlerContext, void *RegionContext)
{
    UINT32 glk = 0, i, n = BitWidth / 8;
    int write = (Function & ACPI_IO_MASK) == ACPI_WRITE;
    ACPI_STATUS s;

    (void)HandlerContext; (void)RegionContext;
    if (!n || n > 8 || Address + n > 0x100) return AE_BAD_PARAMETER;
    if (!write) *Value = 0;
    s = lock(&glk);
    if (ACPI_FAILURE(s)) return s;
    for (i = 0; i < n; i++) {
        UINT8 b = write ? (UINT8)(*Value >> (8 * i)) : 0;

        if (ec_byte(write, (UINT8)(Address + i), &b)) {
            unlock(glk);
            return AE_TIME;
        }
        if (!write) *Value |= (UINT64)b << (8 * i);
    }
    unlock(glk);
    return AE_OK;
}

/* On the worker: ask the EC what happened, run the _Qxx it names, and
   ask again while it says there is more. */
static void ec_query(void *ctx)
{
    int round;

    (void)ctx;
    for (round = 0; round < 8; round++) {
        UINT32 glk = 0;
        UINT8 q = 0;
        char name[5];

        if (!((UINT8)acb_port_read(g_cmd, 8) & EC_SCI_EVT)) break;
        if (ACPI_FAILURE(lock(&glk))) break;
        if (wait_status(EC_IBF, 0) == 0) {
            acb_port_write(g_cmd, EC_QUERY, 8);
            if (wait_status(EC_OBF, EC_OBF) == 0)
                q = (UINT8)acb_port_read(g_data, 8);
        }
        unlock(glk);
        if (!q) break;
        snprintf(name, sizeof name, "_Q%02X", q);
        AcpiEvaluateObject(g_ec, name, NULL, NULL);
    }
}

/* The EC's GPE, in the SCI: the query is deferred, and the GPE is
   re-enabled at once, because SCI_EVT is what is asked about. */
static UINT32 ec_gpe(ACPI_HANDLE dev, UINT32 gpe, void *ctx)
{
    (void)dev; (void)gpe; (void)ctx;
    if ((UINT8)acb_port_read(g_cmd, 8) & EC_SCI_EVT)
        AcpiOsExecute(OSL_NOTIFY_HANDLER, ec_query, NULL);
    return ACPI_REENABLE_GPE;
}

void ec_init(void)
{
    ACPI_BUFFER buf = { sizeof(ACPI_OBJECT), NULL };
    ACPI_OBJECT obj;
    ACPI_STATUS s;

    AcpiGetDevices("PNP0C09", find_ec, NULL, NULL);
    if (!g_ec) {
        AcpiOsPrintf("ec: none in the namespace\n");
        return;
    }
    AcpiWalkResources(g_ec, METHOD_NAME__CRS, one_resource, NULL);
    if (g_nports < 2) {
        AcpiOsPrintf("ec: its _CRS names %d ports, not two\n", g_nports);
        g_ec = NULL;
        return;
    }
    buf.Pointer = &obj;
    if (ACPI_SUCCESS(AcpiEvaluateObjectTyped(g_ec, "_GPE", NULL, &buf,
                                             ACPI_TYPE_INTEGER)))
        g_gpe = (UINT32)obj.Integer.Value;
    buf.Length = sizeof obj;
    if (ACPI_SUCCESS(AcpiEvaluateObjectTyped(g_ec, "_GLK", NULL, &buf,
                                             ACPI_TYPE_INTEGER)))
        g_glk = obj.Integer.Value != 0;

    if (ACPI_FAILURE(AcpiOsCreateMutex(&g_lock))) {
        g_ec = NULL;
        return;
    }
    s = AcpiInstallAddressSpaceHandler(g_ec, ACPI_ADR_SPACE_EC, ec_space,
                                       NULL, NULL);
    if (ACPI_FAILURE(s)) {
        AcpiOsPrintf("ec: the address space handler was refused, %s\n",
                     AcpiFormatException(s));
        g_ec = NULL;
        return;
    }
    if (g_gpe != ACPI_UINT32_MAX &&
        (ACPI_FAILURE(AcpiInstallGpeHandler(NULL, g_gpe,
                                            ACPI_GPE_EDGE_TRIGGERED,
                                            ec_gpe, NULL)) ||
         ACPI_FAILURE(AcpiEnableGpe(NULL, g_gpe))))
        AcpiOsPrintf("ec: GPE 0x%x could not be armed\n", g_gpe);
    AcpiOsPrintf("ec: data 0x%x, command 0x%x, GPE 0x%x%s\n", g_data, g_cmd,
                 g_gpe, g_glk ? ", with the global lock" : "");
}
