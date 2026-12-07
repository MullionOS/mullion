/*
 * hda.c - Intel High Definition Audio, playback only.
 *
 * Milestone 14.6, against the public Intel HD Audio specification 1.0a.
 * 12.10 built the mixer and proved it with AC'97, which QEMU has and a
 * 2011-2016 machine does not; this is the same `struct snd_driver`
 * under the same mixer, for the hardware the target machine has.
 *
 * Where AC'97 is a codec behind two port ranges, HD Audio is three
 * things that each have to be got right before a sample moves:
 *
 *   - A CONTROLLER, with a command ring and a response ring (CORB and
 *     RIRB) in memory, through which every word to a codec goes.
 *   - A CODEC, which is a GRAPH: an audio function group containing
 *     widgets - converters, mixers, selectors and pin complexes - each
 *     listing the widgets it takes input from. Sound reaches a jack only
 *     along a path from a DAC to an output pin, and every widget on that
 *     path has to be powered, selected and unmuted.
 *   - A STREAM, which is AC'97's ring again in different words: a buffer
 *     descriptor list over the periods, a format, a stream tag that the
 *     DAC is told to listen for, and an interrupt per period.
 *
 * **THE PATH IS FOUND, NOT ASSUMED.** A real machine's codec is not
 * QEMU's - node numbers, how many mixers, which pin is the speaker all
 * differ - so the driver reads every pin's default configuration,
 * prefers a speaker, then headphones, then line out, and searches the
 * connection lists back from it to a DAC. What it is checked on is
 * QEMU's own codec, which is a small graph; a laptop's is not.
 *
 * Polled while it is being set up, and driven by the stream's interrupt
 * afterwards, which is what keeps the ring alive - see ac97.c on why a
 * position that moves proves only that DMA started.
 */

#include "snd.h"
#include "pci.h"
#include "idt.h"
#include "mem.h"
#include "io.h"
#include "serial.h"

#define GCAP        0x00
#define GCTL        0x08
#define STATESTS    0x0E
#define INTCTL      0x20
#define INTSTS      0x24
#define CORBLBASE   0x40
#define CORBUBASE   0x44
#define CORBWP      0x48
#define CORBRP      0x4A
#define CORBCTL     0x4C
#define CORBSIZE    0x4E
#define RIRBLBASE   0x50
#define RIRBUBASE   0x54
#define RIRBWP      0x58
#define RINTCNT     0x5A
#define RIRBCTL     0x5C
#define RIRBSTS     0x5D
#define RIRBSIZE    0x5E

/* A stream descriptor, at 0x80 + 0x20 * index; inputs come first. */
#define SD(n)       (0x80u + 0x20u * (uint32_t)(n))
#define SD_CTL      0x00
#define SD_STS      0x03
#define SD_LPIB     0x04
#define SD_CBL      0x08
#define SD_LVI      0x0C
#define SD_FMT      0x12
#define SD_BDPL     0x18
#define SD_BDPU     0x1C

#define SDCTL_SRST  0x01
#define SDCTL_RUN   0x02
#define SDCTL_IOCE  0x04
#define SDSTS_BCIS  0x04
#define SDSTS_FIFOE 0x08
#define SDSTS_DESE  0x10

/* 48kHz, 16 bits, two channels: base 48k, no multiplier or divisor,
   bits-per-sample code 1, channels minus one. */
#define FMT_48K_16_2    0x0011
#define STREAM_TAG      1

/* Verbs. */
#define V_GET_PARAM     0xF00
#define V_GET_CONN      0xF02
#define V_GET_CONFIG    0xF1C
#define V_SET_SELECT    0x701
#define V_SET_POWER     0x705
#define V_SET_STREAM    0x706
#define V_SET_PIN       0x707
#define V_SET_EAPD      0x70C
#define V4_SET_FORMAT   0x2
#define V4_SET_AMP      0x3

#define P_NODE_COUNT    0x04
#define P_FG_TYPE       0x05
#define P_WIDGET_CAPS   0x09
#define P_PIN_CAPS      0x0C
#define P_CONN_LEN      0x0E
#define P_OUT_AMP       0x12

#define W_OUTPUT        0x0
#define W_MIXER         0x2
#define W_SELECTOR      0x3
#define W_PIN           0x4

#define MAX_NODES       128
#define MAX_CONN        16

struct bdle { uint64_t addr; uint32_t len, ioc; } __attribute__((packed));

static struct pci_dev    *g_pci;
static volatile uint8_t  *g_r;
static volatile uint32_t *g_corb;
static volatile uint64_t *g_rirb;
static uint64_t g_corb_phys, g_rirb_phys;
static uint16_t g_rirb_rp;
static int      g_corb_n, g_rirb_n;
static int      g_cad;              /* codec address */
static int      g_sd;               /* the output stream's descriptor */

