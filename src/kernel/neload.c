/*
 * neload.c - loading an NE module and running it.
 *
 * Segment load, selector allocation, relocation, DGROUP, entry. The parsing
 * follows tools/ne.c, which is the reference and is already bounds-checked
 * throughout; the difference here is that getting it wrong does not produce
 * a wrong dump, it produces a jump to somewhere arbitrary at ring 3.
 *
 * The one genuinely treacherous part is the fixup chain. For a non-additive
 * relocation the word at the patch site is not data: it is the offset of
 * the next site needing the same value. Read the next offset before writing
 * over it, stop on 0xFFFF and on a self-reference, bound-check every step
 * against the segment, and cap the iterations, because a malformed module
 * can otherwise hand you a cycle.
 */

#include "task.h"
#include "mci.h"
#include "mmsys.h"
#include "icon.h"
#include "seg.h"
#include "neload.h"
#include "ldt.h"
#include "win16.h"
#include "win16kernel.h"
#include "nedll.h"
#include "neres.h"
#include "metafile.h"
#include "atom.h"
#include "kalloc.h"
#include "serial.h"
#include "dosfs.h"
#include "dosint.h"
#include "ddeml16.h"
#include "vfs.h"
#include "win16name.h"

#define MAX_CHAIN 4096

/* Address types: what to write at a patch site. */
#define NR_LOBYTE    0
#define NR_SELECTOR  2
#define NR_FAR_ADDR  3
#define NR_OFFSET    5

/* Relocation types: where the value comes from. */
#define NRT_INTERNAL 0
#define NRT_ORDINAL  1
#define NRT_NAME     2
#define NRT_OSFIXUP  3
#define NRT_ADDITIVE 0x04

/* ------------------------------------------------------------------ */

/* An application code selector's DGROUP, by LDT index - see ne_code_ds. */
static uint16_t g_code_ds[LDT_ENTRIES];

static int in_range(const struct ne_module *m, uint32_t off, uint32_t len)
{
    return off <= m->size && len <= m->size - off;
}

static uint8_t rd8(const struct ne_module *m, uint32_t off)
{
    return in_range(m, off, 1) ? m->image[off] : 0;
}

static uint16_t rd16(const struct ne_module *m, uint32_t off)
{
    if (!in_range(m, off, 2)) return 0;
    return (uint16_t)(m->image[off] | ((uint16_t)m->image[off + 1] << 8));
}

static uint32_t rd32(const struct ne_module *m, uint32_t off)
{
    if (!in_range(m, off, 4)) return 0;
    return (uint32_t)m->image[off]
         | ((uint32_t)m->image[off + 1] << 8)
         | ((uint32_t)m->image[off + 2] << 16)
         | ((uint32_t)m->image[off + 3] << 24);
}

/* A counted string from one of the name tables, copied out and terminated. */
static void rd_pstr(const struct ne_module *m, uint32_t off,
                    char *out, int max)
{
    int len = (int)rd8(m, off);
    int i;

    if (len > max - 1) len = max - 1;
    for (i = 0; i < len; i++) out[i] = (char)rd8(m, off + 1 + (uint32_t)i);
    out[i] = 0;
}

/* ------------------------------------------------------------------ */

