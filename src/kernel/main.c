/*
 * main.c - kernel entry.
 *
 * Boot, Multiboot2 tag walk, subsystem init, message loop. The loop is now
 * the one from every Win16 application ever written, which is the point: if
 * GetMessage, TranslateMessage and DispatchMessage do not compose the way
 * the SDK says, a real binary will not run against them either.
 */

#include "taskman.h"
#include "winsetup.h"
#include "install.h"
#include "dbwin.h"
#include "netview.h"
#include "netpub.h"
#include "printman.h"
#include "nedll.h"
#include "task.h"
#include "mci.h"
#include "mciavi.h"
#include "wing.h"
#include "winexec.h"
#include "mmio.h"
#include "olecli.h"
#include "toolhelp.h"
#include "lzexpand.h"
#include "ver.h"
#include "mmsys.h"
#include "midi.h"
#include "seq.h"
#include "riff.h"
#include "comm.h"
#include "types.h"
#include "serial.h"
#include "cpu.h"
#include "crypto.h"
#include "ttf.h"
#include "tfont.h"
#include "t1.h"
#include "image.h"
#include "deflate.h"
#include "pdf.h"
#include "prdc.h"
#include "mdns.h"
#include "gfx.h"
#include "fd.h"
#include "sock.h"
#include "poll.h"
#include "x509.h"
#include "fb.h"
#include "version.h"
#include "idt.h"
#include "timer.h"
#include "uart.h"
#include "ps2.h"
#include "usbhid.h"
#include "xhci.h"
#include "ehci.h"
#include "virtio_gpu.h"
#include "screenlog.h"
#include "splash.h"
#include "fwcfg.h"
#include "bootlog.h"
#include "event.h"
#include "keyboard.h"
#include "cursor.h"
#include "control.h"
#include "font.h"
#include "kalloc.h"
#include "mem.h"
#include "vm.h"
#include "addrspace.h"
#include "thread.h"
#include "iv3.h"
#include "rt21.h"
#include "win32.h"
#include "dialog.h"
#include "gdi.h"
#include "region.h"
#include "registry.h"
#include "metafile.h"
#include "atom.h"
#include "user.h"
#include "hook.h"
#include "progman.h"
#include "window.h"
#include "wintimer.h"
#include "icon.h"
#include "scroll.h"
#include "winhelp.h"
#include "dosprompt.h"
#include "seg.h"
#include "ldt.h"
#include "rtc.h"
#include "x86.h"
#include "opl.h"
#include "sb.h"
#include "mpu401.h"
#include "lpt.h"
#include "dosmouse.h"
#include "pci.h"
#include "snd.h"
#include "voice.h"
#include "dib.h"
#include "net.h"
#include "ntlm.h"
#include "smbfs.h"
#include "netbrowse.h"
#include "wifi_kern.h"
#include "blk.h"
#include "part.h"
#include "vfs.h"
#include "ab.h"
#include "update.h"
#include "imgdev.h"
#include "dosfs.h"
#include "dosint.h"
#include "ddeml16.h"
#include "clipboard.h"
#include "win16.h"
#include "win16kernel.h"
#include "neload.h"
#include "win16name.h"
#include "syscall.h"
#include "elf.h"
#include "acpi.h"
#include "smp.h"
#include "msi.h"
#include "klock.h"
#include "acpibridge.h"
#include "sysexit.h"
#include "errrep.h"
#include "pwl.h"
#include "logon.h"
#include "smbsrv.h"

#define MB2_BOOTLOADER_MAGIC 0x36D76289u

#define MB2_TAG_END          0
#define MB2_TAG_CMDLINE      1
#define MB2_TAG_BOOTLOADER   2
#define MB2_TAG_MODULE       3
#define MB2_TAG_MMAP         6
#define MB2_TAG_FRAMEBUFFER  8
#define MB2_TAG_ACPI_OLD     14
#define MB2_TAG_ACPI_NEW     15

struct mb2_tag {
    uint32_t type;
    uint32_t size;
};

struct mb2_tag_framebuffer {
    uint32_t type, size;
    uint64_t addr;
    uint32_t pitch, width, height;
    uint8_t  bpp, fb_type, reserved;
};

struct mb2_tag_string {
    uint32_t type, size;
    char     string[1];
};

/*
 * A boot module: how an NE reaches the kernel when there is no filesystem.
 * GRUB loads it alongside us and tells us where it landed, which is enough
 * to load from until milestone 8 has something to read a disk with.
 */
struct mb2_tag_module {
    uint32_t type, size;
    uint32_t mod_start, mod_end;
    char     cmdline[1];
};

/* Six and counting: two NE modules and four user programs. A module
   past this limit is silently not run, which looks exactly like a
   program that failed to print anything. */
/*
 * Raised to 32 in milestone 16, when the module list reached 19 and
 * quietly stopped loading the rest. That is the failure this constant
 * has caused before - the gotcha from 12.9 says a boot module past the
 * limit "looks exactly like a program that failed to print anything" -
 * and the cure both times was to notice the count rather than the
 * symptom. Thirty-two is not a considered number; it is far enough
 * above nineteen to stop the question recurring.
 *
 * **IT RECURRED IN 16.31, AND "FAR ENOUGH ABOVE" IS WHY.** Adding
 * SOUNDREC.EXE to the ISO made thirty-three modules, and the four that
 * fell off the end were helloexec.elf, the dynamic linker, hellow.exe
 * and sqlite.elf - so the POSIX process check simply stopped appearing
 * in the boot log, which is what this comment says the symptom looks
 * like. Sixty-four now, and **the overflow says so**, which is the
 * part the note above described and the code never did: a limit that
 * announces itself is a limit, and one that drops things quietly is a
 * countdown of a different shape.
 *
 * Ninety-six when the twelve Liberation faces arrived: forty-nine
 * modules became sixty-one, and the next application would have been
 * the one to find sixty-four.
 */
#define MAX_MODULES 96

static struct {
    const uint8_t *image;
    uint32_t       size;
    const char    *name;
} g_modules[MAX_MODULES];
static int g_nmodules;

static int name_ends_with(const char *name, const char *suffix)
{
    uint32_t n = 0, s = 0;

    if (!name) return 0;
    while (name[n]) n++;
    while (suffix[s]) s++;
    if (s > n) return 0;

    while (s) { if (name[--n] != suffix[--s]) return 0; }
    return 1;
}

const uint8_t *mod_image(const char *name, uint32_t *size)
{
    int i;

    for (i = 0; i < g_nmodules; i++) {
        const char *a = g_modules[i].name, *b = name;

        if (!a) continue;
        while (*a && *a == *b) { a++; b++; }
        if (*a || *b) continue;

        if (size) *size = g_modules[i].size;
        return g_modules[i].image;
    }

    return NULL;
}

void shell_init(void);

/*
 * The desktop has no window and no window procedure, so something has to
 * notice when it needs repainting. Doing it here, before the messages that
 * will paint the windows on top of it, is what keeps the painting order
 * back to front.
 */
/*
 * **THE STACK GUARD, AND WHY THERE IS ONE.**
 *
 * `boot.S` puts 512 bytes between `stack_bottom` and the direct map's
 * page directories, because those two were adjacent and nothing said
 * so: `pm_load` held the whole program group table as a local - thirty
 * kilobytes against a sixteen kilobyte stack - and ran down through the
 * stack into `boot_pd_dm`. Nothing failed at the time. The fault
 * arrived in `as_create`, much later and in another subsystem, when the
 * frame allocator handed out a page whose 2MB entry the overflow had
 * overwritten.
 *
 * This does not PREVENT an overflow. It makes the next one say so,
 * which is the whole difference: a page table quietly holding somebody
 * else's return address is the worst shape a bug can have here, and
 * every instrument this project has was pointed at the wrong subsystem
 * for most of a session because of it.
 *
 * **The compiler can see the cause before a boot can**, which is the
 * other half and the cheaper one: `-Wframe-larger-than` names every
 * function whose frame is too big for this stack. See "The stack that
 * ran into the page tables" for what it answered.
 */
