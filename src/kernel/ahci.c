/*
 * ahci.c - SATA through an AHCI host bus adapter.
 *
 * What a machine built this decade presents, often with no legacy IDE
 * mode to fall back on, so that on the target machine ata.c finds
 * nothing at all. Milestone 14.1, against the public AHCI 1.3.1
 * specification and the ATA command set; nothing above blk.h notices
 * which of the two drivers a sector came through.
 *
 * An HBA is a block of memory-mapped registers and, per port, three
 * structures the driver puts in memory for it: a COMMAND LIST of
 * thirty-two headers, a RECEIVED-FIS area the device writes its replies
 * into, and per command a COMMAND TABLE holding the register FIS to
 * send and a scatter list of where the data goes. Issuing a command is
 * filling slot 0 and setting bit 0 of PxCI; it is finished when the HBA
 * clears that bit.
 *
 * **POLLED, ONE SLOT, AND A BOUNCE BUFFER**, on ata.c's terms: this runs
 * a handful of times at boot and from the file API, and every clever
 * thing - queueing, interrupts, native command queuing - is a thing
 * that can go wrong in a way that looks like a filesystem bug. The
 * bounce buffer is what makes the caller's pointer anybody's: a sector
 * buffer may be on a kernel stack, in the heap or in the image, and the
 * HBA wants a physical address below the limit it can reach.
 *
 * Checked by booting the same disks on a machine that has NO legacy IDE
 * - QEMU's q35, whose only disk controller is an ICH9 AHCI - where the
 * storage self-check reads the same known bytes back and writes, and
 * verifies, the same files. See `make test-ahci`.
 */

#include "blk.h"
#include "pci.h"
#include "mem.h"
#include "vm.h"
#include "kalloc.h"
#include "io.h"
#include "serial.h"

/* Generic host control. */
#define HBA_CAP         0x00
#define HBA_GHC         0x04
#define HBA_IS          0x08
#define HBA_PI          0x0C
#define HBA_VS          0x10
#define HBA_CAP2        0x24
#define HBA_BOHC        0x28

#define CAP_S64A        (1u << 31)
#define CAP_SSS         (1u << 27)
#define CAP2_BOH        (1u << 0)
#define GHC_AE          (1u << 31)
#define GHC_IE          (1u << 1)
#define BOHC_BOS        (1u << 0)
#define BOHC_OOS        (1u << 1)
#define BOHC_BB         (1u << 4)

/* Per port, at 0x100 + port * 0x80. */
#define PORT(p)         (0x100u + (uint32_t)(p) * 0x80u)
#define PX_CLB          0x00
#define PX_CLBU         0x04
#define PX_FB           0x08
#define PX_FBU          0x0C
#define PX_IS           0x10
#define PX_IE           0x14
#define PX_CMD          0x18
#define PX_TFD          0x20
#define PX_SIG          0x24
#define PX_SSTS         0x28
#define PX_SERR         0x30
#define PX_CI           0x38

#define CMD_ST          (1u << 0)
#define CMD_SUD         (1u << 1)
#define CMD_POD         (1u << 2)
#define CMD_FRE         (1u << 4)
#define CMD_FR          (1u << 14)
#define CMD_CR          (1u << 15)

#define IS_TFES         (1u << 30)

#define TFD_ERR         0x01
#define TFD_DRQ         0x08
#define TFD_BSY         0x80

#define SSTS_DET_OK     3           /* device present, PHY up */
#define SIG_ATAPI       0xEB140101u

#define FIS_H2D         0x27

#define ATA_READ_DMA48  0x25
#define ATA_WRITE_DMA48 0x35
#define ATA_FLUSH48     0xEA
#define ATA_IDENTIFY    0xEC

#define MAX_PORTS       8

/*
 * The bounce buffer, and therefore the most one command moves: 64K is
 * sixteen frames and 128 sectors, and a longer read is chunked. One
 * PRD entry covers it, because an entry may carry up to 4MB.
 */
