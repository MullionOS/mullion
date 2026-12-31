/*
 * sb.c - a Sound Blaster 2.0's DSP at 220h, and channel 1 of the 8237.
 *
 * Written from the card's documented programming interface: the reset
 * port and its 0xAA, the read-data, write-command and read-status ports,
 * and the command bytes a DSP 2.01 answers. Where the DOS extender had a
 * Sound Blaster of its own since 18.3 this is the same card moved out of
 * dpmi.c so the interpreter can have it too, with three things changed
 * that a program can hear or count:
 *
 *   - THE SAMPLES ARE FETCHED AT THE OUTPUT'S RATE. Each 48 kHz output
 *     sample moves the DSP's own position on by rate/48000, and every
 *     whole step fetches a byte by DMA - so the DMA channel's count, the
 *     block's interrupt and what reaches the mixer are one clock, and a
 *     rate changed between blocks takes effect at the next byte. The
 *     extender's had opened the mixer at the program's first rate and
 *     never changed it.
 *
 *   - IT INTERPOLATES, on adlib.c's terms: the mixer's own resampling is
 *     nearest neighbour, which its header says is wrong for anything a
 *     person listens to.
 *
 *   - THE 8237 IS AN 8237: base and current registers, a count that runs
 *     down through zero to terminal count, the mask bit set there in
 *     single mode and the registers reloaded in auto-initialise mode -
 *     and a masked channel STALLS the DSP, which waits for a byte that
 *     never comes. And 91h, high-speed single-cycle, takes no argument:
 *     its length is the one 48h set. The extender's took two and ate
 *     the next command.
 *
 * The FM half is adlib.c, at 228h and 229h as well as 388h.
 */
#include "sb.h"
#include "adlib.h"
#include "snd.h"
#include "kalloc.h"
#include "serial.h"
#include "vfs.h"
#include "riff.h"

#define SB_BASE  0x220
#define OUT_RATE SND_RATE
#define CHUNK    256
/* What the mixer keeps queued, three periods: about 64 ms - see
   snd_cushion. The same in adlib.c, so music and effects line up. */
#define CUSHION  (3 * SND_PERIOD)

int g_sb_capture = 0;

static sb_mem_fn g_mem;
static int       g_on;
static uint64_t  g_t0, g_done;          /* output samples since the start */

/* The DSP. */
static int       g_reset, g_spk, g_play, g_auto, g_silent, g_high;
static int       g_stereo, g_signed;     /* the SB16 forms' mode byte */
static int       g_prost;               /* stereo by the Pro's mixer: the
                                           rate counts bytes, not frames */
static int       g_irq;
static uint32_t  g_raises;
static uint8_t   g_rd[8], g_rd_last;
static int       g_rdn, g_rdr;
static uint8_t   g_cmd, g_args[4], g_testreg;
static int       g_need, g_have;
static uint32_t  g_rate, g_block, g_left, g_bytes;
static int16_t   g_hold, g_holdr;       /* what the DAC is holding        */

/*
 * **THE MIXER, AS AN SB PRO HAD IT**, at 224h and 225h: an index and a
 * value. Its volumes are kept and read back and change nothing - the
 * mixer's own levels are this kernel's - and register 0Eh's bit 1 is
 * what makes an 8-bit transfer stereo, its bytes alternating left and
 * right. A reset, register 00h, puts the levels back to what a card came
 * up with.
 */
static uint8_t   g_mix[256], g_mixidx;

static void mix_reset(void)
{
    int i;
    for (i = 0; i < 256; i++) g_mix[i] = 0;
    g_mix[0x04] = 0x99;                 /* voice                          */
    g_mix[0x0A] = 0x00;                 /* microphone                     */
    g_mix[0x0C] = 0x00;                 /* input                          */
    g_mix[0x0E] = 0x00;                 /* output: mono, filter in        */
    g_mix[0x22] = 0x99;                 /* master                         */
    g_mix[0x26] = 0x99;                 /* FM                             */
    g_mix[0x28] = 0x00;                 /* CD                             */
    g_mix[0x2E] = 0x00;                 /* line                           */
}

/* Channel 1 of the 8237. */
static uint16_t  g_base_addr, g_base_count, g_cur_addr, g_cur_count;
static uint8_t   g_page, g_mode, g_mask, g_status;
static int       g_ff;
static uint16_t  g_latch;                /* the 16 bits a read is giving */

/* The output. */
static struct snd_stream *g_snd;
static int16_t   g_a, g_b;               /* the samples either side, left */
static int16_t   g_ar, g_br;             /*                          right */
static uint32_t  g_frac;                 /* 16.16, between g_a and g_b    */
static int       g_test;                 /* the self-check: no mixer      */
static int16_t  *g_sink;                 /* a capture, or the self-check  */
static uint32_t  g_sinkn, g_sinkmax;

/* Blocks that ended while the last one's interrupt was still waiting to
   be acknowledged - the card moving into a part of the buffer the
   program may not have refilled yet, which is heard as a click - and
   the most output frames one pump made at once. Said at the end. */
static uint32_t  g_late, g_burst;

/* How long the program took to acknowledge an interrupt, in the card's
   time: the delay a real card never had, said at the end. */
static uint64_t g_irq_at;
static uint32_t g_lat_n, g_lat_max;
static uint64_t g_lat_sum;
static uint64_t g_pump_us;

static void dsp_irq(void)
{
    if (g_irq) g_late++;
    if (g_irq >= 4) return;
    if (!g_irq) { g_raises++; g_irq_at = g_pump_us; }
    g_irq++;
}

/* The program read 22Eh. A block that ended before it did is still owed
   its interrupt, so the line goes down and straight back up. */
static void dsp_ack(void)
{
    if (!g_irq) return;
    if (g_pump_us >= g_irq_at) {
        uint32_t d = (uint32_t)(g_pump_us - g_irq_at);
        g_lat_sum += d; g_lat_n++;
        if (d > g_lat_max) g_lat_max = d;
    }
    if (--g_irq) { g_raises++; g_irq_at = g_pump_us; }
}

