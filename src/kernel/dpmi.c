/*
 * dpmi.c - being the DOS extender, so that a DOS/4GW program runs natively.
 *
 * Milestone 18.3. "DOS programs" in CLAUDE.md recorded the way out before
 * it was taken: a 32-bit extender's program is protected-mode code, which
 * long mode's compatibility sub-mode runs natively - so rather than run
 * the extender a game was bound to, which starts in real mode, recognise
 * the bound program, load its LE payload directly and BE the extender.
 * 18.2 measured that the 32-bit half of the catalogue it read is one
 * extender, DOS/4GW, over one format, Watcom's LE.
 *
 * **WHAT THE PROGRAM IS GIVEN**
 *
 * One region of low memory, which is its whole address space: address 0
 * of the program is `g_base` in the kernel's identity map. Its two flat
 * selectors - 32-bit code and data, base `g_base`, limit the region -
 * are what confine it, which is decision 1's rule unchanged: paging is
 * not the protection layer here, segmentation is.
 *
 *     0x000000  the first megabyte, standing for conventional memory: the
 *               PSP, the environment, the DOS memory DPMI 0100h hands
 *               out, and 0xA0000 for the video memory a game writes
 *     0x100000  the program's objects, each at its link base above this
 *     ...       the heap DPMI 0501h hands out, to the end of the region
 *
 * DOS/4GW promised a program that linear addresses below a megabyte are
 * the real ones, and DOOM writes its screen at 0xA0000 for that reason.
 * Here they are the region's; the program cannot tell, because every
 * base it is ever told - DPMI 0006h - is reported relative to the region.
 *
 * **HOW IT GETS HERE**
 *
 * A software interrupt from ring 3 to a gate whose DPL is 0 is a general
 * protection fault whose error code names the vector, which is how
 * dosint.c already answers INT 21h for Win16. INT 31h is the exception:
 * vector 0x31 is a DPL 3 gate here, so isr49 asks `g_dpmi_active` first.
 * IN, OUT, CLI and STI fault too, the TSS denying ring 3 the ports, and
 * are decoded at the faulting EIP.
 *
 * It runs on the calling thread and does not return until the program
 * exits - WinExec's rule, for WinExec's reason - and a program that never
 * traps is never preempted, which is the Win16 scheduling model applied
 * to the one other thing that runs at ring 3 out of an LDT selector.
 */

#include "dpmi.h"
#include "le.h"
#include "ldt.h"
#include "vfs.h"
#include "kalloc.h"
#include "vm.h"
#include "rtc.h"
#include "ps2.h"
#include "timer.h"
#include "thread.h"
#include "serial.h"
#include "fb.h"
#include "snd.h"
#include "adlib.h"
#include "mpu401.h"
#include "lpt.h"
#include "sb.h"
#include "dosmouse.h"
#include "vga.h"
#include "sysexit.h"
#include "bootlog.h"

extern uint64_t g_call16_sp;

uint8_t  g_dpmi_active;
uint16_t g_dpmi_sel[6];

#define REGION      (24u * 1024 * 1024)
#define PROG_AT     0x100000u           /* objects at this + link base  */
#define PSP_PARA    0x0100u             /* the PSP at 0x1000            */
#define ENV_PARA    0x0110u             /* the environment at 0x1100    */
#define DOSMEM_LO   0x02000u            /* DPMI 0100h's pool            */
#define DOSMEM_HI   0x9F000u
#define LOL_AT      0x0626u             /* INT 21h 52h's ES:BX, 0062:0006 */
#define MAX_FILES   24
#define MAX_BLOCKS  1024
#define MAX_SELS    32

static uint8_t   *g_mem;                /* the region, program address 0 */
static uint32_t   g_base;               /* the same, as a linear address */
static uint16_t   g_cs, g_ds, g_psp_sel, g_env_sel;
static uint32_t   g_heap, g_dos_next;
/*
 * **ON THE PARENT'S MACHINE, WHEN THERE IS ONE (18.18).** A child of an
 * interpreted program runs on that program's memory, as DOS/4GW ran on
 * DOS: its first megabyte is the parent's conventional memory, its heap
 * is extended memory the parent lends, and real-mode code is the
 * parent's to run. Standalone, these are the region's own constants.
 */
static const struct dpmi_host *g_host;
static uint32_t   g_region = REGION;    /* the program's address space   */
static uint32_t   g_top = REGION;       /* where the heap stops          */
static uint32_t   g_prog_at = PROG_AT;
static uint32_t   g_psp_para = PSP_PARA, g_env_para = ENV_PARA;
static uint32_t   g_stub = 0x500;       /* the stubs below, in the region */
static struct vfs_file *g_fh[MAX_FILES];
static char       g_cwd[VFS_MAX_PATH];
static uint32_t   g_dta;                /* program address               */
static char       g_find_dir[VFS_MAX_PATH], g_find_pat[16];
static uint8_t    g_find_attr;
static int        g_find_next;
static dpmi_out_fn g_out;
static void      *g_out_ctx;
static int        g_vif = 1;            /* the program's own IF          */
static uint32_t   g_pmvec[256];         /* DPMI 0205h: offsets           */
static uint16_t   g_pmvec_sel[256];
static uint32_t   g_rmvec[256];         /* DPMI 0201h: seg:off           */
static uint8_t    g_hooked[256];        /* set by the program, not ours  */
static int        g_quiet[64];          /* refusals said once            */

/* DPMI 0501h's blocks, for 0502h and 0503h. */
static struct { uint32_t at, size; int used; } g_blk[MAX_BLOCKS];

/* Descriptors the program made, freed when it ends. */
static uint16_t   g_sels[MAX_SELS];
static int        g_nsels;

/* ------------------------------------------------------------------ */

/* Text through DOS after a banner drawn on row 0 through the BIOS ends
   that banner: DOOM never moves the BIOS cursor off the row, it prints
   its next line with DOS. See the INT 10h cases. */
static int g_banner_row, g_banner_seen;

static void dos_text(void)
{
    if (g_banner_row) g_banner_seen = 1;
}

static void out(const char *s, int n)
{
    int i;
    if (n < 0) for (n = 0; s[n]; n++) ;
    for (i = 0; i < n; i++) serial_putc(s[i]);
    if (g_out) g_out(g_out_ctx, s, n);
}

static void once(int key, const char *what, uint32_t a, uint32_t b)
{
    if (key >= 0 && key < 64) {
        if (g_quiet[key] >= 3) return;
        g_quiet[key]++;
    }
    kprintf("dpmi: %s 0x%x 0x%x\n", what, a, b);
}

/* A program address range, as a kernel pointer, or NULL if it runs off. */
static uint8_t *at(uint32_t a, uint32_t n)
{
    if ((uint64_t)a + n > g_region) return 0;
    return g_mem + a;
}

/* sel:off as a program address. A selector of ours is based in the region. */
static uint32_t prog(uint16_t sel, uint32_t off)
{
    uint32_t base;

    if (!sel || !ldt_valid(sel)) return 0xFFFFFFFFu;
    base = ldt_base(sel);
    if (base < g_base) return 0xFFFFFFFFu;
    return base - g_base + off;
}

static uint8_t *ptr(uint16_t sel, uint32_t off, uint32_t n)
{
    uint32_t a = prog(sel, off);
    return a == 0xFFFFFFFFu ? 0 : at(a, n);
}

static void set_cf(struct regs *r, int on)
{
    if (on) r->rflags |= 1; else r->rflags &= ~1ull;
}

#define AX(r)  ((uint16_t)(r)->rax)
#define AH(r)  ((uint8_t)((r)->rax >> 8))
#define AL(r)  ((uint8_t)(r)->rax)
#define BX(r)  ((uint16_t)(r)->rbx)
#define BL(r)  ((uint8_t)(r)->rbx)
#define CX(r)  ((uint16_t)(r)->rcx)
#define DX(r)  ((uint16_t)(r)->rdx)
#define DL(r)  ((uint8_t)(r)->rdx)
#define SI(r)  ((uint16_t)(r)->rsi)
#define DI(r)  ((uint16_t)(r)->rdi)
#define E32(x) ((uint32_t)(x))

static void set16(uint64_t *reg, uint16_t v) { *reg = (*reg & ~0xFFFFull) | v; }
static void set8l(uint64_t *reg, uint8_t v)  { *reg = (*reg & ~0xFFull) | v; }
static void set32(uint64_t *reg, uint32_t v) { *reg = v; }

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }

static void scpy(char *d, const char *s, int max)
{
    int i;
    for (i = 0; i < max - 1 && s[i]; i++) d[i] = s[i];
    d[i] = 0;
}

static char upc(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }

/* ------------------------------------------------------------------ */
/* Files                                                              */
/* ------------------------------------------------------------------ */