#define BOUNCE_FRAMES   16
#define BOUNCE_BYTES    (BOUNCE_FRAMES * PAGE_SIZE)
#define BOUNCE_SECTORS  (BOUNCE_BYTES / BLK_SECTOR)

struct cmd_header {
    uint16_t flags;                 /* CFL in 4:0, W in bit 6 */
    uint16_t prdtl;
    volatile uint32_t prdbc;
    uint32_t ctba, ctbau;
    uint32_t rsv[4];
} __attribute__((packed));

struct prd {
    uint32_t dba, dbau;
    uint32_t rsv;
    uint32_t dbc;                   /* byte count minus one */
} __attribute__((packed));

struct cmd_table {
    uint8_t    cfis[64];
    uint8_t    acmd[16];
    uint8_t    rsv[48];
    struct prd prdt[1];
} __attribute__((packed));

struct ahci_port {
    int                port;
    struct cmd_header *clist;       /* 1K aligned, 32 headers */
    struct cmd_table  *table;       /* 128 aligned */
    uint8_t           *bounce;
    uint64_t           bounce_phys;
};

static volatile uint8_t *g_abar;
static struct ahci_port  g_ports[MAX_PORTS];
static int               g_nports;

/* ------------------------------------------------------------------ */

static uint32_t rd(uint32_t off)
{
    return *(volatile uint32_t *)(g_abar + off);
}

static void wr(uint32_t off, uint32_t v)
{
    *(volatile uint32_t *)(g_abar + off) = v;
}

/*
 * About a microsecond. There is no timer this early in the boot - the
 * storage stack comes up before the IDT - so a wait is counted in
 * writes to the POST diagnostic port, which take one bus cycle on real
 * hardware and one exit under a hypervisor. Every wait here has a
 * bound, because a controller that never answers must not hang the
 * boot; the bounds are the specification's own where it gives one.
 */
static void udelay(uint32_t us)
{
    while (us--) outb(0x80, 0);
}

/* Spin until (reg & mask) == want, for at most `us` microseconds. */
static int wait_for(uint32_t off, uint32_t mask, uint32_t want, uint32_t us)
{
    uint32_t i;

    for (i = 0; i < us; i += 10) {
        if ((rd(off) & mask) == want) return 0;
        udelay(10);
    }
    return (rd(off) & mask) == want ? 0 : -1;
}

/*
 * A port has to be IDLE before its structures can be moved: ST off and
 * the command list engine stopped, FRE off and the FIS receive engine
 * stopped. Firmware that booted from this controller left it running,
 * which on QEMU is every boot - SeaBIOS read the CD through it.
 */
static int port_stop(int p)
{
    uint32_t cmd = rd(PORT(p) + PX_CMD);

    if (cmd & CMD_ST) wr(PORT(p) + PX_CMD, cmd & ~CMD_ST);
    if (wait_for(PORT(p) + PX_CMD, CMD_CR, 0, 500000) < 0) return -1;

    cmd = rd(PORT(p) + PX_CMD);
    if (cmd & CMD_FRE) wr(PORT(p) + PX_CMD, cmd & ~CMD_FRE);
    return wait_for(PORT(p) + PX_CMD, CMD_FR, 0, 500000);
}

/*
 * Issue whatever is in slot 0 and wait for it. Done is the HBA clearing
 * the slot's bit in PxCI; failed is a task file error, which the HBA
 * reports in PxIS and the device in its status byte. Both are checked,
 * because a CI bit that clears on an error is what the specification
 * says happens - so "CI is clear" alone would read a refusal as data.
 */