int      sb_irq_pending(void) { return g_irq != 0; }
uint32_t sb_irq_raises(void)  { return g_raises; }
uint32_t sb_bytes_played(void) { return g_bytes; }

static void reply(uint8_t v)
{
    if (g_rdn < 8) g_rd[g_rdn++] = v;
}

/* One byte from memory by DMA, or 0 when the channel will not give one. */
static int dma_fetch(uint8_t *v)
{
    uint32_t a;

    if (g_mask) return 0;
    a = (uint32_t)g_page << 16 | g_cur_addr;
    *v = a < 0x100000 && g_mem ? g_mem(a) : 0x80;
    g_cur_addr = (uint16_t)(g_cur_addr + ((g_mode & 0x20) ? -1 : 1));
    if (g_cur_count-- == 0) {
        g_status |= 0x02;                       /* terminal count */
        if (g_mode & 0x10) {
            g_cur_addr = g_base_addr;
            g_cur_count = g_base_count;
        } else {
            g_mask = 1;
        }
    }
    return 1;
}

/*
 * **AN AUTO-INITIALISED BLOCK THAT ENDS WAITS FOR ITS ACKNOWLEDGEMENT.** A
 * real card is fetched a sample at a time, so a program's handler - run
 * microseconds after the interrupt - has always refilled the part of its
 * buffer the card reaches next. This one is advanced in bursts, whenever
 * the kernel next has control, up to 60 ms at a time on the first
 * notebook, so it ran on into blocks DOOM had not refilled yet and played
 * what they held a cycle before. Waiting only at a SECOND unacknowledged
 * block took away the cave DOOM's gunshots had and left a short crackle
 * at the end of each: the first block after an interrupt was still read
 * before the handler ran. So the card stops at every block end until the
 * program's handler is DONE, or for STALL_US at most, and the time it
 * owes is caught up afterwards; the mixer's cushion absorbs the wait. A
 * single-cycle block stops the DSP anyway. Not in the self-check, whose
 * blocks are deliberately not acknowledged.
 *
 * **DONE IS THE END OF INTERRUPT, NOT THE ACKNOWLEDGEMENT.** DMX reads
 * 22Eh first and then mixes the next block, so a wait released at the
 * acknowledgement let a timer tick move the card on while DOOM was still
 * mixing - and it read that block empty. A recording on the first
 * notebook had 36 block-long silences inside sounds in 20 seconds, where
 * QEMU's had 3: the crackle after every gunshot, measured. The wait ends
 * at the acknowledgement AND an end of interrupt after it, which a
 * handler sends when it has finished.
 */
#define STALL_US 40000u
static int      g_stall, g_stall_eoi;
static uint64_t g_stall_us;
static uint32_t g_stalls;

/*
 * **A PROGRAM THAT WATCHES THE COUNT SEES EVERY BLOCK (18.9).** DOOM's
 * sound library does not mix in the card's interrupt at all: a 140 Hz
 * timer service reads the DMA count and mixes the ONE block after the one
 * the card is in - read off DOOM.EXE, at 124870h, with the position read
 * at 118FB0h - and keeps no note of what it has mixed. Its timer ticks
 * reach it in bunches here, whenever there is a chance to deliver them,
 * so the card could move two blocks between two of them and the block in
 * between was never mixed: a block-long hole in a gunshot, the crackle
 * the first notebook had, every 70 ms or so. So for a program that reads
 * the count while it plays, the card does not play the last bytes of a
 * block until the program has looked at least once during it - CWAIT_AT
 * bytes from the end, so that what it reads is still inside the block -
 * or for STALL_US at most.
 */
#define CWAIT_AT 8
static int      g_cstall, g_tracks;
static uint64_t g_cstall_us;
static uint32_t g_blk_reads, g_count_reads, g_cstalls, g_cstall_late;
/* Only an end of interrupt AFTER the acknowledgement counts: one the
   timer's handler sent while the card's was still waiting says nothing
   about the block. */
void sb_eoi(void) { if (g_stall && !g_irq) g_stall_eoi = 1; }

/*
 * **A SILENT BLOCK INSIDE A SOUND IS RECORDED (18.9).** A recording on
 * the first notebook had block-long silences in the middle of DOOM's
 * sounds, every 70 ms or so while anything loud played - the crackle -
 * and the counters said nothing about why. Each block's loudest byte is
 * kept; a block that is all silence between two that are not is written
 * down with where in the program's DMA buffer it was and how the wait
 * before it ended, and the first sixteen are said when the card stops.
 */
static uint8_t  g_blk_peak, g_prev_peak;
static uint32_t g_blk_start;            /* the DMA offset it began at */
static uint32_t g_holes, g_late_mix;
static uint32_t g_chk_addr, g_chk_len;   /* a silent block, looked at again */
static struct { uint32_t off, waited_us; uint8_t how, before; } g_hole[16];
static int      g_last_how;             /* 0 none, 1 released, 2 timed out */
static uint32_t g_last_wait_us, g_timeouts, g_released;

static void block_end(void)
{
    uint8_t pk = g_blk_peak;

    /*
     * **WAS IT SILENT, OR READ TOO SOON?** A block that was all silence
     * when the card read it is read again one block later: if the program
     * has put sound in it since, the card got there before the mixing did
     * - a dropout - where a block still silent was a gap between sounds.
     * Only that tells the two apart; the count alone swung from 0 to 32
     * between two runs of the same code.
     */
    if (g_chk_len && g_mem) {
        uint32_t k, a = (uint32_t)g_page << 16;
        for (k = 0; k < g_chk_len; k++)
            if (g_mem(a | (uint16_t)(g_chk_addr + k)) != 0x80) {
                g_late_mix++;
                break;
            }
        g_chk_len = 0;
    }
    if (g_auto && !g_test && pk == 0 && g_prev_peak >= 8 && !g_signed) {
        g_chk_addr = g_blk_start;
        g_chk_len = g_block;
    }

    if (g_auto && !g_test) {
        /* this block silent, the one before loud: a hole, until the next
           block says whether the sound went on */
        if (pk == 0 && g_prev_peak >= 8) {
            g_hole[g_holes & 15].off = g_blk_start;
            g_hole[g_holes & 15].how = (uint8_t)g_last_how;
            g_hole[g_holes & 15].waited_us = g_last_wait_us;
            g_hole[g_holes & 15].before = g_prev_peak;
        }
        if (g_prev_peak == 0 && pk >= 8 && g_hole[g_holes & 15].before)
            g_holes++;                  /* sound on both sides: counted */
        else if (g_prev_peak == 0)
            g_hole[g_holes & 15].before = 0;
        g_prev_peak = pk;
    }
    g_blk_peak = 0;
    g_blk_start = g_cur_addr;
    g_blk_reads = 0;

    if (g_auto && !g_test) {
        g_stall = 1;
        g_stall_eoi = 0;
        g_stall_us = g_pump_us;
        g_stalls++;
    }
    dsp_irq();
    if (g_auto) {
        g_left = g_block;
    } else {
        g_play = 0;
        g_silent = 0;
        g_high = 0;
    }
}

