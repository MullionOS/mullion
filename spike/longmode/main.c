/*
 * main.c - the spike proper.
 *
 * One question: can a 64-bit long-mode kernel execute 16-bit protected
 * mode code out of an LDT, at ring 3, and be re-entered by a software
 * interrupt from it? That is exactly what the kernel does today in 32-bit
 * protected mode, and whether it survives the move to long mode decides
 * whether this project can be 64-bit at all.
 *
 * The answer goes to the serial line first, because that works before
 * anything else does and survives a fault mid-paint. It also goes to the
 * screen, in letters big enough to read across a room, because a machine
 * built this decade has no COM port and a verdict nobody can see is not
 * a verdict.
 */

typedef unsigned char      uint8_t;
typedef unsigned short     uint16_t;
typedef unsigned int       uint32_t;
typedef unsigned long long uint64_t;

/* From font8_data.c, which mkfont8.py generates. */
extern const char          g_font8_order[];
extern const unsigned char g_font8[][8];

/* From boot.S and low.S. */
extern uint64_t gdt64[];
extern uint64_t pml4[];
extern char     istack_top[];
extern char     seg16_base[];
extern uint64_t g_ax1, g_ax2, g_reached16;

void spike_enter16(void);
void isr48(void);
void isr49(void);
void isr0(void);  void isr1(void);  void isr2(void);  void isr3(void);
void isr4(void);  void isr5(void);  void isr6(void);  void isr7(void);
void isr8(void);  void isr9(void);  void isr10(void); void isr11(void);
void isr12(void); void isr13(void); void isr14(void); void isr15(void);
void isr16(void); void isr17(void); void isr18(void); void isr19(void);

/* ---- serial ------------------------------------------------------- */

#define COM1 0x3F8

static void outb(uint16_t port, uint8_t v)
{
    __asm__ volatile ("outb %0, %1" :: "a"(v), "Nd"(port));
}

static uint8_t inb(uint16_t port)
{
    uint8_t v;
    __asm__ volatile ("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

static void ser_init(void)
{
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x80);
    outb(COM1 + 0, 0x03);       /* 38400 baud */
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);       /* 8N1 */
    outb(COM1 + 2, 0xC7);
    outb(COM1 + 4, 0x0B);
}

static void ser_putc(char c)
{
    while (!(inb(COM1 + 5) & 0x20)) { }
    outb(COM1, (uint8_t)c);
    if (c == '\n') ser_putc('\r');
}

static void ser_puts(const char *s)
{
    while (*s) ser_putc(*s++);
}

static void ser_hex(uint64_t v, int digits)
{
    static const char d[] = "0123456789abcdef";
    int i;

    ser_puts("0x");
    for (i = digits - 1; i >= 0; i--)
        ser_putc(d[(v >> (i * 4)) & 0xF]);
}

static void ser_line(const char *s, uint64_t v, int digits)
{
    ser_puts(s);
    ser_hex(v, digits);
    ser_putc('\n');
}

/* ---- the screen ---------------------------------------------------- */

/*
 * Multiboot2 reports the framebuffer in a tag, and the tags are a walk
 * rather than a structure: each is {type, size} followed by its payload,
 * and each is padded up to an eight-byte boundary. Type 8 is the
 * framebuffer; type 0 ends the list.
 */
#define MB_TAG_END          0
#define MB_TAG_FRAMEBUFFER  8
#define MB_FB_TYPE_RGB      1

/* How far boot.S identity maps up front. Anything outside this has to be
   mapped before it is touched, which map_range below does. */
#define MAPPED_LIMIT        0x100000000ull

/*
 * Page table pages for mapping a framebuffer that sits outside the
 * initial four gigabytes. Real firmware can put one anywhere, and a
 * framebuffer we cannot address is a machine we cannot report from.
 */
static uint64_t g_pool[4][512] __attribute__((aligned(4096)));
static int      g_pool_used;

