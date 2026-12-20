/*
 * win16kernel.c - what a Windows program calls before it calls anything.
 *
 * Milestone 16.2. The survey in "What a whole desktop wants" found
 * thirteen entry points that all twenty-four shipped applications
 * import, and they are not a feature: they are the startup path. A
 * program's own code has not run when InitTask is called - this is the
 * C runtime's prologue, which every compiler of the era emitted and
 * every one of them emitted the same way.
 *
 * So the measure of this file is not what it can do but whether a
 * program gets past it.
 */

#include "icon.h"
#include "task.h"
#include "seg.h"
#include "ldt.h"
#include "win16.h"
#include "win16seg.h"
#include "win16kernel.h"
#include "nedll.h"
#include "kalloc.h"
#include "thread.h"
#include "dosint.h"
#include "profile.h"
#include "winexec.h"
#include "vfs.h"
#include "dosfs.h"
#include "timer.h"
#include "neres.h"
#include "neload.h"
#include "atom.h"
#include "idt.h"
#include "dialog.h"
#include "serial.h"
#include "metafile.h"
#include "gdi.h"

/* ------------------------------------------------------------------ */
/* The kernel's own 16-bit data, for things a program must be shown    */
/* ------------------------------------------------------------------ */

/*
 * **WHAT InitTask RETURNS IN ES IS A PSP**, and milestone 16.11 is where
 * that stopped being a detail nobody had needed.
 *
 * It had been a small segment of the kernel's own with a PASCAL command
 * line at offset zero, which is all any program here had ever read -
 * they take ES:BX and copy. CALC.EXE does not: its C runtime keeps the
 * selector, and then reads the segment as the **Program Segment
 * Prefix** DOS would have given it, which means two fields at fixed
 * offsets that had nothing in them.
 *
 *      0x2C   the ENVIRONMENT segment's selector
 *      0x80   the command line, as a length byte then the text
 *
 * The second one is the happy part: a PASCAL string at 0x80 IS the DOS
 * command line, because DOS put a length byte there and the text after
 * it. So the two descriptions were never in conflict - ours was simply
 * at the wrong offset, and moving it to 0x80 satisfies both at once.
 * ES:BX still points at it and every module that already worked still
 * works, because they all read it through BX.
 *
 * The first one is a whole second segment. An environment block is
 * NUL-terminated strings, an empty one to end the list, then a word and
 * the program's own path - and CALC scans for exactly that shape before
 * it does anything else, which is why it faulted in a `REPNZ SCASB`
 * eight calls away from anything it had asked the kernel for.
 *
 * **THE PATH IS THE MODULE'S REAL NAME AND NOT AN INVENTED ONE**, on
 * the terms `w16_module_path` already sets: a boot module arrived in
 * memory beside the kernel and has no drive or directory, so making one
 * up would put a lie where a program can read it.
 */
#define KDATA_SIZE 512      /* a PSP, and the kernel's own strings after it */
#define ENV_SIZE   256

static uint8_t  *g_kdata;
static uint16_t  g_kdata_sel;
static uint8_t  *g_env;
static uint16_t  g_env_sel;

/* The PSP's own fields, at the offsets DOS put them. */
#define PSP_INT20    0x00   /* CD 20, which is how a PSP is recognised */
#define PSP_ENVSEG   0x2C
#define PSP_DOSCALL  0x50   /* CD 21 CB: the far-callable INT 21h */
#define KD_CMDLINE   0x80   /* the PASCAL command line, and DOS's own */

/* Ours, kept clear of the PSP rather than woven through its spare bytes. */
#define KD_MODNAME  0x100   /* a NUL-terminated module path */
#define KD_WINFLAGS 0x140   /* the DWORD __WinFlags names */
#define KD_AHSHIFT  0x144   /* the huge-pointer selector shift */
#define KD_AHINCR   0x148   /* and the increment it is the log of */

/*
 * Where the program's own path goes inside the environment block: after
 * the variables, the empty string that ends them, and the word that
 * follows it. Fixed rather than computed because the variables are ours
 * and do not change.
 */
#define ENV_VARS    "PATH=C:\\\0"
#define ENV_PATH    (sizeof(ENV_VARS) - 1 + 1 + 2)

DWORD W16GetWinFlags(void);

void w16_kernel_init(void)
{
    g_kdata = (uint8_t *)kalloc_low(KDATA_SIZE);
    if (!g_kdata) {
        kprintf("w16: no low memory for the kernel's 16-bit data\n");
        return;
    }

    {
        int i;
        for (i = 0; i < KDATA_SIZE; i++) g_kdata[i] = 0;
    }

    /*
     * An empty PASCAL string: length zero, then the CARRIAGE RETURN DOS
     * put at the end of a command line. Some startup code copies until
     * the length says stop and some scans for the CR, and a program
     * started from Program Manager with no arguments really did have an
     * empty one.
     */
    g_kdata[KD_CMDLINE] = 0;
    g_kdata[KD_CMDLINE + 1] = 0;
    g_kdata[KD_CMDLINE + 2] = 0x0D;

    /*
     * The two bytes that say "this is a PSP". Nothing here reads them,
     * and a 1993 program might: an INT 20h at offset zero is how a .COM
     * returned to DOS, and it is the one field every description of the
     * PSP agrees about.
     */
    g_kdata[PSP_INT20]     = 0xCD;
    g_kdata[PSP_INT20 + 1] = 0x20;

    /* And the far-callable DOS entry at 0x50, which some runtimes call
       instead of executing INT 21h themselves. `dosint.c` answers it
       either way, because it arrives as the same fault. */
    g_kdata[PSP_DOSCALL]     = 0xCD;
    g_kdata[PSP_DOSCALL + 1] = 0x21;
    g_kdata[PSP_DOSCALL + 2] = 0xCB;

    /*
     * The environment block. A C runtime of the era walks it before it
     * runs a line of the program - see the note above - so it has to be
     * a real one rather than an empty segment: strings, an empty string
     * to end them, a word, then the program's own path.
     */
    g_env = (uint8_t *)kalloc_low(ENV_SIZE);
    if (g_env) {
        int i;

        for (i = 0; i < ENV_SIZE; i++) g_env[i] = 0;
        for (i = 0; i < (int)sizeof(ENV_VARS) - 1; i++)
            g_env[i] = (uint8_t)ENV_VARS[i];
        g_env[ENV_PATH - 2] = 1;        /* the count, which is always one */

        g_env_sel = ldt_alloc(seg_linear(g_env), ENV_SIZE, 0);
    }
    if (!g_env_sel)
        kprintf("w16: no environment segment; a C runtime that walks one "
                "will fault\n");

    g_kdata_sel = ldt_alloc(seg_linear(g_kdata), KDATA_SIZE, 0);
    if (!g_kdata_sel) {
        kprintf("w16: no selector for the kernel's 16-bit data\n");
        return;
    }

    /*
     * __WinFlags is the same value GetWinFlags returns. Two spellings of
     * one fact, so they are written from one place.
     *
     * **IT IS A CONSTANT, NOT A VARIABLE, AND SO ARE __AHSHIFT AND
     * __AHINCR BELOW.** 3.1's KERNEL keeps all three in segment 0xFE of
     * its entry table, where an entry's "offset" IS its value, and the
     * SDK reads them as `(WORD)&__WinFlags`: the program takes the
     * ADDRESS, and the address is the number. So what an offset fixup
     * writes is the value itself. Until the installers these were
     * exported as the address of a word holding the value, so MS Test's
     * interpreter - which Photoshop 3's Setup runs - patched 0x0144 into
     * `mov cx, __AHSHIFT`, shifted a huge pointer by four rather than
     * three, stepped two tiles at a time and faulted. The words in
     * g_kdata stay, harmless, for anybody reading them through a pointer.
     */
    {
        DWORD f = W16GetWinFlags();
        int i;

        for (i = 0; i < 4; i++)
            g_kdata[KD_WINFLAGS + i] = (uint8_t)((f >> (8 * i)) & 0xFF);

        win16_export_data("KERNEL", 178, "__WINFLAGS", f & 0xFFFFu);
    }

    /*
     * **__AHINCR IS HOW MUCH TO ADD TO A SELECTOR TO REACH THE NEXT
     * 64K**, and __AHSHIFT is its logarithm. Eight of the twenty-four
     * import one or both, which is more than import most things -
     * because a program walking a block larger than a segment cannot
     * do it without them and cannot compute them either.
     *
     * They are imported as DATA rather than called, which is why
     * 16.9's note about the instrument matters here: `neimports.py`
     * counted a data export as missing until it learned to read them.
     *
     * **EIGHT AND THREE, AND BOTH FOLLOW FROM ldt.c's TILING.** A
     * selector is `(index << 3) | 7`, and an allocation of more than
     * 64K takes consecutive descriptors with each tile's base 64K
     * further on - so the next 64K of the same block is the next
     * descriptor, which is the selector plus eight. That was decided in
     * milestone 6 ("allocate selectors in 64K tiles from the start;
     * retrofitting tiling later is miserable") and this is the first
     * thing to depend on it from outside.
     *
     * And GlobalAlloc gives out blocks past 64K since the installers,
     * as runs of those consecutive descriptors - see the global heap.
     */
    {
        int i;

        for (i = 0; i < 4; i++) {
            g_kdata[KD_AHSHIFT + i] = (uint8_t)((3u >> (8 * i)) & 0xFF);
            g_kdata[KD_AHINCR + i]  = (uint8_t)((8u >> (8 * i)) & 0xFF);
        }

        win16_export_data("KERNEL", 113, "__AHSHIFT", 3u);
        win16_export_data("KERNEL", 114, "__AHINCR", 8u);
    }

    w16_export_rombios();
}

/* ------------------------------------------------------------------ */
/* The local heap                                                     */
/* ------------------------------------------------------------------ */

/*
 * A Win16 local heap lives INSIDE the program's automatic data segment,
 * which is why LocalAlloc takes no heap argument: the heap is whichever
 * one DS names, and DS is the caller's DGROUP. That is not a detail to
 * paper over - it is the reason a local handle is sixteen bits and a
 * global one is not, and the reason the NE header carries a heap size
 * the loader has to add to DGROUP before anything runs.
 *
 * The arena is therefore a range of offsets inside a segment we do not
 * own, described by the block headers written into it. Four bytes per
 * block:
 *
 *      +0  WORD  the payload size
 *      +2  WORD  non-zero if the block is in use
 *
 * and the blocks run end to end from base to limit, so walking them
 * needs no list and freeing needs no lookup.
 *
 * **A MOVEABLE HANDLE IS AN INDIRECTION AND A FIXED ONE IS NOT**, which
 * is 16.38 correcting what 16.2 settled here. A handle used to be its
 * offset whatever was asked for, on the reasoning that Windows only
 * needed the indirection because it MOVED blocks to compact the heap and
 * nothing here moves - and that reasoning came with the claim that **a
 * program cannot tell.**
 *
 * It can. In Windows a moveable handle is the address of a table entry
 * holding the block's current address, and reading `*handle` is the
 * DOCUMENTED way to get that address without calling LocalLock.
 * WRITE.EXE does exactly that - `mov bx,ds:0x26e8` then `add ax,[bx]` -
 * and never calls LocalLock once in its whole run. With the handle being
 * the block, `*handle` read the block's own first word, which
 * LMEM_ZEROINIT had just zeroed, so the base of a 164-byte element array
 * came back as nought and 164 bytes of Write's own static data were
 * memset over at `1 * 164 + 0`. See "The handle that had to be an
 * indirection".
 *
 * So the entry is a two-byte block like any other, and the `kind` word
 * in a header says which of three things a block is. That is what lets
 * `handle - LH_HDR` answer the question with no second table to keep:
 *
 *      LH_FREE   0   nobody owns it
 *      LH_FIXED  1   in use, and the handle IS the data offset
 *      LH_ENTRY  2   in use, two bytes holding a moveable block's offset
 *      LH_MOVED  3   in use, and some entry points at it
 *
 * **The GLOBAL side of 16.5 keeps its version of the claim**, and the
 * reason is the type: a global handle is a SELECTOR and a program has no
 * way to dereference one as memory, where a local handle is a near
 * offset in the program's own data segment.
 */

#define LH_MAX     64       /* tasks and libraries with a local heap - Office 4.2 setup holds nine at once */
#define LH_HDR     4

#define LH_FREE    0
#define LH_FIXED   1
#define LH_ENTRY   2
#define LH_MOVED   3

#define LMEM_MOVEABLE   0x0002
#define LMEM_ZEROINIT   0x0040
#define LMEM_MODIFY     0x0080

struct local_heap {
    uint16_t sel;           /* the DGROUP selector, 0 when the slot is free */
    uint16_t base;
    uint16_t limit;         /* one past the last byte the heap covers now */
    uint16_t ceil;          /* and the highest it may ever reach */
};

static struct local_heap g_heaps[LH_MAX];

static uint8_t *heap_mem(uint16_t sel)
{
    return (uint8_t *)seg_pointer(ldt_base(sel));
}

static struct local_heap *heap_of(uint16_t sel)
{
    int i;

    for (i = 0; i < LH_MAX; i++)
        if (g_heaps[i].sel == sel) return &g_heaps[i];
    return NULL;
}

static WORD rd16(const uint8_t *p) { return (WORD)(p[0] | ((WORD)p[1] << 8)); }

static void wr16(uint8_t *p, WORD v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)(v >> 8);
}

/*
 * **WHETHER A HANDLE NAMES AN ENTRY IS A QUESTION THE HEADER ANSWERS**,
 * which is the whole reason the kind is a small number rather than a
 * boolean. A caller hands over a word and this kernel has to know
 * whether it is a block or the two bytes that point at one, and the only
 * thing that can say so is the four bytes in front of it.
 *
 * A handle that is not inside the heap at all is not an entry and is not
 * a block either; every caller below already reports that in its own
 * words, so this only ever answers the narrower question.
 */
static int lh_is_entry(const uint8_t *mem, const struct local_heap *h,
                       WORD handle)
{
    uint16_t o;

    if (!handle || handle < h->base + LH_HDR || handle >= h->limit) return 0;
    o = (uint16_t)(handle - LH_HDR);
    return rd16(mem + o + 2) == LH_ENTRY;
}

/*
 * A handle to the data it names: `*entry` for a moveable block and the
 * handle itself for a fixed one. LocalLock is this and nothing else.
 */
static WORD lh_resolve(const uint8_t *mem, const struct local_heap *h,
                       WORD handle)
{
    return lh_is_entry(mem, h, handle) ? rd16(mem + handle) : handle;
}

/*
 * **A TASK'S LOCAL HEAP GOES BACK WHEN THE TASK DOES.**
 *
 * It did not, and 16.14 is where that stopped being free: the table holds
 * eight and every module loaded at boot takes one for ever, so the ninth
 * task in the life of the machine got "no room to record another local
 * heap" and then "LocalAlloc with no local heap for this task" - and its
 * C runtime, which allocates before it does anything else, called
 * FatalAppExit. The first program to reach that was WINMINE started from
 * Program Manager, because it is loaded twice: once at boot with every
 * other module and once when somebody asks for it.
 *
 * This is the same shape as the process-slot leak 12.16 found on the POSIX
 * side, a year later and on the other half of the project: a table with
 * a fixed number of slots and nothing that ever gives one back is not a
 * limit, it is a countdown.
 */
void w16_heap_release(uint16_t sel)
{
    struct local_heap *h = heap_of(sel);

    if (h) h->sel = 0;
}

/*
 * Told about a heap by the loader, because only the loader knows where
 * DGROUP's static data ends and the space the header asked for begins.
 */
int w16_heap_register(uint16_t sel, uint16_t base, uint16_t size, uint16_t top)
{
    struct local_heap *h = heap_of(0);
    uint8_t *mem;

    if (!sel || size < LH_HDR + 16) return -1;
    if (heap_of(sel)) return 0;             /* already known */
    if (!h) {
        kprintf("w16: no room to record another local heap\n");
        return -1;
    }

    mem = heap_mem(sel);
    if (!mem) return -1;

    h->sel   = sel;
    h->base  = base;
    h->limit = (uint16_t)(base + size);
    h->ceil  = top > h->limit ? top : h->limit;

    /* One free block covering everything. */
    wr16(mem + base, (WORD)(size - LH_HDR));
    wr16(mem + base + 2, LH_FREE);

    kprintf("w16: local heap for 0x%04x, %u bytes at 0x%04x, %u to grow "
            "into\n", (uint32_t)sel, (uint32_t)size, (uint32_t)base,
            (uint32_t)(h->ceil - h->limit));
    return 0;
}

/*
 * Whose heap. The caller's DS is the answer, and win16_context knows it
 * because the dispatcher recorded it on the way in - the same mechanism
 * a window procedure callback uses, for the same reason.
 */
static struct local_heap *current_heap(uint8_t **mem)
{
    struct win16_ctx c;
    struct local_heap *h;

    if (!win16_context(&c)) return NULL;

    h = heap_of(c.ds);
    if (!h) return NULL;

    *mem = heap_mem(c.ds);
    return *mem ? h : NULL;
}

static void coalesce(uint8_t *mem, struct local_heap *h)
{
    uint16_t o = h->base;

    while (o < h->limit) {
        uint16_t size = rd16(mem + o);
        uint16_t next = (uint16_t)(o + LH_HDR + size);

        if (size == 0 || next > h->limit) break;

        if (rd16(mem + o + 2) == LH_FREE && next < h->limit &&
            rd16(mem + next + 2) == LH_FREE) {
            /* Two free blocks in a row become one, header and all. */
            wr16(mem + o, (WORD)(size + LH_HDR + rd16(mem + next)));
            continue;                        /* try the one after that too */
        }
        o = next;
    }
}