static int run_slot0(struct ahci_port *ap, const char *what, uint64_t lba)
{
    int p = ap->port;
    uint32_t i, is, tfd;

    if (wait_for(PORT(p) + PX_TFD, TFD_BSY | TFD_DRQ, 0, 1000000) < 0) {
        kprintf("ahci: port %d busy before %s at %lu\n", p, what, lba);
        return -1;
    }

    wr(PORT(p) + PX_IS, 0xFFFFFFFFu);
    __asm__ volatile ("mfence" ::: "memory");
    wr(PORT(p) + PX_CI, 1);

    for (i = 0; i < 5000000; i += 10) {
        if (!(rd(PORT(p) + PX_CI) & 1)) break;
        if (rd(PORT(p) + PX_IS) & IS_TFES) break;
        udelay(10);
    }

    is  = rd(PORT(p) + PX_IS);
    tfd = rd(PORT(p) + PX_TFD);
    if ((rd(PORT(p) + PX_CI) & 1) || (is & IS_TFES) || (tfd & TFD_ERR)) {
        kprintf("ahci: port %d %s failed at %lu, is 0x%08x tfd 0x%04x\n",
                p, what, lba, is, tfd & 0xFFFF);
        return -1;
    }
    __asm__ volatile ("" ::: "memory");
    return 0;
}

/*
 * Fill slot 0: a register FIS host to device, with LBA48 addressing
 * whatever the command, and one PRD entry over the bounce buffer when
 * there is data. The device register's bit 6 says the address is an
 * LBA; without it a drive reads the six bytes as cylinder, head and
 * sector.
 */
static void build(struct ahci_port *ap, uint8_t command, uint64_t lba,
                  uint32_t count, int write)
{
    struct cmd_header *h = &ap->clist[0];
    struct cmd_table  *t = ap->table;
    uint8_t *f = t->cfis;
    uint32_t bytes = count * BLK_SECTOR;
    int i;

    for (i = 0; i < 64; i++) f[i] = 0;

    f[0]  = FIS_H2D;
    f[1]  = 0x80;                   /* this FIS carries a command */
    f[2]  = command;
    f[4]  = (uint8_t)lba;
    f[5]  = (uint8_t)(lba >> 8);
    f[6]  = (uint8_t)(lba >> 16);
    f[7]  = 0x40;
    f[8]  = (uint8_t)(lba >> 24);
    f[9]  = (uint8_t)(lba >> 32);
    f[10] = (uint8_t)(lba >> 40);
    f[12] = (uint8_t)count;
    f[13] = (uint8_t)(count >> 8);

    h->flags = (uint16_t)(5 | (write ? (1u << 6) : 0));  /* 20 bytes */
    h->prdbc = 0;

    if (bytes) {
        t->prdt[0].dba  = (uint32_t)ap->bounce_phys;
        t->prdt[0].dbau = (uint32_t)(ap->bounce_phys >> 32);
        t->prdt[0].rsv  = 0;
        t->prdt[0].dbc  = bytes - 1;
        h->prdtl = 1;
    } else {
        h->prdtl = 0;
    }
}

static int ahci_read(struct blk_dev *d, uint64_t lba, uint32_t count,
                     void *buf)
{
    struct ahci_port *ap = (struct ahci_port *)d->priv;
    uint8_t *out = (uint8_t *)buf;

    if (!ap) return -1;

    while (count) {
        uint32_t n = count > BOUNCE_SECTORS ? BOUNCE_SECTORS : count;
        uint32_t i, bytes = n * BLK_SECTOR;

        build(ap, ATA_READ_DMA48, lba, n, 0);
        if (run_slot0(ap, "read", lba) < 0) return -1;

        /* A short transfer with no error is still a short transfer. */
        if (ap->clist[0].prdbc != bytes) {
            kprintf("ahci: port %d read at %lu moved %u of %u bytes\n",
                    ap->port, lba, ap->clist[0].prdbc, bytes);
            return -1;
        }

        for (i = 0; i < bytes; i++) out[i] = ap->bounce[i];
        out += bytes; lba += n; count -= n;
    }
    return 0;
}