static uint64_t *pool_page(void)
{
    uint64_t *p;
    int i;

    if (g_pool_used >= (int)(sizeof(g_pool) / sizeof(g_pool[0]))) return 0;
    p = g_pool[g_pool_used++];
    for (i = 0; i < 512; i++) p[i] = 0;
    return p;
}

/* The next table down, creating it if this entry is empty. */
static uint64_t *table_at(uint64_t *table, unsigned index)
{
    uint64_t e = table[index];
    uint64_t *next;

    if (e & 1) return (uint64_t *)(e & 0x000FFFFFFFFFF000ull);

    next = pool_page();
    if (!next) return 0;
    table[index] = (uint64_t)next | 3;       /* present, writable */
    return next;
}

/* Identity map a physical range with 2MB pages. Kernel-only: nothing at
   ring 3 has any business in a framebuffer. */
static int map_range(uint64_t phys, uint64_t bytes)
{
    uint64_t a   = phys & ~0x1FFFFFull;
    uint64_t end = phys + bytes;

    for (; a < end; a += 0x200000) {
        uint64_t *pdpt = table_at(pml4, (unsigned)((a >> 39) & 511));
        uint64_t *pd;

        if (!pdpt) return 0;
        pd = table_at(pdpt, (unsigned)((a >> 30) & 511));
        if (!pd) return 0;

        pd[(a >> 21) & 511] = a | 0x83;      /* present, writable, 2MB */
    }

    /* Reload CR3 to drop the stale translations. */
    __asm__ volatile ("mov %%cr3, %%rax; mov %%rax, %%cr3" ::: "rax", "memory");
    return 1;
}

static uint8_t  *g_fb;
static uint32_t  g_fb_w, g_fb_h, g_fb_pitch, g_fb_bytes;

/*
 * Where the colour components live inside a pixel. Assuming 32-bit
 * 0x00RRGGBB was wrong on the first firmware that was asked: OVMF handed
 * over 800x600 at 24 bits. The tag says where the fields are, so read it
 * rather than guessing, and any depth the firmware offers works.
 */
static uint8_t g_r_pos, g_r_size, g_g_pos, g_g_size, g_b_pos, g_b_size;

static uint32_t fb_rgb(uint8_t r, uint8_t g, uint8_t b)
{
    return ((uint32_t)(r >> (8 - g_r_size)) << g_r_pos)
         | ((uint32_t)(g >> (8 - g_g_size)) << g_g_pos)
         | ((uint32_t)(b >> (8 - g_b_size)) << g_b_pos);
}

static void fb_put(uint32_t x, uint32_t y, uint32_t pixel)
{
    uint8_t *p;
    uint32_t i;

    if (x >= g_fb_w || y >= g_fb_h) return;

    p = g_fb + y * g_fb_pitch + x * g_fb_bytes;
    for (i = 0; i < g_fb_bytes; i++)
        p[i] = (uint8_t)(pixel >> (i * 8));
}

