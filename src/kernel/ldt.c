/*
 * ldt.c - the local descriptor table and the tiled selector allocator.
 *
 * Every descriptor here is DPL 3 and 16-bit: D/B must be 0 on the code
 * descriptors or the first 16-bit instruction decodes as 32-bit and the
 * result is nonsense that looks like a random crash (decision 4, and the
 * rule written on the wall in docs/notes/selectors.md).
 *
 * Tiling: an allocation of N bytes takes ceil(N / 64K) consecutive
 * descriptors. Tile i has base + i*64K and covers at most 64K, so adding 8
 * to the selector steps to the next 64K of the same block. The last tile is
 * shortened to the real end rather than rounded up, so running off the end
 * of an allocation faults instead of reading whatever follows it.
 */

#include "seg.h"
#include "ldt.h"
#include "vm.h"
#include "kalloc.h"
#include "serial.h"

uint64_t seg_descriptor(uint32_t base, uint32_t limit,
                        uint8_t access, uint8_t flags);
void     gdt_set_ldt(uint64_t base, uint32_t limit);

static uint64_t g_ldt[LDT_ENTRIES] __attribute__((aligned(8)));
static uint8_t  g_used[LDT_ENTRIES];
static uint16_t g_run[LDT_ENTRIES];     /* tiles in the run starting here */

void ldt_init(void)
{
    int i;

    for (i = 0; i < LDT_ENTRIES; i++) {
        g_ldt[i]  = 0;
        g_used[i] = 0;
        g_run[i]  = 0;
    }

    /* Index 0 is never handed out: selector 0x0007 would be a valid-looking
       null that is much harder to spot than a plain zero. */
    g_used[0] = 1;

    gdt_set_ldt((uint64_t)&g_ldt[0], sizeof(g_ldt) - 1);

    kprintf("ldt: %u entries at 0x%016lx, 64K tiling\n",
            (uint32_t)LDT_ENTRIES, (uint64_t)&g_ldt[0]);
}

/*
 * **EVERY TILE REACHES TO THE END OF THE BLOCK**, which is what Windows
 * did and what huge-pointer code relies on: a word read at offset FFFF of
 * a tile takes its second byte from the next 64K, and with a limit that
 * stopped at the tile it is a general protection fault. MS Test's
 * interpreter, which Photoshop 3's Setup runs, did exactly that. Byte
 * granularity up to a megabyte; whole pages beyond, rounded DOWN so a
 * tile never reaches past the allocation - the last bytes of a block over
 * a megabyte are still reached through its later tiles.
 */
static uint64_t tile_desc(uint32_t base, uint32_t left, uint8_t access)
{
    if (left <= 0x100000u)
        return seg_descriptor(base, left - 1, access, FLAG_16BIT);
    return seg_descriptor(base, (left >> 12) - 1, access, 0x80);
}

/*
 * The descriptors alone, with no page-table grant. Only the tiling
 * self-test wants this: it builds descriptors over an address that is
 * never dereferenced, and granting ring 3 access to memory nobody is
 * going to touch would be a side effect with no purpose.
 */
uint16_t ldt_alloc_raw(uint32_t base, uint32_t bytes, int code)
{
    uint32_t tiles;
    int i, j, start = -1;

    if (bytes == 0) bytes = 1;
    tiles = (bytes + TILE_SIZE - 1) / TILE_SIZE;

    for (i = 1; i + (int)tiles <= LDT_ENTRIES; i++) {
        for (j = 0; j < (int)tiles; j++)
            if (g_used[i + j]) break;
        if (j == (int)tiles) { start = i; break; }
    }

    if (start < 0) {
        kprintf("ldt: no run of %u free descriptors\n", tiles);
        return 0;
    }

    for (j = 0; j < (int)tiles; j++) {
        uint32_t off = (uint32_t)j * TILE_SIZE;

        g_ldt[start + j] = tile_desc(base + off, bytes - off,
                                     code ? ACC_CODE16 : ACC_DATA16);
        g_used[start + j] = 1;
        g_run[start + j]  = 0;
    }
    g_run[start] = (uint16_t)tiles;

    return SEL(start);
}

