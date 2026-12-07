/*
 * ac97.c - the AC'97 codec, playback only.
 *
 * Chosen first because it is the least hardware between here and a
 * sound: two port ranges, a list of buffers, and a bit that says go.
 * Intel HD Audio is what a machine built this decade actually has, and
 * it is a command ring and a codec graph to walk before a single sample
 * moves - so it belongs with the rest of the target machine's hardware
 * in milestone 14, once there is a mixer worth driving.
 *
 * The device has two BARs and they do different things. The first is
 * the MIXER: volumes and the sample rate, one 16-bit register at a
 * time. The second is the BUS MASTER: a pointer to a list of buffers
 * and the controls that walk it. Confusing them writes a volume into a
 * DMA address, which is quiet in the worst way.
 *
 * Playback is a ring, not a queue. The buffer descriptor list is set up
 * once with every period in it and the last-valid-index is kept a lap
 * ahead of the current one, so the card never runs out and never stops.
 * Refilling happens on the interrupt that says a period is finished.
 */

#include "snd.h"
#include "pci.h"
#include "idt.h"
#include "mem.h"
#include "io.h"
#include "serial.h"

/* Mixer registers, in the first BAR. */
#define NAM_RESET        0x00
#define NAM_MASTER_VOL   0x02
#define NAM_PCM_VOL      0x18
#define NAM_EXT_ID       0x28
#define NAM_EXT_CTRL     0x2A
#define NAM_PCM_RATE     0x2C

#define EXT_VRA          0x0001     /* variable rate audio */

/* Bus master registers, in the second BAR. The PCM-out box is at 0x10. */
#define NABM_PO_BDBAR    0x10       /* buffer descriptor list address */
#define NABM_PO_CIV      0x14       /* current index */
#define NABM_PO_LVI      0x15       /* last valid index */
#define NABM_PO_SR       0x16       /* status */
#define NABM_PO_PICB     0x18       /* position in current buffer */
#define NABM_PO_CR       0x1B       /* control */
#define NABM_GLOB_CNT    0x2C
#define NABM_GLOB_STA    0x30

#define CR_RPBM          0x01       /* run */
#define CR_RESET         0x02
#define CR_LVBIE         0x04       /* last valid buffer interrupt */
#define CR_IOCE          0x10       /* interrupt on completion */

#define SR_DCH           0x01       /* DMA halted */
#define SR_LVBCI         0x04
#define SR_BCIS          0x08       /* buffer completion */
#define SR_FIFOE         0x10

#define BDL_ENTRIES      32
#define BD_IOC           0x8000     /* interrupt when this one is done */

struct bd {
    uint32_t addr;
    uint16_t samples;               /* 16-bit samples, not frames */
    uint16_t flags;
} __attribute__((packed));

static struct pci_dev *g_pci;
static uint16_t  g_nam, g_nabm;
static struct bd *g_bdl;
static uint64_t   g_bdl_phys;
static int16_t   *g_periods[SND_PERIODS];
static uint32_t   g_played;         /* periods finished, ever */
static int        g_running;

/* ------------------------------------------------------------------ */

static void ac97_irq(struct regs *r)
{
    (void)r;

    uint16_t sr;
    uint8_t civ;

    sr = inw((uint16_t)(g_nabm + NABM_PO_SR));
    if (!(sr & (SR_BCIS | SR_LVBCI | SR_FIFOE))) return;

    if (sr & SR_BCIS) {
        /*
         * A period has been played. Refill the one BEHIND the card -
         * not the one it is on - and move the last-valid-index so that
         * it always has somewhere to go. Refilling the current period
         * would rewrite samples that are already on their way out.
         */
        civ = inb((uint16_t)(g_nabm + NABM_PO_CIV));

        {
            uint32_t behind = (uint32_t)((civ + SND_PERIODS - 1) % SND_PERIODS);

            snd_fill_period(g_periods[behind], SND_PERIOD);
            g_played++;
        }

        outb((uint16_t)(g_nabm + NABM_PO_LVI),
             (uint8_t)((civ + SND_PERIODS - 1) % BDL_ENTRIES));
    }

    /* Status bits are write-one-to-clear, and a bit left set means the
       next interrupt never arrives. */
    outw((uint16_t)(g_nabm + NABM_PO_SR), sr);
}

/* ------------------------------------------------------------------ */

static uint32_t ac97_position(void)
{
    /* What the card says, not what we counted: the point of asking is
       to find out whether DMA is really moving. */
    return (uint32_t)inb((uint16_t)(g_nabm + NABM_PO_CIV));
}