static void fb_find(uint64_t mbi)
{
    uint32_t off;

    if (!mbi) return;

    /* The first eight bytes are total_size and a reserved word. */
    for (off = 8;;) {
        const uint8_t *tag = (const uint8_t *)(mbi + off);
        uint32_t type = *(const uint32_t *)tag;
        uint32_t size = *(const uint32_t *)(tag + 4);

        if (type == MB_TAG_END || size < 8) break;

        if (type == MB_TAG_FRAMEBUFFER) {
            uint64_t addr  = *(const uint64_t *)(tag + 8);
            uint32_t pitch = *(const uint32_t *)(tag + 16);
            uint32_t w     = *(const uint32_t *)(tag + 20);
            uint32_t h     = *(const uint32_t *)(tag + 24);
            uint8_t  bpp   = *(tag + 28);
            uint8_t  fbt   = *(tag + 29);

            ser_line("spike: framebuffer at ", addr, 16);
            ser_line("spike:   width  ", w, 4);
            ser_line("spike:   height ", h, 4);
            ser_line("spike:   bpp    ", bpp, 2);

            /*
             * Anything outside the initial four gigabytes has to be
             * mapped before it is touched. Real firmware is free to put a
             * framebuffer high, and being unable to address it means
             * being unable to report anything at all on a machine with no
             * serial port.
             */
            if (addr + (uint64_t)h * pitch > MAPPED_LIMIT) {
                ser_puts("spike:   above the initial map, mapping it\n");
                if (!map_range(addr, (uint64_t)h * pitch)) {
                    ser_puts("spike:   could not map it\n");
                    return;
                }
            }

            /* A linear RGB layout at a depth addressable a byte at a
               time. The serial line still carries the answer if not. */
            if (fbt == MB_FB_TYPE_RGB && bpp >= 16 && bpp <= 32) {
                g_fb       = (uint8_t *)addr;
                g_fb_w     = w;
                g_fb_h     = h;
                g_fb_pitch = pitch;
                g_fb_bytes = (bpp + 7) / 8;

                g_r_pos  = *(tag + 32);
                g_r_size = *(tag + 33);
                g_g_pos  = *(tag + 34);
                g_g_size = *(tag + 35);
                g_b_pos  = *(tag + 36);
                g_b_size = *(tag + 37);

                if (!g_r_size || !g_g_size || !g_b_size) {
                    ser_puts("spike:   colour field sizes are zero\n");
                    g_fb = 0;
                }
            } else {
                ser_puts("spike:   not a usable linear RGB mode\n");
            }
            return;
        }

        off += (size + 7) & ~7u;
    }
}

static void fb_clear(uint32_t colour)
{
    uint32_t x, y;

    if (!g_fb) return;
    for (y = 0; y < g_fb_h; y++)
        for (x = 0; x < g_fb_w; x++)
            fb_put(x, y, colour);
}

/*
 * A character the font does not cover must come out VISIBLY wrong, not
 * blank. Returning the space glyph is what the first version did, and it
 * silently ate five letters out of the verdict: the screen read
 * "16 BI RA I L DE" and looked like a rendering bug rather than a
 * missing glyph. -1 means "draw the box instead".
 */
static int glyph_index(char c)
{
    int i;

    for (i = 0; g_font8_order[i]; i++)
        if (g_font8_order[i] == c) return i;
    return -1;
}

/* One character, scaled up by whole pixels so it reads across a room. */
static void fb_glyph(uint32_t px, uint32_t py, char c, uint32_t colour,
                     uint32_t scale)
{
    /* A hollow box, drawn for any character the font does not have. */
    static const unsigned char missing[8] = {
        0xFC, 0x84, 0x84, 0x84, 0x84, 0x84, 0xFC, 0x00
    };
    int gi = glyph_index(c);
    const unsigned char *rows = gi < 0 ? missing : g_font8[gi];
    uint32_t gx, gy, sx, sy;

    for (gy = 0; gy < 8; gy++) {
        for (gx = 0; gx < 8; gx++) {
            if (!(rows[gy] & (0x80 >> gx))) continue;

            for (sy = 0; sy < scale; sy++)
                for (sx = 0; sx < scale; sx++)
                    fb_put(px + gx * scale + sx,
                           py + gy * scale + sy, colour);
        }
    }
}

static void fb_text(uint32_t px, uint32_t py, const char *s, uint32_t colour,
                    uint32_t scale)
{
    if (!g_fb) return;
    for (; *s; s++) {
        fb_glyph(px, py, *s, colour, scale);
        px += 8 * scale;
    }
}

/* Centred, because a verdict off the side of the screen is no better
   than no verdict. */
static void fb_text_centre(uint32_t py, const char *s, uint32_t colour,
                           uint32_t scale)
{
    uint32_t n = 0;
    const char *p = s;

    if (!g_fb) return;
    while (*p++) n++;
    fb_text((g_fb_w - n * 8 * scale) / 2, py, s, colour, scale);
}