static struct bdle *g_bdl;
static uint64_t     g_bdl_phys;
static int16_t     *g_periods[SND_PERIODS];
static uint32_t     g_period_bytes;
static volatile uint32_t g_played;

/* `hda=off` on the boot menu's command line: the controller is found and
   left exactly as the firmware set it, which is what tells a machine
   that hangs in this driver from one that hangs somewhere else. */
static int g_hda_off;

void hda_disable(void) { g_hda_off = 1; }

/* What each node is, read once. */
static uint32_t g_caps[MAX_NODES];
static uint8_t  g_conn[MAX_NODES][MAX_CONN];
static uint8_t  g_nconn[MAX_NODES];
static int      g_first, g_count;

/* ------------------------------------------------------------------ */

static uint8_t  r8(uint32_t o)  { return *(volatile uint8_t *)(g_r + o); }
static uint16_t r16(uint32_t o) { return *(volatile uint16_t *)(g_r + o); }
static uint32_t r32(uint32_t o) { return *(volatile uint32_t *)(g_r + o); }
static void w8(uint32_t o, uint8_t v)   { *(volatile uint8_t *)(g_r + o) = v; }
static void w16(uint32_t o, uint16_t v) { *(volatile uint16_t *)(g_r + o) = v; }
static void w32(uint32_t o, uint32_t v) { *(volatile uint32_t *)(g_r + o) = v; }

static void udelay(uint32_t us)
{
    while (us--) outb(0x80, 0);
}

/* Spin until a byte register's bits match, bounded. */
static int wait8(uint32_t o, uint8_t mask, uint8_t want, uint32_t us)
{
    uint32_t i;
    for (i = 0; i < us; i += 10) {
        if ((r8(o) & mask) == want) return 0;
        udelay(10);
    }
    return (r8(o) & mask) == want ? 0 : -1;
}

/*
 * One verb to a codec, and its answer. The verb goes into the next CORB
 * slot and the write pointer moves; the answer is whatever the RIRB's
 * write pointer has moved past since we last looked. An unsolicited
 * response - a jack being plugged in - can land there too, and is
 * skipped by its flag rather than being taken for the answer.
 */
static int verb(int nid, uint32_t v, uint32_t *answer)
{
    uint32_t cmd = ((uint32_t)g_cad << 28) | ((uint32_t)nid << 20) |
                   (v & 0xFFFFF);
    uint16_t wp = (uint16_t)((r16(CORBWP) + 1) % (uint32_t)g_corb_n);
    uint32_t i;

    g_corb[wp] = cmd;
    __asm__ volatile ("mfence" ::: "memory");
    w16(CORBWP, wp);

    for (i = 0; i < 100000; i += 10) {
        while (g_rirb_rp != (r16(RIRBWP) & 0xFF)) {
            uint64_t e;
            g_rirb_rp = (uint16_t)((g_rirb_rp + 1) % (uint32_t)g_rirb_n);
            e = g_rirb[g_rirb_rp];
            if (e & (1ull << 36)) continue;         /* unsolicited */
            if (answer) *answer = (uint32_t)e;
            w8(RIRBSTS, 0x05);
            return 0;
        }
        udelay(10);
    }
    kprintf("hda: verb 0x%08x to node %d was never answered - corb wp %u "
            "rp %u, rirb wp %u ours %u, rirbsts 0x%02x, rintcnt %u, "
            "corbctl 0x%02x rirbctl 0x%02x\n", cmd, nid,
            (uint32_t)r16(CORBWP), (uint32_t)r16(CORBRP),
            (uint32_t)r16(RIRBWP), (uint32_t)g_rirb_rp, (uint32_t)r8(RIRBSTS),
            (uint32_t)r16(RINTCNT), (uint32_t)r8(CORBCTL),
            (uint32_t)r8(RIRBCTL));
    return -1;
}

static uint32_t param(int nid, int p)
{
    uint32_t a = 0;
    verb(nid, ((uint32_t)V_GET_PARAM << 8) | (uint32_t)p, &a);
    return a;
}

static int wtype(int nid) { return (int)((g_caps[nid] >> 20) & 0xF); }

/* ------------------------------------------------------------------ */

/*
 * The connection list, in the short form: four eight-bit entries a
 * verb. A range entry - bit 7 - means every node from the previous
 * entry up to this one, which a mixer with many inputs uses.
 */
