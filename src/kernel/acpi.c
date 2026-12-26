/*
 * acpi.c - switching the machine off, and restarting it.
 *
 * **EXIT WINDOWS HAS SOMEWHERE TO GO NOW, AND IT IS NOT WHERE 3.x WENT.**
 * 3.11 returned to the DOS prompt it was started from; there is no DOS
 * under this kernel, so the honest destination is the one a machine
 * built since 1996 has - soft off. The first real machine is what asked:
 * with nothing on any menu that ended the session, the only way out was
 * the power button, and the last second of the log with it.
 *
 * Two things are read and nothing else, which is the whole of what ACPI
 * is to this kernel:
 *
 *   - the FADT, for the PM1 control ports, the SMI port that turns ACPI
 *     on when the firmware left it off, and the reset register;
 *   - in the DSDT, the `_S5_` package - the two SLP_TYP values that mean
 *     "off" on THIS machine. They are AML rather than a table field, and
 *     what is read is the one shape every firmware writes them in: a
 *     NameOp, `_S5_`, a PackageOp, and two small integers. Anything else
 *     is refused by name, because a guessed sleep type is a guessed
 *     sleep state.
 *
 * There is no interpreter here and none is wanted: power-off is one
 * port write once those two numbers are known.
 *
 * And since SMP stage 1, December 2026, a third: the MADT's list of
 * processors, which is a table rather than AML and needs nothing more.
 */

#include "acpi.h"
#include "acpibridge.h"
#include "io.h"
#include "mem.h"
#include "serial.h"
#include "seg.h"

static uint8_t  g_rsdp[36];
static uint32_t g_rsdp_len;

static uint16_t g_pm1a_cnt, g_pm1b_cnt;
static uint32_t g_smi_cmd;
static uint8_t  g_acpi_enable;
static uint16_t g_slp_a, g_slp_b;
static int      g_have_s5;

static int      g_reset_ok;
static uint8_t  g_reset_space, g_reset_value;
static uint64_t g_reset_addr;