static int ahci_write(struct blk_dev *d, uint64_t lba, uint32_t count,
                      const void *buf)
{
    struct ahci_port *ap = (struct ahci_port *)d->priv;
    const uint8_t *in = (const uint8_t *)buf;

    if (!ap) return -1;

    while (count) {
        uint32_t n = count > BOUNCE_SECTORS ? BOUNCE_SECTORS : count;
        uint32_t i, bytes = n * BLK_SECTOR;

        for (i = 0; i < bytes; i++) ap->bounce[i] = in[i];

        build(ap, ATA_WRITE_DMA48, lba, n, 1);
        if (run_slot0(ap, "write", lba) < 0) return -1;

        in += bytes; lba += n; count -= n;
    }
    return 0;
}

/* The same reason ata.c has one: a write is acknowledged into the
   drive's cache, and only this says it reached the medium. */
static int ahci_flush(struct blk_dev *d)
{
    struct ahci_port *ap = (struct ahci_port *)d->priv;

    if (!ap) return -1;
    build(ap, ATA_FLUSH48, 0, 0, 0);
    return run_slot0(ap, "flush", 0);
}

static const struct blk_ops g_ahci_ops = { ahci_read, ahci_write, ahci_flush };

/* ------------------------------------------------------------------ */

/*
 * One port: stop it, give it memory, start it, and ask the device who
 * it is. The command list and the received-FIS area share the first
 * frame - 1024 bytes and 256 - and the command table takes the second,
 * all of it below 4GB whatever CAP.S64A says, so the upper halves are
 * written as zero and there is one code path rather than two.
 */
static void port_probe(int p)
{
    struct ahci_port *ap;
    uint32_t ssts = rd(PORT(p) + PX_SSTS);
    uint32_t sig;
    uint64_t base, bounce;
    uint16_t id[256];
    uint64_t sectors;
    char name[BLK_NAME_LEN];
    int i;

    if ((ssts & 0xF) != SSTS_DET_OK) return;        /* nothing attached */
    if (g_nports >= MAX_PORTS) {
        kprintf("ahci: port %d ignored, %d ports are all this holds\n",
                p, MAX_PORTS);
        return;
    }

    if (port_stop(p) < 0) {
        kprintf("ahci: port %d would not stop\n", p);
        return;
    }

    base   = phys_alloc(2, MEM_4GB);
    bounce = phys_alloc(BOUNCE_FRAMES, MEM_4GB);
    if (!base || !bounce) {
        kprintf("ahci: no memory for port %d\n", p);
        if (base) phys_free(base, 2);
        if (bounce) phys_free(bounce, BOUNCE_FRAMES);
        return;
    }

    ap = &g_ports[g_nports];
    ap->port        = p;
    ap->clist       = (struct cmd_header *)phys_to_virt(base);
    ap->table       = (struct cmd_table *)phys_to_virt(base + PAGE_SIZE);
    ap->bounce      = (uint8_t *)phys_to_virt(bounce);
    ap->bounce_phys = bounce;

    for (i = 0; i < (int)(2 * PAGE_SIZE); i++)
        ((uint8_t *)ap->clist)[i] = 0;

    ap->clist[0].ctba  = (uint32_t)(base + PAGE_SIZE);
    ap->clist[0].ctbau = 0;

    wr(PORT(p) + PX_CLB,  (uint32_t)base);
    wr(PORT(p) + PX_CLBU, 0);
    wr(PORT(p) + PX_FB,   (uint32_t)(base + 1024));
    wr(PORT(p) + PX_FBU,  0);

    wr(PORT(p) + PX_IE,   0);                       /* polled */
    wr(PORT(p) + PX_SERR, 0xFFFFFFFFu);
    wr(PORT(p) + PX_IS,   0xFFFFFFFFu);

    wr(PORT(p) + PX_CMD, rd(PORT(p) + PX_CMD) | CMD_FRE | CMD_SUD | CMD_POD);
    if (wait_for(PORT(p) + PX_TFD, TFD_BSY | TFD_DRQ, 0, 1000000) < 0) {
        kprintf("ahci: port %d device stays busy\n", p);
        goto fail;
    }
    wr(PORT(p) + PX_CMD, rd(PORT(p) + PX_CMD) | CMD_ST);

    /*
     * The signature is the device's first D2H FIS, and an ATAPI one is
     * a CD drive - which on QEMU is the boot medium. Not ours to read,
     * on the terms ata_probe refuses one.
     */
    sig = rd(PORT(p) + PX_SIG);
    if (sig == SIG_ATAPI) {
        port_stop(p);
        goto fail;
    }

    build(ap, ATA_IDENTIFY, 0, 1, 0);
    if (run_slot0(ap, "identify", 0) < 0) {
        port_stop(p);
        goto fail;
    }
    for (i = 0; i < 256; i++)
        id[i] = (uint16_t)(ap->bounce[i * 2] | (ap->bounce[i * 2 + 1] << 8));

    /* LBA48 is the only addressing this driver issues, so a drive
       without it is refused rather than read wrongly. Every SATA drive
       has it; ATA-6 made it standard before SATA existed. */
    if (!(id[83] & (1 << 10))) {
        kprintf("ahci: port %d drive has no LBA48, not used\n", p);
        port_stop(p);
        goto fail;
    }
    sectors = (uint64_t)id[100] | ((uint64_t)id[101] << 16)
            | ((uint64_t)id[102] << 32) | ((uint64_t)id[103] << 48);
    if (!sectors) { port_stop(p); goto fail; }

    name[0] = 's'; name[1] = 'd'; name[2] = (char)('a' + g_nports);
    name[3] = 0;
    if (!blk_register(name, &g_ahci_ops, sectors, ap)) {
        port_stop(p);
        goto fail;
    }
    kprintf("ahci: port %d is %s, %lu sectors\n", p, name, sectors);
    g_nports++;
    return;

fail:
    phys_free(base, 2);
    phys_free(bounce, BOUNCE_FRAMES);
}