/* A name the program spelled, made into "C:\X\Y" against its directory. */
static int dos_path(uint32_t a, char *outp, int max)
{
    const uint8_t *s = at(a, 1);
    char name[VFS_MAX_PATH];
    int i, n = 0;

    if (!s) return 0;
    for (i = 0; i < VFS_MAX_PATH - 1 && a + i < g_region && s[i]; i++)
        name[i] = upc((char)s[i] == '/' ? '\\' : (char)s[i]);
    name[i] = 0;
    if (!name[0]) return 0;

    if (name[1] == ':') {
        scpy(outp, name, max);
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

static int new_handle(struct vfs_file *f)
{
    int h;
    for (h = 5; h < MAX_FILES; h++)
        if (!g_fh[h]) { g_fh[h] = f; return h; }
    vfs_close(f);
    return -1;
}

static struct vfs_file *handle(int h)
{
    return h >= 5 && h < MAX_FILES ? g_fh[h] : 0;
}

static void close_all(void)
{
    int h;
    for (h = 0; h < MAX_FILES; h++)
        if (g_fh[h]) { vfs_close(g_fh[h]); g_fh[h] = 0; }
}

/* ------------------------------------------------------------------ */
/* Memory                                                             */
/* ------------------------------------------------------------------ */

static uint32_t heap_free(void)
{
    return g_top > g_heap ? g_top - g_heap : 0;
}

/* DPMI 0501h: from the top of the heap, which never comes back down -
   a game allocates its zone once and keeps it. Freed blocks are reused
   when a request fits one, which is all 0502h needs to mean. */
static uint32_t heap_alloc(uint32_t n, int *slot)
{
    int i;

    n = (n + 4095) & ~4095u;
    for (i = 0; i < MAX_BLOCKS; i++)
        if (!g_blk[i].used && g_blk[i].size >= n && g_blk[i].at) {
            g_blk[i].used = 1;
            *slot = i;
            return g_blk[i].at;
        }
    if (n > heap_free()) return 0;
    for (i = 0; i < MAX_BLOCKS; i++)
        if (!g_blk[i].used && !g_blk[i].at) {
            g_blk[i].at = g_heap;
            g_blk[i].size = n;
            g_blk[i].used = 1;
            g_heap += n;
            {
                uint32_t z;
                for (z = 0; z < n; z++) g_mem[g_blk[i].at + z] = 0;
            }
            *slot = i;
            return g_blk[i].at;
        }
    return 0;
}

static uint16_t new_sel(uint32_t pbase, uint32_t bytes, int code)
{
    uint16_t s;

    if (g_nsels >= MAX_SELS) return 0;
    if ((uint64_t)pbase + bytes > g_region) bytes = g_region - pbase;
    s = ldt_alloc_desc();
    if (!s) return 0;
    if (ldt_set_desc(s, g_base + pbase, bytes ? bytes : 1, code) != 0) {
        ldt_free(s);
        return 0;
    }
    g_sels[g_nsels++] = s;
    return s;
}

static int ours(uint16_t s)
{
    int i;
    for (i = 0; i < g_nsels; i++) if (g_sels[i] == s) return i;
    return -1;
}

/*
 * **A SELECTOR THE PROGRAM MADE IS AS MUCH ITS OWN AS THE FLAT PAIR.**
 * Descent loads its sound driver, HMIMDRV.386, makes a code descriptor
 * for it through DPMI and calls in - and the first trap from that code
 * came from selector 013F, which the dispatcher did not recognise and
 * handed to the Win16 fault path. Code and stacks are read through the
 * selector actually in use for the same reason.
 */
static int mine(uint16_t s)
{
    return s == g_cs || s == g_ds || ours(s) >= 0;
}

/* ------------------------------------------------------------------ */
/* INT 21h, as DOS/4GW extended it: 32-bit pointers in DS:EDX and the   */
/* rest, counts in ECX                                                  */
/* ------------------------------------------------------------------ */

static void ret_err(struct regs *r, uint16_t code)
{
    set16(&r->rax, code);
    set_cf(r, 1);
}

/* Accesses to video memory done through the VGA model rather than the
   mapped window - see vga_insn. */
static uint32_t g_vga_traps;

static void dos_exit(int code)
{
    kprintf("dpmi: the program exited with %d\n", code);
    if (g_vga_traps)
        kprintf("dpmi: %u instructions on video memory went through the "
                "VGA's latches and write modes\n", g_vga_traps);
    dpmi_leave((uint32_t)code & 0xFF);
}

static int kb_getch(void);

static void int21(struct regs *r)
{
    char path[VFS_MAX_PATH];
    struct vfs_file *f;
    uint8_t *p;
    int n;

    set_cf(r, 0);
    switch (AH(r)) {
    case 0x02:
        dos_text();
        { char ch = (char)DL(r); out(&ch, 1); }
        return;
    case 0x06:
        if (DL(r) != 0xFF) { char ch = (char)DL(r); out(&ch, 1); }
        else { set8l(&r->rax, 0); r->rflags |= 0x40; }
        return;
    case 0x09: {
        uint32_t a = prog((uint16_t)r->ds, E32(r->rdx));
        for (n = 0; n < 4096 && (p = at(a + n, 1)) && *p != '$'; n++) ;
        dos_text();
        if ((p = at(a, n))) out((const char *)p, n);
        return;
    }
    case 0x01: case 0x07: case 0x08:
        /* A key, waited for: Hexen's demo says "Press any key to
           continue" this way before it takes the keyboard. */
        n = kb_getch();
        set8l(&r->rax, (uint8_t)n);
        if (AH(r) == 0x01 && n >= ' ') { char ch = (char)n; out(&ch, 1); }
        return;
    case 0x0B: set8l(&r->rax, 0); return;            /* no key waiting */
    case 0x0E: set8l(&r->rax, 26); return;
    case 0x19: set8l(&r->rax, (uint8_t)(g_cwd[0] - 'A')); return;
    case 0x1A: g_dta = prog((uint16_t)r->ds, E32(r->rdx)); return;
    case 0x25:
        g_pmvec[AL(r)] = E32(r->rdx);
        g_pmvec_sel[AL(r)] = (uint16_t)r->ds;
        g_hooked[AL(r)] = 1;
        {
            const uint8_t *h = ptr((uint16_t)r->ds, E32(r->rdx), 4);
            kprintf("dpmi: vector 0x%x set to %04x:%08x (%02x %02x %02x %02x)\n",
                    (uint32_t)AL(r), (uint32_t)(uint16_t)r->ds, E32(r->rdx),
                    h ? h[0] : 0, h ? h[1] : 0, h ? h[2] : 0, h ? h[3] : 0);
        }
        return;
    case 0x36:
        /* Free space: the interpreter's plausible disk, about 134 MB
           free, because the VFS cannot count free clusters yet - and the
           Warcraft II demo's installer refuses without an answer. */
        set16(&r->rax, 8);
        set16(&r->rbx, 0x7FFF);
        set16(&r->rcx, 512);
        set16(&r->rdx, 0xFFFF);
        return;
    case 0x2B: case 0x2D:
        /* Setting the date or the time: accepted, as the interpreter's
           DOS does, and the clock left alone - a game's idea of the
           time is not the machine's. Rise of the Triad asks. */
        set8l(&r->rax, 0);
        return;
    case 0x2A: case 0x2C: {
        struct rtc_time t;
        int cs = rtc_now_cs(&t);
        if (AH(r) == 0x2A) {
            set16(&r->rcx, t.year);
            set16(&r->rdx, (uint16_t)(t.month << 8 | t.day));
            set8l(&r->rax, 0);
        } else {
            set16(&r->rcx, (uint16_t)(t.hour << 8 | t.minute));
            set16(&r->rdx, (uint16_t)(t.second << 8 | cs));
        }
        return;
    }
    case 0x2F:
        r->es = g_ds;
        set32(&r->rbx, g_dta);
        return;
    case 0x30:
        set16(&r->rax, 0x0005);                     /* DOS 5.0 */
        set16(&r->rbx, 0);
        return;
    case 0x35:
        r->es = g_pmvec_sel[AL(r)];
        set32(&r->rbx, g_pmvec[AL(r)]);
        return;
    case 0x3B:
        if (!dos_path(prog((uint16_t)r->ds, E32(r->rdx)), path, sizeof(path))) {
            ret_err(r, 3);
            return;
        }
        scpy(g_cwd, path, sizeof(g_cwd));
        return;
    case 0x3C: case 0x3D: {
        int h;
        if (!dos_path(prog((uint16_t)r->ds, E32(r->rdx)), path, sizeof(path))) {
            ret_err(r, 3);
            return;
        }
        if (AH(r) == 0x3C) n = vfs_create(path, &f);
        else if ((AL(r) & 3) == 0) n = vfs_open(path, &f);
        else n = vfs_open_rw(path, &f);
        if (n != 0) {
            kprintf("dpmi: %s %s refused\n",
                    AH(r) == 0x3C ? "create" : "open", path);
            ret_err(r, AH(r) == 0x3C ? 5 : 2);
            return;
        }
        h = new_handle(f);
        if (h < 0) { ret_err(r, 4); return; }
        kprintf("dpmi: %s %s as %d\n", AH(r) == 0x3C ? "created" : "opened",
                path, h);
        set16(&r->rax, (uint16_t)h);
        return;
    }
    case 0x3E:
        if ((f = handle(BX(r)))) { vfs_close(f); g_fh[BX(r)] = 0; }
        else if (BX(r) > 4) ret_err(r, 6);
        return;
    case 0x3F: {
        uint32_t cnt = E32(r->rcx);
        if (BX(r) == 0) { set32(&r->rax, 0); return; }
        if (!(f = handle(BX(r)))) { ret_err(r, 6); return; }
        if (!(p = ptr((uint16_t)r->ds, E32(r->rdx), cnt))) { ret_err(r, 5); return; }
        n = vfs_read(f, p, cnt);
        if (n < 0) { ret_err(r, 5); return; }
        set32(&r->rax, (uint32_t)n);
        return;
    }
    case 0x40: {
        uint32_t cnt = E32(r->rcx);
        if (!(p = ptr((uint16_t)r->ds, E32(r->rdx), cnt))) { ret_err(r, 5); return; }
        if (BX(r) == 1 || BX(r) == 2) {
            dos_text();
            out((const char *)p, (int)cnt);
            set32(&r->rax, cnt);
            return;
        }
        if (!(f = handle(BX(r)))) { ret_err(r, 6); return; }
        n = vfs_write(f, p, cnt);
        if (n < 0) { ret_err(r, 5); return; }
        set32(&r->rax, (uint32_t)n);
        return;
    }
    case 0x39: case 0x3A:
        /*
         * Make and remove a directory, which the interpreter has had
         * since 18.4 and the extender had not: Warcraft II's installer
         * asks 39h for the path it is about to copy into and says it
         * cannot be created when nobody answers. vfs_unlink removes an
         * empty directory as it removes a file, and both go through
         * the volume gate below the VFS.
         */
        if (!dos_path(prog((uint16_t)r->ds, E32(r->rdx)), path, sizeof(path))) {
            ret_err(r, 3);
            return;
        }
        if ((AH(r) == 0x39 ? vfs_mkdir(path) : vfs_unlink(path)) != 0)
            ret_err(r, 5);
        return;
    case 0x41:
        if (!dos_path(prog((uint16_t)r->ds, E32(r->rdx)), path, sizeof(path))
            || vfs_unlink(path) != 0)
            ret_err(r, 2);
        return;
    case 0x56: {
        char to[VFS_MAX_PATH];
        if (!dos_path(prog((uint16_t)r->ds, E32(r->rdx)), path, sizeof(path))
            || !dos_path(prog((uint16_t)r->es, E32(r->rdi)), to, sizeof(to))
            || vfs_rename(path, to) != 0)
            ret_err(r, 5);
        return;
    }
    case 0x42: {
        int32_t off = (int32_t)((uint32_t)CX(r) << 16 | DX(r));
        if (!(f = handle(BX(r)))) { ret_err(r, 6); return; }
        n = vfs_seek(f, off, AL(r));
        if (n < 0) { ret_err(r, 25); return; }
        set16(&r->rax, (uint16_t)n);
        set16(&r->rdx, (uint16_t)((uint32_t)n >> 16));
        return;
    }
    case 0x43:
        if (!dos_path(prog((uint16_t)r->ds, E32(r->rdx)), path, sizeof(path))) {
            ret_err(r, 3);
            return;
        }
        {
            struct vfs_dirent e;
            if (vfs_stat(path, &e) != 0) { ret_err(r, 2); return; }
            set16(&r->rcx, e.attr);
        }
        return;
    case 0x44:
        if (AL(r) == 0x00) {
            set16(&r->rdx, BX(r) <= 2 ? 0x80D3 : (uint16_t)(g_cwd[0] - 'A'));
            return;
        }
        if (AL(r) == 0x01) return;
        once(0, "INT 21h AX=44 subfunction", AL(r), BX(r));
        ret_err(r, 1);
        return;
    case 0x47: {
        const char *d = g_cwd + 3;
        if (!(p = ptr((uint16_t)r->ds, E32(r->rsi), 64))) { ret_err(r, 15); return; }
        scpy((char *)p, d, 64);
        return;
    }
    case 0x4A: {
        /*
         * **RESIZE THE DATA SEGMENT, WHICH IS HOW WATCOM'S HEAP GROWS.**
         * Its `brk` asks for DS to cover EBX paragraphs - the new top of
         * the heap - read off its own code in DOOM.EXE. DS already covers
         * the whole region, so the answer is whether the region reaches,
         * and the DPMI heap is moved above it so the two never meet.
         */
        uint32_t want = E32(r->rbx) << 4;
        if ((uint16_t)r->es != g_ds && (uint16_t)r->es != g_cs) {
            once(4, "INT 21h AH=4A for selector", (uint32_t)(uint16_t)r->es, want);
            ret_err(r, 9);
            return;
        }
        if (want > g_top) {
            set32(&r->rbx, g_top >> 4);
            ret_err(r, 8);
            return;
        }
        if (want > g_heap) g_heap = (want + 0xFFFF) & ~0xFFFFu;
        return;
    }
    case 0x4C:
        dos_exit(AL(r));
        return;
    case 0xED:
        /*
         * Another extender's call, made by Watcom's heap code before it
         * settles on DOS/4GW's AH=4Ah: AL bit 0 set means "yes, and DI is
         * a selector to resize". Answered no in AL itself, because the
         * error code a refusal leaves in AX is 1 - which is a yes.
         */
        set8l(&r->rax, 0);
        set_cf(r, 1);
        return;
    case 0x4E: case 0x4F: {
        /*
         * Find first and find next, into the DTA: the attribute at 21,
         * time and date at 22 and 24, the size at 26 and the 8.3 name at
         * 30 - the layout dosint.c fills for Win16. One search at a time,
         * which is what a game of the era runs; Descent lists its saved
         * pilots this way.
         */
        struct vfs_dirent e;
        uint8_t *dta = at(g_dta, 43);
        int k;

        if (AH(r) == 0x4E) {
            char full[VFS_MAX_PATH];
            int sl = -1;
            if (!dos_path(prog((uint16_t)r->ds, E32(r->rdx)), full, sizeof(full))) {
                ret_err(r, 3);
                return;
            }
            for (k = 0; full[k]; k++) if (full[k] == '\\') sl = k;
            if (sl < 0) { ret_err(r, 3); return; }
            scpy(g_find_pat, full + sl + 1, sizeof(g_find_pat));
            full[sl > 2 ? sl : 3] = 0;
            scpy(g_find_dir, full, sizeof(g_find_dir));
            g_find_attr = (uint8_t)CX(r);
            g_find_next = 0;
        }
        if (!dta) { ret_err(r, 18); return; }
        for (;;) {
            if (vfs_readdir(g_find_dir, g_find_next++, &e) != 0) {
                ret_err(r, AH(r) == 0x4E ? 2 : 18);
                return;
            }
            if ((e.attr & 0x16) & ~g_find_attr) continue;
            if (e.attr & 0x08) continue;
            if (vfs_match_dos(g_find_pat, e.name)) break;
        }
        {
            uint16_t dd = 0, tt = 0;
            if (e.mtime) rtc_fat_pack(e.mtime, &dd, &tt);
            dta[21] = e.attr;
            dta[22] = (uint8_t)tt; dta[23] = (uint8_t)(tt >> 8);
            dta[24] = (uint8_t)dd; dta[25] = (uint8_t)(dd >> 8);
            for (k = 0; k < 4; k++)
                dta[26 + k] = (uint8_t)(vfs_size32(e.size) >> (8 * k));
            for (k = 0; k < 12 && e.name[k]; k++) dta[30 + k] = (uint8_t)e.name[k];
            dta[30 + k] = 0;
        }
        return;
    }
    case 0x62:
        set16(&r->rbx, g_psp_sel);
        return;
    case 0xFF:
        /*
         * **"IS THIS DOS/4GW?" HAS TO BE ANSWERED YES**, because the
         * program forks on it - read off DOOM.EXE's own startup, at
         * AX=FF00h DX=0078h. A zero AL sends it down another extender's
         * path, which loads selectors 0x24 and 0x17 - Phar Lap's - and
         * stores the data selector its interrupt handlers reload DS from
         * through the second of them. That store went nowhere this
         * region owns, so the first timer interrupt entered DMX's handler
         * with DS zero. Non-zero AL, and GS left zero, which the same
         * code tests to mean "no API selector to remember".
         */
        if (AX(r) == 0xFF00 && DX(r) == 0x0078) {
            set16(&r->rax, 0x4734);
            return;
        }
        once(1, "INT 21h AH=FF", AX(r), DX(r));
        return;
    }
    kprintf("dpmi: INT 21h AX=%04x not answered (eip %08x)\n",
            (uint32_t)AX(r), E32(r->rip));
    ret_err(r, 1);
}

/* ------------------------------------------------------------------ */
/* INT 31h: the DPMI host                                             */
/* ------------------------------------------------------------------ */

static void int10(struct regs *r);
static int g_rmcall;                    /* int10 reached through 0300h */
static uint8_t g_dac[256][3];           /* defined with the VGA below */
static void dac_set(int i);
static void mouse33(struct regs *r, int pm);

static void int31(struct regs *r)
{
    uint16_t sel;
    int i;

    set_cf(r, 0);
    switch (AX(r)) {
    case 0x0000:                                    /* allocate descriptors */
        if (CX(r) != 1) once(2, "DPMI 0000h for several", CX(r), 0);
        sel = new_sel(0, 1, 0);
        if (!sel) { ret_err(r, 0x8011); return; }
        set16(&r->rax, sel);
        return;
    case 0x0001:
        if ((i = ours(BX(r))) >= 0) {
            ldt_free(BX(r));
            g_sels[i] = g_sels[--g_nsels];
        }
        return;
    case 0x0002:                                    /* segment to descriptor */
        sel = new_sel((uint32_t)BX(r) << 4, 0x10000, 0);
        if (!sel) { ret_err(r, 0x8011); return; }
        set16(&r->rax, sel);
        return;
    case 0x0003:
        set16(&r->rax, 8);
        return;
    case 0x0006: {
        uint32_t a = prog(BX(r), 0);
        if (a == 0xFFFFFFFFu) { ret_err(r, 0x8022); return; }
        set16(&r->rcx, (uint16_t)(a >> 16));
        set16(&r->rdx, (uint16_t)a);
        return;
    }
    case 0x0007: case 0x0008: {
        uint32_t v = (uint32_t)CX(r) << 16 | DX(r);
        uint32_t base = prog(BX(r), 0);
        uint32_t lim = ldt_limit(BX(r)) + 1;
        if (ours(BX(r)) < 0 || base == 0xFFFFFFFFu) { ret_err(r, 0x8022); return; }
        if (AX(r) == 0x0007) base = v; else lim = v + 1;
        if (base >= g_region) { ret_err(r, 0x8025); return; }
        if ((uint64_t)base + lim > g_region) lim = g_region - base;
        ldt_set_desc(BX(r), g_base + base, lim, 0);
        return;
    }
    case 0x0009:
        /* Access rights: code or data is the only part honoured, the DPL
           and the present bit being ours to keep. */
        if (ours(BX(r)) < 0) { ret_err(r, 0x8022); return; }
        ldt_set_desc(BX(r), ldt_base(BX(r)), ldt_limit(BX(r)) + 1,
                     (CX(r) & 0x08) != 0);
        return;
    case 0x000A:                                    /* data alias */
        if (!ldt_valid(BX(r))) { ret_err(r, 0x8022); return; }
        sel = new_sel(prog(BX(r), 0), ldt_limit(BX(r)) + 1, 0);
        if (!sel) { ret_err(r, 0x8011); return; }
        set16(&r->rax, sel);
        return;
    case 0x0100: {                                  /* DOS memory */
        uint32_t bytes = (uint32_t)BX(r) << 4;
        uint32_t a = (g_dos_next + 15) & ~15u;
        if (g_host) {                           /* the parent's DOS's */
            uint16_t largest = 0, seg = g_host->dos_alloc((uint16_t)BX(r), &largest);
            if (!seg) { set16(&r->rbx, largest); ret_err(r, 8); return; }
            sel = new_sel((uint32_t)seg << 4, bytes ? bytes : 16, 0);
            if (!sel) { g_host->dos_free(seg); ret_err(r, 8); return; }
            set16(&r->rax, seg);
            set16(&r->rdx, sel);
            return;
        }
        if (a + bytes > DOSMEM_HI) {
            set16(&r->rbx, (uint16_t)((DOSMEM_HI - a) >> 4));
            ret_err(r, 8);
            return;
        }
        sel = new_sel(a, bytes ? bytes : 16, 0);
        if (!sel) { ret_err(r, 8); return; }
        g_dos_next = a + bytes;
        set16(&r->rax, (uint16_t)(a >> 4));
        set16(&r->rdx, sel);
        return;
    }
    case 0x0101:
        if (g_host && ours(DX(r)) >= 0) {
            uint32_t b0 = ldt_base(DX(r)) - g_base;
            if (b0 < 0xA0000 && !(b0 & 15)) g_host->dos_free((uint16_t)(b0 >> 4));
        }
        if ((i = ours(DX(r))) >= 0) {
            ldt_free(DX(r));
            g_sels[i] = g_sels[--g_nsels];
        }
        return;
    case 0x0200:
        if (g_host) {                           /* the parent's own table */
            uint32_t v = (uint32_t)BL(r) * 4;
            set16(&r->rcx, (uint16_t)(g_mem[v + 2] | g_mem[v + 3] << 8));
            set16(&r->rdx, (uint16_t)(g_mem[v] | g_mem[v + 1] << 8));
            return;
        }
        set16(&r->rcx, (uint16_t)(g_rmvec[BL(r)] >> 16));
        set16(&r->rdx, (uint16_t)g_rmvec[BL(r)]);
        return;
    case 0x0201:
        if (g_host) {
            uint32_t v = (uint32_t)BL(r) * 4;
            g_mem[v] = (uint8_t)DX(r); g_mem[v + 1] = (uint8_t)(DX(r) >> 8);
            g_mem[v + 2] = (uint8_t)CX(r); g_mem[v + 3] = (uint8_t)(CX(r) >> 8);
            return;
        }
        g_rmvec[BL(r)] = (uint32_t)CX(r) << 16 | DX(r);
        return;
    case 0x0202:
        set16(&r->rcx, g_cs);
        set32(&r->rdx, 0);
        return;
    case 0x0203:
        return;
    case 0x0204:
        set16(&r->rcx, g_pmvec_sel[BL(r)]);
        set32(&r->rdx, g_pmvec[BL(r)]);
        return;
    case 0x0205:
        g_pmvec[BL(r)] = E32(r->rdx);
        g_pmvec_sel[BL(r)] = CX(r);
        g_hooked[BL(r)] = 1;
        kprintf("dpmi: vector 0x%x set to %04x:%08x\n", (uint32_t)BL(r),
                (uint32_t)CX(r), E32(r->rdx));
        return;
    case 0x0300: case 0x0301: case 0x0302: {
        /*
         * **SIMULATE A REAL-MODE INTERRUPT**, which here is answered by
         * the same code the protected-mode interrupt reaches, there being
         * no real mode to run anything in. The registers travel in a
         * 50-byte block at ES:EDI - EDI, ESI, EBP, a reserved dword, EBX,
         * EDX, ECX, EAX, then the flags and ES, DS, FS, GS, IP, CS, SP and
         * SS as words - and go back the same way, with the carry flag.
         */
        uint8_t *b = ptr((uint16_t)r->es, E32(r->rdi), 50);
        struct regs t;
        int k;

        if (!b) { ret_err(r, 0x8021); return; }
        for (k = 0; k < (int)sizeof(t); k++) ((uint8_t *)&t)[k] = 0;
#define RD32(o) ((uint32_t)b[o] | (uint32_t)b[o + 1] << 8 | \
                 (uint32_t)b[o + 2] << 16 | (uint32_t)b[o + 3] << 24)
        t.rdi = RD32(0); t.rsi = RD32(4); t.rbp = RD32(8);
        t.rbx = RD32(16); t.rdx = RD32(20); t.rcx = RD32(24); t.rax = RD32(28);
        t.rflags = (uint64_t)(b[32] | b[33] << 8);
        t.es = (uint64_t)(b[34] | b[35] << 8);
#undef RD32
        if (g_host && (AX(r) != 0x0300 || (BL(r) != 0x10 && BL(r) != 0x33))) {
            /*
             * **ON A PARENT'S MACHINE REAL MODE IS REAL**: a far call, or
             * an interrupt through the parent's own table - a driver it
             * left resident, its DOS, its BIOS - runs in its interpreter
             * with the whole block, CS:IP and SS:SP included. Video and
             * the mouse stay this side's, whose screen and pointer they
             * are.
             */
            g_host->rm(AX(r) - 0x0300, BL(r), b);
            return;
        }
        if (AX(r) != 0x0300) {
            once(13, "DPMI real-mode far call", AX(r), 0);
        } else if (BL(r) == 0x10) {
            g_rmcall = 1;
            int10(&t);
            g_rmcall = 0;
        } else if (BL(r) == 0x33) {
            mouse33(&t, 0);
        } else if (BL(r) == 0x2F || BL(r) == 0x15) {
            /* multiplex and system services: nothing installed */
        } else if (BL(r) == 0x21 && ((t.rax >> 8) & 0xFF) == 0x52) {
            /*
             * **THE LIST OF LISTS, AND AN ARENA CHAIN BEHIND IT.** SimCity
             * 2000 asks for it and walks DOS's memory blocks to count the
             * free conventional memory, refusing to start without 300000
             * bytes more than it found. There is no DOS here, so the chain
             * is built at the moment it is asked for and describes the
             * pool as it stands: the program's block from the PSP to where
             * DPMI 0100h has allocated up to, then one free block to the
             * pool's top. The word in front of ES:BX names the first.
             */
            uint32_t fr = (((g_dos_next + 15) & ~15u) >> 4) - 1;
            uint16_t first = PSP_PARA - 1;
            uint8_t *m;

            if (fr <= first || fr + 1 >= (DOSMEM_HI >> 4)) {
                t.rflags |= 1;
            } else {
                m = g_mem + (uint32_t)first * 16;
                m[0] = 'M';
                m[1] = (uint8_t)PSP_PARA; m[2] = (uint8_t)(PSP_PARA >> 8);
                m[3] = (uint8_t)(fr - first - 1); m[4] = (uint8_t)((fr - first - 1) >> 8);
                m = g_mem + fr * 16;
                m[0] = 'Z'; m[1] = 0; m[2] = 0;
                m[3] = (uint8_t)((DOSMEM_HI >> 4) - fr - 1);
                m[4] = (uint8_t)(((DOSMEM_HI >> 4) - fr - 1) >> 8);
                g_mem[LOL_AT - 2] = (uint8_t)first;
                g_mem[LOL_AT - 1] = (uint8_t)(first >> 8);
                t.es = LOL_AT >> 4;
                t.rbx = (t.rbx & ~0xFFFFull) | (LOL_AT & 15);
                t.rflags &= ~1ull;
                kprintf("dpmi: list of lists asked for, %d KB free\n",
                        (int)(((DOSMEM_HI >> 4) - fr - 1) >> 6));
            }
        } else {
            once(14, "DPMI 0300h for real-mode INT", BL(r), (uint32_t)AX(&t));
            t.rflags |= 1;
        }
        for (k = 0; k < 4; k++) {
            b[k]      = (uint8_t)(t.rdi >> (8 * k));
            b[4 + k]  = (uint8_t)(t.rsi >> (8 * k));
            b[8 + k]  = (uint8_t)(t.rbp >> (8 * k));
            b[16 + k] = (uint8_t)(t.rbx >> (8 * k));
            b[20 + k] = (uint8_t)(t.rdx >> (8 * k));
            b[24 + k] = (uint8_t)(t.rcx >> (8 * k));
            b[28 + k] = (uint8_t)(t.rax >> (8 * k));
        }
        b[32] = (uint8_t)t.rflags;
        b[33] = (uint8_t)(t.rflags >> 8);
        b[34] = (uint8_t)t.es;
        b[35] = (uint8_t)(t.es >> 8);
        return;
    }
    case 0x0400:
        set16(&r->rax, 0x005A);                     /* DPMI 0.90 */
        set16(&r->rbx, 0x0005);                     /* 32-bit, no V86 */
        set8l(&r->rcx, 4);
        set16(&r->rdx, 0x0870);
        return;
    case 0x0500: {
        uint8_t *p = ptr((uint16_t)r->es, E32(r->rdi), 48);
        uint32_t fr = heap_free(), k;
        /*
         * Nine dwords, and 0xFFFFFFFF means "not known" only for the
         * fields the specification allows it for. Descent prints the
         * linear-space fields as its "Extended" memory, and every field
         * left at 0xFF read as four terabytes; the paging file is 0,
         * which it prints as "Virtual: 0 KB" - there is none.
         */
        if (!p) { ret_err(r, 0x8021); return; }
        {
            uint32_t pg = fr >> 12, tot = g_region >> 12;
            uint32_t f[9] = { fr, pg, pg, tot, tot, pg, tot, pg, 0 };
            for (k = 0; k < 48; k++) p[k] = 0xFF;
            for (k = 0; k < 36; k++) p[k] = (uint8_t)(f[k / 4] >> (8 * (k % 4)));
        }
        return;
    }
    case 0x0501: {
        uint32_t n = (uint32_t)BX(r) << 16 | CX(r);
        int slot = -1;
        uint32_t a = heap_alloc(n, &slot);
        if (!a) {
            kprintf("dpmi: 0501h for %u bytes refused, %u free%s\n", n, heap_free(),
                    ((n + 4095) & ~4095u) <= heap_free() ? " - the block table is full" : "");
            ret_err(r, 0x8013);
            return;
        }
        set16(&r->rbx, (uint16_t)(a >> 16));
        set16(&r->rcx, (uint16_t)a);
        set16(&r->rsi, 0);
        set16(&r->rdi, (uint16_t)(slot + 1));
        return;
    }
    case 0x0502:
        i = DI(r) - 1;
        if (i >= 0 && i < MAX_BLOCKS) g_blk[i].used = 0;
        return;
    case 0x0503: {
        uint32_t n = (uint32_t)BX(r) << 16 | CX(r);
        i = DI(r) - 1;
        if (i < 0 || i >= MAX_BLOCKS || !g_blk[i].used) { ret_err(r, 0x8023); return; }
        if (n > g_blk[i].size) {
            int slot = -1;
            uint32_t a = heap_alloc(n, &slot), k;
            if (!a) { ret_err(r, 0x8013); return; }
            for (k = 0; k < g_blk[i].size; k++) g_mem[a + k] = g_mem[g_blk[i].at + k];
            g_blk[i].used = 0;
            i = slot;
        }
        set16(&r->rbx, (uint16_t)(g_blk[i].at >> 16));
        set16(&r->rcx, (uint16_t)g_blk[i].at);
        set16(&r->rsi, 0);
        set16(&r->rdi, (uint16_t)(i + 1));
        return;
    }
    case 0x0600: case 0x0601: case 0x0602: case 0x0603:
        return;
    case 0x0604:
        set16(&r->rbx, 0);
        set16(&r->rcx, 4096);
        return;
    case 0x0800: {
        uint32_t phys = (uint32_t)BX(r) << 16 | CX(r);
        if (phys >= 0x100000) { ret_err(r, 0x8021); return; }
        return;                                     /* the same address */
    }
    }
    kprintf("dpmi: DPMI %04xh not answered (eip %08x)\n",
            (uint32_t)AX(r), E32(r->rip));
    ret_err(r, 0x8001);
}

/* ------------------------------------------------------------------ */
/* BIOS                                                               */
/* ------------------------------------------------------------------ */

static void video_mode(uint8_t mode);

static uint8_t  g_mode = 3;
static uint16_t g_cur;                  /* INT 10h's cursor, row:column  */
static int      g_cur_sp;

/* INT 33h, from protected mode or through DPMI 0300h: dosmouse.c, on the
   low words of the registers the way a real-mode driver saw them - but
   an event handler's offset in protected mode is all of EDX, and 14h
   hands the previous one back in ES:EDX. */
static void mouse33(struct regs *r, int pm)
{
    struct dosmouse_regs m = { AX(r), BX(r), CX(r), DX(r),
                               (uint16_t)r->rsi, (uint16_t)r->rdi,
                               (uint16_t)r->es, pm ? E32(r->rdx) : DX(r), pm, 0 };
    int fn = AX(r);

    if (fn == 0x09)                     /* the shape, at ES:DX */
        m.shape = pm ? ptr((uint16_t)r->es, E32(r->rdx), 64)
                     : g_mem + ((uint32_t)(uint16_t)r->es << 4) + DX(r);
    dosmouse_int33(&m);
    set16(&r->rax, m.ax); set16(&r->rbx, m.bx);
    set16(&r->rcx, m.cx); set16(&r->rdx, m.dx);
    if (fn == 0x14) {
        r->es = m.es;
        if (pm) r->rdx = m.off; else set16(&r->rdx, (uint16_t)m.off);
    }
}

static void vbe(struct regs *r);

static void int10(struct regs *r)
{
    switch (AH(r)) {
    case 0x4F:
        vbe(r);
        return;
    case 0x00:
        g_mode = AL(r) & 0x7F;
        dosmouse_mode(g_mode);
        kprintf("dpmi: video mode %02xh\n", (uint32_t)g_mode);
        video_mode(g_mode);
        return;
    /*
     * The text a program draws through the BIOS rather than DOS. DOOM's
     * coloured title bar is AH=09h a character at a time with AH=02h
     * moving the cursor between them, so the characters reach the
     * console and the positioning is answered without being honoured -
     * the prompt is a stream, not a screen with addressable cells.
     */
    case 0x01:
        /* The cursor's shape; the prompt draws its own caret. */
        return;
    case 0x02:
        /* DOOM redraws its title bar on row 0 after every stage of its
           startup; a stream shows it once - see dos_text. */
        g_cur = DX(r);
        return;
    case 0x03:
        set16(&r->rdx, g_cur);
        set16(&r->rcx, 0x0607);
        return;
    case 0x09: case 0x0A: case 0x0E: {
        char ch = (char)AL(r);
        if ((g_cur >> 8) == 0 && AH(r) != 0x0E) {
            if (g_banner_seen) return;
            g_banner_row = 1;
        }
        if (AH(r) != 0x0E && (CX(r) != 1 || ch == ' ')) {
            /* A run of one character, or padding: one space stands for
               the run, which keeps a centred banner centred-looking. */
            if (ch == ' ' && !g_cur_sp) { out(" ", 1); g_cur_sp = 1; }
            return;
        }
        g_cur_sp = 0;
        out(&ch, 1);
        return;
    }
    case 0x10:
        /*
         * The palette. AL=00h, 01h and 02h set the attribute
         * controller's sixteen registers, which index the DAC; in a
         * 256-colour mode they are bypassed, so they are taken and do
         * nothing. AL=10h and 12h set DAC entries - one, or a block at
         * ES:DX - which is what the picture is coloured by.
         */
        if (AL(r) == 0x10) {
            int n = BL(r);
            g_dac[n][0] = (uint8_t)(r->rdx >> 8); g_dac[n][1] = (uint8_t)(r->rcx >> 8);
            g_dac[n][2] = (uint8_t)r->rcx;
            dac_set(n);
        } else if (AL(r) == 0x12) {
            int n = BX(r), c = CX(r), k;
            const uint8_t *p = g_rmcall
                ? (((uint32_t)(uint16_t)r->es << 4) + DX(r) + 3u * c <= 0x100000
                   ? g_mem + ((uint32_t)(uint16_t)r->es << 4) + DX(r) : 0)
                : (const uint8_t *)ptr((uint16_t)r->es, E32(r->rdx), 3u * c);
            for (k = 0; p && k < c && n + k < 256; k++) {
                g_dac[n + k][0] = p[3 * k]; g_dac[n + k][1] = p[3 * k + 1];
                g_dac[n + k][2] = p[3 * k + 2];
                dac_set(n + k);
            }
        } else if (AL(r) > 0x02) {
            once(25, "INT 10h palette function", AX(r), BX(r));
        }
        return;
    case 0x1A:
        /* Which display is attached: VGA with a colour monitor, which is
           what Descent refuses to start without asking. */
        if (AL(r) == 0x00) {
            set8l(&r->rax, 0x1A);
            set16(&r->rbx, 0x0008);
        }
        return;
    case 0x0F:
        set8l(&r->rax, g_mode);
        r->rax = (r->rax & ~0xFF00ull) | ((uint64_t)(g_mode == 0x13 ? 40 : 80) << 8);
        set16(&r->rbx, (uint16_t)(BX(r) & 0x00FF));
        return;
    }
    once(3, "INT 10h AX", AX(r), BX(r));
}

/* ------------------------------------------------------------------ */
/* The trap                                                           */
/* ------------------------------------------------------------------ */

static void fault(struct regs *r, const char *why)
{
    const uint8_t *code = ptr((uint16_t)r->cs, E32(r->rip) - 16, 48);
    char line[160];
    int i, n = 0;

    uint64_t cr2;

    __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));
    kprintf("dpmi: %s - exception %u error 0x%x at %04x:%08x, cr2 %08x "
            "(program address %08x)\n", why,
            (uint32_t)r->int_no, (uint32_t)r->err_code,
            (uint32_t)r->cs, E32(r->rip), (uint32_t)cr2,
            (uint32_t)cr2 - g_base);
    kprintf("dpmi: eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x "
            "ebp=%08x esp=%08x ds=%04x es=%04x fs=%04x gs=%04x\n",
            E32(r->rax), E32(r->rbx), E32(r->rcx), E32(r->rdx), E32(r->rsi),
            E32(r->rdi), E32(r->rbp), E32(r->rsp3), (uint32_t)r->ds,
            (uint32_t)r->es, (uint32_t)r->fs, (uint32_t)r->gs);
    if (code) {
        for (i = 0; i < 48; i++) {
            static const char hx[] = "0123456789abcdef";
            line[n++] = hx[code[i] >> 4];
            line[n++] = hx[code[i] & 15];
            line[n++] = ' ';
        }
        line[n] = 0;
        kprintf("dpmi: code %s\n", line);
    }
    {
        const uint8_t *st = ptr((uint16_t)r->ss3, E32(r->rsp3), 48);
        if (st) {
            kprintf("dpmi: stack");
            for (i = 0; i < 48; i += 4)
                kprintf(" %08x", (uint32_t)st[i] | (uint32_t)st[i + 1] << 8
                        | (uint32_t)st[i + 2] << 16 | (uint32_t)st[i + 3] << 24);
            kprintf("\n");
        }
    }
    out("\r\nThe program faulted and was ended.\r\n", -1);
    dpmi_leave(0xFF);
}

