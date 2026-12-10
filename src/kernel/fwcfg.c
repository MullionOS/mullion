/*
 * fwcfg.c - QEMU's firmware configuration interface, read for one thing.
 *
 * A boot is either a NORMAL boot, which starts the desktop and nothing
 * else, or a SELF-TEST boot, which also runs every self-check and every
 * boot module the way every boot did until November 2026. The boot menu
 * says which on the kernel's command line; this is the other way to say
 * it, for a harness that boots the default entry by letting the menu
 * time out and still needs the checks:
 *
 *     -fw_cfg name=opt/mullion/selftest,string=1
 *
 * The interface is two ports: a 16-bit selector at 0x510 and a byte of
 * data at 0x511. Selector 0 is the signature "QEMU" and selector 0x19 the
 * file directory - a big-endian count, then 64-byte entries of size,
 * selector and a 56-byte name.
 *
 * **ONLY UNDER A HYPERVISOR**, which CPUID says. 0x510 is nothing on a
 * real machine, and writing to a port nothing documents is not something
 * to do to a stranger's hardware on the strength of a read coming back
 * 0xFF afterwards.
 */

#include "io.h"
#include "cpu.h"
#include "fwcfg.h"

#define FW_CFG_SEL   0x510
#define FW_CFG_DATA  0x511
#define FW_CFG_SIG   0x0000
#define FW_CFG_DIR   0x0019

static uint32_t read_be32(void)
{
    uint32_t v = 0;
    int i;

    for (i = 0; i < 4; i++) v = (v << 8) | inb(FW_CFG_DATA);
    return v;
}

static int present(void)
{
    static const char sig[4] = { 'Q', 'E', 'M', 'U' };
    int i;

    if (!cpu_has(CPU_HYPERVISOR)) return 0;
    outw(FW_CFG_SEL, FW_CFG_SIG);
    for (i = 0; i < 4; i++)
        if ((char)inb(FW_CFG_DATA) != sig[i]) return 0;
    return 1;
}

/*
 * Whether a file of that name exists and its first byte is '1'. A file
 * that says anything else is "no", so `string=0` turns a flag off rather
 * than on by being present.
 */
static int lookup(const char *name, int *value, char *str, int smax)
{
    uint32_t n, i;

    if (!present()) return 0;

    outw(FW_CFG_SEL, FW_CFG_DIR);
    n = read_be32();
    if (n > 4096) return 0;                 /* not a directory */

    for (i = 0; i < n; i++) {
        char fname[56];
        uint32_t size;
        uint16_t sel;
        int k, match = 1;

        size = read_be32();
        sel  = (uint16_t)(inb(FW_CFG_DATA) << 8);
        sel |= inb(FW_CFG_DATA);
        (void)inb(FW_CFG_DATA);             /* reserved */
        (void)inb(FW_CFG_DATA);
        for (k = 0; k < 56; k++) fname[k] = (char)inb(FW_CFG_DATA);

        for (k = 0; name[k] || fname[k]; k++)
            if (k >= 56 || name[k] != fname[k]) { match = 0; break; }
        if (!match) continue;

        if (size == 0) return 0;
        outw(FW_CFG_SEL, sel);
        if (str) {
            for (k = 0; k < (int)size && k < smax - 1; k++)
                str[k] = (char)inb(FW_CFG_DATA);
            str[k] = 0;
            return 1;
        }
        if (!value) return inb(FW_CFG_DATA) == '1';
        for (k = 0; k < (int)size && k < 9; k++) {
            int c = inb(FW_CFG_DATA);

            if (c < '0' || c > '9') break;
            *value = *value * 10 + (c - '0');
        }
        return 1;
    }
    return 0;
}

int fwcfg_flag(const char *name)
{
    return lookup(name, 0, 0, 0);
}

int fwcfg_int(const char *name)
{
    int v = 0;

    return lookup(name, &v, 0, 0) ? v : 0;
}

int fwcfg_str(const char *name, char *out, int max)
{
    if (!out || max < 1) return 0;
    out[0] = 0;
    return lookup(name, 0, out, max);
}