static int ac97_start(uint64_t phys, uint32_t period_frames, uint32_t periods)
{
    uint32_t i;

    (void)phys;

    /* Stop and reset the channel before touching anything it reads. */
    outb((uint16_t)(g_nabm + NABM_PO_CR), 0);
    outb((uint16_t)(g_nabm + NABM_PO_CR), CR_RESET);
    for (i = 0; i < 100000; i++)
        if (!(inb((uint16_t)(g_nabm + NABM_PO_CR)) & CR_RESET)) break;

    for (i = 0; i < BDL_ENTRIES; i++) {
        uint32_t p = i % periods;

        g_bdl[i].addr    = (uint32_t)(uint64_t)virt_to_phys(g_periods[p]);
        g_bdl[i].samples = (uint16_t)(period_frames * SND_CHANNELS);
        g_bdl[i].flags   = BD_IOC;
    }

    outl((uint16_t)(g_nabm + NABM_PO_BDBAR), (uint32_t)g_bdl_phys);
    outb((uint16_t)(g_nabm + NABM_PO_LVI), (uint8_t)(BDL_ENTRIES - 1));
    outb((uint16_t)(g_nabm + NABM_PO_CR), CR_RPBM | CR_IOCE | CR_LVBIE);

    g_running = 1;
    return 0;
}

static void ac97_stop(void)
{
    outb((uint16_t)(g_nabm + NABM_PO_CR), 0);
    g_running = 0;
}

static uint32_t ac97_refills(void) { return g_played; }

static struct snd_driver g_ac97 = {
    "AC'97", ac97_start, ac97_stop, ac97_position, ac97_refills
};

/* ------------------------------------------------------------------ */

int ac97_init(struct snd_driver **out)
{
    uint64_t bdl_phys;
    uint32_t i;
    uint16_t ext;

    *out = NULL;

    /* Class 4 subclass 1 is "multimedia, audio device", which is what
       an AC'97 controller reports. HD Audio reports subclass 3. */
    g_pci = pci_find_class(PCI_CLASS_MULTIMEDIA, 0x01);
    if (!g_pci) return -1;

    if (!g_pci->bar_is_io[0] || !g_pci->bar_is_io[1]) {
        kprintf("ac97: expected two I/O BARs, found something else\n");
        return -1;
    }

    g_nam  = (uint16_t)g_pci->bar[0];
    g_nabm = (uint16_t)g_pci->bar[1];

    pci_enable(g_pci);

    /*
     * Buffers and the descriptor list, from real physical memory below
     * 4GB: the card's BDBAR is a 32-bit physical address, and every
     * buffer address in the list is too. They are reached through the
     * direct map, which is shared by every address space - the refill
     * runs from an interrupt, and an interrupt does not get to choose
     * which process was current.
     */
    bdl_phys = phys_alloc(1, MEM_4GB);
    if (!bdl_phys) return -1;

    g_bdl      = (struct bd *)phys_to_virt(bdl_phys);
    g_bdl_phys = bdl_phys;

    for (i = 0; i < SND_PERIODS; i++) {
        uint32_t bytes = SND_PERIOD * SND_CHANNELS * sizeof(int16_t);
        uint32_t frames = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;
        uint64_t p = phys_alloc(frames, MEM_4GB);
        uint32_t j;

        if (!p) return -1;
        g_periods[i] = (int16_t *)phys_to_virt(p);
        for (j = 0; j < bytes / 2; j++) g_periods[i][j] = 0;
    }

    /* Cold reset, then the mixer. */
    outl((uint16_t)(g_nabm + NABM_GLOB_CNT), 0x00000002);
    for (i = 0; i < 100000; i++)
        if (inl((uint16_t)(g_nabm + NABM_GLOB_STA)) & 0x100) break;

    outw((uint16_t)(g_nam + NAM_RESET), 0);

    /*
     * Volume registers are ATTENUATION and 0 is loudest, which is the
     * opposite of what the name suggests. 0x0000 on both is full
     * volume; writing 0xFFFF would be silence and looks like a dead
     * driver.
     */
    outw((uint16_t)(g_nam + NAM_MASTER_VOL), 0x0000);
    outw((uint16_t)(g_nam + NAM_PCM_VOL), 0x0000);

    /* Variable rate, where the codec has it. Without it the card is
       fixed at 48kHz, which is what the mixer produces anyway. */
    ext = inw((uint16_t)(g_nam + NAM_EXT_ID));
    if (ext & EXT_VRA) {
        outw((uint16_t)(g_nam + NAM_EXT_CTRL),
             (uint16_t)(inw((uint16_t)(g_nam + NAM_EXT_CTRL)) | EXT_VRA));
        outw((uint16_t)(g_nam + NAM_PCM_RATE), SND_RATE);
    }

    /*
     * Installing a handler is not the same as letting the line through.
     * Everything is masked at the PIC until something asks, which is
     * deliberate - and forgetting to ask gives a card that plays exactly
     * as many buffers as were queued before it and then stops, which
     * looks like a DMA problem rather than an interrupt one.
     */
    pci_irq_claim(g_pci);
    irq_install(g_pci->irq, ac97_irq);
    irq_unmask(g_pci->irq);

    kprintf("ac97: %04x:%04x, mixer at 0x%04x, bus master at 0x%04x, irq %u\n",
            (uint32_t)g_pci->vendor, (uint32_t)g_pci->device,
            (uint32_t)g_nam, (uint32_t)g_nabm, (uint32_t)g_pci->irq);

    ac97_start(0, SND_PERIOD, SND_PERIODS);

    *out = &g_ac97;
    return 0;
}
