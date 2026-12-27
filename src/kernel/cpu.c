/*
 * cpu.c - ask the processor what it is, then turn on what is useful.
 *
 * Until milestone 12.8 this kernel ran with SSE switched off at the
 * hardware level, which was fine while the only code that ran was its own
 * and 16-bit. It stops being fine the moment anything compiled by an
 * ordinary toolchain runs, because the x86-64 System V ABI passes floats
 * and doubles in XMM registers: SSE2 is part of the calling convention on
 * this architecture, not an extension to it.
 *
 * Everything here is discovered rather than assumed. The floor for this
 * project is a 2011 machine and there is no ceiling, so the right shape
 * is "enable what this processor has" rather than "require what a Sandy
 * Bridge had".
 */

#include "cpu.h"
#include "serial.h"
#include "io.h"
#include "pci.h"
#include "sensors.h"

#define CR0_MP      (1u << 1)
#define CR0_EM      (1u << 2)
#define CR0_NE      (1u << 5)
#define CR0_WP      (1u << 16)
#define CR4_OSFXSR  (1u << 9)
#define CR4_OSXMMEX (1u << 10)
#define CR4_SMEP    (1u << 20)
#define CR4_SMAP    (1u << 21)
#define CR4_OSXSAVE (1u << 18)

#define EFER_MSR    0xC0000080u
#define PAT_MSR     0x00000277u
#define EFER_NXE    (1u << 11)

#define XCR0_X87    0x1ull
#define XCR0_SSE    0x2ull
#define XCR0_AVX    0x4ull

static uint32_t g_features;
static uint32_t g_fpu_size = 512;       /* an FXSAVE area, until told better */
static uint64_t g_xcr0;
static int      g_use_xsave;

/* ------------------------------------------------------------------ */

static void cpuid(uint32_t leaf, uint32_t sub, uint32_t *a, uint32_t *b,
                  uint32_t *c, uint32_t *d)
{
    __asm__ volatile ("cpuid"
                      : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d)
                      : "a"(leaf), "c"(sub));
}

static uint64_t read_cr0(void)
{
    uint64_t v;
    __asm__ volatile ("mov %%cr0, %0" : "=r"(v));
    return v;
}

static void write_cr0(uint64_t v)
{
    __asm__ volatile ("mov %0, %%cr0" :: "r"(v) : "memory");
}

static uint64_t read_cr4(void)
{
    uint64_t v;
    __asm__ volatile ("mov %%cr4, %0" : "=r"(v));
    return v;
}

static void write_cr4(uint64_t v)
{
    __asm__ volatile ("mov %0, %%cr4" :: "r"(v) : "memory");
}

static uint64_t read_msr(uint32_t msr)
{
    uint32_t lo, hi;
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}

static void write_msr(uint32_t msr, uint64_t v)
{
    __asm__ volatile ("wrmsr" :: "c"(msr), "a"((uint32_t)v),
                      "d"((uint32_t)(v >> 32)));
}

static void write_xcr0(uint64_t v)
{
    __asm__ volatile ("xsetbv" :: "c"(0u), "a"((uint32_t)v),
                      "d"((uint32_t)(v >> 32)));
}

/* ------------------------------------------------------------------ */

/*
 * Another processor, SMP stage 1: the state cpu_init gave the first one,
 * copied rather than worked out again - CR0, CR4, EFER, the PAT and
 * XCR0 - because a processor that disagrees with another about the PAT
 * or about which XSAVE components exist is a bug that waits for the
 * first time the two touch the same page. Captured on the first
 * processor just before the others are started.
 */
static uint64_t g_ap_cr0, g_ap_cr4, g_ap_efer, g_ap_pat;

void cpu_ap_capture(void)
{
    uint64_t v;

    __asm__ volatile ("mov %%cr0, %0" : "=r"(v));
    g_ap_cr0  = v;
    g_ap_cr4  = read_cr4();
    g_ap_efer = read_msr(EFER_MSR);
    g_ap_pat  = (g_features & CPU_PAT) ? read_msr(PAT_MSR) : 0;
}