/* ------------------------------------------------------------------ */
/* The hardware a game drives past the BIOS                            */
/* ------------------------------------------------------------------ */

/*
 * **THE DEFAULT HANDLERS ARE CODE IN THE PROGRAM'S OWN MEMORY.** A timer
 * hook chains to whatever INT 21h AH=35h said the vector was - DMX does,
 * with a PUSHFD and a far call - so the answer has to be somewhere it can
 * call. For an IRQ that is `push eax; mov al,20h; out 20h,al; pop eax;
 * iretd`, which acknowledges the interrupt the way the BIOS's own handler
 * did and is how the virtual PIC learns the handler finished; for any
 * other vector, a bare IRETD.
 */
#define STUB_IRQ   (g_stub + 0x00u)
#define STUB_IRET  (g_stub + 0x10u)
#define STUB_RET   (g_stub + 0x20u)     /* HLT: a chain of handlers is done */
#define STUB_CB    (g_stub + 0x30u)     /* HLT: a mouse event handler is done */
#define STUB_REFL  (g_stub + 0x40u)     /* on a parent's machine, 16 bytes
                                           per IRQ: HLT, then STUB_IRQ's EOI */

/* The virtual 8259 and 8254, and what has been asked of them. */
static uint8_t  g_pic_mask;
static uint8_t  g_cmos_i;                  /* the CMOS index, port 70h */
static uint32_t g_delivered[16];
static uint32_t g_eois;                 /* acknowledgements seen */
static int      g_nframes;              /* frames in the live chain      */