/*
 * **THE LOCAL HEAP GROWS, AND THAT IS WHAT A 1993 PROGRAM COUNTS ON.**
 *
 * The size in the NE header is what the module wants to START with, not
 * a limit: Windows extended DGROUP inside the segment when LocalAlloc
 * ran out, and a program never learned, because it holds selector and
 * offset and the offsets it already has do not move. NOTEPAD.EXE asks
 * for 3072 bytes against a header that requested 2048 and does it
 * before it draws anything, so a heap that cannot grow is a program that
 * does not start.
 *
 * The room is already there - see the loader, which gives the automatic
 * data segment all 64K and says how far the heap may reach. All that is
 * left here is to cover the new space with a free block, which is what
 * keeps the walk's one invariant true: every byte between `base` and
 * `limit` belongs to some block.
 *
 * It grows in lumps rather than by what was asked for, because a
 * program that outgrows its heap once outgrows it again - and a block
 * per request would leave the heap a chain of exactly-sized holes that
 * only the request that made them can ever fit in.
 */
#define LH_GROW 4096

static void global_heap_grew(WORD sel, uint32_t limit);

static int heap_grow(uint8_t *mem, struct local_heap *h, WORD bytes)
{
    uint32_t need = (uint32_t)h->limit + LH_HDR + bytes;
    uint32_t want = (uint32_t)h->limit + LH_GROW;
    uint16_t old  = h->limit;

    if (want < need) want = need;
    if (want > h->ceil) want = h->ceil;
    if (want < need) return -1;              /* out of segment, not of heap */

    wr16(mem + old, (WORD)(want - old - LH_HDR));
    wr16(mem + old + 2, LH_FREE);
    h->limit = (uint16_t)want;
    coalesce(mem, h);
    global_heap_grew(h->sel, want);

    kprintf("w16: local heap 0x%04x grown to %u bytes\n",
            (uint32_t)h->sel, (uint32_t)(h->limit - h->base));
    return 0;
}

static WORD heap_carve(uint8_t *mem, struct local_heap *h, WORD flags,
                       WORD bytes, WORD kind)
{
    uint16_t o;

    for (o = h->base; o < h->limit; ) {
        uint16_t size = rd16(mem + o);
        uint16_t next = (uint16_t)(o + LH_HDR + size);

        if (size == 0 || next > h->limit) break;

        if (rd16(mem + o + 2) == LH_FREE && size >= bytes) {
            /* Split only if what is left can hold a header and
               something worth allocating; otherwise hand over the lot. */
            if (size >= bytes + LH_HDR + 2) {
                uint16_t rest = (uint16_t)(o + LH_HDR + bytes);

                wr16(mem + rest, (WORD)(size - bytes - LH_HDR));
                wr16(mem + rest + 2, LH_FREE);
                wr16(mem + o, bytes);
            }
            wr16(mem + o + 2, kind);

            /* LMEM_ZEROINIT is 0x0040, and a program that asks for it
               and does not get it fails somewhere else entirely. */
            if (flags & LMEM_ZEROINIT) {
                uint16_t i, n = rd16(mem + o);
                for (i = 0; i < n; i++) mem[o + LH_HDR + i] = 0;
            }
            return (WORD)(o + LH_HDR);
        }
        o = next;
    }

    return 0;
}

WORD W16LocalFree(WORD handle);          /* the moveable path unwinds */

static WORD heap_alloc(uint8_t *mem, struct local_heap *h, WORD flags,
                       WORD bytes, WORD kind)
{
    WORD got;

    if (bytes == 0) bytes = 1;
    bytes = (WORD)((bytes + 1) & ~1u);       /* keep every block even */

    got = heap_carve(mem, h, flags, bytes, kind);
    if (got) return got;

    if (heap_grow(mem, h, bytes) == 0) {
        got = heap_carve(mem, h, flags, bytes, kind);
        if (got) return got;
    }

    kprintf("w16: local heap full at %u bytes, %u more refused\n",
            (uint32_t)(h->limit - h->base), (uint32_t)bytes);
    return 0;
}

/*
 * **A MOVEABLE ALLOCATION IS TWO BLOCKS**: the payload, and the two-byte
 * entry that holds where the payload is. The handle a program gets is
 * the ENTRY's, which is what makes `*handle` the block's address the way
 * the documentation promised - see the note on the arena above for the
 * program that found out it was not.
 *
 * The entry is carved SECOND on purpose. Carving it first and then
 * failing to find room for the payload leaves a two-byte hole for
 * nothing, and the payload is the allocation that can actually fail: it
 * is the large one, and the one that may have to grow the heap.
 */
WORD W16LocalAlloc(WORD flags, WORD bytes)
{
    uint8_t *mem;
    struct local_heap *h = current_heap(&mem);
    WORD block, entry;

    if (!h) {
        kprintf("w16: LocalAlloc with no local heap for this task\n");
        return 0;
    }

    if (!(flags & LMEM_MOVEABLE))
        return heap_alloc(mem, h, flags, bytes, LH_FIXED);

    block = heap_alloc(mem, h, flags, bytes, LH_MOVED);
    if (!block) return 0;

    entry = heap_alloc(mem, h, 0, 2, LH_ENTRY);
    if (!entry) {
        W16LocalFree(block);
        kprintf("w16: no room for the handle entry of a moveable block\n");
        return 0;
    }

    wr16(mem + entry, block);
    return entry;
}

/*
 * **A BLOCK IN THE RUNNING TASK'S OWN LOCAL HEAP, WITH TEXT IN IT.**
 *
 * This is what EM_GETHANDLE and EM_SETHANDLE need and it is the only
 * way they can work: the handle an edit control hands over has to be
 * one the PROGRAM can lock, and a local handle is an offset into
 * whichever segment DS names - so the block has to be in the caller's
 * DGROUP rather than anywhere this kernel would naturally put it.
 *
 * NOTEPAD.EXE is what asks. Its File Open reads the file into a block
 * of its own and hands the block to the control; its File Save asks the
 * control for one and writes what is in it. Answering zero, which is
 * what this did before, is what "the file is too large for Notepad"
 * means: the program asked for the buffer, got nothing, and reported
 * the only failure it has a message for.
 */
WORD w16_local_dup(const char *text, int len)
{
    uint8_t *mem;
    struct local_heap *h = current_heap(&mem);
    WORD handle;
    int i;

    if (!h || !text || len < 0) return 0;

    handle = W16LocalAlloc(0, (WORD)(len + 1));
    if (!handle) return 0;

    for (i = 0; i < len; i++) mem[handle + i] = (uint8_t)text[i];
    mem[handle + len] = 0;
    return handle;
}

/*
 * **AND THIS HAS TO RESOLVE**, because the handle arrives from a PROGRAM:
 * EM_SETHANDLE is a program handing an edit control a block it allocated
 * itself, and since 16.38 that may be a moveable one. Reading the entry
 * as though it were text gives two bytes of address and then whatever
 * follows the entry in the heap.
 */
char *w16_local_ptr(WORD handle)
{
    uint8_t *mem;
    struct local_heap *h = current_heap(&mem);

    if (!h || !handle) return NULL;

    handle = lh_resolve(mem, h, handle);

    if (handle < h->base || handle >= h->limit) {
        kprintf("w16: local handle 0x%04x is not in this heap\n",
                (uint32_t)handle);
        return NULL;
    }
    return (char *)(mem + handle);
}

WORD W16LocalFree(WORD handle)
{
    uint8_t *mem;
    struct local_heap *h = current_heap(&mem);
    uint16_t o;
    WORD data;

    if (!h || !handle) return handle;

    /* An entry takes its block with it, and in that order: reading the
       block's offset out of the entry has to happen before the entry is
       the free space the next carve may split. */
    data = lh_resolve(mem, h, handle);
    if (data != handle) {
        uint16_t b = (uint16_t)(data - LH_HDR);

        if (b >= h->base && b < h->limit) wr16(mem + b + 2, LH_FREE);
        else kprintf("w16: LocalFree(0x%04x) names a block at 0x%04x that "
                     "is not in this heap\n", (uint32_t)handle,
                     (uint32_t)data);
    }

    o = (uint16_t)(handle - LH_HDR);
    if (o < h->base || o >= h->limit) {
        kprintf("w16: LocalFree(0x%04x) is not in this heap\n",
                (uint32_t)handle);
        return handle;                       /* non-zero means it failed */
    }

    wr16(mem + o + 2, LH_FREE);
    coalesce(mem, h);
    return 0;                                /* zero means it worked */
}

WORD W16LocalSize(WORD handle)
{
    uint8_t *mem;
    struct local_heap *h = current_heap(&mem);
    uint16_t o;

    if (!h || !handle) return 0;
    handle = lh_resolve(mem, h, handle);
    o = (uint16_t)(handle - LH_HDR);
    if (o < h->base || o >= h->limit) return 0;
    return rd16(mem + o);
}

/*
 * **A LOCAL HANDLE SURVIVES LocalReAlloc, AND THAT IS NOT A COURTESY.**
 *
 * This grew the block by allocating a new one, copying and freeing the
 * old, and returning the new handle - which is a legal thing for a
 * FIXED block and is wrong for every other kind. In Windows a moveable
 * local block's handle is an entry in a table holding the block's
 * current address, so the heap could shuffle memory underneath a
 * program and the value the program held never changed. **That is the
 * whole reason the indirection existed**, and it is why a 1993 program
 * is entitled to keep the handle it got from LocalAlloc across a
 * LocalReAlloc.
 *
 * SYSEDIT.EXE does exactly that, and it is the first program here to:
 * it asks for two bytes, reallocates to the size of the file it is
 * about to read, and then reads the file into THE ORIGINAL HANDLE. What
 * that produced was the file written six bytes before the new block -
 * over the block header - so the next LocalAlloc walked a chain whose
 * second link was the text of SYSTEM.INI, found no free block, grew the
 * heap, still found none, and reported the heap full with fifty-four
 * kilobytes in it. **None of that names the reallocation.**
 *
 * 16.5 settled that nothing here moves and that the handle therefore IS
 * the offset. That stays true; what it did not cover is a block that
 * has to get BIGGER. So the block grows WHERE IT IS, by swallowing the
 * free blocks after it and, when it is the last one, by growing the
 * heap. The offset does not change, which is what the program is
 * relying on.
 *
 * A block that cannot grow in place - because something allocated sits
 * immediately after it - still has to move. **For a MOVEABLE block that
 * is now invisible to the program**, which is what the table exists for
 * and what 16.38 added: the payload moves, the entry is rewritten, and
 * the handle the caller holds is the one it gets back. For a FIXED block
 * the handle does change, which is the case Windows handled the same way,
 * and it is LOGGED rather than left silent because the symptom of a
 * program ignoring the new handle is what the paragraph above describes.
 */
WORD W16LocalReAlloc(WORD handle, WORD bytes, WORD flags)
{
    uint8_t *mem;
    struct local_heap *h = current_heap(&mem);
    uint16_t o, size;
    WORD old, fresh, data;

    if (!h || !handle) return 0;

    /*
     * LMEM_MODIFY means "ignore the size and change the attributes", and
     * converting a fixed block to moveable hands back a DIFFERENT handle
     * even in Windows. Nothing in the distribution asks, so it is refused
     * by name rather than treated as a resize to whatever `bytes` held.
     */
    if (flags & LMEM_MODIFY) {
        static int said;

        if (!said++)
            kprintf("w16: LocalReAlloc LMEM_MODIFY is not implemented, the "
                    "block is left as it is\n");
        return handle;
    }

    data = lh_resolve(mem, h, handle);
    old = W16LocalSize(handle);
    if (!old) return 0;

    if (bytes == 0) bytes = 1;
    bytes = (WORD)((bytes + 1) & ~1u);
    if (bytes <= old) return handle;         /* shrinking fits where it is */

    o = (uint16_t)(data - LH_HDR);

    /*
     * Swallow whatever free space follows, growing the heap when this
     * block is the last one in it. Each round absorbs one block, and the
     * loop ends either with room or against something in use.
     */
    for (;;) {
        uint16_t next;

        size = rd16(mem + o);
        if (size >= bytes) break;

        next = (uint16_t)(o + LH_HDR + size);
        if (next >= h->limit) {
            if (heap_grow(mem, h, bytes) != 0) break;
            continue;                        /* the new space is free */
        }
        if (rd16(mem + next + 2) != LH_FREE) break;   /* it cannot grow here */
        wr16(mem + o, (WORD)(size + LH_HDR + rd16(mem + next)));
    }

    if (size >= bytes) {
        /* Hand back what is left over, on heap_carve's own rule. */
        if (size >= bytes + LH_HDR + 2) {
            uint16_t rest = (uint16_t)(o + LH_HDR + bytes);

            wr16(mem + rest, (WORD)(size - bytes - LH_HDR));
            wr16(mem + rest + 2, LH_FREE);
            wr16(mem + o, bytes);
        }
        if (flags & LMEM_ZEROINIT) {
            uint16_t i, n = rd16(mem + o);

            for (i = old; i < n; i++) mem[data + i] = 0;
        }
        return handle;
    }

    /*
     * It has to move. A moveable block's payload is allocated on its own
     * - NOT through W16LocalAlloc, which would make a second entry for a
     * handle the caller already holds - and the entry it already has is
     * rewritten, so the caller's handle comes back unchanged.
     */
    if (data != handle) {
        fresh = heap_alloc(mem, h, flags, bytes, LH_MOVED);
        if (!fresh) return 0;

        {
            WORD i;
            for (i = 0; i < old; i++) mem[fresh + i] = mem[data + i];
        }
        wr16(mem + (uint16_t)(data - LH_HDR) + 2, LH_FREE);
        coalesce(mem, h);
        wr16(mem + handle, fresh);
        return handle;
    }

    /*
     * **LMEM_MOVEABLE ON A FIXED BLOCK MEANS "IT MAY MOVE", NOT "MAKE IT
     * MOVEABLE"**, and the block stays FIXED: what comes back is its new
     * address, which the caller stores in place of the old one. Passing
     * the flag on to LocalAlloc made a moveable block and handed back its
     * ENTRY - so COMMCTRL.DLL, growing its toolbar's state and storing the
     * answer with SetWindowWord exactly as it should, wrote 118 bytes over
     * a two-byte entry and the heap behind it, and every allocation after
     * that found a chain it could not walk. 17.9.
     */
    fresh = W16LocalAlloc((WORD)(flags & ~LMEM_MOVEABLE), bytes);
    if (!fresh) return 0;

    {
        WORD i;
        for (i = 0; i < old; i++) mem[fresh + i] = mem[data + i];
    }
    W16LocalFree(data);
    if (!(flags & LMEM_MOVEABLE))
        kprintf("w16: LocalReAlloc had to MOVE a FIXED block 0x%04x to "
                "0x%04x without LMEM_MOVEABLE - a caller that kept the old "
                "handle will write over the heap\n",
                (uint32_t)handle, (uint32_t)fresh);
    return fresh;
}

/*
 * **LocalLock IS THE INDIRECTION AND NOTHING ELSE.** A moveable handle
 * names an entry holding the block's offset and a fixed one names the
 * block, which is why this is `lh_resolve` under another name rather
 * than the identity it was until 16.38.
 *
 * The LOCK is still the true answer 16.3 gave LockSegment: a lock over
 * something that does not move has already succeeded, so there is no
 * count to keep and Unlock can honestly report it reached zero. What
 * changed is not the locking, it is what the handle points at.
 */
WORD W16LocalLock(WORD handle)
{
    uint8_t *mem;
    struct local_heap *h = current_heap(&mem);

    if (!h || !handle) return handle;
    return lh_resolve(mem, h, handle);
}

BOOL W16LocalUnlock(WORD handle) { (void)handle; return 0; }

/* ------------------------------------------------------------------ */
/* Starting a task                                                    */
/* ------------------------------------------------------------------ */

/*
 * THE ONE ENTRY POINT IN THE API THAT RETURNS SIX VALUES.
 *
 * Every C runtime of the era opens with this call and then reads the
 * registers apart:
 *
 *      AX  non-zero if the task was created
 *      CX  the stack limit
 *      DX  nCmdShow, how the program was told to show itself
 *      ES:BX  the command line, as a PASCAL string
 *      SI  hPrevInstance - zero when this is the only copy running
 *      DI  hInstance
 *
 * hPrevInstance being zero is not a placeholder: it is what a program
 * checks to decide whether to register its window classes, and getting
 * it wrong means the second instance of a program registers nothing and
 * the first one is fine. Nothing here runs two copies of anything, so
 * zero is the true answer rather than the convenient one.
 *
 * The instance handle is the caller's DGROUP selector, which is what
 * Windows used too - an HINSTANCE was the automatic data segment, and
 * that is why GetInstanceData and the module database could be reached
 * from one.
 */
/* The event every task starts with set - see Win16WaitEvent. */
static uint8_t g_start_event[TASK_MAX + 1];

/*
 * **THE LOCAL HEAP GOES ABOVE THE STACK, WHEREVER THE STACK IS WHEN
 * InitTask RUNS**, December 2026. Windows placed a task's heap in
 * InitTask; the loader here places it at load, after the stack the
 * header asks for, and for every program built with a C runtime the two
 * are the same place.
 *
 * A Visual Basic 3 program is the exception. Its first segment is a far
 * call into VBRUN300.DLL, which runs BEFORE InitTask: it grows the data
 * segment, copies its own data into the bottom of it, moves the stack
 * above that, records the stack's new bottom in the instance header at
 * offset 0x0E, and only then lets the C runtime call InitTask. The heap
 * the loader made was left in the middle of the moved stack, and the
 * first LocalAlloc handed out memory the stack was using - which turned
 * up two hundred calls later as a floating-point word in a table of
 * selectors.
 *
 * So a heap that nothing has allocated from yet, below a stack bottom
 * somebody has recorded, is moved to start at that bottom and run to the
 * segment's end. Every other program has a zero there and is untouched.
 */