void cpu_init_ap(void)
{
    write_cr0(g_ap_cr0);
    write_cr4(g_ap_cr4);
    write_msr(EFER_MSR, g_ap_efer);
    if (g_features & CPU_PAT) write_msr(PAT_MSR, g_ap_pat);
    if (g_features & CPU_XSAVE) write_xcr0(g_xcr0);
    __asm__ volatile ("fninit");
}

void cpu_init(void)
{
    uint32_t a, b, c, d;
    uint64_t cr0, cr4;

    /*
     * CR0.WP: a read-only page is read-only to the kernel too. boot.S
     * never set it, so it was whatever the firmware left - clear after
     * GRUB under a BIOS, set under UEFI - and a kernel write into a
     * process's read-only page worked on one and faulted on the other.
     * The file mapping in vma.c did exactly that, and it was found by
     * the first full self-test boot under UEFI firmware, in December
     * 2026. Set here, so every machine behaves alike; the other
     * processors copy this CR0 (cpu_ap_capture).
     */
    write_cr0(read_cr0() | CR0_WP);

    cpuid(1, 0, &a, &b, &c, &d);
    if (d & (1u << 25)) g_features |= CPU_SSE;
    if (d & (1u << 26)) g_features |= CPU_SSE2;
    if (c & (1u << 26)) g_features |= CPU_XSAVE;
    if (c & (1u << 28)) g_features |= CPU_AVX;
    if (c & (1u << 30)) g_features |= CPU_RDRAND;
    if (d & (1u << 16)) g_features |= CPU_PAT;
    if (c & (1u << 31)) g_features |= CPU_HYPERVISOR;

    cpuid(7, 0, &a, &b, &c, &d);
    if (b & (1u << 5))  g_features |= CPU_AVX2;
    if (b & (1u << 7))  g_features |= CPU_SMEP;
    if (b & (1u << 18)) g_features |= CPU_RDSEED;
    if (b & (1u << 20)) g_features |= CPU_SMAP;

    cpuid(0x80000001u, 0, &a, &b, &c, &d);
    if (d & (1u << 20)) g_features |= CPU_NX;
    if (d & (1u << 29)) g_features |= CPU_LONG;
    cpuid(0x80000000u, 0, &a, &b, &c, &d);
    if (a >= 0x80000007u) {
        cpuid(0x80000007u, 0, &a, &b, &c, &d);
        if (d & (1u << 8)) g_features |= CPU_TSC_INV;
    }

    if (!(g_features & CPU_SSE2)) {
        /* Every x86-64 processor has SSE2 - it is in the architecture
           definition - so this means the CPUID answer is not to be
           believed rather than that the feature is missing. */
        kprintf("cpu: no SSE2 on an x86-64 processor, which cannot be "
                "right; leaving it off\n");
        return;
    }

    /*
     * CR0.EM asks for x87 instructions to be trapped and emulated, and
     * with it set an SSE instruction is an invalid opcode. MP pairs with
     * TS for lazy switching, which is not done here: state is saved
     * eagerly, because lazy FPU switching is a class of bug that only
     * shows up under load.
     *
     * **NE IS WHAT MAKES AN FPU ERROR AN EXCEPTION**, added in milestone
     * 16.11 when 16-bit code first ran real arithmetic. Without it the
     * processor reports an unmasked floating-point error the way a 1987
     * PC did - by asserting FERR# and waiting for the interrupt
     * controller to turn it into IRQ13 - and there is no such wiring
     * here, so the error would be dropped and the program would carry on
     * with a wrong number. With NE the same error is #MF on vector 16,
     * which `idt.c` already names and which 16.7 already turns into the
     * end of the offending task rather than the end of the machine.
     */
    cr0 = read_cr0();
    cr0 &= ~(uint64_t)CR0_EM;
    cr0 |= CR0_MP | CR0_NE;
    write_cr0(cr0);

    /*
     * **AND THE x87 IS PUT IN A KNOWN STATE RATHER THAN INHERITED.**
     * What the firmware and GRUB leave behind is not defined anywhere,
     * and a control word that arrives with, say, single precision or a
     * non-default rounding mode selected produces arithmetic that is
     * wrong in the last place and right everywhere else - the exact
     * failure 16.3 warned about, arriving from the one direction the
     * loader cannot see. FNINIT is one instruction and it settles the
     * control word at 0x037F, the tag word to empty and every exception
     * to masked, which is what a Win16 program of 1993 expected to find.
     */
    __asm__ volatile ("fninit");

    /*
     * OSFXSR says the operating system has an FXSAVE area for it, which
     * is the flag that actually makes SSE instructions legal. OSXMMEXCPT
     * routes SIMD floating-point errors to vector 19 rather than making
     * them an invalid opcode, which is the difference between a
     * diagnosable fault and a baffling one.
     */
    cr4 = read_cr4();
    cr4 |= CR4_OSFXSR | CR4_OSXMMEX;

    /*
     * SMEP stops the kernel executing a page that ring 3 can reach. It
     * pairs exactly with what 12.5 did to the identity map and costs
     * nothing.
     *
     * SMAP is deliberately NOT enabled. It would trap the kernel READING
     * user memory, and this kernel does that constantly and by design:
     * every far pointer a Win16 program hands to the file API is
     * dereferenced through seg_pointer. Turning SMAP on means wrapping
     * every one of those in STAC/CLAC, which is real work for a real
     * benefit and is not free the way SMEP is.
     */
    if (g_features & CPU_SMEP) cr4 |= CR4_SMEP;

    if (g_features & CPU_XSAVE) cr4 |= CR4_OSXSAVE;
    write_cr4(cr4);

    /*
     * NX. Enabling it in EFER changes nothing on its own, because
     * nothing sets bit 63 of a page table entry yet - what it does is
     * make the bit mean something, so that marking data non-executable
     * becomes available rather than needing a second decision later.
     */
    if (g_features & CPU_NX)
        write_msr(EFER_MSR, read_msr(EFER_MSR) | EFER_NXE);

    /*
     * **WRITE-COMBINING, FOR THE PANEL.** On real hardware the
     * framebuffer is uncached, so every store to it is a bus transaction
     * of its own; a DOS game's 320 by 200 drawn three times over is
     * 576,000 of them a frame, and on the first notebook that was most
     * of the machine. PAT entry 1 - a page with PWT set and PCD clear -
     * is write-through at power-on and nothing here uses it, so it is
     * made write-combining (01h), which is what Linux does with the same
     * entry for the same reason. vm_write_combine marks the panel's
     * pages with it, and WC in the PAT wins over an uncached MTRR.
     */
    if (g_features & CPU_PAT) {
        uint64_t pat = read_msr(PAT_MSR);
        pat = (pat & ~(0xFFull << 8)) | (0x01ull << 8);
        write_msr(PAT_MSR, pat);
    }

    /*
     * XSAVE, and with it AVX. This has to be all or nothing: enabling
     * AVX in XCR0 while saving state with FXSAVE would preserve the low
     * halves of the YMM registers and silently lose the high ones, which
     * is worse than not having AVX at all.
     */
    if (g_features & CPU_XSAVE) {
        g_xcr0 = XCR0_X87 | XCR0_SSE;
        if (g_features & CPU_AVX) g_xcr0 |= XCR0_AVX;
        write_xcr0(g_xcr0);

        /* With XCR0 set, leaf 0x0D says how much room the enabled
           components actually need. Reading it before setting XCR0
           would give the answer for the wrong set. */
        cpuid(0x0D, 0, &a, &b, &c, &d);
        if (b >= 512 && b <= 16384) {
            g_fpu_size  = b;
            g_use_xsave = 1;
        } else {
            kprintf("cpu: XSAVE wants %u bytes, which is not believable; "
                    "using FXSAVE\n", b);
            g_features &= ~(uint32_t)(CPU_AVX | CPU_AVX2);
        }
    }

    /*
     * The control word is read back rather than assumed. FNINIT cannot
     * really fail, but "a check that cannot fail proves nothing" and
     * this one costs two instructions: it is the only evidence in the
     * boot log that the coprocessor 16.11 depends on is both present and
     * answering.
     */
    {
        uint16_t cw = 0;

        __asm__ volatile ("fnstcw %0" : "=m"(cw));
        if (cw != 0x037F)
            kprintf("cpu: x87 control word is %04x after FNINIT, not 037f\n",
                    (uint32_t)cw);
        else
            kprintf("cpu: x87 initialised, control word 037f\n");
    }

    kprintf("cpu: SSE2%s%s%s%s%s%s%s%s, %u byte state via %s\n",
            (g_features & CPU_TSC_INV) ? " invariant-TSC" : "",
            (g_features & CPU_AVX)  ? " AVX"  : "",
            (g_features & CPU_PAT)  ? " PAT"  : "",
            (g_features & CPU_AVX2) ? " AVX2" : "",
            (g_features & CPU_NX)   ? " NX"   : "",
            (g_features & CPU_RDSEED) ? " RDSEED"
                                      : (g_features & CPU_RDRAND) ? " RDRAND"
                                                                  : "",
            (g_features & CPU_SMEP) ? " SMEP" : "",
            (g_features & CPU_SMAP) ? " (SMAP available, off)" : "",
            g_fpu_size, g_use_xsave ? "XSAVE" : "FXSAVE");
}

