/*
 * nvme.c - NVM Express, for the SSDs a machine built after about 2015
 * boots from.
 *
 * Milestone 14.2, against the public NVMe 1.4 base specification.
 * Genuinely simpler than AHCI, which is what the plan said: a controller
 * is a pair of queues in memory per direction of conversation - an
 * ADMIN pair to set things up and an I/O pair to read and write - and a
 * doorbell per queue. A command is a 64-byte entry placed in a
 * submission queue and announced by writing the new tail; it is
 * finished when a 16-byte entry appears in the completion queue with the
 * phase bit this driver expects, a bit that flips each time the queue
 * wraps.
 *
 * **POLLED, ONE QUEUE PAIR, A BOUNCE BUFFER**, on ahci.c's terms and for
 * its reasons. One command is in flight at a time.
 *
 * **AND THE ONE THING AHCI NEVER HAD TO ASK: HOW BIG IS A BLOCK.** An
 * NVMe namespace is formatted with a logical block of 512 bytes or 4096,
 * and the second is common - while everything above blk.h reads 512-byte
 * sectors. So a namespace with larger blocks is presented as 512-byte
 * sectors here: a read takes the whole device blocks around what was
 * asked and copies out the part wanted, and a write that does not cover
 * whole device blocks READS them first, changes its part, and writes
 * them back. `make test-nvme` puts one disk on a 4096-byte namespace for
 * exactly that, so every 512-byte write the FAT driver makes takes that
 * path.
 *
 * What a 4K-native disk partitioned by another system cannot do here is
 * be READ AS PARTITIONED: its GPT counts in 4096-byte blocks and part.c
 * counts in sectors. That is a limitation of the layer above, recorded
 * rather than hidden.
 */

#include "blk.h"
#include "pci.h"
#include "mem.h"
#include "vm.h"
#include "io.h"
#include "serial.h"

#define REG_CAP         0x00
#define REG_VS          0x08
#define REG_INTMS       0x0C
#define REG_CC          0x14
#define REG_CSTS        0x1C
#define REG_AQA         0x24
#define REG_ASQ         0x28
#define REG_ACQ         0x30

#define CC_EN           (1u << 0)
#define CC_IOSQES       (6u << 16)  /* 64-byte submission entries */
#define CC_IOCQES       (4u << 20)  /* 16-byte completion entries */
#define CSTS_RDY        (1u << 0)
#define CSTS_CFS        (1u << 1)

#define OP_FLUSH        0x00
#define OP_WRITE        0x01
#define OP_READ         0x02
#define ADM_CREATE_SQ   0x01
#define ADM_CREATE_CQ   0x05
#define ADM_IDENTIFY    0x06

#define QDEPTH          32
#define MAX_CTRL        4
#define BOUNCE_FRAMES   16
#define BOUNCE_BYTES    (BOUNCE_FRAMES * PAGE_SIZE)

struct sqe {
    uint32_t cdw0, nsid, rsv[2];
    uint64_t mptr, prp1, prp2;
    uint32_t cdw10, cdw11, cdw12, cdw13, cdw14, cdw15;
} __attribute__((packed));

struct cqe {
    uint32_t dw0, rsv;
    uint16_t sqhd, sqid;
    uint16_t cid, status;           /* phase in bit 0 of status */
} __attribute__((packed));

struct queue {
    volatile struct sqe *sq;
    volatile struct cqe *cq;
    uint64_t sq_phys, cq_phys;
    uint32_t tail, head, phase, depth;
    volatile uint32_t *sq_db, *cq_db;
};

struct nvme {
    volatile uint8_t *regs;
    struct queue admin, io;
    uint16_t cid;
    uint32_t nsid;
    uint32_t lba;                   /* device block size, bytes */
    uint32_t spb;                   /* sectors per device block */
    uint32_t max_blocks;            /* per command, by MDTS and the bounce */
    uint8_t *bounce;  uint64_t bounce_phys;
    uint64_t *prp_list; uint64_t prp_list_phys;
};

static struct nvme g_ctrl[MAX_CTRL];
static int         g_nctrl;