/* Where each chain returns to, matched by the stack pointer the stub sees.
   More than one because a handler let go after half a second may still
   return later, and must find its own record rather than a newer one. */
struct chain_ret { uint32_t esp, eip; uint16_t cs; uint8_t used; };
static struct chain_ret g_ret[8];
static int      g_ret_next;
static DWORD    g_cli_ms;
static DWORD    g_service_ms;
#define CLI_HOLD_MS 10                  /* see deliver()                 */

/* Why a chance to deliver was passed over, for the line that names it
   when the timer falls behind - see dpmi_irq_tail. */
static uint32_t g_n_chance, g_n_cli, g_n_live, g_n_letgo, g_n_sent;
static uint32_t g_pit_div;              /* 0 is 65536, 18.2 Hz           */
static int      g_pit_hi;               /* the next byte is the high one */
static uint32_t g_irq0_pend, g_irq0_acc;
static DWORD    g_irq0_ms;

/* The keyboard: scancodes as the 8042 would have handed them over. */
static uint8_t  g_kbq[64];
static int      g_kbh, g_kbt;
static uint8_t  g_kb_cur;

/* The VGA's registers, as far as a game reads or writes them. */
static uint8_t  g_seq_i, g_seq[8], g_gc_i, g_gc[16], g_crtc_i, g_crtc[32];
static uint8_t  g_dac[256][3];
static int      g_dacw, g_dacw_c, g_dacr, g_dacr_c;
static uint32_t g_pal[256];
static int      g_retrace;
static uint8_t *g_planes;               /* four 64K planes, page aligned */
static uint8_t *g_planes_raw;
static int      g_mapped = -1;          /* which plane the window shows  */
static int      g_access = 2;           /* ring 3 on the window: 0, 1, 2 */
static int      g_rphase;               /* the read map was set last      */
static uint8_t  g_latch[4];
static int      g_graphics;             /* the panel is held             */
static int      g_vesa;                 /* VESA mode, 1 + index, or 0    */
static const struct { uint16_t mode, w, h; } g_vbe_modes[] = {
    { 0x100, 640, 400 }, { 0x101, 640, 480 }, { 0x103, 800, 600 },
};
#define VBE_NMODES  (int)(sizeof(g_vbe_modes) / sizeof(g_vbe_modes[0]))
static DWORD    g_present_ms;
static volatile int g_refill;           /* fill the panel at the next present */

static int planar(void) { return g_graphics && !(g_seq[4] & 0x08); }

/* The 64K window at 0xA0000 onto plane p, or back onto the region itself. */
static void map_window(int p)
{
    uint32_t i;

    if (p == g_mapped) return;
    for (i = 0; i < 16; i++) {
        uint64_t va = (uint64_t)g_base + 0xA0000 + i * 4096;
        uint64_t pa = p < 0 ? va : (uint64_t)(g_planes + p * 0x10000 + i * 4096);
        vm_retarget(va, pa);
    }
    g_mapped = p;
}

/* What ring 3 may do with the window: 0 nothing, 1 read, 2 read and
   write. Changed only when it changes, because each is sixteen INVLPGs. */
static void window_access(int mode)
{
    if (mode == g_access) return;
    vm_user_set((uint64_t)g_base + 0xA0000, 0x10000, mode);
    g_access = mode;
}

/*
 * **WHAT A PAGE CAN EXPRESS, AND WHAT IT CANNOT.** The window is mapped
 * straight onto one plane, which is exactly right for a write to one
 * plane in write mode 0 with nothing else switched on - the way DOOM
 * draws its frames, at full speed. Everything else is taken away from
 * ring 3, so each access faults and vga_insn does it through vga.c's
 * model: a mask with several planes, the write modes, the latches, set
 * and reset, the bit mask, a rotate or a logical function.
 *
 * This used to write a several-plane mask into the first plane and copy
 * the WHOLE plane to the others when the mask next changed, which
 * overwrote every pixel the other planes held - and DOOM sets a mask of
 * all four for its latch copies, so every group of four pixels on its
 * screen came out the same, under emulation and on silicon alike. 16,000
 * of 16,000, measured off a screenshot nobody had looked at closely.
 *
 * A read takes the read map select's plane. While the program has last
 * chosen one that is not the plane it writes - DOOM's screen melt reads
 * all four in turn - the window shows that plane, readable only, and a
 * write faults; the first write puts it back.
 */
static void vga_changed(void)
{
    uint8_t m = g_seq[2] & 0x0F;
    int p;

    if (g_vesa) return;                 /* the window is a bank */
    if (!planar()) { map_window(-1); window_access(2); return; }
    for (p = 0; p < 4 && m != (1 << p); p++) ;
    if (p == 4 || (g_gc[5] & 0x0B) || g_gc[3] || g_gc[8] != 0xFF
        || (g_gc[1] & m)) {
        if (g_mapped < 0) map_window(0);
        window_access(0);
        return;
    }
    if (g_rphase && (g_gc[4] & 3) != p) {
        map_window(g_gc[4] & 3);
        window_access(1);
        return;
    }
    map_window(p);
    window_access(2);
}

/*
 * The picture the CRTC is showing, as one linear 320 by 200 frame. In
 * the unchained mode a pixel's four horizontal neighbours are in four
 * planes; the start address is the page DOOM flipped to and the row
 * pitch is CRTC register 13h in words.
 */
static uint8_t g_frame[320 * 200];

static void present(void)
{
    uint32_t x, y;

    if (!g_graphics || sys_cad_showing()) return;
    if (g_refill) { fb_panel_fill(0); g_refill = 0; }
    if (g_vesa) {
        dosmouse_draw(g_planes, g_vbe_modes[g_vesa - 1].w,
                      g_vbe_modes[g_vesa - 1].h, 0x0F);
        fb_panel_blit8(g_planes, g_vbe_modes[g_vesa - 1].w,
                       g_vbe_modes[g_vesa - 1].h, g_pal);
        dosmouse_undraw();
        return;
    }
    if (planar()) {
        uint32_t start = (uint32_t)g_crtc[0x0C] << 8 | g_crtc[0x0D];
        uint32_t pitch = (uint32_t)(g_crtc[0x13] ? g_crtc[0x13] : 40) * 2;

        for (y = 0; y < 200; y++) {
            uint32_t row = start + y * pitch;
            uint8_t *d = g_frame + y * 320;
            for (x = 0; x < 320; x += 4) {
                uint32_t o = (row + (x >> 2)) & 0xFFFF;
                d[x]     = g_planes[o];
                d[x + 1] = g_planes[0x10000 + o];
                d[x + 2] = g_planes[0x20000 + o];
                d[x + 3] = g_planes[0x30000 + o];
            }
        }
    } else {
        for (x = 0; x < 320 * 200; x++) g_frame[x] = g_mem[0xA0000 + x];
    }
    dosmouse_draw(g_frame, 320, 200, 0x0F);
    fb_panel_blit8(g_frame, 320, 200, g_pal);
    dosmouse_undraw();
}

/* Mode 13h or text, from INT 10h AH=00h. */
/*
 * **THE BIOS DATA AREA**, for a program on a region of its own: DOS/4GW
 * ran on a machine whose BIOS had filled 400h to 4FFh, and its linear
 * addresses below a megabyte were that machine's. A program reads the
 * mode, the columns, the rows and the tick count out of it - Heretic
 * works out the text page's size from the columns and rows and divides
 * by it, so a region left at nought was a divide by zero. On its
 * parent's machine the area is the parent's, and left alone.
 */
static uint32_t g_bda_ms0, g_bda_tick0;

static void bda_w8(uint32_t a, uint8_t v) { g_mem[a] = v; }
static void bda_w16(uint32_t a, uint16_t v) { g_mem[a] = (uint8_t)v; g_mem[a + 1] = (uint8_t)(v >> 8); }

static void bda_mode(unsigned mode)
{
    int gfx = mode == 0x13 || mode >= 0x100;
    if (g_host) return;
    bda_w8(0x449, (uint8_t)(mode < 0x100 ? mode : 0x13));
    bda_w16(0x44A, (uint16_t)(mode == 0x13 ? 40 : 80));
    bda_w16(0x44C, (uint16_t)(gfx ? 0 : 4096));
    bda_w16(0x44E, 0);
    bda_w8(0x462, 0);
    bda_w8(0x484, 24);                          /* rows less one */
    bda_w16(0x485, (uint16_t)(mode == 0x13 ? 8 : 16));
    bda_w8(0x465, (uint8_t)(gfx ? 0x0E : 0x29));
}

static void bda_init(void)
{
    struct rtc_time t;
    rtc_now(&t);
    bda_w16(0x410, 0x0063);                     /* FPU, colour 80x25, 2 drives */
    bda_w16(0x413, 640);
    bda_w16(0x460, 0x0607);
    bda_w16(0x463, 0x3D4);
    bda_w8(0x466, 0x30);
    bda_w8(0x487, 0x60);
    bda_w8(0x488, 0x09);
    bda_w8(0x489, 0x11);
    bda_w16(0x41A, 0x1E); bda_w16(0x41C, 0x1E); /* an empty key buffer */
    bda_w16(0x480, 0x1E); bda_w16(0x482, 0x3E);
    g_bda_ms0 = timer_ms();
    g_bda_tick0 = t.valid ? (uint32_t)(((uint64_t)t.hour * 3600 + t.minute * 60 + t.second)
                                       * 1193182u / 65536u) : 0;
    bda_mode(3);
}

/* The tick count at 46Ch, 18.2 a second since midnight; kept by the
   wall clock, which is what a program chaining to the BIOS's INT 8 saw. */
static void bda_tick(void)
{
    uint32_t n;
    if (g_host) return;
    n = g_bda_tick0 + (uint32_t)((uint64_t)(timer_ms() - g_bda_ms0) * 1193182u / 65536000u);
    bda_w16(0x46C, (uint16_t)n); bda_w16(0x46E, (uint16_t)(n >> 16));
}

static void video_mode(uint8_t mode)
{
    int i;

    bda_mode(mode);

    if (mode == 0x13) {
        g_seq[2] = 0x0F;
        g_seq[4] = 0x0E;                            /* chain 4 */
        g_crtc[0x13] = 40;
        g_gc[1] = 0; g_gc[3] = 0; g_gc[4] = 0;      /* what the BIOS sets */
        g_gc[5] = 0x40; g_gc[8] = 0xFF;
        if (!g_graphics) {
            fb_hold(1);
            fb_panel_fill(0);
            g_graphics = 1;
        }
        map_window(-1);
        window_access(2);
        for (i = 0; i < 0x10000; i++) g_mem[0xA0000 + i] = 0;
    } else if (g_graphics) {
        map_window(-1);
        window_access(2);
        g_graphics = 0;
        fb_hold(0);
    }
    g_vesa = 0;
}

/*
 * **VESA BIOS EXTENSIONS 1.2, BANKED.** SimCity 2000 is configured for
 * "VESA Super VGA" and asks 4F01h about its mode before anything else;
 * without an answer it says the video card is not found. The modes are
 * the three 256-colour ones a panel this size can show at one to one,
 * packed pixels in a 64K window at A0000h that 4F05h moves in 64K steps
 * - which is the window the unchained VGA already retargets onto plane
 * memory, so a bank is a plane slot and the plane buffer is 512K. No
 * linear frame buffer, no window function pointer (a protected-mode
 * program calls 4F05h through INT 10h), and one page: 4F07h's panning
 * is refused rather than pretended.
 */
#define VBE_STR_AT  0x0640u             /* OEM string and mode list */

static uint8_t *vbe_buf(struct regs *r, uint32_t n)
{
    if (g_rmcall) {
        uint32_t a = ((uint32_t)(uint16_t)r->es << 4) + (uint16_t)r->rdi;
        return a + n <= 0x100000 ? g_mem + a : 0;
    }
    return (uint8_t *)ptr((uint16_t)r->es, E32(r->rdi), n);
}