/*
 * BIOS/OS handoff, which a controller that offers it requires before
 * the OS may touch it: ask for ownership, wait up to 25ms for the BIOS
 * to let go, and up to two seconds more if it says it is busy. QEMU's
 * ICH9 does not offer it; a real one may, and ignoring it is a firmware
 * SMI handler and this driver programming one port at the same time.
 */
static void bios_handoff(void)
{
    if (!(rd(HBA_CAP2) & CAP2_BOH)) return;

    wr(HBA_BOHC, rd(HBA_BOHC) | BOHC_OOS);
    if (wait_for(HBA_BOHC, BOHC_BOS, 0, 25000) < 0)
        kprintf("ahci: firmware did not release the controller\n");
    if (rd(HBA_BOHC) & BOHC_BB)
        wait_for(HBA_BOHC, BOHC_BB, 0, 2000000);
}

/*
 * **WHAT THE STORAGE CHECK CANNOT REACH**, which is two things and both
 * are this driver's alone. The test disks are 128 and 256 megabytes, so
 * no LBA they hold needs more than 24 bits and a FIS that dropped the
 * upper three address bytes would read every one of them correctly; and
 * a FAT driver asks for a cluster at a time, so a read longer than the
 * bounce buffer - the chunking loop - is never issued at all.
 *
 * So: the FIS for an address with a different value in every byte is
 * built into a port that is not attached to anything and read back,
 * which is arithmetic; and on a real drive, a read of 200 sectors in
 * one call is compared with the same 200 read one at a time, which
 * crosses the 128-sector chunk boundary. Reading is all it does - a
 * write check would have to be
 * aimed at a volume this project built, and vfstest already is.
 */