/* ------------------------------------------------------------------ */

static uint32_t rd(struct nvme *c, uint32_t off)
{
    return *(volatile uint32_t *)(c->regs + off);
}

static uint64_t rd64(struct nvme *c, uint32_t off)
{
    return (uint64_t)rd(c, off) | ((uint64_t)rd(c, off + 4) << 32);
}

static void wr(struct nvme *c, uint32_t off, uint32_t v)
{
    *(volatile uint32_t *)(c->regs + off) = v;
}

static void wr64(struct nvme *c, uint32_t off, uint64_t v)
{
    wr(c, off, (uint32_t)v);
    wr(c, off + 4, (uint32_t)(v >> 32));
}

/* A microsecond, as in ahci.c: no timer yet, and every wait is bounded. */
static void udelay(uint32_t us)
{
    while (us--) outb(0x80, 0);
}

static uint64_t zpage(uint32_t frames, void **virt)
{
    uint64_t p = phys_alloc(frames, MEM_4GB);
    uint32_t i;

    *virt = 0;
    if (!p) return 0;
    *virt = phys_to_virt(p);
    for (i = 0; i < frames * PAGE_SIZE; i++) ((uint8_t *)*virt)[i] = 0;
    return p;
}

static int queue_init(struct nvme *c, struct queue *q, int qid,
                      uint32_t depth, uint32_t stride)
{
    void *v;

    q->sq_phys = zpage(1, &v); q->sq = (volatile struct sqe *)v;
    q->cq_phys = zpage(1, &v); q->cq = (volatile struct cqe *)v;
    if (!q->sq_phys || !q->cq_phys) return -1;
    q->tail = q->head = 0;
    q->phase = 1;
    q->depth = depth;
    q->sq_db = (volatile uint32_t *)(c->regs + 0x1000 + (2 * qid) * stride);
    q->cq_db = (volatile uint32_t *)(c->regs + 0x1000 + (2 * qid + 1) * stride);
    return 0;
}

/*
 * Submit one command and wait for its completion: the entry is copied
 * in, the tail doorbell rung, and the completion queue watched for an
 * entry whose phase bit is the one expected. Its status is zero for
 * success; anything else is reported with the opcode it answered.
 */
static int submit(struct nvme *c, struct queue *q, struct sqe *e,
                  uint32_t *dw0, const char *what)
{
    volatile struct cqe *done;
    uint16_t status;
    uint32_t i, k;

    e->cdw0 = (e->cdw0 & 0xFFFF) | ((uint32_t)(++c->cid) << 16);
    for (k = 0; k < sizeof *e / 4; k++)
        ((volatile uint32_t *)&q->sq[q->tail])[k] = ((uint32_t *)e)[k];
    q->tail = (q->tail + 1) % q->depth;
    __asm__ volatile ("mfence" ::: "memory");
    *q->sq_db = q->tail;

    done = &q->cq[q->head];
    for (i = 0; i < 5000000; i += 10) {
        if ((done->status & 1) == q->phase) break;
        udelay(10);
    }
    if ((done->status & 1) != q->phase) {
        kprintf("nvme: %s was never answered\n", what);
        return -1;
    }
    __asm__ volatile ("" ::: "memory");
    status = (uint16_t)(done->status >> 1);
    if (dw0) *dw0 = done->dw0;
    if (done->cid != c->cid)
        kprintf("nvme: %s answered command %u, wanted %u\n",
                what, (uint32_t)done->cid, (uint32_t)c->cid);

    if (++q->head == q->depth) { q->head = 0; q->phase ^= 1; }
    *q->cq_db = q->head;

    if (status) {
        kprintf("nvme: %s failed, status 0x%03x\n", what, (uint32_t)status);
        return -1;
    }
    return 0;
}

/*
 * The data pointer for a transfer out of the bounce buffer: PRP1 is the
 * first page and PRP2 either the second page or, past two, a list of
 * the rest - which is prepared once, since the bounce buffer never moves.
 */