/* A byte of the block, as a sample from -128 to 127; 0 when the channel
   will not give one. A block's length counts bytes, both channels of a
   stereo frame among them. */
static int fetch_one(int *smp)
{
    uint8_t v;

    if (!dma_fetch(&v)) return 0;               /* waiting for the channel */
    *smp = g_signed ? (int)(int8_t)v : (int)v - 128;
    {
        int m = *smp < 0 ? -*smp : *smp;
        if (m > g_blk_peak) g_blk_peak = (uint8_t)(m > 255 ? 255 : m);
    }
    g_bytes++;
    if (--g_left == 0) block_end();
    return 1;
}

/* The DSP's next frame: by DMA, a byte of a silence block, or whatever
   the DAC was left holding. A stereo frame is two bytes, left first; a
   mono one is heard in both channels. */
static void next_source(int16_t *l, int16_t *r)
{
    int a, b;

    *l = g_hold; *r = g_holdr;
    if (!g_play) return;
    if (g_silent) {
        g_hold = g_holdr = 0;
        *l = *r = 0;
        if (--g_left == 0) block_end();
        return;
    }
    if (!fetch_one(&a)) return;
    b = a;
    if (g_stereo && g_play && !fetch_one(&b)) b = a;
    g_hold = (int16_t)(a << 8);
    g_holdr = (int16_t)(b << 8);
    *l = g_hold; *r = g_holdr;
}

/* Each new shape of transfer once, which is what says how a driver uses
   the card: single blocks it chains itself, or one block the DSP
   repeats - and how long a block is at what rate. */
static uint32_t g_said_len, g_said_rate, g_said;
static int      g_said_kind;

/*
 * **A RESET LEAVES THE BLOCK SIZE AT 2048 BYTES.** Command 48h sets the
 * length 1Ch and 90h repeat, and Jazz Jackrabbit's driver never sends
 * it: it sends 1Ch and then FFh 07h, a length in the 14h shape that a
 * 2.0 DSP takes as two commands it does not know. So what it plays with
 * is the size the DSP had from its reset, and with that at one byte
 * the card interrupted twelve thousand times a second. 2048 is what the
 * driver meant to say, and a choice - no card on hand has been read.
 */
#define DEFAULT_BLOCK 0x800

static void start(uint32_t len, int autoinit, int silent, uint8_t mode)
{
    int kind = silent ? 2 : autoinit;

    g_left = len ? len : 1;
    /* what an auto-initialised block repeats is the length it started
       with, whichever command set it */
    if (autoinit) g_block = g_left;
    /* An SB16 form says stereo in its mode byte, with its rate in frames;
       the Pro's 8-bit commands take it from the mixer, with the time
       constant counting bytes - so its frames come at half the rate. */
    g_stereo = (mode & 0x20) != 0 || (!mode && (g_mix[0x0E] & 0x02));
    g_prost = !(mode & 0x20) && g_stereo;
    g_signed = (mode & 0x10) != 0;
    g_auto = autoinit;
    g_silent = silent;
    g_play = 1;
    if (!g_test && g_said < 8 && (len != g_said_len || g_rate != g_said_rate
                                  || kind != g_said_kind)) {
        static const char *const what[] = {
            "single-cycle", "auto-initialised", "silence"
        };
        g_said++;
        g_said_len = len; g_said_rate = g_rate; g_said_kind = kind;
        kprintf("blaster: %s %sblocks of %u bytes at %u Hz%s%s\n", what[kind],
                g_high ? "high-speed " : "", len, g_rate,
                g_stereo ? ", stereo" : "", g_signed ? ", signed" : "");
    }
}