static void read_conn(int nid)
{
    uint32_t len = param(nid, P_CONN_LEN);
    int n = (int)(len & 0x7F), i, k = 0, prev = 0;

    if (len & 0x80) n = 0;                          /* long form: not here */
    for (i = 0; i < n && k < MAX_CONN; i += 4) {
        uint32_t e = 0;
        int j;
        verb(nid, ((uint32_t)V_GET_CONN << 8) | (uint32_t)i, &e);
        for (j = 0; j < 4 && i + j < n && k < MAX_CONN; j++) {
            int c = (int)((e >> (8 * j)) & 0xFF);
            if ((c & 0x80) && prev) {
                int x;
                for (x = prev + 1; x <= (c & 0x7F) && k < MAX_CONN; x++)
                    g_conn[nid][k++] = (uint8_t)x;
            } else {
                g_conn[nid][k++] = (uint8_t)(c & 0x7F);
            }
            prev = c & 0x7F;
        }
    }
    g_nconn[nid] = (uint8_t)k;
}

/*
 * Depth-first from a pin back to a DAC through mixers and selectors,
 * recording the path. Four levels is more than any codec on hand has
 * between a jack and a converter, and bounds a graph with a loop in it.
 */
static int g_path[8], g_pathsel[8], g_pathlen;

static int find_dac(int nid, int depth)
{
    int i;

    if (depth > 4 || nid < g_first || nid >= g_first + g_count) return 0;
    g_path[depth] = nid;
    if (wtype(nid) == W_OUTPUT) { g_pathlen = depth + 1; return 1; }
    if (depth > 0 && wtype(nid) != W_MIXER && wtype(nid) != W_SELECTOR)
        return 0;
    for (i = 0; i < g_nconn[nid]; i++) {
        g_pathsel[depth] = i;
        if (find_dac(g_conn[nid][i], depth + 1)) return 1;
    }
    return 0;
}

/*
 * Turn the path on: every node powered; every output amplifier unmuted
 * at its 0dB step, which the amplifier's own capabilities name; every
 * input amplifier on the chosen input unmuted; every selector set to
 * the chosen input; the DAC told the stream tag and the format; and the
 * pin's output enabled, with the headphone amplifier and the external
 * amplifier power where a pin has them. The last is a laptop speaker's
 * usual reason for silence.
 */
static int g_afg;

/*
 * **A WIDGET WITHOUT AMP-PARAMETER-OVERRIDE HAS NO AMP PARAMETERS OF ITS
 * OWN.** Widget capability bit 3 says whether it carries them; when it
 * does not, its amplifier is described by the AUDIO FUNCTION GROUP's,
 * and asking the widget itself answers nought. Nought read as the 0dB
 * step is the amplifier's BOTTOM step - ninety-odd decibels down on the
 * sixth real boot's IDT codec, which played every period correctly and
 * was not heard. QEMU's codec carries its own, which is why nothing here
 * could show it.
 */
static uint32_t out_amp_caps(int nid)
{
    if (g_caps[nid] & (1u << 3)) return param(nid, P_OUT_AMP);
    return param(g_afg, P_OUT_AMP);
}

static void power_path(void)
{
    int i;

    for (i = 0; i < g_pathlen; i++) {
        int nid = g_path[i];
        uint32_t ocaps = 0, pw = 0, gain = 0;

        verb(nid, (V_SET_POWER << 8) | 0, 0);
        if (g_caps[nid] & (1u << 2)) {              /* output amp */
            ocaps = out_amp_caps(nid);
            verb(nid, (V4_SET_AMP << 16) | 0xB000 | (ocaps & 0x7F), 0);
            verb(nid, (0xBu << 16) | 0xA000, &gain);    /* out, left */
        }
        verb(nid, (0xF05u << 8), &pw);
        kprintf("hda: node %d type %d caps 0x%08x, out amp 0x%08x -> gain "
                "0x%02x, power 0x%02x\n", nid, wtype(nid), g_caps[nid], ocaps,
                gain & 0xFF, pw & 0xFF);
        if (i + 1 < g_pathlen) {
            if (g_caps[nid] & (1u << 1))            /* input amp */
                verb(nid, (V4_SET_AMP << 16) | 0x7000 |
                     ((uint32_t)g_pathsel[i] << 8), 0);
            if (wtype(nid) == W_SELECTOR || wtype(nid) == W_PIN)
                verb(nid, (V_SET_SELECT << 8) | (uint32_t)g_pathsel[i], 0);
        }
    }

    {
        int dac = g_path[g_pathlen - 1], pin = g_path[0];
        uint32_t pcaps = param(pin, P_PIN_CAPS);

        verb(dac, (V_SET_STREAM << 8) | (STREAM_TAG << 4), 0);
        verb(dac, (V4_SET_FORMAT << 16) | FMT_48K_16_2, 0);
        verb(pin, (V_SET_PIN << 8) | 0x40 | ((pcaps & (1u << 3)) ? 0x80 : 0),
             0);
        if (pcaps & (1u << 16)) verb(pin, (V_SET_EAPD << 8) | 0x02, 0);
        {
            uint32_t cfg = 0, eapd = 0, gpio, gd = 0, ge = 0, gdir = 0;
            verb(pin, (V_GET_CONFIG << 8), &cfg);
            verb(pin, (0xF0Cu << 8), &eapd);
            kprintf("hda: pin %d config 0x%08x (device %u), caps 0x%08x%s, "
                    "EAPD reads 0x%02x\n",
                    pin, cfg, (cfg >> 20) & 0xF, pcaps,
                    (pcaps & (1u << 16)) ? ", EAPD on" : "", eapd & 0xFF);
            /* Read only: on a laptop a speaker amplifier is as often a
               GPIO line as the pin's EAPD, and which line is the board's
               business - so this says what the firmware left rather than
               guessing which bit to set. */
            gpio = param(g_afg, 0x11);
            verb(g_afg, (0xF15u << 8), &gd);
            verb(g_afg, (0xF16u << 8), &ge);
            verb(g_afg, (0xF17u << 8), &gdir);
            kprintf("hda: function group %d: %u GPIOs, data 0x%02x enable "
                    "0x%02x direction 0x%02x, out amp 0x%08x\n", g_afg,
                    gpio & 0xFF, gd & 0xFF, ge & 0xFF, gdir & 0xFF,
                    param(g_afg, P_OUT_AMP));
        }
    }
}