static void heap_after_stack(uint16_t ds)
{
    struct local_heap *h = heap_of(ds);
    uint8_t *mem = heap_mem(ds);
    uint16_t bottom, base;

    if (!h || !mem) return;
    bottom = rd16(mem + 0x0E);
    if (!bottom || bottom <= h->base || bottom >= h->limit) return;
    if (rd16(mem + h->base + 2) != LH_FREE ||
        rd16(mem + h->base) != (WORD)(h->limit - h->base - LH_HDR))
        return;                         /* something is in it already */

    base = (uint16_t)((bottom + 15) & ~15);
    if (base + LH_HDR + 16 > h->limit) return;
    h->base = base;
    wr16(mem + base, (WORD)(h->limit - base - LH_HDR));
    wr16(mem + base + 2, LH_FREE);
    kprintf("w16: local heap for 0x%04x moved above its stack, to 0x%04x "
            "- 0x%04x\n", (uint32_t)ds, (uint32_t)base, (uint32_t)h->limit);
}

void Win16InitTask(struct regs *r)
{
    struct win16_ctx c;
    int me = task_cur();

    /*
     * **A LIBRARY IS NOT A TASK.** PSUT16.DLL, Photoshop 3's 16-bit half,
     * was linked with an application's startup: InitTask, WaitEvent,
     * InitApp, then WinMain - which in a library is the runtime's stub,
     * "R6021 - no main procedure" and FatalAppExit. Photoshop ran on
     * Win32s, so that path cannot have been taken there: InitTask from a
     * library's entry fails, and the runtime's own exit ends the entry.
     */
    if (ne_dll_in_entry()) {
        kprintf("w16: InitTask from a library's entry point, which is not a task\n");
        r->rax = 0;
        return;
    }
    if (me >= 0 && me <= TASK_MAX) g_start_event[me] = 1;

    if (!win16_context(&c)) {
        kprintf("w16: InitTask with no 16-bit caller\n");
        r->rax = 0;
        return;
    }

    heap_after_stack(c.ds);

    r->rax = 1;                                   /* it worked */
    r->rdi = c.ds;                                /* hInstance */
    r->rsi = 0;                                   /* hPrevInstance */
    r->rdx = 1;                                   /* SW_SHOWNORMAL */
    r->rcx = 0;                                   /* stack limit */
    /*
     * **ES:BX IS THE COMMAND LINE'S TEXT, NOT ITS LENGTH BYTE**, and
     * the first program to actually read one is what settled that.
     *
     * 16.11 put a PASCAL string at PSP offset 0x80 - a length byte then
     * the text - because that is what DOS put there, and pointed BX at
     * it. Every program until now took the pointer and ignored what was
     * behind it, so nothing could tell. NOTEPAD.EXE started with a
     * filename on its command line passed that pointer straight through
     * as `lpCmdLine`, took the first character it found as the start of
     * the name, and asked this kernel to open a file whose name began
     * with a byte of value 12.
     *
     * So the PSP keeps the length byte where DOS kept it and BX names
     * the text, which is what an `lpCmdLine` is. See w16_set_cmdline
     * for the terminator, which is a CR for DOS and a NUL for C.
     */
    r->rbx = KD_CMDLINE + 1;
    r->es  = g_kdata_sel;

    /*
     * The environment's program path is filled in HERE rather than at
     * init, because which module is running is not known until one is -
     * and `w16_module_path` is keyed by the instance InitTask has just
     * been handed.
     */
    if (g_env && g_env_sel) {
        const char *path = w16_module_path(c.ds);
        int i = 0;

        while (path[i] && ENV_PATH + i < ENV_SIZE - 1) {
            g_env[ENV_PATH + i] = (uint8_t)path[i];
            i++;
        }
        g_env[ENV_PATH + i] = 0;

        g_kdata[PSP_ENVSEG]     = (uint8_t)g_env_sel;
        g_kdata[PSP_ENVSEG + 1] = (uint8_t)(g_env_sel >> 8);
    }

    kprintf("w16: InitTask, instance 0x%04x\n", (uint32_t)c.ds);
}

/*
 * WaitEvent is where a Win16 program gives the processor up, and it is
 * the reason a cooperatively scheduled system worked at all: GetMessage
 * calls it when the queue is empty, and nothing else in the program
 * ever yields.
 *
 * This kernel already enforces that model from the other side - the
 * timer only marks a reschedule when it interrupted ring 0, so 16-bit
 * code runs to its next trap whatever else wants the processor. So the
 * yield here is the whole of what this call means, and it is a real one
 * rather than a return: a thread that does not yield here is a thread
 * nothing else can get past.
 */
void Win16WaitEvent(WORD task)
{
    /*
     * A YIELD RATHER THAN A WAIT, because the one place a program calls
     * this is its startup - InitTask, WaitEvent(0), InitApp - and a task
     * that has no window yet has no queue anything can arrive in.
     *
     * **AND THE FIRST ONE DOES NOT EVEN YIELD**, because 3.1 started
     * every task with its event already set: the startup WaitEvent took
     * it and returned, and the new task ran on to its first real yield -
     * GetMessage, after it had made its main window. WinExec returns to
     * the parent then. Yielding here handed the processor back before
     * the child had a window, and Office 4.3's Setup bootstrap, which
     * asks FindWindow whether ACMSETUP is still running the moment
     * WinExec returns, was told no and deleted every file it had staged.
     */
    int me = task_cur();

    (void)task;
    if (me >= 0 && me <= TASK_MAX && g_start_event[me]) {
        g_start_event[me] = 0;
        return;
    }
    ctx_yield();
}

DWORD Win16KernelGetVersion(void)
{
    /*
     * 3.10, which is what Windows 3.11 reported: the .11 was in the
     * shell rather than the API level. The high word is the MS-DOS
     * version and there is no MS-DOS under this, so it stays zero and
     * says so.
     */
    return 0x00000A03ul;
}

int W16GetModuleFileName(WORD inst, DWORD lpbuf, int max)
{
    char *buf = (char *)w16_ptr(lpbuf);
    const char *name = w16_module_path(inst);
    int i = 0;

    if (!buf || max <= 0) return 0;

    while (name[i] && i < max - 1) { buf[i] = name[i]; i++; }
    buf[i] = 0;
    return i;
}

/* ------------------------------------------------------------------ */
/* Which module is which                                              */
/* ------------------------------------------------------------------ */

/*
 * An HINSTANCE is a DGROUP selector, so this is keyed by one. The
 * loader says the name; GetModuleFileName reads it back.
 *
 * A boot module has no path at all - it arrived in memory beside the
 * kernel - so what comes back is the name out of the NE header rather
 * than an invented drive and directory. A program that prints its own
 * filename gets something true instead of something plausible.
 */
#define MODNAME_MAX 64      /* every module loaded at once, which Office 4.2 setup made more than eight */

static struct {
    uint16_t sel;
    char     name[128];          /* a full path, for a file off a disk */
} g_modnames[MODNAME_MAX];

void w16_module_name(uint16_t sel, const char *name)
{
    int i, j;

    if (!sel) return;

    for (i = 0; i < MODNAME_MAX; i++)
        if (g_modnames[i].sel == sel || !g_modnames[i].sel) break;
    if (i == MODNAME_MAX) return;

    g_modnames[i].sel = sel;
    for (j = 0; name && name[j] && j < (int)sizeof(g_modnames[0].name) - 1; j++)
        g_modnames[i].name[j] = name[j];
    g_modnames[i].name[j] = 0;
}

/*
 * **THE COMMAND LINE IS A PASCAL STRING AT PSP OFFSET 0x80**, which is
 * also where DOS put one - 16.11 found that the two descriptions were
 * never in conflict, because DOS wrote a length byte there and the text
 * after it. So this writes one string that satisfies a C runtime
 * reading ES:BX and a runtime scanning a PSP, and ends it with the
 * CARRIAGE RETURN some startup code looks for instead of the length.
 *
 * DOS allowed 127 characters and so does this, for the same reason it
 * allowed exactly that: the length is one byte and the PSP has 128.
 */
void w16_set_cmdline(const char *args)
{
    int n = 0;

    if (!g_kdata) return;

    while (args && args[n] && n < 126) {
        g_kdata[KD_CMDLINE + 1 + n] = (uint8_t)args[n];
        n++;
    }

    g_kdata[KD_CMDLINE] = (uint8_t)n;

    /*
     * **BOTH TERMINATORS, AND THE NUL COMES FIRST.** DOS ended a
     * command line with a carriage return and a C runtime wants a NUL,
     * and there is room for both - but the order matters and the first
     * program to read one is what settled it: a runtime that hands
     * ES:BX straight to WinMain as `lpCmdLine` and scans for a NUL puts
     * the CR INSIDE the string when the CR comes first, and then asks
     * to open a file whose name ends in a carriage return. A scanner
     * looking for the CR reads bytes rather than a string and finds it
     * either way.
     */
    g_kdata[KD_CMDLINE + 1 + n] = 0;
    g_kdata[KD_CMDLINE + 2 + n] = 0x0D;
}

const char *w16_module_path(uint16_t sel)
{
    int i;

    for (i = 0; i < MODNAME_MAX; i++)
        if (g_modnames[i].sel == sel && g_modnames[i].name[0])
            return g_modnames[i].name;
    return "";
}

/*
 * **AND THE NAME GOES BACK WHEN THE MODULE DOES**, which is the sixth
 * instance of the shape this file's gotchas state flatly: a fixed-size
 * table with nothing that frees a slot is a countdown. There are eight
 * of these and a single boot loads twelve modules.
 *
 * It is worse than running out, and for the reason 16.18 found one level
 * along: **the table is keyed by a DGROUP selector, and selectors are
 * reused.** A module loaded after the table filled got no name at all;
 * one loaded into a recycled selector got the name of a module that had
 * finished, so a program asking GetModuleFileName for its own path
 * would have been told somebody else's - a plausible wrong answer,
 * which is the only kind this project keeps meeting.
 */
void w16_module_gone(uint16_t sel)
{
    int i;

    for (i = 0; i < MODNAME_MAX; i++)
        if (g_modnames[i].sel == sel) {
            g_modnames[i].sel = 0;
            g_modnames[i].name[0] = 0;
        }
}

/* ------------------------------------------------------------------ */
/* Segments, which are never discarded                                */
/* ------------------------------------------------------------------ */

/*
 * LockSegment and UnlockSegment exist because Windows could THROW CODE
 * AWAY. A segment marked DISCARDABLE could be dropped when memory ran
 * short and faulted back in when something called into it, and a program
 * locked one down while it held a pointer into it.
 *
 * **NOTHING HERE IS EVER DISCARDED, so both of these are true answers
 * rather than stubs.** The reason is not that discarding is hard: it is
 * that the problem it solved is gone. Discarding bought room on a
 * machine with a megabyte, and "The hardware this has to run on" puts
 * the floor at four gigabytes - so every segment is loaded when the
 * module is loaded and stays where it was put, and a lock over something
 * that cannot move is a lock that has already succeeded.
 *
 * A program cannot tell. It can ask for a lock and get one; it can
 * unlock and be told the count reached zero; and the address it holds is
 * valid either way, which is the only thing the calls exist to promise.
 *
 * What a program WOULD notice is the one thing worth writing down: a
 * module whose code segments would have been discarded under pressure
 * occupies all of its memory here, all of the time. On the target
 * machine that is a rounding error, and on a machine small enough for it
 * to matter this kernel would not boot.
 */
WORD W16LockSegment(WORD segment)
{
    /*
     * -1 means the caller's own data segment, which is the form a
     * program uses to pin its DGROUP before taking a pointer into it.
     */
    if (segment == 0xFFFF) {
        struct win16_ctx c;

        if (!win16_context(&c)) return 0;
        return c.ds;
    }
    return segment;
}

/* Zero means the lock count reached zero, which it always has. */
WORD W16UnlockSegment(WORD segment)
{
    (void)segment;
    return 0;
}


/* ------------------------------------------------------------------ */
/* The global heap                                                    */
/* ------------------------------------------------------------------ */

/*
 * Milestone 16.5, and the difference from the local heap in 16.2 is the
 * whole of it: **a global allocation is its own SEGMENT.**
 *
 * LocalAlloc carves a piece out of the program's automatic data segment
 * and hands back an offset, so a local handle is sixteen bits and near.
 * GlobalAlloc allocates memory the program has no selector for, and so
 * it has to make one - which is why GlobalLock returns a FAR pointer
 * where LocalLock returns something the caller can already reach. That
 * is not a quirk of the API, it is the only way to name memory outside
 * DGROUP on a segmented machine.
 *
 * It is also why a Win16 program could use more than 64K at all, and why
 * the limit on a single allocation was one segment: a selector describes
 * at most 64K, so anything larger needed the huge-pointer convention and
 * a run of consecutive selectors, __AHINCR apart. **That is here as of
 * the installers**: MS Test's interpreter, which Photoshop 3's Setup
 * runs its script in, grows a block to 82K before it has read the
 * script, and was refused with nothing on the screen. ldt_alloc has
 * tiled a run from the start, so a large block is one call; and the
 * handle is the first selector of the run.
 *
 * **THE HANDLE IS THE SELECTOR.** Windows made a moveable handle
 * something else - an entry in a table it could rewrite when it shuffled
 * memory - because it MOVED blocks. Nothing here shuffles, for the same
 * reason nothing here discards: the machine has four gigabytes and the
 * problem that machinery solved is gone. So a handle and a selector are
 * the same number, GlobalLock is a shift, and GlobalHandle is the
 * identity. **A block DOES move when it grows**, since 17.9 - and the
 * descriptor is the table that move rewrites, so the handle survives it
 * exactly as Windows' did. See GlobalReAlloc.
 *
 * A program cannot tell. What it would notice, written down because it
 * is the real cost: GlobalCompact can never free anything up, so a
 * program that allocates until compaction saves it will fail here where
 * it would have survived. On a 640K machine that mattered; the floor
 * here is four gigabytes.
 */

/* Word and Excel each hold hundreds, and run at once since tasks do. */
#define GLOBAL_MAX   2048
#define GLOBAL_LIMIT 65536u             /* one selector's worth */
#define GLOBAL_HUGE  (16u << 20)        /* the most one block may be */

struct global_block {
    uint16_t sel;               /* 0 when the slot is free; also the handle */
    void    *mem;
    uint32_t size;
    int      lock;

    /*
     * The block points at memory somebody else owns - a resource inside
     * a module image - so freeing it releases the selector and must not
     * touch the memory. See w16_global_wrap.
     */
    int      borrowed;
};

static struct global_block g_global[GLOBAL_MAX];

static struct global_block *global_of(WORD handle)
{
    int i;

    if (!handle) return NULL;
    for (i = 0; i < GLOBAL_MAX; i++)
        if (g_global[i].sel == handle) return &g_global[i];
    return NULL;
}

static int module_seg(WORD sel);

/*
 * **HOW FAR A FAR POINTER REACHES INTO ITS GLOBAL BLOCK**, December 2026:
 * the bytes from it to the end of the block, across the run of selectors
 * a block past 64K is tiled as - its handle, then 8 apart - or nought for
 * a pointer into no global block. The DIB calls ask it, because the
 * Visual Basic 3 runtime loads a 512 by 384 picture of 151K into one
 * huge block and hands over its first selector, and a decoder bounded at
 * one selector's 64K left the top two thirds of it black.
 */
uint32_t w16_global_reach(DWORD far)
{
    WORD sel = (WORD)(far >> 16), off = (WORD)far;
    struct global_block *best = NULL;
    int i;

    for (i = 0; i < GLOBAL_MAX; i++) {
        struct global_block *b = &g_global[i];

        if (!b->sel || b->sel > sel || ((sel - b->sel) & 7)) continue;
        if (!best || b->sel > best->sel) best = b;
    }
    if (best) {
        uint32_t at = (uint32_t)((sel - best->sel) >> 3) * 65536u + off;

        if (at < best->size) return best->size - at;
    }
    return 0;
}

/* What GlobalSize answers for a block, set apart from the memory behind
   it - which LocalInit takes to the whole segment ahead of the heap
   needing it, see W16LocalInit. */
static void global_set_size(WORD sel, uint32_t size)
{
    struct global_block *b = global_of(sel);

    if (b) b->size = size;
}

static void global_heap_grew(WORD sel, uint32_t limit)
{
    struct global_block *b = global_of(sel);

    if (b && b->size < limit) b->size = limit;
}

/*
 * GMEM_ZEROINIT is 0x0040, the same bit LMEM_ZEROINIT is, and a program
 * that asks for zeroed memory and does not get it fails somewhere else
 * entirely - usually in a string it thought was empty.
 */
#define GMEM_ZEROINIT 0x0040
#define GMEM_MODIFY   0x0080