/*
 * A selector is what makes memory reachable from ring 3, so a selector is
 * what grants it. Doing it here rather than at each call site is
 * deliberate: the identity map denies ring 3 by default, and a rule that
 * every caller must remember to grant is not a rule, it is a bug waiting
 * for the one caller that forgets.
 *
 * The grant is read-write even for a code segment. Two reasons, and the
 * second is the real one: allocations are not page aligned, so a module's
 * code and its data routinely share a 4KB page and a read-only grant
 * would break the data; and a code descriptor is not writable through CS
 * anyway, so segmentation still says no. The page tables are the coarse
 * backstop here and segmentation is the fine-grained answer, which is
 * what decision 1 says and is true in this direction too.
 *
 * What that costs is granularity: a module can see up to a page either
 * side of its own segments. Everything there is another Win16 module's
 * memory or a heap header, so it is not an escalation - but it is why
 * this is defence in depth rather than isolation.
 */
uint16_t ldt_alloc(uint32_t base, uint32_t bytes, int code)
{
    uint16_t sel = ldt_alloc_raw(base, bytes, code);

    if (!sel) return 0;

    if (vm_protect((uint64_t)base, bytes ? bytes : 1,
                   VM_USER | VM_WRITE) != 0) {
        kprintf("ldt: could not grant ring 3 access to 0x%08x+%u\n",
                base, bytes);
        ldt_free(sel);
        return 0;
    }

    return sel;
}

/*
 * **ONE 32-BIT DESCRIPTOR, NOT A TILED RUN**, for a DOS extender's program
 * (18.3). Its code is 32-bit protected mode, which compatibility mode runs
 * natively, and it addresses its memory through one flat segment rather
 * than 64K tiles - so this is D/B set and page granularity, over a region
 * that must be a whole number of pages. The base is where the program's
 * "linear" address zero really is; the limit is the end of what it was
 * given, so segmentation is still what confines it, as decision 1 says.
 */
uint16_t ldt_alloc32(uint32_t base, uint32_t bytes, int code)
{
    uint16_t sel = ldt_alloc_desc();

    if (!sel) return 0;
    if (ldt_set_desc(sel, base, bytes, code) != 0
        || vm_protect((uint64_t)base, bytes, VM_USER | VM_WRITE) != 0) {
        ldt_free(sel);
        return 0;
    }
    return sel;
}

/* A single free slot, its descriptor harmless until it is set. */
uint16_t ldt_alloc_desc(void)
{
    int i;

    for (i = 1; i < LDT_ENTRIES; i++) {
        if (g_used[i]) continue;
        g_ldt[i]  = seg_descriptor(0, 0, ACC_DATA16_RO, FLAG_16BIT);
        g_used[i] = 1;
        g_run[i]  = 1;
        return SEL(i);
    }
    kprintf("ldt: no free descriptor\n");
    return 0;
}

/*
 * Point a slot at `bytes` from `base`, as 32-bit code or data. Byte
 * granularity up to a megabyte and page granularity above it, because
 * that is the only way a descriptor can say either. No grant here: a
 * DPMI client describing memory it already owns is not new memory.
 */
int ldt_set_desc(uint16_t sel, uint32_t base, uint32_t bytes, int code)
{
    int i = (int)SEL_INDEX(sel);
    uint8_t access = code ? ACC_CODE16 : ACC_DATA16;

    if (i <= 0 || i >= LDT_ENTRIES || !g_used[i] || bytes == 0) return -1;

    if (bytes <= 0x100000)
        g_ldt[i] = seg_descriptor(base, bytes - 1, access, 0x40);
    else
        g_ldt[i] = seg_descriptor(base, (bytes >> 12) - 1, access, FLAG_32BIT);
    return 0;
}