/* Which output pin to use: a speaker beats headphones beats a line out
   beats anything else that can output and is said to be connected. */
static int choose_path(void)
{
    static const int rank[16] = { 3, 1, 2, 4, 4, 4, 4, 4,
                                  9, 9, 9, 9, 9, 9, 9, 9 };
    int nid, best = -1, bestrank = 99, pass;

    /* A second pass ignores what the configuration says about jacks,
       because a codec whose firmware left the defaults blank says every
       pin has none - and silence is the wrong answer to a blank. */
    for (pass = 0; pass < 2 && best < 0; pass++)
    for (nid = g_first; nid < g_first + g_count; nid++) {
        uint32_t cfg = 0, pcaps;
        int r;

        if (wtype(nid) != W_PIN) continue;
        pcaps = param(nid, P_PIN_CAPS);
        if (!(pcaps & (1u << 4))) continue;          /* cannot output */
        verb(nid, (V_GET_CONFIG << 8), &cfg);
        if (pass == 0 && (cfg >> 30) == 1) continue; /* no physical jack */
        r = rank[(cfg >> 20) & 0xF];
        if (r < bestrank && find_dac(nid, 0)) { best = nid; bestrank = r; }
    }
    if (best < 0) return -1;
    find_dac(best, 0);
    return best;
}

/* ------------------------------------------------------------------ */

/*
 * A period is done: refill the ones BEHIND the controller - not the one
 * it is reading - which is ac97.c's rule in different registers.
 *
 * **EVERY PERIOD IT HAS FINISHED, NOT ONE (18.9).** The completion status
 * is one bit, so two periods finished before the handler ran read as one
 * - and refilling only the period behind the controller left the other
 * holding what it held a ring earlier, 85 ms before, which the controller
 * then played. A lot of that was the cave echo the first notebook gave
 * DOOM's gunshots; a little was the crackle after each one; QEMU never
 * let two periods finish unseen, and the recordings of the card and the
 * mix are taken before this step, so neither could show it. The next
 * period owed a refill is remembered, and every one up to the controller
 * is refilled; how often that was more than one is said on the log.
 */
static uint32_t g_next_fill;            /* the next period owed a refill */
static volatile uint32_t g_caught_up;   /* periods refilled a turn late */

static int period_done(void)
{
    uint8_t st = r8(SD(g_sd) + SD_STS);
    uint32_t cur, n = 0;
    int done = 0;

    if (st & SDSTS_BCIS) {
        cur = (r32(SD(g_sd) + SD_LPIB) / g_period_bytes) % SND_PERIODS;
        while (g_next_fill != cur && n < SND_PERIODS - 1) {
            snd_fill_period(g_periods[g_next_fill], SND_PERIOD);
            g_next_fill = (g_next_fill + 1) % SND_PERIODS;
            n++;
        }
        if (n > 1) {
            g_caught_up += n - 1;
            if (g_caught_up == n - 1 || !(g_caught_up & 1023))
                kprintf("hda: %u periods refilled a turn late so far - two "
                        "finished before the interrupt was handled\n",
                        g_caught_up);
        }
        done = 1;
    }
    w8(SD(g_sd) + SD_STS, st & (SDSTS_BCIS | SDSTS_FIFOE | SDSTS_DESE));
    return done;
}