void acpi_set_rsdp(const void *rsdp, uint32_t len)
{
    const uint8_t *s = (const uint8_t *)rsdp;
    uint32_t i;

    if (len > sizeof(g_rsdp)) len = sizeof(g_rsdp);
    for (i = 0; i < len; i++) g_rsdp[i] = s[i];
    g_rsdp_len = len;
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t rd64(const uint8_t *p)
{
    return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32;
}

static int sig_is(const uint8_t *p, const char *s)
{
    return p[0] == s[0] && p[1] == s[1] && p[2] == s[2] && p[3] == s[3];
}

/* A table the direct map can reach, or nothing. ACPI tables live below
   4GB on every machine this targets; one that does not is refused. */
static const uint8_t *table_at(uint64_t phys)
{
    if (!phys || phys >= DIRECT_SIZE - 64) return 0;
    return (const uint8_t *)phys_to_virt(phys);
}

static int checksum_ok(const uint8_t *p, uint32_t len)
{
    uint8_t sum = 0;
    uint32_t i;

    for (i = 0; i < len; i++) sum = (uint8_t)(sum + p[i]);
    return sum == 0;
}

/* The firmware's own copy, when GRUB did not hand one over: the first
   kilobyte of the EBDA and the BIOS area, on sixteen-byte boundaries. */
static const uint8_t *rsdp_scan(void)
{
    uint64_t ebda = (uint64_t)(*(const uint16_t *)phys_to_virt(0x40E)) << 4;
    uint64_t a;

    if (ebda >= 0x80000 && ebda < 0xA0000)
        for (a = ebda; a < ebda + 1024; a += 16) {
            const uint8_t *p = (const uint8_t *)phys_to_virt(a);
            if (sig_is(p, "RSD ") && sig_is(p + 4, "PTR ") &&
                checksum_ok(p, 20)) return p;
        }
    for (a = 0xE0000; a < 0x100000; a += 16) {
        const uint8_t *p = (const uint8_t *)phys_to_virt(a);
        if (sig_is(p, "RSD ") && sig_is(p + 4, "PTR ") &&
            checksum_ok(p, 20)) return p;
    }
    return 0;
}

static const uint8_t *g_root_rsdp;

/* Milestone 40: where the RSDP is PHYSICALLY, which ACPICA asks for -
   the copy GRUB handed over, in the kernel image, or the firmware's own,
   reached through the direct map. */
uint64_t acpi_rsdp_phys(void)
{
    if (!g_root_rsdp) return 0;
    if (g_root_rsdp == g_rsdp) return kimage_phys(g_rsdp);
    return virt_to_phys(g_root_rsdp);
}

static const uint8_t *find_table(const uint8_t *rsdp, const char *sig)
{
    const uint8_t *root;
    uint32_t len, i, step;
    int xsdt = rsdp[15] >= 2 && rd64(rsdp + 24);

    root = table_at(xsdt ? rd64(rsdp + 24) : rd32(rsdp + 16));
    if (!root) return 0;
    len  = rd32(root + 4);
    step = xsdt ? 8 : 4;

    for (i = 36; i + step <= len; i += step) {
        const uint8_t *t = table_at(xsdt ? rd64(root + i) : rd32(root + i));
        if (t && sig_is(t, sig)) return t;
    }
    return 0;
}

static const uint8_t *find_fadt(const uint8_t *rsdp)
{
    return find_table(rsdp, "FACP");
}

/*
 * The processors, out of the MADT ("APIC"): a local APIC entry (type 0)
 * or an x2APIC one (type 9) per logical processor, each with an enabled
 * flag. A processor the firmware disabled, or one only "online capable"
 * - a socket that may be filled later - is not counted, which is what
 * the ACPI specification says an operating system does at boot. Type 5
 * replaces the 32-bit address of the local APIC with a 64-bit one.
 */
int acpi_cpus(uint32_t *ids, int max, uint64_t *lapic)
{
    const uint8_t *m;
    uint32_t len, o;
    int n = 0, i;

    if (!g_root_rsdp || !(m = find_table(g_root_rsdp, "APIC"))) return 0;
    len = rd32(m + 4);
    if (lapic) *lapic = rd32(m + 36);
    for (o = 44; o + 2 <= len && m[o + 1] >= 2 && o + m[o + 1] <= len;
         o += m[o + 1]) {
        uint32_t id, flags;

        if (m[o] == 0 && m[o + 1] >= 8) {
            id = m[o + 3]; flags = rd32(m + o + 4);
        } else if (m[o] == 9 && m[o + 1] >= 16) {
            id = rd32(m + o + 4); flags = rd32(m + o + 8);
        } else {
            if (m[o] == 5 && m[o + 1] >= 12 && lapic) *lapic = rd64(m + o + 4);
            continue;
        }
        if (!(flags & 1)) continue;
        /* The same processor may be listed both ways: keep it once. */
        for (i = 0; i < n; i++) if (ids[i] == id) break;
        if (i < n) continue;
        if (n < max) ids[n] = id;
        n++;
    }
    return n;
}

/*
 * `_S5_` in the DSDT: NameOp (or a root prefix before the name), the
 * name, PackageOp, a package length of one to four bytes, the element
 * count, and then two integers - each a BytePrefix and a byte, or the
 * ZeroOp or OneOp that stands for 0 and 1 by itself.
 */
static int read_s5(const uint8_t *dsdt)
{
    uint32_t len = rd32(dsdt + 4), i;

    for (i = 37; i + 12 < len; i++) {
        const uint8_t *p = dsdt + i;
        int k, n;
        uint16_t v[2];

        if (!(p[0] == '_' && p[1] == 'S' && p[2] == '5' && p[3] == '_'))
            continue;
        if (!(p[-1] == 0x08 || (p[-2] == 0x08 && p[-1] == '\\')))
            continue;
        if (p[4] != 0x12) continue;

        p += 5;
        p += 1 + ((p[0] >> 6) & 3);         /* the package length */
        p += 1;                             /* NumElements */

        for (n = 0; n < 2; n++) {
            if (p[0] == 0x0A)              { v[n] = p[1]; k = 2; }
            else if (p[0] == 0x00 || p[0] == 0x01) { v[n] = p[0]; k = 1; }
            else return 0;
            p += k;
        }
        g_slp_a = v[0] & 7;
        g_slp_b = v[1] & 7;
        return 1;
    }
    return 0;
}

void acpi_init(void)
{
    const uint8_t *rsdp = 0, *fadt, *dsdt = 0;
    uint32_t flen;

    if (g_rsdp_len >= 20 && sig_is(g_rsdp, "RSD ")) rsdp = g_rsdp;
    else rsdp = rsdp_scan();
    if (!rsdp) {
        kprintf("acpi: no RSDP, so Exit Mullion cannot switch the machine off\n");
        return;
    }
    g_root_rsdp = rsdp;

    fadt = find_fadt(rsdp);
    if (!fadt) {
        kprintf("acpi: no FADT among the tables\n");
        return;
    }
    flen = rd32(fadt + 4);

    g_smi_cmd     = rd32(fadt + 48);
    g_acpi_enable = fadt[52];
    g_pm1a_cnt    = (uint16_t)rd32(fadt + 64);
    g_pm1b_cnt    = (uint16_t)rd32(fadt + 68);

    if (flen >= 148 && rd64(fadt + 140)) dsdt = table_at(rd64(fadt + 140));
    if (!dsdt) dsdt = table_at(rd32(fadt + 40));
    if (dsdt && sig_is(dsdt, "DSDT")) g_have_s5 = read_s5(dsdt);

    /* The reset register is ACPI 2.0 and later, and a flag says whether
       the firmware means it. */
    if (flen >= 129 && (rd32(fadt + 112) & (1u << 10))) {
        g_reset_space = fadt[116];
        g_reset_addr  = rd64(fadt + 120);
        g_reset_value = fadt[128];
        g_reset_ok    = g_reset_addr != 0 &&
                        (g_reset_space == 0 || g_reset_space == 1);
    }

    kprintf("acpi: PM1a control at 0x%x, PM1b 0x%x, SMI 0x%x enable 0x%x\n",
            (uint32_t)g_pm1a_cnt, (uint32_t)g_pm1b_cnt, g_smi_cmd,
            (uint32_t)g_acpi_enable);
    if (g_have_s5)
        kprintf("acpi: S5 is sleep type %u/%u\n",
                (uint32_t)g_slp_a, (uint32_t)g_slp_b);
    else
        kprintf("acpi: no _S5_ in the DSDT that this can read, so no power off\n");
    kprintf("acpi: reset register %s\n", g_reset_ok ? "present" : "absent");
}

/* About a microsecond each: port 0x80 is the POST code port and an
   access to it is the classic short delay. */
static void udelay(uint32_t us)
{
    while (us--) outb(0x80, 0);
}

void acpi_poweroff(void)
{
    uint32_t i;

    /* Through ACPICA first, when ACPI mode is on: the firmware's _PTS
       runs, and a hardware-reduced machine's sleep register is used.
       It returns only if the machine is still on. */
    acpica_poweroff();

    if (!g_have_s5 || !g_pm1a_cnt) {
        kprintf("acpi: cannot power off, no S5 known\n");
        return;
    }

    __asm__ volatile ("cli");

    /* SCI_EN clear means the firmware still owns the power management
       registers, and a sleep request then goes nowhere. */
    if (!(inw(g_pm1a_cnt) & 1) && g_smi_cmd && g_acpi_enable) {
        outb((uint16_t)g_smi_cmd, g_acpi_enable);
        for (i = 0; i < 3000 && !(inw(g_pm1a_cnt) & 1); i++) udelay(1000);
    }

    outw(g_pm1a_cnt, (uint16_t)((g_slp_a << 10) | (1u << 13)));
    if (g_pm1b_cnt)
        outw(g_pm1b_cnt, (uint16_t)((g_slp_b << 10) | (1u << 13)));

    udelay(2000000);
    kprintf("acpi: still running after the S5 request\n");
}

void acpi_reset(void)
{
    static const struct { uint16_t limit; uint64_t base; }
        __attribute__((packed)) none = { 0, 0 };
    uint32_t i;

    __asm__ volatile ("cli");

    if (g_reset_ok) {
        if (g_reset_space == 1)
            outb((uint16_t)g_reset_addr, g_reset_value);
        else if (g_reset_addr < DIRECT_SIZE)
            *(volatile uint8_t *)phys_to_virt(g_reset_addr) = g_reset_value;
        udelay(500000);
    }

    /* The keyboard controller's pulse of the reset line, which every PC
       since the AT has had - and the 8042 has to be ready for it. */
    for (i = 0; i < 100000 && (inb(0x64) & 2); i++) udelay(1);
    outb(0x64, 0xFE);
    udelay(500000);

    /* The chipset's own reset control, on Intel's PCH and most others. */
    outb(0xCF9, 0x02);
    udelay(10);
    outb(0xCF9, 0x06);
    udelay(500000);

    /* And when all of those were ignored, a triple fault: no IDT, then
       an exception. */
    __asm__ volatile ("lidt %0; int3" :: "m"(none));
    for (;;) __asm__ volatile ("hlt");
}