void fs_base_set(uint64_t base)
{
    write_msr(0xC0000100u, base);       /* MSR_FS_BASE */
}

uint32_t cpu_features(void) { return g_features; }
int cpu_has(uint32_t f) { return (g_features & f) ? 1 : 0; }
uint32_t cpu_fpu_size(void) { return g_fpu_size; }

/* ------------------------------------------------------------------ */

/*
 * A zeroed area is the init state for both forms. For XSAVE that is
 * exactly what the header means - XSTATE_BV of zero says every component
 * is in its initial state - so a new thread needs no special case.
 */
void cpu_fpu_init(void *area)
{
    uint8_t *p = (uint8_t *)area;
    uint32_t i;

    for (i = 0; i < g_fpu_size; i++) p[i] = 0;
}

void cpu_fpu_save(void *area)
{
    if (!area || !(g_features & CPU_SSE2)) return;

    if (g_use_xsave)
        __asm__ volatile ("xsave (%0)"
                          :: "r"(area), "a"((uint32_t)g_xcr0),
                             "d"((uint32_t)(g_xcr0 >> 32))
                          : "memory");
    else
        __asm__ volatile ("fxsave (%0)" :: "r"(area) : "memory");
}

void cpu_fpu_restore(const void *area)
{
    if (!area || !(g_features & CPU_SSE2)) return;

    if (g_use_xsave)
        __asm__ volatile ("xrstor (%0)"
                          :: "r"(area), "a"((uint32_t)g_xcr0),
                             "d"((uint32_t)(g_xcr0 >> 32))
                          : "memory");
    else
        __asm__ volatile ("fxrstor (%0)" :: "r"(area) : "memory");
}