/*
 * **A LEVEL-TRIGGERED LINE THAT NOBODY ACKNOWLEDGES IS A STORM.** The
 * sixth real boot cleared the command register's INTx disable and the
 * notebook went black before it drew anything: whatever the controller
 * then asserted for, a handler that looked only at its own stream's bit
 * and returned left the line high, and the processor never got back out
 * of it. So every source this driver can be told about is acknowledged
 * here - the stream, the response ring, the codec wake bits - and a
 * line that keeps firing with nothing of ours pending is MASKED, with a
 * line in the log saying so, and the timer refills instead.
 */
static volatile uint32_t g_spurious;

static void hda_irq(struct regs *r)
{
    uint32_t st;

    (void)r;
    st = r32(INTSTS);
    if (st & (1u << g_sd)) {
        if (period_done()) g_played++;
        g_spurious = 0;
        return;
    }
    if (st & (1u << 30)) {                      /* controller: the rings */
        w8(RIRBSTS, 0x05);
        w16(STATESTS, r16(STATESTS));
    }
    if (++g_spurious == 1000) {
        /* A line other drivers also take is theirs as much as ours: what
           looks like nothing of ours is, on IRQ 11 of the EliteBook, the
           Wi-Fi card's interrupts. Mask only a line nobody else needs. */
        if (irq_handlers(g_pci->irq) > 1) {
            kprintf("hda: irq %u fired 1000 times with nothing of ours "
                    "pending - shared, so it stays open\n",
                    (uint32_t)g_pci->irq);
            return;
        }
        irq_mask(g_pci->irq);
        kprintf("hda: irq %u fired 1000 times with nothing of ours pending "
                "(INTSTS 0x%08x) - masked, the timer refills instead\n",
                (uint32_t)g_pci->irq, st);
    }
}

/*
 * **THE FIRST REAL MACHINE'S CONTROLLER PLAYED AND NEVER INTERRUPTED.**
 * Its position moved and its refill count stayed at nought, so a stream
 * went round its four periods for ever and nothing new reached them:
 * silence. **The cause turned out not to be the interrupt at all**: the
 * PCH's no-snoop bit kept the descriptor list out of the controller's
 * sight, so nothing ever completed for it to interrupt about - see the
 * DEVC comment in hda_init. This stays because it costs nothing and a
 * machine whose line genuinely never fires will exist: ps2_poll's answer
 * for the same notebook's keyboard. When a stream has run for a fifth of
 * a second and no interrupt has come, the timer reads the period status
 * itself.
 *
 * **WHAT THIS REFILLS IS NOT COUNTED AS A REFILL**, on purpose: the
 * self-check exists to prove the interrupt arrives, and 14.6 recorded
 * a network card passing it once already. So a polled machine plays
 * and still says FAILED, which is the truth about its interrupt.
 */
static volatile int      g_running;
static volatile uint32_t g_run_ticks, g_polled;

void hda_tick(void)
{
    static uint32_t seen;

    if (!g_r || !g_running) return;
    /* One line a second into the stream saying what the controller
       thinks it is doing, whichever way it is going: a real machine's
       log is read after the fact, and "silent" has five causes. */
    if (++seen == 100)
        kprintf("hda: a second in: LPIB %u of %u, SD_STS 0x%02x, SD_CTL "
                "0x%06x, INTSTS 0x%08x, INTCTL 0x%08x, %u refilled\n",
                r32(SD(g_sd) + SD_LPIB), r32(SD(g_sd) + SD_CBL),
                (uint32_t)r8(SD(g_sd) + SD_STS),
                r32(SD(g_sd) + SD_CTL) & 0xFFFFFF, r32(INTSTS), r32(INTCTL),
                (uint32_t)g_played);
    /*
     * The interrupt works while periods keep being refilled by it -
     * unless the storm guard has masked it. **STOPPING IS THE CASE THAT
     * MATTERS, NOT NEVER STARTING**: the EliteBook's IRQ 11 is
     * edge-triggered and shared with the Wi-Fi card, so one edge lost
     * while both were raising it leaves this controller's BCIS set and
     * the line up for good - no edge ever again, for either of them,
     * while this waited for an interrupt it had already had. Reading the
     * status from the timer acknowledges it, which lets go of the line.
     */
    {
        static uint32_t last_played;

        if (g_played != last_played && g_spurious < 1000) {
            last_played = g_played;
            g_run_ticks = 0;
            return;
        }
    }
    if (++g_run_ticks < 20) return;
    if (!period_done()) return;
    if (!g_polled++)
        kprintf("hda: no interrupt from the controller for %u ticks after "
                "%u periods, refilling from the timer\n",
                (uint32_t)g_run_ticks, (uint32_t)g_played);
    /* And the witness that it KEPT going, which the first line cannot
       be: a hundred periods is about two seconds of sound. */
    if (g_polled == 100)
        kprintf("hda: 100 periods refilled from the timer\n");
}