#define GUARD_WORD 0x57494e333131475fULL    /* "WIN311G_" */

extern uint64_t stack_guard[];

#define GUARD_WORDS (512 / 8)

static void stack_guard_init(void)
{
    int i;

    for (i = 0; i < GUARD_WORDS; i++) stack_guard[i] = GUARD_WORD;
}

/*
 * Checked from the message loop, which is every pass of the thing that
 * runs for the life of the machine, and from the boot checks. A deep
 * overflow writes THROUGH this on its way to the page tables, so it is
 * caught even when the damage is much further down.
 */
void stack_guard_check(const char *where)
{
    int i;

    for (i = 0; i < GUARD_WORDS; i++) {
        if (stack_guard[i] == GUARD_WORD) continue;
        kprintf("\n*** the kernel stack overflowed: guard word %d at "
                "0x%016lx holds 0x%016lx, not 0x%016lx (%s)\n",
                i, (uint64_t)&stack_guard[i], stack_guard[i],
                (uint64_t)GUARD_WORD, where ? where : "?");
        kprintf("*** the next thing below it is the direct map's page "
                "directories; halting before they are used\n");
        for (;;) __asm__ volatile ("cli; hlt");
    }
}

/*
 * **AND ONE LINE SAYING IT IS INTACT**, because a check that is silent
 * when it passes makes a clean log prove nothing - which is the rule
 * 16.42 and 16.43 each paid for, in the direction where the absence of
 * a failure line was read as evidence. A boot that reaches here prints
 * the witness a harness can require; the message loop's call stays
 * silent, because it runs once per message.
 */
/*
 * **AND HOW DEEP IT ACTUALLY GOT, WHICH IS THE NUMBER THAT DECIDES
 * WHAT A FRAME MAY COST.**
 *
 * The guard answers one bit - did anything reach the bottom - and the
 * question a frame-size gate needs answered is the other one: how much
 * of the sixteen kilobytes is ever in use. That is measurable rather
 * than arguable, and summing the compiler's frame sizes is the arguable
 * version: it needs a guess about which chains are deepest, where
 * painting the stack and reading back the lowest word that was
 * disturbed needs none.
 *
 * `stack_paint` fills everything below the caller's own frame, so it
 * has to run early and cannot be called twice - whatever was on the
 * stack between the two calls would be painted over while still live.
 */
#define PAINT_WORD 0x57494e333131504eULL    /* "WIN311PN" */

extern uint64_t stack_bottom[], stack_top[];

static void stack_paint(void)
{
    uint64_t here = (uint64_t)&here;
    uint64_t *p;

    /* Leave this frame and a little room below it alone. */
    for (p = stack_bottom; (uint64_t)(p + 16) < here; p++) *p = PAINT_WORD;
}

/*
 * The deepest the stack has been since the paint, in bytes, or the
 * whole thing if the paint was overrun - which the guard would have
 * caught first, so the two answers bracket each other.
 */
static int stack_used(void)
{
    uint64_t *p;

    for (p = stack_bottom; p < stack_top; p++)
        if (*p != PAINT_WORD) break;
    return (int)((uint64_t)stack_top - (uint64_t)p);
}

static int g_stack_deepest;

static void stack_guard_report(const char *where)
{
    int used = stack_used();

    if (used > g_stack_deepest) g_stack_deepest = used;
    int total = (int)((uint64_t)stack_top - (uint64_t)stack_bottom);

    stack_guard_check(where);
    kprintf("stk: guard intact, %d of %d bytes of the boot stack used at "
            "its deepest (%s)\n", used, total, where);

    /*
     * **AND A NUMBER BECOMES A BUG REPORT AT A THRESHOLD**, which is
     * 16.39's rule for the DC cache: a figure nobody reads is a figure
     * that grows. Half is where it is set because the measured peak is
     * a fifth, so this cannot fire on anything the boot does today -
     * and `-Wframe-larger-than` in the Makefile cannot see a CHAIN of
     * affordable frames, which is the only thing that would get here.
     */
    if (used > total / 2)
        kprintf("stk: WARNING - more than half the boot stack is in use; "
                "the frame-size gate cannot see a chain, and this is "
                "what says there is one\n");
}

static void message_loop(void)
{
    MSG msg;

    kprintf("msg: entering message loop\n");
    ab_confirm();
    update_boot();
    install_boot();
    errrep_boot();
    splash_done();

    /* The live log has done its job once the shell is up: from here it
       is Ctrl+Alt+L, rather than painted over the desktop. */
    screenlog_live(0);
    bootlog_flush();

    /* The logon box, once the desktop can be seen: the splash holds the
       panel until splash_done, and a box drawn behind it waits unseen. */
    logon_boot();

    /*
     * **A PROGRAM STARTED BY THE HARNESS**, December 2026: the command
     * line in opt/mullion/autorun, run once the desktop is up, as File -
     * Run would. It is how tools/smoke.sh starts each program of a
     * library in a boot of its own, and it is asked only under a
     * hypervisor, as every opt/mullion switch is.
     */
    {
        static char cmd[160];

        if (fwcfg_str("opt/mullion/autorun", cmd, sizeof cmd) > 0 && cmd[0]) {
            int r;

            kprintf("autorun: \"%s\"\n", cmd);
            r = WinExec(cmd, SW_SHOWNORMAL);
            kprintf("autorun: WinExec answered %d\n", r);
        }
    }

    /*
     * What is waiting for the shell before it has asked for anything.
     * The first boot on real silicon closed Program Manager on this
     * loop's first pass with no input in the log, so the queue and the
     * hooks are said out loud here, once.
     */
    msgq_report("at the shell's start");
    hook_report("at the shell's start");

    /* Whatever the boot painted, before the first message arrives. */
    fb_present();

    /*
     * **THE SDK'S LOOP, AND NOTHING ELSE.**
     *
     * It used to paint the desktop, send WM_NCPAINT before every
     * WM_PAINT, move the pointer and present the framebuffer. Every one
     * of those is the SYSTEM's work rather than an application's - and
     * every one of them therefore stopped happening the moment a Win16
     * program pumped its own messages, which is three calls and nothing
     * else. They live inside those three calls now; see msgq.c.
     */
    for (;;) {
        if (!GetMessage(&msg, 0, 0, 0)) {
            kprintf("msg: WM_QUIT, code %d\n", (int)msg.wParam);
            break;
        }

        /* The first sixteen, which is where that boot went wrong, and
           few enough to cost nothing afterwards. */
        {
            static int seen;
            if (seen < 16) {
                seen++;
                kprintf("msg: shell got 0x%04x for window %u, wParam 0x%04x "
                        "lParam 0x%08x\n", (uint32_t)msg.message,
                        (uint32_t)msg.hwnd, (uint32_t)msg.wParam,
                        (uint32_t)msg.lParam);
            }
        }

        TranslateMessage(&msg);
        DispatchMessage(&msg);

        /*
         * The check is silent and runs every pass; the NUMBER is
         * printed only when it grows, because a deeper stack than
         * anything the boot reached is the thing worth knowing and a
         * line per message is an instrument slow enough to change what
         * it measures - 16.40's rule.
         */
        stack_guard_check("the message loop");
        if (stack_used() >= g_stack_deepest + 512) {
            g_stack_deepest = stack_used();
            kprintf("stk: %d bytes of the boot stack used at its "
                    "deepest (the message loop)\n", g_stack_deepest);
        }
    }
}

/*
 * Is the volume a program would write to one of ours? The same question
 * vfstest.c asks before it writes anything, answered the same way.
 */
static int writable_volume_is_ours(void)
{
    char c;

    for (c = 'C'; c <= 'Z'; c++) {
        struct vfs_mount *m = vfs_by_letter(c);

        if (!m) continue;
        if (m->read_only) return 0;

        return m->label[0] == 'W' && m->label[1] == 'I' &&
               m->label[2] == 'N' && m->label[3] == '3' &&
               m->label[4] == '1' && m->label[5] == '1';
    }

    return 0;
}

