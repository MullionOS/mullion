/*
 * i2c.c - the ACPI half of the I2C touchpad, milestone 40.
 *
 * OpenBSD's dwiic_pci.c finds a controller's timing and the devices on
 * its bus through OpenBSD's own AML interpreter; here ACPICA is the
 * interpreter, so src/wifi/i2cglue.c implements those calls by asking
 * this file, through include/i2cacpi.h. Three questions:
 *
 *   which ACPI device is a PCI function - a child of a PCI root bridge
 *   whose _ADR is device << 16 | function;
 *
 *   what SSCN and FMCN say - the SCL counts and SDA hold the firmware
 *   wants for standard and fast mode;
 *
 *   which HID-over-I2C devices sit on a controller - PNP0C50 or
 *   ACPI0C50 by _HID or _CID, present by _STA, whose _CRS has an
 *   I2cSerialBus naming that controller; the slave address comes from
 *   there and the HID descriptor's register from _DSM function 1 of the
 *   HID-over-I2C UUID, 3CDFF6F7-4267-4555-AD05-B30A3D8938DE, which the
 *   HID over I2C specification publishes.
 *
 * A device is matched by what its I2cSerialBus names rather than by
 * being a child of the controller, because the specification allows
 * either and firmware does both.
 */

#include "acpi.h"
#include "acclib.h"
#include "i2cacpi.h"

static int acpi_up(void)
{
    ACPI_HANDLE h;

    return ACPI_SUCCESS(AcpiGetHandle(NULL, "\\_SB", &h));
}

static int has_id(ACPI_DEVICE_INFO *info, const char *a, const char *b)
{
    UINT32 i;

    if ((info->Valid & ACPI_VALID_HID) &&
        (!strcmp(info->HardwareId.String, a) ||
         (b && !strcmp(info->HardwareId.String, b))))
        return 1;
    if (info->Valid & ACPI_VALID_CID)
        for (i = 0; i < info->CompatibleIdList.Count; i++)
            if (!strcmp(info->CompatibleIdList.Ids[i].String, a) ||
                (b && !strcmp(info->CompatibleIdList.Ids[i].String, b)))
                return 1;
    return 0;
}

/* ---- a PCI function's node ---------------------------------------- */

struct pci_q { UINT64 adr; ACPI_HANDLE found; };

static ACPI_STATUS one_adr(ACPI_HANDLE h, UINT32 l, void *ctx, void **r)
{
    struct pci_q *q = ctx;
    ACPI_DEVICE_INFO *pi = NULL;
    ACPI_HANDLE parent;
    ACPI_OBJECT obj;
    ACPI_BUFFER buf = { sizeof obj, &obj };

    (void)l; (void)r;
    if (q->found) return AE_CTRL_TERMINATE;
    if (ACPI_FAILURE(AcpiEvaluateObjectTyped(h, "_ADR", NULL, &buf,
                                             ACPI_TYPE_INTEGER)) ||
        obj.Integer.Value != q->adr)
        return AE_OK;
    if (ACPI_FAILURE(AcpiGetParent(h, &parent)) ||
        ACPI_FAILURE(AcpiGetObjectInfo(parent, &pi)) || !pi)
        return AE_OK;
    if (has_id(pi, "PNP0A03", "PNP0A08")) q->found = h;
    AcpiOsFree(pi);
    return AE_OK;
}

/* Bus 0 only: Intel's LPSS controllers are on the root bus, and a
   bridge's children would need its own bus number to match. */
void *iacpi_pci_node(int bus, int dev, int fn)
{
    struct pci_q q = { 0, NULL };

    if (bus != 0 || !acpi_up()) return 0;
    q.adr = ((UINT64)dev << 16) | (UINT64)fn;
    AcpiWalkNamespace(ACPI_TYPE_DEVICE, ACPI_ROOT_OBJECT, ACPI_UINT32_MAX,
                      one_adr, NULL, &q, NULL);
    return q.found;
}

/* ---- SSCN and FMCN ------------------------------------------------ */

int iacpi_timing(void *node, const char *name, unsigned short *hcnt,
                 unsigned short *lcnt, unsigned int *hold)
{
    ACPI_BUFFER buf = { ACPI_ALLOCATE_BUFFER, NULL };
    ACPI_OBJECT *p;
    int ok = -1;

    if (!node) return -1;
    if (ACPI_FAILURE(AcpiEvaluateObjectTyped((ACPI_HANDLE)node, (char *)name,
                                             NULL, &buf, ACPI_TYPE_PACKAGE)))
        return -1;
    p = buf.Pointer;
    if (p && p->Package.Count >= 2 &&
        p->Package.Elements[0].Type == ACPI_TYPE_INTEGER &&
        p->Package.Elements[1].Type == ACPI_TYPE_INTEGER) {
        *hcnt = (unsigned short)p->Package.Elements[0].Integer.Value;
        *lcnt = (unsigned short)p->Package.Elements[1].Integer.Value;
        if (hold && p->Package.Count >= 3 &&
            p->Package.Elements[2].Type == ACPI_TYPE_INTEGER)
            *hold = (unsigned int)p->Package.Elements[2].Integer.Value;
        ok = 0;
    }
    if (p) AcpiOsFree(p);
    return ok;
}