static void put16le(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

static void vbe(struct regs *r)
{
    uint8_t *b;
    int i, k;

    switch (AL(r)) {
    case 0x00: {                                /* controller information */
        static const char oem[] = "Mullion VBE";
        if (!(b = vbe_buf(r, 256))) break;
        for (i = 0; i < 256; i++) b[i] = 0;
        b[0] = 'V'; b[1] = 'E'; b[2] = 'S'; b[3] = 'A';
        put16le(b + 4, 0x0102);
        for (i = 0; oem[i]; i++) g_mem[VBE_STR_AT + i] = (uint8_t)oem[i];
        g_mem[VBE_STR_AT + i] = 0;
        put16le(b + 6, VBE_STR_AT & 15);
        put16le(b + 8, VBE_STR_AT >> 4);
        for (k = 0; k < VBE_NMODES; k++)
            put16le(g_mem + VBE_STR_AT + 16 + 2 * k, g_vbe_modes[k].mode);
        put16le(g_mem + VBE_STR_AT + 16 + 2 * k, 0xFFFF);
        put16le(b + 14, (VBE_STR_AT + 16) & 15);
        put16le(b + 16, (VBE_STR_AT + 16) >> 4);
        put16le(b + 18, 8);                     /* 8 x 64K */
        set16(&r->rax, 0x004F);
        return;
    }
    case 0x01:                                  /* mode information */
        for (k = 0; k < VBE_NMODES; k++)
            if (g_vbe_modes[k].mode == (CX(r) & 0x1FF)) break;
        if (k == VBE_NMODES || !(b = vbe_buf(r, 256))) break;
        for (i = 0; i < 256; i++) b[i] = 0;
        put16le(b + 0, 0x001B);                 /* supported, colour, graphics */
        b[2] = 0x07;                            /* window A: readable, writable */
        put16le(b + 4, 64);                     /* granularity, KB */
        put16le(b + 6, 64);                     /* size, KB */
        put16le(b + 8, 0xA000);
        put16le(b + 16, g_vbe_modes[k].w);      /* bytes per scan line */
        put16le(b + 18, g_vbe_modes[k].w);
        put16le(b + 20, g_vbe_modes[k].h);
        b[22] = 8; b[23] = 16;
        b[24] = 1; b[25] = 8; b[26] = 1;
        b[27] = 4;                              /* packed pixel */
        b[30] = 1;
        set16(&r->rax, 0x004F);
        return;
    case 0x02:                                  /* set mode */
        if ((BX(r) & 0x1FF) < 0x100) {
            g_mode = BX(r) & 0x7F;
            dosmouse_mode(g_mode);
            video_mode(g_mode);
            set16(&r->rax, 0x004F);
            return;
        }
        for (k = 0; k < VBE_NMODES; k++)
            if (g_vbe_modes[k].mode == (BX(r) & 0x1FF)) break;
        if (k == VBE_NMODES) break;
        kprintf("dpmi: VESA mode %03xh, %d by %d\n", (uint32_t)g_vbe_modes[k].mode,
                g_vbe_modes[k].w, g_vbe_modes[k].h);
        video_mode(3);
        g_seq[2] = 0x0F; g_seq[4] = 0x0E;
        g_vesa = k + 1;
        bda_mode(g_vbe_modes[k].mode);
        if (!(BX(r) & 0x8000))
            for (i = 0; i < 0x80000; i++) g_planes[i] = 0;
        fb_hold(1);
        fb_panel_fill(0);
        g_graphics = 1;
        g_mapped = -1;
        map_window(0);
        window_access(2);
        set16(&r->rax, 0x004F);
        return;
    case 0x03:
        set16(&r->rbx, g_vesa ? g_vbe_modes[g_vesa - 1].mode : g_mode);
        set16(&r->rax, 0x004F);
        return;
    case 0x05:                                  /* window control */
        if (!g_vesa || BL(r) > 1) break;
        if (BL(r) == 1) {
            /* Window B does not exist - its attributes say so - and a
               program that moves both A and B in step is answered for
               B without anything moving. */
            if ((r->rbx >> 8 & 0xFF) == 1) set16(&r->rdx, 0);
            set16(&r->rax, 0x004F);
            return;
        }
        if ((r->rbx >> 8 & 0xFF) == 1) {
            set16(&r->rdx, (uint16_t)g_mapped);
        } else {
            if (DX(r) > 7) break;
            map_window(DX(r));
        }
        set16(&r->rax, 0x004F);
        return;
    case 0x08:                                  /* DAC width: six bits */
        r->rbx = (r->rbx & ~0xFF00ull) | (6u << 8);
        set16(&r->rax, 0x004F);
        return;
    }
    once(24, "VESA function refused, AX", AX(r), BX(r));
    set16(&r->rax, 0x014F);
}

static void dac_set(int i)
{
    uint32_t r = g_dac[i][0] & 63, g = g_dac[i][1] & 63, b = g_dac[i][2] & 63;
    g_pal[i] = (r << 2 | r >> 4) << 16 | (g << 2 | g >> 4) << 8 | (b << 2 | b >> 4);
}

static uint32_t pit_hz(void)
{
    return 1193182u / (g_pit_div ? g_pit_div : 65536u);
}

/* ------------------------------------------------------------------ */
/* A Sound Blaster at 220h, and the DMA channel it plays through        */
/* ------------------------------------------------------------------ */

/*
 * **A SOUND BLASTER 2.0, BECAUSE A CONFIGURED CARD THAT IS ABSENT HANGS
 * THE GAME.** Descent's shipped DESCENT.CFG names one at 220h, and its
 * driver waits for the DSP's write-status bit to clear - which a missing
 * card's floating bus, 0xFF, never does. Real hardware without the card
 * hangs the same way, so the faithful answer is a card.
 *
 * The card is sb.c, which the interpreter shares since 18.6; what is the
 * extender's is where its DMA addresses point - the first megabyte of the
 * region, standing for conventional memory - and which IRQ it raises:
 * 5 unless the program hooked 7 and not 5, the jumper the card would have
 * had being whichever one the program was configured for.
 */
static int sb_irq(void)
{
    return (g_hooked[8 + 7] && !g_hooked[8 + 5]) ? 7 : 5;
}

static uint32_t g_sb_seen;              /* raises delivered */

static uint8_t sb_mem(uint32_t a)
{
    return g_mem[a];
}

static void out8(uint16_t port, uint8_t v)
{
    if (sb_out(port, v, adlib_clock())) return;
    if (mpu_out(port, v, adlib_clock())) return;
    if (lpt_out(port, v, adlib_clock())) return;
    switch (port) {
    case 0x20:
        if ((v & 0xE0) == 0x20 || (v & 0xE0) == 0x60) { g_eois++; sb_eoi(); }
        return;
    case 0x21: g_pic_mask = v; return;
    case 0xA0: case 0xA1: return;
    case 0x43:
        if ((v & 0xC0) == 0 && (v & 0x30) == 0x30) g_pit_hi = 0;
        return;
    case 0x40:
        if (!g_pit_hi) { g_pit_div = (g_pit_div & 0xFF00) | v; g_pit_hi = 1; }
        else {
            g_pit_div = (g_pit_div & 0x00FF) | (uint32_t)v << 8;
            g_pit_hi = 0;
            kprintf("dpmi: the timer reprogrammed to %u Hz\n", pit_hz());
        }
        return;
    case 0x42: case 0x61: return;
    case 0x3C4: g_seq_i = v & 7; return;
    case 0x3C5:
        g_seq[g_seq_i] = v;
        if (g_seq_i == 2) g_rphase = 0;
        if (g_seq_i == 2 || g_seq_i == 4) vga_changed();
        return;
    case 0x3CE: g_gc_i = v & 15; return;
    case 0x3CF: g_gc[g_gc_i] = v;
        if (g_gc_i == 4) g_rphase = 1;
        if (g_gc_i == 1 || (g_gc_i >= 3 && g_gc_i <= 5) || g_gc_i == 8)
            vga_changed();
        return;
    case 0x3D4: g_crtc_i = v & 31; return;
    case 0x3D5: g_crtc[g_crtc_i] = v; return;
    case 0x3C7: g_dacr = v; g_dacr_c = 0; return;
    case 0x3C8: g_dacw = v; g_dacw_c = 0; return;
    case 0x3C9:
        g_dac[g_dacw & 255][g_dacw_c] = v;
        if (++g_dacw_c == 3) { dac_set(g_dacw & 255); g_dacw_c = 0; g_dacw++; }
        return;
    case 0x3C0: case 0x3C2: case 0x3C6: return;
    case 0x201: return;                         /* the game port's one-shots */
    case 0x70: g_cmos_i = (uint8_t)v; return;
    case 0x71: case 0x80: return;
    }
    once(11, "OUT to port", port, v);
}

static uint8_t in8(uint16_t port)
{
    uint8_t sbv;

    if (sb_in(port, &sbv, adlib_clock())) return sbv;
    if (mpu_in(port, &sbv, adlib_clock())) return sbv;
    if (lpt_in(port, &sbv, adlib_clock())) return sbv;
    switch (port) {
    case 0x20: case 0xA0: return 0;
    case 0x21: return g_pic_mask;
    case 0xA1: return 0xFF;
    case 0x40: return (uint8_t)(timer_ms() * 1193);
    case 0x60: return g_kb_cur;
    case 0x61: return 0x00;
    case 0x64: return (uint8_t)(0x14 | (g_kbh != g_kbt ? 1 : 0));
    case 0x3C5: return g_seq[g_seq_i];
    case 0x3CF: return g_gc[g_gc_i];
    case 0x3D5: return g_crtc[g_crtc_i];
    case 0x3C7: return 0;
    case 0x3C8: return (uint8_t)g_dacw;
    case 0x3C9: {
        uint8_t v = g_dac[g_dacr & 255][g_dacr_c];
        if (++g_dacr_c == 3) { g_dacr_c = 0; g_dacr++; }
        return v;
    }
    case 0x3CC: return 0x63;
    case 0x201: return 0xFF;                    /* no joystick */
    case 0x70: return 0xFF;
    case 0x71: return rtc_cmos_dos(g_cmos_i);
    case 0x3DA:
        /*
         * The retrace bit, which a game waits on in both directions -
         * DOOM's I_WaitVBL spins until it sets and then until it clears.
         * It changes every other read: an answer tied to the clock would
         * stand still for ten milliseconds at the kernel's tick, and
         * pacing is the timer interrupt's job here, not this bit's.
         */
        g_retrace++;
        return (uint8_t)((g_retrace & 2) ? 0x09 : 0x00);
    }
    once(10, "IN from port", port, 0);
    return 0xFF;
}

static void port_out(uint16_t port, uint32_t v, int width)
{
    if (width >= 16 && (port == 0x3C4 || port == 0x3CE || port == 0x3D4)) {
        out8(port, (uint8_t)v);
        out8((uint16_t)(port + 1), (uint8_t)(v >> 8));
        return;
    }
    out8(port, (uint8_t)v);
    if (width >= 16) out8((uint16_t)(port + 1), (uint8_t)(v >> 8));
}

/* IN, OUT, CLI, STI and HLT, decoded at the faulting EIP. */
static int emulate(struct regs *r)
{
    const uint8_t *c = ptr((uint16_t)r->cs, E32(r->rip), 4);
    int len = 1, width = 32;

    if (!c) return 0;
    if (c[0] == 0x66) { width = 16; c++; len++; }
    switch (c[0]) {
    case 0xFA:
        /* A CLI starts the hold only when none is running: one inside it
           was preceded by a POPFD this cannot see - see deliver(). */
        if (g_vif || timer_ms() - g_cli_ms > CLI_HOLD_MS) g_cli_ms = timer_ms();
        g_vif = 0;
        break;
    case 0xFB: g_vif = 1; break;
    case 0xF4: break;
    case 0xE4: case 0xE5: case 0xEC: case 0xED: {
        uint16_t port = (c[0] & 8) ? DX(r) : c[1];
        if (c[0] == 0xE4 || c[0] == 0xEC) set8l(&r->rax, in8(port));
        else if (width == 16)
            set16(&r->rax, (uint16_t)(in8(port) | in8((uint16_t)(port + 1)) << 8));
        else set32(&r->rax, in8(port));
        if (!(c[0] & 8)) len++;
        break;
    }
    case 0xE6: case 0xE7: case 0xEE: case 0xEF: {
        uint16_t port = (c[0] & 8) ? DX(r) : c[1];
        port_out(port, E32(r->rax), (c[0] == 0xE6 || c[0] == 0xEE) ? 8 : width);
        if (!(c[0] & 8)) len++;
        break;
    }
    default:
        return 0;
    }
    r->rip = E32(r->rip) + (uint32_t)len;
    return 1;
}

/*
 * **ONE INSTRUCTION ON VIDEO MEMORY, DONE THROUGH THE VGA.** Reached by
 * the page fault the window raises in the modes vga_changed takes it away
 * for. Only the moves: MOV in its register, immediate and moffs forms,
 * MOVZX and MOVSX, and MOVS, STOS and LODS with or without REP - which is
 * what DOOM's latch copy and screen melt are, read off its own code. A
 * byte at a time, as the VGA saw a wider access, and each byte of the
 * window through vga.c, so a latch copy loads the latches and a mask of
 * four planes writes four. Anything else is refused by name.
 */
static int vmem_rd(uint32_t a, uint8_t *v)
{
    uint8_t *p;

    if (a - 0xA0000u < 0x10000u && planar()) {
        *v = vga_read_at(g_planes, g_latch, g_seq, g_gc, a - 0xA0000u);
        return 1;
    }
    if (!(p = at(a, 1))) return 0;
    *v = *p;
    return 1;
}

static int vmem_wr(uint32_t a, uint8_t v)
{
    uint8_t *p;

    if (a - 0xA0000u < 0x10000u && planar()) {
        vga_write_at(g_planes, g_latch, g_seq, g_gc, a - 0xA0000u, v);
        return 1;
    }
    if (!(p = at(a, 1))) return 0;
    *p = v;
    return 1;
}

static int vmem_rdn(uint32_t a, int n, uint32_t *v)
{
    uint8_t b;
    int i;

    *v = 0;
    for (i = 0; i < n; i++) {
        if (!vmem_rd(a + (uint32_t)i, &b)) return 0;
        *v |= (uint32_t)b << (8 * i);
    }
    return 1;
}

static int vmem_wrn(uint32_t a, int n, uint32_t v)
{
    int i;

    for (i = 0; i < n; i++)
        if (!vmem_wr(a + (uint32_t)i, (uint8_t)(v >> (8 * i)))) return 0;
    return 1;
}

static uint64_t *reg_of(struct regs *r, int n)
{
    switch (n & 7) {
    case 0: return &r->rax;
    case 1: return &r->rcx;
    case 2: return &r->rdx;
    case 3: return &r->rbx;
    case 4: return &r->rsp3;
    case 5: return &r->rbp;
    case 6: return &r->rsi;
    default: return &r->rdi;
    }
}

static uint32_t reg_get(struct regs *r, int n, int width)
{
    if (width == 8)
        return n < 4 ? (uint8_t)*reg_of(r, n) : (uint8_t)(*reg_of(r, n - 4) >> 8);
    return width == 16 ? (uint16_t)*reg_of(r, n) : E32(*reg_of(r, n));
}

static void reg_put(struct regs *r, int n, int width, uint32_t v)
{
    uint64_t *g;

    if (width == 8) {
        g = reg_of(r, n < 4 ? n : n - 4);
        if (n < 4) *g = (*g & ~0xFFull) | (uint8_t)v;
        else *g = (*g & ~0xFF00ull) | (uint64_t)(uint8_t)v << 8;
    } else if (width == 16) {
        set16(reg_of(r, n), (uint16_t)v);
    } else {
        *reg_of(r, n) = v;                          /* a 32-bit write zero-extends */
    }
}

/* The flags a CMP or TEST of `a` with `b` leaves, at `width` bits:
   CF ZF SF OF AF PF, as the processor sets them. */
static void cmp_flags(struct regs *r, uint32_t a, uint32_t b, int width, int test)
{
    uint32_t mask = width == 32 ? 0xFFFFFFFFu : (1u << width) - 1;
    uint32_t sign = 1u << (width - 1);
    uint32_t res = (test ? (a & b) : (a - b)) & mask;
    uint64_t f = r->rflags & ~0x8D5ull;             /* OF SF ZF AF PF CF */
    int bits = 0, i;

    a &= mask; b &= mask;
    if (!test) {
        if (a < b) f |= 0x001;                                     /* CF */
        if (((a ^ b) & (a ^ res)) & sign) f |= 0x800;              /* OF */
        if ((a ^ b ^ res) & 0x10) f |= 0x010;                      /* AF */
    }
    if (!res) f |= 0x040;                                          /* ZF */
    if (res & sign) f |= 0x080;                                    /* SF */
    for (i = 0; i < 8; i++) bits += (res >> i) & 1;
    if (!(bits & 1)) f |= 0x004;                                   /* PF */
    r->rflags = f;
}

static int vga_insn(struct regs *r)
{
    const uint8_t *c = ptr((uint16_t)r->cs, E32(r->rip), 16);
    const uint8_t *c0 = c;
    uint16_t seg = 0, op;
    int w16 = 0, rep = 0, width, modrm = 0, regn = 0;
    uint32_t a = 0, v;

    if (!c) return 0;
    for (;; c++) {
        if (*c == 0x66) w16 = 1;
        else if (*c == 0xF3 || *c == 0xF2) rep = 1;
        else if (*c == 0x26) seg = (uint16_t)r->es;
        else if (*c == 0x2E) seg = (uint16_t)r->cs;
        else if (*c == 0x36) seg = (uint16_t)r->ss3;
        else if (*c == 0x3E) seg = (uint16_t)r->ds;
        else if (*c == 0x64) seg = (uint16_t)r->fs;
        else if (*c == 0x65) seg = (uint16_t)r->gs;
        else break;
        if (c - c0 > 6) return 0;
    }
    op = *c++;
    if (op == 0x0F) op = (uint16_t)(0x0F00 | *c++);
    width = w16 ? 16 : 32;

    switch (op) {
    case 0x88: case 0x89: case 0x8A: case 0x8B:
    case 0xC6: case 0xC7:
    case 0x0FB6: case 0x0FB7: case 0x0FBE: case 0x0FBF:
    case 0x38: case 0x39: case 0x3A: case 0x3B: case 0x84: case 0x85:
    case 0x80: case 0x81: case 0x83: case 0xF6: case 0xF7:
        modrm = 1;
        break;
    }
    if (modrm) {
        uint8_t m = *c++;
        int mod = m >> 6, rm = m & 7, base = -1;
        int32_t disp = 0;

        regn = (m >> 3) & 7;
        if (mod == 3) return 0;                     /* not memory */
        if (rm == 4) {
            uint8_t sib = *c++;
            int idx = (sib >> 3) & 7;
            base = sib & 7;
            if (idx != 4) a += reg_get(r, idx, 32) << (sib >> 6);
            if (base == 5 && mod == 0) {
                disp = (int32_t)(c[0] | c[1] << 8 | c[2] << 16 | (uint32_t)c[3] << 24);
                c += 4;
                base = -1;
            }
        } else if (rm == 5 && mod == 0) {
            disp = (int32_t)(c[0] | c[1] << 8 | c[2] << 16 | (uint32_t)c[3] << 24);
            c += 4;
        } else {
            base = rm;
        }
        if (base >= 0) a += reg_get(r, base, 32);
        if (mod == 1) { disp = (int8_t)*c; c++; }
        else if (mod == 2) {
            disp = (int32_t)(c[0] | c[1] << 8 | c[2] << 16 | (uint32_t)c[3] << 24);
            c += 4;
        }
        a += (uint32_t)disp;
        if (!seg) seg = (base == 4 || base == 5) ? (uint16_t)r->ss3 : (uint16_t)r->ds;
        a = prog(seg, a);
        if (a == 0xFFFFFFFFu) return 0;
    }

    switch (op) {
    case 0x88: if (!vmem_wr(a, (uint8_t)reg_get(r, regn, 8))) return 0; break;
    case 0x89: if (!vmem_wrn(a, width / 8, reg_get(r, regn, width))) return 0; break;
    case 0x8A:
        if (!vmem_rdn(a, 1, &v)) return 0;
        reg_put(r, regn, 8, v);
        break;
    case 0x8B:
        if (!vmem_rdn(a, width / 8, &v)) return 0;
        reg_put(r, regn, width, v);
        break;
    case 0xC6:
        if (!vmem_wr(a, *c)) return 0;
        c++;
        break;
    case 0xC7:
        v = w16 ? (uint32_t)(c[0] | c[1] << 8)
                : (uint32_t)(c[0] | c[1] << 8 | c[2] << 16 | (uint32_t)c[3] << 24);
        c += w16 ? 2 : 4;
        if (!vmem_wrn(a, width / 8, v)) return 0;
        break;
    case 0x0FB6: case 0x0FBE:
        if (!vmem_rdn(a, 1, &v)) return 0;
        if (op == 0x0FBE) v = (uint32_t)(int32_t)(int8_t)v;
        reg_put(r, regn, width, v);
        break;
    case 0x0FB7: case 0x0FBF:
        if (!vmem_rdn(a, 2, &v)) return 0;
        if (op == 0x0FBF) v = (uint32_t)(int32_t)(int16_t)v;
        reg_put(r, regn, width, v);
        break;
    /* CMP and TEST: DOOM's startup compares a byte of the window with
       what it just wrote. A read, so it loads the latches. */
    case 0x38: case 0x39: case 0x3A: case 0x3B: case 0x84: case 0x85: {
        int wd = (op & 1) ? width : 8;
        uint32_t g = reg_get(r, regn, wd);
        if (!vmem_rdn(a, wd / 8, &v)) return 0;
        if (op == 0x3A || op == 0x3B) cmp_flags(r, g, v, wd, 0);
        else cmp_flags(r, v, g, wd, op >= 0x84);
        break;
    }
    case 0x80: case 0x81: case 0x83: case 0xF6: case 0xF7: {
        int wd = (op == 0x80 || op == 0xF6) ? 8 : width;
        uint32_t imm;
        if ((op >= 0x80 && regn != 7) || (op >= 0xF6 && regn != 0)) {
            once(9, "an instruction on video memory not emulated", op,
                 E32(r->rip));
            return 0;
        }
        if (wd == 8 || op == 0x83) {
            imm = op == 0x83 ? (uint32_t)(int32_t)(int8_t)*c : *c;
            c++;
        } else if (wd == 16) {
            imm = (uint32_t)(c[0] | c[1] << 8);
            c += 2;
        } else {
            imm = (uint32_t)(c[0] | c[1] << 8 | c[2] << 16 | (uint32_t)c[3] << 24);
            c += 4;
        }
        if (!vmem_rdn(a, wd / 8, &v)) return 0;
        cmp_flags(r, v, imm, wd, op >= 0xF6);
        break;
    }
    case 0xA0: case 0xA1: case 0xA2: case 0xA3: {
        int n = (op & 1) ? width / 8 : 1;
        a = (uint32_t)(c[0] | c[1] << 8 | c[2] << 16 | (uint32_t)c[3] << 24);
        c += 4;
        a = prog(seg ? seg : (uint16_t)r->ds, a);
        if (a == 0xFFFFFFFFu) return 0;
        if (op < 0xA2) {
            if (!vmem_rdn(a, n, &v)) return 0;
            reg_put(r, 0, n * 8, v);
        } else if (!vmem_wrn(a, n, reg_get(r, 0, n * 8))) {
            return 0;
        }
        break;
    }
    case 0xA4: case 0xA5: case 0xAA: case 0xAB: case 0xAC: case 0xAD: {
        int n = (op & 1) ? width / 8 : 1;
        int32_t step = (r->rflags & 0x400) ? -n : n;
        uint32_t count = rep ? E32(r->rcx) : 1;
        uint16_t src = seg ? seg : (uint16_t)r->ds;

        while (count) {
            uint32_t si = E32(r->rsi), di = E32(r->rdi);
            if (op <= 0xA5) {
                uint32_t sa = prog(src, si), da = prog((uint16_t)r->es, di);
                if (sa == 0xFFFFFFFFu || da == 0xFFFFFFFFu
                    || !vmem_rdn(sa, n, &v) || !vmem_wrn(da, n, v)) return 0;
                r->rsi = si + (uint32_t)step;
                r->rdi = di + (uint32_t)step;
            } else if (op <= 0xAB) {
                uint32_t da = prog((uint16_t)r->es, di);
                if (da == 0xFFFFFFFFu || !vmem_wrn(da, n, reg_get(r, 0, n * 8)))
                    return 0;
                r->rdi = di + (uint32_t)step;
            } else {
                uint32_t sa = prog(src, si);
                if (sa == 0xFFFFFFFFu || !vmem_rdn(sa, n, &v)) return 0;
                reg_put(r, 0, n * 8, v);
                r->rsi = si + (uint32_t)step;
            }
            count--;
            if (rep) r->rcx = count;
        }
        break;
    }
    default:
        once(9, "an instruction on video memory not emulated", op,
             E32(r->rip));
        return 0;
    }

    /* A write while the window was showing the read plane: the program
       is writing again, so the window goes back to the plane it writes. */
    if (g_access == 1 && (op == 0x88 || op == 0x89 || op == 0xC6 || op == 0xC7
                          || op == 0xA2 || op == 0xA3 || (op >= 0xA4 && op <= 0xAB))) {
        g_rphase = 0;
        vga_changed();
    }
    r->rip = E32(r->rip) + (uint32_t)(c - c0);
    return 1;
}

/* A key, from the keyboard interrupt, as the scancodes an 8042 sent. */
void dpmi_key(uint8_t sc, int extended, int up)
{
    if (extended) {
        g_kbq[g_kbt] = 0xE0;
        g_kbt = (g_kbt + 1) & 63;
    }
    g_kbq[g_kbt] = (uint8_t)(sc | (up ? 0x80 : 0));
    g_kbt = (g_kbt + 1) & 63;
    if (g_kbt == g_kbh) g_kbh = (g_kbh + 1) & 63;   /* full: lose the oldest */
}

/* The timer's pending interrupts, at the rate the program asked for. */
static void tick(void)
{
    DWORD now = timer_ms();

    sb_pump(adlib_clock());
    adlib_pump(adlib_clock());
    mpu_pump(adlib_clock());
    lpt_pump(adlib_clock(), adlib_clock());

    if (!g_hooked[8]) { g_irq0_ms = now; return; }
    g_irq0_acc += (now - g_irq0_ms) * pit_hz();
    g_irq0_ms = now;
    while (g_irq0_acc >= 1000) {
        g_irq0_acc -= 1000;
        if (g_irq0_pend < 16) g_irq0_pend++;
    }
}

/*
 * **AN INTERRUPT IS DELIVERED BY BUILDING ITS FRAME ON THE PROGRAM'S OWN
 * STACK**: EFLAGS, CS and EIP, as a 32-bit interrupt gate would push
 * them, and EIP pointed at the handler. The handler's IRETD takes it back
 * to where it was interrupted and the processor never knew.
 *
 * **AND NEVER INTO A HANDLER THAT IS STILL RUNNING.** DMX acknowledges at
 * the PIC early, sets IF and only then calls its service - which real
 * hardware survives because the next tick is seven milliseconds away. A
 * backlog delivered at every acknowledgement nested a dozen deep instead,
 * and DMX gives each nesting level four kilobytes of a stack pool that
 * ran out: ESP 0xDCFFFF01 in its sound interrupt. So nothing is delivered
 * while a frame built here is live.
 *
 * **SEVERAL ARE CHAINED INSTEAD**, which is how a 140 Hz timer is kept on
 * a kernel whose own clock is 100 Hz: the frames are built so that each
 * handler's IRETD returns into the next handler's entry.
 *
 * **AND THE LAST ONE RETURNS INTO A STUB THAT TRAPS**, STUB_RET, rather
 * than into the interrupted code, which is how the chain's end is SEEN
 * rather than inferred. It was inferred until 18.7, from the stack
 * pointer climbing back above the frame - and DMX's handlers switch to a
 * stack of their own and then STI, so an ESP eight megabytes higher read
 * as "returned", the next interrupt was delivered onto DMX's stack, and
 * once that handler had switched back the main stack was below the frame
 * top for good. Every chance was then refused until the half-second
 * let-go: 23 timer interrupts a second where 140 were asked for, which is
 * the slow mode 18.6 recorded and could not explain. The stub says where
 * the interrupted code was, and the program never sees it.
 */
static int push_frame(struct regs *r, uint32_t eip, uint16_t cs, uint32_t fl)
{
    uint32_t sp = E32(r->rsp3) - 12;
    uint8_t *p = ptr((uint16_t)r->ss3, sp, 12);

    if (!p || g_nframes >= 8) return -1;
    g_nframes++;
    p[0] = (uint8_t)eip; p[1] = (uint8_t)(eip >> 8);
    p[2] = (uint8_t)(eip >> 16); p[3] = (uint8_t)(eip >> 24);
    p[4] = (uint8_t)cs; p[5] = (uint8_t)(cs >> 8); p[6] = 0; p[7] = 0;
    p[8] = (uint8_t)fl; p[9] = (uint8_t)(fl >> 8);
    p[10] = (uint8_t)(fl >> 16); p[11] = 0;
    r->rsp3 = sp;
    return 0;
}

/*
 * **A MOUSE EVENT HANDLER, CALLED (18.9).** What the driver owes the
 * program's handler - see dosmouse_event - is handed over at a chance
 * like an interrupt's, as a far call: the interrupted registers are kept
 * whole, the handler is entered with the mouse's registers and DS on the
 * program's data, and its RETF lands on STUB_CB, which traps and puts
 * everything back. With the virtual interrupt flag off meanwhile, as a
 * real driver called it from its interrupt. One at a time; a handler
 * that never returns is let go after half a second, as a chain is.
 */
static struct regs g_cb_saved;
static int         g_in_cb, g_cb_vif;
static DWORD       g_cb_ms;
static uint32_t    g_cb_calls;

static int mouse_call(struct regs *r)
{
    struct dosmouse_regs m;
    uint32_t sp;
    uint8_t *p;

    if (g_in_cb && timer_ms() - g_cb_ms > 500) g_in_cb = 0;
    if (g_in_cb || !dosmouse_event(&m)) return 0;
    if (!m.pm || !ldt_valid(m.es)) return 0;
    sp = E32(r->rsp3) - 8;
    if (!(p = ptr((uint16_t)r->ss3, sp, 8))) return 0;
    g_cb_saved = *r;
    g_cb_vif = g_vif;
    p[0] = (uint8_t)STUB_CB; p[1] = (uint8_t)(STUB_CB >> 8);
    p[2] = (uint8_t)(STUB_CB >> 16); p[3] = 0;
    p[4] = (uint8_t)g_cs; p[5] = (uint8_t)(g_cs >> 8); p[6] = 0; p[7] = 0;
    r->rsp3 = sp;
    r->rax = m.ax; r->rbx = m.bx; r->rcx = m.cx; r->rdx = m.dx;
    r->rsi = m.si; r->rdi = m.di;
    r->ds = g_ds; r->es = g_ds;
    r->cs = m.es;
    r->rip = m.off;
    g_in_cb = 1;
    g_cb_ms = timer_ms();
    g_vif = 0;
    if (!g_cb_calls++)
        kprintf("dpmi: the mouse event handler at %04x:%08x first called\n",
                (uint32_t)m.es, m.off);
    return 1;
}

/*
 * An interrupt run by the parent's real-mode handler for it: a zeroed
 * register block, so that the handler gets the parent's stack.
 */
static uint32_t g_reflected;

static void reflect(uint8_t v)
{
    uint8_t b[50];
    int k;

    for (k = 0; k < 50; k++) b[k] = 0;
    b[32] = 0x02;
    g_host->rm(0, v, b);
    if (!g_reflected++)
        kprintf("dpmi: IRQ vector 0x%x first given to the parent's handler at %04x:%04x\n",
                (uint32_t)v, (uint32_t)(g_mem[v * 4 + 2] | g_mem[v * 4 + 3] << 8),
                (uint32_t)(g_mem[v * 4] | g_mem[v * 4 + 1] << 8));
}

static void deliver(struct regs *r)
{
    int list[5], k = 0, j, timers = 0;
    uint32_t eip, fl;
    uint16_t cs;
    struct chain_ret *ret;

    tick();
    bda_tick();

    /* A handler that never returns - longjmp'd out of - lets go. Its
       return record stays, in case it was only slow - see chain_returned. */
    if (g_nframes && timer_ms() - g_service_ms > 500) {
        g_nframes = 0;
        g_vif = 1;
        g_n_letgo++;
    }

    /*
     * **A CLI IS UNDONE BY A POPFD THIS CANNOT SEE.** At ring 3 with IOPL
     * 0, CLI and STI fault and are emulated, but POPFD drops IF silently -
     * and `pushfd; cli; ...; popfd` is how C runtimes and DMX both write a
     * critical section, so DOOM's virtual IF went to 0 at its first and
     * stayed there, and not one timer interrupt was delivered. Such a
     * section is microseconds long, so a CLI holds for at most a tick of
     * the kernel's clock unless an STI ends it sooner.
     *
     * **AND THE HOLD IS COUNTED FROM THE FIRST CLI, NOT THE LATEST**,
     * measured in 18.7: 85 per cent of DOOM's CLIs arrive while the last
     * one is still holding, each having been closed by a POPFD, so a hold
     * renewed by every CLI is a hold a busy loop never lets go of. With
     * the window stretched to 40 ms on purpose, renewing cost the card a
     * third of its interrupts and anchoring won most of them back.
     */
    g_n_chance++;
    if (!g_vif && !g_nframes && timer_ms() - g_cli_ms > CLI_HOLD_MS) g_vif = 1;
    if (g_nframes) g_n_live++;
    else if (!g_vif) g_n_cli++;
    if (!g_vif || g_nframes || !mine((uint16_t)r->cs)) return;

    /* On a parent's machine, an interrupt the program left alone that a
       driver of the parent's hooked goes to that driver. */
    if (g_host) {
        int n = 0;
        while (n++ < 3 && g_irq0_pend && !g_hooked[8] && !(g_pic_mask & 1)
               && g_host->hooked(8)) {
            g_irq0_pend--;
            g_delivered[0]++;
            reflect(8);
        }
        if (sb_irq_raises() != g_sb_seen && !g_hooked[8 + sb_irq()]
            && !(g_pic_mask & (1 << sb_irq())) && g_host->hooked((uint8_t)(8 + sb_irq()))) {
            g_sb_seen++;
            g_delivered[sb_irq()]++;
            reflect((uint8_t)(8 + sb_irq()));
            g_eois++;
            sb_eoi();
        }
    }

    /* In the PIC's priority order, the timer first. */
    if (g_irq0_pend && g_hooked[8] && !(g_pic_mask & 1)) {
        list[k++] = 0; timers++;
    }
    if (g_kbh != g_kbt && g_hooked[9] && !(g_pic_mask & 2)) list[k++] = 1;
    if (sb_irq_raises() != g_sb_seen && g_hooked[8 + sb_irq()] && !(g_pic_mask & (1 << sb_irq())))
        list[k++] = sb_irq();
    while (k < 5 && timers < 3 && (uint32_t)timers < g_irq0_pend
           && g_hooked[8] && !(g_pic_mask & 1)) {
        list[k++] = 0; timers++;
    }
    if (!k) { mouse_call(r); return; }

    /* The bottom frame returns into the stub; where it would have
       returned to is kept here, keyed by the stack pointer it will have. */
    ret = &g_ret[g_ret_next];
    ret->esp = E32(r->rsp3);
    ret->eip = E32(r->rip);
    ret->cs  = (uint16_t)r->cs;
    eip = STUB_RET;
    cs  = g_cs;
    fl  = E32(r->rflags);
    for (j = k - 1; j >= 0; j--) {
        int vec = 8 + list[j];
        if (push_frame(r, eip, cs, fl) != 0) {
            k = k - 1 - j;          /* the ones already chained stand */
            break;
        }
        eip = g_pmvec[vec];
        cs  = g_pmvec_sel[vec];
        g_delivered[list[j]]++;
        if (list[j] == 1) { g_kb_cur = g_kbq[g_kbh]; g_kbh = (g_kbh + 1) & 63; }
        else if (list[j] == 0) g_irq0_pend--;
        else g_sb_seen++;
    }
    if (!g_nframes) return;
    ret->used = 1;
    g_ret_next = (g_ret_next + 1) & 7;
    g_n_sent++;
    r->rip = eip;
    r->cs = cs;
    g_service_ms = timer_ms();
    g_vif = 0;
}

/*
 * The stub's HLT: the last handler of a chain has returned, and the stack
 * pointer is where the interrupted code left it. The newest record with
 * that stack pointer is the chain's; an older one is a chain let go of
 * after half a second that turned out only to be slow, which goes back
 * where it came from without disturbing the live one.
 */
static void chain_returned(struct regs *r)
{
    uint32_t esp = E32(r->rsp3);
    int i, n;

    for (i = 0; i < 8; i++) {
        n = (g_ret_next - 1 - i) & 7;
        if (!g_ret[n].used || g_ret[n].esp != esp) continue;
        r->rip = g_ret[n].eip;
        r->cs  = g_ret[n].cs;
        g_ret[n].used = 0;
        if (i == 0 && g_nframes) {
            g_nframes = 0;
            g_vif = 1;
        }
        return;
    }
    kprintf("dpmi: a chain of handlers returned to esp %08x, which no "
            "delivery left - the program is ended\n", esp);
    fault(r, "a handler returned somewhere it was not called from");
}

/*
 * **CTRL+ALT+DEL CAN END ONE**, as it could an interpreted program since
 * 18.4. SimCity 2000 lost the mouse on the first notebook and there was
 * no way out of it but the power switch. The request is a flag, honoured
 * at the next moment the program is at ring 3 - a timer interrupt there
 * or a trap - which is a moment it cannot prevent: it cannot turn the
 * timer off. Afterwards the panel is filled again, the border round the
 * picture having been the screen's blue.
 */
static volatile int g_end_asked;

/*
 * A character for DOS's 01h, 07h and 08h, waited for with interrupts on -
 * which they are inside a DOS call, see dpmi_trap. Taken out of the
 * scancodes waiting for IRQ 1, so only while the program has not hooked
 * INT 9: one that has reads its keys itself, and is answered Enter at
 * once rather than robbed. A key with no character is two answers, a
 * nought and then its scancode, as DOS gave it. Ctrl+Alt+Del answers
 * Enter too, so that the request is honoured back at ring 3.
 */
static int g_getch_next = -1;

static int kb_getch(void)
{
    static int shift;
    int c;

    if (g_getch_next >= 0) { c = g_getch_next; g_getch_next = -1; return c; }
    if (g_hooked[9]) return 13;
    for (;;) {
        while (g_kbh != g_kbt) {
            int sc = g_kbq[g_kbh], ext = 0;
            char plain, shifted;
            g_kbh = (g_kbh + 1) & 63;
            if (sc == 0xE0) {
                if (g_kbh == g_kbt) continue;
                sc = g_kbq[g_kbh]; g_kbh = (g_kbh + 1) & 63; ext = 1;
            }
            if ((sc & 0x7F) == 0x2A || (sc & 0x7F) == 0x36) {
                shift = !(sc & 0x80);
                continue;
            }
            if (sc & 0x80) continue;                /* a release */
            if ((sc == 0x1D || sc == 0x38) && !ext) continue;
            ps2_chars_of(sc, &plain, &shifted);
            c = (uint8_t)(shift ? shifted : plain);
            if (ext && sc == 0x1C) c = 13;
            else if (ext && sc == 0x35) c = '/';
            else if (ext) c = 0;
            if (!c) g_getch_next = sc;
            return c;
        }
        if (g_end_asked) return 13;
        __asm__ volatile ("hlt");
    }
}

int  dpmi_endable(void) { return g_dpmi_active; }

/*
 * **THE SOUND GOES ON THROUGH A DOS CALL.** While a program is inside one
 * the kernel holds it in ring 0 with interrupts on, and nothing advanced
 * the card or the AdLib - so a read of Duke 3D's data off the USB stick
 * left them 150 ms behind, made up in one burst. A real card plays on
 * through a disk read. The timer interrupt advances both while the call
 * runs: the call itself touches neither, so nothing else is in them.
 */
static volatile int g_in_dos;

void dpmi_irq_ring0(void)
{
    if (!g_in_dos) return;
    sb_pump(adlib_clock());
    adlib_pump(adlib_clock());
    mpu_pump(adlib_clock());
    lpt_pump(adlib_clock(), adlib_clock());
}
void dpmi_end(void)     { g_end_asked = 1; g_refill = 1; }
void dpmi_repaint(void) { g_refill = 1; }

static void end_if_asked(struct regs *r)
{
    if (!g_end_asked || !mine((uint16_t)r->cs)) return;
    g_end_asked = 0;
    kprintf("dpmi: ended from Ctrl+Alt+Del at %08x\n", E32(r->rip));
    dpmi_leave(0xFF);
}

int dpmi_trap(struct regs *r)
{
    static DWORD last;

    end_if_asked(r);

    /*
     * **THE LOG REACHES THE STICK WHILE A GAME RUNS.** It was written
     * once a second from PeekMessage, which nothing calls while a DOS
     * program has the machine - so when SimCity 2000 froze the first
     * notebook, everything it had said since the prompt was lost with
     * the power. From a trap the program is suspended and interrupts
     * can be on, as they are for a DOS call; it writes only when there
     * is something new, which is every few seconds.
     */
    if (r->int_no != 14) {              /* not before CR2 has been read */
        /* The card and the music go on through it, as through a DOS
           call - see dpmi_irq_ring0. A write to a USB stick is tens of
           milliseconds, and with the card left standing for it the next
           pump caught up in one burst, past the part of DOOM's buffer it
           had mixed: the silent blocks a recording on the first notebook
           had and QEMU, which has no log partition, did not. */
        g_in_dos = 1;
        __asm__ volatile ("sti");
        bootlog_tick();
        __asm__ volatile ("cli");
        g_in_dos = 0;
    }

    if (!mine((uint16_t)r->cs)) {
        kprintf("dpmi: a trap from selector %04x, not the program's\n",
                (uint32_t)r->cs);
        return 0;
    }

    /* The same sample as the interrupt tail's, from the trap side: a
       program in a loop that traps on every pass is almost never caught
       at ring 3 by the timer, so this is the only place it shows. */
    if (timer_ms() - last >= 10000) {
        last = timer_ms();
        kprintf("dpmi: trapping at %08x, vector %u error %x eax %08x edx %08x\n",
                E32(r->rip), (uint32_t)r->int_no, (uint32_t)r->err_code,
                E32(r->rax), E32(r->rdx));
    }

    if (r->int_no == 49) {                          /* INT 31h */
        int31(r);
        return 1;
    }
    if (r->int_no == 13 && (r->err_code & 2)) {     /* INT n */
        int v = (int)(r->err_code >> 3), known = 1;
        r->rip = E32(r->rip) + 2;
        switch (v) {
        case 0x21:
            /*
             * Interrupts back on for DOS, as for a system call: a read of
             * a WAD lump is milliseconds of polled disk, and the timer,
             * the sound card and the keyboard must not stand still for
             * it. Nested interrupts arrive at ring 0 and are the ordinary
             * kernel's; the IRETQ puts the program's flags back.
             */
            g_in_dos = 1;
            __asm__ volatile ("sti");
            int21(r);
            __asm__ volatile ("cli");
            g_in_dos = 0;
            break;
        case 0x10: int10(r); break;
        case 0x33: mouse33(r, 1); break;
        case 0x16: set16(&r->rax, 0); r->rflags |= 0x40; break;
        case 0x1A: {
            uint32_t t = timer_ms() * 182 / 10000;
            set16(&r->rcx, (uint16_t)(t >> 16));
            set16(&r->rdx, (uint16_t)t);
            set8l(&r->rax, 0);
            break;
        }
        case 0x2F: break;
        default:
            known = 0;
            break;
        }
        /*
         * **A CALL'S RETURN IS A CHANCE TO DELIVER**, as an emulated port
         * access already was. Duke Nukem 3D waits for the card's first
         * interrupt by polling DOS's clock, and with INT 21h taking the
         * time interrupts are on in ring 0, so nearly every kernel tick
         * found the processor there rather than at ring 3 - where the
         * interrupt tail runs - and the card's interrupt was never
         * handed over in the two seconds it waited. A real machine takes
         * a pending interrupt at the instruction after the INT returns.
         */
        if (known) {
            if (g_dpmi_active) deliver(r);
            return 1;
        }
        kprintf("dpmi: INT %02xh not answered (AX=%04x)\n", (uint32_t)v,
                (uint32_t)AX(r));
        return 1;
    }
    if (r->int_no == 13 && r->err_code == 0 && (uint16_t)r->cs == g_cs
        && E32(r->rip) == STUB_CB && g_in_cb) {
        *r = g_cb_saved;
        g_vif = g_cb_vif;
        g_in_cb = 0;
        deliver(r);
        return 1;
    }
    if (r->int_no == 13 && r->err_code == 0 && (uint16_t)r->cs == g_cs && g_host
        && E32(r->rip) >= STUB_REFL && E32(r->rip) < STUB_REFL + 128
        && !((E32(r->rip) - STUB_REFL) & 15)) {
        /*
         * **A HANDLER CHAINING TO THE DEFAULT, ON A PARENT'S MACHINE**,
         * reaches what the parent's vector table says - a driver it left
         * resident - as DOS/4GW reflected an interrupt to real mode. Then
         * the stub's own EOI, which the real-mode handler gave the
         * parent's 8259 rather than this one.
         */
        uint8_t v = (uint8_t)(8 + (E32(r->rip) - STUB_REFL) / 16);
        if (g_host->hooked(v)) reflect(v);
        r->rip = E32(r->rip) + 1;
        return 1;
    }
    if (r->int_no == 13 && r->err_code == 0 && (uint16_t)r->cs == g_cs
        && E32(r->rip) == STUB_RET) {
        chain_returned(r);
        deliver(r);
        return 1;
    }
    if (r->int_no == 13 && r->err_code == 0 && emulate(r)) {
        deliver(r);
        return 1;
    }
    if (r->int_no == 14 && g_access != 2) {
        uint64_t cr2;
        __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));
        if (cr2 - ((uint64_t)g_base + 0xA0000) < 0x10000 && vga_insn(r)) {
            g_vga_traps++;
            deliver(r);
            return 1;
        }
        {
            const uint8_t *b = ptr((uint16_t)r->cs, E32(r->rip), 8);
            if (b)
                kprintf("dpmi: on video memory, %02x %02x %02x %02x %02x %02x "
                        "%02x %02x not done\n", b[0], b[1], b[2], b[3], b[4],
                        b[5], b[6], b[7]);
        }
    }

    fault(r, "the program faulted");
    return 1;
}