/*
 * Write out what DHCP learned, where a libc will look for it.
 *
 * This is what a DHCP client does on any system, and it is here for a
 * concrete reason: musl's resolver reads /etc/resolv.conf and nothing
 * else, so without this every getaddrinfo in every program that ever
 * runs here fails - and it fails by asking 127.0.0.1, which looks like
 * a broken resolver rather than a missing file.
 *
 * Gated on the volume being ours, on the same terms as every other
 * thing in this kernel that writes to a disk.
 */
static void write_resolv_conf(void)
{
    struct vfs_file *f;
    char line[64];
    uint32_t dns = net_dns();
    int at = 0;

    if (!dns || !writable_volume_is_ours()) return;

    {
        char letter = 0;
        char c;

        for (c = 'C'; c <= 'Z'; c++)
            if (vfs_by_letter(c)) { letter = c; break; }
        if (!letter) return;

        {
            char dir[8];

            dir[0] = letter; dir[1] = ':'; dir[2] = '\\';
            dir[3] = 'e'; dir[4] = 't'; dir[5] = 'c'; dir[6] = 0;
            vfs_mkdir(dir);            /* may already be there */
        }

        {
            char path[32];
            const char *tail = ":\\etc\\resolv.conf";
            int i;

            path[0] = letter;
            for (i = 0; tail[i]; i++) path[1 + i] = tail[i];
            path[1 + i] = 0;

            if (vfs_create(path, &f) != 0 || !f) return;
        }
    }

    {
        static const char pre[] = "nameserver ";
        int i;
        uint32_t part;

        for (i = 0; pre[i]; i++) line[at++] = pre[i];

        for (i = 3; i >= 0; i--) {
            part = (dns >> (i * 8)) & 0xFF;
            if (part >= 100) line[at++] = (char)('0' + part / 100);
            if (part >= 10)  line[at++] = (char)('0' + (part / 10) % 10);
            line[at++] = (char)('0' + part % 10);
            if (i) line[at++] = '.';
        }
        line[at++] = '\n';
    }

    vfs_write(f, line, (uint32_t)at);
    vfs_close(f);

    kprintf("net: wrote /etc/resolv.conf for the resolver\n");
}

/*
 * A module's name, matched whole. See the verdict chain below for what a
 * prefix cost.
 */
static int name_is(const char *name, const char *want)
{
    int i = 0;

    for (; name[i] && want[i]; i++)
        if (name[i] != want[i]) return 0;

    return name[i] == want[i];
}

/*
 * **A LADDER ON THE PANEL, FOR A HANG BEFORE THERE IS ANYTHING TO PAINT
 * WITH.** The sixth real boot went black on one build and booted on the
 * one before it, in debug mode as well - so it stopped before the live
 * log's first line, where nothing else can speak on a machine with no
 * serial port. The long-mode spike answered the same question with
 * colour stages; this is that, as a row of white squares along the
 * bottom of the screen, one per stage passed, written straight into the
 * framebuffer GRUB set up through the boot identity map. A photograph
 * says how far it got. Nothing here allocates, faults or waits.
 */
static volatile uint32_t *g_mark_fb;
static int g_log_screen;                /* `log=screen`: no splash */

/*
 * **A SELF-TEST BOOT, OR A NORMAL ONE.** Until November 2026 every boot
 * was a regression run: dozens of self-checks, forty Win16 programs and
 * ten POSIX ones started and stopped one after another, and fifteen
 * seconds waited out on TERMINAL.EXE - over a minute before the desktop,
 * none of it anything a person sitting at the machine wanted. So a
 * normal boot runs none of it. `test` on the command line - the boot
 * menu's self-test entries - or `opt/mullion/selftest` in QEMU's firmware
 * configuration, which is how the harnesses ask, makes it a self-test
 * boot that does everything every boot did before. The few checks that
 * run before the command line is read (the processor, the crypto
 * vectors, memory) run either way, being cheap and early.
 */
static int g_selftest;
static uint32_t g_mark_pitch, g_mark_w, g_mark_h;

static void mark_find(uint32_t magic, uint32_t mbi_addr)
{
    struct mb2_tag *t;

    if (magic != MB2_BOOTLOADER_MAGIC || (mbi_addr & 7)) return;
    for (t = (struct mb2_tag *)(uint64_t)(mbi_addr + 8); t->type != MB2_TAG_END;
         t = (struct mb2_tag *)((uint8_t *)t + ((t->size + 7) & ~7u))) {
        if (t->type == MB2_TAG_FRAMEBUFFER) {
            struct mb2_tag_framebuffer *f = (struct mb2_tag_framebuffer *)t;

            if ((f->addr >> 32) || f->bpp != 32 || f->height < 40) return;
            g_mark_fb    = (volatile uint32_t *)(uint64_t)f->addr;
            g_mark_pitch = f->pitch;
            g_mark_w     = f->width;
            g_mark_h     = f->height;
            return;
        }
    }
}

/* The splash's share of the boot: the first quarter is these stages, a
   mark at a time; the boot modules and user programs are the rest. */
#define MARK_LAST 36

static void mark(int n)
{
    uint32_t x0 = 8 + (uint32_t)n * 14, y0, x, y;

    splash_progress((uint32_t)n * 250 / MARK_LAST);
    if (splash_up()) return;            /* the ladder is for a black screen */
    if (!g_mark_fb || x0 + 10 > g_mark_w) return;
    y0 = g_mark_h - 18;
    for (y = y0; y < y0 + 10; y++)
        for (x = x0; x < x0 + 10; x++)
            *(volatile uint32_t *)((volatile uint8_t *)g_mark_fb +
                                   y * g_mark_pitch + x * 4) = 0x00FFFFFF;
}

/*
 * The second row, ABOVE the first: one small square per boot information
 * tag as the walk reaches it, coloured by what the tag is - and a green
 * one beside the display's square once fb_init has returned. The sixth
 * real boot stopped between stages 12 and 13, which is this walk and
 * nothing else; this says which tag, and whether fb_init came back. A
 * walk that never ends fills the row to the edge of the screen.
 */
#define TAG_WHITE   0x00FFFFFF          /* a module                  */
#define TAG_YELLOW  0x00FFFF00          /* the framebuffer           */
#define TAG_CYAN    0x0000FFFF          /* the command line          */
#define TAG_MAGENTA 0x00FF00FF          /* ACPI                      */
#define TAG_GREY    0x00808080          /* anything else             */
#define TAG_GREEN   0x0000FF00          /* fb_init returned          */

static int g_ntag;

void boot_tag(uint32_t colour)
{
    uint32_t x0 = 8 + (uint32_t)g_ntag++ * 8, y0, x, y;

    if (!g_mark_fb || x0 + 6 > g_mark_w) return;
    y0 = g_mark_h - 34;
    for (y = y0; y < y0 + 6; y++)
        for (x = x0; x < x0 + 6; x++)
            *(volatile uint32_t *)((volatile uint8_t *)g_mark_fb +
                                   y * g_mark_pitch + x * 4) = colour;
}

/* `nowatermark` on the boot line - see fb_set_stamp. */
static int g_no_stamp;