static void fb_hex(uint32_t px, uint32_t py, uint64_t v, int digits,
                   uint32_t colour, uint32_t scale)
{
    static const char d[] = "0123456789ABCDEF";
    int i;

    if (!g_fb) return;
    for (i = digits - 1; i >= 0; i--) {
        fb_glyph(px, py, d[(v >> (i * 4)) & 0xF], colour, scale);
        px += 8 * scale;
    }
}

/* ---- descriptors -------------------------------------------------- */

struct tss64 {
    uint32_t reserved0;
    uint64_t rsp[3];
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
} __attribute__((packed));

struct idt_gate {
    uint16_t off_lo;
    uint16_t sel;
    uint8_t  ist;
    uint8_t  attr;
    uint16_t off_mid;
    uint32_t off_hi;
    uint32_t reserved;
} __attribute__((packed));

struct table_ptr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

static struct tss64    g_tss;
static struct idt_gate g_idt[256];
static uint64_t        g_ldt[4];

/*
 * An ordinary 8-byte descriptor. The 16-bit entries are the interesting
 * ones: D/B must be 0 or the processor decodes the 16-bit code as 32-bit,
 * and L must be 0 or it decodes it as 64-bit. Both wrong bits produce the
 * same symptom, which is a fault on the first instruction.
 */
static uint64_t desc(uint32_t base, uint32_t limit, uint8_t access, uint8_t flags)
{
    uint64_t d = 0;

    d |= (uint64_t)(limit & 0xFFFF);
    d |= (uint64_t)(base & 0xFFFF) << 16;
    d |= (uint64_t)((base >> 16) & 0xFF) << 32;
    d |= (uint64_t)access << 40;
    d |= (uint64_t)((limit >> 16) & 0x0F) << 48;
    d |= (uint64_t)(flags & 0xF0) << 48;
    d |= (uint64_t)((base >> 24) & 0xFF) << 56;
    return d;
}

/*
 * A system descriptor - LDT or TSS - is sixteen bytes in long mode, not
 * eight. Writing an eight-byte one and loading it is a fault with a
 * confusing error code.
 */
static void sys_desc(uint64_t *slot, uint64_t base, uint32_t limit, uint8_t type)
{
    slot[0] = desc((uint32_t)(base & 0xFFFFFFFF), limit, type, 0x00);
    slot[1] = (uint64_t)(base >> 32);
}

static void set_gate(int vec, void (*handler)(void), uint8_t attr)
{
    uint64_t a = (uint64_t)handler;

    g_idt[vec].off_lo  = (uint16_t)(a & 0xFFFF);
    g_idt[vec].sel     = 0x08;          /* 64-bit kernel code */
    g_idt[vec].ist     = 0;
    g_idt[vec].attr    = attr;
    g_idt[vec].off_mid = (uint16_t)((a >> 16) & 0xFFFF);
    g_idt[vec].off_hi  = (uint32_t)(a >> 32);
    g_idt[vec].reserved = 0;
}

/* ---- the verdict, in a form a room can read ------------------------ */

/*
 * Green means the kernel may be 64-bit. Red means it may not. Everything
 * else on the screen is detail for whoever has to work out why. The
 * colours are composed for whatever pixel layout the firmware gave us,
 * so they are built here rather than being constants.
 */
static void screen_pass(void)
{
    uint32_t ink = fb_rgb(255, 255, 255);

    fb_clear(fb_rgb(0, 128, 0));
    fb_text_centre(g_fb_h / 2 - 60, "PASS", ink, 8);
    fb_text_centre(g_fb_h / 2 + 20, "16 BIT RAN IN LONG MODE", ink, 2);
}