static void set_prp(struct nvme *c, struct sqe *e, uint32_t bytes)
{
    e->prp1 = c->bounce_phys;
    if (bytes <= PAGE_SIZE)         e->prp2 = 0;
    else if (bytes <= 2 * PAGE_SIZE) e->prp2 = c->bounce_phys + PAGE_SIZE;
    else                            e->prp2 = c->prp_list_phys;
}

static int io(struct nvme *c, uint8_t op, uint64_t block, uint32_t blocks)
{
    struct sqe e;
    uint32_t i;

    for (i = 0; i < sizeof e / 4; i++) ((uint32_t *)&e)[i] = 0;
    e.cdw0  = op;
    e.nsid  = c->nsid;
    e.cdw10 = (uint32_t)block;
    e.cdw11 = (uint32_t)(block >> 32);
    e.cdw12 = blocks - 1;
    set_prp(c, &e, blocks * c->lba);
    return submit(c, &c->io, &e, 0, op == OP_READ ? "read" : "write");
}

/* ------------------------------------------------------------------ */

/*
 * Sectors to device blocks. A run of sectors becomes the device blocks
 * that contain it, read whole into the bounce buffer, and the part asked
 * for copied out - in pieces no longer than one command can move.
 */
static int nvme_read(struct blk_dev *d, uint64_t lba, uint32_t count,
                     void *buf)
{
    struct nvme *c = (struct nvme *)d->priv;
    uint8_t *out = (uint8_t *)buf;

    while (count) {
        uint64_t first = lba / c->spb;
        uint32_t skip  = (uint32_t)(lba % c->spb);
        uint32_t want  = count;
        uint32_t blocks, i, bytes;

        if (want > c->max_blocks * c->spb - skip)
            want = c->max_blocks * c->spb - skip;
        blocks = (skip + want + c->spb - 1) / c->spb;

        if (io(c, OP_READ, first, blocks) < 0) return -1;

        bytes = want * BLK_SECTOR;
        for (i = 0; i < bytes; i++)
            out[i] = c->bounce[skip * BLK_SECTOR + i];
        out += bytes; lba += want; count -= want;
    }
    return 0;
}

/*
 * The same, except that a device block only PARTLY covered by the write
 * has to be read first so that the rest of it survives: the first and
 * the last block of a run, and on a 512-byte namespace neither ever is.
 */
static int nvme_write(struct blk_dev *d, uint64_t lba, uint32_t count,
                      const void *buf)
{
    struct nvme *c = (struct nvme *)d->priv;
    const uint8_t *in = (const uint8_t *)buf;

    while (count) {
        uint64_t first = lba / c->spb;
        uint32_t skip  = (uint32_t)(lba % c->spb);
        uint32_t want  = count;
        uint32_t blocks, i, bytes;

        if (want > c->max_blocks * c->spb - skip)
            want = c->max_blocks * c->spb - skip;
        blocks = (skip + want + c->spb - 1) / c->spb;

        if (skip || (skip + want) % c->spb) {
            if (io(c, OP_READ, first, blocks) < 0) return -1;
        }

        bytes = want * BLK_SECTOR;
        for (i = 0; i < bytes; i++)
            c->bounce[skip * BLK_SECTOR + i] = in[i];
        if (io(c, OP_WRITE, first, blocks) < 0) return -1;
        in += bytes; lba += want; count -= want;
    }
    return 0;
}

static int nvme_flush(struct blk_dev *d)
{
    struct nvme *c = (struct nvme *)d->priv;
    struct sqe e;
    uint32_t i;

    for (i = 0; i < sizeof e / 4; i++) ((uint32_t *)&e)[i] = 0;
    e.cdw0 = OP_FLUSH;
    e.nsid = c->nsid;
    return submit(c, &c->io, &e, 0, "flush");
}

static const struct blk_ops g_nvme_ops = { nvme_read, nvme_write, nvme_flush };

/* ------------------------------------------------------------------ */