void kmain(uint32_t magic, uint32_t mbi_addr)
{
    struct mb2_tag *tag;
    int have_fb = 0;
    int mx, my;

    mark_find(magic, mbi_addr);
    mark(0);
    serial_init();
    kprintf("\n=== Mullion kernel starting ===\n");
    /* When, on the second line, so that a log read on another machine
       says at its top when it was made. The first line stays exactly as
       it was: sticktest.sh lines the stick's file up against the serial
       log from it. */
    {
        struct rtc_time t;

        rtc_probe(&t);
        if (t.valid)
            kprintf("date: %u-%02u-%02u %02u:%02u:%02u\n", (uint32_t)t.year,
                    (uint32_t)t.month, (uint32_t)t.day, (uint32_t)t.hour,
                    (uint32_t)t.minute, (uint32_t)t.second);
        else
            kprintf("date: the clock could not be read\n");
    }
    kprintf("%s\n", mullion_identity());
    mark(1);

    /* Before anything can overflow into it, and before anything that
       is still live sits below this frame. */
    stack_guard_init();
    stack_paint();
    mark(2);

    /* Before anything else could want a floating point register.
       Nothing in the kernel does, but everything built on it will. */
    cpu_init();
    mark(3);
    cpu_selftest();
    mark(4);
    crypto_selftest();
    ntlm_selftest();
    netbrowse_selftest();
    mark(5);
    x509_selftest();
    mark(6);

    if (magic != MB2_BOOTLOADER_MAGIC) {
        kprintf("bad multiboot2 magic 0x%08x, expected 0x%08x\n",
                magic, MB2_BOOTLOADER_MAGIC);
        goto park;
    }
    if (mbi_addr & 7) {
        kprintf("unaligned boot information at 0x%08x\n", mbi_addr);
        goto park;
    }

    kprintf("boot information at 0x%08x, %u bytes\n",
            mbi_addr, *(uint32_t *)(uint64_t)mbi_addr);

    /* Tags start after the 8-byte header and are each padded to 8 bytes. */
    /*
     * Physical memory, then the heap, then the framebuffer: a scaled
     * display needs a backbuffer to allocate, and fb_init is what decides
     * whether there is one. All of it before the tag walk that calls
     * fb_init, and mem_init walks the tags itself rather than depending
     * on that walk having happened.
     */
    mem_init(mbi_addr);
    mark(7);
    as_init();
    mark(8);
    kalloc_init();
    mark(9);
    mem_selftest();
    mark(10);
    vm_selftest();
    mark(11);
    as_selftest();
    mark(12);

    for (tag = (struct mb2_tag *)(uint64_t)(mbi_addr + 8);
         tag->type != MB2_TAG_END;
         tag = (struct mb2_tag *)((uint8_t *)tag + ((tag->size + 7) & ~7u))) {

        boot_tag(tag->type == MB2_TAG_MODULE      ? TAG_WHITE :
                 tag->type == MB2_TAG_FRAMEBUFFER ? TAG_YELLOW :
                 tag->type == MB2_TAG_CMDLINE     ? TAG_CYAN :
                 (tag->type == MB2_TAG_ACPI_OLD ||
                  tag->type == MB2_TAG_ACPI_NEW)  ? TAG_MAGENTA : TAG_GREY);

        switch (tag->type) {
        case MB2_TAG_BOOTLOADER:
            kprintf("loader: %s\n", ((struct mb2_tag_string *)tag)->string);
            break;

        case MB2_TAG_CMDLINE: {
            /*
             * `mode=WxH` is what the boot menu asked for. The firmware
             * has set it already under VBE or GOP, so it matters only
             * to a display driver that sets its own - see 14.5.
             */
            const char *s = ((struct mb2_tag_string *)tag)->string;
            const char *m;
            kprintf("cmdline: %s\n", s);
            for (m = s; *m; m++) {
                if (m[0] == 'm' && m[1] == 'o' && m[2] == 'd' &&
                    m[3] == 'e' && m[4] == '=' && (m == s || m[-1] == ' ')) {
                    uint32_t w = 0, h = 0;
                    m += 5;
                    while (*m >= '0' && *m <= '9') w = w * 10 + (uint32_t)(*m++ - '0');
                    if (*m == 'x') m++;
                    while (*m >= '0' && *m <= '9') h = h * 10 + (uint32_t)(*m++ - '0');
                    if (w && h) fb_request_mode(w, h);
                    break;
                }
            }

            /*
             * `log=screen` is the boot menu's debug entry: the log
             * painted as it is written and the stall watchdog armed,
             * for a machine with no serial port. `rw=all` lets a FAT
             * volume this project did not build be written to, which
             * is off otherwise since the first boot on real silicon.
             */
            for (m = s; *m; m++) {
                if (m != s && m[-1] != ' ') continue;
                if (m[0] == 'l' && m[1] == 'o' && m[2] == 'g' &&
                    m[3] == '=' && m[4] == 's' && m[5] == 'c') {
                    screenlog_live(1);
                    screenlog_watch(1);
                    g_log_screen = 1;
                }
                if (m[0] == 'r' && m[1] == 'w' && m[2] == '=' &&
                    m[3] == 'a' && m[4] == 'l' && m[5] == 'l')
                    vfs_set_foreign_writes(1);
                /* `grow=off`: the stick's C: left at the image's size -
                   see install_grow_stick. */
                if (m[0] == 'g' && m[1] == 'r' && m[2] == 'o' &&
                    m[3] == 'w' && m[4] == '=' && m[5] == 'o')
                    install_grow_disable();
                /* `hda=off`: the boot menu's way of asking whether a
                   machine that hangs, hangs in the sound driver. */
                if (m[0] == 'h' && m[1] == 'd' && m[2] == 'a' &&
                    m[3] == '=' && m[4] == 'o' && m[5] == 'f')
                    hda_disable();
                /* `msi=off`: every device on its legacy line, none on
                   MSI-X - see msi.c. */
                if (m[0] == 'm' && m[1] == 's' && m[2] == 'i' &&
                    m[3] == '=' && m[4] == 'o' && m[5] == 'f')
                    msi_disable();
                /* `smp=off`: the other processors left as the firmware
                   left them - see smp.c. */
                if (m[0] == 's' && m[1] == 'm' && m[2] == 'p' &&
                    m[3] == '=' && m[4] == 'o' && m[5] == 'f')
                    smp_disable();
                /* `acpi=off`: ACPICA not started, so the firmware keeps
                   the power button and the SCI - see glue/mullion.c. */
                if (m[0] == 'a' && m[1] == 'c' && m[2] == 'p' &&
                    m[3] == 'i' && m[4] == '=' && m[5] == 'o')
                    acpica_disable();
                /* `trace=NAME`: the dispatch trace armed on one Win16
                   module, which says every call it makes and what it
                   was answered - the instrument for a program that will
                   not run, on a machine as well as under QEMU. */
                if (m[0] == 't' && m[1] == 'r' && m[2] == 'a' &&
                    m[3] == 'c' && m[4] == 'e' && m[5] == '=') {
                    int k = 0;

                    while (m[6 + k] && m[6 + k] != ' ' &&
                           k < (int)sizeof g_trace_module - 1) {
                        g_trace_module[k] = m[6 + k];
                        k++;
                    }
                    g_trace_module[k] = 0;
                }
                /* `tracecalls=A,B`: only those calls traced. */
                if (m[0] == 't' && m[1] == 'r' && m[2] == 'a' &&
                    m[3] == 'c' && m[4] == 'e' && m[5] == 'c' &&
                    m[6] == 'a' && m[7] == 'l' && m[8] == 'l' &&
                    m[9] == 's' && m[10] == '=') {
                    int k = 0;

                    while (m[11 + k] && m[11 + k] != ' ' &&
                           k < (int)sizeof g_trace_calls - 1) {
                        g_trace_calls[k] = m[11 + k];
                        k++;
                    }
                    g_trace_calls[k] = 0;
                }
                /* `netdrop=N`: every Nth TCP segment with data thrown
                   away on the way out - see net_set_drop. */
                if (m[0] == 'n' && m[1] == 'e' && m[2] == 't' &&
                    m[3] == 'd' && m[4] == 'r' && m[5] == 'o' &&
                    m[6] == 'p' && m[7] == '=') {
                    const char *d = m + 8;
                    int every = 0;

                    for (; *d >= '0' && *d <= '9' && every < 100000; d++)
                        every = every * 10 + (*d - '0');
                    if (every > 1) net_set_drop(every);
                }
                /* `slot=A` or `slot=B`: which of the updatable stick's
                   two systems GRUB booted - see ab.h. */
                if (m[0] == 's' && m[1] == 'l' && m[2] == 'o' &&
                    m[3] == 't' && m[4] == '=')
                    ab_set_booted(m[5]);
                /* `sys=LABEL home=LABEL`: an installed disk's GRUB naming
                   its own system and C: volumes, so that a stick plugged
                   in beside it is not taken for them - see vfs.h. */
                if (m[0] == 's' && m[1] == 'y' && m[2] == 's' && m[3] == '=')
                    vfs_set_boot_labels(m + 4, 0);
                if (m[0] == 'h' && m[1] == 'o' && m[2] == 'm' &&
                    m[3] == 'e' && m[4] == '=')
                    vfs_set_boot_labels(0, m + 5);
                /* `nowatermark`: no build stamp in the corner - see
                   fb_set_stamp. */
                if (m[0] == 'n' && m[1] == 'o' && m[2] == 'w' &&
                    m[3] == 'a' && m[4] == 't' && m[5] == 'e')
                    g_no_stamp = 1;
                /* `wifimonitor` or `wifimonitor=N`: the Wi-Fi card as
                   a sniffer on channel N - see wifi_monitor_request. */
                if (m[0] == 'w' && m[1] == 'i' && m[2] == 'f' &&
                    m[3] == 'i' && m[4] == 'm' && m[5] == 'o' &&
                    m[6] == 'n' && m[7] == 'i' && m[8] == 't' &&
                    m[9] == 'o' && m[10] == 'r') {
                    const char *d = m + 11;
                    int chan = 0;

                    if (*d == '=')
                        for (d++; *d >= '0' && *d <= '9' && chan < 1000; d++)
                            chan = chan * 10 + (*d - '0');
                    wifi_monitor_request(chan);
                }
                /* `test`: a self-test boot - see g_selftest. */
                if (m[0] == 't' && m[1] == 'e' && m[2] == 's' &&
                    m[3] == 't' && (m[4] == 0 || m[4] == ' '))
                    g_selftest = 1;
            }
            break;
        }

        case MB2_TAG_MODULE: {
            struct mb2_tag_module *mod = (struct mb2_tag_module *)tag;

            kprintf("module: %s at 0x%08x, %u bytes\n",
                    mod->cmdline, mod->mod_start,
                    mod->mod_end - mod->mod_start);
            if (g_nmodules < MAX_MODULES) {
                g_modules[g_nmodules].image =
                    (const uint8_t *)(uint64_t)mod->mod_start;
                g_modules[g_nmodules].size = mod->mod_end - mod->mod_start;
                g_modules[g_nmodules].name = mod->cmdline;
                g_nmodules++;
            } else {
                kprintf("module: %s DROPPED, all %d slots are in use\n",
                        mod->cmdline, MAX_MODULES);
            }
            break;
        }

        case MB2_TAG_FRAMEBUFFER: {
            struct mb2_tag_framebuffer *f = (struct mb2_tag_framebuffer *)tag;
            /* The address is 64-bit in the spec. We are 32-bit only, so
               anything above 4GB is a configuration we cannot serve. */
            if (f->addr >> 32) {
                kprintf("framebuffer above 4GB, unreachable from 32-bit\n");
                break;
            }
            have_fb = (fb_init((uint32_t)f->addr, f->pitch,
                               f->width, f->height, f->bpp) == 0);
            boot_tag(TAG_GREEN);
            /* The firmware's panel and nothing else: virtio-gpu's backing
               is the kernel's own memory, whose 2MB pages it shares. */
            if (have_fb) {
                int n = vm_write_combine(f->addr,
                                         (uint64_t)f->pitch * f->height);
                if (n > 0)
                    kprintf("fb: the panel is write-combining, %d 2MB "
                            "pages\n", n);
            }
            break;
        }

        /* GRUB's copy of the RSDP, which is how Exit Windows finds its
           way to the power switch - see acpi.c. The newer one wins. */
        case MB2_TAG_ACPI_OLD:
        case MB2_TAG_ACPI_NEW:
            acpi_set_rsdp((const uint8_t *)tag + 8, tag->size - 8);
            break;

        default:
            break;
        }
    }

    mark(13);
    if (!g_selftest && fwcfg_flag("opt/mullion/selftest")) g_selftest = 1;
    /* And the same door for `netdrop=N`, which a harness cannot put on
       the boot line GRUB reads from the ISO. */
    {
        int every = fwcfg_int("opt/mullion/netdrop");

        if (every > 1) net_set_drop(every);
    }
    /* And `trace=NAME` the same way. */
    if (!g_trace_module[0])
        fwcfg_str("opt/mullion/trace", g_trace_module, sizeof g_trace_module);
    if (!g_trace_calls[0])
        fwcfg_str("opt/mullion/tracecalls", g_trace_calls, sizeof g_trace_calls);
    /* And `watch=MODULE:OFFSET`, a word of that module's DGROUP watched
       for writes - the hexadecimal offset after the colon. */
    {
        char w[32];

        w[0] = 0;
        fwcfg_str("opt/mullion/watch", w, sizeof w);
        if (w[0]) {
            int k = 0, off = 0;

            while (w[k] && w[k] != ':' && k < (int)sizeof g_watch_module - 1) {
                g_watch_module[k] = w[k];
                k++;
            }
            g_watch_module[k] = 0;
            while (w[k] && w[k] != ':') k++;
            if (w[k] == ':') k++;
            for (; w[k]; k++) {
                char c = w[k];
                int v = c >= '0' && c <= '9' ? c - '0'
                      : c >= 'a' && c <= 'f' ? c - 'a' + 10
                      : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
                if (v < 0) break;
                off = off * 16 + v;
            }
            if (g_watch_module[0] == '*') {
                uint32_t lin = 0;
                int j;

                for (j = 0; w[j] && w[j] != ':'; j++) ;
                for (j++; w[j]; j++) {
                    char c = w[j];
                    int v = c >= '0' && c <= '9' ? c - '0'
                          : c >= 'a' && c <= 'f' ? c - 'a' + 10
                          : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
                    if (v < 0) break;
                    lin = lin * 16 + (uint32_t)v;
                }
                g_watch_module[0] = 0;
                w16_watch_linear(lin);
            } else
                g_watch_off = (WORD)off;
        }
    }
    /* `trace=!NAME` is the quiet trace: only the calls that answered
       zero or an error, which is what a long-running program needs. */
    if (g_trace_module[0] == '!') {
        int k;

        for (k = 0; g_trace_module[k]; k++)
            g_trace_module[k] = g_trace_module[k + 1];
        g_trace_quiet = 1;
    }
    if (g_trace_module[0])
        kprintf("boot: tracing %s call the module \"%s\" makes\n",
                g_trace_quiet ? "each failing" : "every", g_trace_module);
    kprintf(g_selftest ? "boot: a self-test boot - every check and every "
                         "boot module runs\n"
                       : "boot: a normal boot - no self-checks and no boot "
                         "programs; the menu's self-test entry runs them\n");
    if (!have_fb) {
        kprintf("no usable framebuffer, nothing to paint\n");
        goto park;
    }
    /* Which build this is, in the corner of every photograph of it. */
    if (!g_no_stamp) fb_set_stamp(mullion_identity());
    /* Mullion's splash, unless the screen is the log - see splash.c. */
    if (!g_log_screen) splash_show();

    /*
     * Storage before anything that might want to load from it. The scan
     * is bounded and refuses what it cannot make sense of, so a machine
     * with no disk, or with a damaged table, boots to the desktop anyway.
     */
    rtc_init();
    mark(14);
    acpi_init();
    mark(15);
    /* Before any driver that has to be found rather than assumed.
       ata.c is the one exception and only because IDE has fixed legacy
       ports; everything after it is discovered here. */
    pci_init();
    mark(16);

    /* A virtio display replaces the firmware's framebuffer here, before
       anything has been drawn - every size above this line came from
       the boot mode, and everything below it asks fb_width(). */
    virtio_gpu_init();
    mark(17);

    blk_init();
    ata_init();
    mark(18);
    ahci_init();
    mark(19);
    nvme_init();
    mark(20);

    /*
     * USB here, among the disks, because a USB STICK is one - the one
     * the machine booted from, which carries the MULLIONLOG partition the
     * debug log is written to - and its partitions have to be registered
     * before the scan below looks for them. Which volume is C: is not
     * the order any more: it is whichever of ours holds \MULLION, which
     * on a real machine is the stick. See vfs.c.
     *
     * And long before PS/2, for the reason it was moved ahead of it in
     * the first place: until a USB controller is taken off the firmware,
     * the firmware's SMI handler is emulating an 8042 on ports 0x60 and
     * 0x64 for the sake of a USB keyboard - so a PS/2 setup done before
     * the handoff talks to the emulation, and the handoff then hands the
     * real controller back in whatever state the emulation left it. The
     * first real machine reached the desktop with IRQ 1 and IRQ 12
     * counted zero times; Linux does the handoff during PCI enumeration
     * for exactly this reason.
     *
     * Enumeration waits for each answer in turn with interrupts still
     * off, and the timer only drains a ring once it says it is ready.
     */
    xhci_init();
    mark(21);
    /* EHCI second, because on Intel's 7 to 9 series the xHCI driver
       routes the shared USB 2 ports to itself, and EHCI is then left
       with what it still owns - which on a 6 series is everything. */
    ehci_init();
    mark(22);

    part_scan_all();
    mark(23);
    vfs_init();
    dosfs_init();
    install_grow_stick();
    mark(24);
    if (g_selftest) { vfs_selftest(); exfat_selftest(); ab_selftest(); update_selftest(); }
    if (g_selftest) { img_selftest(); img_big_selftest(); }
    mark(25);

    /* After the storage check, which writes test files to every volume
       labelled MULLION - the log volume among them - and removes them. */
    bootlog_init();
    mark(26);

    gdt_init();
    klock_init();
    ldt_init();
    if (g_selftest) {
        ldt_selftest();
        ldt_guard_selftest();
    }
    font_init();
    gdi_init();
    wm_init();
    /*
     * **THE CURSOR SHAPES COME BEFORE THE CLASSES THAT NAME ONE.**
     * `user_init` registers EDIT, which asks for IDC_IBEAM, and a class
     * stores the HCURSOR it is given rather than looking one up later -
     * so building the shapes afterwards registers a class with no
     * cursor and nothing says so.
     *
     * That is 16.34's ordering trap one level along: there it was
     * `LoadCursor` running before `cursor_init` had made the arrow, and
     * the answer was to build the shapes beside `icon_init` rather than
     * with the save-under. `icon_init` still has to come first, because
     * the two drawn icons have fixed handles and are only the first two
     * objects if nothing allocates ahead of them.
     */
    icon_init();
    cursor_shapes_init();
    user_init();
    msgq_init();
    menu_init();
    scroll_init();
    winhelp_init();
    dosprompt_init();
    winsetup_init();
    install_init();
    dbwin_init();
    netview_init();
    printman_init();
    mark(27);

    /* Interrupt plumbing before the devices that raise them, and the
       devices before the queue is allowed to fill. */
    idt_init();
    event_init();
    kbd_init();
    timer_init();
    mark(28);

    /* Sound after the interrupt plumbing, because the card refills its
       buffers from an interrupt and nothing else. */
    snd_init();
    voice_init();
    wave_init();
    midi_init();

    /* And the dispatcher over it. What it says at boot is whether the
       disk claims `.WAV` for this device, because that lookup is where
       MPLAYER's own failure would start. */
    mark(29);
    mci_init();
    net_init();
    /* Every driver that takes a PCI line has claimed it by now, except
       the Wi-Fi card's, which claims its own later - so the rest are
       switched off before they can hold a shared line up. */
    pci_quiet_unclaimed();
    mark(30);

    /* The serial ports, which are hardware like any of the above and
       are here for the same reason: the receive path is an interrupt.
       COM1 is not driven - see uart.c, where that is a decision. */
    uart_init();
    comm_init();

    mark(31);
    win16_init();
    w16_kernel_init();
    if (g_selftest) {
        win16_selftest();
        global_selftest();
        ddeml_selftest();
        dib_selftest();
    }
    mark(32);

    /*
     * The registration database, which needs the VFS above it and has
     * to be there before the first module runs - a program registers
     * itself during startup, so a registry loaded afterwards would
     * throw away what the boot modules put in it.
     */
    reg_init();
    if (g_selftest) reg_selftest();

    /* Drag and drop, which nothing at a boot can exercise from the
       16-bit side because nothing here drags. See win16shell.c. */
    if (g_selftest) { extern void drop_selftest(void); drop_selftest(); }

    /*
     * Load and run every NE GRUB handed us.
     *
     * Each one returns a number that can only be right if the whole path
     * worked, so the expected value is carried alongside the module rather
     * than checked by eye:
     *
     *   HELLO   371, from our own generator. TESTADD(100,200) is 300,
     *           TESTADD(300,44) is 344, plus 27 characters of message. Both
     *           additions come through one chained fixup.
     *   HELLOW  1146, from Open Watcom. TESTADD(100,1000) is 1100, plus 22
     *           characters of message is 1122, plus TESTLONG(7) doubled is
     *           1136, plus the major version 3 is 1139, plus the seven
     *           characters it read out of C:\HELLO.TXT with the file API.
     *           That last seven is milestone 11 in one number: a module
     *           built by a toolchain that never heard of us, opening a
     *           file on a FAT volume through the calls a 1993 program
     *           would have used. With no disk attached there is nothing
     *           to open, and the expected value is 1139 again.
     */
    if (!g_selftest) {
        /* A normal boot: the modules are loaded and wait to be started. */
    } else if (g_nmodules == 0) {
        kprintf("ne: no boot modules, nothing to load\n");
    } else {
        static struct ne_module mod;
        int i, tid, told;

        for (i = 0; i < g_nmodules; i++) {
            splash_progress(250 + (uint32_t)i * 550 / (uint32_t)g_nmodules);
            /* An ELF is a 64-bit user program and needs threads to run
               in, so it waits until after the scheduler starts. */
            if (g_modules[i].size >= 4 &&
                g_modules[i].image[0] == 0x7F &&
                g_modules[i].image[1] == 'E') continue;

            /*
             * **A LIBRARY IS NOT A PROGRAM**, and it is here to be found
             * rather than started: `nedll.c` loads it when something
             * imports from it, and its entry point is LibMain, which
             * takes four arguments and runs on its caller's stack.
             *
             * That is 12.21's rule for the dynamic linker arriving on the
             * other half of the project - "only a module named like a
             * program should be run as one" - and the name is the right
             * test HERE, where the question is what to start, even
             * though the loader itself decides what a library is from
             * the header.
             */
            if (name_ends_with(g_modules[i].name, ".dll")) continue;

            /* A Win32 program, which is Win32s's rather than the NE
               loader's - see win32.c. */
            if (win32_is_pe(g_modules[i].image, g_modules[i].size)) {
                win32_boot_check(g_modules[i].image, g_modules[i].size,
                                 g_modules[i].name);
                continue;
            }

            /*
             * EVERY MODULE IS SURVEYED, whether or not it can run.
             * What it asked for and did not get is the measurement
             * this project had never taken: until milestone 16 every Win16
             * module here was built against entry points we chose
             * ourselves, so the list of missing API was a guess from
             * documentation rather than a number off a boot log.
             */
            win16_reset_missing();

            /*
             * A task of its own, from before the load: a library its
             * imports bring in is recorded as that task's, and goes when
             * it does. Run on the shell's context, one after another, as
             * every boot module always has been - see task.h.
             */
            tid = task_alloc(g_modules[i].name);
            told = task_set(tid);

            if (ne_load(&mod, g_modules[i].image, g_modules[i].size) != 0) {
                win16_report(g_modules[i].name);
                ne_dll_task_ended(tid);
                task_set(told);
                task_free(tid);
                continue;
            }

            if (win16_missing_count()) {
                /*
                 * Loaded, surveyed, and NOT RUN. A segment with an
                 * unwritten fixup in it is a far call to nothing, and
                 * the report is worth more than the crash.
                 */
                win16_report(g_modules[i].name);
                kprintf("ne: \"%s\" not run: %d entry points short\n",
                        g_modules[i].name, win16_missing_count());
                ne_dll_task_ended(tid);
                task_set(told);
                task_free(tid);
                continue;
            }

            win16_report(g_modules[i].name);

            {
                DWORD r;

                /*
                 * **A REAL WINDOWS APPLICATION DOES NOT RETURN**, and
                 * that is not a problem to work around so much as the
                 * shape of the thing: WinMain creates a window and then
                 * pumps messages until somebody closes it. Nobody is
                 * here to close it, so the boot would stop at the first
                 * one and never reach the rest of its own checks.
                 *
                 * So the quit is posted BEFORE the program starts. It
                 * runs its whole startup - InitTask, the class, the
                 * window, ShowWindow and UpdateWindow, which reaches
                 * its own window procedure and paints - and then the
                 * first time it asks for a message it is told to stop.
                 *
                 * The code is distinctive on purpose. WinMain ends
                 * `return msg.wParam`, so a program that really ran its
                 * message loop hands this number back, and one that
                 * exited early for some other reason cannot.
                 */
                PostQuitMessage(0x5A);
                /*
                 * And a bound behind it, because the quit is a REQUEST
                 * that a program is entitled to ignore. TERMINAL.EXE
                 * polls with PeekMessage and its loop ends when its
                 * window closes, so a quit is dispatched and nothing
                 * happens - and without this the boot never reaches the
                 * shell. Fifteen seconds is far longer than any startup
                 * here and short enough that a stuck module is a delay
                 * rather than a hang.
                 */
                win16_deadline(15000);
                r = ne_run(&mod, tid);
                win16_deadline(0);
                msgq_clear_quit();
                win_task_ended(tid);
                ne_unload(&mod);
                task_set(told);
                task_free(tid);
                WORD got = (WORD)(r & 0xFFFF);
                WORD want = 0;
                DWORD want32 = 0;

                kprintf("ne: \"%s\" returned DX:AX = 0x%04x:0x%04x\n",
                        mod.name, (r >> 16) & 0xFFFF, (uint32_t)got);

                /*
                 * HELLOW reads seven bytes off C: when there is a C: to
                 * read, and cannot when there is not. The expected value
                 * follows, rather than the check failing on a machine
                 * with no disk: what is being asserted is that the module
                 * did everything available to it.
                 */
                /*
                 * A MODULE NOBODY WROTE AN EXPECTATION FOR GETS NO
                 * VERDICT. The chain below used to end in HELLO's 627,
                 * so the first shipped application to run was reported
                 * as WRONG for returning its own perfectly correct exit
                 * code - a red line against working code, which is the
                 * kind of noise that gets a check ignored.
                 */
                /*
                 * **MATCHED BY WHOLE NAME, NOT BY PREFIX.** This chain
                 * tested two or three characters until WINVER.EXE
                 * arrived and collided with WINAPP on "WI" - so the
                 * first pure-dialog application to run on this kernel
                 * was reported WRONG for returning its own correct exit
                 * code, against an expectation written for a different
                 * program. That is the same failure the note above
                 * describes, produced by the code the note is attached
                 * to, and a prefix is what made it possible.
                 */
                if (name_is(mod.name, "CLOCK"))
                    want = 0x5A;        /* quit the same way WINAPP does */
                else if (name_is(mod.name, "WINAPP"))
                    /*
                     * An ordinary Windows application built with the
                     * vendor's own runtime. 0x5A is the quit code posted
                     * above: WinMain returns it, the C runtime hands it
                     * to DOS Exit, and it comes back as the task's exit
                     * status. One byte, because that is all a DOS exit
                     * code ever was.
                     */
                    want = 0x5A;
                else if (name_is(mod.name, "WINVER"))
                    /*
                     * **WINVER GETS NO EXPECTED EXIT CODE, DELIBERATELY.**
                     *
                     * What it proves is not a number. It is a pure
                     * dialog - no window class, no message loop, no GDI -
                     * so the evidence is the line above it in the log:
                     *
                     *   dlg: DIALOG 100 "Windows for Workgroups",
                     *        4 controls, modal
                     *
                     * A dialog built by MICROSOFT, out of a template
                     * Microsoft's own resource compiler wrote in 1993,
                     * parsed here. An exit code cannot say that, and
                     * inventing one to check would be checking the
                     * harness rather than the program: the quit posted
                     * above is what ends its dialog.
                     */
                    { kprintf("ne: %s ran its dialog, no exit code to "
                              "check\n", mod.name); continue; }
                else if (name_is(mod.name, "APITEST"))
                    /*
                     * APITEST. Thirty-two checks, one bit each, so a
                     * full pass is every bit in a DWORD - and a partial
                     * pass says WHICH check failed rather than only that
                     * something did. It outgrew a word when 16.2 added
                     * the local heap, so this is compared across DX:AX,
                     * and 16.8 took the last bit there was.
                     *
                     * The top bit is the whole dialog manager: a
                     * template parsed out of the module's own resources,
                     * three controls created from it, a 16-bit dialog
                     * procedure entered from our modal loop, and the
                     * value it ended with carried back out.
                     */
                    want32 = 0xFFFFFFFFul;
                else if (name_is(mod.name, "HELLOW"))
                    want = vfs_by_letter('C') ? 1146 : 1139;
                else if (name_is(mod.name, "HELLO"))
                    want = 32043;      /* 627, plus the coprocessor's 31416 */
                else {
                    kprintf("ne: %s ran, no expected value\n", mod.name);
                    continue;
                }

                if (want32) {
                    if (r == want32)
                        kprintf("ne: %s OK\n", mod.name);
                    else
                        kprintf("ne: %s WRONG, expected 0x%08x\n",
                                mod.name, want32);
                } else if (got == want) {
                    kprintf("ne: %s OK\n", mod.name);
                } else {
                    kprintf("ne: %s WRONG, expected %u\n",
                            mod.name, (uint32_t)want);
                }
            }
        }
    }

    /* The USB controllers were brought up with the disks, above, which
       is what keeps the firmware's 8042 emulation out of this. */
    mark(33);
    if (g_selftest) usbhid_selftest();

    if (ps2_init() < 0)
        kprintf("ps2: input unavailable, the loop will only tick\n");
    mark(34);

    ps2_mouse_pos(&mx, &my);
    cursor_init(mx, my);

    bootlog_flush();            /* the boot modules, before the shell */
    mark(35);
    shell_init();
    mark(36);

    /* The desktop and the windows paint from the loop, so the pointer goes
       on last and sits on top of a finished screen. */
    wm_paint_desktop_if_dirty();
    cursor_show();

    __asm__ volatile ("sti");
    kprintf("interrupts enabled\n");

    /*
     * The scheduler last, and only once interrupts are on: it needs the
     * timer to preempt with. Thread 0 is whatever is already running, so
     * there is nothing to start - only a slot for it to be saved into
     * when it first gives the processor up.
     */
    /* The other processors, SMP stage 1: started and halted. With
       interrupts on, because the waits between the IPIs are timed. */
    smp_init();
    if (g_selftest) { smp_selftest(); klock_selftest(); msi_selftest(); }

    sched_init();

    /* Milestone 40: ACPICA at every boot - the tables loaded, ACPI mode,
       the SCI, the power button - after the scheduler, because deferred
       work has a thread of its own. `acpi=off` leaves it all alone. */
    acpica_init();
    if (g_selftest) acpica_selftest();

    /* The I2C touchpads, which ACPI names (milestone 40). */
    touchpad_init();
    if (g_selftest) { touchpad_selftest(); wk_file_selftest(); netpub_selftest(); }
    /* a share a harness asked for, on any boot: tools/netpubtest.sh boots
       normally, its network having nothing for the self-checks to reach */
    smbsrv_boot();
    if (g_selftest) taskman_selftest();     /* the Task List, 41 */
    if (g_selftest) sched_selftest();

    /*
     * Wi-Fi, on a thread of its own: it reads its card's firmware off
     * the volumes, which are mounted by now, and nothing on the boot
     * path waits for it to find or join a network. A machine with no
     * card it drives says so in one line.
     */
    wifi_start();

    /*
     * The font. It arrives as a boot module like the executables do,
     * and is recognised by its own header rather than by its name -
     * the name is whatever grub.cfg said, and a check that depends on
     * that is a check that breaks when the Makefile is tidied.
     *
     * **BUT THERE ARE THIRTEEN FONTS NOW**, and the reference data in
     * ttftest_gen.c is DejaVu's - so the first TrueType header is
     * whichever face GRUB loaded first, and a Liberation face checked
     * against DejaVu's numbers fails for a reason that has nothing to do
     * with the parser. DejaVu by name, and the header only when the name
     * is not there.
     */
    if (g_selftest) {
        {
            uint32_t font_len = 0;
            const uint8_t *font = mod_image("DejaVuSans.ttf", &font_len);
            int i;

            for (i = 0; !font && i < g_nmodules; i++) {
                const uint8_t *p = g_modules[i].image;

                if (g_modules[i].size < 12) continue;
                if (p[0] == 0 && p[1] == 1 && p[2] == 0 && p[3] == 0) {
                    font = p;
                    font_len = g_modules[i].size;
                    break;
                }
            }

            ttf_selftest(font, font_len);
        }
        splash_progress(820);
        tfont_selftest();
        t1_selftest();

        image_selftest();
        deflate_selftest();
        pdf_selftest();
        prdc_selftest();
        mdns_selftest();
        gfx_selftest();
        rgn_selftest();
        scroll_selftest();
        flood_selftest();
        just_selftest();
        dt_selftest();
        dlg_marks_selftest();
        iv3_selftest();
        rt21_selftest();
        rr_selftest();
        dos_dir_selftest();
        rtc_selftest();
        x86_selftest();
        opl_selftest();
        sb_selftest();
        mpu_selftest();
        lpt_selftest();
        dosmouse_selftest();
        kbd_selftest();
        scrolldc_selftest();
        dc_hidden_selftest();
        cursor_selftest();
        wm_size_selftest();
        wm_drag_selftest();
        focus_selftest();
        ed_wrap_selftest();
        obm_selftest();
        event_peek_selftest();
        menu_selftest();
        menu_key_selftest();
        menu_cascade_selftest();
        dc_above_selftest();
        msg_paint_selftest();
        pm_format_selftest();
        lb_geom_selftest();
        lb_multi_selftest();
        ed_clip_selftest();
        clip_selftest();
        win_timer_selftest();
        stack_guard_report("the boot checks");
        kprintf("usr: %d of %d menus in use at the deepest\n",
                menu_peak(), menu_count());
        /*
         * And the directory searches, on the same terms: 17.1 made the menu
         * table report its peak because a fixed table sized by taste is a
         * countdown that fails three subsystems away, and 17.6 added a
         * second such table. A number printed every boot is what turns one
         * into a measurement before it turns into a bug.
         */
        kprintf("dos: %d of %d directory searches open at the deepest\n",
                dos_search_peak(), dos_search_count());
        dc_report();

        /*
         * The metafile, which is checked the only way a recording CAN be:
         * the same calls drawn directly and drawn through one, compared
         * pixel for pixel. See meta_selftest.
         */
        meta_selftest();

        /* And the atoms, which are the second subsystem on the list after
           16.23 and cost a table and a hash. */
        atom_selftest();

        /*
         * The serial port, checked through the chip's OWN loopback, which
         * is what makes a port with nothing plugged into it answerable:
         * the shift registers, the divisor, the FIFO and the interrupts
         * all run and only the wire is missing.
         */
        uart_selftest();

        /* And the API over it, which is a different question: the driver
           moves bytes and this decides what a 1993 program is told about
           them. */
        comm_selftest();

        /* The sound check needs to sleep, so it waits for the scheduler.
           The voice queue's does too, and for a second reason: it has to
           watch the queue DRAIN, which takes as long as the notes last. */
        snd_selftest();
        voice_selftest();

        /*
         * And the waveform device over the same mixer, which has to watch a
         * queue drain for the same reason - and one more: the buffer it
         * hands over is a 16-bit program's own memory, so the check
         * allocates a real Win16 segment and reaches it the way a program
         * would.
         */
        wave_selftest();
        midi_selftest();
        seq_selftest();

        /*
         * The reader first and the dispatcher after it, because the second
         * is built on the first: riff.c has no VFS, no handles and no MCI
         * in it, which is what lets it be handed a fabricated file and
         * checked against arithmetic - the same reason region.c was kept
         * free of GDI in 16.22.
         */
        riff_selftest();
        mciavi_selftest();
        wing_selftest();
        mci_selftest();
        mci_seq_selftest();

        /*
         * And MMSYSTEM's chunked I/O, which is checked on a MEMORY file
         * because that is the half a program can see: no volume, no
         * filename and nothing on a disk, so it runs on a machine with no
         * storage at all.
         */
        mmio_selftest();

        /*
         * And the OLE client, which is the arithmetic half: the documents,
         * the object table, the clipboard path and the refusals. The two
         * vtables are apitest's half, because only a 16-bit module can
         * supply one - see the note at the head of olecli.c.
         */
        olecli_selftest();
        toolhelp_selftest();
        lz_selftest();
        ver_selftest();
        errrep_selftest();
        pwl_selftest();
        pwl_disktest();
    }

    /* TCP keeps a thread for its retransmission timer, so it cannot be
       started until there is a scheduler to keep it in. */
    tcp_init();

    /* The network check sleeps waiting for replies, so it too waits for
       the scheduler. It is also the first check that depends on
       something outside this machine agreeing with it. */
    if (g_selftest) {
        tcp_orphan_selftest();
        net_selftest();
        smb_selftest();
    }
    else net_dhcp_background();
    write_resolv_conf();

    /*
     * The 64-bit user programs, last of all: they need an address space,
     * a thread to run in and a scheduler to yield to, and none of that
     * exists until here. This is the first code in the project that is
     * neither the kernel nor 16-bit.
     */
    {
        int i;

        syscall_init();
        fd_boot();
        sock_boot();
        poll_boot();

        for (i = 0; g_selftest && i < g_nmodules; i++) {
            splash_progress(850 + (uint32_t)i * 140 / (uint32_t)g_nmodules);
            if (g_modules[i].size < 4) continue;
            if (g_modules[i].image[0] != 0x7F ||
                g_modules[i].image[1] != 'E') continue;

            /*
             * ONLY A MODULE NAMED LIKE A PROGRAM IS RUN AS ONE. The
             * dynamic linker is an ELF too and arrives the same way, as
             * a resource for the loader rather than as something to
             * start - and running it would print its own usage message
             * and report a failure that is not one.
             */
            if (!name_ends_with(g_modules[i].name, ".elf")) continue;

            /*
             * THE FILE CHECK WRITES TO A DISK, so it runs only on a
             * volume this project built - exactly the rule 12.4 set for
             * the storage self-check, and for the same reason: this
             * kernel is meant to boot on a real machine with the
             * machine's own disks attached, and a check that creates
             * files on a stranger's filesystem at every boot is a
             * check that should not exist. The label is the test
             * because it is narrow enough not to be passed by
             * accident.
             */
            if (g_modules[i].name && g_modules[i].name[0] == 'h' &&
                g_modules[i].name[1] == 'e' && g_modules[i].name[2] == 'l' &&
                g_modules[i].name[3] == 'l' && g_modules[i].name[4] == 'o' &&
                g_modules[i].name[5] == 'f' && !writable_volume_is_ours()) {
                kprintf("file: no volume of ours to write to, check "
                        "skipped\n");
                continue;
            }

            /*
             * Each program is measured separately: what it wanted that
             * this kernel does not have is the whole subject of
             * milestone 12.15, and one combined tally at the end would
             * say nothing about which program needed what.
             */
            syscall_reset_missing();

            if (uproc_run(g_modules[i].name, g_modules[i].image,
                          g_modules[i].size) == 0 &&
                syscall_last_exit() == 42)
                kprintf("elf: %s OK\n", g_modules[i].name);
            else
                kprintf("elf: %s exit was %d\n",
                        g_modules[i].name, syscall_last_exit());

            syscall_report(g_modules[i].name);
        }
    }

    if (g_selftest) { klock_report(); smp_tlb_report(); }

    message_loop();

park:
    for (;;) __asm__ volatile ("hlt");
}