/* The link position in bytes rather than a period index: with four
   periods an index comes back to where it was one time in four, and a
   check asking whether the card moved would read a lap as standing
   still. */
static uint32_t hda_position(void)
{
    return r32(SD(g_sd) + SD_LPIB);
}

static uint32_t hda_refills(void) { return g_played; }

static int hda_start(uint64_t phys, uint32_t period_frames, uint32_t periods)
{
    uint32_t i;

    (void)phys; (void)period_frames;

    w8(SD(g_sd) + SD_CTL, 0);
    wait8(SD(g_sd) + SD_CTL, SDCTL_RUN, 0, 10000);
    w8(SD(g_sd) + SD_CTL, SDCTL_SRST);
    wait8(SD(g_sd) + SD_CTL, SDCTL_SRST, SDCTL_SRST, 10000);
    w8(SD(g_sd) + SD_CTL, 0);
    wait8(SD(g_sd) + SD_CTL, SDCTL_SRST, 0, 10000);

    for (i = 0; i < periods; i++) {
        g_bdl[i].addr = virt_to_phys(g_periods[i]);
        g_bdl[i].len  = g_period_bytes;
        g_bdl[i].ioc  = 1;
    }
    w32(SD(g_sd) + SD_BDPL, (uint32_t)g_bdl_phys);
    w32(SD(g_sd) + SD_BDPU, (uint32_t)(g_bdl_phys >> 32));
    w32(SD(g_sd) + SD_CBL, g_period_bytes * periods);
    w16(SD(g_sd) + SD_LVI, (uint16_t)(periods - 1));
    w16(SD(g_sd) + SD_FMT, FMT_48K_16_2);
    w8(SD(g_sd) + 2, STREAM_TAG << 4);           /* stream number */

    /* EXACTLY the global enable and our stream - not OR'd into whatever
       the firmware left there, which is how a source nobody here handles
       gets to raise the line. */
    w32(INTCTL, (1u << 31) | (1u << g_sd));
    w8(SD(g_sd) + SD_CTL, SDCTL_RUN | SDCTL_IOCE);
    g_run_ticks = 0;
    g_next_fill = 0;
    g_running = 1;
    return 0;
}

static void hda_stop(void)
{
    g_running = 0;
    w8(SD(g_sd) + SD_CTL, 0);
}

static struct snd_driver g_hda = {
    "Intel HD Audio", hda_start, hda_stop, hda_position, hda_refills
};

/* ------------------------------------------------------------------ */

/* CORB and RIRB: stopped, pointed at memory, their pointers reset, and
   started. The size is the largest the controller says it has. */
static int rings(void)
{
    void *v;
    uint8_t cs = r8(CORBSIZE), rs = r8(RIRBSIZE);
    uint64_t p;

    w8(CORBCTL, 0);
    w8(RIRBCTL, 0);
    wait8(CORBCTL, 0x02, 0, 10000);
    wait8(RIRBCTL, 0x02, 0, 10000);

    g_corb_n = (cs & 0x40) ? 256 : (cs & 0x20) ? 16 : 2;
    g_rirb_n = (rs & 0x40) ? 256 : (rs & 0x20) ? 16 : 2;
    w8(CORBSIZE, (uint8_t)((cs & 0xFC) | (g_corb_n == 256 ? 2 :
                                          g_corb_n == 16 ? 1 : 0)));
    w8(RIRBSIZE, (uint8_t)((rs & 0xFC) | (g_rirb_n == 256 ? 2 :
                                          g_rirb_n == 16 ? 1 : 0)));

    p = phys_alloc(1, MEM_4GB);
    if (!p) return -1;
    v = phys_to_virt(p);
    {
        uint32_t i;
        for (i = 0; i < PAGE_SIZE; i++) ((uint8_t *)v)[i] = 0;
    }
    g_corb = (volatile uint32_t *)v;            /* 1K at the start */
    g_rirb = (volatile uint64_t *)((uint8_t *)v + 2048);
    g_corb_phys = p;
    g_rirb_phys = p + 2048;

    w32(CORBLBASE, (uint32_t)g_corb_phys);
    w32(CORBUBASE, (uint32_t)(g_corb_phys >> 32));
    w16(CORBRP, 0x8000);                        /* reset the read pointer */
    udelay(100);
    w16(CORBRP, 0);
    udelay(100);
    w16(CORBWP, 0);

    w32(RIRBLBASE, (uint32_t)g_rirb_phys);
    w32(RIRBUBASE, (uint32_t)(g_rirb_phys >> 32));
    w16(RIRBWP, 0x8000);                        /* reset the write pointer */
    w16(RINTCNT, 1);
    g_rirb_rp = 0;

    /*
     * **THE RIRB'S INTERRUPT BIT IS ON, ALTHOUGH THIS DRIVER POLLS.**
     * QEMU's controller stops taking commands once it has given RINTCNT
     * responses, and starts again only when the response-interrupt flag
     * is set and then cleared - and that flag is set only with this bit
     * on. With it off the first verb was answered and the second sat in
     * the ring for ever, measured: CORB write pointer 2, read pointer 1.
     * Real hardware treats RINTCNT as an interrupt threshold and nothing
     * more, and without INTCTL's controller-interrupt enable - which
     * stays off - the bit raises no PCI interrupt on either.
     */
    w8(CORBCTL, 0x02);
    w8(RIRBCTL, 0x03);
    return 0;
}

