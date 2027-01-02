/*
 * dosrm.c - a real-mode DOS program, interpreted, in the machine it
 * expected.
 *
 * Milestone 18.4, the last tier of "DOS programs" and the one decision 2
 * does not reach: real mode does not exist in long mode, so the program's
 * instructions are decoded by x86.c. Everything around the processor is
 * here, and it is the PC/AT as a program of 1990 found it:
 *
 *     00000  the interrupt vector table
 *     00400  the BIOS data area: the tick count, the keyboard buffer,
 *            the video mode and cursor
 *     00700  DOS's own data: what INT 21h AH=34h and 52h point at
 *     01000  the arena chain, beginning with the environment's block,
 *            then the program's PSP and image, free memory to 9FFFFh
 *     A0000  video memory, through vga.c
 *     F0000  the BIOS: a stub per interrupt, a ROM a write cannot change
 *
 * **THE BIOS AND DOS ARE STUBS IN MEMORY**, so that a program can hook
 * an interrupt and chain to the old vector the way every game did: the
 * vector table points at real code, and that code is `F1 nn` - an opcode
 * no program executes - followed by IRET. The interpreter hands `nn` to
 * trap() here. The timer and keyboard handlers are real 8086 code around
 * their traps, so that a game's own handler can call the old one and the
 * EOI and the INT 1Ch it does are the BIOS's, not ours.
 *
 * **TIME IS COUNTED IN INSTRUCTIONS AND KEPT TO THE CLOCK.** The kernel's
 * clock moves in ten-millisecond steps and a game reprograms the timer to
 * seven hundred interrupts a second, so the time inside a step is
 * interpolated from how many instructions have run against how many ran
 * in the last one, and never runs past the step's end. Interrupts arrive
 * at the right instruction rather than in bursts, and an interrupt that
 * is due while the last one is still pending is lost, as it was on the
 * 8259 - a slow machine runs a game slowly rather than in jerks.
 *
 * **THE SCREEN IS TAKEN WHEN THE PROGRAM ASKS FOR IT**, rather than at
 * the start: a program that only prints through DOS prints into the
 * prompt's window, and one that sets a video mode or writes video memory
 * goes full screen, as 3.1's DOS sessions did. If it ends in a text mode
 * its screen's text is handed to the window, so what it said last is not
 * lost with the panel.
 */

#include "dosrm.h"
#include "x86.h"
#include "vga.h"
#include "vfs.h"
#include "kalloc.h"
#include "timer.h"
#include "serial.h"
#include "fb.h"
#include "snd.h"
#include "adlib.h"
#include "mpu401.h"
#include "lpt.h"
#include "sb.h"
#include "dosmouse.h"
#include "dpmi.h"
#include "dosdpmi.h"
#include "rtc.h"
#include "font.h"
#include "sysexit.h"
#include "bootlog.h"

volatile uint8_t g_dosrm_active;

/* The periodic position line carries the registers and the code there. */
static int g_dosrm_trace = 0;

#define BIOS_SEG    0xF000u
#define DOS_SEG     0x0070u
/*
 * **A PROGRAM'S PARENT IS THE SHELL, WHICH IS ITS OWN PARENT.** Under DOS
 * the program typed at the prompt has COMMAND.COM's PSP at 16h, and only
 * COMMAND.COM names itself there. Borland's RTM asks exactly that of the
 * program that started it - its parent's parent must not be that parent -
 * and refuses to run when the answer looks like a shell, which is what a
 * top-level program naming itself had made every one here. This is a PSP
 * standing for COMMAND.COM, in DOS's own memory below the arena chain.
 */
#define SHELL_PSP   0x00C0u
#define SDA_OFF     0x0300u             /* DOS_SEG:0300, the swappable area */
#define ENV_MCB     0x0100u
#define ENV_PARAS   0x0040u
#define MEM_TOP     0xA000u
#define MAX_FILES   40
#define TICK_US     1000u               /* the kernel's clock step */
/* The machine's memory: the first megabyte and the HMA, and past them the
   extended memory a DPMI client and XMS share - see dosdpmi.c. */
#define DOS_MEMSZ   (16u * 1024 * 1024)

static struct x86  g_cpu;
static struct vga *g_vga;
static uint8_t    *g_m, *g_m_raw;
static uint8_t    *g_frame;             /* 720 by 480 palette indices    */
static uint32_t    g_pal[256];
static uint8_t    *g_shown;             /* the frame last put on the panel */
static uint32_t    g_shown_pal[256];
static int         g_shown_w, g_shown_h;
static DWORD       g_shown_ms;
static uint32_t    g_blits, g_skips;

static dpmi_out_fn g_out;
static void       *g_out_ctx;
static int         g_full;              /* the program has the screen    */
static int         g_exit;
static int         g_ended;             /* Ctrl+Alt+Del ended it         */
static uint16_t    g_psp;
static char        g_cwd[VFS_MAX_PATH];
static uint32_t    g_dta;
static uint32_t    g_memsz;
static uint8_t     g_retcode, g_rettype;
static int         g_quiet[64];

static struct vfs_file *g_fh[MAX_FILES];
static uint8_t     g_dev[MAX_FILES];    /* 1 console, 2 NUL              */

/* ------------------------------------------------------------------ */
/* Small things                                                       */
/* ------------------------------------------------------------------ */

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }

static void scpy(char *d, const char *s, int max)
{
    int i;
    for (i = 0; i < max - 1 && s[i]; i++) d[i] = s[i];
    d[i] = 0;
}

static char upc(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }

static void once(int key, const char *what, uint32_t a, uint32_t b)
{
    if (key >= 0 && key < 64) {
        if (g_quiet[key] >= 3) return;
        g_quiet[key]++;
    }
    kprintf("dosrm: %s 0x%x 0x%x\n", what, a, b);
}

/*
 * **THE REFUSAL TALLY**: every distinct thing a program asked this
 * machine for and did not get - a port nobody answers, a BIOS or DOS
 * service, a vector nothing is behind, a video mode - counted for the
 * whole run and printed once when it ends, the most asked first. once()
 * says the first three of a kind as they happen; this says how much of
 * each there was, which is what ranks the work. A thing is its kind and
 * one value: the port, AX, the vector and AH. sysname.c's idea for the
 * 64-bit side, on this one.
 */
#define TALLY_MAX 48

static struct tally {
    const char *what;
    uint32_t a, b;                      /* the value, and the first other */
    uint32_t n;
} g_tally[TALLY_MAX];
static int      g_ntally;
static uint32_t g_tally_lost;           /* refusals past the table */

static void refuse(int key, const char *what, uint32_t a, uint32_t b)
{
    int i;

    for (i = 0; i < g_ntally; i++)
        if (g_tally[i].what == what && g_tally[i].a == a) {
            g_tally[i].n++;
            return;
        }
    if (g_ntally < TALLY_MAX) {
        g_tally[g_ntally].what = what;
        g_tally[g_ntally].a = a;
        g_tally[g_ntally].b = b;
        g_tally[g_ntally].n = 1;
        g_ntally++;
    } else {
        g_tally_lost++;
    }
    once(key, what, a, b);
}

static void tally_report(void)
{
    int i, j, shown;

    if (!g_ntally) {
        kprintf("dosrm: it asked for nothing this machine does not answer\n");
        return;
    }
    for (i = 1; i < g_ntally; i++) {            /* most asked first */
        struct tally t = g_tally[i];
        for (j = i; j > 0 && g_tally[j - 1].n < t.n; j--)
            g_tally[j] = g_tally[j - 1];
        g_tally[j] = t;
    }
    kprintf("dosrm: %d thing%s it asked for and did not get, most asked "
            "first:\n", g_ntally, g_ntally == 1 ? "" : "s");
    for (i = 0, shown = 0; i < g_ntally && shown < 24; i++, shown++)
        kprintf("dosrm:   %u x %s 0x%x (first with 0x%x)\n", g_tally[i].n,
                g_tally[i].what, g_tally[i].a, g_tally[i].b);
    if (g_ntally > shown)
        kprintf("dosrm:   and %d more\n", g_ntally - shown);
    if (g_tally_lost)
        kprintf("dosrm:   and %u past the table\n", g_tally_lost);
}

#define AX  (g_cpu.r[X86_AX] & 0xFFFF)
#define BX  (g_cpu.r[X86_BX] & 0xFFFF)
#define CX  (g_cpu.r[X86_CX] & 0xFFFF)
#define DX  (g_cpu.r[X86_DX] & 0xFFFF)
#define SI  (g_cpu.r[X86_SI] & 0xFFFF)
#define DI  (g_cpu.r[X86_DI] & 0xFFFF)
/* MSCDEX's CD drives, which INT 21h and the driver's entries ask about
   before mscdex() is defined. */
#define CD_MAX      8
static int  cd_drives(char *out);
static struct vfs_mount *cd_at(int drive);
static void cd_request(struct vfs_mount *m, uint32_t a);
static uint32_t g_cd_req;               /* the strategy's ES:BX           */

/* An offset in a DOS or BIOS call: sixteen bits, or 32 for a 32-bit DPMI
   client's own call - dpmih_dos_off32, asked as the call arrives. */
static int g_off32;
#define ODX (g_off32 ? g_cpu.r[X86_DX] : DX)
#define OSI (g_off32 ? g_cpu.r[X86_SI] : SI)
#define ODI (g_off32 ? g_cpu.r[X86_DI] : DI)
#define OBX (g_off32 ? g_cpu.r[X86_BX] : BX)
#define AH  ((g_cpu.r[X86_AX] >> 8) & 0xFF)
#define AL  (g_cpu.r[X86_AX] & 0xFF)
#define BH  ((g_cpu.r[X86_BX] >> 8) & 0xFF)
#define BL  (g_cpu.r[X86_BX] & 0xFF)
#define CH  ((g_cpu.r[X86_CX] >> 8) & 0xFF)
#define CL  (g_cpu.r[X86_CX] & 0xFF)
#define DH  ((g_cpu.r[X86_DX] >> 8) & 0xFF)
#define DL  (g_cpu.r[X86_DX] & 0xFF)

static void set16(int r, uint32_t v)
{
    g_cpu.r[r] = (g_cpu.r[r] & 0xFFFF0000u) | (v & 0xFFFF);
}

static void setlo(int r, uint32_t v)
{
    g_cpu.r[r] = (g_cpu.r[r] & ~0xFFu) | (v & 0xFF);
}

static void sethi(int r, uint32_t v)
{
    g_cpu.r[r] = (g_cpu.r[r] & ~0xFF00u) | (v & 0xFF) << 8;
}

static uint8_t  rb(uint32_t a) { return x86_rd8(&g_cpu, a); }
static uint16_t rw(uint32_t a) { return x86_rd16(&g_cpu, a); }
static void     wb(uint32_t a, uint8_t v) { g_m[a & 0xFFFFF] = v; }
static void     ww(uint32_t a, uint16_t v) { wb(a, (uint8_t)v); wb(a + 1, (uint8_t)(v >> 8)); }

/*
 * A service answers in the FLAGS its INT pushed, because the stub's IRET
 * pops them: CF for DOS's errors, ZF for INT 16h's "nothing waiting".
 * The stub is STI, F1 nn, IRET, so the frame is at SS:SP.
 */
static void sflag(uint32_t bit, int on)
{
    uint32_t a = g_cpu.base[X86_SS] + (g_cpu.r[X86_SP] & 0xFFFF) + 4;
    uint16_t f = rw(a);
    f = (uint16_t)(on ? f | bit : f & ~bit);
    x86_wr16(&g_cpu, a, f);
}

static void ok(void) { sflag(X86_CF, 0); }

static void fail(uint16_t code)
{
    set16(X86_AX, code);
    sflag(X86_CF, 1);
}

/* Stay in this trap until something changes: back over the `F1 nn`, and
   halt until an interrupt - the stub enabled them. */
static void wait_here(void)
{
    g_cpu.ip = (g_cpu.ip - 2) & 0xFFFF;
    g_cpu.halted = 1;
}

/* ------------------------------------------------------------------ */
/* The clock                                                          */
/* ------------------------------------------------------------------ */

static DWORD    g_ms0, g_win_ms;
static uint64_t g_cnt0, g_last_us, g_halt_us;
static uint32_t g_ipms = 2000;
static int      g_idle;
static uint64_t g_cpu_acc;              /* the program's own clock: steps  */

/* Microseconds since the program started, from the instruction count. */
static volatile uint8_t g_nested;        /* a native child is running */

static uint64_t vnow(void)
{
    /* A native child's real-mode code plays the cards on the clock the
       child started them on. */
    if (g_nested) return adlib_clock();
    uint64_t d = (g_cpu.count - g_cnt0) * 1000 / g_ipms;
    uint64_t t;

    /* What the instructions say is clamped to this step of the clock, so
       a program faster than the estimate does not run ahead of it. What
       a bus cycle costs is NOT: a detection routine timing the OPL's
       80 us timer with a loop of status reads, started near the end of a
       step, would otherwise see time stop and the timer never run out -
       and Wolfenstein 3D then finds no AdLib, and so no Sound Blaster
       either. The monotonic floor below absorbs the overrun. */
    if (d > TICK_US - 1) d = TICK_US - 1;
    d += g_halt_us;
    t = (uint64_t)(g_win_ms - g_ms0) * 1000 + d;
    if (t < g_last_us) t = g_last_us;
    g_last_us = t;
    return t;
}

/*
 * The program's own time: its instructions at the measured rate, summed
 * over the steps and never ahead of vnow. Where the interpreter keeps up
 * the two agree; under an emulator, where it does not, this is the time a
 * program polling a device in a tight loop would have seen on the machine
 * it was written for. lpt.c drains the Sound Source's FIFO by it.
 */
static uint64_t cpu_us(void)
{
    uint64_t t = g_cpu_acc + (g_cpu.count - g_cnt0) * 1000 / g_ipms;
    uint64_t w = vnow();
    return t < w ? t : w;
}

/* A new step of the kernel's clock: what the last one ran says how fast
   this one will. A step with an idle in it says nothing about speed. */
static void reanchor(void)
{
    DWORD now = timer_ms();
    uint32_t el;

    if (now == g_win_ms) return;
    g_cpu_acc = cpu_us();
    el = (uint32_t)(now - g_win_ms);
    if (!g_idle && el && el < 100) {
        uint64_t rate = (g_cpu.count - g_cnt0) / el;
        if (rate < 50) rate = 50;
        g_ipms = (uint32_t)((g_ipms * 3 + rate) / 4);
        if (g_ipms < 50) g_ipms = 50;
    }
    g_win_ms = now;
    g_cnt0 = g_cpu.count;
    g_halt_us = 0;
    g_idle = 0;
}

/* ------------------------------------------------------------------ */
/* The 8259, the 8254, the keyboard controller and the speaker        */
/* ------------------------------------------------------------------ */

static uint8_t  g_irr, g_imr, g_isr, g_base8 = 8;
static uint8_t  g_irr2, g_imr2 = 0xFF, g_isr2;
static int      g_icw, g_icw2, g_ocw3, g_ocw3b;

static uint32_t g_pit_reload[3] = { 65536, 65536, 65536 };
static uint8_t  g_pit_mode[3], g_pit_lo[3], g_pit_latched[3];
static uint16_t g_pit_latch[3];
static int      g_pit_rd[3];
static uint64_t g_pit_epoch, g_pit_next;
static uint32_t g_pit_owed;
static uint8_t  g_port61;
static uint8_t  g_cmos_i;                  /* the CMOS index, port 70h */

static volatile uint8_t g_kq[64];
static volatile int     g_kqh, g_kqt;
static uint8_t  g_kb_data;
static int      g_kb_obf;

static uint32_t pit_period_us(void)
{
    return (uint32_t)((uint64_t)g_pit_reload[0] * 1000000u / 1193182u);
}

static void update_intr(void)
{
    g_cpu.intr = (g_irr & ~g_imr) != 0;
}

static void raise_irq(int n)
{
    g_irr |= (uint8_t)(1 << n);
    update_intr();
}

static int ack(void *ctx)
{
    int i;
    uint8_t pend = g_irr & ~g_imr;

    (void)ctx;
    for (i = 0; i < 8; i++) {
        if (g_isr & (1 << i)) break;            /* a higher one in service */
        if (pend & (1 << i)) {
            g_irr &= (uint8_t)~(1 << i);
            g_isr |= (uint8_t)(1 << i);
            update_intr();
            return g_base8 + i;
        }
    }
    update_intr();
    return -1;
}

static void eoi(uint8_t v)
{
    int i;
    if ((v & 0xE0) == 0x60) { g_isr &= (uint8_t)~(1 << (v & 7)); return; }
    for (i = 0; i < 8; i++)
        if (g_isr & (1 << i)) { g_isr &= (uint8_t)~(1 << i); return; }
}

static uint16_t pit_count(int ch)
{
    uint64_t el = vnow() - g_pit_epoch;
    uint64_t ticks = el * 1193182u / 1000000u;
    uint32_t r = g_pit_reload[ch];
    return (uint16_t)(r - (uint32_t)(ticks % r));
}

/* The speaker, as a square wave at channel 2's rate while gated on. */
static struct snd_stream *g_spk;
static DWORD   g_spk_ms;
static uint32_t g_spk_acc, g_spk_phase;

#define SPK_RATE 22050u

static void spk_pump(void)
{
    DWORD now = timer_ms();
    uint32_t n, i, half;
    int16_t buf[256];
    int k = 0;
    int on = (g_port61 & 3) == 3;

    if (!snd_available()) return;
    if (!g_spk) {
        if (!on) { g_spk_ms = now; return; }
        g_spk = snd_open(SPK_RATE, 1);
        g_spk_ms = now;
        if (!g_spk) return;
        kprintf("dosrm: the speaker sounded, at %u Hz\n", 1193182u / g_pit_reload[2]);
    }
    g_spk_acc += (now - g_spk_ms) * SPK_RATE;
    g_spk_ms = now;
    n = g_spk_acc / 1000;
    g_spk_acc %= 1000;
    if (n > 4096) n = 4096;
    half = (uint32_t)((uint64_t)SPK_RATE * g_pit_reload[2] / 1193182u / 2);
    if (half < 1) half = 1;
    for (i = 0; i < n; i++) {
        int16_t s = 0;
        if (on) {
            s = (int16_t)(((g_spk_phase / half) & 1) ? 3000 : -3000);
            g_spk_phase++;
        }
        buf[k++] = s;
        if (k == 256) { snd_write(g_spk, buf, (uint32_t)k); k = 0; }
    }
    if (k) snd_write(g_spk, buf, (uint32_t)k);
}

void dosrm_key(uint8_t sc, int extended, int up)
{
    int t = g_kqt;

    if (extended) {
        g_kq[t] = 0xE0;
        t = (t + 1) & 63;
    }
    g_kq[t] = (uint8_t)(sc | (up ? 0x80 : 0));
    t = (t + 1) & 63;
    if (t == g_kqh) return;                     /* full: lose this one */
    g_kqt = t;
}

void dosrm_end(void)
{
    g_ended = 1;
    g_cpu.stop = 1;
}

/* Not while an extender's child of it has the screen: that is the child's,
   exactly as if it had been started from the prompt - see exec_child. */
int dosrm_full_screen(void) { return g_dosrm_active && g_full && !g_dpmi_active; }
int dosrm_endable(void)     { return g_dosrm_active && !g_dpmi_active; }

static int g_last_w, g_last_h;

/*
 * **VESA BIOS EXTENSIONS 1.2, BANKED**, the extender's three modes (18.9)
 * for an interpreted program: Death Rally's menus are 640 by 480 in 256
 * colours, and it ends with "not fully VESA compliant" without them. The
 * picture is packed pixels in a buffer of its own, half a megabyte, seen
 * through the 64K window at A0000h that 4F05h moves - and, because a
 * real-mode program may far-call the window function rather than INT
 * 10h, the mode information names a stub that does just that.
 */
static const struct { uint16_t mode, w, h; } g_vbe_modes[] = {
    { 0x100, 640, 400 }, { 0x101, 640, 480 }, { 0x103, 800, 600 },
};
#define VBE_NMODES  (int)(sizeof(g_vbe_modes) / sizeof(g_vbe_modes[0]))
#define VBE_BYTES   0x80000u
#define VBE_STR_OFF 0x0500u             /* BIOS_SEG: OEM string, mode list */
#define VBE_WINFN   0x0480u             /* BIOS_SEG: the window function   */
#define RM_RET_OFF  0x030Cu             /* BIOS_SEG: F1 E4, see hx_rm      */
static int      g_vesa;                 /* the mode, 1 + index, or 0       */
static uint32_t g_vbank;                /* the window's 64K bank           */
static uint8_t *g_vbuf;
static uint32_t g_sb_seen;              /* the card's raises delivered */
static uint8_t  sb_mem(uint32_t a);

/* The border round the picture is filled when the size changes; a size
   of nothing makes the next frame fill it. */
void dosrm_repaint(void) { g_last_w = g_last_h = 0; }

static void go_full(void);
static void present(void);

/* ------------------------------------------------------------------ */
/* Ports                                                              */
/* ------------------------------------------------------------------ */