void ldt_free(uint16_t sel)
{
    int i = (int)SEL_INDEX(sel);
    int n, j;

    if (i <= 0 || i >= LDT_ENTRIES || !g_used[i]) return;

    n = g_run[i];
    if (n <= 0) {
        kprintf("ldt: free of 0x%04x which is not the start of a run\n",
                (uint32_t)sel);
        return;
    }

    /*
     * A FREED DESCRIPTOR STAYS LOADABLE, and that is not tidiness.
     *
     * Zeroing it makes it not-present, and **loading a not-present
     * selector into a segment register faults** - which sounds like
     * somebody else's problem until you notice who does the loading.
     * A 16-bit program that has used a far pointer still has that
     * selector sitting in ES, and every interrupt return restores ES
     * from the frame it saved. So freeing a block the program had
     * touched made the NEXT return from the kernel fault, at ring 0, in
     * `isr_common`, with an error code naming an LDT index and nothing
     * to connect it to the GlobalFree three instructions earlier.
     *
     * Windows had the same shape of problem and got away with it
     * because nothing reloaded the register. Here something does, so
     * the descriptor is left present and made HARMLESS instead: base
     * zero, limit zero, read-only. Loading it succeeds, a write through
     * it faults, and a read reaches one byte rather than whatever the
     * heap has recycled into the old block - which is strictly better
     * than what the original did with a stale selector.
     */
    for (j = 0; j < n && i + j < LDT_ENTRIES; j++) {
        g_ldt[i + j]  = seg_descriptor(0, 0, ACC_DATA16_RO, FLAG_16BIT);
        g_used[i + j] = 0;
    }
    g_run[i] = 0;
}

static int sel_ok(uint16_t sel)
{
    int i = (int)SEL_INDEX(sel);

    if (!(sel & 0x04)) return 0;                /* not an LDT selector */
    return i > 0 && i < LDT_ENTRIES && g_used[i];
}

int ldt_valid(uint16_t sel)
{
    return sel_ok(sel);
}

int ldt_get_raw(uint16_t sel, uint8_t out[8])
{
    uint64_t d;
    int i;

    if (!sel_ok(sel)) return 0;
    d = g_ldt[SEL_INDEX(sel)];
    for (i = 0; i < 8; i++) out[i] = (uint8_t)(d >> (8 * i));
    return 1;
}

/*
 * **A PROGRAM MAY WRITE ITS OWN DESCRIPTOR, WITHIN WHAT A DESCRIPTOR OF
 * ITS OWN COULD ALREADY BE.** Present, ring 3, code or data (the S bit),
 * and never 64-bit: a system descriptor - a gate, an LDT, a TSS - is the
 * one thing that would reach past ring 3, and the L bit a mode the
 * program cannot run in. The D bit is allowed, which is what MSVIDEO.DLL
 * sets to run the 32-bit blitters it compiles. Paging is still what
 * confines the base and the limit, as decision 1 says.
 */
int ldt_set_raw(uint16_t sel, const uint8_t in[8])
{
    uint64_t d = 0;
    int i;

    if (!sel_ok(sel)) return 0;
    for (i = 0; i < 8; i++) d |= (uint64_t)in[i] << (8 * i);
    if (!((d >> 44) & 1) || ((d >> 45) & 3) != 3 || !((d >> 47) & 1)
        || ((d >> 53) & 1))
        return 0;
    g_ldt[SEL_INDEX(sel)] = d;
    return 1;
}

/* Whether a selector of ours describes CODE, which is what IsBadCodePtr
   and IsBadWritePtr ask: bit 43 is the descriptor's executable bit. */
int ldt_is_code(uint16_t sel)
{
    if (!sel_ok(sel)) return 0;
    return (int)((g_ldt[SEL_INDEX(sel)] >> 43) & 1);
}