static int load_segments(struct ne_module *m)
{
    uint32_t seg_tab = m->hdr + rd16(m, m->hdr + 0x22);
    uint16_t shift = rd16(m, m->hdr + 0x32);
    int i;

    if (shift == 0) shift = 9;

    for (i = 0; i < m->nsegments; i++) {
        struct ne_segment *s = &m->seg[i];
        uint32_t e = seg_tab + (uint32_t)i * 8;
        uint32_t sector = rd16(m, e + 0);
        uint32_t len = rd16(m, e + 2);
        uint32_t alloc = rd16(m, e + 6);
        uint32_t j;

        s->flags = rd16(m, e + 4);

        /*
         * Zero means 65536 in both fields. Real binaries rely on this and
         * a loader that takes it literally allocates nothing and then
         * copies nothing into it.
         */
        if (len == 0 && sector != 0) len = 65536;
        if (alloc == 0) alloc = 65536;
        if (alloc < len) alloc = len;

        /*
         * The automatic data segment carries the local heap and the stack
         * as well as its own data, and the segment table does not say so:
         * the header's heap and stack sizes are what the loader is expected
         * to add. A real linker emits exactly what the module needs and
         * nothing more, so a loader that skips this gives a module a stack
         * that overlaps its own variables. Our own generator hid the
         * problem by asking for a large allocation outright; Open Watcom
         * asked for 24 bytes and meant it.
         */
        if (i + 1 == m->dgroup) {
            uint32_t want = alloc + (uint32_t)m->heap + (uint32_t)m->stack;

            /*
             * WHERE THE LOCAL HEAP STARTS is the end of the module's own
             * static data, and this is the only place that knows it -
             * afterwards `alloc` has been grown and the boundary is
             * gone. LocalAlloc allocates out of exactly this range, so
             * recording it here is what makes that call possible at all.
             */
            m->heap_base = (uint16_t)alloc;

            if (want > 65536) want = 65536;
            if (want > alloc) {
                kprintf("ne: DGROUP grown from %u to %u for heap and stack\n",
                        alloc, want);
                alloc = want;
            }
            m->heap_top = (uint16_t)(m->heap_base + m->heap);

            /*
             * **AND THE LOCAL HEAP CAN GROW**, which is the whole reason
             * a Win16 program could ask for more than its header said.
             * `LocalAlloc` extended DGROUP inside the segment and the
             * program never learned: it holds selector:offset, and the
             * offsets it already has do not move.
             *
             * So the segment is given all 64K at load and the heap is
             * told how far it may reach, rather than the memory being
             * reallocated later. **That is the same trade 16.3 made for
             * discarding** - the problem being solved was room on a
             * machine with a megabyte, and "The hardware this has to run
             * on" puts the floor at four gigabytes. A segment is at most
             * 64K whatever we do, so the whole of one costs nothing and
             * removes a reallocation that would have to repoint a
             * descriptor with the program's registers already holding
             * the selector.
             *
             * **THE HEAP IS STILL THE SIZE THE HEADER ASKED FOR** until
             * something needs more, which is what keeps LocalAlloc's own
             * answers honest: a program is told the heap is full only
             * when it has genuinely run out of segment.
             *
             * Only when the module takes the DEFAULT stack placement,
             * because that is the one case where its own SP is computed
             * from the segment's size rather than written into the file.
             * A module that named an offset gets exactly what it named
             * and no growth, which is the safe direction.
             *
             * **AND A LIBRARY HAS NO STACK, WHICH IS WHY IT USED TO GET
             * NO ROOM.** The test above asked for one, because it was
             * written in 16.18 for an application - where the heap grows
             * UP TOWARDS the stack and has to stop short of it. 16.24
             * then made libraries load, and a library's stack size is
             * zero by definition: it runs on its caller's stack, which
             * is the whole shape that milestone measured. So every
             * library got its header's heap and not one byte more.
             *
             * PBRUSH.DLL is what found it. Its header asks for 1024
             * bytes, `LocalInit` takes them, and the virtual bitmap
             * manager then wants 1312 more - `local heap full at 1024
             * bytes` with sixty-four kilobytes of unused segment above
             * it. Paintbrush reports that as "Not enough memory for this
             * operation."
             *
             * With no stack there is nothing above the heap to collide
             * with, so it may have the rest of the segment.
             */
            /*
             * **AND AN APPLICATION'S IS LAID OUT THE WAY WINDOWS LAID IT
             * OUT: DATA, THEN THE STACK, THEN THE HEAP.** The heap is
             * last so that it can grow to the end of the segment, and
             * this put the stack at the top and the heap below it - so a
             * heap could reach only the bottom of the stack. Nothing
             * minded until Word 6, whose memory manager grows its data
             * segment towards 64K with GlobalReAlloc, was stopped fifteen
             * kilobytes short at its own stack and ran on with a null
             * handle into a fault.
             *
             * The stack is the header's size, as the linker asked for,
             * with a floor of 5K - which is chosen rather than measured:
             * a window procedure called back from this kernel runs on it,
             * and a header written for a program that never expected to
             * be called back can ask for less than that costs.
             */
            if (m->heap && !m->is_dll && (uint16_t)rd32(m, m->hdr + 0x18) == 0
                && (uint32_t)m->heap_base + (m->stack < 5120 ? 5120 : m->stack)
                   + m->heap < 0xFFF0) {
                uint32_t stk = m->stack < 5120 ? 5120 : m->stack;
                uint32_t sp = ((uint32_t)m->heap_base + stk + 1) & ~1u;

                m->default_sp = (uint16_t)sp;
                m->heap_base = (uint16_t)((sp + 15) & ~15u);
                m->heap_top = 0xFFF0;
                alloc = 65536;
                kprintf("ne: data to 0x%04x, stack to 0x%04x, local heap from "
                        "0x%04x with room to 0x%04x\n",
                        (uint32_t)(sp - stk), sp, (uint32_t)m->heap_base,
                        (uint32_t)m->heap_top);
            } else if (m->heap && m->is_dll
                       && (uint16_t)rd32(m, m->hdr + 0x18) == 0
                       && want < 65536) {
                uint16_t top = (uint16_t)(0xFFFE - m->stack);

                if ((uint32_t)top > want) {
                    alloc = 65536;
                    m->heap_top = top;
                    kprintf("ne: local heap 0x%04x to 0x%04x, room to grow "
                            "to %u bytes\n", (uint32_t)m->heap_base,
                            (uint32_t)m->heap_top,
                            (uint32_t)(m->heap_top - m->heap_base));
                }
            }
        }

        s->file_off = sector << shift;
        s->file_len = len;
        s->alloc = alloc;

        /* Below 4GB, because a selector is about to describe it and a
           segment base is 32 bits. */
        s->global = 0;
        s->mem = (uint8_t *)kalloc_low(alloc);
        if (!s->mem) {
            kprintf("ne: no memory for segment %d, %u bytes\n", i + 1, alloc);
            return -1;
        }

        if (sector && !in_range(m, s->file_off, len)) {
            kprintf("ne: segment %d data runs past the image\n", i + 1);
            return -1;
        }

        for (j = 0; j < len; j++) s->mem[j] = m->image[s->file_off + j];
        for (; j < alloc; j++) s->mem[j] = 0;

        s->sel = ldt_alloc(seg_linear(s->mem), alloc,
                           (s->flags & NESEG_DATA) ? 0 : 1);
        if (!s->sel) {
            kprintf("ne: no selector for segment %d\n", i + 1);
            return -1;
        }

        kprintf("ne: segment %d %s %u bytes at 0x%08x, selector 0x%04x%s\n",
                i + 1, (s->flags & NESEG_DATA) ? "DATA" : "CODE",
                alloc, seg_linear(s->mem), (uint32_t)s->sel,
                (s->flags & NESEG_RELOCINFO) ? ", relocated" : "");
    }
    return 0;
}

/* ------------------------------------------------------------------ */

/*
 * An entry-table ordinal, turned into the segment and offset it names.
 *
 * THE ENTRY TABLE IS THE INDIRECTION THAT LETS WINDOWS MOVE A SEGMENT.
 * A fixed entry says "segment 3, offset 0x12" and is written into the
 * calling code, so the segment can never move afterwards. A MOVABLE
 * entry is referred to by ORDINAL instead, and the table is the single
 * place that says where it currently is - so moving a segment means
 * rewriting one table rather than finding every call site in the
 * module.
 *
 * Each movable entry carries a literal `CD 3F` - INT 3Fh - in the middle
 * of it, and that is not decoration. In Windows the entry table was
 * itself executable: a call went to the table, and if the segment had
 * been discarded the INT 3Fh trapped into the loader, which brought the
 * segment back and patched the thunk into a real far jump. **Nothing
 * here discards a segment**, so the trap can never fire and the address
 * is resolved once, directly.
 *
 * The literal is still checked, because CLAUDE.md has said since
 * milestone 7 that it should be treated as an assertion: if that word is
 * not there, the bundle structure has been misparsed and everything
 * after it is garbage rather than merely wrong.
 *
 * The bundles, from the format:
 *
 *      [count][type]     count == 0 ends the table
 *      type 0x00         count unused ordinals, nothing per entry
 *      type 0xFF         movable, 6 bytes: flags, CD 3F, segment, offset
 *      otherwise         fixed in segment <type>, 3 bytes: flags, offset
 *
 * Ordinals are 1-based and run on through the bundles, which is why this
 * is a walk rather than an index.
 */