static void ahci_selftest(void)
{
    static struct cmd_header clist[32];
    static struct cmd_table  table;
    struct ahci_port fake;
    static const uint8_t want[6] = { 0xAB, 0x89, 0x67, 0x45, 0x23, 0x01 };
    static const int     at[6]   = { 4, 5, 6, 8, 9, 10 };
    struct blk_dev *d = 0;
    unsigned pass = 0, total = 0;
    int i;

    fake.port = -1; fake.clist = clist; fake.table = &table;
    fake.bounce = 0; fake.bounce_phys = 0x12345000ull;
    build(&fake, ATA_READ_DMA48, 0x0123456789ABull, 300, 0);

    total++;
    for (i = 0; i < 6; i++)
        if (table.cfis[at[i]] != want[i]) break;
    if (i == 6) pass++;
    else kprintf("ahci: selftest: LBA byte %d is 0x%02x, wanted 0x%02x\n",
                 i, table.cfis[at[i]], want[i]);

    total++;                /* the count, which is sixteen bits here */
    if (table.cfis[12] == 0x2C && table.cfis[13] == 0x01 &&
        table.cfis[7] == 0x40 && table.prdt[0].dbc == 300 * 512 - 1)
        pass++;

    for (i = 0; i < blk_count(); i++) {
        struct blk_dev *b = blk_at(i);
        if (b && b->ops == &g_ahci_ops && !b->parent && b->sectors > 201) {
            d = b; break;
        }
    }

    /*
     * The long read is the block layer's check since 14.2, which needed
     * the same question asked of NVMe - including the rule this file
     * learned the hard way, that the window must be one whose chunks
     * differ. See blk_check_long_read.
     */
    if (d) {
        int r = blk_check_long_read(d, BOUNCE_SECTORS);
        if (r >= 0) { total++; if (r) pass++; }
        else kprintf("ahci: selftest: %s has no window whose chunks differ, "
                     "the long read was not tried\n", d->name);
    }

    kprintf("ahci: selftest %s, %u of %u%s\n", pass == total ? "OK" : "WRONG",
            pass, total, d ? "" : " (no drive, the long read was not tried)");
}

static void ahci_probe_all(void)
{
    struct pci_dev *dev;
    uint32_t pi, cap, vs;
    int i;

    g_nports = 0;

    /* Class 1, subclass 6, programming interface 1 is AHCI. 6 with
       interface 0 is a vendor-specific SATA controller, not ours. */
    dev = pci_find_class(PCI_CLASS_STORAGE, 0x06);
    if (!dev) return;
    if (dev->prog_if != 0x01) {
        kprintf("ahci: SATA controller %04x:%04x is not AHCI (if %02x)\n",
                dev->vendor, dev->device, dev->prog_if);
        return;
    }

    /* ABAR is BAR5 and is a 32-bit memory BAR by the specification. */
    g_abar = (!dev->bar[5] || dev->bar_is_io[5]) ? 0
           : (volatile uint8_t *)vm_mmio(dev->bar[5], 0x2000);
    if (!g_abar) {
        kprintf("ahci: no usable ABAR\n");
        return;
    }

    pci_enable(dev);

    bios_handoff();
    wr(HBA_GHC, (rd(HBA_GHC) | GHC_AE) & ~GHC_IE);

    cap = rd(HBA_CAP);
    pi  = rd(HBA_PI);
    vs  = rd(HBA_VS);
    kprintf("ahci: %04x:%04x version %u.%u, %u ports, ports implemented "
            "0x%08x\n", dev->vendor, dev->device, vs >> 16, (vs >> 8) & 0xFF,
            (cap & 0x1F) + 1, pi);

    for (i = 0; i < 32; i++)
        if (pi & (1u << i)) port_probe(i);

    if (!g_nports) kprintf("ahci: no drives found\n");
}

/* The arithmetic half of the check runs on every machine, the long
   read only where there is a drive behind this driver. */
void ahci_init(void)
{
    ahci_probe_all();
    ahci_selftest();
}