/* ---- the devices on a controller ---------------------------------- */

struct res_q {
    ACPI_HANDLE dev, ctl;
    int found;
    unsigned short addr;
    unsigned int speed;
};

static ACPI_STATUS one_res(ACPI_RESOURCE *r, void *ctx)
{
    struct res_q *q = ctx;
    ACPI_RESOURCE_I2C_SERIALBUS *i2c;
    ACPI_HANDLE h;

    if (q->found || r->Type != ACPI_RESOURCE_TYPE_SERIAL_BUS) return AE_OK;
    i2c = &r->Data.I2cSerialBus;
    if (i2c->Type != ACPI_RESOURCE_SERIAL_TYPE_I2C ||
        !i2c->ResourceSource.StringPtr)
        return AE_OK;
    if (ACPI_FAILURE(AcpiGetHandle(q->dev, i2c->ResourceSource.StringPtr,
                                   &h)) || h != q->ctl)
        return AE_OK;
    q->found = 1;
    q->addr = i2c->SlaveAddress;
    q->speed = i2c->ConnectionSpeed;
    return AE_OK;
}

/* _DSM function 1: the HID descriptor's register. */
static int hid_desc_reg(ACPI_HANDLE h, unsigned short *reg)
{
    static const UINT8 uuid[16] = {
        0xf7, 0xf6, 0xdf, 0x3c, 0x67, 0x42, 0x55, 0x45,
        0xad, 0x05, 0xb3, 0x0a, 0x3d, 0x89, 0x38, 0xde,
    };
    ACPI_OBJECT a[4], r;
    ACPI_OBJECT_LIST args = { 4, a };
    ACPI_BUFFER out = { sizeof r, &r };

    a[0].Type = ACPI_TYPE_BUFFER;
    a[0].Buffer.Length = sizeof uuid;
    a[0].Buffer.Pointer = (UINT8 *)uuid;
    a[1].Type = ACPI_TYPE_INTEGER;
    a[1].Integer.Value = 1;                 /* revision */
    a[2].Type = ACPI_TYPE_INTEGER;
    a[2].Integer.Value = 1;                 /* function 1 */
    a[3].Type = ACPI_TYPE_PACKAGE;
    a[3].Package.Count = 0;
    a[3].Package.Elements = NULL;
    if (ACPI_FAILURE(AcpiEvaluateObjectTyped(h, "_DSM", &args, &out,
                                             ACPI_TYPE_INTEGER)))
        return -1;
    *reg = (unsigned short)r.Integer.Value;
    return 0;
}

/* _STA's present bit, evaluated: ACPICA's device information no longer
   carries it. A device with no _STA is present. */
static int present(ACPI_HANDLE h)
{
    ACPI_OBJECT obj;
    ACPI_BUFFER buf = { sizeof obj, &obj };

    if (ACPI_FAILURE(AcpiEvaluateObjectTyped(h, "_STA", NULL, &buf,
                                             ACPI_TYPE_INTEGER)))
        return 1;
    return (obj.Integer.Value & ACPI_STA_DEVICE_PRESENT) != 0;
}

struct dev_q {
    ACPI_HANDLE ctl;
    struct iacpi_dev *out;
    int max, n;
};

static ACPI_STATUS one_dev(ACPI_HANDLE h, UINT32 l, void *ctx, void **ret)
{
    struct dev_q *q = ctx;
    ACPI_DEVICE_INFO *info = NULL;
    struct res_q rq;
    unsigned short reg;

    (void)l; (void)ret;
    if (ACPI_FAILURE(AcpiGetObjectInfo(h, &info)) || !info) return AE_OK;
    if (!has_id(info, "PNP0C50", "ACPI0C50") || !present(h)) {
        AcpiOsFree(info);
        return AE_OK;
    }
    memset(&rq, 0, sizeof rq);
    rq.dev = h;
    rq.ctl = q->ctl;
    AcpiWalkResources(h, METHOD_NAME__CRS, one_res, &rq);
    if (rq.found && hid_desc_reg(h, &reg) == 0 && q->n < q->max) {
        struct iacpi_dev *d = &q->out[q->n++];

        d->node = h;
        d->addr = rq.addr;
        d->desc = reg;
        d->speed = rq.speed;
        strncpy(d->hid, (info->Valid & ACPI_VALID_HID)
                        ? info->HardwareId.String : "PNP0C50",
                sizeof d->hid - 1);
        d->hid[sizeof d->hid - 1] = 0;
    }
    AcpiOsFree(info);
    return AE_OK;
}

int iacpi_i2c_devices(void *ctl, struct iacpi_dev *out, int max)
{
    struct dev_q q;

    if (!ctl || !acpi_up()) return 0;
    q.ctl = (ACPI_HANDLE)ctl;
    q.out = out;
    q.max = max;
    q.n = 0;
    AcpiWalkNamespace(ACPI_TYPE_DEVICE, ACPI_ROOT_OBJECT, ACPI_UINT32_MAX,
                      one_dev, NULL, &q, NULL);
    return q.n;
}