static int identify(struct nvme *c, uint32_t cns, uint32_t nsid)
{
    struct sqe e;
    uint32_t i;

    for (i = 0; i < sizeof e / 4; i++) ((uint32_t *)&e)[i] = 0;
    e.cdw0  = ADM_IDENTIFY;
    e.nsid  = nsid;
    e.prp1  = c->bounce_phys;
    e.cdw10 = cns;
    return submit(c, &c->admin, &e, 0, "identify");
}

static void controller(struct pci_dev *dev)
{
    struct nvme *c;
    uint64_t cap;
    uint32_t stride, timeout_us, depth, i, mdts, nsid = 0;
    void *v;
    struct sqe e;
    uint64_t nsze;
    uint8_t flbas, lbads;
    char name[BLK_NAME_LEN];

    if (g_nctrl >= MAX_CTRL) return;
    v = (!dev->bar[0] || dev->bar_is_io[0]) ? 0 : vm_mmio(dev->bar[0], 0x10000);
    if (!v) {
        kprintf("nvme: controller %04x:%04x has no usable BAR\n",
                dev->vendor, dev->device);
        return;
    }
    pci_enable(dev);

    c = &g_ctrl[g_nctrl];
    c->regs = (volatile uint8_t *)v;

    cap = rd64(c, REG_CAP);
    stride = 4u << ((cap >> 32) & 0xF);
    timeout_us = (uint32_t)((cap >> 24) & 0xFF) * 500000u;
    if (!timeout_us) timeout_us = 500000;
    depth = (uint32_t)(cap & 0xFFFF) + 1;
    if (depth > QDEPTH) depth = QDEPTH;
    if (((cap >> 37) & 1) == 0) {
        kprintf("nvme: controller does not speak the NVM command set\n");
        return;
    }
    if (((cap >> 48) & 0xF) != 0) {
        kprintf("nvme: controller's smallest page is larger than 4K\n");
        return;
    }

    /* Disabled before the admin queues move, whatever firmware left. */
    wr(c, REG_CC, rd(c, REG_CC) & ~CC_EN);
    for (i = 0; i < timeout_us && (rd(c, REG_CSTS) & CSTS_RDY); i += 100)
        udelay(100);
    if (rd(c, REG_CSTS) & CSTS_RDY) {
        kprintf("nvme: controller would not disable\n");
        return;
    }

    if (queue_init(c, &c->admin, 0, depth, stride) < 0) return;
    c->bounce_phys = zpage(BOUNCE_FRAMES, &v);
    c->bounce = (uint8_t *)v;
    c->prp_list_phys = zpage(1, &v);
    c->prp_list = (uint64_t *)v;
    if (!c->bounce_phys || !c->prp_list_phys) return;
    for (i = 1; i < BOUNCE_FRAMES; i++)
        c->prp_list[i - 1] = c->bounce_phys + (uint64_t)i * PAGE_SIZE;

    wr(c, REG_AQA, ((depth - 1) << 16) | (depth - 1));
    wr64(c, REG_ASQ, c->admin.sq_phys);
    wr64(c, REG_ACQ, c->admin.cq_phys);
    wr(c, REG_INTMS, 0xFFFFFFFFu);  /* polled */
    wr(c, REG_CC, CC_EN | CC_IOSQES | CC_IOCQES);
    for (i = 0; i < timeout_us; i += 100) {
        uint32_t s = rd(c, REG_CSTS);
        if (s & CSTS_CFS) break;
        if (s & CSTS_RDY) break;
        udelay(100);
    }
    if ((rd(c, REG_CSTS) & (CSTS_RDY | CSTS_CFS)) != CSTS_RDY) {
        kprintf("nvme: controller would not enable, status 0x%x\n",
                rd(c, REG_CSTS));
        return;
    }

    /* The controller: its transfer limit, MDTS, in minimum pages. */
    if (identify(c, 1, 0) < 0) return;
    mdts = c->bounce[77];

    /* The active namespaces, and the first of them is the disk. */
    if (identify(c, 2, 0) < 0) return;
    nsid = c->bounce[0] | (c->bounce[1] << 8) | (c->bounce[2] << 16) |
           ((uint32_t)c->bounce[3] << 24);
    if (!nsid) { kprintf("nvme: controller has no active namespace\n"); return; }

    if (identify(c, 0, nsid) < 0) return;
    for (i = 0, nsze = 0; i < 8; i++) nsze |= (uint64_t)c->bounce[i] << (8 * i);
    flbas = c->bounce[26] & 0x0F;
    lbads = c->bounce[128 + flbas * 4 + 2];
    if (lbads < 9 || lbads > 12) {
        kprintf("nvme: namespace %u has %u-byte blocks, not used\n",
                nsid, 1u << lbads);
        return;
    }
    if ((c->bounce[128 + flbas * 4] | (c->bounce[128 + flbas * 4 + 1] << 8)))
        kprintf("nvme: namespace %u carries metadata, which is ignored\n",
                nsid);

    c->nsid = nsid;
    c->lba  = 1u << lbads;
    c->spb  = c->lba / BLK_SECTOR;
    c->max_blocks = BOUNCE_BYTES / c->lba;
    if (mdts) {
        uint32_t lim = (PAGE_SIZE << mdts) / c->lba;
        if (lim && lim < c->max_blocks) c->max_blocks = lim;
    }

    /* The I/O pair: the completion queue first, because the submission
       queue names it. Physically contiguous, interrupts off. */
    if (queue_init(c, &c->io, 1, depth, stride) < 0) return;
    for (i = 0; i < sizeof e / 4; i++) ((uint32_t *)&e)[i] = 0;
    e.cdw0  = ADM_CREATE_CQ;
    e.prp1  = c->io.cq_phys;
    e.cdw10 = ((depth - 1) << 16) | 1;
    e.cdw11 = 1;
    if (submit(c, &c->admin, &e, 0, "create completion queue") < 0) return;
    for (i = 0; i < sizeof e / 4; i++) ((uint32_t *)&e)[i] = 0;
    e.cdw0  = ADM_CREATE_SQ;
    e.prp1  = c->io.sq_phys;
    e.cdw10 = ((depth - 1) << 16) | 1;
    e.cdw11 = (1u << 16) | 1;
    if (submit(c, &c->admin, &e, 0, "create submission queue") < 0) return;

    name[0] = 'n'; name[1] = 'v'; name[2] = (char)('0' + g_nctrl);
    name[3] = 'n'; name[4] = (char)('0' + (nsid % 10)); name[5] = 0;
    if (!blk_register(name, &g_nvme_ops, nsze * c->spb, c)) return;

    kprintf("nvme: %04x:%04x version %u.%u is %s: namespace %u, %lu "
            "%u-byte blocks, %u blocks a command\n", dev->vendor, dev->device,
            rd(c, REG_VS) >> 16, (rd(c, REG_VS) >> 8) & 0xFF, name, nsid,
            nsze, c->lba, c->max_blocks);
    g_nctrl++;
}