/* ------------------------------------------------------------------ */

/*
 * That the instructions are legal at all. Whether the state survives a
 * context switch is a different question and a harder one, and it is
 * asked in sched.c where there are threads to switch between.
 */
void cpu_selftest(void)
{
    static uint8_t in[16]  __attribute__((aligned(16)));
    static uint8_t out[16] __attribute__((aligned(16)));
    int i, ok = 1;

    if (!(g_features & CPU_SSE2)) {
        kprintf("cpu: SSE2 is off, selftest skipped\n");
        return;
    }

    for (i = 0; i < 16; i++) { in[i] = (uint8_t)(i + 1); out[i] = 0; }

    /*
     * Written as assembly because the kernel is compiled -mno-sse and
     * the compiler therefore will not emit these itself - which is the
     * point. This is the one place in the kernel that touches an XMM
     * register, and it does so where the consequences are visible.
     */
    /*
     * xmm0 is not in the clobber list, and cannot be: gcc refuses to
     * accept an XMM clobber under -mno-sse. It is safe to leave out for
     * exactly the same reason it is refused - a compiler that does not
     * know the registers exist will never have anything live in one.
     */
    __asm__ volatile ("movdqa (%0), %%xmm0\n\t"
                      "paddb  %%xmm0, %%xmm0\n\t"
                      "movdqa %%xmm0, (%1)"
                      :: "r"(in), "r"(out) : "memory");

    for (i = 0; i < 16; i++)
        if (out[i] != (uint8_t)((i + 1) * 2)) ok = 0;

    if (ok) kprintf("cpu: SSE selftest OK\n");
    else    kprintf("cpu: SSE SELFTEST WRONG, byte 0 is %u\n",
                    (uint32_t)out[0]);
}