/*
 * **AN EXPORTED FUNCTION BEGINS WITH THREE BYTES THE LOADER IS MEANT TO
 * REWRITE**, and this kernel did not rewrite them until 16.33.
 *
 * A compiler of the era emitted every exported entry with the prologue
 *
 *     1E        push ds
 *     58        pop  ax
 *     90        nop
 *     45 55     inc bp / push bp
 *     8B EC     mov bp,sp
 *     1E        push ds
 *     8E D8     mov ds,ax        <- whatever AX holds becomes DS
 *
 * and the first three bytes are a PLACEHOLDER sized so that
 * `B8 xx xx` - `mov ax, imm16` - fits exactly where they are. What the
 * loader writes there decides what DS the function runs with, and the
 * answer is different for the two kinds of module:
 *
 * - **A LIBRARY IS SINGLEDATA: there is one data segment and every
 *   caller must see it**, so the placeholder is replaced with
 *   `mov ax, <the library's own DGROUP selector>`. Left alone, the
 *   `push ds; pop ax` keeps the CALLER's data segment and the library
 *   reads its own statics out of whoever called it.
 * - **AN APPLICATION IS MULTIPLEDATA and the placeholder is correct as
 *   it stands**: an exported function of a task is a callback, the
 *   caller's DS is the task's own DGROUP, and keeping it is exactly
 *   what MakeProcInstance existed to arrange. So this leaves those
 *   alone, which is why `m->is_dll` is the test.
 *
 * PBRUSH.DLL is what needed it. Its `VCreateBitmap` keeps a cached
 * global handle at offset 0x12 of its DGROUP; entered with Paintbrush's
 * data segment instead it read a number that was not a handle, passed
 * it to GlobalSize and GlobalReAlloc, got zero from both and reported
 * "Not enough memory for this operation." Nothing faulted, and every
 * call in the trace looked reasonable.
 *
 * **The three bytes are checked rather than assumed**, which is the same
 * assertion the `CD 3F` in a movable entry has been since 16.3: if they
 * are not the placeholder then this entry does not use the convention -
 * a hand-written stub, or a function the linker gave a different
 * prologue - and rewriting it would destroy an instruction. 1266 of the
 * 4196 exported entries in the shipped distribution's libraries carry
 * it, so both cases are ordinary.
 */
static void patch_exports_in(struct ne_module *m, int only);

static void patch_exports(struct ne_module *m)
{
    patch_exports_in(m, 0);
}

/* One segment's, once a self-loading module's own loader has put the
   code there: PatchCodeHandle, which is what such a loader calls. */
void ne_patch_code(struct ne_module *m, int segno)
{
    if (segno >= 1) patch_exports_in(m, segno);
}

static void patch_exports_in(struct ne_module *m, int only)
{
    uint32_t p     = m->hdr + rd16(m, m->hdr + 0x04);
    uint32_t limit = p + rd16(m, m->hdr + 0x06);
    uint16_t dgroup;
    int guard = 0, done = 0, skipped = 0;

    if (!m->is_dll) return;
    if (m->dgroup < 1 || m->dgroup > m->nsegments) return;
    dgroup = m->seg[m->dgroup - 1].sel;

    while (p + 1 < limit) {
        uint8_t count = rd8(m, p);
        uint8_t type  = rd8(m, p + 1);
        int i;

        if (count == 0) break;
        if (++guard > 4096) break;
        p += 2;

        if (type == 0x00) continue;     /* unused ordinals, no bytes */

        for (i = 0; i < count; i++) {
            uint8_t flags;
            int seg;
            uint16_t off;

            if (type == 0xFF) {
                if (p + 6 > limit) return;
                flags = rd8(m, p);
                seg   = rd8(m, p + 3);
                off   = rd16(m, p + 4);
                p += 6;
            } else {
                if (p + 3 > limit) return;
                flags = rd8(m, p);
                seg   = type;
                off   = rd16(m, p + 1);
                p += 3;
            }

            if (!(flags & 1)) continue;         /* not exported */
            if (seg < 1 || seg > m->nsegments) continue;
            if (only && seg != only) continue;

            {
                struct ne_segment *s = &m->seg[seg - 1];
                uint8_t *at;

                /* A segment a self-loading module's loader placed is a
                   global block, reached through its selector. */
                if (s->global) {
                    if (!s->sel || (uint32_t)off + 3 > ldt_limit(s->sel) + 1)
                        continue;
                    at = (uint8_t *)seg_pointer(ldt_flat(s->sel, off));
                    if (!at) continue;
                } else {
                    if (!s->mem || (uint32_t)off + 3 > s->alloc) continue;
                    at = s->mem + off;
                }
                /*
                 * **TWO SPELLINGS OF THE SAME THREE BYTES.** `1E 58 90`
                 * is push ds / pop ax / nop, which every library of the
                 * shipped desktop uses; `8C D8 90` is mov ax,ds / nop,
                 * which a later Microsoft compiler emits instead - all
                 * 283 of Office 4.2's MSSETUP.DLL exports. Left alone, a
                 * library runs on its CALLER's data segment and reads
                 * the caller's memory for its own: MSSETUP handed
                 * LoadString an instance out of ACMSETUP's DGROUP.
                 */
                if (!(at[0] == 0x1E && at[1] == 0x58 && at[2] == 0x90) &&
                    !(at[0] == 0x8C && at[1] == 0xD8 && at[2] == 0x90)) {
                    skipped++;
                    continue;
                }
                at[0] = 0xB8;                   /* mov ax, imm16 */
                at[1] = (uint8_t)(dgroup & 0xFF);
                at[2] = (uint8_t)(dgroup >> 8);
                done++;
            }
        }
    }

    if (done || skipped)
        kprintf("ne: %d exported entr%s given DS 0x%04x, %d left as written\n",
                done, done == 1 ? "y" : "ies", (uint32_t)dgroup, skipped);
}

static int entry_lookup(struct ne_module *m, uint16_t ordinal,
                        int *seg, uint16_t *off)
{
    uint32_t p     = m->hdr + rd16(m, m->hdr + 0x04);
    uint32_t limit = p + rd16(m, m->hdr + 0x06);
    uint16_t ord   = 1;
    int guard      = 0;

    if (!ordinal) return -1;

    while (p + 1 < limit) {
        uint8_t count = rd8(m, p);
        uint8_t type  = rd8(m, p + 1);
        int i;

        if (count == 0) break;
        if (++guard > 4096) break;          /* a malformed table, not a loop */
        p += 2;

        if (type == 0x00) {
            /* Unused ordinals occupy numbers and no bytes. */
            if (ordinal >= ord && ordinal < ord + count) return -1;
            ord = (uint16_t)(ord + count);
            continue;
        }

        for (i = 0; i < count; i++, ord++) {
            if (type == 0xFF) {
                if (p + 6 > limit) return -1;
                if (ord == ordinal) {
                    if (rd16(m, p + 1) != 0x3FCD) {
                        kprintf("ne: entry @%u has no INT 3Fh thunk, the "
                                "entry table is misparsed\n",
                                (uint32_t)ordinal);
                        return -1;
                    }
                    *seg = rd8(m, p + 3);
                    *off = rd16(m, p + 4);
                    return 0;
                }
                p += 6;
            } else {
                if (p + 3 > limit) return -1;
                if (ord == ordinal) {
                    /*
                     * A FIXED entry reached through a movable fixup.
                     * Legal, and it means the linker knew where it was
                     * all along - so it resolves the same way, with the
                     * bundle's type as the segment number.
                     */
                    *seg = type;
                    *off = rd16(m, p + 1);
                    return 0;
                }
                p += 3;
            }
        }
    }

    return -1;
}

/*
 * An ordinal turned into the far address the entry table names, which is
 * what a library's export IS - the same walk the movable-entry fixup
 * makes, reached from outside the module rather than from inside it.
 */