static void screen_fail(uint64_t vec, uint64_t err, uint64_t cs, int started)
{
    uint32_t ink = fb_rgb(255, 255, 255);
    uint32_t y;

    fb_clear(fb_rgb(160, 0, 0));
    fb_text_centre(g_fb_h / 2 - 90, "FAIL", ink, 8);

    y = g_fb_h / 2 - 10;
    fb_text(40, y, "VEC ", ink, 2);
    fb_hex(40 + 4 * 16, y, vec, 2, ink, 2);

    y += 24;
    fb_text(40, y, "ERR ", ink, 2);
    fb_hex(40 + 4 * 16, y, err, 4, ink, 2);

    y += 24;
    fb_text(40, y, "CS ", ink, 2);
    fb_hex(40 + 4 * 16, y, cs, 4, ink, 2);

    y += 36;
    fb_text_centre(y, started ? "16 BIT STARTED" : "16 BIT NEVER STARTED",
                   ink, 2);
}

/* ---- what an exception says --------------------------------------- */

static const char *exc_name(uint64_t v)
{
    switch (v) {
    case 6:  return "invalid opcode";
    case 11: return "segment not present";
    case 12: return "stack fault";
    case 13: return "general protection";
    case 14: return "page fault";
    default: return "exception";
    }
}

void exc_report(uint64_t vec, uint64_t err, uint64_t rip, uint64_t cs)
{
    static int reporting;

    /*
     * A fault while reporting a fault must not report it again. The first
     * version had no guard and painted the failure screen into an
     * unmapped framebuffer, so every report faulted and the machine
     * reported forever. Say so once on the serial line and stop.
     */
    if (reporting) {
        ser_puts("spike: FAULT while reporting a fault, stopping\n");
        for (;;) __asm__ volatile ("cli; hlt");
    }
    reporting = 1;

    ser_puts("\nspike: FAULT - ");
    ser_puts(exc_name(vec));
    ser_putc('\n');
    ser_line("spike:   vector     ", vec, 2);
    ser_line("spike:   error code ", err, 4);
    ser_line("spike:   cs         ", cs, 4);
    ser_line("spike:   rip        ", rip, 16);

    if (vec == 13 && err != 0)
        ser_line("spike:   offending selector ", err & 0xFFF8, 4);

    if (g_reached16)
        ser_puts("spike: 16-bit code did start, so the fault is later\n");
    else
        ser_puts("spike: 16-bit code never started\n");

    ser_puts("spike: VERDICT - long mode will NOT run our 16-bit code\n");

    screen_fail(vec, err, cs, g_reached16 != 0);
}

/* ---- the test ------------------------------------------------------ */