static uint8_t io_in(void *ctx, uint16_t port)
{
    int okv;
    uint8_t v;

    (void)ctx;
    /* The Sound Blaster, its FM half and the AdLib, and the 8237. An ISA
       cycle to a card takes about a microsecond, and a program timing the
       OPL's 80 us timer, or a DSP reset's three, with a loop of reads is
       counting on that. */
    if (sb_in(port, &v, vnow())) { g_halt_us++; return v; }
    if (mpu_in(port, &v, vnow())) { g_halt_us++; return v; }
    if (lpt_in(port, &v, vnow())) { g_halt_us++; return v; }
    switch (port) {
    case 0x20: return g_ocw3 ? g_isr : g_irr;
    case 0x21: return g_imr;
    case 0xA0: return g_ocw3b ? g_isr2 : g_irr2;
    case 0xA1: return g_imr2;
    case 0x40: case 0x41: case 0x42: {
        int ch = port - 0x40;
        uint16_t cnt = g_pit_latched[ch] ? g_pit_latch[ch] : pit_count(ch);
        if (((g_pit_mode[ch] >> 4) & 3) == 1) { g_pit_latched[ch] = 0; return (uint8_t)cnt; }
        if (((g_pit_mode[ch] >> 4) & 3) == 2) { g_pit_latched[ch] = 0; return (uint8_t)(cnt >> 8); }
        v = (uint8_t)(g_pit_rd[ch] ? cnt >> 8 : cnt);
        if (g_pit_rd[ch]) g_pit_latched[ch] = 0;
        g_pit_rd[ch] ^= 1;
        return v;
    }
    case 0x60:
        g_kb_obf = 0;
        return g_kb_data;
    case 0x61: {
        /* bit 4 is the refresh toggle, which programs time short delays
           by; bit 5 is channel 2's output */
        uint64_t t = vnow();
        v = (uint8_t)(g_port61 & 0x0F);
        if ((t / 15) & 1) v |= 0x10;
        if ((g_port61 & 1) && ((pit_count(2) > g_pit_reload[2] / 2))) v |= 0x20;
        return v;
    }
    case 0x64: return (uint8_t)(0x14 | (g_kb_obf ? 1 : 0));
    case 0x70: return 0xFF;
    case 0x71: return rtc_cmos_dos(g_cmos_i);
    case 0x201: return 0xFF;                    /* no joystick */
    case 0x3DA: case 0x3BA: {
        /*
         * **THE CRTC'S OWN TIMING, NOT A TOGGLE.** A 400-line VGA frame is
         * 449 lines at seventy a second: 400 displayed, the bottom border,
         * vertical retrace at lines 412 and 413, the top border; and each
         * line blanks for its last fifth. Wolfenstein 3D synchronises on
         * the bottom border - display disabled and retrace not yet begun -
         * which a bit that flipped every eight instructions never showed
         * it, so it waited for ever. Virtual time is per instruction, so a
         * polling loop sees every phase.
         */
        uint64_t t = vnow();
        uint32_t ft = (uint32_t)(t % 14286u);
        uint32_t line = ft * 449u / 14286u;
        uint32_t in_line = ft * 449u % 14286u;
        g_vga->vblank = line >= 412 && line < 414;
        g_vga->hblank = line >= 400 || in_line >= 14286u * 4 / 5;
        break;
    }
    }
    v = vga_in(g_vga, port, &okv);
    if (okv) return v;
    refuse(0, "IN from port", port, 0);
    return 0xFF;
}

static void io_out(void *ctx, uint16_t port, uint8_t v)
{
    (void)ctx;
    if (sb_out(port, v, vnow())) { g_halt_us++; return; }
    if (mpu_out(port, v, vnow())) { g_halt_us++; return; }
    if (lpt_out(port, v, vnow())) { g_halt_us++; return; }
    switch (port) {
    case 0x20:
        if (v & 0x10) { g_icw = 1; return; }            /* ICW1 */
        if ((v & 0x18) == 0x08) { g_ocw3 = (v & 3) == 3; return; }
        eoi(v);
        if ((v & 0xE0) == 0x20 || (v & 0xE0) == 0x60) sb_eoi();
        update_intr();
        return;
    case 0x21:
        if (g_icw) {
            if (g_icw == 1) g_base8 = v & 0xF8;
            if (++g_icw > 3) g_icw = 0;
            return;
        }
        g_imr = v;
        update_intr();
        return;
    case 0xA0:
        if (v & 0x10) { g_icw2 = 1; return; }
        if ((v & 0x18) == 0x08) { g_ocw3b = (v & 3) == 3; return; }
        g_isr2 = 0;
        return;
    case 0xA1:
        if (g_icw2) { if (++g_icw2 > 3) g_icw2 = 0; return; }
        g_imr2 = v;
        return;
    case 0x43: {
        int ch = v >> 6;
        if (ch == 3) return;
        if (((v >> 4) & 3) == 0) {              /* latch */
            g_pit_latch[ch] = pit_count(ch);
            g_pit_latched[ch] = 1;
            g_pit_rd[ch] = 0;
            return;
        }
        g_pit_mode[ch] = v;
        g_pit_lo[ch] = 0;
        g_pit_rd[ch] = 0;
        return;
    }
    case 0x40: case 0x41: case 0x42: {
        int ch = port - 0x40, acc = (g_pit_mode[ch] >> 4) & 3;
        uint32_t r = g_pit_reload[ch] & 0xFFFF;
        int done = 1;
        if (acc == 1) r = (r & 0xFF00) | v;
        else if (acc == 2) r = (r & 0x00FF) | (uint32_t)v << 8;
        else if (!g_pit_lo[ch]) { r = (r & 0xFF00) | v; g_pit_lo[ch] = 1; done = 0; }
        else { r = (r & 0x00FF) | (uint32_t)v << 8; g_pit_lo[ch] = 0; }
        g_pit_reload[ch] = (r & 0xFFFF) ? (r & 0xFFFF) : 65536;
        /* The count takes effect when it is complete: the low byte of a
           pair is only half of one. */
        if (done && ch == 0) {
            g_pit_epoch = vnow();
            g_pit_next = g_pit_epoch + pit_period_us();
            once(1, "the timer reprogrammed, divisor", g_pit_reload[0],
                 1193182u / g_pit_reload[0]);
        }
        return;
    }
    case 0x60: case 0x64: return;              /* LEDs, A20 and the rest */
    case 0x61:
        g_port61 = v;
        return;
    case 0x70: g_cmos_i = v; return;
    case 0x71: case 0x80: return;
    case 0x201: return;
    }
    if (vga_out(g_vga, port, v)) return;
    refuse(2, "OUT to port", port, v);
}

/* ------------------------------------------------------------------ */
/* The video window                                                   */
/* ------------------------------------------------------------------ */

static uint8_t vid_read(void *ctx, uint32_t a)
{
    (void)ctx;
    if (a < 0xB0000 && g_vesa) return g_vbuf[(g_vbank << 16 | (a - 0xA0000)) & (VBE_BYTES - 1)];
    if (a < 0xB0000 && vga_window(g_vga)) return vga_read(g_vga, a - 0xA0000);
    return g_m[a];
}

static void vid_write(void *ctx, uint32_t a, uint8_t v)
{
    (void)ctx;
    if (a < 0xB0000 && g_vesa) {
        g_vbuf[(g_vbank << 16 | (a - 0xA0000)) & (VBE_BYTES - 1)] = v;
        return;
    }
    if (a < 0xB0000) {
        if (vga_window(g_vga)) { vga_write(g_vga, a - 0xA0000, v); go_full(); return; }
        g_m[a] = v;
        return;
    }
    if (g_m[a] != v) { g_m[a] = v; if (a >= 0xB8000) go_full(); }
}

/* ------------------------------------------------------------------ */
/* The text screen                                                    */
/* ------------------------------------------------------------------ */

#define BDA_MODE    0x449
#define BDA_COLS    0x44A
#define BDA_PAGESZ  0x44C
#define BDA_PAGEOFF 0x44E
#define BDA_CURSOR  0x450
#define BDA_SHAPE   0x460
#define BDA_PAGE    0x462
#define BDA_ROWS    0x484

static int cols(void) { return rw(BDA_COLS) ? rw(BDA_COLS) : 80; }
static int rows(void) { return rb(BDA_ROWS) + 1; }

static uint32_t text_base(int page)
{
    return (g_vga->mode == 7 ? 0xB0000u : 0xB8000u) + (uint32_t)page * rw(BDA_PAGESZ);
}

static void sync_cursor(void)
{
    int page = rb(BDA_PAGE);
    uint16_t pos = rw(BDA_CURSOR + page * 2);
    uint16_t off = (uint16_t)(rw(BDA_PAGEOFF) / 2 + (pos >> 8) * cols() + (pos & 0xFF));
    g_vga->crtc[0x0E] = (uint8_t)(off >> 8);
    g_vga->crtc[0x0F] = (uint8_t)off;
}

static void set_cursor(int page, int row, int col)
{
    ww(BDA_CURSOR + page * 2, (uint16_t)(row << 8 | col));
    if (page == rb(BDA_PAGE)) sync_cursor();
}

static void scroll(int up, int n, int attr, int r0, int c0, int r1, int c1)
{
    uint32_t b = text_base(rb(BDA_PAGE));
    int w = cols(), r, c, h;

    if (r1 >= rows()) r1 = rows() - 1;
    if (c1 >= w) c1 = w - 1;
    if (r0 > r1 || c0 > c1) return;
    h = r1 - r0 + 1;
    if (n <= 0 || n > h) n = h;
    for (r = 0; r < h; r++) {
        int dst = up ? r0 + r : r1 - r;
        int src = up ? dst + n : dst - n;
        for (c = c0; c <= c1; c++) {
            uint32_t d = b + (uint32_t)(dst * w + c) * 2;
            if (r < h - n) {
                uint32_t s = b + (uint32_t)(src * w + c) * 2;
                wb(d, g_m[s]);
                wb(d + 1, g_m[s + 1]);
            } else {
                wb(d, ' ');
                wb(d + 1, (uint8_t)attr);
            }
        }
    }
}

static void gtext(int col, int row, uint8_t ch, uint8_t colour);
extern const uint8_t g_font8[95][8];   /* tools/mkfont8.py */
static void gscroll(int up, int n, uint8_t colour, int r0, int c0, int r1, int c1);

/* A character at the cursor and the cursor moved on; in a graphics mode
   drawn in colour, which is what AH=0Eh's BL is there. */
static void tty(uint8_t ch, int page, uint8_t colour)
{
    uint16_t pos = rw(BDA_CURSOR + page * 2);
    int r = pos >> 8, c = pos & 0xFF;
    uint32_t b = text_base(page);

    switch (ch) {
    case 7: return;
    case 8: if (c) c--; break;
    case 10: r++; break;
    case 13: c = 0; break;
    default:
        if (vga_text(g_vga)) wb(b + (uint32_t)(r * cols() + c) * 2, ch);
        else gtext(c, r, ch, colour);
        c++;
    }
    if (c >= cols()) { c = 0; r++; }
    if (r >= rows()) {
        int attr = g_m[b + (uint32_t)((rows() - 1) * cols()) * 2 + 1];
        if (vga_text(g_vga)) scroll(1, 1, attr ? attr : 7, 0, 0, rows() - 1, cols() - 1);
        else gscroll(1, 1, 0, 0, 0, rows() - 1, cols() - 1);
        r = rows() - 1;
    }
    set_cursor(page, r, c);
}

/* What the program printed, to the window while it has one and to the
   screen once it has the screen. */
static void out(const char *s, int n)
{
    int i;
    if (n < 0) n = slen(s);
    for (i = 0; i < n; i++) serial_putc(s[i]);
    if (g_full) { for (i = 0; i < n; i++) tty((uint8_t)s[i], rb(BDA_PAGE), 7); }
    else if (g_out) g_out(g_out_ctx, s, n);
}

/* ------------------------------------------------------------------ */
/* CP437, for a text mode                                             */
/* ------------------------------------------------------------------ */

/*
 * **THE TEXT CELL IS 8 BY 16 AND ITS GLYPHS ARE THIS PROJECT'S.** The
 * printable ASCII range is the system font, as the Ctrl+Alt+Del screen
 * draws it; the line-drawing, block and shade characters a setup program
 * builds its windows from are COMPUTED, because they are geometry rather
 * than letterforms - a box corner is two segments, a shade a dither. The
 * accented letters and the rest of CP437 are not drawn and show the
 * missing glyph, which "Fidelity: still unverified" records.
 */
static const uint8_t g_box[40] = {
    0x50, 0x54, 0x58, 0xA4, 0x24, 0x18, 0xA8, 0xA0, 0x28, 0x88, 0x84, 0x48,
    0x14, 0x41, 0x45, 0x15, 0x51, 0x05, 0x55, 0x52, 0xA1, 0x82, 0x22, 0x8A,
    0x2A, 0xA2, 0x0A, 0xAA, 0x4A, 0x85, 0x1A, 0x25, 0x81, 0x42, 0x12, 0x21,
    0xA5, 0x5A, 0x44, 0x11,
};

static void vl(uint8_t *g, int x, int y0, int y1)
{
    int y;
    for (y = y0; y <= y1; y++) if (y >= 0 && y < 16) g[y] |= (uint8_t)(0x80 >> x);
}

static void hl(uint8_t *g, int y, int x0, int x1)
{
    int x;
    for (x = x0; x <= x1; x++) if (x >= 0 && x < 8) g[y] |= (uint8_t)(0x80 >> x);
}

static void box(uint8_t *g, uint8_t code)
{
    int u = code >> 6 & 3, d = code >> 4 & 3, l = code >> 2 & 3, r = code & 3;
    int cx = 3, cy = 7, k;
    int hd = l == 2 || r == 2, vd = u == 2 || d == 2;
    int hboth = l && r, vboth = u && d;

    if (u == 1) vl(g, cx, 0, !hd ? cy : hboth ? cy - 1 : cy + 1);
    if (d == 1) vl(g, cx, !hd ? cy : hboth ? cy + 1 : cy - 1, 15);
    if (l == 1) hl(g, cy, 0, !vd ? cx : vboth ? cx - 1 : cx + 1);
    if (r == 1) hl(g, cy, !vd ? cx : vboth ? cx + 1 : cx - 1, 7);
    for (k = -1; k <= 1; k += 2) {
        int side_h = k < 0 ? l : r;             /* a horizontal on this side */
        int side_v = k < 0 ? u : d;
        if (u == 2) vl(g, cx + k, 0, !(l || r) ? (d ? 15 : cy) : !hd ? cy : side_h ? cy - 1 : cy + 1);
        if (d == 2) vl(g, cx + k, !(l || r) ? (u ? 0 : cy) : !hd ? cy : side_h ? cy + 1 : cy - 1, 15);
        if (l == 2) hl(g, cy + k, 0, !(u || d) ? (r ? 7 : cx) : !vd ? cx : side_v ? cx - 1 : cx + 1);
        if (r == 2) hl(g, cy + k, !(u || d) ? (l ? 0 : cx) : !vd ? cx : side_v ? cx + 1 : cx - 1, 7);
    }
}

static void glyph(uint8_t ch, uint8_t *g)
{
    int i;

    for (i = 0; i < 16; i++) g[i] = 0;
    if (ch >= FONT_FIRST && ch <= FONT_LAST) {
        int gi = font_glyph_index((char)ch);
        for (i = 0; i < FONT_HEIGHT; i++) g[i + 2] = g_sysfont_bits[gi][i];
        return;
    }
    if (ch >= 0xB3 && ch <= 0xDA) { box(g, g_box[ch - 0xB3]); return; }
    switch (ch) {
    case 0x00: case 0xFF: return;
    case 0xB0: for (i = 0; i < 16; i++) g[i] = (i & 1) ? 0x22 : 0x88; return;
    case 0xB1: for (i = 0; i < 16; i++) g[i] = (i & 1) ? 0x55 : 0xAA; return;
    case 0xB2: for (i = 0; i < 16; i++) g[i] = (i & 1) ? 0xDD : 0x77; return;
    case 0xDB: for (i = 0; i < 16; i++) g[i] = 0xFF; return;
    case 0xDC: for (i = 8; i < 16; i++) g[i] = 0xFF; return;
    case 0xDD: for (i = 0; i < 16; i++) g[i] = 0xF0; return;
    case 0xDE: for (i = 0; i < 16; i++) g[i] = 0x0F; return;
    case 0xDF: for (i = 0; i < 8; i++) g[i] = 0xFF; return;
    case 0xFE: for (i = 5; i < 11; i++) g[i] = 0x7C; return;
    case 0x07: case 0xF9: g[7] = g[8] = 0x18; if (ch == 0x07) g[6] = g[9] = 0x3C; return;
    case 0xFA: g[8] = 0x10; return;
    case 0x10: case 0x11:                       /* triangles left and right */
        for (i = 0; i < 7; i++) {
            int w = i < 4 ? i + 1 : 7 - i;
            uint8_t row = (uint8_t)(0xFF << (8 - w));
            g[4 + i] = ch == 0x10 ? (uint8_t)(row >> 1) : (uint8_t)(row >> (7 - w));
        }
        return;
    case 0x1E: case 0x1F:                       /* triangles up and down */
        for (i = 0; i < 4; i++) {
            uint8_t row = (uint8_t)((0xFE << (3 - i)) & (0xFE >> (3 - i)) & 0xFE);
            g[ch == 0x1E ? 5 + i : 11 - i] = row;
        }
        return;
    case 0x18: case 0x19:
        vl(g, 3, 3, 12);
        if (ch == 0x18) { hl(g, 4, 2, 4); hl(g, 5, 1, 5); }
        else { hl(g, 11, 2, 4); hl(g, 10, 1, 5); }
        return;
    case 0x1A: case 0x1B:
        hl(g, 7, 1, 6);
        if (ch == 0x1A) { vl(g, 5, 6, 8); vl(g, 4, 5, 9); }
        else { vl(g, 2, 6, 8); vl(g, 3, 5, 9); }
        return;
    case 0x04:
        for (i = 0; i < 4; i++) { g[4 + i] = g[10 - i] = (uint8_t)((0x10 << i) | (0x10 >> i)); }
        for (i = 0; i < 7; i++) {
            int w = i < 4 ? i : 6 - i, x;
            g[4 + i] = 0;
            for (x = 3 - w; x <= 3 + w; x++) g[4 + i] |= (uint8_t)(0x80 >> x);
        }
        return;
    }
    {
        int gi = font_glyph_index(FONT_MISSING);
        for (i = 0; i < FONT_HEIGHT; i++) g[i + 2] = g_sysfont_bits[gi][i];
    }
}

/*
 * **TEXT IN A GRAPHICS MODE**, as the BIOS drew it: the character's
 * glyph at its cell, its set pixels in the colour asked for and the rest
 * nought - or, with bit 7 of the colour in a sixteen-colour, CGA or
 * monochrome mode, its set pixels XORed and the rest left alone. A cell
 * is eight wide, and eight, fourteen or sixteen high by the mode's lines,
 * which is what INT 10h AH=00h puts at 0485h. Printable ASCII in an
 * eight-row cell is tools/mkfont8.py's font, drawn here because the
 * BIOS's own is IBM's; everything else is the text screen's sixteen-row
 * glyph, a shorter cell taking each of its rows as the OR of the rows it
 * covers so that a line is never lost.
 */
static void gfx_size(int *w, int *h)
{
    int m = g_vga->mode;

    if (g_vesa) { *w = g_vbe_modes[g_vesa - 1].w; *h = g_vbe_modes[g_vesa - 1].h; return; }
    *w = m == 4 || m == 5 || m == 0x0D || m == 0x13 ? 320 : 640;
    *h = m == 0x0F || m == 0x10 ? 350 : m == 0x11 || m == 0x12 ? 480 : 200;
}

static uint8_t gpx_mask(void)
{
    int m = g_vga->mode;
    if (g_vesa || m == 0x13) return 0xFF;
    if (m == 4 || m == 5) return 0x03;
    if (m == 6 || m == 0x0F || m == 0x11) return 0x01;
    return 0x0F;
}

static uint8_t gpx_get(int x, int y)
{
    struct vga *v = g_vga;
    int w, h, p;
    uint8_t c = 0;

    gfx_size(&w, &h);
    if (x < 0 || y < 0 || x >= w || y >= h) return 0;
    if (g_vesa) return g_vbuf[((uint32_t)y * (uint32_t)w + (uint32_t)x) & (VBE_BYTES - 1)];
    if (v->mode == 0x13) {
        uint32_t a = (uint32_t)y * 320 + (uint32_t)x;
        return v->plane[a & 3][a >> 2];
    }
    if (vga_cga(v)) {
        uint32_t a = 0xB8000u + (uint32_t)(y & 1) * 0x2000 + (uint32_t)(y >> 1) * 80;
        if (v->mode == 6) return (uint8_t)(g_m[a + (uint32_t)(x >> 3)] >> (7 - (x & 7)) & 1);
        return (uint8_t)(g_m[a + (uint32_t)(x >> 2)] >> (6 - 2 * (x & 3)) & 3);
    }
    {
        uint32_t o = (uint32_t)y * (v->crtc[0x13] * 2u) + (uint32_t)(x >> 3);
        for (p = 0; p < 4; p++)
            if (v->plane[p][o & 0xFFFF] & (0x80 >> (x & 7))) c |= (uint8_t)(1 << p);
    }
    return c;
}

static void gpx_set(int x, int y, uint8_t c)
{
    struct vga *v = g_vga;
    int w, h, p;

    gfx_size(&w, &h);
    if (x < 0 || y < 0 || x >= w || y >= h) return;
    if (g_vesa) { g_vbuf[((uint32_t)y * (uint32_t)w + (uint32_t)x) & (VBE_BYTES - 1)] = c; return; }
    if (v->mode == 0x13) {
        uint32_t a = (uint32_t)y * 320 + (uint32_t)x;
        v->plane[a & 3][a >> 2] = c;
        return;
    }
    if (vga_cga(v)) {
        uint32_t a = 0xB8000u + (uint32_t)(y & 1) * 0x2000 + (uint32_t)(y >> 1) * 80;
        if (v->mode == 6) {
            uint8_t bit = (uint8_t)(0x80 >> (x & 7));
            a += (uint32_t)(x >> 3);
            g_m[a] = (uint8_t)((g_m[a] & ~bit) | (c & 1 ? bit : 0));
        } else {
            int sh = 6 - 2 * (x & 3);
            a += (uint32_t)(x >> 2);
            g_m[a] = (uint8_t)((g_m[a] & ~(3 << sh)) | (c & 3) << sh);
        }
        return;
    }
    {
        uint32_t o = ((uint32_t)y * (v->crtc[0x13] * 2u) + (uint32_t)(x >> 3)) & 0xFFFF;
        uint8_t bit = (uint8_t)(0x80 >> (x & 7));
        for (p = 0; p < 4; p++)
            v->plane[p][o] = (uint8_t)((v->plane[p][o] & ~bit) | ((c >> p) & 1 ? bit : 0));
    }
}

static int cell_h(void)
{
    int h = rw(0x485);
    return h == 8 || h == 14 || h == 16 ? h : 8;
}

static void gtext(int col, int row, uint8_t ch, uint8_t colour)
{
    uint8_t g[16], mask = gpx_mask();
    int chh = cell_h(), y, x, k;
    int xor_ = mask != 0xFF && (colour & 0x80);
    uint8_t c = (uint8_t)(colour & mask);

    glyph(ch, g);
    for (y = 0; y < chh; y++) {
        uint8_t bits = 0;
        if (chh == 8 && ch >= 0x20 && ch <= 0x7E) bits = g_font8[ch - 0x20][y];
        else for (k = y * 16 / chh; k < (y + 1) * 16 / chh; k++) bits |= g[k];
        for (x = 0; x < 8; x++) {
            int px = col * 8 + x, py = row * chh + y;
            if (bits & (0x80 >> x)) gpx_set(px, py, xor_ ? (uint8_t)(gpx_get(px, py) ^ c) : c);
            else if (!xor_) gpx_set(px, py, 0);
        }
    }
    go_full();
}