DWORD ne_entry_addr(struct ne_module *m, uint16_t ordinal)
{
    uint16_t off;
    int seg;

    if (!m || entry_lookup(m, ordinal, &seg, &off) != 0) return 0;
    if (seg < 1 || seg > m->nsegments) return 0;
    return ((DWORD)m->seg[seg - 1].sel << 16) | off;
}

/*
 * A name turned into an ordinal, out of the module's own name tables.
 *
 * **THERE ARE TWO OF THEM AND AN EXPORT MAY BE IN EITHER**, which is the
 * thing to get right rather than the parsing. The RESIDENT table is kept
 * in memory and the NON-RESIDENT one is not, and which table an export
 * lands in is a decision the linker made about how often it expects the
 * name to be looked up - so a reader that consults one of them finds
 * some exports and misses others, with nothing to say which.
 *
 * RECORDER.DLL puts all seventeen of its exports in the non-resident
 * table and its module name in the resident one, which is the usual
 * shape: the resident table's FIRST entry is the module name at ordinal
 * zero, and that is why the walk skips a zero ordinal rather than
 * matching it.
 *
 * The non-resident table's offset is a FILE offset, not one relative to
 * the NE header - the one field in the header that is not.
 */
static uint16_t names_lookup(struct ne_module *m, uint32_t off, uint32_t end,
                             const char *want)
{
    while (off + 1 < end) {
        uint8_t len = rd8(m, off);
        uint16_t ord;
        int i;

        if (!len) break;                /* a zero length ends the table */
        if (!in_range(m, off, (uint32_t)len + 3u)) break;

        for (i = 0; i < len; i++) {
            char a = (char)rd8(m, off + 1 + (uint32_t)i), b = want[i];

            if (a >= 'a' && a <= 'z') a = (char)(a - 32);
            if (b >= 'a' && b <= 'z') b = (char)(b - 32);
            if (!b || a != b) { i = -1; break; }
        }
        ord = rd16(m, off + 1 + len);
        if (i == len && !want[len] && ord) return ord;

        off += 1u + len + 2u;
    }
    return 0;
}

/*
 * **A LIBRARY MAY IMPORT FROM THE PROGRAM THAT LOADS IT.** WWINTL.DLL,
 * Word 6's language library, takes fifty-four entry points from
 * WINWORD.EXE - which is mid-load when the library is found, during its
 * own relocation pass. So every module being relocated is on this chain,
 * and an import naming one is answered from that module's entry table
 * before anything goes looking for a file of that name: a file would be
 * WINWORD.EXE read again and refused as not a library.
 *
 * The address is the export as written. Word's begin `mov ax, ss`, the
 * smart-callback form: DS comes from the stack, and a library runs on
 * its caller's, so nothing needs patching for the call to arrive with
 * Word's data segment.
 */
#define LOAD_CHAIN 8
static struct ne_module *g_loading[LOAD_CHAIN];
static int g_nloading;

static int name_ieq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char x = (*a >= 'a' && *a <= 'z') ? (char)(*a - 32) : *a;
        char y = (*b >= 'a' && *b <= 'z') ? (char)(*b - 32) : *b;

        if (x != y) return 0;
    }
    return *a == *b;
}

static DWORD chain_entry(const char *module, uint16_t ord, const char *name)
{
    int i, seg;
    uint16_t off;

    for (i = 0; i < g_nloading; i++) {
        struct ne_module *c = g_loading[i];

        if (!name_ieq(c->name, module)) continue;
        if (name) ord = ne_export_ordinal(c, name);
        if (!ord || entry_lookup(c, ord, &seg, &off) != 0) return 0;
        if (seg < 1 || seg > c->nsegments) return 0;
        return ((DWORD)c->seg[seg - 1].sel << 16) | off;
    }
    return 0;
}

uint16_t ne_export_ordinal(struct ne_module *m, const char *name)
{
    uint32_t off;
    uint16_t ord;

    if (!m || !name || !name[0]) return 0;

    off = m->hdr + rd16(m, m->hdr + 0x26);
    ord = names_lookup(m, off, m->size, name);
    if (ord) return ord;

    off = rd32(m, m->hdr + 0x2C);       /* a FILE offset, not header-relative */
    if (!in_range(m, off, 1)) return 0;
    return names_lookup(m, off, m->size, name);
}

/*
 * What a relocation record resolves to, as a far address or a selector.
 * Returns 0 when the target cannot be resolved, which is a refusal rather
 * than something to paper over: a module calling an import we do not have
 * would otherwise jump into nothing.
 */
static DWORD resolve(struct ne_module *m, uint8_t rtype,
                     uint8_t t0, uint8_t t1, uint16_t t2)
{
    uint32_t mod_tab = m->hdr + rd16(m, m->hdr + 0x28);
    uint32_t imp_tab = m->hdr + rd16(m, m->hdr + 0x2A);

    switch (rtype & 0x03) {
    case NRT_INTERNAL: {
        int seg = t0;

        if (seg == 0xFF) {
            /*
             * A movable entry: the target is an ORDINAL into the entry
             * table rather than a segment and offset, and the table is
             * what says where that entry currently lives.
             */
            uint16_t eoff;
            int eseg;

            if (entry_lookup(m, t2, &eseg, &eoff) != 0) {
                win16_missing("NE", 0, "a movable entry");
                return 0;
            }
            if (eseg < 1 || eseg > m->nsegments) {
                kprintf("ne: entry @%u names segment %d of %d\n",
                        (uint32_t)t2, eseg, m->nsegments);
                return 0;
            }
            return ((DWORD)m->seg[eseg - 1].sel << 16) | eoff;
        }
        if (seg < 1 || seg > m->nsegments) {
            kprintf("ne: internal fixup names segment %d of %d\n",
                    seg, m->nsegments);
            return 0;
        }
        return ((DWORD)m->seg[seg - 1].sel << 16) | t2;
    }

    case NRT_ORDINAL: {
        char module[16];
        uint32_t name_off;
        DWORD got;

        if (t0 < 1) return 0;
        name_off = imp_tab + rd16(m, mod_tab + ((uint32_t)t0 - 1) * 2);
        rd_pstr(m, name_off, module, (int)sizeof(module));

        /*
         * **THE KERNEL'S OWN MODULES FIRST, AND THAT ORDER IS A RULE.**
         * KERNEL, USER and GDI are this project rather than files, so a
         * library of those names on somebody's disk must never shadow
         * them - and a file IS what the second lookup reads. Asking the
         * built-in tables first makes that impossible rather than
         * unlikely.
         */
        got = win16_thunk_by_ordinal(module, (int)t2);
        if (!got) got = chain_entry(module, t2, 0);
        if (!got) got = ne_dll_by_ordinal(module, (int)t2);
        if (!got) win16_missing(module, (int)t2, 0);
        return got;
    }

    case NRT_NAME: {
        /* A name is a counted string of up to 255, and Acrobat's run past
           thirty: `_AVAppFrontDocDidChangeBroadcast` read into 32 bytes is
           a name its library does not export. */
        char module[16], name[256];
        uint32_t name_off;
        DWORD got;

        if (t0 < 1) return 0;
        name_off = imp_tab + rd16(m, mod_tab + ((uint32_t)t0 - 1) * 2);
        rd_pstr(m, name_off, module, (int)sizeof(module));
        rd_pstr(m, imp_tab + t2, name, (int)sizeof(name));

        got = win16_thunk_by_name(module, name);
        if (!got) got = chain_entry(module, 0, name);
        if (!got) got = ne_dll_by_name(module, name);
        if (!got) win16_missing(module, 0, name);
        return got;
    }

    default:
        /*
         * An OS fixup, which never reaches here: it is not a value to
         * write and `apply_relocs` takes it before resolve() is called.
         * See `os_fixup` below for what one actually is.
         */
        kprintf("ne: an OS fixup reached resolve()\n");
        return 0;
    }

    (void)t1;
}