/*
 * The long read, which here is also the sub-block read: the shared
 * check starts at odd sectors first, so on a namespace with 4096-byte
 * blocks it is a read that begins and ends inside a device block.
 */
static void nvme_selftest(void)
{
    unsigned pass = 0, total = 0, untried = 0;
    int i;

    for (i = 0; i < blk_count(); i++) {
        struct blk_dev *b = blk_at(i);
        struct nvme *c;
        int r;

        if (!b || b->ops != &g_nvme_ops || b->parent) continue;
        c = (struct nvme *)b->priv;
        r = blk_check_long_read(b, c->max_blocks * c->spb);
        if (r < 0) { untried++; continue; }
        total++;
        if (r) pass++;
    }
    if (total || untried)
        kprintf("nvme: selftest %s, %u of %u%s\n",
                pass == total ? "OK" : "WRONG", pass, total,
                untried ? " (a disk had no window to tell by)" : "");
}

void nvme_init(void)
{
    int i;

    g_nctrl = 0;
    for (i = 0; i < pci_count(); i++) {
        struct pci_dev *p = pci_at(i);
        if (p->class_code == PCI_CLASS_STORAGE && p->subclass == 0x08 &&
            p->prog_if == 0x02)
            controller(p);
    }
    nvme_selftest();
}