/*
 * **POINT A SELECTOR AT OTHER MEMORY AND KEEP THE SELECTOR**, which is
 * how a protected-mode Windows moved a block: the descriptor is the
 * indirection, so a program holding the selector - or a handle that IS
 * the selector - goes on holding a valid one. GlobalReAlloc is the
 * caller, and 17.9 is why: CARDFILE.EXE grows a moveable block and goes
 * on using the handle it had, as the API promises it may.
 *
 * **A RUN OF TILES MOVES TOO, AND GROWS INTO THE SLOTS AFTER IT**: a
 * block past 64K is a run of selectors __AHINCR apart, and a program
 * holds only the first, so the run has to stay contiguous. Growing to
 * more tiles takes the free slots that follow and is refused when one
 * of them is in use; shrinking leaves the spare tiles harmless and free.
 * A segment register holding the selector keeps the OLD descriptor
 * cached until it is reloaded - and every return to 16-bit code reloads
 * DS and ES from the frame, which is what makes this safe from inside a
 * call.
 */
int ldt_move(uint16_t sel, uint32_t base, uint32_t bytes)
{
    int i = (int)SEL_INDEX(sel);
    int n, t, j;
    uint8_t access;

    if (!sel_ok(sel) || g_run[i] < 1) return 0;
    if (bytes == 0) bytes = 1;
    n = g_run[i];
    t = (int)((bytes + TILE_SIZE - 1) / TILE_SIZE);
    if (i + t > LDT_ENTRIES) return 0;
    for (j = n; j < t; j++)
        if (g_used[i + j]) return 0;

    if (vm_protect((uint64_t)base, bytes, VM_USER | VM_WRITE) != 0) {
        kprintf("ldt: could not grant ring 3 access to 0x%08x+%u\n",
                base, bytes);
        return 0;
    }

    access = (uint8_t)(g_ldt[i] >> 40);
    for (j = 0; j < t; j++) {
        uint32_t off = (uint32_t)j * TILE_SIZE;

        g_ldt[i + j]  = tile_desc(base + off, bytes - off, access);
        g_used[i + j] = 1;
        if (j) g_run[i + j] = 0;
    }
    for (j = t; j < n; j++) {
        g_ldt[i + j]  = seg_descriptor(0, 0, ACC_DATA16_RO, FLAG_16BIT);
        g_used[i + j] = 0;
    }
    g_run[i] = (uint16_t)t;
    return 1;
}

/*
 * One descriptor rewritten in place - base, size and whether it is code -
 * for KERNEL's selector calls: AllocDStoCSAlias, SetSelectorBase and
 * their kind, which aim a selector a program already holds. `code` of -1
 * keeps what it was. No page grant: a program aiming a selector at memory
 * ring 3 was never given reaches it no more than before, the paging says
 * no, which is decision 1's backstop rather than a new rule.
 */
int ldt_set16(uint16_t sel, uint32_t base, uint32_t bytes, int code)
{
    int i = (int)SEL_INDEX(sel);
    uint8_t access;

    if (!sel_ok(sel)) return 0;
    if (bytes == 0) bytes = 1;
    access = (uint8_t)(g_ldt[i] >> 40);
    if (code == 1)      access = ACC_CODE16;
    else if (code == 0) access = ACC_DATA16;
    g_ldt[i] = tile_desc(base, bytes, access);
    return 1;
}

uint32_t ldt_base(uint16_t sel)
{
    uint64_t d;
    int i = (int)SEL_INDEX(sel);

    if (!sel_ok(sel)) return 0;
    d = g_ldt[i];
    return (uint32_t)(((d >> 16) & 0xFFFF)
                    | (((d >> 32) & 0xFF) << 16)
                    | (((d >> 56) & 0xFF) << 24));
}

uint32_t ldt_limit(uint16_t sel)
{
    uint64_t d;
    int i = (int)SEL_INDEX(sel);

    if (!sel_ok(sel)) return 0;
    d = g_ldt[i];
    /* In bytes, or in pages when G is set - a huge block's first tiles
       past a megabyte, and a DOS extender's flat segment. */
    if ((d >> 55) & 1)
        return (uint32_t)(((d & 0xFFFF) | (((d >> 48) & 0x0F) << 16)) << 12)
               | 0xFFFu;
    return (uint32_t)((d & 0xFFFF) | (((d >> 48) & 0x0F) << 16));
}