void dpmi_irq_tail(struct regs *r)
{
    static DWORD last;
    static uint32_t t0, c0, cl0, lv0, lg0, s0;
    DWORD now = timer_ms();

    end_if_asked(r);

    /* Where it is, now and then: the one thing that tells a program
       working hard from a program spinning on something it is owed. */
    if (mine((uint16_t)r->cs) && now - last >= 10000) {
        uint32_t want = (uint32_t)((now - last) * pit_hz() / 1000);
        uint32_t got = g_delivered[0] - t0;

        kprintf("dpmi: running at %08x, %u timer and %u keyboard "
                "interrupts so far, %u from the card, %u EOIs, timer at "
                "%u Hz\n",
                E32(r->rip), g_delivered[0], g_delivered[1],
                g_delivered[5] + g_delivered[7], g_eois, pit_hz());

        /*
         * **THE TIMER FALLING BEHIND SAYS WHY.** Two DOOM runs in fifteen
         * delivered a sixth of the timer's interrupts for a whole run, and
         * 18.6 could not say why; this line said so the first time it ran
         * during one - a handler held live for half a second at a time,
         * with its frame top eight megabytes above the stack pointer - and
         * that is what the stub in deliver() fixed. Of the chances to
         * deliver in the last ten seconds: how many found a CLI holding,
         * how many found a chain of handlers still running, how many were
         * let go of after half a second, and how many deliveries there
         * were, with the live chain's return point beside the stack.
         */
        if (last && now - last < 20000 && got <= g_delivered[0]
            && g_hooked[8] && got * 2 < want) {
            int n = (g_ret_next - 1) & 7;
            kprintf("dpmi: the timer is behind - %u of %u delivered; of %u "
                    "chances %u found a CLI holding and %u a handler live, "
                    "%u let go after 500 ms, %u deliveries; %d live, "
                    "returning to esp %08x, esp %08x\n",
                    got, want, g_n_chance - c0, g_n_cli - cl0,
                    g_n_live - lv0, g_n_letgo - lg0, g_n_sent - s0,
                    g_nframes, g_ret[n].used ? g_ret[n].esp : 0,
                    E32(r->rsp3));
        }
        last = now;
        t0 = g_delivered[0]; c0 = g_n_chance; cl0 = g_n_cli;
        lv0 = g_n_live; lg0 = g_n_letgo; s0 = g_n_sent;
    }

    /* The screen, at about the rate a VGA refreshed - from the page the
       CRTC is showing, so a game that flips pages never shows a page it
       is still drawing. */
    if (g_graphics && now - g_present_ms >= 28) {
        g_present_ms = now;
        present();
    }
    deliver(r);
}
/* ------------------------------------------------------------------ */
/* Starting one                                                       */
/* ------------------------------------------------------------------ */