/* ------------------------------------------------------------------ */

/*
 * AN OS FIXUP, WHICH IS THE FLOATING-POINT ONE - AND THE LOADER'S JOB AT
 * ONE IS TO LEAVE IT ALONE.
 *
 * Milestone 16.11, and that answer was measured rather than reasoned out.
 * The compilers of the era emitted every floating-point operation as a
 * short far-callable stub, and each stub was written TWICE over: as the
 * real coprocessor instruction, and as a two-byte software interrupt
 * into the emulator. The linker put the coprocessor form in the file and
 * left a fixup at each site so that a loader on a machine WITHOUT an
 * 80x87 could overwrite it with the emulated form. Two bytes either way,
 * which is why the compiler emits `NOP; FWAIT` where it only needs a
 * wait: the NOP is there to make room for the `INT`.
 *
 * So what CALC.EXE's segment 4 actually holds is a table of six-byte
 * thunks, each one
 *
 *      9B DE C1   90 9B   CB        FWAIT; FADDP ST(1),ST; NOP; FWAIT; RETF
 *
 * and the site the fixup names is the `9B DE`, with a second fixup on
 * the `90 9B`. Disassembled rather than assumed - see the milestone
 * note. Across the whole shipped distribution there are 1204 of these in
 * seven binaries and EVERY ONE of them already holds a coprocessor form.
 *
 * This machine has a real x87 - "The hardware this has to run on" puts
 * the floor at Sandy Bridge - so the emulated form is never wanted and
 * the correct patch is the empty one.
 *
 * **THAT IS WHY THE BYTES ARE CHECKED RATHER THAN IGNORED.** 16.3 wrote
 * down, before any of this existed, that "patching wrong instruction
 * bytes into somebody's arithmetic gives a calculator that computes
 * wrong answers, which is not a failure that announces itself" - and
 * doing nothing is a patch like any other. If a module ever turns up
 * whose sites hold the EMULATED form, silently leaving them alone would
 * run `INT 34h` as arithmetic. So each site has to look like the
 * instruction its own kind names, and the kind is the segment register:
 * FIERQQ is ES, FICRQQ is CS, FISRQQ is SS, FIARQQ is DS. That is the
 * same kind of assertion as the `CD 3F` in a movable entry, and it is
 * there for the same reason: if it does not hold, the record has been
 * misparsed and everything after it is garbage rather than merely wrong.
 */
static int os_fixup(struct ne_module *m, int index, uint16_t site,
                    uint8_t t0, uint8_t t1)
{
    struct ne_segment *s = &m->seg[index];
    /*
     * The type is the FIRST word of the target - the two bytes that
     * carry a segment and an index for every other relocation kind, not
     * the second. Read from the wrong half, every site in the module
     * reports as type zero, which looks like a module wanting one thing
     * rather than one wanting several. That cost a run in 16.3.
     */
    int kind = (int)(t0 | ((int)t1 << 8));
    const char *name;
    uint8_t b0, b1;
    int ok;

    if ((uint32_t)site + 2 > s->alloc) {
        kprintf("ne: OS fixup site 0x%04x outside segment %d\n",
                (uint32_t)site, index + 1);
        return -1;
    }

    b0 = s->mem[site];
    b1 = s->mem[site + 1];

    switch (kind) {
    /* A plain coprocessor instruction: FWAIT then an ESC opcode. */
    case 5:  name = "FIDRQQ"; ok = (b0 == 0x9B && b1 >= 0xD8 && b1 <= 0xDF);
             break;
    /* A wait of its own, with the NOP that leaves room for an INT. */
    case 6:  name = "FIWRQQ"; ok = (b0 == 0x90 && b1 == 0x9B); break;
    /* The same, through a segment override - the letter IS the register. */
    case 1:  name = "FIARQQ"; ok = (b0 == 0x9B && b1 == 0x3E); break;  /* DS */
    case 2:  name = "FISRQQ"; ok = (b0 == 0x9B && b1 == 0x36); break;  /* SS */
    case 3:  name = "FICRQQ"; ok = (b0 == 0x9B && b1 == 0x2E); break;  /* CS */
    case 4:  name = "FIERQQ"; ok = (b0 == 0x9B && b1 == 0x26); break;  /* ES */
    /*
     * FIJRQQ appears in no binary the shipped distribution contains, so
     * there is nothing to check it against. Refused rather than waved
     * through: a rule invented for a case never seen is a rule nobody
     * can trust.
     */
    default: name = 0; ok = 0; break;
    }

    if (!ok) {
        if (name)
            kprintf("ne: %s fixup at segment %d:0x%04x holds %02x %02x, "
                    "which is not the coprocessor form\n",
                    name, index + 1, (uint32_t)site,
                    (uint32_t)b0, (uint32_t)b1);
        else
            kprintf("ne: OS fixup kind %d at segment %d:0x%04x is not one "
                    "this loader knows\n", kind, index + 1, (uint32_t)site);
        return -1;
    }

    return 0;
}

static void write_site(struct ne_segment *s, uint16_t site,
                       uint8_t atype, DWORD value, int additive)
{
    uint8_t *p = s->mem + site;

    switch (atype) {
    case NR_LOBYTE:
        p[0] = additive ? (uint8_t)(p[0] + (value & 0xFF)) : (uint8_t)value;
        break;

    case NR_SELECTOR: {
        uint16_t sel = (uint16_t)(value >> 16);
        uint16_t cur = (uint16_t)(p[0] | (p[1] << 8));
        uint16_t out = additive ? (uint16_t)(cur + sel) : sel;
        p[0] = (uint8_t)out;
        p[1] = (uint8_t)(out >> 8);
        break;
    }

    case NR_OFFSET: {
        uint16_t off = (uint16_t)value;
        uint16_t cur = (uint16_t)(p[0] | (p[1] << 8));
        uint16_t out = additive ? (uint16_t)(cur + off) : off;
        p[0] = (uint8_t)out;
        p[1] = (uint8_t)(out >> 8);
        break;
    }

    default: {   /* NR_FAR_ADDR: offset word then selector word */
        uint16_t off = (uint16_t)value;
        uint16_t sel = (uint16_t)(value >> 16);

        if (additive) {
            uint16_t cur = (uint16_t)(p[0] | (p[1] << 8));
            off = (uint16_t)(cur + off);
        }
        p[0] = (uint8_t)off;
        p[1] = (uint8_t)(off >> 8);
        p[2] = (uint8_t)sel;
        p[3] = (uint8_t)(sel >> 8);
        break;
    }
    }
}