static void command(uint8_t v)
{
    if (g_need) {
        g_args[g_have++] = v;
        if (g_have < g_need) return;
        g_need = 0;
        /* The SB16's 8-bit forms, C0h to CFh: a mode byte and a length,
           with bit 2 saying auto-initialised. A 2.0 has none, and a
           driver that sends them anyway - Descent's does, to a DSP that
           says 2.01 - is served rather than left waiting for a block
           that never ends. */
        if ((g_cmd & 0xF0) == 0xC0) {
            start(((uint32_t)g_args[2] << 8 | g_args[1]) + 1, (g_cmd & 4) != 0, 0,
                  g_args[0]);
            return;
        }
        switch (g_cmd) {
        case 0x10:                                  /* direct DAC */
            g_hold = (int16_t)(((int)g_args[0] - 128) << 8);
            break;
        case 0x40: g_rate = 1000000u / (256u - g_args[0]); break;
        case 0x41: case 0x42:                       /* SB16, accepted */
            g_rate = (uint32_t)g_args[0] << 8 | g_args[1];
            break;
        case 0x48:
            g_block = ((uint32_t)g_args[1] << 8 | g_args[0]) + 1;
            break;
        case 0x14:
            start(((uint32_t)g_args[1] << 8 | g_args[0]) + 1, 0, 0, 0);
            break;
        case 0x80:
            start(((uint32_t)g_args[1] << 8 | g_args[0]) + 1, 0, 1, 0);
            break;
        case 0xE0: reply((uint8_t)~g_args[0]); break;
        case 0xE4: g_testreg = g_args[0]; break;
        }
        return;
    }
    g_cmd = v;
    g_have = 0;
    if ((v & 0xF0) == 0xC0) { g_need = 3; return; }
    switch (v) {
    case 0x10: case 0x40: case 0xE0: case 0xE4: g_need = 1; return;
    case 0x14: case 0x41: case 0x42: case 0x48: case 0x80: g_need = 2; return;
    case 0x1C: start(g_block, 1, 0, 0); return;
    case 0x90: g_high = 1; start(g_block, 1, 0, 0); return;
    case 0x91: g_high = 1; start(g_block, 0, 0, 0); return;
    case 0x20: reply(0x80); return;                 /* direct ADC: silence */
    case 0xD0: g_play = 0; return;
    case 0xD4: if (g_left) g_play = 1; return;
    case 0xD1: g_spk = 1; return;
    case 0xD3: g_spk = 0; return;
    case 0xD8: reply(g_spk ? 0xFF : 0x00); return;
    case 0xDA: case 0xD9: g_auto = 0; return;       /* end after this block */
    case 0xE1: reply(3); reply(2); return;          /* DSP 3.02: a Pro 2 */
    case 0xE8: reply(g_testreg); return;
    case 0xF2: dsp_irq(); return;
    }
    /* The DSP ignores a command it does not know, as a 2.0 did - which
       is what Jazz Jackrabbit's FFh 07h after 1Ch counts on. Said once
       a command. */
    {
        static uint8_t said[32];
        if (!(said[v >> 3] & (1u << (v & 7)))) {
            said[v >> 3] |= (uint8_t)(1u << (v & 7));
            kprintf("blaster: DSP command 0x%x is not here, ignored\n", v);
        }
    }
}

static void dma_reg(uint16_t *r, uint8_t v)
{
    if (!g_ff) *r = (uint16_t)((*r & 0xFF00) | v);
    else       *r = (uint16_t)((*r & 0x00FF) | (uint16_t)v << 8);
    g_ff ^= 1;
}

int sb_out(uint16_t port, uint8_t v, uint64_t us)
{
    /* The FM chip at 388h, at 228h as on every card, and at 220h as on a
       Pro; 222h and 223h are an OPL3's second bank, which this OPL2 has
       not got. */
    if (port == 0x388 || port == 0x389 || port == SB_BASE + 8 || port == SB_BASE + 9
        || port == SB_BASE || port == SB_BASE + 1) {
        adlib_out(port, v, us);
        return 1;
    }
    if (port == SB_BASE + 2 || port == SB_BASE + 3) return 1;
    if (port == SB_BASE + 4) { g_mixidx = v; return 1; }
    if (port == SB_BASE + 5) {
        if (g_mixidx == 0x00) mix_reset();
        else g_mix[g_mixidx] = v;
        return 1;
    }
    sb_pump(us);
    switch (port) {
    case SB_BASE + 0x6:
        if (v & 1) g_reset = 1;
        else if (g_reset) {
            g_reset = 0;
            g_play = g_auto = g_silent = g_high = 0;
            g_need = 0; g_rdn = g_rdr = 0;
            g_block = DEFAULT_BLOCK;
            g_irq = 0;
            reply(0xAA);
        }
        return 1;
    case SB_BASE + 0xC:
        /* In high-speed mode the DSP takes no command until the block
           ends - which for the auto-initialised form is never, so only
           a reset leaves it. */
        if (!(g_high && g_play)) command(v);
        return 1;
    case SB_BASE + 0x7: case SB_BASE + 0xA: case SB_BASE + 0xB:
    case SB_BASE + 0xD: case SB_BASE + 0xE: case SB_BASE + 0xF:
        return 1;

    /* The 8237's channel 1. */
    case 0x02: dma_reg(&g_base_addr, v); g_cur_addr = g_base_addr; return 1;
    case 0x03: dma_reg(&g_base_count, v); g_cur_count = g_base_count; return 1;
    case 0x83: g_page = v; return 1;
    case 0x0A: if ((v & 3) == 1) g_mask = (v >> 2) & 1; return 1;
    case 0x0B: if ((v & 3) == 1) g_mode = v; return 1;
    case 0x0C: g_ff = 0; return 1;
    case 0x0D: g_mask = 1; g_ff = 0; g_status = 0; return 1;   /* master clear */
    case 0x0E: g_mask = 0; return 1;                         /* all unmasked */
    case 0x0F: g_mask = (v >> 1) & 1; return 1;
    case 0x00: case 0x01: case 0x04: case 0x05: case 0x06: case 0x07:
    case 0x08: case 0x09: case 0x81: case 0x82: case 0x87:
    case 0x89: case 0x8A: case 0x8B:
        return 1;                               /* the other channels */
    }
    return 0;
}

int sb_in(uint16_t port, uint8_t *v, uint64_t us)
{
    if (port == 0x388 || port == 0x389 || port == SB_BASE + 8 || port == SB_BASE + 9
        || port == SB_BASE || port == SB_BASE + 1) {
        *v = adlib_in(port, us);
        return 1;
    }
    if (port == SB_BASE + 2 || port == SB_BASE + 3) { *v = 0xFF; return 1; }
    if (port == SB_BASE + 4) { *v = g_mixidx; return 1; }
    if (port == SB_BASE + 5) { *v = g_mix[g_mixidx]; return 1; }
    sb_pump(us);
    switch (port) {
    case SB_BASE + 0xA:
        if (g_rdr < g_rdn) g_rd_last = g_rd[g_rdr++];
        if (g_rdr >= g_rdn) g_rdn = g_rdr = 0;
        *v = g_rd_last;
        return 1;
    case SB_BASE + 0xC: *v = 0x00; return 1;    /* ready for a command */
    case SB_BASE + 0xE:
        dsp_ack();
        *v = (uint8_t)(g_rdr < g_rdn ? 0x80 : 0x00);
        return 1;
    case SB_BASE + 0x6: case SB_BASE + 0x7: case SB_BASE + 0xB:
    case SB_BASE + 0xD: case SB_BASE + 0xF:
        *v = 0xFF;
        return 1;
    /*
     * **THE TWO HALVES ARE ONE READING.** A program reads the current
     * address or count a byte at a time, low then high, and this card is
     * advanced on every port access - so between the two it could move
     * on by a whole burst, and the program was handed the low byte of one
     * position and the high byte of another, blocks away. DOOM's sound
     * library mixes ahead of where that says the card is; mixing at the
     * wrong place left block-long holes in the middle of its gunshots, the
     * crackle the first notebook had, measured against the pistol sound in
     * the WAD. A real 8237 moves a byte in 90 us and the two reads take
     * one; so the value is taken at the low byte and its high byte given
     * from that.
     */
    case 0x02: case 0x03:
        if (!g_ff) {
            g_latch = port == 0x02 ? g_cur_addr : g_cur_count;
            if (g_play) {
                g_blk_reads++;
                if (++g_count_reads > 16) g_tracks = 1;
            }
        }
        *v = (uint8_t)(g_ff ? g_latch >> 8 : g_latch);
        g_ff ^= 1;
        return 1;
    case 0x08: *v = g_status; g_status = 0; return 1;
    case 0x83: *v = g_page; return 1;
    case 0x00: case 0x01: case 0x04: case 0x05: case 0x06: case 0x07:
        *v = 0xFF;
        return 1;
    }
    return 0;
}