WORD W16GlobalAlloc(WORD flags, DWORD bytes)
{
    int i;
    void *mem;
    uint16_t sel;

    if (bytes == 0) bytes = 1;

    if (bytes > GLOBAL_HUGE) {
        /*
         * Refused rather than truncated: a caller handed a handle
         * covering less than it asked for writes off the end of it.
         */
        kprintf("w16: GlobalAlloc of %u bytes is past the %u one block "
                "may be\n", bytes, GLOBAL_HUGE);
        return 0;
    }

    for (i = 0; i < GLOBAL_MAX; i++)
        if (!g_global[i].sel) break;
    if (i == GLOBAL_MAX) {
        kprintf("w16: all %d global blocks are in use\n", GLOBAL_MAX);
        return 0;
    }

    /* LOW, because a selector is about to describe it and a segment base
       is 32 bits in every processor mode. */
    mem = kalloc_low((size_t)bytes);
    if (!mem) {
        kprintf("w16: no low memory for %u global bytes\n", bytes);
        return 0;
    }

    if (flags & GMEM_ZEROINIT) {
        uint32_t k;
        for (k = 0; k < bytes; k++) ((uint8_t *)mem)[k] = 0;
    }

    sel = ldt_alloc(seg_linear(mem), bytes, 0);
    if (!sel) {
        kprintf("w16: no selector for a global block\n");
        kfree(mem);
        return 0;
    }

    g_global[i].sel      = sel;
    g_global[i].mem      = mem;
    g_global[i].size     = bytes;
    g_global[i].lock     = 0;
    g_global[i].borrowed = 0;
    return sel;
}

/*
 * **A RESOURCE HANDLE IS A GLOBAL HANDLE**, and that is not a
 * convenience - it is how the API is shaped. The documented way to reach
 * a resource is
 *
 *      h = FindResource(inst, name, type);
 *      r = LoadResource(inst, h);
 *      p = LockResource(r);
 *
 * and LockResource IS GlobalLock: every program of the era used them
 * interchangeably, because a loaded resource was an ordinary moveable
 * global block that Windows could discard and reload.
 *
 * Modelling the two separately looks harmless and is not. CLOCK.EXE
 * calls GlobalLock on the handle FindResource gave it, got zero from a
 * table that had never heard of it, and dereferenced a null far pointer
 * - a page fault at offset 2 with ES zero, eight calls away from
 * anything named "resource".
 *
 * So a resource handle comes out of the same table, with the memory
 * borrowed rather than allocated.
 */
WORD w16_global_wrap(const void *mem, uint32_t size)
{
    int i;
    uint16_t sel;

    if (!mem || !size || size > GLOBAL_LIMIT) return 0;

    for (i = 0; i < GLOBAL_MAX; i++)
        if (!g_global[i].sel) break;
    if (i == GLOBAL_MAX) return 0;

    sel = ldt_alloc(seg_linear((void *)mem), size, 0);
    if (!sel) return 0;

    g_global[i].sel      = sel;
    g_global[i].mem      = (void *)mem;
    g_global[i].size     = size;
    g_global[i].lock     = 0;
    g_global[i].borrowed = 1;
    return sel;
}

/*
 * A far pointer at offset zero, which is what the block IS: a whole
 * segment rather than a piece of one.
 */
DWORD W16GlobalLock(WORD handle)
{
    struct global_block *b = global_of(handle);

    /*
     * **AND A REFUSAL THAT SAYS NOTHING COSTS A DAY**, which is 16.33's
     * lesson about GlobalReAlloc one function along. Zero out of
     * GlobalLock is what a program of the era reports as out of memory -
     * or, in WRITE.EXE's case, does not report at all: it frees what it
     * has and exits with a status of nought, which from outside is a
     * program that decided not to run.
     */
    if (!b) {
        if (module_seg(handle)) return (DWORD)handle << 16;
        if (meta_is(handle)) {                  /* see meta_global */
            WORD g = meta_global(handle);

            return g ? W16GlobalLock(g) : 0;
        }
        kprintf("w16: GlobalLock(0x%04x) - not a block this kernel gave "
                "out\n", (uint32_t)handle);
        return 0;
    }
    b->lock++;
    return (DWORD)handle << 16;
}

/*
 * Zero when the block is fully unlocked, which is the convention every
 * caller checks - and the opposite of what most of the API returns.
 */
BOOL W16GlobalUnlock(WORD handle)
{
    struct global_block *b = global_of(handle);

    if (!b && meta_is(handle)) {
        WORD g = meta_global(handle);

        return g ? W16GlobalUnlock(g) : 0;
    }
    if (!b) return 0;
    if (b->lock > 0) b->lock--;
    return b->lock != 0;
}

DWORD W16GlobalSize(WORD handle)
{
    struct global_block *b = global_of(handle);

    /*
     * **A DATA SEGMENT WITH A LOCAL HEAP IS AS BIG AS THE HEAP REACHES.**
     * The loader gives DGROUP all 64K so that the heap can grow in place,
     * and this answered the 64K - so Word 6, which sizes its own memory
     * manager off GlobalSize of its data segment, capped the answer at
     * 0xFFF0, found no room to grow it and said there was not enough
     * memory to run Word. Windows grew DGROUP as the heap did, and the
     * heap's end is the size that number meant.
     */
    if (!b && module_seg(handle)) {
        struct local_heap *h = heap_of(handle);

        if (h) return ((DWORD)h->limit + 15u) & ~15ul;
        return ldt_limit(handle) + 1;
    }
    if (!b && meta_is(handle)) return meta_bytes(handle);
    return b ? b->size : 0;
}

/* Zero means it worked; the handle back means it did not. */
WORD W16GlobalFree(WORD handle)
{
    struct global_block *b = global_of(handle);

    if (!b && meta_is(handle))
        return DeleteMetaFile((HMETAFILE)handle) ? 0 : handle;
    if (!b) {
        kprintf("w16: GlobalFree(0x%04x) - not a block this kernel gave "
                "out\n", (uint32_t)handle);
        return handle;
    }

    if (b->lock) {
        /*
         * Freeing something still locked is a program bug, and the
         * documented behaviour is to refuse rather than to oblige: a
         * caller holding a far pointer into it is about to use it.
         */
        kprintf("w16: GlobalFree(0x%04x) while locked %d deep\n",
                (uint32_t)handle, b->lock);
        return handle;
    }

    /*
     * **A HEAP LocalInit PUT IN THE BLOCK GOES WITH IT.** The record is
     * keyed by the selector and selectors are reused, so one left behind
     * is found by the NEXT owner of the number - which is how COMMCTRL's
     * own data segment was handed DDEML's freed 4K heap, bounds and all,
     * and its toolbar refused at a limit that was never its own. 17.9.
     */
    w16_heap_release(b->sel);
    ldt_free(b->sel);
    if (!b->borrowed) kfree(b->mem);
    b->sel = 0;
    b->mem = NULL;
    b->size = 0;
    return 0;
}

WORD W16GlobalReAlloc(WORD handle, DWORD bytes, WORD flags)
{
    struct global_block *b = global_of(handle);
    WORD fresh;
    uint32_t keep, k;

    /*
     * **A REFUSAL THAT SAYS NOTHING IS THE ONE THAT COSTS A DAY.** Both
     * of these answered zero in silence until 16.33, and zero out of
     * GlobalReAlloc is what a program of the era reports as "out of
     * memory" - so the message the user sees names the symptom and the
     * log named nothing at all. That is the shape CONTROL.EXE's missing
     * .CPL and WINHELP's "Cannot open Help file." both had.
     */
    /*
     * And growing it is growing the heap - the other half of GlobalSize
     * above. The handle does not change: DGROUP never moves here. Up to
     * the ceiling the loader set, which for a task is the bottom of its
     * stack, and said by name past it.
     */
    if (!b && module_seg(handle) && heap_of(handle)) {
        struct local_heap *h = heap_of(handle);
        uint8_t *mem = heap_mem(handle);
        uint32_t old = h->limit;

        if (bytes <= old) return handle;
        if (bytes < old + LH_HDR + 2) bytes = old + LH_HDR + 2;
        if (bytes > h->ceil || !mem) {
            kprintf("w16: GlobalReAlloc of data segment 0x%04x to %u, past "
                    "the %u its stack leaves\n", (uint32_t)handle,
                    (uint32_t)bytes, (uint32_t)h->ceil);
            return 0;
        }
        wr16(mem + old, (WORD)(bytes - old - LH_HDR));
        wr16(mem + old + 2, LH_FREE);
        h->limit = (uint16_t)bytes;
        coalesce(mem, h);
        kprintf("w16: data segment 0x%04x grown to %u by GlobalReAlloc\n",
                (uint32_t)handle, (uint32_t)bytes);
        return handle;
    }

    if (!b) {
        kprintf("w16: GlobalReAlloc(0x%04x) - not a block this kernel gave "
                "out\n", (uint32_t)handle);
        return 0;
    }
    /* GMEM_MODIFY changes a block's flags and not its size, and nothing
       here has a flag a block could change to. */
    if (flags & GMEM_MODIFY) return handle;

    if (bytes == 0) bytes = 1;
    if (bytes > GLOBAL_HUGE) {
        kprintf("w16: GlobalReAlloc to %lu bytes is past the %u one block "
                "may be\n", (unsigned long)bytes, GLOBAL_HUGE);
        return 0;
    }

    /*
     * Shrinking keeps the memory and the limit where they were and
     * records the smaller size, which is what GlobalSize answers. The
     * memory behind it is not given back, and neither did Windows give
     * it back without moving things.
     */
    if (bytes <= b->size) {
        b->size = bytes;
        return handle;
    }

    /*
     * **GROWING MOVES THE BLOCK AND KEEPS THE HANDLE.** It is a copy,
     * because there is no compactor to make room after this block -
     * and until 17.9 it was a copy into a NEW block with a new handle,
     * on the grounds that every caller of the era assigned the result.
     * CARDFILE.EXE does not: it grows a moveable block and goes on
     * using the handle it had, which the API promises it may, and was
     * told "not a block this kernel gave out" on the next GlobalLock -
     * so it could never add a card. 16.38 found the same promise broken
     * for a LOCAL handle; this is the global one.
     *
     * The selector IS the handle, so the move is a rewrite of its
     * descriptor: new memory, same number. A program holding a far
     * pointer into the block keeps a valid one, because the pointer is
     * the selector and an offset.
     */
    fresh = 0;
    {
        void *mem = kalloc_low((size_t)bytes);

        if (!mem) {
            kprintf("w16: no low memory to grow 0x%04x to %lu bytes\n",
                    (uint32_t)handle, (unsigned long)bytes);
            return 0;
        }
        keep = b->size;
        for (k = 0; k < keep; k++)
            ((uint8_t *)mem)[k] = ((uint8_t *)b->mem)[k];
        if (flags & GMEM_ZEROINIT)
            for (k = keep; k < bytes; k++) ((uint8_t *)mem)[k] = 0;

        if (!ldt_move(b->sel, seg_linear(mem), bytes)) {
            /*
             * The run cannot grow where it is, because the selectors after
             * it are in use. Then the handle changes, which the API allows
             * a block to do - every caller of the era but the one 17.9
             * found assigns the result - and the old run is given back.
             */
            uint16_t sel = ldt_alloc(seg_linear(mem), bytes, 0);

            if (!sel || (flags & 0x0002) == 0 || b->lock) {
                if (sel) ldt_free(sel);
                kprintf("w16: could not move 0x%04x to %lu bytes\n",
                        (uint32_t)handle, (unsigned long)bytes);
                kfree(mem);
                return 0;
            }
            kprintf("w16: global block 0x%04x grown to %lu bytes as 0x%04x\n",
                    (uint32_t)handle, (unsigned long)bytes, (uint32_t)sel);
            w16_heap_release(b->sel);
            ldt_free(b->sel);
            if (!b->borrowed) kfree(b->mem);
            b->sel      = sel;
            b->mem      = mem;
            b->size     = bytes;
            b->borrowed = 0;
            return sel;
        }
        if (!b->borrowed) kfree(b->mem);
        b->mem      = mem;
        b->size     = bytes;
        b->borrowed = 0;
        fresh = handle;
    }
    return fresh;
}

/*
 * **A GROWN BLOCK KEEPS ITS HANDLE**, checked by arithmetic, because the
 * program that needs it is Microsoft's Cardfile and a boot runs none of
 * its card commands. 52 bytes grown to 104 is CARDFILE's own first
 * growth, read off its trace.
 *
 * The moved base is the control: a version that grew in place would
 * score the limit and the size, and only a changed base says the copy
 * and the descriptor rewrite are what ran. And the lock is counted,
 * because a kept handle that dropped or doubled its lock count is a
 * GlobalFree refused later for no reason anybody can see.
 */
WORD W16CreateBitmap(int w, int h, WORD planes, WORD bits, DWORD lpbits);
LONG W16GetBitmapBits(WORD hbm, LONG count, DWORD lpbits);
LONG W16SetBitmapBits(WORD hbm, LONG count, DWORD lpbits);

void global_selftest(void)
{
    int score = 0;
    WORD h = W16GlobalAlloc(0x0002, 52);
    struct global_block *b = global_of(h);
    uint32_t base0, k;
    int same = 1;

    if (!h || !b) {
        kprintf("w16: global selftest WRONG, no block\n");
        return;
    }
    for (k = 0; k < 52; k++) ((uint8_t *)b->mem)[k] = (uint8_t)(k * 7 + 1);
    base0 = ldt_base(h);
    W16GlobalLock(h);

    /* 1. Growing answers with the handle it was given. */
    if (W16GlobalReAlloc(h, 104, 0x0002 | GMEM_ZEROINIT) == h) score |= 1;

    b = global_of(h);
    if (b) {
        for (k = 0; k < 52; k++)
            if (((uint8_t *)b->mem)[k] != (uint8_t)(k * 7 + 1)) same = 0;
        /* 2. What was in it is still in it. */
        if (same) score |= 2;
        /* 3. And it says how large it is now. */
        if (W16GlobalSize(h) == 104) score |= 4;
        /* 4. The descriptor reaches the new end, so a far pointer
              past the old one does not fault. */
        if (ldt_limit(h) == 103) score |= 8;
        /* 5. It moved: the control that the move path ran at all. */
        if (ldt_base(h) != base0 && ldt_base(h) == seg_linear(b->mem))
            score |= 16;
        /* 6. The lock taken before is still exactly one. */
        if ((W16GlobalFlags(h) & 0xFF) == 1) score |= 32;
        /* 7. GMEM_ZEROINIT cleared what the growth added. */
        for (k = 52, same = 1; k < 104; k++)
            if (((uint8_t *)b->mem)[k]) same = 0;
        if (same) score |= 128;
    }

    /* 8. GMEM_MODIFY changes no size. */
    if (W16GlobalReAlloc(h, 8, GMEM_MODIFY) == h && W16GlobalSize(h) == 104)
        score |= 64;

    W16GlobalUnlock(h);
    W16GlobalFree(h);

    /*
     * A HUGE BLOCK, at the 82,331 bytes MS Test's interpreter asked for.
     * The second tile is __AHINCR (8) above the first and starts 64K into
     * the block, and each tile's limit reaches the block's end - which is
     * what a huge pointer's arithmetic relies on.
     */
    h = W16GlobalAlloc(0x0002, 82331ul);
    if (h) {
        uint32_t base = ldt_base(h);

        /* 9. Two tiles, the second where a huge pointer looks for it. */
        if (W16GlobalSize(h) == 82331ul && ldt_limit(h) == 82331u - 1
            && ldt_base((uint16_t)(h + 8)) == base + 65536u
            && ldt_limit((uint16_t)(h + 8)) == 82331u - 65536u - 1)
            score |= 256;
        /* 10. Grown to three tiles with the handle kept, the third tile
               at 128K into the moved block. */
        if (W16GlobalReAlloc(h, 150000ul, 0x0002) == h
            && ldt_base((uint16_t)(h + 16)) == ldt_base(h) + 131072u
            && ldt_limit((uint16_t)(h + 16)) == 150000u - 131072u - 1)
            score |= 512;
        W16GlobalFree(h);
    }

    /* 11. What a fixup to __AHINCR and __AHSHIFT writes is 8 and 3, the
          values themselves - not where they are kept. */
    if ((win16_thunk_by_ordinal("KERNEL", 114) & 0xFFFFu) == 8
        && (win16_thunk_by_name("KERNEL", "__AHSHIFT") & 0xFFFFu) == 3)
        score |= 1024;

    /* 12. A bitmap's bits go out to a huge block and come back whole:
          266 by 68 at four bytes a pixel is 72,352, past one tile - what
          Acrobat 2.0's installer does with its banner. */
    h = W16GlobalAlloc(0x0002, 266ul * 68 * 4);
    if (h) {
        WORD bm = W16CreateBitmap(266, 68, 1, 32, 0);
        uint8_t *p = (uint8_t *)w16_ptr((DWORD)h << 16);
        uint32_t n = 266ul * 68 * 4, last = n - 1;

        if (bm && p) {
            p[0] = 0x11; p[last] = 0x77;
            if (W16SetBitmapBits(bm, (LONG)n, (DWORD)h << 16) == (LONG)n) {
                p[0] = 0; p[last] = 0;
                if (W16GetBitmapBits(bm, (LONG)n, (DWORD)h << 16) == (LONG)n
                    && p[0] == 0x11 && p[last] == 0x77)
                    score |= 2048;
            }
        }
        if (bm) DeleteObject((HGDIOBJ)bm);
        W16GlobalFree(h);
    }

    kprintf("w16: global selftest %s, %d of 4095\n",
            score == 4095 ? "OK" : "WRONG", score);
}

/*
 * GlobalCompact asks how large a block could be made available by
 * shuffling. Nothing here shuffles, so the honest answer is how large a
 * block can still be allocated outright - and that is GLOBAL_HUGE, the
 * most one block may be, which the low arena has room for on any
 * machine this kernel will boot on.
 */
DWORD W16GlobalCompact(DWORD wanted)
{
    (void)wanted;
    return GLOBAL_HUGE;
}