static int site_fits(const struct ne_segment *s, uint16_t site, uint8_t atype)
{
    uint32_t need = (atype == NR_LOBYTE) ? 1
                  : (atype == NR_FAR_ADDR) ? 4 : 2;
    return (uint32_t)site + need <= s->alloc;
}

static int apply_relocs(struct ne_module *m, int index)
{
    struct ne_segment *s = &m->seg[index];
    uint32_t p = s->file_off + s->file_len;
    uint16_t count, i;
    int applied = 0, sites = 0, unresolved = 0, fp = 0;

    if (!(s->flags & NESEG_RELOCINFO)) return 0;

    count = rd16(m, p);
    p += 2;

    for (i = 0; i < count; i++) {
        uint32_t r = p + (uint32_t)i * 8;
        uint8_t atype = rd8(m, r + 0);
        uint8_t rtype = rd8(m, r + 1);
        uint16_t site = rd16(m, r + 2);
        uint8_t t0 = rd8(m, r + 4);
        uint8_t t1 = rd8(m, r + 5);
        uint16_t t2 = rd16(m, r + 6);
        int additive = (rtype & NRT_ADDITIVE) != 0;
        DWORD value;
        int steps;

        if (!in_range(m, r, 8)) {
            kprintf("ne: relocation %u runs past the image\n", (uint32_t)i);
            return -1;
        }

        /*
         * An OS fixup is not an address, so it never reaches resolve().
         * It is a place the loader is invited to replace a coprocessor
         * instruction with an emulator call, and on this machine the
         * answer is no - see `os_fixup`.
         */
        if ((rtype & 0x03) == NRT_OSFIXUP) {
            if (os_fixup(m, index, site, t0, t1) != 0) return -1;
            fp++;
            continue;
        }

        value = resolve(m, rtype, t0, t1, t2);
        if (!value) {
            /*
             * SURVEY RATHER THAN STOP. A module that halts at the first
             * import it does not get reports what it REACHED, which is
             * one name out of however many it needs - and that is the
             * mistake 12.15 had to undo on the system call side. What is
             * missing has been recorded by resolve(); carrying on means
             * the report at the end is the whole list.
             *
             * The module is still refused afterwards. A segment with an
             * unwritten fixup in it is a far call to nothing, and the
             * caller checks win16_missing_count() before running any of
             * it.
             */
            unresolved++;
            continue;
        }

        if (additive) {
            /* No chain: one site, and the value is added to what is there. */
            if (!site_fits(s, site, atype)) {
                kprintf("ne: additive site 0x%04x outside segment %d\n",
                        (uint32_t)site, index + 1);
                return -1;
            }
            write_site(s, site, atype, value, 1);
            sites++;
            applied++;
            continue;
        }

        /*
         * Walk the chain. The word at each site is the offset of the next
         * one, so it has to be read before it is overwritten.
         */
        for (steps = 0; steps < MAX_CHAIN; steps++) {
            uint16_t next;

            if (site == 0xFFFF) break;
            if (!site_fits(s, site, atype)) {
                kprintf("ne: chain site 0x%04x outside segment %d\n",
                        (uint32_t)site, index + 1);
                return -1;
            }

            next = (uint16_t)(s->mem[site] | (s->mem[site + 1] << 8));
            write_site(s, site, atype, value, 0);
            sites++;

            if (next == site) break;        /* self-reference ends it too */
            site = next;
        }

        if (steps >= MAX_CHAIN) {
            kprintf("ne: fixup chain in segment %d did not terminate\n",
                    index + 1);
            return -1;
        }
        applied++;
    }

    if (unresolved)
        kprintf("ne: segment %d, %d relocations left unresolved\n",
                index + 1, unresolved);

    if (fp)
        kprintf("ne: segment %d, %d floating-point sites left as the "
                "coprocessor form\n", index + 1, fp);

    kprintf("ne: segment %d, %d relocations over %d sites\n",
            index + 1, applied, sites);
    return 0;
}

/* ------------------------------------------------------------------ */