/* k stereo frames. A capture, and the self-check, keep the middle of
   each - except g_tl and g_tr, the self-check's last frame. */
static int16_t g_tl, g_tr;

static void out_put(const int16_t *s, uint32_t k)
{
    uint32_t i;

    if (g_snd) snd_write(g_snd, s, k);
    if (k) { g_tl = s[2 * k - 2]; g_tr = s[2 * k - 1]; }
    /* a capture starts at the first sample, not at the program's start */
    if (!g_snd && !g_test) return;
    for (i = 0; i < k && g_sink && g_sinkn < g_sinkmax; i++)
        g_sink[g_sinkn++] = (int16_t)(((int)s[2 * i] + s[2 * i + 1]) / 2);
}

/* The source moves on by the samples the output has passed - unless a
   program that watches the count has not looked during this block yet,
   when it waits; see CWAIT_AT. Answers 0 while waiting. */
static int src_advance(void)
{
    while (g_frac >= 0x10000) {
        if (g_auto && g_play && !g_silent && !g_test && g_tracks
            && g_left == CWAIT_AT && !g_blk_reads) {
            if (!g_cstall) { g_cstall = 1; g_cstall_us = g_pump_us; g_cstalls++; }
            return 0;
        }
        g_frac -= 0x10000;
        g_a = g_b;
        g_ar = g_br;
        next_source(&g_b, &g_br);
    }
    return 1;
}

void sb_pump(uint64_t us)
{
    static int16_t buf[2 * CHUNK];
    uint64_t want, n;
    uint32_t step, k = 0;

    if (!g_on) return;
    g_pump_us = us;
    if (g_stall) {
        if ((g_irq || !g_stall_eoi) && us - g_stall_us < STALL_US) return;
        g_last_how = (g_irq || !g_stall_eoi) ? 2 : 1;
        g_last_wait_us = (uint32_t)(us - g_stall_us);
        if (g_last_how == 2) g_timeouts++; else g_released++;
        g_stall = 0;
    }
    if (g_cstall) {
        if (!g_blk_reads && us - g_cstall_us < STALL_US) return;
        if (!g_blk_reads) g_cstall_late++;
        g_cstall = 0;
    }
    want = (us - g_t0) * OUT_RATE / 1000000;
    if (want <= g_done) return;
    n = want - g_done;
    g_done = want;
    if (g_play && n > g_burst) g_burst = (uint32_t)n;
    /* A program that stopped for half a second has a gap, not a backlog
       to be played at speed. */
    if (n > OUT_RATE / 2) n = CHUNK;
    /* Nothing playing, nothing heard yet: there is nothing to keep in step. */
    if (!g_play && !g_snd && !g_sink && !g_hold && !g_holdr) return;

    if (!g_snd && !g_test && g_spk && (g_play || g_hold || g_holdr) && snd_available()) {
        static const int16_t z[512];
        int i;
        g_snd = snd_open(OUT_RATE, 2);
        snd_cushion(g_snd, CUSHION);
        for (i = 0; g_snd && i < CUSHION / 256; i++) snd_write(g_snd, z, 256);
        if (g_snd) kprintf("blaster: the first sample, at %u Hz\n", g_rate);
    }

    step = (uint32_t)(((uint64_t)(g_prost ? g_rate / 2 : g_rate) << 16) / OUT_RATE);
    if (!src_advance()) { g_done -= n; return; }    /* still waiting */
    while (n--) {
        int v = g_a + (int)(((int64_t)(g_b - g_a) * g_frac) >> 16);
        int vr = g_ar + (int)(((int64_t)(g_br - g_ar) * g_frac) >> 16);
        buf[2 * k] = (int16_t)(g_spk ? v : 0);
        buf[2 * k + 1] = (int16_t)(g_spk ? vr : 0);
        k++;
        g_frac += step;
        if (!src_advance()) {           /* what is left is owed, not lost */
            g_done -= n;
            break;
        }
        if (k == CHUNK) { out_put(buf, k); k = 0; }
        if (g_stall) {
            g_done -= n;
            break;
        }
    }
    if (k) out_put(buf, k);
}