/* The handle behind a selector, which here is the selector. */
/*
 * **A MODULE'S OWN SEGMENTS ARE GLOBAL MEMORY TOO**, which is what
 * Windows said they were and what this kernel did not: the loader gives
 * a segment a selector, not a global block. DDEML.DLL asks GlobalHandle
 * about its own data segment as the first thing DdeInitialize does,
 * and GlobalLocks the answer - so a valid selector that is not one of
 * our blocks answers as itself, handle and selector being one number
 * here, and the lock, unlock and size below take it on the same terms.
 * It is a DWORD, the selector in the high word, which a caller reading
 * only AX does not notice. 17.9.
 */
static int module_seg(WORD sel)
{
    return sel && !global_of(sel) && ldt_valid(sel);
}

DWORD W16GlobalHandle(WORD sel)
{
    if (global_of(sel) || module_seg(sel))
        return ((DWORD)sel << 16) | sel;
    return 0;
}

/*
 * The lock count in the low byte, and the flags a program checks in the
 * high one. GMEM_DISCARDED is never set: see 16.3, nothing is discarded.
 */
WORD W16GlobalFlags(WORD handle)
{
    struct global_block *b = global_of(handle);

    if (!b) return 0;
    return (WORD)(b->lock & 0xFF);
}


/* ------------------------------------------------------------------ */
/* The far-pointer string helpers, and the odds and ends              */
/* ------------------------------------------------------------------ */

/*
 * lstrlen and friends exist because C's own string functions took NEAR
 * pointers in the memory models most programs used, and a string in
 * another segment could not be passed to them. That is the whole of
 * their purpose, and it is why they are in KERNEL rather than in a
 * library: they are the only ones that could see every segment.
 */
int W16lstrlen(DWORD lpsz)
{
    const char *s = (const char *)w16_ptr(lpsz);
    int n = 0;

    if (!s) return 0;
    while (s[n]) n++;
    return n;
}

DWORD W16lstrcpy(DWORD lpdst, DWORD lpsrc)
{
    char *d = (char *)w16_ptr(lpdst);
    const char *s = (const char *)w16_ptr(lpsrc);
    int i = 0;

    if (!d || !s) return 0;
    while ((d[i] = s[i]) != 0) i++;
    return lpdst;
}

DWORD W16lstrcat(DWORD lpdst, DWORD lpsrc)
{
    char *d = (char *)w16_ptr(lpdst);
    const char *s = (const char *)w16_ptr(lpsrc);
    int i = 0, j = 0;

    if (!d || !s) return 0;
    while (d[i]) i++;
    while ((d[i + j] = s[j]) != 0) j++;
    return lpdst;
}

int W16lstrcmp(DWORD lpa, DWORD lpb)
{
    const char *a = (const char *)w16_ptr(lpa);
    const char *b = (const char *)w16_ptr(lpb);

    if (!a || !b) return 0;
    while (*a && *a == *b) { a++; b++; }
    return (int)((unsigned char)*a) - (int)((unsigned char)*b);
}

/*
 * The flags a program reads to find out what kind of Windows it is on.
 * WF_PMODE and WF_ENHANCED, because this is protected mode and is much
 * closer to Enhanced mode than to anything else - see "DOS programs" for
 * why that comparison is the right one. WF_CPU386 rather than a later
 * one: a program checking for a 486 is usually about to use an
 * instruction, and there is nothing to gain by claiming more.
 *
 * **AND WF_80x87, BECAUSE THERE IS ONE.** cpu.c turns the x87 on at boot
 * and every program here computes on it, yet the flag was defined and
 * never answered, so a program choosing between the coprocessor and the
 * emulator chose the emulator. OptLink's self-loader is one: told there
 * was no coprocessor it rewrote ACROGRAF.DLL's `fld1` into the emulator's
 * INT 3Dh, which faults here, and Acrobat Exchange stopped on its first
 * piece of arithmetic.
 */
#define WF_PMODE     0x0001
#define WF_CPU286    0x0002
#define WF_CPU386    0x0004
#define WF_STANDARD  0x0010
#define WF_ENHANCED  0x0020
#define WF_80x87     0x0400

DWORD W16GetWinFlags(void)
{
    return WF_PMODE | WF_CPU386 | WF_ENHANCED | WF_80x87;
}

/*
 * GetDOSEnvironment: a far pointer to the environment block, the same
 * one the PSP names at 2Ch - so a program that asks this way and one
 * that walks the PSP read the same strings. Office 4.2's SETUP.EXE asks
 * this way, for TEMP, before it chooses where to unpack itself.
 */
DWORD W16GetDOSEnvironment(void)
{
    if (!g_env_sel) {
        kprintf("w16: GetDOSEnvironment with no environment segment\n");
        return 0;
    }
    return (DWORD)g_env_sel << 16;
}

/*
 * Dos3Call is INT 21h reached through a normal call instead of an
 * interrupt, and it is the documented way for a Win16 program to ask for
 * DOS services. The registers it wants are the ones it was called with,
 * which is why this takes the frame: see the `regs` convention in
 * mkthunk.py, and dosint.c for what answers.
 */
void Win16Dos3Call(struct regs *r)
{
    dos_int21(r);
}


/* ------------------------------------------------------------------ */
/* Profiles, resources, and a data export                             */
/* ------------------------------------------------------------------ */

/*
 * **WIN.INI IS IN THE WINDOWS DIRECTORY, AND THERE IS NOW ONE ANSWER TO
 * WHERE THAT IS.** This said `C:\WINDOWS` and GetWindowsDirectory, added
 * three milestones later in 16.19, said `C:\WIN311` - two answers to one
 * question, in one file, four hundred lines apart.
 *
 * Nothing could see it until 16.21, because seeing it takes a program that
 * asks for the directory AND reads the profile: SYSEDIT does exactly
 * that, building `<windir>\WIN.INI` with lstrcat and opening it, so it
 * would have edited a file that GetProfileString never read.
 *
 * `WIN_DIR` is that one answer. The same reasoning as GetSystemMetrics
 * living in wm.c: the copy that is not used for drawing is the copy that
 * drifts.
 */
/*
 * **AND SINCE MILESTONE 22 IT IS CHOSEN WHEN THE VOLUMES ARE MOUNTED** -
 * `C:\MULLION`, or `C:\WIN311` on a volume made before then - so the
 * four paths are built from `vfs_system_dir` when they are asked for
 * rather than spelt out here. Still one answer: it is vfs.c's.
 */
#define WIN_DIR         (vfs_system_dir())

static char g_winini[24], g_sysini[24], g_sysdir[24];

static void win_path(char *out, const char *tail)
{
    const char *d = vfs_system_dir();
    int n = 0;

    while (*d && n < 12) out[n++] = *d++;
    while (*tail && n < 23) out[n++] = *tail++;
    out[n] = 0;
}

static void win_paths(void)
{
    win_path(g_winini, "\\WIN.INI");
    win_path(g_sysini, "\\SYSTEM.INI");
    win_path(g_sysdir, "\\SYSTEM");
}

#define WIN_SYSTEM_DIR  (win_paths(), g_sysdir)

/*
 * And the accessors, so that a second file wanting one of these does
 * not spell it out again. 16.29 is the first: MPLAYER.EXE finds out
 * which device plays a `.WAV` by reading `[MCI Extensions]` in WIN.INI,
 * so `mci.c` has to open the same file this does - and a copy of the
 * path in a second file is the drift this block was written about.
 */
const char *w16_win_ini(void)     { win_paths(); return g_winini; }
const char *w16_system_ini(void)  { win_paths(); return g_sysini; }
const char *w16_windows_dir(void) { return WIN_DIR; }
const char *w16_system_dir(void)  { return WIN_SYSTEM_DIR; }

int W16GetProfileString(DWORD lpsect, DWORD lpkey, DWORD lpdef,
                        DWORD lpbuf, int max)
{
    return profile_get(w16_win_ini(),
                       (const char *)w16_ptr(lpsect),
                       (const char *)w16_ptr(lpkey),
                       (const char *)w16_ptr(lpdef),
                       (char *)w16_ptr(lpbuf), max);
}

WORD W16GetProfileInt(DWORD lpsect, DWORD lpkey, int fallback)
{
    return (WORD)profile_get_int(w16_win_ini(),
                                 (const char *)w16_ptr(lpsect),
                                 (const char *)w16_ptr(lpkey), fallback);
}

BOOL W16WriteProfileString(DWORD lpsect, DWORD lpkey, DWORD lpval)
{
    return profile_write(w16_win_ini(),
                         (const char *)w16_ptr(lpsect),
                         (const char *)w16_ptr(lpkey),
                         (const char *)w16_ptr(lpval));
}

/*
 * **A PRIVATE PROFILE NAME WITH NO PATH IS IN THE WINDOWS DIRECTORY**,
 * which is the documented rule and is not the same as "the current
 * directory". Ours handed the name straight to the VFS, so a program
 * asking for `system.ini` was given `C:\SYSTEM.INI` - a file that is
 * not there, on a machine where the one it meant is.
 *
 * MPLAYER.EXE is what found it, in 16.29: it reads SYSTEM.INI to see
 * which MCI drivers are installed, could not, and put up its own
 * "There are no MCI device drivers installed on your system" - which is
 * the CONTROL.EXE shape again, an application's error message being
 * true of what it could see and wrong about why.
 *
 * A name that HAS a path is left alone, because that is the other half
 * of the rule and is how a program reads a file beside its own.
 */
static const char *private_path(DWORD lpfile, char *buf, int max)
{
    const char *name = (const char *)w16_ptr(lpfile);
    int i = 0, j = 0;

    if (!name || !*name) return w16_win_ini();

    /* A drive letter or any separator means the caller said where. */
    while (name[i]) {
        if (name[i] == '\\' || name[i] == '/' || name[i] == ':')
            return name;
        i++;
    }

    while (WIN_DIR[j] && j < max - 2) { buf[j] = WIN_DIR[j]; j++; }
    buf[j++] = '\\';
    for (i = 0; name[i] && j < max - 1; i++) buf[j++] = name[i];
    buf[j] = 0;
    return buf;
}

int W16GetPrivateProfileString(DWORD lpsect, DWORD lpkey, DWORD lpdef,
                               DWORD lpbuf, int max, DWORD lpfile)
{
    char path[160];

    return profile_get(private_path(lpfile, path, sizeof(path)),
                       (const char *)w16_ptr(lpsect),
                       (const char *)w16_ptr(lpkey),
                       (const char *)w16_ptr(lpdef),
                       (char *)w16_ptr(lpbuf), max);
}

WORD W16GetPrivateProfileInt(DWORD lpsect, DWORD lpkey, int fallback,
                             DWORD lpfile)
{
    char path[160];

    return (WORD)profile_get_int(private_path(lpfile, path, sizeof(path)),
                                 (const char *)w16_ptr(lpsect),
                                 (const char *)w16_ptr(lpkey), fallback);
}

BOOL W16WritePrivateProfileString(DWORD lpsect, DWORD lpkey, DWORD lpval,
                                  DWORD lpfile)
{
    char path[160];

    return profile_write(private_path(lpfile, path, sizeof(path)),
                         (const char *)w16_ptr(lpsect),
                         (const char *)w16_ptr(lpkey),
                         (const char *)w16_ptr(lpval));
}

/* ---- resources at the API level ------------------------------------- */

/*
 * FindResource, LoadResource and LockResource are three steps where 16.4
 * needed one, and the split is historical rather than useful: Windows
 * could DISCARD a loaded resource, so finding it and having it in memory
 * were different states. Nothing here discards, for the reason 16.3 gives.
 *
 * So the handle a program gets back from FindResource already names
 * memory that is present, LoadResource is the identity, and LockResource
 * is what turns it into a far pointer. **A resource lives in the module
 * image, which is already described by a selector**, so the pointer is
 * into the image rather than into a copy.
 */
WORD W16FindResource(WORD inst, DWORD nameref, DWORD typeref)
{
    uint16_t id = 0, tid = 0;
    const char *name = NULL, *typename = NULL;
    const uint8_t *r;
    uint32_t len;

    if ((nameref >> 16) == 0) id = (uint16_t)nameref;
    else name = (const char *)w16_ptr(nameref);

    /*
     * The type is an integer or a name, and BOTH are ordinary. CLOCK
     * asks for a resource of type "DATA", which is a custom type no
     * standard defines and every linker accepts - and refusing one is
     * what stopped it creating its window.
     */
    if ((typeref >> 16) == 0) tid = (uint16_t)typeref;
    else typename = (const char *)w16_ptr(typeref);

    r = ne_res_find_typed(inst, (int)tid, typename, id, name, &len);
    if (!r) {
        /* Said, because a program goes on with the nought it was given
           and fails somewhere else - SimCity 2000's map, December 2026. */
        static int told;

        if (told++ < 24) {
            kprintf("w16: FindResource found nothing in instance 0x%04x: ",
                    (unsigned)inst);
            if (name) kprintf("name \"%s\", ", name);
            else kprintf("name #%u, ", (unsigned)id);
            if (typename) kprintf("type \"%s\"\n", typename);
            else kprintf("type #%u\n", (unsigned)tid);
        }
        return 0;
    }

    /*
     * A global handle, so that GlobalLock finds it - see w16_global_wrap.
     * The memory is inside the module image and is borrowed rather than
     * owned, so freeing the handle releases the selector and leaves the
     * image alone.
     */
    return w16_global_wrap(r, len);
}

/*
 * Already in memory, always - nothing here discards, for the reason 16.3
 * records - so loading a found resource is the identity.
 */
WORD W16LoadResource(WORD inst, WORD res)
{
    (void)inst;
    return res;
}

/* The same function GlobalLock is, which is the point. */
DWORD W16LockResource(WORD res)
{
    /* An HICON or an HCURSOR is a block too - see icon_lock16. */
    DWORD icon = icon_lock16((HICON)res);

    if (icon) return icon;
    return W16GlobalLock(res);
}

BOOL W16FreeResource(WORD res)
{
    return W16GlobalFree(res) == 0 ? 0 : 1;
}

DWORD W16SizeofResource(WORD inst, WORD res)
{
    (void)inst;
    return W16GlobalSize(res);
}

/*
 * GetInstanceData copies from ANOTHER instance of the same program,
 * which is how a second copy inherited the first one's settings. There
 * is only ever one instance here - hPrevInstance is zero, see InitTask -
 * so there is nothing to copy from and zero is the true answer.
 *
 * **THE POINTER IS NEAR**, `BYTE NEAR *` in the SDK: an offset that means
 * the same place in both instances' data segments. The spec had it as a
 * far pointer until mkstubs.py's check compared every spec line with the
 * vendor's headers, so a caller's stack was cleaned two bytes too far.
 */
WORD W16GetInstanceData(WORD inst, WORD off, WORD count)
{
    (void)inst; (void)off; (void)count;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Loadable libraries, and what there is to load                       */
/* ------------------------------------------------------------------ */

/*
 * **WHAT THE SHIPPED DESKTOP ASKS LoadLibrary FOR WAS MEASURED, AND IT
 * CHANGES WHAT THIS CALL SHOULD BE.**
 *
 * Nine of the twenty-four import LoadLibrary, which put it level with
 * SetWindowsHook at the top of the missing list. The argument is a far
 * pointer to a name and at almost every call site it is pushed as
 * `push ds` then `push offset`, so the names can be read out of the
 * binaries' own data rather than guessed:
 *
 *     main.cpl        PRINTMAN WINSETUP
 *     commdlg.dll     PROGMAN PRINTMAN WINSETUP
 *     shell.dll       SCHDPLUS
 *     MMSYSTEM.DLL    MSREMIND MSMAIL
 *     WAVES.DLL       MSREMIND MSMAIL
 *     CARDS.DLL       MSHEARTS
 *     NDDEAPI.DLL NETAPI.DLL mapi.dll EfaxPump.dll
 *
 * **Every one of them is a Microsoft binary this project cannot ship**,
 * and three of them - COMMDLG, SHELL, MMSYSTEM - are modules this kernel
 * already IS. So a loader that read an NE DLL off the disk would have
 * nothing to read, while the thing the programs actually want is a
 * handle they can call GetProcAddress on.
 *
 * That is what this answers: **LoadLibrary succeeds for a module this
 * kernel provides and fails for a file that is not there.** It is the
 * same reasoning 16.17 recorded for the HDROP - the program cannot look
 * inside a module handle, so what a module handle IS here is a decision
 * rather than a measurement - and the same one GetProcAddress has been
 * following since 16.2, resolving names against our own tables.
 *
 * **Loading an NE DLL from a file is deliberately not here**, and that
 * is a decision with a reason rather than a gap with an excuse: there
 * is no file to load, there never will be one in this distribution, and
 * a loader written against nothing is a loader nobody can check. The
 * pieces it would need - a second module type, LibMain, one instance
 * shared between tasks, and imports resolved against a loaded module
 * rather than against the kernel - are real work for the day something
 * asks.
 *
 * A value below 32 is an error, which every caller of the era tested;
 * 2 is "file not found" and is the true answer.
 */
#define LIB_MAX      32
#define LIB_HANDLE0  0x0200     /* above 32, and never a selector: an LDT
                                   selector ends in 7 or F */

static struct {
    char name[16];
    int  refs;
    int  pinned;    /* GetModuleHandle named it; it is never given back */
} g_libs[LIB_MAX];

static int str_eq16(const char *a, const char *b)
{
    while (*a && *b && *a == *b) { a++; b++; }
    return *a == *b;
}

static int str_ieq16(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char x = *a, y = *b;

        if (x >= 'a' && x <= 'z') x = (char)(x - 32);
        if (y >= 'a' && y <= 'z') y = (char)(y - 32);
        if (x != y) return 0;
    }
    return *a == *b;
}