int dpmi_can_run(const uint8_t *file, uint32_t len)
{
    struct le_image img;
    return le_probe(file, len, &img) == 0;
}

static void put_env(uint8_t *env, const char *path)
{
    /* BLASTER is how a game of the era found the card without probing:
       base, IRQ, DMA channel and type 3, a Sound Blaster 2.0. */
    static const char vars[] = "COMSPEC=C:\\COMMAND.COM\0"
                               "BLASTER=A220 I5 D1 T4\0\0";
    const char *sys = vfs_system_dir();
    int i, n = 0;

    /* PATH names the Windows directory, whichever vfs.c chose. */
    for (i = 0; "PATH="[i]; i++) env[n++] = (uint8_t)"PATH="[i];
    for (i = 0; sys[i]; i++) env[n++] = (uint8_t)sys[i];
    env[n++] = 0;
    for (i = 0; i < (int)sizeof(vars) - 1; i++) env[n++] = (uint8_t)vars[i];
    env[n++] = 1;
    env[n++] = 0;
    for (i = 0; path[i]; i++) env[n++] = (uint8_t)path[i];
    env[n] = 0;
}

/*
 * **DOS/4GW'S OWN LOADER, NAMING A PROGRAM, IS ANSWERED BY RUNNING THE
 * PROGRAM.** One Must Fall 2097's launcher starts `DOS4GW.EXE MASTER.DAT`,
 * the extender as a file with its program as an argument, rather than a
 * program bound to it - so the interpreter ran the real DOS/4GW under
 * its DPMI host at a millionth of the speed. The answer is the one 18.3
 * gave a bound program: be the extender rather than run theirs. A file
 * that is an MZ with no LE behind it and Rational's name in its first
 * kilobyte is the loader, and its first argument is the program, found
 * as the loader finds it - beside the current directory, .EXE if it has
 * no extension of its own.
 */