int hda_init(struct snd_driver **out)
{
    uint32_t i, fg = 0, n;
    uint16_t gcap, states;
    int nid;

    *out = NULL;
    g_pci = pci_find_class(PCI_CLASS_MULTIMEDIA, 0x03);
    if (!g_pci) return -1;
    if (g_hda_off) {
        kprintf("hda: %04x:%04x left alone - the boot menu said hda=off\n",
                (uint32_t)g_pci->vendor, (uint32_t)g_pci->device);
        g_pci = NULL;
        return -1;
    }
    if (!g_pci->bar[0] || g_pci->bar_is_io[0] ||
        g_pci->bar[0] >= DIRECT_SIZE) {
        kprintf("hda: no usable BAR\n");
        return -1;
    }
    pci_enable(g_pci);
    g_r = (volatile uint8_t *)phys_to_virt(g_pci->bar[0]);

    /* Through reset and out of it, then time for the codecs to say they
       are there - 521 microseconds by the specification. */
    w32(GCTL, r32(GCTL) & ~1u);
    wait8(GCTL, 1, 0, 100000);
    udelay(100);
    w32(GCTL, r32(GCTL) | 1u);
    if (wait8(GCTL, 1, 1, 100000) < 0) {
        kprintf("hda: controller would not leave reset\n");
        return -1;
    }
    udelay(1000);

    gcap   = r16(GCAP);
    states = r16(STATESTS);
    if (!(gcap >> 12)) {
        kprintf("hda: controller has no output streams\n");
        return -1;
    }
    g_sd = (gcap >> 8) & 0xF;                   /* first output stream */
    if (!states) {
        kprintf("hda: no codec answered the reset\n");
        return -1;
    }
    for (g_cad = 0; g_cad < 15; g_cad++)
        if (states & (1u << g_cad)) break;

    if (rings() < 0) return -1;

    /* The root's children are function groups; the audio one's children
       are widgets. */
    n = param(0, P_NODE_COUNT);
    for (i = 0; i < (n & 0xFF); i++) {
        int f = (int)((n >> 16) & 0xFF) + (int)i;
        if ((param(f, P_FG_TYPE) & 0xFF) == 1) { fg = (uint32_t)f; break; }
    }
    g_afg = (int)fg;
    if (!fg) {
        kprintf("hda: codec %d has no audio function group\n", g_cad);
        return -1;
    }
    verb((int)fg, (V_SET_POWER << 8) | 0, 0);
    n = param((int)fg, P_NODE_COUNT);
    g_first = (int)((n >> 16) & 0xFF);
    g_count = (int)(n & 0xFF);
    if (g_first + g_count > MAX_NODES) g_count = MAX_NODES - g_first;

    for (nid = g_first; nid < g_first + g_count; nid++) {
        g_caps[nid] = param(nid, P_WIDGET_CAPS);
        if (g_caps[nid] & (1u << 8)) read_conn(nid);
    }

    nid = choose_path();
    if (nid < 0) {
        kprintf("hda: no output pin reaches a DAC\n");
        return -1;
    }
    power_path();

    /* The stream: a descriptor list over the periods, 128-byte aligned,
       and the periods themselves below 4GB. */
    g_period_bytes = SND_PERIOD * SND_CHANNELS * sizeof(int16_t);
    {
        uint64_t p = phys_alloc(1, MEM_4GB);
        if (!p) return -1;
        g_bdl = (struct bdle *)phys_to_virt(p);
        g_bdl_phys = p;
    }
    for (i = 0; i < SND_PERIODS; i++) {
        uint32_t frames = (g_period_bytes + PAGE_SIZE - 1) / PAGE_SIZE, j;
        uint64_t p = phys_alloc(frames, MEM_4GB);
        if (!p) return -1;
        g_periods[i] = (int16_t *)phys_to_virt(p);
        for (j = 0; j < g_period_bytes / 2; j++) g_periods[i][j] = 0;
    }

    /*
     * Three things that decide whether the interrupt reaches the PIC,
     * each put right where it can be and SAID, because the first real
     * machine's never arrived and nothing here could tell which:
     *
     *   - the command register's INTx disable, bit 10, which pci_enable
     *     leaves as the firmware set it;
     *   - TCSEL, config 0x44, on Intel's controllers: the traffic class
     *     the stream's DMA is tagged with, which Linux clears because
     *     firmware has been seen to leave it set and the stream then
     *     misbehaves;
     *   - and the PIC's own trigger mode for the line, ELCR at 0x4D0 and
     *     0x4D1, which the firmware sets and this only reads: a PCI line
     *     is level-triggered, and an edge-mode PIC on a line held high
     *     sees one interrupt or none.
     */
    {
        uint16_t cmd = pci_read16(g_pci, 0x04);
        uint16_t elcr = (uint16_t)(inb(0x4D0) | (inb(0x4D1) << 8));

        /* Every interrupt source quiet and every status clear BEFORE the
           line can be heard: the wake enables, the response ring's flag,
           the codec state bits and whatever INTCTL the firmware left. */
        w32(INTCTL, 0);
        w16(0x0C, 0);                           /* WAKEEN */
        w8(RIRBSTS, 0x05);
        w16(STATESTS, r16(STATESTS));

        if (cmd & (1u << 10)) pci_write16(g_pci, 0x04, (uint16_t)(cmd & ~(1u << 10)));
        if (g_pci->vendor == 0x8086) {
            uint16_t tc = pci_read16(g_pci, 0x44);
            /*
             * **AND DEVC'S NO-SNOOP BIT, config 0x78 bit 11, on Intel's
             * PCH and SCH controllers.** Set, the controller's DMA reads
             * RAM without asking the processor's caches - so the
             * descriptor list and every period this driver writes sit in
             * a cache line the controller never sees. The stream then
             * runs over whatever was in memory: the position moves, no
             * descriptor it reads carries IOC, so nothing completes and
             * nothing interrupts, and what reaches the codec is not our
             * samples. That is exactly the sixth real boot's log - LPIB
             * moving, refills nought, no BCIS for the timer to find -
             * and Linux clears this bit for the same family.
             */
            uint16_t devc = pci_read16(g_pci, 0x78);
            if (tc & 7) pci_write16(g_pci, 0x44, (uint16_t)(tc & ~7u));
            if (devc & (1u << 11))
                pci_write16(g_pci, 0x78, (uint16_t)(devc & ~(1u << 11)));
            kprintf("hda: command 0x%04x%s, TCSEL %u%s, DEVC 0x%04x%s, "
                    "ELCR 0x%04x (irq %u %s)\n",
                    (uint32_t)cmd, (cmd & (1u << 10)) ? " - INTx was disabled" : "",
                    (uint32_t)(tc & 7), (tc & 7) ? " - cleared" : "",
                    (uint32_t)devc, (devc & (1u << 11)) ? " - no-snoop cleared" : "",
                    (uint32_t)elcr, (uint32_t)g_pci->irq,
                    (elcr >> g_pci->irq) & 1 ? "level" : "edge");
        } else {
            kprintf("hda: command 0x%04x%s, ELCR 0x%04x (irq %u %s)\n",
                    (uint32_t)cmd, (cmd & (1u << 10)) ? " - INTx was disabled" : "",
                    (uint32_t)elcr, (uint32_t)g_pci->irq,
                    (elcr >> g_pci->irq) & 1 ? "level" : "edge");
        }
    }

    pci_irq_claim(g_pci);
    irq_install(g_pci->irq, hda_irq);
    irq_unmask(g_pci->irq);

    kprintf("hda: %04x:%04x, codec %d vendor %08x, %d widgets, output pin "
            "%d through %d nodes to DAC %d, stream %d, irq %u\n",
            (uint32_t)g_pci->vendor, (uint32_t)g_pci->device, g_cad,
            param(0, 0), g_count, g_path[0], g_pathlen,
            g_path[g_pathlen - 1], g_sd, (uint32_t)g_pci->irq);

    hda_start(0, SND_PERIOD, SND_PERIODS);
    *out = &g_hda;
    return 0;
}