static void str_copy16(char *dst, const char *src, int max)
{
    int i = 0;

    for (; i < max - 1 && src[i]; i++) dst[i] = src[i];
    dst[i] = 0;
}

/* The module name inside whatever the caller passed: no directory, no
   extension, upper case. "c:\\windows\\system\\commdlg.dll" is COMMDLG. */
static void lib_basename(const char *in, char *out, int max)
{
    int start = 0, i, n = 0;

    for (i = 0; in[i]; i++)
        if (in[i] == '\\' || in[i] == '/' || in[i] == ':') start = i + 1;

    for (i = start; in[i] && in[i] != '.' && n < max - 1; i++) {
        char c = in[i];

        out[n++] = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
    }
    out[n] = 0;
}

static int lib_slot(const char *name)
{
    int i;

    for (i = 0; i < LIB_MAX; i++)
        if ((g_libs[i].refs || g_libs[i].pinned)
            && str_eq16(g_libs[i].name, name)) return i;
    return -1;
}

WORD W16LoadLibrary(DWORD lpname)
{
    const char *s = (const char *)w16_ptr(lpname);
    char name[16];
    char file[24];
    int i;

    if (!s) return 2;

    lib_basename(s, name, (int)sizeof(name));

    /*
     * **TWO SPELLINGS OF ONE ARGUMENT, AND THEY ANSWER DIFFERENT
     * QUESTIONS.** Whether this is a module built into the kernel is
     * asked of the name with no extension, because a module is `USER`
     * and never `USER.EXE`. Whether there is a FILE is asked of the
     * name as the caller spelled it, extension and all - and 17.6 is
     * where that stopped being the same question, `MAIN.CPL` being the
     * one name in 16.19's measurement that carries one.
     */
    {
        int start = 0, n = 0;

        for (i = 0; s[i]; i++)
            if (s[i] == '\\' || s[i] == '/' || s[i] == ':') start = i + 1;
        for (i = start; s[i] && n < (int)sizeof(file) - 1; i++) {
            char c = s[i];

            file[n++] = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
        }
        file[n] = 0;
    }

    if (!win16_module_exists(name)) {
        /*
         * **AND NOW THERE MAY BE A FILE TO READ**, which is the half of
         * 16.19's decision that 16.24 overturned. That milestone measured
         * every name the desktop passes here - main.cpl, commdlg.dll,
         * shell.dll, MMSYSTEM.DLL, CARDS.DLL - found all of them to be
         * Microsoft binaries this distribution cannot contain, and
         * concluded that a loader would have nothing to read.
         *
         * True of what it measured and false in general: a companion
         * library sits beside its application on somebody's own media,
         * and `nedll.c` exists because two of the twenty-four import
         * one STATICALLY. So a name that is not ours is now looked for
         * before it is refused, and the refusal is still the answer
         * when it genuinely is not there.
         */
        uint16_t h;
        int has_dir = 0;

        for (i = 0; s[i]; i++)
            if (s[i] == '\\' || s[i] == '/' || s[i] == ':') has_dir = 1;
        if (has_dir) {
            char full[VFS_MAX_PATH];
            const char *p = dos_resolve(s, full, (int)sizeof(full));

            h = p ? ne_dll_load_path(file, p) : ne_dll_load(file);
        } else {
            h = ne_dll_load(file);
        }

        if (h) {
            kprintf("w16: LoadLibrary(\"%s\") - loaded, instance 0x%04x\n",
                    s, (uint32_t)h);
            return h;
        }
        kprintf("w16: LoadLibrary(\"%s\") - there is no such file here, "
                "reported as not found\n", s);
        return 2;                       /* ERROR_FILE_NOT_FOUND */
    }

    i = lib_slot(name);
    if (i < 0) {
        for (i = 0; i < LIB_MAX; i++)
            if (!g_libs[i].refs && !g_libs[i].pinned) break;
        if (i == LIB_MAX) {
            kprintf("w16: no room to record another library\n");
            return 0;
        }
        str_copy16(g_libs[i].name, name, (int)sizeof(g_libs[i].name));
    }

    g_libs[i].refs++;
    kprintf("w16: LoadLibrary(\"%s\") - %s is built in, handle 0x%04x, "
            "%d reference(s)\n", s, name,
            (uint32_t)(LIB_HANDLE0 + i), g_libs[i].refs);
    return (WORD)(LIB_HANDLE0 + i);
}

void W16FreeLibrary(WORD lib)
{
    int i = (int)lib - LIB_HANDLE0;

    /*
     * A handle outside the built-in range is a real library's DGROUP
     * selector, which is what LoadLibrary answered with. Releasing the
     * reference does not unload it here - that happens when the task
     * ends, for the reason nedll.c gives.
     */
    if (i < 0 || i >= LIB_MAX) { ne_dll_free(lib); return; }
    if (!g_libs[i].refs) return;
    g_libs[i].refs--;
}

/*
 * GetModuleHandle names a module that is already there, which is two
 * different questions with one answer. The RUNNING program is a module,
 * and its handle is its DGROUP selector - an HINSTANCE, as InitTask
 * returns it and as w16_module_path is keyed by. A built-in module is
 * the library handle above.
 */
WORD W16GetModuleHandle(DWORD lpname)
{
    const char *s;

    /*
     * **AN INSTANCE IN THE LOW WORD, NOUGHT IN THE HIGH**, is the 3.x way
     * to ask which module an instance belongs to, and it is not a string.
     * A module handle is the instance itself here, so the answer is the
     * same number for anything this kernel loaded. Acrobat Exchange asks
     * it of its own instance and was told nought.
     */
    if ((lpname >> 16) == 0) {
        WORD inst = (WORD)lpname;

        return (inst && ldt_valid(inst)) ? inst : 0;
    }
    s = (const char *)w16_ptr(lpname);
    if (!s) return 0;
    return w16_module_handle(s);
}

/* The same question asked by the kernel, with the name in hand - which is
   what a self-loading module's database needs for its references. */
WORD w16_module_handle(const char *s)
{
    char name[16];
    struct win16_ctx c;
    int i;

    lib_basename(s, name, (int)sizeof(name));

    if (win16_context(&c)) {
        char self[16];

        lib_basename(w16_module_path(c.ds), self, (int)sizeof(self));
        if (self[0] && str_eq16(self, name)) return c.ds;
    }

    i = lib_slot(name);
    if (i >= 0) return (WORD)(LIB_HANDLE0 + i);

    /*
     * **ANOTHER RUNNING PROGRAM, OR A LIBRARY READ OFF A DISK, IS A MODULE
     * THAT IS THERE TOO**, and this answered neither. Excel 5's tutorial
     * player asks GetModuleHandle("EXCEL") to find the Excel that started
     * it, and with no answer it gave up through Throw before drawing
     * anything - with Excel already hidden behind it, waiting.
     */
    for (i = 1; i <= TASK_MAX; i++) {
        const char *m = task_module(i);

        if (m && m[0] && task_instance(i) && str_ieq16(m, name))
            return task_instance(i);
    }
    {
        uint16_t h = ne_dll_hinst(name);

        if (h) return h;
    }

    /*
     * **KNOWN BUT NOT LOADED IS STILL A MODULE THAT IS THERE, AND ITS
     * HANDLE HAS TO NAME IT.** This answered one handle for every such
     * module, so GetProcAddress on it searched KERNEL first - and Office
     * 4.2's setup, asking GetModuleHandle("GDI") for ordinal 310 to reach
     * CreateScalableFontResource the way a program that also ran on 3.0
     * had to, was handed KERNEL.310, LocalHandleDelta, and called it with
     * a font's arguments. A slot is pinned rather than referenced, so
     * GetModuleUsage still says nobody loaded it.
     */
    if (win16_module_exists(name)) {
        for (i = 0; i < LIB_MAX; i++)
            if (!g_libs[i].refs && !g_libs[i].pinned) break;
        if (i == LIB_MAX) return (WORD)(LIB_HANDLE0 + LIB_MAX);
        str_copy16(g_libs[i].name, name, (int)sizeof(g_libs[i].name));
        g_libs[i].pinned = 1;
        return (WORD)(LIB_HANDLE0 + i);
    }

    return 0;
}

/* The name behind a handle LoadLibrary or GetModuleHandle gave out, or
   NULL - which is what GetProcAddress needs to search one module. */
static const char *lib_name_of(WORD h)
{
    int i = (int)h - LIB_HANDLE0;

    if (i < 0 || i >= LIB_MAX || (!g_libs[i].refs && !g_libs[i].pinned))
        return NULL;
    return g_libs[i].name;
}

/*
 * GetProcAddress finds an exported function in a module by name or
 * ordinal. For a module this kernel provides, that is exactly the thunk
 * lookup a relocation uses - so a program resolving a call at run time
 * gets the same address a fixup would have written.
 */
DWORD W16GetProcAddress(WORD module, DWORD nameref)
{
    char name[256];         /* a counted string of up to 255 */
    const char *s;
    int i;

    /*
     * **THE HANDLE NAMES A MODULE NOW**, which it could not before
     * LoadLibrary existed: a program that loaded COMMDLG and asks it for
     * a name gets COMMDLG's answer rather than whatever KERNEL, USER or
     * GDI happen to have. Anything else - a DGROUP selector, or the NULL
     * a program passes for "the system" - falls back to the three, which
     * is what every caller before this milestone meant.
     */
    const char *only = lib_name_of(module);

    /*
     * **AN ORDINAL IS THE OTHER HALF OF THE SAME LOOKUP**, and this
     * refused it with a note saying it needed a module table - which was
     * true of nothing: `win16_thunk_by_ordinal` is what every relocation
     * has resolved through since milestone 6, and a `MAKELP(0, n)` is
     * exactly the same question spelled with the number instead of the
     * name. A far pointer whose high word is zero cannot be a string, so
     * that is what says which of the two a caller passed.
     *
     * WRITE.EXE is the first program here to ask: it wants an ordinal out
     * of the module handle GetModuleHandle gave it, and a refusal left it
     * taking the branch for a feature that IS present.
     */
    if ((nameref >> 16) == 0) {
        int ord = (int)(nameref & 0xFFFF);
        DWORD got;

        if (only) {
            got = win16_thunk_by_ordinal(only, ord);
            kprintf("w16: GetProcAddress(%s, #%d) %s\n", only, ord,
                    got ? "found" : "- not here, the caller will do "
                                    "without");
            return got;
        }

        /* A library read off a disk answers its own ordinals, as it
           answers its own names below. */
        got = ne_dll_proc_ord(module, ord);
        if (got) return got;

        got = win16_thunk_by_ordinal("KERNEL", ord);
        if (!got) got = win16_thunk_by_ordinal("USER", ord);
        if (!got) got = win16_thunk_by_ordinal("GDI", ord);
        kprintf("w16: GetProcAddress(#%d) %s\n", ord,
                got ? "found" : "- not here, the caller will do without");
        return got;
    }

    s = (const char *)w16_ptr(nameref);
    if (!s) return 0;

    for (i = 0; i < (int)sizeof(name) - 1 && s[i]; i++) {
        char c = s[i];
        name[i] = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
    }
    name[i] = 0;

    {
        DWORD got;

        /*
         * **A LIBRARY LOADED FROM A FILE ANSWERS FOR ITS OWN EXPORTS**,
         * which this had no route to until 17.6: `lib_name_of` names a
         * module built INTO the kernel, so a handle from `ne_dll_load`
         * was not one and fell through to KERNEL, USER and GDI - where
         * `CPlApplet` is of course not. Tried before them because the
         * handle is specific and they are a fallback.
         */
        got = ne_dll_proc(module, name);
        if (got) {
            kprintf("w16: GetProcAddress(0x%04x, \"%s\") - a loaded "
                    "library's own export\n", (uint32_t)module, name);
            return got;
        }

        if (only) {
            got = win16_thunk_by_name(only, name);
            kprintf("w16: GetProcAddress(%s, \"%s\") %s\n", only, name,
                    got ? "found" : "- not here, the caller will do "
                                    "without");
            return got;
        }

        got = win16_thunk_by_name("KERNEL", name);
        if (!got) got = win16_thunk_by_name("USER", name);
        if (!got) got = win16_thunk_by_name("GDI", name);

        /*
         * Say what was asked for either way. A program using
         * GetProcAddress is asking whether a feature is THERE, and takes
         * a different path when it is not - so an unanswered name is a
         * branch nobody can see from the outside, in the sysname.c idiom.
         */
        kprintf("w16: GetProcAddress(0x%04x, \"%s\") %s\n",
                (uint32_t)module, name,
                got ? "found" : "- not here, the caller will do without");
        return got;
    }
}

/*
 * **NO BYTE IS A LEAD BYTE HERE, AND THAT IS A FACT ABOUT THE FONT.**
 *
 * A double-byte character set writes some characters as two bytes, and
 * the first of the pair is a "lead byte" that says so. A program asks
 * this before it steps backwards through a string, because on a
 * Japanese or Chinese system the previous byte may be half of something.
 *
 * The system font covers 0x20 to 0x7E and nothing else - see "Fidelity:
 * still unverified", where the missing Latin-1 coverage is already
 * recorded - so there is no character here that is two bytes, and FALSE
 * is the true answer rather than a simplification. It is also the answer
 * every Western installation of 3.11 gave.
 */
BOOL W16IsDBCSLeadByte(WORD b)
{
    (void)b;
    return 0;
}


/* ---- a callback's data segment, milestone 16.8 --------------------- */

/*
 * **MakeProcInstance MAKES A THUNK, AS IN 1993.** Ten bytes of 16-bit
 * code - load DS from the instance and jump to the procedure - because a
 * program's exported function begins `push ds / pop ax / nop` and takes
 * its data segment from whoever calls it.
 *
 * This was a pass-through from 16.8 to November 2026, on the grounds
 * that the SYSTEM supplies DS: `win16_call_on` enters a callback with
 * the data selector of the current 16-bit context, which is the
 * program's own. True of every callback the kernel makes, and false of
 * one a 16-bit LIBRARY makes. Excel 5's tutorial player hands its
 * procedures to CBTLIB4.DLL, which calls them directly with its own DS
 * loaded - so the player read the library's data as its own, found a
 * window handle of 0x7369, which is the text "is", and walked a chain of
 * windows that did not exist.
 *
 * A library's procedure is answered with itself, as 3.1 did: the loader
 * has already written `mov ax, DGROUP` over its placeholder, which is
 * how one is told from the other here. And the same procedure for the
 * same instance gets the same thunk, counted, because programs call this
 * once per dialog and pair it with FreeProcInstance.
 */
#define PI_PAGE  4096
#define PI_SIZE  10
#define PI_PER   (PI_PAGE / PI_SIZE)
#define PI_PAGES 16

static struct {
    uint8_t *mem;
    uint16_t sel;
} g_pi_page[PI_PAGES];

static struct {
    DWORD    proc;
    WORD     inst;
    uint16_t refs;
} g_pi[PI_PAGES * PI_PER];

static DWORD pi_addr(int i)
{
    return ((DWORD)g_pi_page[i / PI_PER].sel << 16)
         | (DWORD)((i % PI_PER) * PI_SIZE);
}

DWORD W16MakeProcInstance(DWORD proc, WORD inst)
{
    const uint8_t *p = (const uint8_t *)w16_ptr(proc);
    int i, free = -1;
    uint8_t *t;

    if (!proc || !inst || !p) return proc;

    /* Only a procedure that still takes DS from its caller needs one. */
    if (!((p[0] == 0x1E && p[1] == 0x58) || (p[0] == 0x8C && p[1] == 0xD8)))
        return proc;

    for (i = 0; i < PI_PAGES * PI_PER; i++) {
        if (!g_pi_page[i / PI_PER].mem) { if (free < 0) free = i; break; }
        if (g_pi[i].refs && g_pi[i].proc == proc && g_pi[i].inst == inst) {
            g_pi[i].refs++;
            return pi_addr(i);
        }
        if (!g_pi[i].refs && free < 0) free = i;
    }
    if (free < 0) {
        kprintf("w16: MakeProcInstance has no room for another thunk, "
                "%d made\n", PI_PAGES * PI_PER);
        return proc;
    }

    i = free;
    if (!g_pi_page[i / PI_PER].mem) {
        uint8_t *mem = (uint8_t *)kalloc_low(PI_PAGE);
        uint16_t sel;

        if (!mem) return proc;
        sel = ldt_alloc(seg_linear(mem), PI_PAGE, 1);
        if (!sel) return proc;
        g_pi_page[i / PI_PER].mem = mem;
        g_pi_page[i / PI_PER].sel = sel;
    }

    t = g_pi_page[i / PI_PER].mem + (i % PI_PER) * PI_SIZE;
    t[0] = 0xB8; t[1] = (uint8_t)inst; t[2] = (uint8_t)(inst >> 8); /* mov ax, inst */
    t[3] = 0x8E; t[4] = 0xD8;                                       /* mov ds, ax   */
    t[5] = 0xEA;                                                    /* jmp far proc */
    t[6] = (uint8_t)proc;         t[7] = (uint8_t)(proc >> 8);
    t[8] = (uint8_t)(proc >> 16); t[9] = (uint8_t)(proc >> 24);

    g_pi[i].proc = proc;
    g_pi[i].inst = inst;
    g_pi[i].refs = 1;
    return pi_addr(i);
}

void W16FreeProcInstance(DWORD proc)
{
    int i;

    for (i = 0; i < PI_PAGES * PI_PER; i++) {
        if (!g_pi_page[i / PI_PER].mem) return;
        if (g_pi[i].refs && pi_addr(i) == proc) { g_pi[i].refs--; return; }
    }
    /* A procedure that was answered with itself was not allocated, so
       there is nothing to free; refusing would break every program that
       pairs the two calls correctly. */
}