static void reset_state(uint64_t us, sb_mem_fn mem)
{
    int k;
    g_mem = mem;
    g_t0 = us; g_done = 0;
    g_reset = g_spk = g_play = g_auto = g_silent = g_high = 0;
    g_stereo = g_signed = g_prost = 0;
    mix_reset(); g_mixidx = 0;
    g_irq = 0; g_raises = 0; g_late = 0; g_burst = 0;
    g_stall = 0; g_stalls = 0;
    g_cstall = 0; g_tracks = 0; g_blk_reads = 0; g_count_reads = 0;
    g_cstalls = 0; g_cstall_late = 0;
    g_lat_n = g_lat_max = 0; g_lat_sum = 0; g_irq_at = 0;
    g_blk_peak = g_prev_peak = 0; g_holes = 0; g_last_how = 0;
    g_late_mix = 0; g_chk_len = 0;
    g_timeouts = g_released = 0; g_last_wait_us = 0;
    for (k = 0; k < 16; k++) g_hole[k].before = 0;
    g_rdn = g_rdr = 0; g_rd_last = 0xFF;
    g_need = g_have = 0; g_testreg = 0;
    g_rate = 11025; g_block = DEFAULT_BLOCK; g_left = 0; g_bytes = 0;
    g_said = g_said_len = g_said_rate = 0; g_said_kind = -1;
    g_hold = g_holdr = 0; g_a = g_b = g_ar = g_br = 0; g_frac = 0;
    g_base_addr = g_base_count = g_cur_addr = g_cur_count = 0;
    g_page = 0; g_mode = 0; g_mask = 1; g_status = 0; g_ff = 0;
    g_snd = 0;
}

void sb_start(uint64_t us, sb_mem_fn mem)
{
    reset_state(us, mem);
    g_sinkn = 0; g_sinkmax = 0;
    if (g_sb_capture > 0) {
        uint32_t want = (uint32_t)g_sb_capture * OUT_RATE;
        if (!g_sink) g_sink = kalloc(want * sizeof(int16_t));
        if (g_sink) g_sinkmax = want;
        snd_capture_start((uint32_t)g_sb_capture);
    }
    g_on = 1;
}

static void capture_write(void)
{
    struct vfs_file *f;
    uint8_t h[44];

    if (!g_sink || !g_sinkn || g_test) return;
    riff_wave_header(h, OUT_RATE, 1, g_sinkn * 2);
    if (vfs_create("C:\\SB.WAV", &f) != 0) {
        kprintf("blaster: could not write C:\\SB.WAV\n");
        return;
    }
    vfs_write(f, h, 44);
    vfs_write(f, g_sink, g_sinkn * 2);
    vfs_close(f);
    kprintf("blaster: %u ms of output written to C:\\SB.WAV\n", g_sinkn * 1000 / OUT_RATE);
}

void sb_stop(void)
{
    if (!g_on) return;
    g_on = 0;
    if (g_lat_n)
        kprintf("blaster: an interrupt waited %u us for its acknowledgement "
                "on average, %u at worst\n",
                (uint32_t)(g_lat_sum / g_lat_n), g_lat_max);
    if (g_raises || g_bytes)
        kprintf("blaster: %u bytes played by DMA, %u interrupts; %u blocks "
                "ended before the last was acknowledged, %u waits for one, "
                "at most %u frames made at once\n", g_bytes, g_raises, g_late,
                g_stalls, g_burst);
    if (g_tracks)
        kprintf("blaster: the program read the count %u times; the card "
                "waited for a look %u times, %u of them in vain\n",
                g_count_reads, g_cstalls, g_cstall_late);
    if (g_stalls)
        kprintf("blaster: of the waits %u ended at the handler's end of "
                "interrupt and %u ran out; the DMA buffer is %u bytes at "
                "%05x\n", g_released, g_timeouts, (uint32_t)g_base_count + 1,
                (uint32_t)g_page << 16 | g_base_addr);
    {
        uint32_t k;
        if (g_holes)
            kprintf("blaster: %u silent blocks inside sounds, %u of them "
                    "with sound in them a block later - read too soon; the "
                    "first few:\n", g_holes, g_late_mix);
        for (k = 0; k < g_holes && k < 6; k++)
            kprintf("blaster: a silent block inside a sound at DMA offset "
                    "%u, after a block peaking at %u; the wait before it %s "
                    "after %u us\n",
                    (uint32_t)(uint16_t)(g_hole[k].off - g_base_addr),
                    (uint32_t)g_hole[k].before,
                    g_hole[k].how == 2 ? "ran out" :
                    g_hole[k].how == 1 ? "ended at the end of interrupt" :
                                         "(none)",
                    g_hole[k].waited_us);
    }
    if (g_snd) { snd_close(g_snd); g_snd = 0; }
    capture_write();
    if (g_sb_capture > 0 && !g_test) snd_capture_write("C:\\MIX.WAV");
    g_sinkn = 0;
}

/* ------------------------------------------------------------------ */
/* The self-check: the card through its ports, on a clock it is handed */
/* ------------------------------------------------------------------ */

#define TBASE 0x20000u
static uint8_t g_tmem[4096];

static uint8_t tmem(uint32_t a)
{
    return a >= TBASE && a < TBASE + sizeof(g_tmem) ? g_tmem[a - TBASE] : 0x80;
}

static uint64_t g_tus;

static void w(uint16_t p, uint8_t v) { sb_out(p, v, g_tus); }
static uint8_t r(uint16_t p) { uint8_t v = 0; sb_in(p, &v, g_tus); return v; }

/* Channel 1 at TBASE + off, `len` bytes, single (0x49) or auto (0x59). */
static void dma_setup(uint16_t off, uint16_t len, uint8_t mode)
{
    uint32_t a = TBASE + off;
    w(0x0A, 0x05);
    w(0x0C, 0);
    w(0x0B, mode);
    w(0x02, (uint8_t)a); w(0x02, (uint8_t)(a >> 8));
    w(0x83, (uint8_t)(a >> 16));
    w(0x03, (uint8_t)(len - 1)); w(0x03, (uint8_t)((len - 1) >> 8));
    w(0x0A, 0x01);
}

static void dsp(uint8_t v) { w(SB_BASE + 0xC, v); }

/* The clock to `ms` milliseconds, in steps of one. */
static void to_ms(uint32_t ms)
{
    while (g_tus < (uint64_t)ms * 1000) { g_tus += 1000; sb_pump(g_tus); }
}