/*
 * **THE PROCESSOR'S OWN TEMPERATURE**, for the Task List. Read only
 * where the processor says it has a sensor, and never under a
 * hypervisor, whose MSRs are whatever it chose to emulate - a read of
 * one it did not is a #GP in the kernel.
 *
 * Intel: CPUID leaf 6 EAX bit 0 is the digital thermal sensor and bit 6
 * the package one. IA32_PACKAGE_THERM_STATUS (1B1h) or IA32_THERM_STATUS
 * (19Ch) holds in bits 22:16 how far under TjMax the die is, with bit 31
 * saying the reading is valid. TjMax is MSR_TEMPERATURE_TARGET (1A2h)
 * bits 23:16, which is not architectural: read from Sandy Bridge on,
 * which is the floor this project runs on, and never on the early Atoms
 * that lack it.
 *
 * AMD: families 10h to 16h report it in the northbridge's function 3,
 * register A4h, bits 31:21 in eighths of a degree; 17h and later in SMN
 * register 59800h, reached through the root complex's index and data
 * pair at 60h and 64h, the same eighths, with bit 19 meaning the range
 * starts 49 degrees lower. As AMD's BIOS and kernel developer's guides
 * and its processor programming references describe them. This is Tctl,
 * which some parts offset from the die's true temperature.
 */
static struct pci_dev *pci_at_bdf(int bus, int slot, int func)
{
    int i, n = pci_count();

    for (i = 0; i < n; i++) {
        struct pci_dev *d = pci_at(i);

        if (d && d->bus == bus && d->slot == slot && d->func == func)
            return d;
    }
    return 0;
}

int cpu_temperature(int *tenths_c)
{
    uint32_t a, b, c, d, fam, model, max;
    char v[13];
    int i;

    cpuid(0, 0, &max, &b, &c, &d);
    for (i = 0; i < 4; i++) {
        v[i] = (char)(b >> (8 * i));
        v[4 + i] = (char)(d >> (8 * i));
        v[8 + i] = (char)(c >> (8 * i));
    }
    v[12] = 0;
    cpuid(1, 0, &a, &b, &c, &d);
    if (c & (1u << 31)) return -1;              /* a hypervisor */
    fam = (a >> 8) & 0xF;
    model = (a >> 4) & 0xF;
    if (fam == 0xF) fam += (a >> 20) & 0xFF;
    if (fam == 6 || fam >= 0xF) model |= ((a >> 16) & 0xF) << 4;

    if (v[0] == 'G' && v[7] == 'I') {           /* GenuineIntel */
        uint64_t st, tt;
        uint32_t tj;

        if (max < 6 || fam != 6 || model < 0x2A) return -1;
        if (model == 0x1C || model == 0x26 || model == 0x27
            || model == 0x35 || model == 0x36) return -1;
        cpuid(6, 0, &a, &b, &c, &d);
        if (!(a & 1)) return -1;
        st = read_msr((a & (1u << 6)) ? 0x1B1 : 0x19C);
        if (!(st & (1ull << 31))) return -1;
        tt = read_msr(0x1A2);
        tj = (uint32_t)(tt >> 16) & 0xFF;
        if (!tj) tj = 100;
        *tenths_c = (int)(tj - ((st >> 16) & 0x7F)) * 10;
        return 0;
    }
    if (v[0] == 'A' && v[9] == 'A') {           /* AuthenticAMD */
        struct pci_dev *p;
        uint32_t raw, r;

        if (fam >= 0x10 && fam <= 0x16) {
            if (!(p = pci_at_bdf(0, 0x18, 3)) || p->vendor != 0x1022)
                return -1;
            r = pci_read32(p, 0xA4);
        } else if (fam >= 0x17) {
            uint64_t fl;

            if (!(p = pci_at_bdf(0, 0, 0)) || p->vendor != 0x1022) return -1;
            fl = irq_save();
            pci_write32(p, 0x60, 0x00059800);
            r = pci_read32(p, 0x64);
            irq_restore(fl);
        } else {
            return -1;
        }
        raw = (r >> 21) & 0x7FF;
        *tenths_c = (int)(raw * 10 / 8);
        if (fam >= 0x17 && (r & (1u << 19))) *tenths_c -= 490;
        return 0;
    }
    return -1;
}