uint32_t ldt_flat(uint16_t sel, uint16_t off)
{
    if (!sel_ok(sel)) {
        kprintf("ldt: flat() on bad selector 0x%04x\n", (uint32_t)sel);
        return 0;
    }
    if (off > ldt_limit(sel)) {
        kprintf("ldt: offset 0x%04x past limit 0x%04x of selector 0x%04x\n",
                (uint32_t)off, ldt_limit(sel), (uint32_t)sel);
        return 0;
    }
    return ldt_base(sel) + off;
}

/*
 * Tiling is the thing decision 4 says is miserable to retrofit and easy to
 * get subtly wrong, and nothing allocates over 64K yet, so it is checked at
 * boot rather than waiting for the loader to find the bug. The descriptors
 * are built over an address that is never dereferenced: this is arithmetic,
 * not memory.
 */
void ldt_selftest(void)
{
    const uint32_t base = 0x00200000u;
    const uint32_t size = 200000u;              /* three full tiles and a bit */
    uint16_t sel = ldt_alloc_raw(base, size, 0);
    int i, tiles = (int)((size + TILE_SIZE - 1) / TILE_SIZE);
    int ok = 1;

    if (!sel) {
        kprintf("ldt: tiling selftest could not allocate\n");
        return;
    }

    for (i = 0; i < tiles; i++) {
        uint16_t s = (uint16_t)(sel + (i << 3));
        uint32_t want_base = base + (uint32_t)i * TILE_SIZE;
        uint32_t want_limit = size - (uint32_t)i * TILE_SIZE - 1;

        if (ldt_base(s) != want_base || ldt_limit(s) != want_limit) {
            kprintf("ldt: tile %d is 0x%08x/0x%05x, expected 0x%08x/0x%05x\n",
                    i, ldt_base(s), ldt_limit(s), want_base, want_limit);
            ok = 0;
        }
    }

    kprintf("ldt: %u bytes tiled into %d selectors from 0x%04x, %s\n",
            size, tiles, (uint32_t)sel, ok ? "OK" : "WRONG");
    ldt_free(sel);
}

/*
 * The other half of the 12.5 lockdown, and the half worth more: proving
 * that the identity map DENIES. "Ring 3 still runs" says only that the
 * grants work, and a lockdown that grants everything would pass that
 * test perfectly while protecting nothing.
 *
 * So: memory behind a selector must be reachable from ring 3, and the
 * LDT itself - which the processor reads and ring 3 never should - must
 * not be. Both are checked, because either one alone is satisfied by a
 * bug.
 */
void ldt_guard_selftest(void)
{
    /* Somewhere in the low heap, described by a selector for the length
       of this test and by nothing afterwards. */
    void *mem = kalloc_low(64);
    uint16_t sel;
    int granted, denied;

    if (!mem) {
        kprintf("ldt: no low memory to check the guard with, skipped\n");
        return;
    }

    sel = ldt_alloc(seg_linear(mem), 64, 0);
    if (!sel) {
        kprintf("ldt: guard selftest could not allocate, FAILED\n");
        return;
    }

    granted = vm_user_accessible((uint64_t)seg_linear(mem));
    denied  = !vm_user_accessible((uint64_t)&g_ldt[0]);

    ldt_free(sel);
    kfree(mem);

    if (granted && denied) {
        kprintf("ldt: guard OK, ring 3 reaches its selectors and not the "
                "kernel\n");
        return;
    }

    kprintf("ldt: guard FAILED, selector memory %s and the LDT %s\n",
            granted ? "reachable" : "UNREACHABLE",
            denied ? "hidden" : "EXPOSED");
}

int ldt_used(void)
{
    int i, n = 0;

    for (i = 1; i < LDT_ENTRIES; i++) if (g_used[i]) n++;
    return n;
}