void sb_selftest(void)
{
    static int16_t sink[9600];
    int score = 0, i, bits = 0;
    uint8_t a, b;

    g_test = 1;
    g_tus = 1000000;
    reset_state(g_tus, tmem);
    g_sink = sink; g_sinkmax = 0; g_sinkn = 0;
    g_on = 1;
    for (i = 0; i < (int)sizeof(g_tmem); i++) g_tmem[i] = 0xC0;

    /* 1. The reset handshake: 0xAA waiting, then nothing. */
    w(SB_BASE + 6, 1); w(SB_BASE + 6, 0);
    a = r(SB_BASE + 0xE);
    b = r(SB_BASE + 0xA);
    if ((a & 0x80) && b == 0xAA && !(r(SB_BASE + 0xE) & 0x80)) score |= 1;
    bits |= 1;

    /* 2. The version, 3.02, and the inverter. */
    dsp(0xE1);
    a = r(SB_BASE + 0xA); b = r(SB_BASE + 0xA);
    dsp(0xE0); dsp(0x5A);
    if (a == 3 && b == 2 && r(SB_BASE + 0xA) == 0xA5) score |= 2;
    bits |= 2;

    /* 3. A single-cycle block of 1111 bytes at 11111 Hz is 100 ms: no
          interrupt at 99, one at 101, and the channel at terminal count. */
    g_tus = 0; reset_state(0, tmem); g_on = 1;
    dma_setup(0, 1111, 0x49);
    dsp(0x40); dsp(0xA6);
    dsp(0x14); dsp(0x56); dsp(0x04);           /* 1110 = 0x456 */
    to_ms(99);
    a = (uint8_t)sb_irq_pending();
    to_ms(101);
    if (!a && sb_irq_pending() && sb_bytes_played() == 1111) score |= 4;
    bits |= 4;

    /* 4. The 8237 at terminal count: the status bit, read once; the
          count run through to FFFFh; and in single mode, masked. */
    a = r(0x08); b = r(0x08);
    w(0x0C, 0);
    {
        uint8_t lo = r(0x03), hi = r(0x03);
        if ((a & 2) && !(b & 2) && lo == 0xFF && hi == 0xFF && g_mask) score |= 8;
    }
    bits |= 8;

    /* 5. Reading 22Eh lowers the line, and one raise was counted. */
    r(SB_BASE + 0xE);
    if (!sb_irq_pending() && sb_irq_raises() == 1) score |= 16;
    bits |= 16;

    /* 6. Auto-initialised: blocks of 100 at 10000 Hz for a second, each
          acknowledged, is a hundred interrupts. */
    g_tus = 0; reset_state(0, tmem); g_on = 1;
    dma_setup(0, 400, 0x59);
    dsp(0x40); dsp(156);
    dsp(0x48); dsp(99); dsp(0);
    dsp(0x1C);
    while (g_tus < 1000000) {
        g_tus += 1000; sb_pump(g_tus);
        if (sb_irq_pending()) r(SB_BASE + 0xE);
    }
    if (sb_irq_raises() >= 99 && sb_irq_raises() <= 101 && !g_mask
        && sb_bytes_played() >= 9990 && sb_bytes_played() <= 10010) score |= 32;
    bits |= 32;

    /* 7. A masked channel stalls the DSP; unmasked, it carries on. */
    g_tus = 0; reset_state(0, tmem); g_on = 1;
    dma_setup(0, 100, 0x49);
    w(0x0A, 0x05);
    dsp(0x40); dsp(156);
    dsp(0x14); dsp(99); dsp(0);
    to_ms(50);
    a = (uint8_t)(sb_irq_pending() || sb_bytes_played());
    w(0x0A, 0x01);
    to_ms(70);
    if (!a && sb_irq_pending() && sb_bytes_played() == 100) score |= 64;
    bits |= 64;

    /* 8. 91h takes no argument: its length is 48h's. While it plays the
          DSP takes no command at all, and once it has played the next
          byte is a command - the version, which has to be answered. */
    g_tus = 0; reset_state(0, tmem); g_on = 1;
    dma_setup(0, 100, 0x49);
    dsp(0x40); dsp(156);
    dsp(0x48); dsp(49); dsp(0);
    dsp(0x91);
    to_ms(2);
    dsp(0xE1);
    a = (uint8_t)(r(SB_BASE + 0xE) & 0x80);
    to_ms(10);
    dsp(0xE1);
    b = r(SB_BASE + 0xA);
    if (!a && b == 3 && sb_irq_pending() && sb_bytes_played() == 50) score |= 128;
    bits |= 128;

    /* 9. What reaches the mixer: a byte of C0h through the speaker is
          16384, interpolated in rather than stepped; with the speaker
          off it is nothing. */
    g_tus = 0; reset_state(0, tmem); g_on = 1;
    g_sinkn = 0; g_sinkmax = 4800;
    dma_setup(0, 2000, 0x49);
    dsp(0xD1);
    dsp(0x40); dsp(156);
    dsp(0x14); dsp(0xCF); dsp(0x07);           /* 2000 */
    to_ms(100);
    {
        int ok = g_sinkn == 4800 && sink[0] == 0, flat = 1;
        for (i = 12; i < 4800; i++) if (sink[i] != 16384) flat = 0;
        if (ok && flat) score |= 256;
    }
    bits |= 256;
    dsp(0xD3);
    g_sinkn = 0; g_sinkmax = 480;
    to_ms(110);
    {
        int quiet = g_sinkn == 480;
        for (i = 0; i < 480; i++) if (sink[i]) quiet = 0;
        if (quiet) score |= 512;
    }
    bits |= 512;

    /* 10. A ramp at 10000 Hz comes out at 48000 as a ramp: never
           stepping back, and 4.8 output samples to each input one. */
    g_tus = 0; reset_state(0, tmem); g_on = 1;
    for (i = 0; i < 256; i++) g_tmem[i] = (uint8_t)i;
    g_sinkn = 0; g_sinkmax = 9600;
    dma_setup(0, 256, 0x49);
    dsp(0xD1);
    dsp(0x40); dsp(156);
    dsp(0x14); dsp(255); dsp(0);
    to_ms(25);
    {
        int mono = 1, steps = 0;
        /* from the second input sample: the first is a fall from the
           silence before it */
        for (i = 12; i < 1200 && i < (int)g_sinkn; i++) {
            if (sink[i] < sink[i - 1]) mono = 0;
            if (sink[i] != sink[i - 1]) steps++;
        }
        /* nearest neighbour would change once an input sample, 250 times */
        if (mono && steps > 1000 && sb_bytes_played() >= 248
            && sb_bytes_played() <= 251) score |= 1024;
    }
    bits |= 1024;

    /* 11. A silence block takes its time and reads no memory. */
    g_tus = 0; reset_state(0, tmem); g_on = 1;
    dma_setup(0, 100, 0x49);
    dsp(0x40); dsp(156);
    dsp(0x80); dsp(99); dsp(0);
    to_ms(9);
    a = (uint8_t)sb_irq_pending();
    to_ms(11);
    w(0x0C, 0);
    {
        uint8_t lo = r(0x03), hi = r(0x03);
        if (!a && sb_irq_pending() && !sb_bytes_played() && lo == 99 && hi == 0)
            score |= 2048;
    }
    bits |= 2048;

    /* 12. Paused, a block makes no progress; continued, it finishes. */
    g_tus = 0; reset_state(0, tmem); g_on = 1;
    dma_setup(0, 100, 0x49);
    dsp(0x40); dsp(156);
    dsp(0x14); dsp(99); dsp(0);
    to_ms(5);
    dsp(0xD0);
    a = (uint8_t)sb_bytes_played();
    to_ms(50);
    b = (uint8_t)(sb_bytes_played() == a && !sb_irq_pending());
    dsp(0xD4);
    to_ms(56);
    if (b && a >= 49 && a <= 51 && sb_irq_pending()) score |= 4096;
    bits |= 4096;

    /* 13. The forced interrupt, which is how a driver finds the IRQ. */
    g_tus = 0; reset_state(0, tmem); g_on = 1;
    dsp(0xF2);
    if (sb_irq_pending() && sb_irq_raises() == 1) score |= 8192;
    bits |= 8192;

    /* 14. Three blocks ending inside one pump are three interrupts: one
           edge now and one at each acknowledgement, then the line down. */
    g_tus = 0; reset_state(0, tmem); g_on = 1;
    dma_setup(0, 400, 0x59);
    dsp(0x40); dsp(156);
    dsp(0x48); dsp(9); dsp(0);
    dsp(0x1C);
    g_tus = 3500; sb_pump(g_tus);               /* 35 bytes: 3 blocks */
    a = (uint8_t)sb_irq_raises();
    dsp(0xD0);
    r(SB_BASE + 0xE);
    b = (uint8_t)sb_irq_raises();
    r(SB_BASE + 0xE);
    i = (int)sb_irq_raises();
    r(SB_BASE + 0xE);
    if (a == 1 && b == 2 && i == 3 && !sb_irq_pending()) score |= 16384;
    bits |= 16384;

    /* 15. The SB16's C6h, which Descent sends: stereo signed frames of
           64 and 32 at 10000 a second are heard as 48, in blocks of 100
           bytes - fifty frames, five milliseconds - repeated by the
           block's own length rather than 48h's. */
    g_tus = 0; reset_state(0, tmem); g_on = 1;
    for (i = 0; i < 400; i += 2) { g_tmem[i] = 64; g_tmem[i + 1] = 32; }
    g_sinkn = 0; g_sinkmax = 4800;
    dma_setup(0, 400, 0x59);
    dsp(0xD1);
    dsp(0x41); dsp(0x27); dsp(0x10);           /* 10000 */
    dsp(0xC6); dsp(0x30); dsp(99); dsp(0);
    while (g_tus < 100000) {
        g_tus += 1000; sb_pump(g_tus);
        if (sb_irq_pending()) r(SB_BASE + 0xE);
    }
    {
        int flat = g_sinkn == 4800;
        for (i = 12; i < 4800; i++) if (sink[i] != 48 << 8) flat = 0;
        if (flat && sb_irq_raises() >= 19 && sb_irq_raises() <= 21
            && sb_bytes_played() >= 1990 && sb_bytes_played() <= 2010)
            score |= 32768;
    }
    bits |= 32768;

    /* 16. The Pro's mixer: a value read back, and a reset putting the
           master level back and stereo off. */
    g_tus = 0; reset_state(0, tmem); g_on = 1;
    w(SB_BASE + 4, 0x22); w(SB_BASE + 5, 0x55);
    w(SB_BASE + 4, 0x0E); w(SB_BASE + 5, 0x02);
    a = r(SB_BASE + 5);
    w(SB_BASE + 4, 0x00); w(SB_BASE + 5, 0x00);
    w(SB_BASE + 4, 0x22);
    b = r(SB_BASE + 5);
    w(SB_BASE + 4, 0x0E);
    if (a == 0x02 && b == 0x99 && r(SB_BASE + 5) == 0x00) score |= 65536;
    bits |= 65536;

    /* 17. Stereo by the mixer: bytes alternating C0h and 40h are 16384
           on the left and -16384 on the right, and a time constant for
           20000 bytes a second plays 10000 frames - 2000 bytes in 100 ms,
           one interrupt at the end and none at 99. */
    g_tus = 0; reset_state(0, tmem); g_on = 1;
    for (i = 0; i < 2000; i += 2) { g_tmem[i] = 0xC0; g_tmem[i + 1] = 0x40; }
    g_sinkn = 0; g_sinkmax = 0;
    dma_setup(0, 2000, 0x49);
    dsp(0xD1);
    w(SB_BASE + 4, 0x0E); w(SB_BASE + 5, 0x02);
    dsp(0x40); dsp(206);                        /* 256 - 1000000/20000 */
    dsp(0x14); dsp(0xCF); dsp(0x07);           /* 2000 */
    to_ms(50);
    a = (uint8_t)(g_tl == 16384 && g_tr == -16384);
    to_ms(99);
    b = (uint8_t)sb_irq_pending();
    to_ms(101);
    if (a && !b && sb_irq_pending() && sb_bytes_played() == 2000) score |= 131072;
    bits |= 131072;

    g_on = 0; g_sink = 0; g_sinkmax = 0; g_sinkn = 0; g_test = 0;
    for (i = 0; i < (int)sizeof(g_tmem); i++) g_tmem[i] = 0;
    kprintf("blaster: selftest %s, %d of %d\n", score == bits ? "OK" : "WRONG", score, bits);
}