int ne_load(struct ne_module *m, const uint8_t *image, uint32_t size)
{
    uint32_t lfanew;
    uint32_t cs_ip, ss_sp;
    int i;

    m->image = image;
    m->size = size;
    m->default_sp = 0;      /* the struct is reused; see load_segments */
    m->db_sel = 0;
    m->db_mem = NULL;

    if (size < 0x40 || image[0] != 'M' || image[1] != 'Z') {
        kprintf("ne: no MZ signature\n");
        return -1;
    }

    lfanew = rd32(m, 0x3C);
    if (!in_range(m, lfanew, 0x40)) {
        kprintf("ne: e_lfanew 0x%08x is outside the image\n", lfanew);
        return -1;
    }
    m->hdr = lfanew;

    if (rd8(m, m->hdr) != 'N' || rd8(m, m->hdr + 1) != 'E') {
        kprintf("ne: no NE signature at 0x%08x\n", m->hdr);
        return -1;
    }

    m->nsegments = (int)rd16(m, m->hdr + 0x1C);
    m->stub_sel = 0;
    m->stub_mem = NULL;
    /*
     * **A LIBRARY MAY HAVE NO SEGMENTS AT ALL**, being nothing but its
     * resources: Excel 5's lexicon XLEN50.OLB is one, a type library in a
     * resource and not a byte of code, and this refused it as malformed.
     * It gets a stand-in selector as its instance - there is no DGROUP to
     * be one - so FindResource and GetModuleFileName have something to be
     * keyed by, and no entry point is called.
     */
    if (m->nsegments == 0 && (rd16(m, m->hdr + 0x0C) & 0x8000)) {
        m->is_dll = 1;
        m->dgroup = 0;
        rd_pstr(m, m->hdr + rd16(m, m->hdr + 0x26), m->name,
                (int)sizeof(m->name));
        m->stub_mem = (uint8_t *)kalloc_low(16);
        if (!m->stub_mem) return -1;
        m->stub_sel = ldt_alloc(seg_linear(m->stub_mem), 16, 0);
        if (!m->stub_sel) { kfree(m->stub_mem); m->stub_mem = NULL; return -1; }
        m->cs = m->ip = m->ss = m->sp = 0;
        w16_module_name(m->stub_sel, m->name);
        ne_res_register(m->stub_sel, m->image, m->size, m->hdr);
        kprintf("ne: library \"%s\" is resources only, instance 0x%04x\n",
                m->name, (uint32_t)m->stub_sel);
        return 0;
    }
    if (m->nsegments < 1 || m->nsegments > NE_MAX_SEGMENTS) {
        kprintf("ne: %d segments, refusing\n", m->nsegments);
        return -1;
    }

    m->dgroup = (int)rd16(m, m->hdr + 0x0E);
    m->heap = rd16(m, m->hdr + 0x10);
    m->stack = rd16(m, m->hdr + 0x12);

    /*
     * **SINGLEDATA IS WHAT MAKES IT A LIBRARY.** The program flags say
     * whether the automatic data segment is one per task or one for the
     * system, and that is the difference rather than the file's name:
     * an application is MULTIPLEDATA and a library is SINGLEDATA, which
     * is why a DLL's globals are shared and an EXE's are not.
     */
    m->is_dll = (rd16(m, m->hdr + 0x0C) & 0x8000) != 0;

    rd_pstr(m, m->hdr + rd16(m, m->hdr + 0x26), m->name, (int)sizeof(m->name));

    kprintf("ne: %s \"%s\", %d segments, DGROUP %d\n",
            m->is_dll ? "library" : "module",
            m->name, m->nsegments, m->dgroup);

    if (load_segments(m) < 0) return -1;

    {
        int bad = 0, pushed = g_nloading < LOAD_CHAIN;

        if (pushed) g_loading[g_nloading++] = m;
        for (i = 0; i < m->nsegments && !bad; i++)
            if (apply_relocs(m, i) < 0) bad = 1;
        if (pushed) g_nloading--;
        if (bad) return -1;
    }

    cs_ip = rd32(m, m->hdr + 0x14);
    ss_sp = rd32(m, m->hdr + 0x18);

    {
        int cs_seg = (int)(cs_ip >> 16);
        int ss_seg = (int)(ss_sp >> 16);

        if (cs_seg < 1 || cs_seg > m->nsegments) {
            kprintf("ne: entry names segment %d\n", cs_seg);
            return -1;
        }
        m->cs = m->seg[cs_seg - 1].sel;
        m->ip = (uint16_t)cs_ip;

        /*
         * **A LIBRARY HAS NO STACK, AND THAT IS NOT THE SAME AS ASKING
         * FOR THE DEFAULT.** RECORDER.DLL says SS names segment zero and
         * its stack size is zero, which for an application would mean
         * "give me DGROUP" - and giving a library its own data segment
         * as a stack is how a call into it would overwrite its globals.
         * A DLL runs on whichever stack its caller is standing on, so
         * there is nothing here to compute.
         */
        if (m->is_dll) {
            m->ss = 0;
            m->sp = 0;
        } else {
            /* A zero stack segment means DGROUP, and a zero SP means the
               top of it. Both are how a module says "give me the
               default" - which a library is NOT saying. */
            if (ss_seg == 0) ss_seg = m->dgroup;
            if (ss_seg < 1 || ss_seg > m->nsegments) {
                kprintf("ne: stack names segment %d\n", ss_seg);
                return -1;
            }
            m->ss = m->seg[ss_seg - 1].sel;
            m->sp = (uint16_t)ss_sp;
            if (m->sp == 0 && m->default_sp && ss_seg == m->dgroup) {
                m->sp = m->default_sp;          /* the top of the stack area */
            } else if (m->sp == 0) {
                uint32_t top = m->seg[ss_seg - 1].alloc;
                m->sp = (uint16_t)((top > 0xFFFE ? 0xFFFE : top) & ~1u);
            }
        }
    }

    /*
     * **THE STACK'S BOUNDS ARE WRITTEN INTO THE FIRST SIXTEEN BYTES OF
     * DGROUP**, which a Windows linker leaves empty for exactly this:
     * pStackTop at 0x0A, the lowest address the stack may reach;
     * pStackMin at 0x0C, the lowest SP seen; pStackBottom at 0x0E, where
     * it starts. 3.1's InitTask wrote them and this did not - and Word 6
     * builds its own heap at pStackBottom, so it read nought, laid the
     * heap over its own static data at offset zero, and ran out of room
     * a few kilobytes later with "not enough memory to run Word".
     *
     * Only when those bytes are empty, because a module whose linker did
     * not reserve them has data there.
     */
    if (!m->is_dll && m->dgroup >= 1 && m->dgroup <= m->nsegments
        && m->ss == m->seg[m->dgroup - 1].sel) {
        uint8_t *dg = m->seg[m->dgroup - 1].mem;
        uint32_t stk = m->default_sp ? (m->stack < 5120 ? 5120u : m->stack)
                                     : m->stack;
        int k, empty = 1;

        /* Byte 4 is not part of the test: Microsoft's linker writes a 5
           there, WINWORD.EXE's own DGROUP among them. */
        for (k = 0; k < 16; k++)
            if (dg[k] && !(k >= 2 && k <= 9)) empty = 0;
        if (empty && stk && stk < m->sp) {
            uint16_t top = (uint16_t)(m->sp - stk);

            dg[0x0A] = (uint8_t)top;   dg[0x0B] = (uint8_t)(top >> 8);
            dg[0x0C] = (uint8_t)m->sp; dg[0x0D] = (uint8_t)(m->sp >> 8);
            dg[0x0E] = (uint8_t)m->sp; dg[0x0F] = (uint8_t)(m->sp >> 8);
        }
    }

    /* Before anything can be called: what DS an exported function runs
       with is written into its first three bytes. See patch_exports. */
    patch_exports(m);

    if (m->is_dll)
        kprintf("ne: entry 0x%04x:0x%04x, no stack of its own\n",
                (uint32_t)m->cs, (uint32_t)m->ip);
    else
        kprintf("ne: entry 0x%04x:0x%04x, stack 0x%04x:0x%04x\n",
                (uint32_t)m->cs, (uint32_t)m->ip,
                (uint32_t)m->ss, (uint32_t)m->sp);

    /*
     * The local heap and the module's name, both keyed by the DGROUP
     * selector - which is what an HINSTANCE is, here as in 1993.
     */
    if (m->dgroup >= 1 && m->dgroup <= m->nsegments) {
        uint16_t ds = m->seg[m->dgroup - 1].sel;

        w16_module_name(ds, m->name);
        ne_res_register(ds, m->image, m->size, m->hdr);
        if (m->heap)
            w16_heap_register(ds, m->heap_base, m->heap, m->heap_top);

        if (!m->is_dll)
            for (i = 0; i < m->nsegments; i++)
                if (!(m->seg[i].flags & NESEG_DATA) && m->seg[i].sel)
                    g_code_ds[m->seg[i].sel >> 3] = ds;
    }

    return 0;
}