void kmain64(uint64_t mbi)
{
    struct table_ptr p;
    uint64_t base16 = (uint64_t)seg16_base;
    int i;
    void (*const exc[20])(void) = {
        isr0,  isr1,  isr2,  isr3,  isr4,  isr5,  isr6,  isr7,
        isr8,  isr9,  isr10, isr11, isr12, isr13, isr14, isr15,
        isr16, isr17, isr18, isr19
    };

    ser_init();
    ser_puts("\nspike: long mode reached, 64-bit code running\n");

    /* Before anything that can fault, so that a fault has a screen to
       report itself on. */
    fb_find(mbi);
    if (!g_fb) ser_puts("spike: no usable framebuffer, serial only\n");

    /*
     * Checkpoint one. From here the screen is the only thing most
     * machines can say anything with, so it says something as early as
     * possible: a black screen then means the kernel never ran or never
     * got a framebuffer, which is a different problem from anything
     * below and is worth being able to tell apart.
     */
    fb_clear(fb_rgb(0, 0, 160));
    fb_text_centre(g_fb_h / 2 - 40, "1 VIDEO", fb_rgb(255, 255, 255), 4);

    ser_line("spike: 16-bit segment base ", base16, 16);

    if (base16 >> 32) {
        ser_puts("spike: segment base is above 4GB, which a descriptor "
                 "cannot hold\n");
        return;
    }

    /* The TSS exists only to give an interrupt from ring 3 a stack. */
    for (i = 0; i < (int)sizeof(g_tss); i++) ((char *)&g_tss)[i] = 0;
    g_tss.rsp[0] = (uint64_t)istack_top;
    g_tss.iomap_base = (uint16_t)sizeof(g_tss);
    sys_desc(&gdt64[4], (uint64_t)&g_tss, sizeof(g_tss) - 1, 0x89);

    /*
     * The two descriptors the whole question turns on. Access 0xFA is a
     * present, DPL 3, readable code segment; 0xF2 is its writable data
     * counterpart. Flags 0x00 means byte granularity with D/B and L both
     * clear, which is what makes them sixteen-bit.
     */
    g_ldt[0] = 0;
    g_ldt[1] = desc((uint32_t)base16, 0xFFFF, 0xFA, 0x00);

#ifdef SPIKE_FORCE_FAIL
    /*
     * Break the code descriptor on purpose, so the failure screen can be
     * looked at rather than assumed. Clearing the present bit faults on
     * the IRETQ with the selector in the error code, which is the same
     * shape a genuine rejection would take.
     *
     *   make clean && make CFLAGS_EXTRA=-DSPIKE_FORCE_FAIL iso
     */
    g_ldt[1] = desc((uint32_t)base16, 0xFFFF, 0x7A, 0x00);
#endif

    g_ldt[2] = desc((uint32_t)base16, 0xFFFF, 0xF2, 0x00);
    g_ldt[3] = 0;
    sys_desc(&gdt64[6], (uint64_t)g_ldt, sizeof(g_ldt) - 1, 0x82);

    ser_line("spike: ldt code descriptor ", g_ldt[1], 16);
    ser_line("spike: ldt data descriptor ", g_ldt[2], 16);

    for (i = 0; i < 256; i++) set_gate(i, isr48, 0x8E);
    for (i = 0; i < 20; i++)  set_gate(i, exc[i], 0x8E);

    /* DPL 3, or the software interrupt from ring 3 is itself a #GP. */
    set_gate(0x30, isr48, 0xEE);
    set_gate(0x31, isr49, 0xEE);

    p.limit = sizeof(g_idt) - 1;
    p.base  = (uint64_t)g_idt;
    __asm__ volatile ("lidt %0" :: "m"(p));

    __asm__ volatile ("ltr %%ax"  :: "a"((uint16_t)0x20));
    __asm__ volatile ("lldt %%ax" :: "a"((uint16_t)0x30));

    ser_puts("spike: tss and ldt loaded, dropping to 16-bit ring 3\n");

    /*
     * Checkpoint two: every descriptor table is loaded and the very next
     * thing is the IRETQ into 16-bit code. If the screen stops here, the
     * processor went somewhere undefined without even raising a fault,
     * which is the one outcome none of the exception handlers can catch.
     */
    fb_clear(fb_rgb(160, 120, 0));
    fb_text_centre(g_fb_h / 2 - 40, "2 ENTERING 16 BIT",
                   fb_rgb(255, 255, 255), 3);

    spike_enter16();

    /* Only an INT 0x31 from the 16-bit code gets here. */
    ser_puts("spike: returned from 16-bit code\n");
    ser_line("spike:   checkpoint ax ", g_ax1 & 0xFFFF, 4);
    ser_line("spike:   final ax      ", g_ax2 & 0xFFFF, 4);

    if ((g_ax1 & 0xFFFF) != 0x2345) {
        ser_puts("spike: VERDICT - reached 16-bit code but it computed "
                 "the wrong value\n");
        screen_fail(0, g_ax1 & 0xFFFF, 0, 1);
        return;
    }
    if ((g_ax2 & 0xFFFF) != 0x3456) {
        ser_puts("spike: 16-bit execution works, but the segmented memory "
                 "read does not\n");
        ser_puts("spike: VERDICT - PARTIAL\n");
        screen_fail(0, g_ax2 & 0xFFFF, 0, 1);
        return;
    }

    ser_puts("spike: 16-bit code ran at ring 3 in compatibility mode,\n");
    ser_puts("spike: addressed memory through its own segment, and trapped\n");
    ser_puts("spike: back into the 64-bit kernel twice.\n");
    ser_puts("spike: VERDICT - OK, option B works on this processor\n");

    screen_pass();
}