/* A finished task's thunks, released - a program that never called
   FreeProcInstance would otherwise leave them for the life of the
   machine, which is the countdown this file keeps meeting. */
int w16_proc_task_ended(WORD inst)
{
    int i, n = 0;

    if (!inst) return 0;
    for (i = 0; i < PI_PAGES * PI_PER; i++) {
        if (!g_pi_page[i / PI_PER].mem) break;
        if (g_pi[i].refs && g_pi[i].inst == inst) { g_pi[i].refs = 0; n++; }
    }
    return n;
}


/* ---- what a program says when it gives up, milestone 16.10 --------- */

/*
 * **THESE THREE ARE A PROGRAM TALKING TO A DEBUGGER**, which is exactly
 * what the serial line is here - decision 7 has said since milestone 1
 * that it is the primary debugging channel, so a program's own
 * diagnostics belong on it rather than being dropped.
 *
 * That makes OutputDebugString one of the few entry points where the
 * faithful implementation and the useful one are the same thing.
 */
void W16OutputDebugString(DWORD lpsz)
{
    const char *s = (const char *)w16_ptr(lpsz);

    if (s) kprintf("dbg: %s", s);
}

/*
 * **THESE TWO END THE TASK, WHICH IS WHY THEY TAKE THE FRAME.**
 *
 * There is no returning from either: a program that has called
 * FatalExit has said it cannot continue, and handing control back to it
 * is the one thing that cannot be right. Ending a Win16 task means
 * pointing CS:IP at the far-return stub the loader already uses, so the
 * ordinary unwind runs - which is what DOS Exit does, in dosint.c, and
 * the reason both of these use the `regs` convention that 16.2 added for
 * InitTask.
 */
static void end_task(struct regs *r, WORD code)
{
    DWORD ret = win16_return_thunk();

    r->rax = code;
    r->rdx = 0;
    r->cs  = (ret >> 16) & 0xFFFF;
    r->rip = ret & 0xFFFF;
}

/*
 * FatalAppExit is a program saying it cannot continue. Windows put up a
 * message box and then ended the task; that is what this does, and the
 * task ending is the part that matters - a program that says it is
 * finished must not be left running.
 *
 * PASCAL order, read out of the frame by hand because a `regs` handler
 * gets no arguments: wAction first, then the far pointer, so the
 * pointer is nearest the top of the stack. See decision 5.
 */
void Win16FatalAppExit(struct regs *r)
{
    struct win16_ctx c;
    const char *msg = 0;

    if (win16_context(&c)) {
        DWORD a = ldt_flat(c.ss, (uint16_t)(c.sp + 4));

        if (a) {
            const uint8_t *p = (const uint8_t *)seg_pointer(a);

            if (p) {
                DWORD fp = (DWORD)p[0] | ((DWORD)p[1] << 8)
                         | ((DWORD)p[2] << 16) | ((DWORD)p[3] << 24);

                msg = (const char *)w16_ptr(fp);
            }
        }
    }

    kprintf("w16: FatalAppExit: %s\n", msg ? msg : "");
    MessageBox(0, msg ? msg : "The application called FatalAppExit.",
               "Application Error", MB_OK);
    end_task(r, 0xFF);
}

/*
 * FatalExit is the harsher one: it was meant to drop into the debugger
 * with the stack intact, and on a machine with no debugger it took the
 * SYSTEM down rather than the program. Ending the task is the honest
 * translation here - this kernel catches a Win16 fault and keeps the
 * shell alive, and doing LESS for an explicit FatalExit than for an
 * accidental fault would be the wrong way round.
 */
void Win16FatalExit(struct regs *r)
{
    kprintf("w16: FatalExit, ending the task\n");
    end_task(r, 0xFF);
}


/*
 * The case-insensitive comparison, beside the one that is not.
 *
 * **ASCII ONLY, AND THAT IS A STATEMENT RATHER THAN A SHORTCUT.** The
 * real one folded case according to the ANSI code page, and which
 * letters have a case is exactly what a code page decides - so a kernel
 * with one font covering printable ASCII has nothing to fold anything
 * else with. The same reasoning as AnsiUpper in 16.10, and the same
 * answer: a byte outside A-Z and a-z compares as itself.
 */
int W16lstrcmpi(DWORD lpa, DWORD lpb)
{
    const char *a = (const char *)w16_ptr(lpa);
    const char *b = (const char *)w16_ptr(lpb);

    if (!a || !b) return 0;

    for (;;) {
        int ca = (unsigned char)*a++, cb = (unsigned char)*b++;

        if (ca >= 'a' && ca <= 'z') ca -= 'a' - 'A';
        if (cb >= 'a' && cb <= 'z') cb -= 'a' - 'A';
        if (ca != cb) return ca - cb;
        if (!ca) return 0;
    }
}

/* ---- where the system is, milestone 16.19 -------------------------- */

/*
 * **THE WINDOWS DIRECTORY IS C:\MULLION AND THE SYSTEM DIRECTORY IS
 * UNDER IT**, which is a decision this milestone had to make rather
 * than a fact it could read: nothing has ever installed this system, so
 * there is no directory it lives in.
 *
 * What makes the decision safe is what a program uses the answer FOR:
 * building a path to a file of its own next to WIN.INI, and printing it
 * in a dialog. `mkdisk.sh` puts a MULLION directory on the volumes this
 * project builds, so the answer names somewhere that exists rather than
 * somewhere invented - and profile.c's INI files belong there the day
 * writing a profile stops being deferred.
 *
 * The return value is the LENGTH, not a success flag, and a caller that
 * passes a buffer too small is told how much it needed. Getting that
 * backwards gives a program a path it thinks is one character long.
 */
static WORD copy_dir(const char *dir, DWORD lpbuf, WORD max)
{
    char *out = (char *)w16_ptr(lpbuf);
    int n = 0;

    while (dir[n]) n++;

    if (!out || max == 0) return (WORD)n;
    if (n + 1 > (int)max) return (WORD)n;    /* it did not fit */

    for (n = 0; dir[n]; n++) out[n] = dir[n];
    out[n] = 0;
    return (WORD)n;
}

WORD W16GetWindowsDirectory(DWORD lpbuf, WORD max)
{
    return copy_dir(WIN_DIR, lpbuf, max);
}

WORD W16GetSystemDirectory(DWORD lpbuf, WORD max)
{
    return copy_dir(WIN_SYSTEM_DIR, lpbuf, max);
}

/*
 * **GetTempFileName, AND WHAT uUnique MEANS IS THE WHOLE CALL.** Zero
 * asks for a number nobody is using AND CREATES THE FILE, which is what
 * makes the name safe to hand to another program; anything else says
 * "build me the name for this number" and creates nothing. A version
 * that never created the file would hand two callers the same name and
 * be right every time it was tested with one.
 *
 * Seven of the twenty-four import it, which is the most of any single
 * entry point this kernel did not answer - and every one of them uses it
 * the same way: a scratch file beside the one being edited, so that a
 * save is a write and a rename rather than a truncate and a hope.
 *
 * **THE DIRECTORY IS THE ROOT OF THE DRIVE**, which is what DOS did when
 * there was no TEMP in the environment, and there is no environment here
 * that anybody has set. A caller passing a drive letter gets that root;
 * passing zero gets the current one.
 */
static WORD tmp_hex(char *out, WORD v)
{
    static const char hex[] = "0123456789ABCDEF";
    int i;

    for (i = 0; i < 4; i++) out[i] = hex[(v >> ((3 - i) * 4)) & 0xF];
    return v;
}

int W16GetTempFileName(WORD drive, DWORD lpprefix, WORD unique, DWORD lpbuf)
{
    const char *prefix = (const char *)w16_ptr(lpprefix);
    char *out = (char *)w16_ptr(lpbuf);
    char letter = (char)(drive & 0x7F);
    char path[VFS_MAX_PATH];
    int at = 0, i;
    WORD n;

    if (!out) return 0;
    if (letter >= 'a' && letter <= 'z') letter = (char)(letter - 32);
    if (letter < 'A' || letter > 'Z') letter = 'C';

    /*
     * **A SCRATCH FILE IS THE SYSTEM'S, NOT THE PERSON'S**, so it never
     * goes on a volume that is not ours: the October 2026 laptop's own
     * system partition was where two of them landed. It goes beside the
     * Windows directory instead, which is only ever on one of ours - and
     * when there is none the name is still answered and nothing is made.
     */
    {
        struct vfs_mount *tm = vfs_by_letter(letter);
        struct vfs_mount *sm = vfs_by_letter(vfs_system_dir()[0]);

        if (tm && tm->foreign) {
            if (sm && !sm->foreign && !sm->read_only) letter = sm->letter;
            else unique = unique ? unique : 1;
        }
    }

    /*
     * The unique number when the caller did not choose one. The clock is
     * what everything else here uses for "something different each time"
     * and it is enough: the loop below is what actually guarantees the
     * name is free, and it would be needed whatever the first guess was.
     */
    n = unique ? unique : (WORD)(timer_ticks() & 0xFFFF);

    for (i = 0; i < 4096; i++) {
        struct vfs_dirent e;
        int k;

        at = 0;
        path[at++] = letter;
        path[at++] = ':';
        path[at++] = '\\';
        for (k = 0; prefix && prefix[k] && k < 3; k++) path[at++] = prefix[k];
        tmp_hex(path + at, n);
        at += 4;
        path[at++] = '.';
        path[at++] = 'T'; path[at++] = 'M'; path[at++] = 'P';
        path[at] = 0;

        if (unique) break;                  /* the caller chose; do not create */
        if (vfs_stat(path, &e) != 0) break; /* nothing is using this one */
        n++;
    }

    for (i = 0; i <= at; i++) out[i] = path[i];

    if (!unique) {
        struct vfs_file *f = NULL;

        if (vfs_create(path, &f) == 0 && f) vfs_close(f);
        else kprintf("krn: GetTempFileName could not create %s\n", path);
    }

    kprintf("krn: GetTempFileName -> %s\n", path);
    return (int)n;
}

/*
 * **SetErrorMode IS A PROMISE NOT TO PUT UP A DIALOG**, and this kernel
 * has never put one up: a failed disk read is a refusal with a line in
 * the log, and there is no "Cannot read from drive A" box to suppress.
 * So the flags are remembered and answered rather than acted on, which
 * is what makes the previous value - the thing a caller restores - the
 * true one.
 */
static WORD g_errmode;

WORD W16SetErrorMode(WORD mode)
{
    WORD prev = g_errmode;

    g_errmode = mode;
    return prev;
}

/*
 * **WinExec HAS WORKED SINCE 16.7 AND NO PROGRAM COULD REACH IT**, which
 * is 16.13's finding arriving again one entry point wide: the function is
 * native, it is what Program Manager starts everything with, and it was
 * in no spec file - so four of the twenty-four import it and were told
 * it was missing.
 *
 * The command line is the whole string, not a filename: `WinExec` splits
 * at the first space itself, which is what 16.20 had to teach it before
 * NOTEPAD could be given a file to open.
 */
WORD W16WinExec(DWORD lpcmd, WORD show)
{
    const char *cmd = (const char *)w16_ptr(lpcmd);

    if (!cmd) {
        kprintf("krn: WinExec with an unreachable command line\n");
        return 0;
    }
    return (WORD)WinExec(cmd, (int)show);
}

/* ------------------------------------------------------------------ */
/* WHAT A LIBRARY ASKS FOR, milestone 16.24                           */
/* ------------------------------------------------------------------ */

/*
 * **LocalInit IS HOW A LIBRARY GETS A HEAP**, and the difference from an
 * application is the whole reason it exists as a call at all.
 *
 * The loader sets an application's heap up, because the NE header says
 * how much it wants and where DGROUP's static data ends - that is
 * `w16_heap_register`, called from `ne_load` since 16.2. A library's
 * heap is not necessarily its own DGROUP: LocalInit takes a SEGMENT and
 * a range of offsets inside it, so a DLL may put a heap in a segment it
 * allocated rather than in the one it was loaded with.
 *
 * A zero segment means "the one DS names", which is what a library
 * initialising its own DGROUP passes and is what RECORDER.DLL does.
 */
BOOL W16LocalInit(WORD seg, WORD start, WORD end)
{
    struct win16_ctx c;
    uint16_t sel = seg;

    if (!sel) {
        if (!win16_context(&c)) return 0;
        sel = c.ds;
    }
    if (!sel || end <= start) {
        kprintf("w16: LocalInit(0x%04x, 0x%04x, 0x%04x) is not a range\n",
                (uint32_t)seg, (uint32_t)start, (uint32_t)end);
        return 0;
    }

    /*
     * Already known is SUCCESS rather than a refusal. The loader
     * registers an application's heap before its code runs, and a C
     * runtime that then calls LocalInit for the same segment is asking
     * for something that is already true - which is what Windows
     * answered too.
     */
    /*
     * **A HEAP IN A GLOBAL BLOCK GROWS WITH THE BLOCK**, which is what
     * Windows did: LocalAlloc out of room in a moveable segment
     * reallocated the segment. DDEML.DLL makes its instance heap this way
     * - a 4K block and LocalInit over all of it - and the first DDE
     * conversation COMMCTRL's toolbar set up needed more than 4K, so it
     * was refused and the toolbar destroyed itself. 17.9.
     *
     * The growth is taken NOW rather than when it is needed, because the
     * block moves when it grows and the heap code holds a flat pointer
     * into it across a whole allocation; the selector is the handle and
     * survives the move, so a far pointer the program already has does
     * too. GlobalSize goes on answering what was asked for until the heap
     * actually reaches past it.
     */
    {
        uint32_t want = (uint32_t)end + 1;
        uint32_t asked = W16GlobalSize(sel);
        uint16_t top = end;

        if (asked && want >= asked && asked < GLOBAL_LIMIT
            && W16GlobalReAlloc(sel, GLOBAL_LIMIT, 0)) {
            global_set_size(sel, asked);
            top = 0xFFF0;
        }
        if (w16_heap_register(sel, start, (uint16_t)(end - start), top) < 0)
            return 0;
    }

    kprintf("w16: LocalInit heap in 0x%04x, 0x%04x to 0x%04x\n",
            (uint32_t)sel, (uint32_t)start, (uint32_t)end);
    return 1;
}

/*
 * **GlobalWire IS GlobalLock ON A SYSTEM WHERE NOTHING MOVES**, which is
 * a true answer rather than a stub and is the same reasoning 16.3
 * recorded for LockSegment.
 *
 * What it meant in 1993 was "lock this block AND move it as low in
 * memory as you can", because a block wired high fragmented the arena
 * that everything else had to fit in. Here a global block is a segment
 * with a selector, there is no arena to fragment, and "The hardware
 * this has to run on" puts the floor at four gigabytes - so the only
 * part of the promise that has any content is the lock, and that is
 * kept exactly.
 */
DWORD W16GlobalWire(WORD handle)
{
    return W16GlobalLock(handle);
}

BOOL W16GlobalUnWire(WORD handle)
{
    return W16GlobalUnlock(handle);
}

/*
 * **A TASK IS NOT AN INSTANCE**, which is the distinction this call
 * exists to expose and the reason it cannot simply answer the DGROUP
 * selector. An HINSTANCE names a module's automatic data segment, so
 * two copies of one program running at once have two of them; an HTASK
 * names the scheduled thing itself, and is what a program compares
 * against `GetWindowTask` to ask "is that window one of mine".
 *
 * One task runs at a time here, so there is one to name - and the
 * honest thing is that it is still a DIFFERENT number from the
 * instance, because a program that found them equal would be reading a
 * coincidence of this implementation as a property of the API.
 */
#define TASK_HANDLE0 0x2000   /* above every library handle, for 8192 descriptors */

/*
 * GetCurrentPDB is the PSP selector - what InitTask handed back in ES,
 * which every task here shares. COMPOBJ asks for it, as the DOS-era
 * name for the process.
 */
WORD W16GetCurrentPDB(void)
{
    return g_kdata_sel;
}

WORD W16GetCurrentTask(void)
{
    struct win16_ctx c;
    WORD inst = task_instance(task_cur());

    /*
     * **THE RUNNING TASK, NOT THE CALLER'S DATA SEGMENT.** Asked from
     * inside a library the caller's DS is the LIBRARY's - COMPOBJ and
     * OLE2 keep a table of initialised tasks keyed by this handle - so
     * once two programs ran, Word and Excel were one task to OLE and
     * Excel was told it could not use OLE at all.
     */
    if (inst) return w16_task_of(inst);

    if (!win16_context(&c) || !c.ds) return 0;

    /*
     * Derived from the instance rather than counted, so that it is
     * stable for as long as the task is and cannot be a slot somebody
     * has to give back - which is the countdown this file has met three
     * times already.
     */
    return w16_task_of(c.ds);
}

/* The task an instance belongs to, by the same derivation - which is
   what GetWindowTask answers from a window's instance. */
WORD w16_task_of(WORD instance)
{
    return (WORD)(TASK_HANDLE0 + (instance >> 3));
}

/* And back: the instance a task handle was derived from, or 0. */
WORD w16_instance_of_task(WORD task)
{
    if (task < TASK_HANDLE0 || task >= TASK_HANDLE0 + 0x2000) return 0;
    return (WORD)(((task - TASK_HANDLE0) << 3) | 7);
}

/*
 * **Yield GIVES ANOTHER TASK A TURN**, which it could not until several
 * could run: DDEML calls it while it waits for a conversation, and the
 * other end of one is now a program that is actually running. See
 * task.h.
 */
void W16Yield(void)
{
    ctx_yield();
}