/*
 * **WHOSE DATA SEGMENT A PIECE OF APPLICATION CODE RUNS WITH.** An
 * application's exported function takes DS from its caller - `push ds /
 * pop ax` - and the kernel had been entering every callback with the
 * data segment of whatever 16-bit code was running. That is the
 * program's own when the program is the caller, and a LIBRARY's when a
 * library is: Excel's tutorial library calls the tutorial player's window
 * procedures through CallWindowProc, and the player then read its window
 * list out of the library's data.
 *
 * So each application's code selectors name its DGROUP, and a call into
 * one is made with that. A library's code is not here: the loader wrote
 * `mov ax, DGROUP` into its exported functions, so it brings its own.
 */
uint16_t ne_code_ds(uint16_t code_sel)
{
    return g_code_ds[code_sel >> 3];
}

/*
 * **HOW MANY WIN16 TASKS ARE RUNNING**, which was the nesting depth of
 * this function for as long as WinExec did not return until its program
 * ended. Tasks run beside each other now, so it is the task table's
 * count - see task.h - and GetNumTasks still answers it truthfully.
 */
int ne_running(void)
{
    return task_count();
}

static int g_traced_tasks;

DWORD ne_run(struct ne_module *m, int task)
{
    uint16_t ds = m->dgroup >= 1 && m->dgroup <= m->nsegments
                  ? m->seg[m->dgroup - 1].sel : 0;
    char curdir[VFS_MAX_PATH];
    DWORD result;
    int i, traced, outer, base;

    kprintf("ne: running \"%s\" at ring 3\n", m->name);

    /*
     * **THE CURRENT DIRECTORY IS INHERITED AND NOT HANDED BACK**, which
     * is what DOS did and what 16.21's own note got wrong. It said one
     * directory was enough because "only one task runs at a time, so a
     * per-task copy would be a distinction nothing here could observe" -
     * and tasks run one AFTER another, so the distinction is the only
     * observable thing about it.
     *
     * `apitest.exe` calls DlgDirList on `C:\WIN311` early in the boot,
     * and WINTUTOR.EXE - started long afterwards and asking for a file
     * beside itself - looked for it there. A program was handed another
     * program's idea of where it was, which is the stale-slot shape
     * this file keeps meeting with the slot being a string.
     *
     * Saved here rather than in WinExec because this is the one place
     * both a boot module and a started program go through, and it is
     * the same bracket 16.20 put around the command line.
     */
    for (i = 0; i < (int)sizeof(curdir) - 1 && dos_curdir()[i]; i++)
        curdir[i] = dos_curdir()[i];
    curdir[i] = 0;

    /*
     * The module's own stack and its own DGROUP, which is what makes this a
     * load rather than a call into a blob: everything the code touches is
     * memory the loader set up from the file.
     */
    /*
     * **WHAT A TASK MAKES WHILE IT RUNS IS THE TASK'S**, which is what
     * the sweeps in `win_task_ended` need to know: every table records
     * `task_cur()` beside an entry, and this is where it is set - the
     * one place a boot module and a program started from the shell both
     * go through, which is the argument the current directory bracket
     * above rests on.
     */
    outer = task_set(task);
    task_set_instance(task, ds);
    task_set_module(task, m->name);

    /*
     * And the dispatch trace, for one module, in the same bracket and
     * for the same reason: this is the one place a boot module and a
     * program started from the shell both go through. See `win16.h` -
     * `g_trace_module` is empty unless somebody is investigating.
     */
    /* a COUNT of the traced tasks running, since two run at once and the
       first to finish must not switch the trace off for the other */
    traced = w16_trace_wanted(m->name);
    if (traced) {
        kprintf("w16trace: tracing \"%s\"\n", m->name);
        g_traced_tasks++;
        g_trace = g_trace_quiet ? 2 : 1;
    }
    if (w16_watch_wanted(m->name)) w16_watch_arm(ds);

    base = win16_task_base(win16_depth() + 1);
    win16_enter_regs(m->heap, ds, 0, 0);    /* CX heap, DI instance */
    win16_enter_bx(m->stack);               /* BX stack */
    result = win16_call_on(((DWORD)m->cs << 16) | m->ip,
                           m->ss, m->sp, ds, NULL, 0);
    win16_task_base(base);

    if (traced && --g_traced_tasks == 0) g_trace = 0;
    w16_watch_disarm();

    dc_task_ended(task);
    task_set(outer);

    dos_task_ended(task);
    dde_task_ended(task);
    dos_set_curdir(curdir);
    return result;
}

/*
 * **A FINISHED TASK GIVES ITS MEMORY AND ITS SELECTORS BACK.**
 *
 * That is a different question from the one 16.3 settled. Discarding is
 * about taking a segment away from a module that is still RUNNING, and
 * it is not coming; this is about a module that has stopped, and until
 * 16.14 nothing here did it at all. Every program ever started kept its
 * segments, its selectors, its local heap slot and its place in the
 * resource table for the rest of the boot.
 *
 * The image is not freed, because the loader never owned it: it is a
 * boot module, and `mem` is the copy this loader made of what was in it.
 *
 * **WHAT THIS DOES NOT RELEASE, SAID RATHER THAN LEFT TO BE FOUND.** A
 * task's GlobalAlloc blocks are not tracked per task, so a program that
 * allocates and exits without freeing leaks exactly as it did in 1993.
 * Windows reclaimed those; doing the same needs an owner recorded
 * against every global handle, which is a change to the memory manager
 * rather than to the loader.
 */
void ne_unload(struct ne_module *m)
{
    int i;

    if (!m) return;

    if (m->dgroup) {
        uint16_t ds = m->seg[m->dgroup - 1].sel;

        w16_heap_release(ds);
        ne_res_release(ds);
        w16_module_gone(ds);
    }
    if (m->db_sel) {
        ldt_free(m->db_sel);
        kfree(m->db_mem);
        m->db_sel = 0;
        m->db_mem = NULL;
    }
    if (m->stub_sel) {
        ne_res_release(m->stub_sel);
        w16_module_gone(m->stub_sel);
        ldt_free(m->stub_sel);
        kfree(m->stub_mem);
        m->stub_sel = 0;
        m->stub_mem = NULL;
    }

    for (i = 0; i < m->nsegments; i++) {
        if (m->seg[i].sel) g_code_ds[m->seg[i].sel >> 3] = 0;
        if (m->seg[i].global) {
            if (m->seg[i].sel) W16GlobalFree(m->seg[i].sel);
            m->seg[i].global = 0;
        } else if (m->seg[i].sel) ldt_free(m->seg[i].sel);
        if (m->seg[i].mem) kfree(m->seg[i].mem);
        m->seg[i].sel = 0;
        m->seg[i].mem = 0;
    }

    m->nsegments = 0;
    m->dgroup = 0;
}