static int is_dos4g_loader(const uint8_t *f, uint32_t len)
{
    uint32_t i, end = len < 1024 ? len : 1024;

    if (len < 64 || f[0] != 'M' || f[1] != 'Z') return 0;
    for (i = 0; i + 6 <= end; i++)
        if (f[i] == 'D' && f[i + 1] == 'O' && f[i + 2] == 'S' && f[i + 3] == '/'
            && f[i + 4] == '4' && f[i + 5] == 'G')
            return 1;
    return 0;
}

/* The loader's argument as a path, and where the rest of the tail starts. */
static int loader_target(const char *args, const char *cwd, char *out, int max,
                         const char **rest)
{
    char name[80];
    int n = 0, k = 0, dot = 0, i;

    while (*args == ' ') args++;
    while (args[n] && args[n] != ' ' && n < (int)sizeof(name) - 5) {
        char ch = args[n];
        if (ch == '.') dot = 1;
        if (ch == '\\' || ch == '/' || ch == ':') dot = 0;
        name[n++] = ch;
    }
    name[n] = 0;
    if (!n) return -1;
    *rest = args + n;
    while (**rest == ' ') (*rest)++;
    if (!dot) { name[n++] = '.'; name[n++] = 'E'; name[n++] = 'X'; name[n++] = 'E'; name[n] = 0; }
    if (name[1] == ':') {
        scpy(out, name, max);
        return 0;
    }
    if (name[0] == '\\') {
        out[k++] = cwd[0]; out[k++] = ':';
    } else {
        for (i = 0; cwd[i] && k < max - 1; i++) out[k++] = cwd[i];
        if (k && out[k - 1] != '\\' && k < max - 1) out[k++] = '\\';
    }
    for (i = 0; name[i] && k < max - 1; i++) out[k++] = name[i];
    out[k] = 0;
    return 0;
}

int dpmi_run(const char *path, const char *args, const char *cwd,
             dpmi_out_fn outf, void *ctx)
{
    return dpmi_run_on(path, args, cwd, outf, ctx, 0);
}

int dpmi_run_on(const char *path, const char *args, const char *cwd,
                dpmi_out_fn outf, void *ctx, const struct dpmi_host *host)
{
    static int via_loader;
    struct vfs_dirent e;
    struct vfs_file *f;
    struct le_image img;
    uint8_t *file, *raw;
    uint64_t saved_ksp, saved_rsp0;
    uint32_t len;
    uint8_t *psp;
    int code, i;

    g_out = outf;
    g_out_ctx = ctx;

    if (g_dpmi_active) { out("Another MS-DOS program is running.\r\n", -1); return -1; }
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

    /* Not an extender's program: a real-mode one, which is dosrm.c's -
       unless it is DOS/4GW's own loader naming one. */
    if (le_probe(file, len, &img) != 0) {
        char target[96];
        const char *rest;
        int loader = !via_loader && is_dos4g_loader(file, len)
                     && loader_target(args, cwd, target, (int)sizeof(target), &rest) == 0
                     && vfs_stat(target, &e) == 0;

        kfree(file);
        g_out = 0;
        if (loader) {
            kprintf("dpmi: %s is DOS/4GW's loader; running %s on this extender\n",
                    path, target);
            via_loader = 1;
            code = dpmi_run_on(target, rest, cwd, outf, ctx, host);
            via_loader = 0;
            return code;
        }
        return -2;
    }

    g_host = host;
    raw = 0;
    if (host) {
        /* The parent's memory is the address space, whole; the program
           goes into the extended memory it lent, and the PSP, the
           environment, the stubs and a real-mode stack into the block of
           conventional memory it gave - see dpmi.h. */
        g_mem = host->mem;
        g_region = host->memsz;
        g_prog_at = host->ext_at;
        g_top = host->ext_at + host->ext_size;
        g_env_para = host->seg;
        g_psp_para = host->seg + 0x100u;
        g_stub = ((uint32_t)host->seg + 0x110u) << 4;
    } else {
        raw = kalloc_low(REGION + 4096);
        if (!raw) {
            kfree(file);
            out("Not enough memory for an MS-DOS program.\r\n", -1);
            return -1;
        }
        g_mem = (uint8_t *)(((uint64_t)raw + 4095) & ~4095ull);
        g_region = g_top = REGION;
        g_prog_at = PROG_AT;
        g_env_para = ENV_PARA;
        g_psp_para = PSP_PARA;
        g_stub = 0x500;
        for (len = 0; len < PROG_AT; len++) g_mem[len] = 0;
        bda_init();
    }
    g_base = (uint32_t)(uint64_t)g_mem;
    len = e.size;

    g_cs = ldt_alloc32(g_base, g_region, 1);
    g_ds = ldt_alloc32(g_base, g_region, 0);
    g_nsels = 0;
    if (!g_cs || !g_ds) {
        out("No descriptors for an MS-DOS program.\r\n", -1);
        code = -1;
        goto done;
    }

    if (le_load(file, len, &img, g_mem, g_top, g_prog_at, g_cs, g_ds) != 0) {
        out("The program's image could not be loaded.\r\n", -1);
        code = -1;
        goto done;
    }
    kprintf("dpmi: %s: %d objects, %d fixups, entry %08x stack %08x, image "
            "ends %08x\n", path, img.nobj, img.fixups, img.eip, img.esp,
            img.end);
    kfree(file);
    file = 0;

    g_heap = (img.end + 0xFFFF) & ~0xFFFFu;
    g_dos_next = DOSMEM_LO;
    for (i = 0; i < MAX_BLOCKS; i++) { g_blk[i].at = 0; g_blk[i].used = 0; }
    for (i = 0; i < 256; i++) {
        g_pmvec[i] = (i >= 8 && i < 16) ? (host ? STUB_REFL + 16u * (uint32_t)(i - 8) : STUB_IRQ)
                                         : STUB_IRET;
        g_pmvec_sel[i] = g_cs;
        g_hooked[i] = 0;
        g_rmvec[i] = 0;
    }
    {
        static const uint8_t irq[] = { 0x50, 0xB0, 0x20, 0xE6, 0x20, 0x58, 0xCF };
        for (i = 0; i < (int)sizeof(irq); i++) g_mem[STUB_IRQ + i] = irq[i];
        g_mem[STUB_IRET] = 0xCF;
        g_mem[STUB_RET] = 0xF4;
        g_mem[STUB_CB] = 0xF4;
        for (i = 0; i < 8; i++) {
            uint32_t k;
            g_mem[STUB_REFL + 16u * (uint32_t)i] = 0xF4;
            for (k = 0; k < sizeof(irq); k++)
                g_mem[STUB_REFL + 16u * (uint32_t)i + 1 + k] = irq[k];
        }
    }
    for (i = 0; i < 8; i++) g_ret[i].used = 0;
    g_ret_next = 0;
    g_pic_mask = 0; g_pit_div = host ? host->pit_div : 0; g_pit_hi = 0;
    g_irq0_pend = 0; g_irq0_acc = 0; g_irq0_ms = timer_ms();
    g_kbh = g_kbt = 0; g_kb_cur = 0; g_nframes = 0;
    adlib_start(adlib_clock());
    sb_start(adlib_clock(), sb_mem);
    mpu_start(adlib_clock());
    lpt_start(adlib_clock());
    dosmouse_start();
    g_sb_seen = 0;
    for (i = 0; i < 8; i++) g_seq[i] = 0;
    for (i = 0; i < 16; i++) g_gc[i] = 0;
    for (i = 0; i < 32; i++) g_crtc[i] = 0;
    g_seq[2] = 0x0F; g_seq[4] = 0x0E;
    g_mapped = -1; g_graphics = 0; g_vesa = 0; g_vga_traps = 0; g_end_asked = 0;
    g_in_cb = 0; g_cb_calls = 0;
    g_gc[8] = 0xFF; g_rphase = 0; g_access = 2;
    g_planes_raw = kalloc_low(0x80000 + 4096);
    if (!g_planes_raw) {
        out("Not enough memory for the video planes.\r\n", -1);
        code = -1;
        goto done;
    }
    g_planes = (uint8_t *)(((uint64_t)g_planes_raw + 4095) & ~4095ull);
    for (i = 0; i < 0x80000; i++) g_planes[i] = 0;
    for (i = 0; i < 64; i++) g_quiet[i] = 0;
    for (i = 0; i < MAX_FILES; i++) g_fh[i] = 0;
    scpy(g_cwd, cwd, sizeof(g_cwd));
    g_dta = g_psp_para * 16 + 0x80;
    g_vif = 1;
    g_cur = 0; g_cur_sp = 0; g_banner_row = 0; g_banner_seen = 0;
    g_delivered[0] = g_delivered[1] = 0;

    /* The PSP and the environment, in conventional memory. */
    psp = g_mem + g_psp_para * 16;
    put_env(g_mem + g_env_para * 16, path);
    g_env_sel = new_sel(g_env_para * 16, 0x1000, 0);
    g_psp_sel = new_sel(g_psp_para * 16, 0x100, 0);
    psp[0] = 0xCD; psp[1] = 0x20;
    psp[2] = 0x00; psp[3] = 0xA0;                   /* top of memory */
    psp[0x2C] = (uint8_t)g_env_sel;
    psp[0x2D] = (uint8_t)(g_env_sel >> 8);
    {
        int n = 0;
        while (args && args[n] && n < 125) { psp[0x82 + n] = (uint8_t)args[n]; n++; }
        psp[0x81] = ' ';
        psp[0x80] = (uint8_t)(n + 1);
        psp[0x82 + n] = 0x0D;
    }

    g_dpmi_sel[0] = g_cs;
    g_dpmi_sel[1] = g_ds;
    g_dpmi_sel[2] = g_ds;
    g_dpmi_sel[3] = g_psp_sel;
    g_dpmi_sel[4] = 0;
    g_dpmi_sel[5] = 0;

    kprintf("dpmi: entering %s at %04x:%08x, region at 0x%08x, %u KB heap%s\n",
            path, (uint32_t)g_cs, img.eip, g_base, heap_free() / 1024,
            host ? ", on its parent's machine" : "");

    saved_ksp  = g_call16_sp;
    saved_rsp0 = thread_get_rsp0();
    g_dpmi_active = 1;
    code = (int)dpmi_enter(img.eip, img.esp);
    g_dpmi_active = 0;
    g_call16_sp = saved_ksp;
    thread_set_rsp0(saved_rsp0);
    __asm__ volatile ("sti");

done:
    if (g_mem) { map_window(-1); window_access(2); }
    if (g_graphics) { g_graphics = 0; fb_hold(0); }
    if (g_planes_raw) { kfree(g_planes_raw); g_planes_raw = 0; g_planes = 0; }
    sb_stop();
    dosmouse_stop();
    adlib_stop();
    mpu_stop();
    lpt_stop();
    close_all();
    for (i = 0; i < g_nsels; i++) ldt_free(g_sels[i]);
    g_nsels = 0;
    if (g_cs) ldt_free(g_cs);
    if (g_ds) ldt_free(g_ds);
    g_cs = g_ds = 0;
    vm_revoke_user((uint64_t)g_base, g_region);
    if (raw) kfree(raw);
    g_host = 0;
    if (file) kfree(file);
    g_mem = 0;
    g_out = 0;
    return code;
}