/*
 * **_DebugOutput IS cdecl**, a level and then a wsprintf format and its
 * arguments, so the caller cleans the stack and only the first two are
 * read. What it wrote went to the debug terminal of a debugging build of
 * Windows; here the FORMAT goes to the log, unexpanded, because a second
 * formatter would be a second copy of wsprintf's.
 */
void Win16DebugOutput(struct regs *r)
{
    struct win16_ctx c;
    const uint8_t *stack;
    const char *fmt;
    char out[128];
    int i;

    r->rax = 0;
    if (!win16_context(&c)) return;
    stack = (const uint8_t *)seg_pointer(ldt_flat(c.ss, (uint16_t)(c.sp + 4)));
    if (!stack) return;
    fmt = (const char *)w16_ptr((DWORD)(stack[2] | (stack[3] << 8)
          | ((uint32_t)stack[4] << 16) | ((uint32_t)stack[5] << 24)));
    if (!fmt) return;
    for (i = 0; i < (int)sizeof out - 1 && fmt[i] && fmt[i] != '\r'
         && fmt[i] != '\n'; i++) out[i] = fmt[i];
    out[i] = 0;
    kprintf("w16: debug output, level %u: %s\n",
            (uint32_t)(stack[0] | (stack[1] << 8)), out);
}

/* ------------------------------------------------------------------ */
/* Milestone 16.25: the KERNEL tail WINHELP was waiting on             */
/* ------------------------------------------------------------------ */

/*
 * **LocalHandle IS lh_resolve RUN BACKWARDS**, which is a walk rather
 * than arithmetic: a fixed block's handle IS the pointer, and a moveable
 * block's is the entry that names it, and the only way from the second
 * to the first is to look for the entry that holds this offset.
 *
 * It was the identity until 16.38, on 16.2's reasoning that no handle was
 * ever indirect. A walk over a heap of a few hundred blocks is nothing,
 * and WINHELP.EXE is the one binary in the distribution that imports
 * this, so there is no hot path to protect.
 *
 * A pointer that no entry names is its own handle, which is the fixed
 * case and the common one.
 */
WORD W16LocalHandle(WORD ptr)
{
    uint8_t *mem;
    struct local_heap *h = current_heap(&mem);
    uint16_t o;

    if (!h || !ptr) return ptr;

    for (o = h->base; o < h->limit; ) {
        uint16_t size = rd16(mem + o);
        uint16_t next = (uint16_t)(o + LH_HDR + size);

        if (size == 0 || next > h->limit) break;
        if (rd16(mem + o + 2) == LH_ENTRY && rd16(mem + o + LH_HDR) == ptr)
            return (WORD)(o + LH_HDR);
        o = next;
    }

    return ptr;
}

/*
 * **NOTHING SHRINKS AND NOTHING COMPACTS, AND BOTH ANSWER TRUTHFULLY.**
 *
 * LocalShrink gave back the part of a heap nobody was using; here the
 * heap only ever grows into a segment that is already the program's, so
 * there is nothing to give to anybody. The answer is the size the heap
 * is now, which is what the documentation says and what a program
 * compares against what it asked for.
 *
 * LocalCompact answers with the largest run a compaction WOULD make
 * available, and since nothing moves that is the largest free block
 * there already is. A program that allocates until compaction rescues
 * it fails here where it would have survived on a 640K machine - which
 * is the same honest cost 16.5 recorded for GlobalCompact.
 */
WORD W16LocalShrink(WORD seg, WORD bytes)
{
    struct local_heap *h;
    uint8_t *mem;

    (void)bytes;
    h = seg ? heap_of(seg) : current_heap(&mem);
    if (!h) return 0;
    return (WORD)(h->limit - h->base);
}

/*
 * LocalHandleDelta - how many entries the local heap adds to its HANDLE
 * TABLE when it runs out of them, and the previous value. Zero asks
 * without setting.
 *
 * **THERE IS A HANDLE TABLE NOW, AND THIS IS WHERE 16.37 GOT IT WRONG.**
 * It was recorded here as a knob over something that cannot happen - the
 * shape `LockSegment` has in 16.3 and `SetSwapAreaSize` in 16.26 - on
 * 16.2's reasoning that a local handle IS its offset. The thing it is a
 * knob over turned out to be exactly what was missing, and WRITE.EXE
 * calls this SIX TIMES in one run, which is not the shape of a call
 * nothing depends on. See "The handle that had to be an indirection".
 *
 * What is still true is that the number has nothing to do here: 16.38
 * carves an entry out of the heap per moveable allocation rather than a
 * batch of them, so there is no run of spare entries whose size this
 * would set. A caller gets the number it set back, which is the whole of
 * what it can observe.
 *
 * **Zero is not a safe answer to return.** WRITE.EXE reads the current
 * delta, multiplies it by five and sets that, so a nought comes back as
 * a request for a delta of nought - and the default is what Windows
 * used, which is 32.
 */
WORD W16LocalHandleDelta(WORD count)
{
    static WORD delta = 32;
    WORD was = delta;

    if (count) delta = count;
    return was;
}

WORD W16LocalCompact(WORD bytes)
{
    uint8_t *mem;
    struct local_heap *h = current_heap(&mem);
    WORD at, best = 0;

    (void)bytes;
    if (!h) return 0;

    /*
     * **THE STRIDE IS LH_HDR + size, AND THIS WALKED BY size ALONE**,
     * which put it inside the previous block's payload from the second
     * block onwards and read whatever was there as a header. The answer
     * was therefore a plausible wrong number rather than a failure -
     * the shape this kernel keeps meeting - and it was never seen
     * because nothing had read it: MPLAYER and WRITE are the only two
     * binaries in the distribution that import LocalCompact, and both
     * arrived long after this was written.
     *
     * Every other walk over this heap - coalesce, heap_carve,
     * LocalHandle - already had it right, which is the argument for
     * their all being the same three lines.
     */
    coalesce(mem, h);
    for (at = h->base; at < h->limit; ) {
        WORD size = rd16(mem + at);
        WORD kind = rd16(mem + at + 2);
        WORD next = (WORD)(at + LH_HDR + size);

        if (size == 0 || next > h->limit) break;
        if (kind == LH_FREE && size > best) best = size;
        at = next;
    }
    return best;
}

/*
 * **THERE IS NO LRU LIST BECAUSE NOTHING IS DISCARDED**, which 16.3
 * settled and this is the fourth call to inherit. A program marked a
 * block newest so that the memory manager would throw something else
 * away first; here nothing is ever thrown away, so the handle comes
 * back unchanged and the promise the call makes - that the block is
 * still there afterwards - is kept by never having been at risk.
 */
WORD W16GlobalLRUNewest(WORD h)
{
    return h;
}

WORD W16GlobalLRUOldest(WORD h)
{
    return h;
}

/*
 * How much global memory is left. A program shows it in an About box -
 * PROGMAN's own says "Memory: NNNK Free" - and decides with it whether
 * to load something large.
 *
 * The flags select the kind of memory asked about and there is one kind
 * here, so they are read and set aside. What is answered is the low
 * arena, because that is what a Win16 selector can describe and
 * therefore the only memory a program could ever be given.
 */
DWORD W16GetFreeSpace(WORD flags)
{
    (void)flags;
    return (DWORD)kalloc_low_free();
}

/*
 * **A RESOURCE, AS SOMETHING TO READ RATHER THAN SOMETHING TO POINT
 * AT.** AccessResource answers a DOS FILE HANDLE positioned at the
 * start of a resource, which is how a program read one too large to
 * keep in memory - it seeks and reads through it like any other file.
 *
 * 16.25 refused this and said why: there is no file to give a handle
 * on. A boot module has no file at all, and a module loaded from one
 * is already entirely in memory, because `neres.c` finds every
 * resource by pointing into the image. That was a true description of
 * the obstacle and the wrong conclusion, because it assumed a DOS
 * handle has to name a file.
 *
 * **IT DOES NOT. A DOS HANDLE IS A CURSOR OVER A RANGE OF BYTES.**
 * `dos_handle_mem` in dosfs.c makes one over memory, and reading and
 * seeking through it are indistinguishable from reading and seeking
 * through a file - which is the whole of what the caller does with it.
 * TERMINAL.EXE is the program that needed this: it reads a 128-byte
 * character translation table out of one of its own CCTL resources
 * this way, and told -1 it reports "Emulation selected is not
 * available."
 *
 * The handle is READ-ONLY and the memory is NOT freed when it closes,
 * because the range belongs to the module image and the module owns it
 * for as long as it runs.
 */
int W16AccessResource(WORD inst, WORD hres)
{
    DWORD fp;
    DWORD len;
    void *flat;
    int h;

    (void)inst;
    if (!hres) return -1;

    fp  = W16GlobalLock(hres);
    len = W16GlobalSize(hres);
    if (!fp || !len) return -1;

    flat = w16_ptr(fp);
    if (!flat) return -1;

    h = dos_handle_mem(flat, len);
    if (h < 0) {
        kprintf("w16: AccessResource has no free DOS handle\n");
        return -1;
    }
    return h;
}

/*
 * A global block for a resource somebody is about to read into. It is
 * GlobalAlloc with the module named, and the module is what Windows
 * used to decide which arena to take it from - there is one here.
 */
WORD W16DirectResAlloc(WORD inst, WORD alloc, WORD bytes)
{
    (void)inst;
    return W16GlobalAlloc(alloc, bytes ? bytes : 1);
}

/*
 * **HOW MANY WIN16 TASKS ARE RUNNING**, which is a real number here and
 * not a placeholder: a program started from Program Manager runs inside
 * WinExec, which does not return until it ends - see 16.7 - so the depth
 * of that nesting IS the count.
 *
 * PROGMAN asks before offering to end the session, and WINFILE asks
 * before formatting a disk. Both want to know whether anything else is
 * running, and the truthful answer is what they should get.
 */
WORD W16GetNumTasks(void)
{
    int n = ne_running();

    return (WORD)(n > 0 ? n : 1);
}

/*
 * **lstrcpyn COPIES AT MOST n BYTES AND ALWAYS TERMINATES**, which is
 * the one thing about it that is not lstrcpy: the count INCLUDES the
 * terminator, so a call with n of 1 produces an empty string rather
 * than one character. A version that copied n characters and then
 * terminated would write one byte past the caller's buffer, every time.
 */
DWORD W16lstrcpyn(DWORD dst, DWORD src, int n)
{
    char *d = (char *)w16_ptr(dst);
    const char *s = (const char *)w16_ptr(src);
    int i;

    if (!d || n <= 0) return dst;
    if (!s) { d[0] = 0; return dst; }

    for (i = 0; i < n - 1 && s[i]; i++) d[i] = s[i];
    d[i] = 0;
    return dst;
}

/*
 * The LOCAL atom table, which is the task's - see atom.c, where the
 * global half USER exports sits beside it. The split is not filing: a
 * global atom outlives the task that made it, which is exactly what DDE
 * needs and exactly what a local one must not do.
 */
WORD W16AddAtom(DWORD lpstr)
{
    const char *s = (const char *)w16_ptr(lpstr);

    if (!s) return 0;
    return atom_add(0, s);
}

WORD W16FindAtom(DWORD lpstr)
{
    const char *s = (const char *)w16_ptr(lpstr);

    if (!s) return 0;
    return atom_find(0, s);
}

WORD W16DeleteAtom(WORD a)
{
    return atom_delete(0, a);
}

UINT W16GetAtomName(WORD a, DWORD lpbuf, int max)
{
    char *buf = (char *)w16_ptr(lpbuf);

    if (!buf) return 0;
    return atom_name(0, a, buf, max);
}

/* ---- the swap area there is not, milestone 16.26 ------------------- */

/*
 * **A REQUEST FOR A SWAP AREA OVER A SYSTEM THAT NEVER SWAPS HAS
 * ALREADY SUCCEEDED**, which is the same answer 16.3 gave LockSegment
 * and for the same reason. SetSwapAreaSize asks Windows to reserve
 * memory for code segments it will page in and out; 16.3 settled that
 * nothing here is ever discarded, so every segment a module owns is
 * resident from the moment it is loaded until the task ends.
 *
 * The guarantee the caller wants is that its code stays in memory, and
 * that guarantee is met unconditionally. So the answer is the size
 * asked for, in both halves of the DWORD - the low word being what was
 * granted and the high word the size Windows will actually use.
 *
 * **ZERO WOULD BE LITERALLY TRUE AND WOULD READ AS FAILURE.** There is
 * no swap area, but a program that gets zero here believes the call
 * failed - TERMINAL.EXE formats whatever comes back into a string it
 * displays - and reporting failure for a resource that cannot run out
 * is the wrong way round.
 */
DWORD Win16SetSwapAreaSize(WORD paragraphs)
{
    return ((DWORD)paragraphs << 16) | paragraphs;
}


/* ---- what Paintbrush asks KERNEL, milestone 16.33 ------------------ */

/*
 * **GlobalNotify IS A PROMISE OVER SOMETHING THAT CANNOT HAPPEN**, which
 * is the shape 16.3 recorded for LockSegment, 16.19 for LoadLibrary and
 * 16.31 for the OLE server. It registers a procedure GDI would call just
 * before it DISCARDED one of this task's discardable global blocks, so
 * that the program could write the block out rather than lose it.
 *
 * **Nothing here discards.** 16.3 settled that, and not because it is
 * hard: discarding bought room on a machine with a megabyte and "The
 * hardware this has to run on" puts the floor at four gigabytes. So the
 * callback is recorded, is honestly never called, and the program keeps
 * every block it allocated - which is the outcome it was registering the
 * callback to arrange.
 *
 * It is recorded rather than dropped because a program may register one
 * and then read it back by registering NULL, and because saying what was
 * asked for is this project's habit.
 */
static DWORD g_notify_proc;

void W16GlobalNotify(DWORD proc)
{
    static int told;

    g_notify_proc = proc;
    if (proc && !told) {
        told = 1;
        kprintf("w16: GlobalNotify registered, and nothing in this kernel "
                "discards - so it can never be called\n");
    }
}

/*
 * How many times a module has been asked for. For a library that is the
 * reference count LoadLibrary keeps; for the RUNNING program it is one,
 * because nothing here starts a second copy of anything - which is the
 * same fact hPrevInstance reports as zero, from 16.2.
 *
 * PBRUSH.DLL asks it about its own importer, to find out whether a
 * second Paintbrush is already using the virtual bitmap manager.
 */
WORD W16GetModuleUsage(WORD module)
{
    int i = (int)module - LIB_HANDLE0;

    if (i >= 0 && i < LIB_MAX) return (WORD)g_libs[i].refs;
    if (module && w16_module_path(module)) return 1;
    return 0;
}

/*
 * **GetTempDrive ANSWERS A DRIVE, NOT A PATH**, which is the whole of
 * its interface: one letter, upper case, of a disk that can hold a
 * temporary file. The argument is the caller's suggestion and is
 * ignored by every implementation that has somewhere better to put one.
 *
 * C: is where GetTempFileName has put them since 16.21, on the same
 * reasoning: DOS put a temporary file in the root of the drive when
 * there was no TEMP in the environment, and there is no environment here
 * that anybody has set.
 */
WORD W16GetTempDrive(WORD suggested)
{
    (void)suggested;
    return (WORD)'C';
}


/*
 * SHELL's FindEnvironmentString: a far pointer to the VALUE of a variable
 * in the environment block every task is handed, or nought. Compared
 * without regard to case, as COMMAND.COM stored names upper case.
 */
DWORD W16FindEnvironmentString(DWORD lpname)
{
    const char *name = (const char *)w16_ptr(lpname);
    int i = 0;

    if (!name || !g_env || !g_env_sel) return 0;

    while (i < ENV_SIZE && g_env[i]) {
        int j = 0;

        while (name[j] && i + j < ENV_SIZE) {
            char a = name[j], b = (char)g_env[i + j];
            if (a >= 'a' && a <= 'z') a = (char)(a - 32);
            if (b >= 'a' && b <= 'z') b = (char)(b - 32);
            if (a != b) break;
            j++;
        }
        if (!name[j] && i + j < ENV_SIZE && g_env[i + j] == '=')
            return ((DWORD)g_env_sel << 16) | (DWORD)(i + j + 1);

        while (i < ENV_SIZE && g_env[i]) i++;
        i++;
    }
    return 0;
}

/*
 * **GetExePtr: THE MODULE A HANDLE BELONGS TO.** Undocumented in the SDK
 * and used by a good many programs of the era, Schulman and Pietrek both
 * describe it: handed an instance, a module or a task, it answers the
 * module. A module handle here IS the instance - the data segment - or
 * one of the handles of a module this kernel is, so the work is telling
 * which kind it was handed. Nought for a handle that names no module,
 * which is what it answered for a selector it did not recognise.
 */
WORD W16GetExePtr(WORD h)
{
    int i = (int)h - LIB_HANDLE0;
    WORD inst;

    if (!h) return 0;
    if (i >= 0 && i < LIB_MAX) return h;
    if (w16_module_path(h)) return h;
    inst = w16_instance_of_task(h);
    if (inst && w16_module_path(inst)) return inst;
    return 0;
}

/*
 * **GlobalFix KEEPS A BLOCK FROM MOVING IN LINEAR MEMORY**, and here no
 * block ever moves - 16.5 settled that a global handle IS its selector
 * and the memory behind it stays where it was put - so there is nothing
 * to fix and nothing to unfix. GlobalUnfix answers whether the block is
 * still fixed afterwards, which it never was. Two of the four entry
 * points VBRUN300.DLL wanted, December 2026; LockSegment's answer in
 * 16.3, one call along.
 */
void W16GlobalFix(WORD handle)
{
    (void)handle;
}

BOOL W16GlobalUnfix(WORD handle)
{
    (void)handle;
    return FALSE;
}