/* AH=06h and 07h in a graphics mode: whole cells of pixels moved, the
   rows left behind filled with colour. */
static void gscroll(int up, int n, uint8_t colour, int r0, int c0, int r1, int c1)
{
    int chh = cell_h(), w = cols(), r, x, h;
    uint8_t c = (uint8_t)(colour & gpx_mask());

    if (r1 >= rows()) r1 = rows() - 1;
    if (c1 >= w) c1 = w - 1;
    if (r0 > r1 || c0 > c1) return;
    h = (r1 - r0 + 1) * chh;
    n *= chh;
    if (n <= 0 || n > h) n = h;
    for (r = 0; r < h; r++) {
        int dst = up ? r0 * chh + r : (r1 + 1) * chh - 1 - r;
        int src = up ? dst + n : dst - n;
        for (x = c0 * 8; x < (c1 + 1) * 8; x++)
            gpx_set(x, dst, r < h - n ? gpx_get(x, src) : c);
    }
    go_full();
}

static void render_text(int *w, int *h)
{
    int cw, rw_, cur, cs, ce, chh, r, c, y, x;
    uint32_t b = text_base(rb(BDA_PAGE));
    int blink = (g_vga->attr[0x10] & 0x08) != 0;
    int phase = (timer_ms() / 267) & 1;
    uint8_t gl[16];

    vga_text_geometry(g_vga, &cw, &rw_, &cur, &cs, &ce, &chh);
    if (chh > 16) chh = 16;
    if (cw * 8 > 720) cw = 90;
    if (rw_ * chh > 480) rw_ = 480 / chh;
    for (r = 0; r < rw_; r++)
        for (c = 0; c < cw; c++) {
            uint32_t a = b + (uint32_t)(r * cw + c) * 2;
            uint8_t ch = g_m[a], at = g_m[a + 1];
            int fg, bg;
            dosmouse_text(cw, c, r, &ch, &at);
            fg = at & 15;
            bg = (at >> 4) & 15;
            if (blink) {
                bg &= 7;
                if ((at & 0x80) && phase) fg = bg;
            }
            glyph(ch, gl);
            for (y = 0; y < chh; y++) {
                uint8_t bits = gl[chh == 16 ? y : y * 16 / chh];
                uint8_t *d = g_frame + (r * chh + y) * cw * 8 + c * 8;
                if (r * cw + c == cur && cs >= 0 && y >= cs && y <= ce && phase)
                    bits = 0xFF, bg = fg;
                for (x = 0; x < 8; x++)
                    d[x] = (uint8_t)((bits & (0x80 >> x)) ? fg : bg);
            }
        }
    for (x = 0; x < 16; x++) g_pal[x] = vga_text_colour(g_vga, x);
    *w = cw * 8;
    *h = rw_ * chh;
}

static DWORD g_present_ms;
static uint64_t g_present_rf;
static uint32_t g_present_gen;          /* the pointer, as last presented */

/*
 * **A FRAME THAT HAS NOT CHANGED IS NOT PUT ON THE PANEL AGAIN.** A frame
 * goes out at every retrace, seventy a second, and One Must Fall 2097 sat
 * on a black screen while it loaded with a quarter of the machine's time
 * going into blitting the same black frame - measured by the cycle counter.
 * On a notebook that is a scaled write to uncached memory each time. So
 * the finished frame, pointer and palette included, is compared with the
 * last one shown, which is a read of RAM, and the blit is skipped when they
 * agree - but never for longer than a second, so that a panel something
 * else drew on, the Ctrl+Alt+Del screen or the log, comes back.
 */
static void blit(const uint8_t *pix, int w, int h)
{
    int i, n = w * h;

    if (g_shown && w == g_shown_w && h == g_shown_h
        && timer_ms() - g_shown_ms < 1000) {
        for (i = 0; i < 256 && g_pal[i] == g_shown_pal[i]; i++) ;
        if (i == 256) {
            const uint32_t *a = (const uint32_t *)pix, *b = (const uint32_t *)g_shown;
            int k, words = n / 4;
            for (k = 0; k < words && a[k] == b[k]; k++) ;
            if (k == words) {
                for (k = words * 4; k < n && pix[k] == g_shown[k]; k++) ;
                if (k == n) { g_skips++; return; }
            }
        }
    }
    fb_panel_blit8(pix, w, h, g_pal);
    g_blits++;
    if (g_shown && n <= 720 * 480) {
        for (i = 0; i < n; i++) g_shown[i] = pix[i];
        for (i = 0; i < 256; i++) g_shown_pal[i] = g_pal[i];
        g_shown_w = w;
        g_shown_h = h;
        g_shown_ms = timer_ms();
    }
}

static void present(void)
{
    int w, h;

    if (!g_full || sys_cad_showing()) return;
    if (g_vesa) {
        int i;
        w = g_vbe_modes[g_vesa - 1].w;
        h = g_vbe_modes[g_vesa - 1].h;
        for (i = 0; i < 256; i++) g_pal[i] = vga_dac_colour(g_vga, i);
        fb_hold(1);
        if (w != g_last_w || h != g_last_h) {
            fb_panel_fill(0);
            g_last_w = w;
            g_last_h = h;
            g_shown_w = 0;
        }
        dosmouse_draw(g_vbuf, w, h, 0x0F);
        blit(g_vbuf, w, h);
        dosmouse_undraw();
        return;
    }
    if (vga_text(g_vga)) render_text(&w, &h);
    else {
        int m = g_vga->mode;
        vga_render(g_vga, g_m, g_frame, &w, &h, g_pal);
        dosmouse_draw(g_frame, w, h,
                      m == 4 || m == 5 ? 3 : m == 6 || m == 0x0F || m == 0x11 ? 1 : 0x0F);
    }
    fb_hold(1);
    if (w != g_last_w || h != g_last_h) {
        fb_panel_fill(0);
        g_last_w = w;
        g_last_h = h;
        g_shown_w = 0;
    }
    blit(g_frame, w, h);
    dosmouse_undraw();
}

static void go_full(void)
{
    if (g_full) return;
    g_full = 1;
    g_last_w = g_last_h = 0;
    kprintf("dosrm: the program has the screen\n");
}

/* The text of the screen, back into the window it came from. */
static void hand_back_text(void)
{
    int w = cols(), h = rows(), r, c, last = -1;
    uint32_t b = text_base(rb(BDA_PAGE));
    char line[136];

    if (!g_out || w > 132) return;
    for (r = 0; r < h; r++)
        for (c = 0; c < w; c++)
            if (g_m[b + (uint32_t)(r * w + c) * 2] > ' ' ) last = r;
    for (r = 0; r <= last; r++) {
        int n = 0, e = 0;
        for (c = 0; c < w; c++) {
            uint8_t ch = g_m[b + (uint32_t)(r * w + c) * 2];
            line[n++] = (char)(ch >= 0x20 && ch < 0x7F ? ch : ch >= 0xB3 && ch <= 0xDA ? '+' : ' ');
            if (line[n - 1] != ' ') e = n;
        }
        line[e] = '\n';
        g_out(g_out_ctx, line, e + 1);
    }
}

/* ------------------------------------------------------------------ */
/* Memory: DOS's arena chain                                          */
/* ------------------------------------------------------------------ */

static void mcb_set(uint16_t seg, char kind, uint16_t owner, uint16_t size)
{
    uint32_t a = (uint32_t)seg << 4;
    int i;
    wb(a, (uint8_t)kind);
    ww(a + 1, owner);
    ww(a + 3, size);
    for (i = 5; i < 16; i++) wb(a + (uint32_t)i, 0);
}

/* Join each free block to the free blocks after it. */
static void mcb_merge(void)
{
    uint16_t s = ENV_MCB;
    int n;

    for (n = 0; n < 2048; n++) {
        uint32_t a = (uint32_t)s << 4;
        uint16_t size = rw(a + 3);
        if (rb(a) == 'Z') return;
        if (rw(a + 1) == 0) {
            uint32_t na = (uint32_t)(s + size + 1) << 4;
            if (rw(na + 1) == 0) {
                char k = (char)rb(na);
                mcb_set(s, k, 0, (uint16_t)(size + rw(na + 3) + 1));
                continue;
            }
        }
        s = (uint16_t)(s + size + 1);
    }
}

/* DOS 48h: first fit. Returns the block's segment, or 0 with the largest
   free block in *largest. */
static uint16_t mcb_alloc(uint16_t paras, uint16_t owner, uint16_t *largest)
{
    uint16_t s = ENV_MCB, best = 0;
    int n;

    mcb_merge();
    for (n = 0; n < 2048; n++) {
        uint32_t a = (uint32_t)s << 4;
        char k = (char)rb(a);
        uint16_t size = rw(a + 3);
        if (k != 'M' && k != 'Z') break;
        if (rw(a + 1) == 0) {
            if (size >= paras) {
                if (size > paras + 1) {
                    mcb_set((uint16_t)(s + paras + 1), k, 0, (uint16_t)(size - paras - 1));
                    mcb_set(s, 'M', owner, paras);
                } else {
                    mcb_set(s, k, owner, size);
                }
                return (uint16_t)(s + 1);
            }
            if (size > best) best = size;
        }
        if (k == 'Z') break;
        s = (uint16_t)(s + size + 1);
    }
    if (largest) *largest = best;
    return 0;
}

static int mcb_valid(uint16_t seg)
{
    uint16_t s = ENV_MCB;
    int n;
    for (n = 0; n < 2048; n++) {
        uint32_t a = (uint32_t)s << 4;
        char k = (char)rb(a);
        if (k != 'M' && k != 'Z') return 0;
        if (s + 1 == seg) return 1;
        if (k == 'Z') return 0;
        s = (uint16_t)(s + rw(a + 3) + 1);
    }
    return 0;
}

/* DOS 4Ah: grow into a free block after it, or shrink. */
static int mcb_resize(uint16_t seg, uint16_t paras, uint16_t *largest)
{
    uint16_t m = (uint16_t)(seg - 1);
    uint32_t a = (uint32_t)m << 4;
    char k;
    uint16_t size, owner, avail;

    if (!mcb_valid(seg)) return 9;
    mcb_merge();
    k = (char)rb(a);
    size = rw(a + 3);
    owner = rw(a + 1);
    avail = size;
    if (k == 'M') {
        uint32_t na = (uint32_t)(m + size + 1) << 4;
        if (rw(na + 1) == 0) avail = (uint16_t)(size + rw(na + 3) + 1);
    }
    if (paras > avail) { *largest = avail; return 8; }
    if (paras > size) {                         /* take the next block */
        uint32_t na = (uint32_t)(m + size + 1) << 4;
        k = (char)rb(na);
        size = avail;
    }
    if (size > paras + 1) {
        mcb_set((uint16_t)(m + paras + 1), k, 0, (uint16_t)(size - paras - 1));
        mcb_set(m, 'M', owner, paras);
    } else {
        mcb_set(m, k, owner, size);
    }
    mcb_merge();
    return 0;
}

/* ------------------------------------------------------------------ */
/* Files                                                              */
/* ------------------------------------------------------------------ */

static int dos_path(uint32_t a, char *outp, int max)
{
    char name[VFS_MAX_PATH];
    int i, n = 0;

    for (i = 0; i < VFS_MAX_PATH - 1; i++) {
        char ch = (char)rb(a + (uint32_t)i);
        if (!ch) break;
        name[i] = upc(ch == '/' ? '\\' : ch);
    }
    name[i] = 0;
    while (i > 0 && name[i - 1] == ' ') name[--i] = 0;
    if (!name[0]) return 0;
    if (name[1] == ':') {
        if (name[2] == '\\') scpy(outp, name, max);
        else {                                  /* D:FILE, against D:'s directory */
            scpy(outp, g_cwd, max);
            outp[0] = name[0];
            n = slen(outp);
            if (n && outp[n - 1] != '\\') outp[n++] = '\\';
            scpy(outp + n, name + 2, max - n);
        }
    } else if (name[0] == '\\') {
        outp[0] = g_cwd[0]; outp[1] = ':';
        scpy(outp + 2, name, max - 2);
    } else {
        scpy(outp, g_cwd, max);
        n = slen(outp);
        if (n && outp[n - 1] != '\\' && n < max - 1) outp[n++] = '\\';
        scpy(outp + n, name, max - n);
    }
    return 1;
}

/* The base name of a path, upper case, for the device names. */
static int device_of(const char *path)
{
    const char *b = path;
    int i;
    char nm[9];

    for (i = 0; path[i]; i++) if (path[i] == '\\' || path[i] == ':') b = path + i + 1;
    for (i = 0; i < 8 && b[i] && b[i] != '.'; i++) nm[i] = b[i];
    nm[i] = 0;
    if (!slen(nm)) return 0;
    if (nm[0] == 'C' && nm[1] == 'O' && nm[2] == 'N' && !nm[3]) return 1;
    if (nm[0] == 'N' && nm[1] == 'U' && nm[2] == 'L' && !nm[3]) return 2;
    if ((nm[0] == 'P' && nm[1] == 'R' && nm[2] == 'N' && !nm[3])
        || (nm[0] == 'A' && nm[1] == 'U' && nm[2] == 'X' && !nm[3])) return 2;
    if (dpmih_ems() && nm[0] == 'E' && nm[1] == 'M' && nm[2] == 'M' && nm[3] == 'X'
        && nm[4] == 'X' && nm[5] == 'X' && nm[6] == 'X' && nm[7] == '0' && !nm[8]) return 2;
    return 0;
}

static int new_handle(struct vfs_file *f, int dev)
{
    int h;
    for (h = 5; h < MAX_FILES; h++)
        if (!g_fh[h] && !g_dev[h]) { g_fh[h] = f; g_dev[h] = (uint8_t)dev; return h; }
    if (f) vfs_close(f);
    return -1;
}

static void close_all(void)
{
    int h;
    for (h = 0; h < MAX_FILES; h++) {
        if (g_fh[h]) vfs_close(g_fh[h]);
        g_fh[h] = 0;
        g_dev[h] = 0;
    }
}

/* A buffer of the program's, as a kernel pointer when it is ordinary
   memory - and NULL when it reaches the video window or past a megabyte. */
static uint8_t *plain(uint32_t a, uint32_t n)
{
    if (a + n <= 0xA0000) return g_m + a;
    if (a >= 0x100000 && a + n <= g_memsz && a + n >= a) return g_m + a;   /* a DPMI client's */
    return 0;
}

static int file_read(struct vfs_file *f, uint32_t a, uint32_t n)
{
    uint8_t *p = plain(a, n);
    uint8_t tmp[512];
    int got = 0, k;
    uint32_t i;

    if (p) return vfs_read(f, p, n);
    while (n) {
        uint32_t chunk = n > sizeof(tmp) ? sizeof(tmp) : n;
        k = vfs_read(f, tmp, chunk);
        if (k < 0) return got ? got : k;
        for (i = 0; i < (uint32_t)k; i++) x86_wr8(&g_cpu, a + (uint32_t)got + i, tmp[i]);
        got += k;
        n -= (uint32_t)k;
        if ((uint32_t)k < chunk) break;
    }
    return got;
}

static int file_write(struct vfs_file *f, uint32_t a, uint32_t n)
{
    uint8_t *p = plain(a, n);
    uint8_t tmp[512];
    int put = 0, k;
    uint32_t i;

    if (p) return vfs_write(f, p, n);
    while (n) {
        uint32_t chunk = n > sizeof(tmp) ? sizeof(tmp) : n;
        for (i = 0; i < chunk; i++) tmp[i] = rb(a + (uint32_t)put + i);
        k = vfs_write(f, tmp, chunk);
        if (k < 0) return put ? put : k;
        put += k;
        n -= (uint32_t)k;
        if ((uint32_t)k < chunk) break;
    }
    return put;
}

/* ------------------------------------------------------------------ */
/* The keyboard, as the BIOS kept it                                  */
/* ------------------------------------------------------------------ */

static const char g_kn[] =
    "\0\0331234567890-=\b\tqwertyuiop[]\r\0asdfghjkl;'`\0\\zxcvbnm,./\0*\0 ";
static const char g_ks[] =
    "\0\033!@#$%^&*()_+\b\tQWERTYUIOP{}\r\0ASDFGHJKL:\"~\0|ZXCVBNM<>?\0*\0 ";

static int g_e0;

static void kb_store(uint16_t code)
{
    uint16_t head = rw(0x41A), tail = rw(0x41C), next;
    next = (uint16_t)(tail + 2);
    if (next >= 0x3E) next = 0x1E;
    if (next == head) return;                   /* the buffer is full: beep */
    ww(0x400 + tail, code);
    ww(0x41C, next);
}

/* INT 9's work, for a scancode the stub read from port 60h. */
static void bios_key(uint8_t sc)
{
    uint8_t fl = rb(0x417);
    int up = sc & 0x80, k = sc & 0x7F, ext = g_e0;
    uint8_t ascii = 0;

    if (sc == 0xE0 || sc == 0xE1) { g_e0 = 1; return; }
    g_e0 = 0;
    switch (k) {
    case 0x2A: fl = up ? fl & ~2 : fl | 2; wb(0x417, fl); return;
    case 0x36: fl = up ? fl & ~1 : fl | 1; wb(0x417, fl); return;
    case 0x1D: fl = up ? fl & ~4 : fl | 4; wb(0x417, fl); return;
    case 0x38: fl = up ? fl & ~8 : fl | 8; wb(0x417, fl); return;
    case 0x3A: if (!up) wb(0x417, fl ^ 0x40); return;
    case 0x45: if (!up) wb(0x417, fl ^ 0x20); return;
    case 0x46: if (!up) wb(0x417, fl ^ 0x10); return;
    }
    if (up) return;
    if (!ext && k < (int)sizeof(g_kn) - 1) {
        int shift = (fl & 3) != 0;
        char ch = shift ? g_ks[k] : g_kn[k];
        if ((fl & 0x40) && ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
        else if ((fl & 0x40) && ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
        ascii = (uint8_t)ch;
        if (fl & 4) ascii = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')
                          ? (uint8_t)(ch & 0x1F) : (k == 0x1C ? 10 : 0);
        if (fl & 8) ascii = 0;
    } else if (ext && k == 0x1C) {
        ascii = 13;
    } else if (ext && k == 0x35) {
        ascii = '/';
    }
    if (k >= 0x3B && k <= 0x44) {               /* F1-F10 */
        if (fl & 8) k += 0x2D;
        else if (fl & 4) k += 0x23;
        else if (fl & 3) k += 0x19;
        ascii = 0;
    } else if (k == 0x57 || k == 0x58) {
        k = k == 0x57 ? 0x85 : 0x86;
        ascii = 0;
    } else if (!ascii && (fl & 8) && k >= 0x02 && k <= 0x0D) {
        k += 0x76;                              /* Alt+1 .. Alt+= */
    }
    if (k == 0 || k > 0x86) return;
    kb_store((uint16_t)(k << 8 | ascii));
}

static int kb_peek(uint16_t *code)
{
    uint16_t head = rw(0x41A), tail = rw(0x41C);
    if (head == tail) return 0;
    *code = rw(0x400 + head);
    return 1;
}

static void kb_pop(void)
{
    uint16_t head = (uint16_t)(rw(0x41A) + 2);
    if (head >= 0x3E) head = 0x1E;
    ww(0x41A, head);
}

/* ------------------------------------------------------------------ */
/* INT 10h                                                            */
/* ------------------------------------------------------------------ */

static void set_mode(int mode)
{
    int keep = mode & 0x80, i;
    int m = mode & 0x7F;

    g_vesa = 0;
    if (!vga_set_mode(g_vga, m)) {
        refuse(3, "INT 10h video mode not known", (uint32_t)m, 0);
        return;
    }
    go_full();
    dosmouse_mode(m);
    wb(BDA_MODE, (uint8_t)m);
    ww(BDA_COLS, (uint16_t)(g_vga->crtc[1] + 1));
    ww(BDA_PAGEOFF, 0);
    wb(BDA_PAGE, 0);
    for (i = 0; i < 8; i++) ww(BDA_CURSOR + i * 2, 0);
    if (vga_text(g_vga)) {
        ww(BDA_PAGESZ, (uint16_t)(cols() * 25 * 2 <= 0x1000 ? 0x1000 : 0x2000));
        wb(BDA_ROWS, 24);
        ww(0x485, 16);
        ww(BDA_SHAPE, 0x0D0E);
        if (!keep)
            for (i = 0; i < 0x8000; i += 2) { wb(text_base(0) + (uint32_t)i, ' '); wb(text_base(0) + (uint32_t)i + 1, 7); }
    } else {
        /* What the BIOS put there for a graphics mode: forty columns at
           320 pixels and eighty at 640, and a cell of eight lines, fourteen
           at 350 and sixteen at 480 - thirty rows of them. */
        int w, h;
        gfx_size(&w, &h);
        ww(BDA_COLS, (uint16_t)(w / 8));
        ww(BDA_PAGESZ, 0);
        wb(BDA_ROWS, (uint8_t)(h / (h == 350 ? 14 : h == 480 ? 16 : 8) - 1));
        ww(0x485, (uint16_t)(h == 350 ? 14 : h == 480 ? 16 : 8));
        if (vga_cga(g_vga) && !keep)
            for (i = 0; i < 0x4000; i++) wb(0xB8000u + (uint32_t)i, 0);
    }
    sync_cursor();
    kprintf("dosrm: video mode 0x%x\n", (uint32_t)m);
}

static void put_pixel(int x, int y, uint8_t c)
{
    struct vga *v = g_vga;
    uint32_t pitch = v->crtc[0x13] * 2u;

    if (v->mode == 0x13) {
        uint32_t a = (uint32_t)y * 320 + (uint32_t)x;
        v->plane[a & 3][a >> 2] = c;
    } else if (vga_window(v)) {
        uint32_t o = (uint32_t)y * pitch + (uint32_t)(x >> 3);
        uint8_t bit = (uint8_t)(0x80 >> (x & 7));
        int p;
        for (p = 0; p < 4; p++) {
            if (c & 0x80) v->plane[p][o] ^= (uint8_t)((c >> p) & 1 ? bit : 0);
            else v->plane[p][o] = (uint8_t)((v->plane[p][o] & ~bit) | ((c >> p) & 1 ? bit : 0));
        }
    }
}

static void vbe_put16(uint32_t a, uint32_t v) { wb(a, (uint8_t)v); wb(a + 1, (uint8_t)(v >> 8)); }

static int vbe_find(uint16_t mode)
{
    int k;
    for (k = 0; k < VBE_NMODES; k++) if (g_vbe_modes[k].mode == (mode & 0x1FF)) return k;
    return -1;
}

static void vbe(void)
{
    uint32_t b = g_cpu.base[X86_ES] + ODI, i;
    int k;

    switch (AL) {
    case 0x00: {                                /* controller information */
        static const char oem[] = "Mullion VBE";
        uint32_t s = ((uint32_t)BIOS_SEG << 4) + VBE_STR_OFF;
        for (i = 0; i < 256; i++) wb(b + i, 0);
        wb(b, 'V'); wb(b + 1, 'E'); wb(b + 2, 'S'); wb(b + 3, 'A');
        vbe_put16(b + 4, 0x0102);
        for (i = 0; oem[i]; i++) g_m[s + i] = (uint8_t)oem[i];
        g_m[s + i] = 0;
        vbe_put16(b + 6, VBE_STR_OFF);
        vbe_put16(b + 8, BIOS_SEG);
        for (k = 0; k < VBE_NMODES; k++) {
            g_m[s + 16 + 2 * (uint32_t)k] = (uint8_t)g_vbe_modes[k].mode;
            g_m[s + 17 + 2 * (uint32_t)k] = (uint8_t)(g_vbe_modes[k].mode >> 8);
        }
        g_m[s + 16 + 2 * (uint32_t)k] = 0xFF;
        g_m[s + 17 + 2 * (uint32_t)k] = 0xFF;
        vbe_put16(b + 14, VBE_STR_OFF + 16);
        vbe_put16(b + 16, BIOS_SEG);
        vbe_put16(b + 18, VBE_BYTES >> 16);     /* in 64K units */
        set16(X86_AX, 0x004F);
        return;
    }
    case 0x01:                                  /* mode information */
        if ((k = vbe_find((uint16_t)CX)) < 0) break;
        for (i = 0; i < 256; i++) wb(b + i, 0);
        vbe_put16(b + 0, 0x001B);               /* supported, colour, graphics */
        wb(b + 2, 0x07);                        /* window A: readable, writable */
        vbe_put16(b + 4, 64);                   /* granularity, KB */
        vbe_put16(b + 6, 64);                   /* size, KB */
        vbe_put16(b + 8, 0xA000);
        vbe_put16(b + 12, VBE_WINFN);
        vbe_put16(b + 14, BIOS_SEG);
        vbe_put16(b + 16, g_vbe_modes[k].w);    /* bytes per scan line */
        vbe_put16(b + 18, g_vbe_modes[k].w);
        vbe_put16(b + 20, g_vbe_modes[k].h);
        wb(b + 22, 8); wb(b + 23, 16);
        wb(b + 24, 1); wb(b + 25, 8); wb(b + 26, 1);
        wb(b + 27, 4);                          /* packed pixel */
        wb(b + 29, 0);                          /* one page */
        wb(b + 30, 1);
        set16(X86_AX, 0x004F);
        return;
    case 0x02:                                  /* set mode */
        if ((BX & 0x1FF) < 0x100) { set_mode((BX & 0x7F) | (BX & 0x8000 ? 0x80 : 0)); set16(X86_AX, 0x004F); return; }
        if ((k = vbe_find((uint16_t)BX)) < 0) break;
        if (!g_vbuf && !(g_vbuf = kalloc(VBE_BYTES))) break;
        set_mode(0x13);
        g_vesa = k + 1;
        g_vbank = 0;
        if (!(BX & 0x8000)) for (i = 0; i < VBE_BYTES; i++) g_vbuf[i] = 0;
        g_last_w = g_last_h = 0;
        kprintf("dosrm: VESA mode %xh, %d by %d\n", (uint32_t)g_vbe_modes[k].mode,
                g_vbe_modes[k].w, g_vbe_modes[k].h);
        set16(X86_AX, 0x004F);
        return;
    case 0x03:
        set16(X86_BX, g_vesa ? g_vbe_modes[g_vesa - 1].mode : (uint16_t)g_vga->mode);
        set16(X86_AX, 0x004F);
        return;
    case 0x05:                                  /* window control */
        if (!g_vesa || (BX & 0xFF) > 1) break;
        if ((BX & 0xFF) == 1) {                 /* window B is not there */
            if ((BX >> 8) == 1) set16(X86_DX, 0);
        } else if ((BX >> 8) == 1) {
            set16(X86_DX, (uint16_t)g_vbank);
        } else {
            if (DX >= (VBE_BYTES >> 16)) break;
            g_vbank = DX;
        }
        set16(X86_AX, 0x004F);
        return;
    case 0x08:                                  /* DAC width: six bits */
        set16(X86_BX, (uint16_t)((BX & 0xFF) | 6u << 8));
        set16(X86_AX, 0x004F);
        return;
    }
    refuse(7, "VESA function not answered", AX, BX);
    set16(X86_AX, 0x014F);
}

static void int10(void)
{
    int page = BH & 7, i;

    switch (AH) {
    case 0x00: set_mode(AL); return;
    case 0x01:
        g_vga->crtc[0x0A] = (uint8_t)CH;
        g_vga->crtc[0x0B] = (uint8_t)CL;
        ww(BDA_SHAPE, (uint16_t)CX);
        return;
    case 0x02: set_cursor(page, DH, DL); return;
    case 0x03:
        set16(X86_DX, rw(BDA_CURSOR + page * 2));
        set16(X86_CX, rw(BDA_SHAPE));
        return;
    case 0x05:
        wb(BDA_PAGE, (uint8_t)(AL & 7));
        ww(BDA_PAGEOFF, (uint16_t)(rw(BDA_PAGESZ) * (AL & 7)));
        g_vga->crtc[0x0C] = (uint8_t)((rw(BDA_PAGEOFF) / 2) >> 8);
        g_vga->crtc[0x0D] = (uint8_t)(rw(BDA_PAGEOFF) / 2);
        sync_cursor();
        return;
    case 0x06: case 0x07:
        go_full();
        if (!vga_text(g_vga)) { gscroll(AH == 0x06, AL, (uint8_t)BH, CH, CL, DH, DL); return; }
        scroll(AH == 0x06, AL, BH, CH, CL, DH, DL);
        return;
    case 0x08: {
        uint16_t pos = rw(BDA_CURSOR + page * 2);
        uint32_t a = text_base(page) + (uint32_t)((pos >> 8) * cols() + (pos & 0xFF)) * 2;
        set16(X86_AX, (uint32_t)g_m[a + 1] << 8 | g_m[a]);
        return;
    }
    case 0x09: case 0x0A: {
        uint16_t pos = rw(BDA_CURSOR + page * 2);
        uint32_t a = text_base(page) + (uint32_t)((pos >> 8) * cols() + (pos & 0xFF)) * 2;
        go_full();
        if (!vga_text(g_vga)) {                 /* BL is the colour in both */
            for (i = 0; i < (int)CX && (pos & 0xFF) + i < cols(); i++)
                gtext((pos & 0xFF) + i, pos >> 8, (uint8_t)AL, (uint8_t)BL);
            return;
        }
        for (i = 0; i < (int)CX && a < 0xC0000; i++, a += 2) {
            wb(a, (uint8_t)AL);
            if (AH == 0x09) wb(a + 1, (uint8_t)BL);
        }
        return;
    }
    case 0x0B:
        if (BH == 0) g_vga->attr[0x1F] = (uint8_t)((g_vga->attr[0x1F] & 0xE0) | (BL & 0x1F));
        else g_vga->attr[0x1F] = (uint8_t)((g_vga->attr[0x1F] & 0xDF) | (BL & 1) << 5);
        if (BH == 0 && !vga_cga(g_vga)) g_vga->attr[0x11] = (uint8_t)BL;
        return;
    case 0x0C: put_pixel(CX, DX, (uint8_t)AL); return;
    case 0x0D: setlo(X86_AX, 0); return;
    case 0x0E:
        if (!g_full) { char ch = (char)AL; if (g_out) g_out(g_out_ctx, &ch, 1); return; }
        tty((uint8_t)AL, rb(BDA_PAGE), (uint8_t)BL);
        return;
    case 0x0F:
        setlo(X86_AX, g_vga->mode ? (uint32_t)g_vga->mode : 3);
        sethi(X86_AX, (uint32_t)cols());
        sethi(X86_BX, rb(BDA_PAGE));
        return;
    case 0x10: {
        uint32_t es = g_cpu.base[X86_ES] + ODX;
        switch (AL) {
        case 0x00: g_vga->attr[BL & 0x1F] = (uint8_t)BH; return;
        case 0x01: g_vga->attr[0x11] = (uint8_t)BH; return;
        case 0x02:
            for (i = 0; i < 16; i++) g_vga->attr[i] = rb(es + (uint32_t)i);
            g_vga->attr[0x11] = rb(es + 16);
            return;
        case 0x03:
            if (BL) g_vga->attr[0x10] |= 0x08; else g_vga->attr[0x10] &= ~0x08;
            return;
        case 0x07: sethi(X86_BX, g_vga->attr[BL & 0x1F]); return;
        case 0x08: sethi(X86_BX, g_vga->attr[0x11]); return;
        case 0x09:                              /* 02h read back; Monster Bash */
            for (i = 0; i < 16; i++) x86_wr8(&g_cpu, es + (uint32_t)i, g_vga->attr[i]);
            x86_wr8(&g_cpu, es + 16, g_vga->attr[0x11]);
            return;
        case 0x10:
            g_vga->dac[BL][0] = (uint8_t)(DH & 63);
            g_vga->dac[BL][1] = (uint8_t)(CH & 63);
            g_vga->dac[BL][2] = (uint8_t)(CL & 63);
            return;
        case 0x12:
            for (i = 0; i < (int)CX && BX + i < 256; i++) {
                g_vga->dac[BX + i][0] = rb(es + (uint32_t)i * 3) & 63;
                g_vga->dac[BX + i][1] = rb(es + (uint32_t)i * 3 + 1) & 63;
                g_vga->dac[BX + i][2] = rb(es + (uint32_t)i * 3 + 2) & 63;
            }
            return;
        case 0x15:
            sethi(X86_DX, g_vga->dac[BL][0]);
            sethi(X86_CX, g_vga->dac[BL][1]);
            setlo(X86_CX, g_vga->dac[BL][2]);
            return;
        case 0x17:
            for (i = 0; i < (int)CX && BX + i < 256; i++) {
                x86_wr8(&g_cpu, es + (uint32_t)i * 3, g_vga->dac[BX + i][0]);
                x86_wr8(&g_cpu, es + (uint32_t)i * 3 + 1, g_vga->dac[BX + i][1]);
                x86_wr8(&g_cpu, es + (uint32_t)i * 3 + 2, g_vga->dac[BX + i][2]);
            }
            return;
        /*
         * The colour pages: the attribute controller's mode bit 7 says
         * whether the DAC is sixteen pages of sixteen or four of sixtyfour,
         * and its colour select register which page is shown. Blue Force
         * asks 1Ah, which the refusal tally named.
         */
        case 0x13:
            if (BL == 0) {
                if (BH) g_vga->attr[0x10] |= 0x80; else g_vga->attr[0x10] &= ~0x80;
            } else {
                g_vga->attr[0x14] = (g_vga->attr[0x10] & 0x80)
                                    ? (uint8_t)(BH & 0x0F)
                                    : (uint8_t)((BH & 3) << 2);
            }
            return;
        case 0x18: g_vga->pel_mask = (uint8_t)BL; return;
        case 0x19: setlo(X86_BX, g_vga->pel_mask); return;
        case 0x1A:
            setlo(X86_BX, (g_vga->attr[0x10] >> 7) & 1);
            sethi(X86_BX, (g_vga->attr[0x10] & 0x80) ? (g_vga->attr[0x14] & 0x0F)
                                                     : ((g_vga->attr[0x14] >> 2) & 3));
            return;
        }
        refuse(6, "INT 10h AH=10h subfunction", AL, 0);
        return;
    }
    case 0x11:
        if (AL == 0x30) {                       /* font information */
            set16(X86_CX, rw(0x485) ? rw(0x485) : 16);
            setlo(X86_DX, rb(BDA_ROWS));
            x86_set_seg(&g_cpu, X86_ES, BIOS_SEG);
            set16(X86_BP, 0xA000);
        }
        return;
    case 0x12:
        if (BL == 0x10) {                       /* EGA information: colour, 256K */
            set16(X86_BX, 0x0003);
            set16(X86_CX, 0x0009);
        } else if (BL == 0x30 || BL == 0x31 || BL == 0x32 || BL == 0x33 || BL == 0x34
                   || BL == 0x36) {
            setlo(X86_AX, 0x12);
        }
        return;
    case 0x13: {
        uint32_t s = g_cpu.base[X86_ES] + (g_off32 ? g_cpu.r[X86_BP] : (g_cpu.r[X86_BP] & 0xFFFF));
        int attr = BL, k;
        if (!g_full) {
            for (k = 0; k < (int)CX; k++) {
                char ch = (char)rb(s + (uint32_t)(k * ((AL & 2) ? 2 : 1)));
                if (g_out) g_out(g_out_ctx, &ch, 1);
            }
            return;
        }
        set_cursor(page, DH, DL);
        for (k = 0; k < (int)CX; k++) {
            uint8_t ch = rb(s++);
            uint16_t pos;
            if (AL & 2) attr = rb(s++);
            pos = rw(BDA_CURSOR + page * 2);
            if (ch >= 0x20 && vga_text(g_vga)) {
                uint32_t a = text_base(page) + (uint32_t)((pos >> 8) * cols() + (pos & 0xFF)) * 2;
                wb(a, ch);
                wb(a + 1, (uint8_t)attr);
                ch = 0;
            } else if (ch >= 0x20) {
                gtext(pos & 0xFF, pos >> 8, ch, (uint8_t)attr);
                ch = 0;
            }
            if (ch) tty(ch, page, (uint8_t)attr);
            else {
                int c = (pos & 0xFF) + 1, r = pos >> 8;
                if (c >= cols()) { c = 0; r++; }
                set_cursor(page, r < rows() ? r : rows() - 1, c);
            }
        }
        if (!(AL & 1)) set_cursor(page, DH, DL);
        return;
    }
    case 0x1A:
        if (AL == 0) { setlo(X86_AX, 0x1A); set16(X86_BX, 0x0008); }
        return;
    case 0x4F: vbe(); return;
    case 0x1B: case 0xFE: case 0xEF: case 0xFA: case 0x6F: case 0xCC:
        return;                                 /* not here: AX is unchanged */
    }
    refuse(7, "INT 10h not answered", AX, BX);
}

/* ------------------------------------------------------------------ */
/* INT 21h                                                            */
/* ------------------------------------------------------------------ */

static char  g_find_dir[VFS_MAX_PATH], g_find_pat[16];
static uint8_t g_find_attr;
static int   g_find_next;
static int   g_line_len;                        /* AH=0Ah in progress */
/*
 * **AN EXTENDED KEY IS TWO CHARACTERS TO DOS**: 01h, 06h, 07h and 08h
 * answer nought for an arrow or a function key and the scan code on the
 * NEXT call. Returning the nought and dropping the key lost every arrow
 * a program read through DOS - DOOM's SETUP.EXE, whose menu did not move.
 * -1 is nothing held.
 */
static int   g_dos_scan = -1;

/* The next character DOS hands over, or -1 if none is waiting. */
static int dos_char(int take)
{
    uint16_t code;
    uint8_t  ch;

    if (g_dos_scan >= 0) {
        ch = (uint8_t)g_dos_scan;
        if (take) g_dos_scan = -1;
        return ch;
    }
    if (!kb_peek(&code)) return -1;
    if (!take) return 0;
    kb_pop();
    ch = (uint8_t)code;
    if (ch == 0 || ch == 0xE0) { g_dos_scan = code >> 8; ch = 0; }
    return ch;
}

static void child_exit(int code, uint16_t keep);
static int g_nest;

static void terminate(int code)
{
    if (g_nest) { child_exit(code, 0); return; }
    g_retcode = (uint8_t)code;
    g_exit = code;
    g_cpu.stop = 1;
}

static void find(int first)
{
    struct vfs_dirent e;
    uint32_t dta = g_dta;
    int k;

    if (first) {
        char full[VFS_MAX_PATH];
        int sl = -1;
        if (!dos_path(g_cpu.base[X86_DS] + ODX, full, sizeof(full))) { fail(3); return; }
        for (k = 0; full[k]; k++) if (full[k] == '\\') sl = k;
        if (sl < 0) { fail(3); return; }
        scpy(g_find_pat, full + sl + 1, sizeof(g_find_pat));
        full[sl > 2 ? sl : 3] = 0;
        scpy(g_find_dir, full, sizeof(g_find_dir));
        g_find_attr = (uint8_t)CX;
        g_find_next = 0;
    }
    for (;;) {
        if (vfs_readdir(g_find_dir, g_find_next++, &e) != 0) { fail(first ? 2 : 18); return; }
        if ((e.attr & 0x16) & ~g_find_attr) continue;
        if (e.attr & 0x08) continue;
        if (vfs_match_dos(g_find_pat, e.name)) break;
    }
    {
        uint16_t dd = 0, tt = 0;
        if (e.mtime) rtc_fat_pack(e.mtime, &dd, &tt);
        wb(dta + 21, e.attr);
        ww(dta + 22, tt);
        ww(dta + 24, dd);
        ww(dta + 26, (uint16_t)vfs_size32(e.size));
        ww(dta + 28, (uint16_t)(vfs_size32(e.size) >> 16));
        for (k = 0; k < 12 && e.name[k]; k++) wb(dta + 30 + (uint32_t)k, (uint8_t)e.name[k]);
        wb(dta + 30 + (uint32_t)k, 0);
    }
    ok();
}

static void open_file(int create, int mode)
{
    char path[VFS_MAX_PATH];
    struct vfs_file *f;
    int n, h, dev;

    if (!dos_path(g_cpu.base[X86_DS] + ODX, path, sizeof(path))) { fail(3); return; }
    dev = device_of(path);
    if (dev) {
        h = new_handle(0, dev);
        if (h < 0) { fail(4); return; }
        set16(X86_AX, (uint32_t)h);
        ok();
        return;
    }
    if (create) n = vfs_create(path, &f);
    else if ((mode & 3) == 0) n = vfs_open(path, &f);
    else n = vfs_open_rw(path, &f);
    if (n != 0) {
        kprintf("dosrm: %s %s refused\n", create ? "create" : "open", path);
        fail(create ? 5 : 2);
        return;
    }
    h = new_handle(f, 0);
    if (h < 0) { fail(4); return; }
    kprintf("dosrm: %s %s as %d\n", create ? "created" : "opened", path, h);
    set16(X86_AX, (uint32_t)h);
    ok();
}

/*
 * **EXEC OF AN EXTENDER'S PROGRAM, NESTED.** Measured before it was
 * written, by a static scan of the games set: the programs that call
 * INT 21h 4Bh are DOOM's launchers - SETUP, DM, IPXSETUP, SERSETUP and
 * DWANGO - and every one of them starts DOOM.EXE, a DOS/4GW program, and
 * not one starts a real-mode one. So this is the extender run INSIDE the
 * interpreter's INT 21h, on the same thread: the parent is simply not
 * stepped while the child runs, and picks up at the instruction after
 * its INT 21h with the child's exit code for 4Dh.
 *
 * What the two share is handed over and back. The AdLib and the Sound
 * Blaster are one chip and one card, which the child starts for itself
 * and stops on the way out, so they are stopped here and started again
 * after; the mouse is reset by the child's start; and the screen is the
 * child's while it runs, so the parent repaints it whole when it gets it
 * back. A real-mode child is refused by name, there being nothing that
 * needs one.
 */
static void tail_of(uint32_t tail, char *args)
{
    int n, len = rb(tail);

    for (n = 0; n < len && n < 126; n++) {
        char ch = (char)rb(tail + 1 + (uint32_t)n);
        if (ch == '\r') break;
        args[n] = ch;
    }
    args[n] = 0;
}

/*
 * **AND THE CHILD RUNS ON THIS MACHINE (18.18)**, the way DOS/4GW ran on
 * DOS. One Must Fall 2097's launcher keeps its music driver resident
 * - INT 60h and the timer hooked - and starts the game with the address
 * of its interface on the command line; a child given a region of its
 * own found nothing there and said "Music load error". So a child is
 * lent this machine's memory as its address space: conventional memory
 * is its first megabyte, extended memory the largest free stretch, and
 * its PSP and environment a block of DOS's. Real-mode code it asks for -
 * DPMI 0300h to 0302h, and an interrupt it leaves to a driver of ours -
 * runs here, on this interpreter, between the child's instructions.
 */
static int g_rm_done;
static uint16_t g_host_owner, g_host_seg;

static uint16_t hx_alloc(uint16_t paras, uint16_t *largest)
{
    return mcb_alloc(paras, g_host_owner, largest);
}

static int hx_free(uint16_t seg)
{
    if (!mcb_valid(seg)) return 9;
    ww(((uint32_t)(seg - 1) << 4) + 1, 0);
    mcb_merge();
    return 0;
}

/* A vector a program put in: not our BIOS's, not DOS's, not nought. */
static int hx_hooked(uint8_t v)
{
    uint16_t off = rw((uint32_t)v * 4), seg = rw((uint32_t)v * 4 + 2);
    return seg != BIOS_SEG && seg != DOS_SEG && (seg | off) != 0;
}

static int no_ack(void *ctx) { (void)ctx; return -1; }

static uint32_t rd32(const uint8_t *b) { return (uint32_t)b[0] | (uint32_t)b[1] << 8
                                             | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24; }
static uint16_t rd16(const uint8_t *b) { return (uint16_t)(b[0] | b[1] << 8); }

static void hx_rm(int kind, uint8_t vec, uint8_t *b)
{
    static uint32_t calls;
    struct x86 save = g_cpu;
    uint16_t cs, ip, ss, sp, fl;
    uint64_t n = 0;
    int k;

    g_cpu.pm = 0;
    for (k = 0; k < 6; k++) g_cpu.big[k] = 0;
    g_cpu.ipmask = g_cpu.spmask = 0xFFFF;
    g_cpu.r[X86_DI] = rd32(b + 0);  g_cpu.r[X86_SI] = rd32(b + 4);
    g_cpu.r[X86_BP] = rd32(b + 8);  g_cpu.r[X86_BX] = rd32(b + 16);
    g_cpu.r[X86_DX] = rd32(b + 20); g_cpu.r[X86_CX] = rd32(b + 24);
    g_cpu.r[X86_AX] = rd32(b + 28);
    fl = rd16(b + 32);
    x86_set_seg(&g_cpu, X86_ES, rd16(b + 34));
    x86_set_seg(&g_cpu, X86_DS, rd16(b + 36));
    x86_set_seg(&g_cpu, X86_FS, rd16(b + 38));
    x86_set_seg(&g_cpu, X86_GS, rd16(b + 40));
    ss = rd16(b + 48); sp = rd16(b + 46);
    if (!ss && !sp) { ss = (uint16_t)(g_host_seg + 0x110); sp = 0x500; }
    x86_set_seg(&g_cpu, X86_SS, ss);
    g_cpu.r[X86_SP] = sp;
    if (kind == 0) {
        ip = rw((uint32_t)vec * 4);
        cs = rw((uint32_t)vec * 4 + 2);
    } else {
        ip = rd16(b + 42);
        cs = rd16(b + 44);
    }
    if (kind != 1) x86_push16(&g_cpu, fl);
    x86_push16(&g_cpu, BIOS_SEG);
    x86_push16(&g_cpu, RM_RET_OFF);
    g_cpu.fl = (kind == 1 ? fl : fl & ~0x0300u) | 0x0002u;
    x86_set_seg(&g_cpu, X86_CS, cs);
    g_cpu.ip = ip;
    g_cpu.intr = 0;
    g_cpu.ack = no_ack;
    g_cpu.halted = 0;
    g_cpu.stop = 0;
    g_rm_done = 0;
    while (!g_rm_done && n < 50000000ull) {
        n += x86_run(&g_cpu, 4096);
        if (g_cpu.halted || (g_cpu.stop && !g_rm_done)) break;
    }
    if (!g_rm_done)
        kprintf("dosrm: a native child's real-mode call to %04x:%04x did not return "
                "(%s)\n", (uint32_t)cs, (uint32_t)ip,
                g_cpu.halted ? "halted" : g_cpu.stop ? "stopped" : "50 million instructions");
    if (!calls++)
        kprintf("dosrm: a native child's first real-mode %s, %04x:%04x\n",
                kind == 0 ? "interrupt" : "far call", (uint32_t)cs, (uint32_t)ip);
    for (k = 0; k < 4; k++) {
        b[0 + k]  = (uint8_t)(g_cpu.r[X86_DI] >> (8 * k));
        b[4 + k]  = (uint8_t)(g_cpu.r[X86_SI] >> (8 * k));
        b[8 + k]  = (uint8_t)(g_cpu.r[X86_BP] >> (8 * k));
        b[16 + k] = (uint8_t)(g_cpu.r[X86_BX] >> (8 * k));
        b[20 + k] = (uint8_t)(g_cpu.r[X86_DX] >> (8 * k));
        b[24 + k] = (uint8_t)(g_cpu.r[X86_CX] >> (8 * k));
        b[28 + k] = (uint8_t)(g_cpu.r[X86_AX] >> (8 * k));
    }
    b[32] = (uint8_t)g_cpu.fl; b[33] = (uint8_t)(g_cpu.fl >> 8);
    b[34] = (uint8_t)g_cpu.sr[X86_ES]; b[35] = (uint8_t)(g_cpu.sr[X86_ES] >> 8);
    b[36] = (uint8_t)g_cpu.sr[X86_DS]; b[37] = (uint8_t)(g_cpu.sr[X86_DS] >> 8);
    b[38] = (uint8_t)g_cpu.sr[X86_FS]; b[39] = (uint8_t)(g_cpu.sr[X86_FS] >> 8);
    b[40] = (uint8_t)g_cpu.sr[X86_GS]; b[41] = (uint8_t)(g_cpu.sr[X86_GS] >> 8);
    g_cpu = save;
}

/* The child's exit code, -2 for a real-mode file, or -1. */
static int exec_child(const char *path, const char *args, int *err)
{
    struct dpmi_host h;
    uint16_t largest = 0;
    int n, code, lent = 0;

    for (n = 0; args[n] == ' '; n++) ;
    kprintf("dosrm: EXEC %s%s%s\n", path, args[n] ? " " : "", args + n);

    h.mem = g_m;
    h.memsz = g_memsz;
    h.pit_div = (uint16_t)g_pit_reload[0];
    h.dos_alloc = hx_alloc;
    h.dos_free = hx_free;
    h.rm = hx_rm;
    h.hooked = hx_hooked;
    g_host_seg = mcb_alloc(0x160, 8, &largest);
    if (g_host_seg) {
        g_host_owner = (uint16_t)(g_host_seg + 0x100);
        ww(((uint32_t)(g_host_seg - 1) << 4) + 1, g_host_owner);
        h.seg = g_host_seg;
        for (code = 0; code < 0x1600; code++) wb(((uint32_t)g_host_seg << 4) + (uint32_t)code, 0);
        lent = dpmih_ext_lend(&h.ext_at, &h.ext_size);
    }

    if (!lent)
        kprintf("dosrm: %s, so the child runs on a region of its own\n",
                g_host_seg ? "no extended memory to lend" : "no conventional memory for the child");

    adlib_stop();
    sb_stop();
    mpu_stop();
    lpt_stop();
    g_nested = 1;
    code = dpmi_run_on(path, args + n, g_cwd, g_out, g_out_ctx, lent ? &h : 0);
    g_nested = 0;
    if (lent) dpmih_ext_return(lent);
    if (g_host_seg) {
        /* what the child had of DOS's memory goes with it */
        uint16_t sg = ENV_MCB;
        int k;
        for (k = 0; k < 2048; k++) {
            uint32_t a = (uint32_t)sg << 4;
            char kd = (char)rb(a);
            if (kd != 'M' && kd != 'Z') break;
            if (rw(a + 1) == g_host_owner) ww(a + 1, 0);
            if (kd == 'Z') break;
            sg = (uint16_t)(sg + rw(a + 3) + 1);
        }
        mcb_merge();
        g_host_seg = 0;
    }

    adlib_start(vnow());
    sb_start(vnow(), sb_mem);
    mpu_start(vnow());
    lpt_start(vnow());
    g_sb_seen = 0;
    dosmouse_start();
    g_last_w = g_last_h = 0;                /* the screen is the parent's again */
    reanchor();

    if (code == -2) {
        *err = 8;
    } else if (code < 0) {
        *err = 2;
    } else {
        g_retcode = (uint8_t)code;
        *err = 0;
    }
    return code;
}

/*
 * **AL=3 IS AN OVERLAY, AND SETUP USES IT TO CHAIN.** Its "launch DOOM"
 * copies a stub to the top of memory and asks for DOOM.EXE to be loaded
 * at segment 0111h with a relocation factor of 0111h - its OWN image -
 * so that SETUP is gone and DOOM is in its place, rather than SETUP
 * waiting underneath. Measured off the call: ES:BX names 0111 0111 and
 * the stub runs at 9FE9h.
 *
 * A real-mode file is loaded as DOS would: the load module at the
 * segment with every relocation plus the factor, a .COM copied whole. An
 * extender's program cannot be overlaid on an interpreter, and what the
 * caller is doing is becoming it - so it runs here and the caller ends
 * with its exit code, which is where the chain would have come to.
 */
static void overlay(const char *path, uint32_t pb, int *err)
{
    uint16_t seg = rw(pb), fac = rw(pb + 2);
    struct vfs_dirent e;
    struct vfs_file *f;
    uint8_t *file;
    uint32_t len, i, hdr = 0, size;

    if (vfs_stat(path, &e) != 0 || vfs_open(path, &f) != 0) { *err = 2; return; }
    len = e.size;
    file = kalloc(len ? len : 1);
    if (!file) { vfs_close(f); *err = 8; return; }
    if (vfs_read(f, file, len) != (int)len) { vfs_close(f); kfree(file); *err = 5; return; }
    vfs_close(f);

    size = len;
    if (len >= 28 && ((file[0] == 'M' && file[1] == 'Z') || (file[0] == 'Z' && file[1] == 'M'))) {
        uint32_t pages = (uint32_t)file[4] | (uint32_t)file[5] << 8;
        uint32_t last = (uint32_t)file[2] | (uint32_t)file[3] << 8;
        hdr = ((uint32_t)file[8] | (uint32_t)file[9] << 8) * 16;
        size = pages * 512 - (last ? 512 - last : 0);
        if (size > len) size = len;
        if (size < hdr) { kfree(file); *err = 11; return; }
        size -= hdr;
    }
    if (((uint32_t)seg << 4) + size > ((uint32_t)MEM_TOP << 4)) { kfree(file); *err = 8; return; }
    for (i = 0; i < size; i++) wb(((uint32_t)seg << 4) + i, file[hdr + i]);
    if (hdr) {
        uint32_t nrel = (uint32_t)file[6] | (uint32_t)file[7] << 8;
        uint32_t relo = (uint32_t)file[0x18] | (uint32_t)file[0x19] << 8;
        for (i = 0; i < nrel; i++) {
            uint32_t r = relo + i * 4, at;
            if (r + 4 > len) break;
            at = ((uint32_t)seg << 4)
               + (((uint32_t)file[r + 2] | (uint32_t)file[r + 3] << 8) << 4)
               + ((uint32_t)file[r] | (uint32_t)file[r + 1] << 8);
            ww(at, (uint16_t)(rw(at) + fac));
        }
    }
    kfree(file);
    kprintf("dosrm: %s overlaid at %04x, %u bytes, relocated by %04x\n",
            path, (uint32_t)seg, size, (uint32_t)fac);
    *err = 0;
}

/*
 * **A REAL-MODE CHILD RUNS IN THIS MACHINE, AS UNDER DOS.** Jazz
 * Jackrabbit's JAZZ.EXE is a three-kilobyte stub whose whole job is to
 * EXEC its extender, RTM, and wait for it. The child gets its own
 * environment and PSP out of the arena chain, its image goes where DOS
 * would put it, and the parent waits in its INT 21h with everything it
 * had saved here - its registers, its PSP, its DTA and which files it had
 * open. When the child ends, its memory and its files go and the parent
 * takes up where it was, with CF clear and the child's code for 4Dh.
 */
static void make_psp(uint16_t psp, uint16_t env, const char *args, uint16_t top);
static int image(const uint8_t *file, uint32_t len, const char *path,
                 uint16_t psp, uint16_t block);

#define NEST 4
static struct parent {
    uint32_t r[8];
    uint16_t sr[6];
    uint32_t ip, fl;
    uint16_t psp;
    uint32_t dta;
    uint8_t  open[MAX_FILES];
} g_par[NEST];

/* The child's environment: the one the parameter block names, or the
   parent's, and then the program's own path, as DOS put it after them. */
static uint16_t child_env(uint32_t pb, const char *path)
{
    uint16_t src = rw(pb), env;
    uint32_t a, n = 0, plen = (uint32_t)slen(path), i;

    if (!src) src = rw(((uint32_t)g_psp << 4) + 0x2C);
    a = (uint32_t)src << 4;
    if (src)
        while (n < 0x8000 && (rb(a + n) || rb(a + n + 1))) n++;
    if (src) n += 2; else n = 1;
    env = mcb_alloc((uint16_t)((n + 2 + plen + 1 + 15) / 16), g_psp, 0);
    if (!env) return 0;
    for (i = 0; i < n; i++) wb(((uint32_t)env << 4) + i, src ? rb(a + i) : 0);
    ww(((uint32_t)env << 4) + n, 1);
    for (i = 0; i <= plen; i++) wb(((uint32_t)env << 4) + n + 2 + i, (uint8_t)path[i]);
    return env;
}

static int exec_rm(const char *path, const char *args, uint32_t pb, int *err)
{
    struct vfs_dirent e;
    struct vfs_file *f;
    struct parent *p;
    uint8_t *file;
    uint32_t len;
    uint16_t env, psp, largest = 0, block;
    int i;

    if (g_nest >= NEST) { *err = 8; return -1; }
    if (vfs_stat(path, &e) != 0 || vfs_open(path, &f) != 0) { *err = 2; return -1; }
    len = e.size;
    file = kalloc(len ? len : 1);
    if (!file) { vfs_close(f); *err = 8; return -1; }
    if (vfs_read(f, file, len) != (int)len) { vfs_close(f); kfree(file); *err = 5; return -1; }
    vfs_close(f);

    env = child_env(pb, path);
    if (!env) { kfree(file); *err = 8; return -1; }
    mcb_alloc(0xFFFF, 1, &largest);
    psp = largest ? mcb_alloc(largest, 1, 0) : 0;
    if (!psp) {
        ww(((uint32_t)(env - 1) << 4) + 1, 0);
        mcb_merge();
        kfree(file);
        *err = 8;
        return -1;
    }
    block = largest;

    p = &g_par[g_nest];
    for (i = 0; i < 8; i++) p->r[i] = g_cpu.r[i];
    for (i = 0; i < 6; i++) p->sr[i] = g_cpu.sr[i];
    p->ip = g_cpu.ip;
    p->fl = g_cpu.fl;
    p->psp = g_psp;
    p->dta = g_dta;
    for (i = 0; i < MAX_FILES; i++) p->open[i] = g_fh[i] || g_dev[i];

    ww(((uint32_t)(env - 1) << 4) + 1, psp);
    ww(((uint32_t)(psp - 1) << 4) + 1, psp);
    make_psp(psp, env, args, (uint16_t)(psp + block));
    ww(((uint32_t)psp << 4) + 0x16, p->psp);
    for (i = 0; i < 16; i++) {              /* the two FCBs it was handed */
        uint32_t f1 = ((uint32_t)rw(pb + 8) << 4) + rw(pb + 6);
        uint32_t f2 = ((uint32_t)rw(pb + 12) << 4) + rw(pb + 10);
        wb(((uint32_t)psp << 4) + 0x5C + (uint32_t)i, rb(f1 + (uint32_t)i));
        wb(((uint32_t)psp << 4) + 0x6C + (uint32_t)i, rb(f2 + (uint32_t)i));
    }
    g_psp = psp;
    g_dta = ((uint32_t)psp << 4) + 0x80;
    g_nest++;
    if (image(file, len, path, psp, block) != 0) {
        kfree(file);
        child_exit(0xFF, 0);                /* which goes back to the parent */
        *err = 11;
        return -1;
    }
    kfree(file);
    kprintf("dosrm: %s runs as a child at %04x, %u KB for it\n", path,
            (uint32_t)psp, (uint32_t)block / 64);
    return 0;
}

static void child_exit(int code, uint16_t keep)
{
    struct parent *p = &g_par[g_nest - 1];
    uint16_t s = ENV_MCB, child = g_psp;
    int i, n;

    if (dpmih_active() && !keep) dpmih_client_end();   /* a resident one keeps it */
    for (n = 0; n < 2048; n++) {            /* its memory goes, or most of it */
        uint32_t a = (uint32_t)s << 4;
        char k = (char)rb(a);
        if (k != 'M' && k != 'Z') break;
        /* staying resident keeps everything it has and shrinks only its
           own block, as DOS did - RTM's DPMI host data among it */
        if (rw(a + 1) == child) {
            if (!keep) {
                ww(a + 1, 0);
            } else if (s + 1 == child) {
                uint16_t largest;
                mcb_resize(child, keep, &largest);
                break;
            }
        }
        if (k == 'Z') break;
        s = (uint16_t)(s + rw(a + 3) + 1);
    }
    mcb_merge();
    for (i = 5; i < MAX_FILES && !keep; i++)    /* and the files it opened */
        if (!p->open[i] && g_fh[i]) { vfs_close(g_fh[i]); g_fh[i] = 0; g_dev[i] = 0; }

    g_nest--;
    for (i = 0; i < 8; i++) g_cpu.r[i] = p->r[i];
    for (i = 0; i < 6; i++) x86_set_seg(&g_cpu, i, p->sr[i]);
    g_cpu.ip = p->ip;
    g_cpu.fl = p->fl;
    g_cpu.halted = 0;
    g_psp = p->psp;
    g_dta = p->dta;
    g_retcode = (uint8_t)code;
    g_rettype = (uint8_t)(code >> 8);
    kprintf("dosrm: the child exited with %u%s; back to the parent\n",
            (uint32_t)(code & 0xFF), keep ? ", staying resident" : "");
    ok();
}

/*
 * **INT 21h 29h, A FILE NAME INTO AN FCB**, which a launcher uses to fill
 * the two FCBs an EXEC hands its child - One Must Fall 2097's OMF.EXE
 * does, before it runs SETUP. DS:SI the text, ES:DI the FCB; AL's bits say
 * to skip leading separators and to keep the drive, the name or the
 * extension when the text has none. AL comes back 1 when there was a
 * wildcard, FFh for a drive that is not there, and SI past the name.
 */
static int fcb_term(int ch)
{
    return ch <= ' ' || ch == ':' || ch == '.' || ch == ';' || ch == ','
        || ch == '=' || ch == '+' || ch == '<' || ch == '>' || ch == '|'
        || ch == '/' || ch == '"' || ch == '[' || ch == ']';
}

static int fcb_field(uint32_t *src, uint32_t dst, int width, int keep)
{
    int n = 0, wild = 0, ch = rb(*src);

    if (fcb_term(ch) && keep) return 0;
    while (!fcb_term(ch = rb(*src))) {
        if (n < width) {
            if (ch == '*') {
                while (n < width) wb(dst + (uint32_t)n++, '?');
                wild = 1;
            } else {
                if (ch == '?') wild = 1;
                if (ch >= 'a' && ch <= 'z') ch -= 32;
                wb(dst + (uint32_t)n++, (uint8_t)ch);
            }
        }
        (*src)++;
    }
    while (n < width) wb(dst + (uint32_t)n++, ' ');
    return wild;
}

static void parse_fcb(void)
{
    uint32_t base = g_cpu.base[X86_DS], src = base + OSI;
    uint32_t fcb = g_cpu.base[X86_ES] + ODI;
    int flags = AL, wild = 0, ch;

    setlo(X86_AX, 0);
    if (flags & 1) {
        while (rb(src) == ' ' || rb(src) == '\t') src++;
        ch = rb(src);
        if (ch == ':' || ch == '.' || ch == ';' || ch == ',' || ch == '='
            || ch == '+')
            src++;
    }
    while (rb(src) == ' ' || rb(src) == '\t') src++;
    ch = rb(src);
    if (ch >= 'a' && ch <= 'z') ch -= 32;
    if (ch >= 'A' && ch <= 'Z' && rb(src + 1) == ':') {
        if (!vfs_by_letter((char)ch)) setlo(X86_AX, 0xFF);
        wb(fcb, (uint8_t)(ch - 'A' + 1));
        src += 2;
    } else if (!(flags & 2)) {
        wb(fcb, 0);
    }
    wild |= fcb_field(&src, fcb + 1, 8, flags & 4);
    if (rb(src) == '.') {
        src++;
        wild |= fcb_field(&src, fcb + 9, 3, 0);
    } else if (!(flags & 8)) {
        int i;
        for (i = 0; i < 3; i++) wb(fcb + 9 + (uint32_t)i, ' ');
    }
    if (AL != 0xFF && wild) setlo(X86_AX, 1);
    if (g_off32) g_cpu.r[X86_SI] = src - base;
    else set16(X86_SI, (src - base) & 0xFFFF);
}

static void int21(void)
{
    char path[VFS_MAX_PATH], path2[VFS_MAX_PATH];
    uint32_t ds_dx = g_cpu.base[X86_DS] + ODX;
    struct vfs_file *f;
    uint16_t code;
    int n, h;

    switch (AH) {
    case 0x00: terminate(0); return;
    case 0x01: case 0x07: case 0x08:
        if ((n = dos_char(1)) < 0) { wait_here(); return; }
        setlo(X86_AX, (uint32_t)n);
        if (AH == 0x01 && n) { char ch = (char)n; out(&ch, 1); }
        return;
    case 0x02: { char ch = (char)DL; out(&ch, 1); return; }
    case 0x06:
        if (DL != 0xFF) { char ch = (char)DL; out(&ch, 1); return; }
        if ((n = dos_char(1)) >= 0) { setlo(X86_AX, (uint32_t)n); sflag(X86_ZF, 0); }
        else { setlo(X86_AX, 0); sflag(X86_ZF, 1); }
        return;
    case 0x09: {
        uint32_t a = ds_dx;
        for (n = 0; n < 4096 && rb(a + (uint32_t)n) != '$'; n++) {
            char ch = (char)rb(a + (uint32_t)n);
            out(&ch, 1);
        }
        return;
    }
    case 0x0A: {
        /* Buffered input, a key at a time across re-entries. */
        uint32_t b = ds_dx;
        uint8_t max = rb(b);
        if (!kb_peek(&code)) { wait_here(); return; }
        kb_pop();
        if ((code & 0xFF) == 13) {
            wb(b + 1, (uint8_t)g_line_len);
            wb(b + 2 + (uint32_t)g_line_len, 13);
            out("\r\n", 2);
            g_line_len = 0;
            return;
        }
        if ((code & 0xFF) == 8) {
            if (g_line_len) { g_line_len--; out("\b \b", 3); }
        } else if ((code & 0xFF) >= 0x20 && g_line_len + 1 < max) {
            char ch = (char)code;
            wb(b + 2 + (uint32_t)g_line_len++, (uint8_t)ch);
            out(&ch, 1);
        }
        wait_here();
        g_cpu.halted = 0;
        return;
    }
    case 0x0B: setlo(X86_AX, dos_char(0) >= 0 ? 0xFF : 0); return;
    case 0x0C:
        while (kb_peek(&code)) kb_pop();
        g_dos_scan = -1;
        if (AL == 0x01 || AL == 0x06 || AL == 0x07 || AL == 0x08 || AL == 0x0A) {
            sethi(X86_AX, AL);
            int21();
        }
        return;
    case 0x0D: return;
    case 0x0E: setlo(X86_AX, 26); return;
    case 0x19: setlo(X86_AX, (uint32_t)(g_cwd[0] - 'A')); return;
    case 0x1A: g_dta = ds_dx; return;
    case 0x25:
        ww((uint32_t)AL * 4, (uint16_t)DX);
        ww((uint32_t)AL * 4 + 2, g_cpu.sr[X86_DS]);
        kprintf("dosrm: vector 0x%x set to %04x:%04x\n", AL,
                (uint32_t)g_cpu.sr[X86_DS], DX);
        return;
    case 0x29: parse_fcb(); return;
    case 0x2A: case 0x2C: {
        struct rtc_time t;
        int cs = rtc_now_cs(&t);
        if (AH == 0x2A) {
            set16(X86_CX, t.year);
            set16(X86_DX, (uint32_t)(t.month << 8 | t.day));
            setlo(X86_AX, 0);
        } else {
            set16(X86_CX, (uint32_t)(t.hour << 8 | t.minute));
            set16(X86_DX, (uint32_t)(t.second << 8 | cs));
        }
        return;
    }
    case 0x2B: case 0x2D: setlo(X86_AX, 0); return;
    case 0x2E: return;
    case 0x2F:
        x86_set_seg(&g_cpu, X86_ES, (uint16_t)(g_dta >> 4));
        set16(X86_BX, g_dta & 0xF);
        return;
    case 0x30:
        set16(X86_AX, 0x0005);                  /* DOS 5.0 */
        set16(X86_BX, 0);
        set16(X86_CX, 0);
        return;
    case 0x33:
        if (AL == 0x06) { set16(X86_BX, 0x0005); set16(X86_DX, 0); return; }
        if (AL == 0x05) { setlo(X86_DX, 3); return; }
        setlo(X86_DX, 0);
        return;
    case 0x34:
        x86_set_seg(&g_cpu, X86_ES, DOS_SEG);
        set16(X86_BX, 0x0010);                  /* InDOS, always 0 */
        return;
    case 0x35:
        set16(X86_BX, rw((uint32_t)AL * 4));
        x86_set_seg(&g_cpu, X86_ES, rw((uint32_t)AL * 4 + 2));
        return;
    case 0x36:
        set16(X86_AX, 8);                       /* a plausible disk */
        set16(X86_BX, 0x7FFF);
        set16(X86_CX, 512);
        set16(X86_DX, 0xFFFF);
        return;
    case 0x37: setlo(X86_DX, '/'); setlo(X86_AX, 0); return;
    case 0x38:
        for (n = 0; n < 34; n++) x86_wr8(&g_cpu, ds_dx + (uint32_t)n, 0);
        x86_wr8(&g_cpu, ds_dx + 2, '$');
        x86_wr8(&g_cpu, ds_dx + 7, ',');
        x86_wr8(&g_cpu, ds_dx + 9, '.');
        x86_wr8(&g_cpu, ds_dx + 11, '/');
        x86_wr8(&g_cpu, ds_dx + 13, ':');
        set16(X86_BX, 1);
        ok();
        return;
    case 0x39: case 0x3A:
        if (!dos_path(ds_dx, path, sizeof(path))) { fail(3); return; }
        if ((AH == 0x39 ? vfs_mkdir(path) : vfs_unlink(path)) != 0) { fail(5); return; }
        ok();
        return;
    case 0x3B: {
        struct vfs_dirent e;
        if (!dos_path(ds_dx, path, sizeof(path))) { fail(3); return; }
        if (slen(path) > 3 && vfs_stat(path, &e) != 0) { fail(3); return; }
        n = slen(path);
        if (n > 3 && path[n - 1] == '\\') path[n - 1] = 0;
        scpy(g_cwd, path, sizeof(g_cwd));
        ok();
        return;
    }
    case 0x3C: open_file(1, 2); return;
    case 0x3D: open_file(0, AL); return;
    case 0x3E:
        h = BX;
        if (h < MAX_FILES && (g_fh[h] || g_dev[h])) {
            if (g_fh[h]) vfs_close(g_fh[h]);
            g_fh[h] = 0;
            g_dev[h] = 0;
            ok();
        } else if (h <= 4) ok();
        else fail(6);
        return;
    case 0x3F: {
        uint32_t cnt = CX;
        h = BX;
        if (h == 0 || (h < MAX_FILES && g_dev[h])) { set16(X86_AX, 0); ok(); return; }
        if (h >= MAX_FILES || !(f = g_fh[h])) { fail(6); return; }
        n = file_read(f, ds_dx, cnt);
        if (n < 0) { fail(5); return; }
        set16(X86_AX, (uint32_t)n);
        ok();
        return;
    }
    case 0x40: {
        uint32_t cnt = CX, i;
        h = BX;
        if (h == 1 || h == 2 || (h < MAX_FILES && g_dev[h] == 1)) {
            for (i = 0; i < cnt; i++) { char ch = (char)rb(ds_dx + i); out(&ch, 1); }
            set16(X86_AX, cnt);
            ok();
            return;
        }
        if (h <= 4 || (h < MAX_FILES && g_dev[h])) { set16(X86_AX, cnt); ok(); return; }
        if (h >= MAX_FILES || !(f = g_fh[h])) { fail(6); return; }
        if (!cnt) { set16(X86_AX, 0); ok(); return; }   /* truncate: not here */
        n = file_write(f, ds_dx, cnt);
        if (n < 0) { fail(5); return; }
        set16(X86_AX, (uint32_t)n);
        ok();
        return;
    }
    case 0x41:
        if (!dos_path(ds_dx, path, sizeof(path)) || vfs_unlink(path) != 0) { fail(2); return; }
        ok();
        return;
    case 0x42: {
        int32_t off = (int32_t)((uint32_t)CX << 16 | DX);
        h = BX;
        if (h < MAX_FILES && g_dev[h]) { set16(X86_AX, 0); set16(X86_DX, 0); ok(); return; }
        if (h >= MAX_FILES || !(f = g_fh[h])) { fail(6); return; }
        n = vfs_seek(f, off, AL);
        if (n < 0) { fail(25); return; }
        set16(X86_AX, (uint32_t)n);
        set16(X86_DX, (uint32_t)n >> 16);
        ok();
        return;
    }
    case 0x43: {
        struct vfs_dirent e;
        if (!dos_path(ds_dx, path, sizeof(path))) { fail(3); return; }
        if (vfs_stat(path, &e) != 0) { fail(2); return; }
        if (AL == 0) set16(X86_CX, e.attr);
        ok();
        return;
    }
    case 0x44:
        h = BX;
        switch (AL) {
        case 0x00:
            if (h <= 2 || (h < MAX_FILES && g_dev[h] == 1)) set16(X86_DX, 0x80D3);
            else if (h < MAX_FILES && g_dev[h]) set16(X86_DX, 0x8084);
            else set16(X86_DX, (uint32_t)(g_cwd[0] - 'A'));
            ok();
            return;
        case 0x01: ok(); return;
        case 0x06: setlo(X86_AX, 0xFF); ok(); return;
        case 0x07: setlo(X86_AX, 0xFF); ok(); return;
        case 0x08: set16(X86_AX, 1); ok(); return;     /* not removable */
        case 0x09: {                    /* local - or a CD, which MSCDEX
                                           gave as a network drive */
            char d[CD_MAX];
            int n = cd_drives(d), k, drv = BL ? (int)BL - 1 : g_cwd[0] - 'A';
            set16(X86_DX, 0);
            for (k = 0; k < n; k++) if (d[k] - 'A' == drv) set16(X86_DX, 0x1000);
            ok();
            return;
        }
        case 0x0E: setlo(X86_AX, 0); ok(); return;
        }
        refuse(8, "INT 21h AH=44h subfunction", AL, BX);
        fail(1);
        return;
    case 0x45: case 0x46:
        /* Only the standard handles are duplicated: they are devices. */
        h = BX;
        if (h <= 4 || (h < MAX_FILES && g_dev[h])) {
            int dev = h <= 4 ? 1 : g_dev[h];
            if (AH == 0x45) {
                n = new_handle(0, dev);
                if (n < 0) { fail(4); return; }
                set16(X86_AX, (uint32_t)n);
            }
            ok();
            return;
        }
        refuse(9, "INT 21h dup of a file handle", BX, CX);
        fail(4);
        return;
    case 0x47: {
        uint32_t a = g_cpu.base[X86_DS] + OSI;
        const char *d = g_cwd + 3;
        for (n = 0; d[n] && n < 63; n++) x86_wr8(&g_cpu, a + (uint32_t)n, (uint8_t)d[n]);
        x86_wr8(&g_cpu, a + (uint32_t)n, 0);
        set16(X86_AX, 0x0100);
        ok();
        return;
    }
    case 0x48: {
        uint16_t largest = 0, s = mcb_alloc((uint16_t)BX, g_psp, &largest);
        if (!s) { set16(X86_BX, largest); fail(8); return; }
        set16(X86_AX, s);
        ok();
        return;
    }
    case 0x49:
        if (!mcb_valid(g_cpu.sr[X86_ES])) { fail(9); return; }
        ww(((uint32_t)(g_cpu.sr[X86_ES] - 1) << 4) + 1, 0);
        mcb_merge();
        ok();
        return;
    case 0x4A: {
        uint16_t largest = 0;
        n = mcb_resize(g_cpu.sr[X86_ES], (uint16_t)BX, &largest);
        if (n) { if (n == 8) set16(X86_BX, largest); fail((uint16_t)n); return; }
        ok();
        return;
    }
    case 0x4B:
        dos_path(ds_dx, path, sizeof(path));
        if (AL == 0) {
            uint32_t pb = g_cpu.base[X86_ES] + OBX;
            char args[128];
            tail_of(((uint32_t)rw(pb + 4) << 4) + rw(pb + 2), args);
            if (exec_child(path, args, &h) == -2) {
                h = 0;
                if (exec_rm(path, args, pb, &h) == 0) return;   /* the child runs */
            } else if (!h)
                kprintf("dosrm: the child exited with %u; back to the parent\n",
                        (uint32_t)g_retcode);
        } else if (AL == 3) {
            char args[128];
            tail_of(((uint32_t)g_psp << 4) + 0x80, args);
            n = exec_child(path, args, &h);
            if (n == -2) {
                overlay(path, g_cpu.base[X86_ES] + OBX, &h);
            } else if (!h) {
                kprintf("dosrm: %s ran in the caller's place and exited with %d\n",
                        path, n);
                terminate(n);
            }
        } else {
            kprintf("dosrm: EXEC %s with AL=%u refused\n", path, AL);
            h = 1;
        }
        if (h) {
            kprintf("dosrm: EXEC %s failed with error %d\n", path, h);
            fail((uint16_t)h);
        } else {
            ok();
        }
        return;
    case 0x4C: terminate(AL); return;
    case 0x31:                                  /* stay resident */
        if (g_nest) { child_exit(AL | 0x300, (uint16_t)DX); return; }
        terminate(AL);
        return;
    case 0x4D: set16(X86_AX, (uint32_t)g_rettype << 8 | g_retcode); return;
    case 0x4E: find(1); return;
    case 0x4F: find(0); return;
    case 0x50: g_psp = (uint16_t)BX; return;
    case 0x51: case 0x62: set16(X86_BX, g_psp); return;
    case 0x52:
        x86_set_seg(&g_cpu, X86_ES, DOS_SEG);
        set16(X86_BX, 0x0040);
        return;
    case 0x54: setlo(X86_AX, 0); return;
    case 0x56:
        if (!dos_path(ds_dx, path, sizeof(path))
            || !dos_path(g_cpu.base[X86_ES] + ODI, path2, sizeof(path2))
            || vfs_rename(path, path2) != 0) { fail(5); return; }
        ok();
        return;
    case 0x57:
        if (AL == 0) {
            uint16_t dd, tt;
            rtc_fat_stamp(&dd, &tt);
            set16(X86_CX, tt);
            set16(X86_DX, dd);
        }
        ok();
        return;
    case 0x58:
        if (AL == 0) set16(X86_AX, 0);
        ok();
        return;
    case 0x59:
        set16(X86_AX, 0);
        set16(X86_BX, 0x0D05);
        setlo(X86_CX, 0);
        return;
    case 0x5B: {
        struct vfs_dirent e;
        if (dos_path(ds_dx, path, sizeof(path)) && vfs_stat(path, &e) == 0) { fail(80); return; }
        open_file(1, 2);
        return;
    }
    case 0x5C: ok(); return;
    case 0x5D:
        /*
         * 5D06h: DOS's swappable data area, which a DOS extender or a
         * task switcher saves and puts back round a switch. This DOS
         * keeps nothing there that matters, so it is a quiet block of
         * DOS's own memory, its sizes what DOS 5 reported.
         */
        if (AL == 0x06) {
            x86_set_seg(&g_cpu, X86_DS, DOS_SEG);
            set16(X86_SI, SDA_OFF);
            set16(X86_CX, 0x0080);
            set16(X86_DX, 0x0018);
            ok();
            return;
        }
        refuse(6, "INT 21h not answered", AX, 0);
        fail(1);
        return;
    case 0x60: {
        if (!dos_path(g_cpu.base[X86_DS] + OSI, path, sizeof(path))) { fail(3); return; }
        for (n = 0; path[n] && n < 127; n++) x86_wr8(&g_cpu, g_cpu.base[X86_ES] + ODI + (uint32_t)n, (uint8_t)path[n]);
        x86_wr8(&g_cpu, g_cpu.base[X86_ES] + ODI + (uint32_t)n, 0);
        ok();
        return;
    }
    case 0x63: case 0x65: fail(1); return;
    /* The long-name functions are Windows 95's. DOS 6 answers 71h as it
       answers any function it does not have, AL nought and carry set, and
       AX 7100h is how a program - a DJGPP one asks at startup - learns
       there are no long names here. An answer rather than a refusal. */
    case 0x71: fail(0x7100); return;
    case 0x66: set16(X86_BX, 437); set16(X86_DX, 437); ok(); return;
    case 0x67: case 0x68: case 0x6A: ok(); return;
    case 0x6C: {
        /* Extended open: BL mode, DX action, DS:SI name. */
        struct vfs_dirent e;
        int exists, act = DX;
        uint32_t save = g_cpu.r[X86_DX];
        if (!dos_path(g_cpu.base[X86_DS] + OSI, path, sizeof(path))) { fail(3); return; }
        exists = vfs_stat(path, &e) == 0;
        if (g_off32) g_cpu.r[X86_DX] = g_cpu.r[X86_SI]; else set16(X86_DX, SI);
        if (exists && (act & 0x0F) == 1) { open_file(0, BL); set16(X86_CX, 1); }
        else if (exists && (act & 0x0F) == 2) { open_file(1, BL); set16(X86_CX, 3); }
        else if (!exists && (act & 0xF0) == 0x10) { open_file(1, BL); set16(X86_CX, 2); }
        else fail(exists ? 80 : 2);
        g_cpu.r[X86_DX] = save;
        return;
    }
    }
    refuse(10, "INT 21h not answered", AX, BX);
    fail(1);
}

/* ------------------------------------------------------------------ */
/* The rest of the BIOS                                               */
/* ------------------------------------------------------------------ */

static uint64_t g_wait_until;
static int      g_waiting;

static void int15(void)
{
    switch (AH) {
    case 0x4F: sflag(X86_CF, 1); return;        /* the key goes through */
    case 0x86: {
        uint64_t us = (uint64_t)CX << 16 | DX;
        if (!g_waiting) { g_waiting = 1; g_wait_until = vnow() + us; }
        if (vnow() < g_wait_until) { wait_here(); return; }
        g_waiting = 0;
        ok();
        return;
    }
    case 0x88: set16(X86_AX, 0); ok(); return;  /* no extended memory */
    case 0xC0:
        x86_set_seg(&g_cpu, X86_ES, BIOS_SEG);
        set16(X86_BX, 0xE6F5);
        sethi(X86_AX, 0);
        ok();
        return;
    case 0x90: case 0x91: sethi(X86_AX, 0); ok(); return;
    case 0xC2: sethi(X86_AX, 0x86); sflag(X86_CF, 1); return;   /* no PS/2 mouse */
    }
    sethi(X86_AX, 0x86);
    sflag(X86_CF, 1);
}

static void int16(void)
{
    uint16_t code;

    switch (AH) {
    case 0x00: case 0x10:
        if (!kb_peek(&code)) { wait_here(); return; }
        kb_pop();
        if (AH == 0x00 && (code & 0xFF) == 0xE0) code &= 0xFF00;
        set16(X86_AX, code);
        return;
    case 0x01: case 0x11:
        if (!kb_peek(&code)) { sflag(X86_ZF, 1); return; }
        set16(X86_AX, code);
        sflag(X86_ZF, 0);
        return;
    case 0x02: setlo(X86_AX, rb(0x417)); return;
    case 0x12: set16(X86_AX, rb(0x417)); return;
    case 0x03: return;
    case 0x05: kb_store((uint16_t)CX); setlo(X86_AX, 0); return;
    }
    refuse(11, "INT 16h not answered", AX, 0);
}

static void int1a(void)
{
    struct rtc_time t;
    switch (AH) {
    case 0x00:
        set16(X86_CX, rw(0x46E));
        set16(X86_DX, rw(0x46C));
        setlo(X86_AX, rb(0x470));
        wb(0x470, 0);
        return;
    case 0x01: ww(0x46E, (uint16_t)CX); ww(0x46C, (uint16_t)DX); return;
    case 0x02: case 0x04: {
        rtc_now(&t);
#define BCD(x) (uint32_t)(((x) / 10) << 4 | ((x) % 10))
        if (AH == 0x02) {
            sethi(X86_CX, BCD(t.hour)); setlo(X86_CX, BCD(t.minute));
            sethi(X86_DX, BCD(t.second)); setlo(X86_DX, 0);
        } else {
            sethi(X86_CX, BCD(t.year / 100)); setlo(X86_CX, BCD(t.year % 100));
            sethi(X86_DX, BCD(t.month)); setlo(X86_DX, BCD(t.day));
        }
        ok();
        return;
    }
    }
    sflag(X86_CF, 1);
}

/*
 * **A MOUSE EVENT HANDLER, CALLED (18.9)**, on the extender's terms - see
 * dpmi.c's mouse_call. Police Quest 3's interpreter installs one from real
 * mode and moves its pointer from what it is told. Between instructions,
 * with interrupts on and none in service, the registers are kept whole,
 * the handler is far-called with the mouse's, and its RETF lands on
 * F000:0308, `F1 E0`, which puts them all back. One at a time, and let go
 * after half a second.
 */
static struct {
    uint32_t r[8], base[6], ip, fl;
    uint16_t sr[6];
    int      halted;
} g_cb;
static int   g_in_cb;
static DWORD g_cb_ms;
static uint32_t g_cb_calls;

static void mouse_call(void)
{
    struct dosmouse_regs m;
    int i;

    if (g_in_cb && timer_ms() - g_cb_ms > 500) g_in_cb = 0;
    if (g_in_cb || !(g_cpu.fl & X86_IF) || g_isr || g_cpu.pm) return;
    if (!dosmouse_event(&m) || m.pm) return;
    for (i = 0; i < 8; i++) g_cb.r[i] = g_cpu.r[i];
    for (i = 0; i < 6; i++) { g_cb.sr[i] = g_cpu.sr[i]; g_cb.base[i] = g_cpu.base[i]; }
    g_cb.ip = g_cpu.ip;
    g_cb.fl = g_cpu.fl;
    g_cb.halted = g_cpu.halted;
    x86_push16(&g_cpu, BIOS_SEG);
    x86_push16(&g_cpu, 0x0308);
    set16(X86_AX, m.ax); set16(X86_BX, m.bx);
    set16(X86_CX, m.cx); set16(X86_DX, m.dx);
    set16(X86_SI, m.si); set16(X86_DI, m.di);
    x86_set_seg(&g_cpu, X86_CS, m.es);
    g_cpu.ip = m.off;
    g_cpu.halted = 0;
    g_in_cb = 1;
    g_cb_ms = timer_ms();
    if (!g_cb_calls++)
        kprintf("dosrm: the mouse event handler at %04x:%04x first called\n",
                (uint32_t)m.es, m.off);
}

static void mouse_returned(void)
{
    int i;

    if (!g_in_cb) return;
    for (i = 0; i < 8; i++) g_cpu.r[i] = g_cb.r[i];
    for (i = 0; i < 6; i++) { g_cpu.sr[i] = g_cb.sr[i]; g_cpu.base[i] = g_cb.base[i]; }
    g_cpu.ip = g_cb.ip;
    g_cpu.fl = g_cb.fl;
    g_cpu.halted = g_cb.halted;
    g_in_cb = 0;
}

static void int2f(void);

/* INT 33h: dosmouse.c, with 09h's shape read out of ES:DX here. */
static void int33(void)
{
    struct dosmouse_regs m = { (uint16_t)AX, (uint16_t)BX, (uint16_t)CX,
                               (uint16_t)DX, (uint16_t)SI, (uint16_t)DI,
                               (uint16_t)g_cpu.sr[X86_ES], (uint16_t)DX, 0, 0 };
    uint8_t shape[64];
    int i;

    if (AX == 0x09) {
        uint32_t a = g_cpu.base[X86_ES] + ODX;
        for (i = 0; i < 64; i++) shape[i] = rb(a + (uint32_t)i);
        m.shape = shape;
    }
    dosmouse_int33(&m);
    set16(X86_AX, m.ax); set16(X86_BX, m.bx);
    set16(X86_CX, m.cx); set16(X86_DX, m.dx);
}

static void trap(void *ctx, struct x86 *c, uint8_t n)
{
    (void)ctx;
    (void)c;
    if (n >= DPMIH_TRAP_LO && n <= DPMIH_TRAP_HI) { dpmih_trap(&g_cpu, n); return; }
    switch (n) {
    case 0x00:
        out("\r\nDivide overflow\r\n", -1);
        kprintf("dosrm: divide overflow at %04x:%04x\n",
                (uint32_t)rw(g_cpu.base[X86_SS] + (g_cpu.r[X86_SP] & 0xFFFF) + 2),
                (uint32_t)rw(g_cpu.base[X86_SS] + (g_cpu.r[X86_SP] & 0xFFFF)));
        terminate(0xFF);
        return;
    case 0x06:
        kprintf("dosrm: an instruction this does not know at %04x:%04x: "
                "%02x %02x %02x %02x - the program is ended\n",
                (uint32_t)g_cpu.bad_cs, g_cpu.bad_ip, g_cpu.bad[0], g_cpu.bad[1],
                g_cpu.bad[2], g_cpu.bad[3]);
        out("\r\nThis program used an instruction that is not supported.\r\n", -1);
        terminate(0xFF);
        return;
    case 0x08: {
        uint32_t t = (uint32_t)rw(0x46C) | (uint32_t)rw(0x46E) << 16;
        if (++t >= 0x1800B0u) { t = 0; wb(0x470, 1); }
        ww(0x46C, (uint16_t)t);
        ww(0x46E, (uint16_t)(t >> 16));
        return;
    }
    case 0x09: bios_key(AL); return;
    case 0x10: case 0x21: case 0x33:
        g_off32 = dpmih_dos_off32(rw(g_cpu.base[X86_SS] + (g_cpu.r[X86_SP] & 0xFFFF) + 2),
                                  rw(g_cpu.base[X86_SS] + (g_cpu.r[X86_SP] & 0xFFFF)));
        if (n == 0x10) int10(); else if (n == 0x21) int21(); else int33();
        g_off32 = 0;
        return;
    case 0x11: set16(X86_AX, rw(0x410)); return;
    case 0x12: set16(X86_AX, rw(0x413)); return;
    case 0x13: sethi(X86_AX, 0x01); sflag(X86_CF, 1); return;
    case 0x14: sethi(X86_AX, 0x80); return;
    case 0x15: int15(); return;
    case 0x16: int16(); return;
    case 0x17: sethi(X86_AX, 0x30); return;
    case 0x1A: int1a(); return;
    case 0x20: terminate(0); return;
    case 0x27: terminate(0); return;
    case 0x2F: int2f(); return;
    case 0xE0: mouse_returned(); return;
    case 0xE4: g_rm_done = 1; g_cpu.stop = 1; return;
    case 0xE2:                  /* MSCD001's strategy: keep ES:BX */
        g_cd_req = g_cpu.base[X86_ES] + BX;
        return;
    case 0xE3: {                /* and its interrupt: the request kept */
        char d[CD_MAX];
        int n = cd_drives(d), u = g_cd_req ? rb(g_cd_req + 1) : 0;
        if (g_cd_req) cd_request(u < n ? cd_at(d[u] - 'A') : 0, g_cd_req);
        return;
    }
    case 0xE1:                  /* a vector nothing is behind, see build_bios */
        refuse(13, "INT not answered, vector and AH",
               (uint32_t)rb(g_cpu.base[X86_CS] + ((g_cpu.ip - 3) & 0xFFFF)) << 8
               | AH, AX);
        return;
    }
    refuse(12, "trap not known", n, 0);
}

/*
 * INT 2Fh, the multiplex: the DPMI host and XMS are dosdpmi.c's, and the
 * rest is what a DOS of 1993 with nothing loaded said - no Windows, no
 * print spooler, a time slice given back to nobody.
 */

/*
 * **MSCDEX, OVER THE CDs THE VFS ALREADY HAS.** A CD-ROM drive in DOS
 * was a device driver - MSCD001 here - and MSCDEX, which gave it a drive
 * letter through the network redirector and answered INT 2Fh AH=15h. The
 * letters are already here: IMGMOUNT puts an ISO on D: as a CD, and DOS's
 * file calls read it like any volume. What a CD program adds is asking
 * whether MSCDEX is there and which drives are its, reading sectors by
 * number - the volume descriptor first - and sending the driver requests:
 * IOCTL questions, READ LONG and the audio commands. An image has no audio
 * tracks, so the disc says it has one track, data, and a play does
 * nothing. The driver's header is at F000:0700, and a program that calls
 * its strategy and interrupt entries directly is answered the same way.
 */
#define CD_HDR      0x0700u             /* BIOS_SEG: MSCD001's header     */
#define CD_STRAT    0x0712u             /* F1 E2 RETF                      */
#define CD_INTR     0x0716u             /* F1 E3 RETF                      */
static uint32_t g_cd_reads, g_cd_ioctls;

static int cd_drives(char *out)
{
    int n = 0;
    char l;
    for (l = 'A'; l <= 'Z' && n < CD_MAX; l++) {
        struct vfs_mount *m = vfs_by_letter(l);
        if (m && m->kind == VFS_KIND_CDROM && m->dev) out[n++] = l;
    }
    return n;
}

static struct vfs_mount *cd_at(int drive)       /* 0 = A: */
{
    struct vfs_mount *m;
    if (drive < 0 || drive > 25) return 0;
    m = vfs_by_letter((char)('A' + drive));
    return m && m->kind == VFS_KIND_CDROM && m->dev ? m : 0;
}

static uint8_t g_cd_sec[2048];

/* count 2048-byte sectors from sector to the machine's linear address. */
static int cd_read(struct vfs_mount *m, uint32_t sector, uint32_t count, uint32_t to)
{
    uint32_t i, k;
    for (i = 0; i < count; i++) {
        if (blk_read(m->dev, (uint64_t)(sector + i) * 4, 4, g_cd_sec) != 0) return -1;
        for (k = 0; k < 2048; k++) wb(to + i * 2048 + k, g_cd_sec[k]);
    }
    g_cd_reads += count;
    return 0;
}

static uint32_t cd_sectors(struct vfs_mount *m) { return (uint32_t)(m->dev->sectors / 4); }

static uint32_t far_at(uint32_t a) { return ((uint32_t)rw(a + 2) << 4) + rw(a); }

/* A Red Book address, frame-second-minute, as a sector: 75 frames a
   second and the first 150 frames before sector 0. */
static uint32_t msf_sector(uint32_t v)
{
    return ((v >> 16) & 0xFF) * 4500 + ((v >> 8) & 0xFF) * 75 + (v & 0xFF) - 150;
}

static uint32_t sector_msf(uint32_t s)
{
    s += 150;
    return (s / 4500) << 16 | (s / 75 % 60) << 8 | (s % 75);
}

/* One request to MSCD001, in the header at linear a. */
static void cd_request(struct vfs_mount *m, uint32_t a)
{
    uint8_t cmd = rb(a + 2);
    uint16_t status = 0x0100;           /* done */

    if (!m) { ww(a + 3, 0x8102); return; }     /* not ready */
    switch (cmd) {
    case 3: {                                   /* IOCTL input */
        uint32_t cb = far_at(a + 0x0E);
        g_cd_ioctls++;
        switch (rb(cb)) {
        case 0: ww(cb + 1, CD_HDR); ww(cb + 3, BIOS_SEG); break;
        case 1: wb(cb + 1, 0); ww(cb + 2, 0); ww(cb + 4, 0); break;
        case 4: wb(cb + 1, 0); wb(cb + 2, 0xFF); wb(cb + 3, 1); wb(cb + 4, 0xFF);
                wb(cb + 5, 2); wb(cb + 6, 0); wb(cb + 7, 3); wb(cb + 8, 0); break;
        case 6: ww(cb + 1, 0x0202); ww(cb + 3, 0); break;   /* unlocked, HSG+RB */
        case 7: wb(cb + 1, 0); ww(cb + 2, 2048); break;
        case 8: ww(cb + 1, (uint16_t)cd_sectors(m)); ww(cb + 3, (uint16_t)(cd_sectors(m) >> 16)); break;
        case 9: wb(cb + 1, 1); break;                       /* not changed */
        case 10: {
            uint32_t lo = sector_msf(cd_sectors(m));
            wb(cb + 1, 1); wb(cb + 2, 1);
            ww(cb + 3, (uint16_t)lo); ww(cb + 5, (uint16_t)(lo >> 16));
            break;
        }
        case 11: {
            uint32_t st = sector_msf(0);
            ww(cb + 2, (uint16_t)st); ww(cb + 4, (uint16_t)(st >> 16));
            wb(cb + 6, 0x41);                                /* data */
            break;
        }
        case 12: { int k; for (k = 1; k < 11; k++) wb(cb + (uint32_t)k, 0); break; }
        case 15: { int k; for (k = 1; k < 11; k++) wb(cb + (uint32_t)k, 0); break; }
        default:
            refuse(15, "CD IOCTL input code not answered", rb(cb), 0);
            status = 0x8103;
        }
        break;
    }
    case 12: case 13: case 14:                  /* IOCTL output, open, close */
    case 130: case 131: case 133: case 136:     /* prefetch, seek, stop, resume */
        break;
    case 132:                                   /* play audio: there is none */
        break;
    case 128: {                                 /* READ LONG */
        uint32_t to = far_at(a + 0x0E), n = rw(a + 0x12);
        uint32_t s = (uint32_t)rw(a + 0x14) | (uint32_t)rw(a + 0x16) << 16;
        if (rb(a + 0x0D) == 1) s = msf_sector(s);
        if (rb(a + 0x18) != 0 || s + n > cd_sectors(m) || cd_read(m, s, n, to)) status = 0x8108;
        break;
    }
    default:
        refuse(15, "CD driver request not answered", cmd, 0);
        status = 0x8103;
    }
    ww(a + 3, status);
}

/* INT 2Fh AH=15h. */
static void mscdex(void)
{
    char d[CD_MAX];
    int n = cd_drives(d), i;
    uint32_t es_bx = g_cpu.base[X86_ES] + BX;

    switch (AL) {
    case 0x00:
        set16(X86_BX, (uint32_t)n);
        if (n) set16(X86_CX, (uint32_t)(d[0] - 'A'));
        return;
    case 0x01:
        for (i = 0; i < n; i++) {
            wb(es_bx + (uint32_t)i * 5, (uint8_t)i);
            ww(es_bx + (uint32_t)i * 5 + 1, CD_HDR);
            ww(es_bx + (uint32_t)i * 5 + 3, BIOS_SEG);
        }
        return;
    case 0x02: case 0x03: case 0x04: {          /* the PVD's file names */
        struct vfs_mount *m = cd_at(CX);
        static const uint16_t at[3] = { 702, 739, 776 };
        int k;
        if (!m) { set16(X86_AX, 15); sflag(X86_CF, 1); return; }
        if (blk_read(m->dev, 16 * 4, 4, g_cd_sec) != 0) { set16(X86_AX, 21); sflag(X86_CF, 1); return; }
        for (k = 0; k < 37; k++) wb(es_bx + (uint32_t)k, g_cd_sec[at[AL - 2] + k]);
        wb(es_bx + 37, 0);
        sflag(X86_CF, 0);
        return;
    }
    case 0x05: {                                /* read the VTOC */
        struct vfs_mount *m = cd_at(CX);
        if (!m) { set16(X86_AX, 15); sflag(X86_CF, 1); return; }
        if (cd_read(m, 16 + DX, 1, es_bx)) { set16(X86_AX, 21); sflag(X86_CF, 1); return; }
        set16(X86_AX, rb(es_bx) == 0xFF ? 0xFF : rb(es_bx));
        sflag(X86_CF, 0);
        return;
    }
    case 0x08: {                                /* absolute read */
        struct vfs_mount *m = cd_at(CX);
        uint32_t s = (uint32_t)SI << 16 | DI;
        if (!m) { set16(X86_AX, 15); sflag(X86_CF, 1); return; }
        if (s + DX > cd_sectors(m) || cd_read(m, s, DX, es_bx)) { set16(X86_AX, 21); sflag(X86_CF, 1); return; }
        sflag(X86_CF, 0);
        return;
    }
    case 0x09: set16(X86_AX, 21); sflag(X86_CF, 1); return;     /* write */
    case 0x0B:
        set16(X86_AX, cd_at(CX) ? 0x5AD8 : 0);
        set16(X86_BX, 0xADAD);
        return;
    case 0x0C: set16(X86_BX, 0x0215); return;  /* 2.21 */
    case 0x0D:
        for (i = 0; i < n; i++) wb(es_bx + (uint32_t)i, (uint8_t)(d[i] - 'A'));
        return;
    case 0x10:
        cd_request(cd_at(CX), es_bx);
        return;
    }
    refuse(14, "INT 2Fh not answered, AX", AX, 0);
}

static void int2f(void)
{
    if (dpmih_int2f(&g_cpu)) return;
    if (AH == 0x15) { mscdex(); return; }
    switch (AX) {
    case 0x1600: setlo(X86_AX, 0); return;      /* no enhanced-mode Windows */
    case 0x1680: setlo(X86_AX, 0); return;      /* the slice: nobody to give it */
    case 0x1686: return;                        /* not in protected mode */
    case 0x4300: return;                        /* no XMS: AL stays as it was */
    }
    refuse(14, "INT 2Fh not answered, AX", AX, 0);
}

/* What DOS lends the DPMI host. */
static uint16_t dh_alloc(uint16_t paras, uint16_t *largest)
{
    return mcb_alloc(paras, g_psp, largest);
}

static int dh_free(uint16_t seg)
{
    if (!mcb_valid(seg)) return 9;
    ww(((uint32_t)(seg - 1) << 4) + 1, 0);
    mcb_merge();
    return 0;
}

static int dh_resize(uint16_t seg, uint16_t paras, uint16_t *largest)
{
    return mcb_resize(seg, paras, largest);
}

static uint16_t dh_psp(void) { return g_psp; }

static const struct dpmih_dos g_dh = { dh_alloc, dh_free, dh_resize, refuse, terminate, dh_psp };

/* ------------------------------------------------------------------ */
/* Building the machine                                               */
/* ------------------------------------------------------------------ */

static void rom(uint16_t off, const uint8_t *code, int n)
{
    int i;
    for (i = 0; i < n; i++) g_m[(BIOS_SEG << 4) + off + (uint32_t)i] = code[i];
}

static void vec(int n, uint16_t seg, uint16_t off)
{
    ww((uint32_t)n * 4, off);
    ww((uint32_t)n * 4 + 2, seg);
}

static void build_bios(void)
{
    static const uint8_t irq0[] = {             /* F1 08; INT 1Ch; EOI; IRET */
        0xF1, 0x08, 0xCD, 0x1C, 0x50, 0xB0, 0x20, 0xE6, 0x20, 0x58, 0xCF,
    };
    static const uint8_t irq1[] = {             /* IN AL,60h; F1 09; EOI */
        0x50, 0xE4, 0x60, 0xF1, 0x09, 0xB0, 0x20, 0xE6, 0x20, 0x58, 0xCF,
    };
    static const uint8_t irqm[] = { 0x50, 0xB0, 0x20, 0xE6, 0x20, 0x58, 0xCF };
    static const uint8_t irqs[] = {
        0x50, 0xB0, 0x20, 0xE6, 0xA0, 0xE6, 0x20, 0x58, 0xCF,
    };
    static const uint8_t svc[] = { 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16,
                                   0x17, 0x1A, 0x20, 0x21, 0x27, 0x2F, 0x33 };
    static const uint8_t cfg[] = { 8, 0, 0xFC, 0x01, 0x00, 0x70, 0, 0, 0, 0 };
    static const char date[] = "01/01/92";
    int i;
    uint8_t s[4];

    for (i = 0; i < 0x10000; i++) g_m[(BIOS_SEG << 4) + (uint32_t)i] = 0;
    g_m[(BIOS_SEG << 4)] = 0xCF;                /* F000:0000 IRET */
    /*
     * Every vector nothing else claims is a stub of its own at 0x1000 +
     * 4n - the vector's number, then F1 E1, the trap that counts it, then
     * IRET - so that a call to INT 67h or INT 2Fh, which used to return
     * through a bare IRET and leave no trace, says what it was. The trap
     * reads the number back from the byte before the F1. It answers nothing,
     * as the IRET did. INT 1Ch and INT 28h stay the bare IRET: they are
     * hooks - the timer's, which the IRQ 0 code below calls every tick,
     * and DOS's idle - whose answer IS an IRET, and counting them buried
     * a game's real refusals under a hundred calls of our own.
     *
     * **AND 60h TO 66h ARE NOUGHT**, the user vectors DOS left empty for
     * a program to take: a driver looks for one that is 0000:0000 or an
     * IRET to hook, and One Must Fall 2097's sound loader found every one
     * taken by a stub and said so.
     */
    for (i = 0; i < 256; i++) {
        if (i == 0x1C || i == 0x28) { vec(i, BIOS_SEG, 0x0000); continue; }
        if (i >= 0x60 && i <= 0x66) { vec(i, 0, 0); continue; }
        s[0] = (uint8_t)i; s[1] = 0xF1; s[2] = 0xE1; s[3] = 0xCF;
        rom((uint16_t)(0x1000 + i * 4), s, 4);
        vec(i, BIOS_SEG, (uint16_t)(0x1000 + i * 4 + 1));
    }

    /* A service stub per vector: STI; F1 nn; IRET. */
    for (i = 0; i < (int)sizeof(svc); i++) {
        s[0] = 0xFB; s[1] = 0xF1; s[2] = svc[i]; s[3] = 0xCF;
        rom((uint16_t)(0x100 + svc[i] * 4), s, 4);
        vec(svc[i], BIOS_SEG, (uint16_t)(0x100 + svc[i] * 4));
    }
    /* DOS is in RAM rather than ROM, and INT 21h's vector says so. */
    s[0] = 0xFB; s[1] = 0xF1; s[2] = 0x21; s[3] = 0xCF;
    for (i = 0; i < 4; i++) g_m[(DOS_SEG << 4) + (uint32_t)i] = s[i];
    vec(0x21, DOS_SEG, 0x0000);
    s[2] = 0x20;
    for (i = 0; i < 4; i++) g_m[(DOS_SEG << 4) + 4 + (uint32_t)i] = s[i];
    vec(0x20, DOS_SEG, 0x0004);

    s[0] = 0xF1; s[1] = 0x00; s[2] = 0xCF;
    rom(0x0300, s, 3);
    vec(0x00, BIOS_SEG, 0x0300);
    s[1] = 0x06;
    rom(0x0304, s, 3);
    vec(0x06, BIOS_SEG, 0x0304);
    s[1] = 0xE0;                                /* a mouse handler's return */
    rom(0x0308, s, 2);
    s[1] = 0xE4;                                /* a native child's call's */
    rom(RM_RET_OFF, s, 2);
    {                                           /* MSCD001, see mscdex() */
        static const uint8_t hdr[22] = {
            0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0xC8,
            (uint8_t)CD_STRAT, (uint8_t)(CD_STRAT >> 8),
            (uint8_t)CD_INTR, (uint8_t)(CD_INTR >> 8),
            'M', 'S', 'C', 'D', '0', '0', '1', ' ', 0, 0, 0, 1 };
        static const uint8_t st[] = { 0xF1, 0xE2, 0xCB }, in[] = { 0xF1, 0xE3, 0xCB };
        rom(CD_HDR, hdr, sizeof(hdr));
        rom(CD_STRAT, st, sizeof(st));
        rom(CD_INTR, in, sizeof(in));
        g_cd_req = 0;
    }

    rom(0x0400, irq0, sizeof(irq0));
    vec(0x08, BIOS_SEG, 0x0400);
    rom(0x0420, irq1, sizeof(irq1));
    vec(0x09, BIOS_SEG, 0x0420);
    rom(0x0440, irqm, sizeof(irqm));
    for (i = 0x0A; i <= 0x0F; i++) vec(i, BIOS_SEG, 0x0440);
    rom(0x0460, irqs, sizeof(irqs));
    {
        /* VESA's window function, for a program that far-calls it:
           PUSH AX; MOV AX,4F05h; INT 10h; POP AX; RETF. */
        static const uint8_t winfn[] = { 0x50, 0xB8, 0x05, 0x4F, 0xCD, 0x10, 0x58, 0xCB };
        rom(VBE_WINFN, winfn, sizeof(winfn));
    }
    for (i = 0x70; i <= 0x77; i++) vec(i, BIOS_SEG, 0x0460);

    /*
     * **DOS'S LIST OF LISTS**, which INT 21h 52h has pointed at since 18.4
     * and nothing had filled in. The word before it is the first arena
     * block, which is how a DOS extender or a memory map walks DOS's
     * memory - Borland's RTM does, and walked from segment 0 - then the
     * drive count, LASTDRIVE and the NUL device's header, as DOS 5 laid
     * them out. The pointers DOS kept to its own tables are -1: there
     * are none to point at.
     */
    {
        uint32_t lol = ((uint32_t)DOS_SEG << 4) + 0x40;
        for (i = 0; i < 0x40; i++) wb(lol + (uint32_t)i, 0xFF);
        ww(lol - 2, ENV_MCB);
        ww(lol + 0x10, 512);                    /* the largest sector */
        wb(lol + 0x20, 3);                      /* block devices */
        wb(lol + 0x21, 26);                     /* LASTDRIVE=Z */
        ww(lol + 0x22, 0xFFFF);                 /* NUL: the end of the chain */
        ww(lol + 0x24, 0xFFFF);
        ww(lol + 0x26, 0x8004);
        ww(lol + 0x28, 0); ww(lol + 0x2A, 0);
        for (i = 0; i < 8; i++) wb(lol + 0x2C + (uint32_t)i, (uint8_t)"NUL     "[i]);
    }
    rom(0xE6F5, cfg, sizeof(cfg));
    rom(0xFFF5, (const uint8_t *)date, 8);
    g_m[0xFFFFE] = 0xFC;                        /* an AT */

    /* The BIOS data area. */
    for (i = 0; i < 0x100; i++) g_m[0x400 + (uint32_t)i] = 0;
    ww(0x410, 0x4020);                          /* 80-column colour, no FPU,
                                                   one printer port */
    ww(0x408, 0x378);                           /* LPT1, where lpt.c is */
    ww(0x413, 640);
    ww(0x41A, 0x1E);
    ww(0x41C, 0x1E);
    ww(0x480, 0x1E);
    ww(0x482, 0x3E);
    ww(0x463, 0x3D4);
    wb(0x496, 0x10);                            /* an enhanced keyboard */
    {
        uint64_t ms = (uint64_t)rtc_unix_time() % 86400 * 1000;
        uint32_t ticks = (uint32_t)(ms * 182 / 10000);
        ww(0x46C, (uint16_t)ticks);
        ww(0x46E, (uint16_t)(ticks >> 16));
    }
}

static void put_env(uint16_t seg, const char *path)
{
    static const char vars[] = "COMSPEC=C:\\COMMAND.COM\0"
                               "PROMPT=$P$G\0"
                               "BLASTER=A220 I5 D1 T4\0\0";
    const char *sys = vfs_system_dir();
    uint32_t a = (uint32_t)seg << 4;
    int i, n = 0;

    /* PATH names the Windows directory, whichever vfs.c chose. */
    for (i = 0; "PATH="[i]; i++) wb(a + (uint32_t)n++, (uint8_t)"PATH="[i]);
    for (i = 0; sys[i]; i++) wb(a + (uint32_t)n++, (uint8_t)sys[i]);
    wb(a + (uint32_t)n++, 0);
    for (i = 0; i < (int)sizeof(vars) - 1; i++)
        wb(a + (uint32_t)n++, (uint8_t)vars[i]);
    ww(a + (uint32_t)n, 1);
    n += 2;
    for (i = 0; path[i] && n < (int)ENV_PARAS * 16 - 1; i++) wb(a + (uint32_t)n++, (uint8_t)path[i]);
    wb(a + (uint32_t)n, 0);
}

static void make_psp(uint16_t psp, uint16_t env, const char *args, uint16_t top)
{
    uint32_t a = (uint32_t)psp << 4;
    int i, n = 0;

    for (i = 0; i < 256; i++) wb(a + (uint32_t)i, 0);
    wb(a, 0xCD); wb(a + 1, 0x20);
    ww(a + 2, top);
    ww(a + 0x0A, rw(0x22 * 4)); ww(a + 0x0C, rw(0x22 * 4 + 2));
    ww(a + 0x16, psp);                          /* its own parent */
    for (i = 0; i < 20; i++) wb(a + 0x18 + (uint32_t)i, (uint8_t)(i < 5 ? i : 0xFF));
    ww(a + 0x2C, env);
    ww(a + 0x32, 20);
    ww(a + 0x34, 0x18); ww(a + 0x36, psp);
    wb(a + 0x50, 0xCD); wb(a + 0x51, 0x21); wb(a + 0x52, 0xCB);
    for (i = 0; i < 11; i++) { wb(a + 0x5D + (uint32_t)i, ' '); wb(a + 0x6D + (uint32_t)i, ' '); }
    while (args && args[n] && n < 126) { wb(a + 0x81 + (uint32_t)n, (uint8_t)args[n]); n++; }
    wb(a + 0x80, (uint8_t)n);
    wb(a + 0x81 + (uint32_t)n, 0x0D);
}

/* A program's image into its PSP's block, and the registers DOS starts
   it with: .COM whole at 100h, MZ relocated after the PSP. */
static int image(const uint8_t *file, uint32_t len, const char *path,
                 uint16_t psp, uint16_t block)
{
    int exe = len >= 28 && ((file[0] == 'M' && file[1] == 'Z') || (file[0] == 'Z' && file[1] == 'M'));
    uint32_t i;

    for (i = 0; i < 8; i++) g_cpu.r[i] = 0;
    if (!exe) {
        if (len > 0xFF00 || (uint32_t)block * 16 < len + 0x200) return -1;
        for (i = 0; i < len; i++) wb(((uint32_t)psp << 4) + 0x100 + i, file[i]);
        x86_set_seg(&g_cpu, X86_CS, psp);
        x86_set_seg(&g_cpu, X86_DS, psp);
        x86_set_seg(&g_cpu, X86_ES, psp);
        x86_set_seg(&g_cpu, X86_SS, psp);
        g_cpu.r[X86_SP] = 0xFFFE;
        ww(((uint32_t)psp << 4) + 0xFFFE, 0);
        g_cpu.ip = 0x100;
        kprintf("dosrm: %s: a .COM of %u bytes at %04x:0100\n", path, len, (uint32_t)psp);
    } else {
        uint32_t pages = (uint32_t)file[4] | (uint32_t)file[5] << 8;
        uint32_t last = (uint32_t)file[2] | (uint32_t)file[3] << 8;
        uint32_t hdr = ((uint32_t)file[8] | (uint32_t)file[9] << 8) * 16;
        uint32_t nrel = (uint32_t)file[6] | (uint32_t)file[7] << 8;
        uint32_t relo = (uint32_t)file[0x18] | (uint32_t)file[0x19] << 8;
        uint32_t minalloc = (uint32_t)file[0x0A] | (uint32_t)file[0x0B] << 8;
        uint32_t size = pages * 512 - (last ? 512 - last : 0);
        uint16_t loadseg = (uint16_t)(psp + 0x10);

        if (size > len) size = len;
        if (size < hdr) return -1;
        size -= hdr;
        if ((size + 15) / 16 + minalloc + 0x10 > block) {
            kprintf("dosrm: %s needs %u paragraphs and there are %u\n", path,
                    (size + 15) / 16 + minalloc + 0x10, (uint32_t)block);
            return -2;
        }
        /*
         * **A PROGRAM GETS ITS IMAGE AND e_maxalloc, NOT ALL OF MEMORY.**
         * DOS allocated the larger of the minimum and what was free up to
         * the maximum, and left the rest for the children - which is how a
         * small launcher EXECs with nothing shrunk: One Must Fall 2097's
         * OMF.EXE asks for 188 paragraphs more and runs SETUP.EXE in what
         * is left. A maximum of nought is a load into the top, which keeps
         * the whole block, as does FFFFh.
         */
        {
            uint32_t maxalloc = (uint32_t)file[0x0C] | (uint32_t)file[0x0D] << 8;
            uint32_t want = (size + 15) / 16 + 0x10 + maxalloc;
            uint16_t lg;

            if (maxalloc && want < block && mcb_resize(psp, (uint16_t)want, &lg) == 0) {
                block = (uint16_t)want;
                ww(((uint32_t)psp << 4) + 2, (uint16_t)(psp + block));
            }
        }
        for (i = 0; i < size; i++) wb(((uint32_t)loadseg << 4) + i, file[hdr + i]);
        for (i = 0; i < nrel; i++) {
            uint32_t r = relo + i * 4, at;
            if (r + 4 > len) break;
            at = ((uint32_t)loadseg << 4)
               + (((uint32_t)file[r + 2] | (uint32_t)file[r + 3] << 8) << 4)
               + ((uint32_t)file[r] | (uint32_t)file[r + 1] << 8);
            ww(at, (uint16_t)(rw(at) + loadseg));
        }
        x86_set_seg(&g_cpu, X86_SS, (uint16_t)(loadseg + ((uint32_t)file[0x0E] | (uint32_t)file[0x0F] << 8)));
        g_cpu.r[X86_SP] = (uint32_t)file[0x10] | (uint32_t)file[0x11] << 8;
        x86_set_seg(&g_cpu, X86_CS, (uint16_t)(loadseg + ((uint32_t)file[0x16] | (uint32_t)file[0x17] << 8)));
        g_cpu.ip = (uint32_t)file[0x14] | (uint32_t)file[0x15] << 8;
        x86_set_seg(&g_cpu, X86_DS, psp);
        x86_set_seg(&g_cpu, X86_ES, psp);
        kprintf("dosrm: %s: an MZ of %u bytes, %u relocations, entry %04x:%04x, "
                "%u KB for it\n", path, size, nrel, (uint32_t)g_cpu.sr[X86_CS],
                g_cpu.ip, (uint32_t)block / 64);
    }
    g_cpu.fl = 0x0202;
    return 0;
}

/* MZ or COM, into a block that is all of free memory. */
static int load(const uint8_t *file, uint32_t len, const char *path, const char *args)
{
    uint16_t env = ENV_MCB + 1, psp, largest, block;

    /*
     * **THE ENVIRONMENT IS OWNED BEFORE ANYTHING IS ALLOCATED.** Left free
     * until the PSP had an owner to give it, `mcb_alloc` merged it with
     * the free arena behind it and put the PSP at 0101h, ON the
     * environment - so every program interpreted here had PSP:2Ch naming
     * its own PSP and no path after its strings. No game read it; PKSFX,
     * the self-extractor Prince of Persia's demo ships as, looks for its
     * own file there and asked for "@:.EXE". 8 is DOS's own owner until
     * the PSP takes it over below.
     */
    mcb_set(ENV_MCB, 'M', 8, ENV_PARAS);
    mcb_set((uint16_t)(ENV_MCB + ENV_PARAS + 1), 'Z', 0,
            (uint16_t)(MEM_TOP - (ENV_MCB + ENV_PARAS + 1) - 1));
    psp = mcb_alloc(0xFFFF, 1, &largest);
    psp = mcb_alloc(largest, 1, 0);
    if (!psp) return -1;
    block = largest;
    ww(((uint32_t)(psp - 1) << 4) + 1, psp);
    ww(((uint32_t)ENV_MCB << 4) + 1, psp);
    put_env(env, path);
    make_psp(SHELL_PSP, 0, "", MEM_TOP);
    make_psp(psp, env, args, MEM_TOP);
    ww(((uint32_t)psp << 4) + 0x16, SHELL_PSP);
    g_psp = psp;

    return image(file, len, path, psp, block);
}

/* ------------------------------------------------------------------ */
/* Running                                                            */
/* ------------------------------------------------------------------ */

/* A DMA address is a physical one, and conventional memory is g_m. */
static uint8_t sb_mem(uint32_t a)
{
    return g_m[a];
}

/* What is due at this instruction: the timer, a key, a frame. */
static void events(void)
{
    uint64_t now;

    reanchor();
    now = vnow();
    /*
     * **A TICK IS OWED, NOT MERELY RAISED.** Several periods can fall due
     * at one look - virtual time steps to the clock at each kernel tick -
     * and one IRQ line holds one of them, so the rest were lost. On the
     * first notebook that took Wolfenstein 3D's 700 Hz music timer down
     * far enough to hear: its tune played slow. Each period is counted
     * and handed over once the last one is out of service, which is
     * 18.6's rule for the card's blocks applied to the timer.
     */
    while (now >= g_pit_next) {
        if (g_pit_owed < 64) g_pit_owed++;
        g_pit_next += pit_period_us();
        if (g_pit_next + 200000 < now) g_pit_next = now + pit_period_us();
    }
    if (g_pit_owed && !((g_irr | g_isr) & 1)) {
        g_pit_owed--;
        raise_irq(0);
    }
    if (!g_kb_obf && g_kqh != g_kqt && !(g_isr & 2)) {
        g_kb_data = g_kq[g_kqh];
        g_kqh = (g_kqh + 1) & 63;
        g_kb_obf = 1;
        raise_irq(1);
    }
    /*
     * **A FRAME IS PRESENTED AT THE RETRACE IT WAS FINISHED FOR.** The
     * picture used to go out every 20 ms of the wall clock, which is
     * fifty a second against a program pacing itself on a seventy-hertz
     * retrace - so frames were shown unevenly, and Keen's fast scrolling
     * juddered on the notebook. It goes out as virtual time enters line
     * 412 now, the moment a real CRTC latches the start address, with
     * the wall clock only as a floor for a program whose time stands.
     */
    {
        uint64_t rf = (now + 14286u - 13108u) / 14286u;
        if (g_full && (rf != g_present_rf || timer_ms() - g_present_ms >= 50
                       || dosmouse_gen() != g_present_gen)) {
            g_present_rf = rf;
            g_present_ms = timer_ms();
            g_present_gen = dosmouse_gen();
            present();
        }
    }
    spk_pump();
    adlib_pump(vnow());
    sb_pump(vnow());
    mpu_pump(vnow());
    lpt_pump(vnow(), cpu_us());
    mouse_call();
    /* The 8259 is edge-triggered and the card's line stays up until the
       program reads 22Eh, so a raise is an edge - and the IRQ is 5 unless
       the program unmasked 7 and not 5, the jumper being whichever one it
       was configured for. */
    if (sb_irq_raises() != g_sb_seen) {
        g_sb_seen = sb_irq_raises();
        raise_irq(!(g_imr & 0x80) && (g_imr & 0x20) ? 7 : 5);
    }
}

/* Nothing to run until an interrupt: let virtual time reach the next one
   inside this step of the clock, or wait for the clock. */
static void idle(void)
{
    uint64_t now = vnow();
    uint64_t end = (uint64_t)(g_win_ms - g_ms0) * 1000 + TICK_US - 1;

    g_idle = 1;
    if (g_pit_next <= end && g_pit_next > now) {
        g_halt_us += g_pit_next - now;
        return;
    }
    if (g_kqh != g_kqt) return;
    {
        DWORD t = timer_ms();
        while (timer_ms() == t && g_kqh == g_kqt && !g_cpu.stop)
            __asm__ volatile ("sti; hlt");
    }
}

static void run(void)
{
    uint64_t last_log = 0, slow_count = 0;
    DWORD slow_ms = timer_ms();

    while (!g_cpu.stop) {
        uint32_t n;
        events();
        bootlog_tick();                 /* see dpmi.c's trap */
        n = x86_run(&g_cpu, 512);
        if (g_cpu.halted && !g_cpu.stop) {
            if (!(g_cpu.fl & X86_IF)) {
                kprintf("dosrm: halted with interrupts off at %04x:%04x - "
                        "the program is ended\n", (uint32_t)g_cpu.sr[X86_CS], g_cpu.ip);
                terminate(0xFF);
                break;
            }
            events();
            if (!g_cpu.intr) idle();
        }
        (void)n;
        /*
         * And one every ten seconds that the program is mostly waiting -
         * under a million instructions, where a program running under the
         * DPMI host makes sixteen - which the count above never reaches:
         * a program that has stopped says where it stopped.
         */
        if (timer_ms() - slow_ms >= 10000) {
            if (g_cpu.count - slow_count < 1000000ull)
                kprintf("dosrm: at %04x:%08x%s, %u instructions in ten seconds, "
                        "interrupts %s, timer %u Hz\n",
                        (uint32_t)g_cpu.sr[X86_CS], g_cpu.ip,
                        g_cpu.pm ? " in protected mode" : "",
                        (uint32_t)(g_cpu.count - slow_count),
                        (g_cpu.fl & X86_IF) ? "on" : "off",
                        1193182u / g_pit_reload[0]);
            slow_ms = timer_ms();
            slow_count = g_cpu.count;
        }
        if (g_cpu.count - last_log >= 40000000ull) {
            last_log = g_cpu.count;
            kprintf("dosrm: at %04x:%04x, %u instructions a millisecond, timer %u Hz\n",
                    (uint32_t)g_cpu.sr[X86_CS], g_cpu.ip, g_ipms,
                    1193182u / g_pit_reload[0]);
            if (g_dosrm_trace) {
                int k;
                uint32_t a = g_cpu.base[X86_CS] + ((g_cpu.ip - 0x20) & 0xFFFF);
                kprintf("dosrm:   ax %04x bx %04x cx %04x dx %04x si %04x di %04x "
                        "bp %04x sp %04x ds %04x es %04x ss %04x fl %04x\n",
                        AX, BX, CX, DX, SI, DI, g_cpu.r[X86_BP] & 0xFFFF,
                        g_cpu.r[X86_SP] & 0xFFFF, (uint32_t)g_cpu.sr[X86_DS],
                        (uint32_t)g_cpu.sr[X86_ES], (uint32_t)g_cpu.sr[X86_SS], g_cpu.fl);
                kprintf("dosrm:   int 8 %04x:%04x int 1c %04x:%04x irr %x isr %x imr %x "
                        "intr %d bda ticks %x [ds:9520] %x\n",
                        rw(0x22), rw(0x20), rw(0x72), rw(0x70), g_irr, g_isr, g_imr,
                        g_cpu.intr, rw(0x46C), rw(g_cpu.base[X86_DS] + 0x9520));
                kprintf("dosrm:   code from ip-20h:");
                for (k = 0; k < 0x40; k++) kprintf(" %02x", rb(a + (uint32_t)k));
                kprintf("\n");
            }
        }
    }
}

int dosrm_run(const char *path, const char *args, const char *cwd,
              dpmi_out_fn outf, void *ctx)
{
    struct vfs_dirent e;
    struct vfs_file *f;
    uint8_t *file = 0;
    uint32_t len;
    int code = -1, i, r;

    g_out = outf;
    g_out_ctx = ctx;
    if (g_dosrm_active) { out("Another MS-DOS program is running.\r\n", -1); return -1; }
    if (vfs_stat(path, &e) != 0 || vfs_open(path, &f) != 0) {
        out("Cannot open the program.\r\n", -1);
        return -1;
    }
    len = e.size;
    file = kalloc(len ? len : 1);
    if (!file) { vfs_close(f); out("Not enough memory.\r\n", -1); return -1; }
    if (vfs_read(f, file, len) != (int)len) {
        vfs_close(f);
        kfree(file);
        out("Cannot read the program.\r\n", -1);
        return -1;
    }
    vfs_close(f);

    /*
     * **BELOW 4 GB AND ON A PAGE**, since 18.18: a native child runs on
     * this memory as its address space, through selectors whose base is
     * 32 bits.
     */
    g_memsz = DOS_MEMSZ;
    g_m_raw = kalloc_low(g_memsz + 4096);
    if (!g_m_raw) { g_memsz = X86_MEM; g_m_raw = kalloc_low(g_memsz + 4096); }
    g_m = g_m_raw ? (uint8_t *)(((uint64_t)g_m_raw + 4095) & ~4095ull) : 0;
    g_vga = kalloc(sizeof(struct vga));
    g_frame = kalloc(720 * 480);
    g_shown = kalloc(720 * 480);
    g_shown_w = g_shown_h = 0;
    g_blits = g_skips = 0;
    if (!g_m || !g_vga || !g_frame) {
        out("Not enough memory for an MS-DOS program.\r\n", -1);
        goto done;
    }
    for (len = 0; len < X86_MEM; len++) g_m[len] = 0;
    {
        uint8_t *p = (uint8_t *)g_vga;
        for (i = 0; i < (int)sizeof(struct vga); i++) p[i] = 0;
    }
    len = e.size;

    {
        /* field by field: a struct assignment can become a memset call,
           and this kernel has none */
        uint8_t *p = (uint8_t *)&g_cpu;
        for (i = 0; i < (int)sizeof(g_cpu); i++) p[i] = 0;
    }
    g_cpu.mem = g_m;
    g_cpu.memsz = g_memsz;
    g_cpu.amask = 0xFFFFF;
    g_cpu.in = io_in;
    g_cpu.out = io_out;
    g_cpu.vread = vid_read;
    g_cpu.vwrite = vid_write;
    g_cpu.vlo = 0xA0000;
    g_cpu.vlen = 0x20000;
    g_cpu.trap = trap;
    g_cpu.ack = ack;

    g_full = 0; g_exit = 0; g_ended = 0; g_retcode = 0; g_vesa = 0; g_vbank = 0;
    g_irr = g_isr = 0; g_imr = 0xB8; g_base8 = 8; g_icw = 0; g_ocw3 = 0;
    g_irr2 = g_isr2 = 0; g_imr2 = 0xFF; g_icw2 = 0;
    for (i = 0; i < 3; i++) { g_pit_reload[i] = 65536; g_pit_mode[i] = 0x36; g_pit_latched[i] = 0; g_pit_rd[i] = 0; }
    g_port61 = 0;
    g_kqh = g_kqt = 0; g_kb_obf = 0; g_e0 = 0;
    g_line_len = 0; g_waiting = 0; g_dos_scan = -1;
    for (i = 0; i < 64; i++) g_quiet[i] = 0;
    g_ntally = 0;
    g_tally_lost = 0;
    for (i = 0; i < MAX_FILES; i++) { g_fh[i] = 0; g_dev[i] = 0; }
    scpy(g_cwd, cwd, sizeof(g_cwd));
    g_spk = 0; g_spk_acc = 0; g_spk_phase = 0; g_spk_ms = timer_ms();

    build_bios();
    vga_set_mode(g_vga, 3);
    g_vga->mode = 3;
    wb(BDA_MODE, 3);
    ww(BDA_COLS, 80);
    ww(BDA_PAGESZ, 0x1000);
    wb(BDA_ROWS, 24);
    ww(0x485, 16);
    ww(BDA_SHAPE, 0x0D0E);
    for (i = 0; i < 0x8000; i += 2) { g_m[0xB8000 + (uint32_t)i] = ' '; g_m[0xB8001 + (uint32_t)i] = 7; }

    r = load(file, len, path, args);
    kfree(file);
    file = 0;
    if (r != 0) {
        out(r == -2 ? "Not enough memory to run this program.\r\n"
                    : "The program could not be loaded.\r\n", -1);
        goto done;
    }
    g_dta = ((uint32_t)g_psp << 4) + 0x80;
    g_nest = 0;
    dpmih_start(&g_cpu, &g_dh);

    g_ms0 = g_win_ms = timer_ms();
    g_cnt0 = 0; g_last_us = 0; g_halt_us = 0; g_idle = 0; g_cpu_acc = 0;
    g_in_cb = 0; g_cb_calls = 0;
    g_pit_epoch = 0;
    g_pit_next = pit_period_us();
    g_pit_owed = 0;
    g_present_ms = 0;
    g_present_rf = 0;
    g_last_w = g_last_h = 0;

    adlib_start(vnow());
    sb_start(vnow(), sb_mem);
    mpu_start(vnow());
    lpt_start(vnow());
    dosmouse_start();
    g_sb_seen = 0;
    g_dosrm_active = 1;
    run();
    g_dosrm_active = 0;

    if (g_ended) {
        kprintf("dosrm: ended from Ctrl+Alt+Del after %u million instructions\n",
                (uint32_t)(g_cpu.count / 1000000));
        code = 0xFF;
    } else {
        kprintf("dosrm: the program exited with %d after %u million instructions\n",
                g_exit, (uint32_t)(g_cpu.count / 1000000));
        code = g_exit;
    }
    if (g_cpu.bads)
        kprintf("dosrm: %u unknown instructions, the last at %04x:%04x (%02x %02x %02x)\n",
                g_cpu.bads, (uint32_t)g_cpu.bad_cs, g_cpu.bad_ip, g_cpu.bad[0],
                g_cpu.bad[1], g_cpu.bad[2]);
    dpmih_stop();
    tally_report();

    if (g_full) {
        g_full = 0;
        fb_hold(0);
        if (vga_text(g_vga) && !g_ended) hand_back_text();
    }

done:
    close_all();
    if (g_spk) { snd_close(g_spk); g_spk = 0; }
    adlib_stop();
    sb_stop();
    mpu_stop();
    lpt_stop();
    dosmouse_stop();
    if (g_m_raw) kfree(g_m_raw);
    g_m_raw = 0;
    if (g_vga) kfree(g_vga);
    if (g_frame) kfree(g_frame);
    if (g_shown) kfree(g_shown);
    g_shown = 0;
    if (g_blits + g_skips)
        kprintf("dosrm: %u frames put on the panel, %u unchanged and not\n",
                g_blits, g_skips);
    if (file) kfree(file);
    g_m = 0; g_vga = 0; g_frame = 0;
    g_out = 0;
    return code;
}
