/*
 * selfload.c - SELF-LOADING modules: a module whose own code loads its
 * segments, which Windows supported from 3.0 for linkers that packed a
 * program.
 *
 * NE flag 0x0800 says a module is one. Its first segment begins with a
 * table: "A0", then far pointers to the module's own routines and empty
 * far pointer slots the system is expected to fill with callbacks of
 * its own. Windows loaded that one segment, filled the slots, and called
 * the module's BootApp with an open file on the module, which unpacks
 * the rest. Three files of the 615 NE files on hand are self-loading -
 * ACROGRAF.DLL and ACROFX.DLL, packed by SLR Systems' OptLink in 1993,
 * and PSDELUXE.EXE - and Acrobat Exchange cannot start without the
 * first.
 *
 * **WHAT EACH CALLBACK TAKES WAS OBSERVED, NOT ASSUMED.** No document on
 * hand gives their arguments, KERNEL does not export them so no `retf`
 * can be read, and the loader unpacks its own code before it runs, so
 * they cannot be read off the file. So every empty slot gets a stand-in
 * of its own; a stand-in logs who called it, the code in front of the
 * call and the stack, and what each one does was settled from that log
 * and from the unpacked code it let us dump:
 *
 *   0x14  takes (hModule, ordinal), removes them, answers DX:AX - the
 *         far address of that export, and a selector of nought is "not
 *         there". OptLink's loader calls it for
 *         every KERNEL entry it uses itself, walking a table of
 *         ordinals: GlobalAlloc, GlobalReAlloc, GlobalFree, GlobalLock,
 *         GetProcAddress, DOS3Call and more.
 *   0x24  takes (hSeg, hModule) and removes them: called once the loader
 *         has allocated a segment, to give it to the module. Global
 *         blocks here belong to no task, so there is nothing to change.
 *
 * And of KERNEL it imports two entry points nothing else had asked for,
 * read off their call sites in the same dump: PatchCodeHandle(hSeg), once
 * each code segment is in, which here is the prologue patching ne_load
 * does for an ordinary library; and SelectorAccessRights(sel, op,
 * rights), to make a code segment writable while it unpacks it.
 *
 * **ITS SEGMENTS ARE GLOBAL BLOCKS.** It reallocates each one through the
 * handle in the database, so every segment but the first and DGROUP is
 * given to it as a block of the global heap rather than the memory
 * load_segments set aside, and freed as one when the module goes.
 *
 * **AND hModule IS A MODULE DATABASE**, which the same dump said: the
 * loader reads the module reference table's offset at 0x28 of the header
 * it is handed and each referenced module's handle out of that table,
 * and a segment's selector out of a TEN-byte segment table entry - the
 * file's eight and the handle Windows kept after them. This kernel's
 * module handle is the DGROUP selector everywhere else, so a self-loading
 * module is given a database of its own: a copy of its header and
 * tables, the segment table rebuilt with handles, and the references
 * replaced by the handles GetModuleHandle gives out for those modules.
 */

#include "types.h"
#include "idt.h"
#include "seg.h"
#include "ldt.h"
#include "kalloc.h"
#include "serial.h"
#include "win16.h"
#include "win16kernel.h"
#include "neload.h"
#include "dosfs.h"

/* The slots in the table that may want a callback, by offset. */
static const uint16_t SLOTS[] = { 0x0C, 0x10, 0x14, 0x1C, 0x20, 0x24 };
#define NSLOTS ((int)(sizeof(SLOTS) / sizeof(SLOTS[0])))

/* The module whose loader is running. One at a time: a loader runs to
   completion inside ne_selfload, and loading a library is not reentered
   from inside one. */
static struct ne_module *g_sl;

static WORD rd16p(const uint8_t *p) { return (WORD)(p[0] | (p[1] << 8)); }
static void wr16p(uint8_t *p, WORD v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

/*
 * Return as `retf N` would: the thunk ends in a plain `retf`, so the far
 * return address is moved up over the N bytes of arguments the caller
 * expects its callee to remove.
 */
static void pop_args(struct regs *r, int n)
{
    uint16_t ss = (uint16_t)r->ss3, sp = (uint16_t)r->rsp3;
    uint8_t *st = (uint8_t *)seg_pointer(ldt_flat(ss, sp));
    int i;

    if (!st || n <= 0) return;
    for (i = 3; i >= 0; i--) st[n + i] = st[i];
    r->rsp3 = (r->rsp3 & ~0xFFFFull) | (uint16_t)(sp + n);
}

static const uint8_t *stack_of(struct regs *r)
{
    return (const uint8_t *)seg_pointer(ldt_flat((uint16_t)r->ss3,
                                                 (uint16_t)r->rsp3));
}

/*
 * A slot nobody has seen called yet: log everything a stand-in can see -
 * the caller's return address, the twelve bytes of code in front of it,
 * which are its pushes, and the stack words above the return address,
 * which are the arguments - and answer nought.
 */
static void observe(struct regs *r, uint16_t slot)
{
    const uint8_t *st = stack_of(r);
    const uint8_t *code;
    WORD ip, cs;
    int i;

    if (!st) {
        kprintf("selfload: slot 0x%02x called, stack unreadable\n", slot);
        return;
    }
    ip = rd16p(st);
    cs = rd16p(st + 2);
    kprintf("selfload: slot 0x%02x from %04x:%04x ax=%04x bx=%04x cx=%04x "
            "dx=%04x si=%04x di=%04x ds=%04x es=%04x\n", slot,
            (uint32_t)cs, (uint32_t)ip, (uint32_t)(r->rax & 0xFFFF),
            (uint32_t)(r->rbx & 0xFFFF), (uint32_t)(r->rcx & 0xFFFF),
            (uint32_t)(r->rdx & 0xFFFF), (uint32_t)(r->rsi & 0xFFFF),
            (uint32_t)(r->rdi & 0xFFFF), (uint32_t)(r->ds & 0xFFFF),
            (uint32_t)(r->es & 0xFFFF));
    kprintf("selfload:   stack");
    for (i = 0; i < 8; i++) kprintf(" %04x", (uint32_t)rd16p(st + 4 + 2 * i));
    kprintf("\n");
    if (ip >= 12) {
        code = (const uint8_t *)seg_pointer(ldt_flat(cs, (uint16_t)(ip - 12)));
        if (code) {
            kprintf("selfload:   code ");
            for (i = 0; i < 12; i++) kprintf(" %02x", (uint32_t)code[i]);
            kprintf("\n");
        }
    }
    r->rax &= ~0xFFFFull;
    r->rdx &= ~0xFFFFull;
}

/* Slot 0x14: (hModule, ordinal) to the export's far address. */
static void entry_addr(struct regs *r)
{
    const uint8_t *st = stack_of(r);
    WORD ord, hmod;
    DWORD fp = 0;

    if (!st) return;
    ord  = rd16p(st + 4);
    hmod = rd16p(st + 6);
    if (g_sl && hmod == g_sl->db_sel)
        fp = ne_entry_addr(g_sl, ord);
    else
        fp = W16GetProcAddress(hmod, (DWORD)ord);
    if (!fp)
        kprintf("selfload: entry #%u of module 0x%04x is not here\n",
                (uint32_t)ord, (uint32_t)hmod);
    /*
     * **A CONSTANT HAS NO SEGMENT, AND THE LOADER REFUSES A NULL ONE.**
     * __WinFlags and its kind are numbers rather than code - see
     * win16_export_data - so their "address" is the value with a selector
     * of nought, and OptLink's loader takes a nought selector as an
     * export that is not there and gives up on the whole module. What it
     * writes for a constant is an offset fixup, the low word alone, so
     * the selector is never read; it only has to be something.
     */
    else if (!(fp >> 16))
        fp |= 0xFFFF0000u;
    r->rax = (r->rax & ~0xFFFFull) | (fp & 0xFFFF);
    r->rdx = (r->rdx & ~0xFFFFull) | (fp >> 16);
    pop_args(r, 4);
}

void Win16SelfLoad0C(struct regs *r) { observe(r, 0x0C); }
void Win16SelfLoad10(struct regs *r) { observe(r, 0x10); }
void Win16SelfLoad14(struct regs *r) { entry_addr(r); }
void Win16SelfLoad1C(struct regs *r) { observe(r, 0x1C); }
void Win16SelfLoad20(struct regs *r) { observe(r, 0x20); }
void Win16SelfLoad24(struct regs *r) { pop_args(r, 4); }

/* PatchCodeHandle: a segment the running loader has just put in place. */
WORD W16PatchCodeHandle(WORD hseg)
{
    int i;

    if (!g_sl) return 0;
    for (i = 0; i < g_sl->nsegments; i++)
        if (g_sl->seg[i].sel == hseg) {
            ne_patch_code(g_sl, i + 1);
            return hseg;
        }
    return 0;
}

/*
 * The module database: the header and its tables as the file has them,
 * the references turned into handles, and the segment table copied to
 * the end of the block with a handle after each entry - appended rather
 * than expanded in place, so that every other table's offset stays what
 * the header says.
 */
static int build_db(struct ne_module *m)
{
    const uint8_t *h = m->image + m->hdr;
    uint32_t end, size, segtab;
    uint16_t nmod = rd16p(h + 0x1E), modref = rd16p(h + 0x28);
    uint16_t imp = rd16p(h + 0x2A);
    uint8_t *db;
    int i;

    end = (uint32_t)rd16p(h + 0x04) + rd16p(h + 0x06);
    if (end < (uint32_t)imp) end = imp;
    if (end < (uint32_t)modref + 2u * nmod) end = (uint32_t)modref + 2u * nmod;
    segtab = (end + 1) & ~1u;
    size = segtab + 10u * (uint32_t)m->nsegments;
    if (size > 0xFFF0 || m->hdr + end > m->size) {
        kprintf("selfload: \"%s\" has a header of %u bytes\n", m->name, end);
        return -1;
    }

    db = (uint8_t *)kalloc_low(size);
    if (!db) return -1;
    for (i = 0; i < (int)size; i++) db[i] = i < (int)end ? h[i] : 0;

    for (i = 1; i < m->nsegments; i++) {
        struct ne_segment *sg = &m->seg[i];
        WORD hb;

        if (i + 1 == m->dgroup) continue;
        hb = W16GlobalAlloc(0x0002, sg->alloc);     /* GMEM_MOVEABLE */
        if (!hb) {
            kfree(db);
            return -1;
        }
        ldt_free(sg->sel);
        kfree(sg->mem);
        sg->sel = hb;
        sg->mem = NULL;
        sg->global = 1;
    }

    for (i = 0; i < m->nsegments; i++) {
        uint8_t *e = db + segtab + 10 * i;
        int k;

        for (k = 0; k < 8; k++)
            e[k] = h[rd16p(h + 0x22) + 8 * i + k];
        wr16p(e + 8, m->seg[i].sel);
    }
    /* The first segment is in, because this kernel put it there - and the
       loader's LoadAppSeg begins by loading every segment not marked so,
       the first included, which would reallocate the code it is running
       in. */
    wr16p(db + segtab + 4, (WORD)(rd16p(db + segtab + 4) | 0x0004));
    wr16p(db + 0x22, (WORD)segtab);

    for (i = 0; i < nmod; i++) {
        const uint8_t *n = h + imp + rd16p(h + modref + 2 * i);
        char name[16];
        int k, len = n[0] < 15 ? n[0] : 15;

        for (k = 0; k < len; k++) name[k] = (char)n[1 + k];
        name[len] = 0;
        wr16p(db + modref + 2 * i, w16_module_handle(name));
    }

    m->db_mem = db;
    m->db_sel = ldt_alloc(seg_linear(db), size, 0);
    if (!m->db_sel) {
        kfree(db);
        m->db_mem = NULL;
        return -1;
    }
    return 0;
}

/*
 * Run a self-loading module's own loader, once its first segment is in
 * place. Returns 0 for a module that is not self-loading or whose loader
 * finished, -1 for one that refused.
 */
int ne_selfload(struct ne_module *m, const char *path)
{
    uint8_t *t;
    uint16_t sel1, ds, hfile;
    WORD args[3];
    DWORD rv;
    int i, ok = 1, traced;
    uint16_t segtab;

    if (!((m->image[m->hdr + 0x0C] | (m->image[m->hdr + 0x0D] << 8)) & 0x0800))
        return 0;

    t = m->seg[0].mem;
    sel1 = m->seg[0].sel;
    if (!t || m->seg[0].alloc < 0x28 || t[0] != 'A' || t[1] != '0') {
        kprintf("selfload: \"%s\" is self-loading with no A0 table\n", m->name);
        return -1;
    }
    if (build_db(m) < 0) return -1;
    ds = (m->dgroup >= 1 && m->dgroup <= m->nsegments)
       ? m->seg[m->dgroup - 1].sel : sel1;

    for (i = 0; i < NSLOTS; i++) {
        uint8_t *s = t + SLOTS[i];
        DWORD fp;

        if (rd16p(s) || rd16p(s + 2)) continue;
        fp = win16_thunk_by_ordinal("SELFLOAD", i + 1);
        wr16p(s, (WORD)fp);
        wr16p(s + 2, (WORD)(fp >> 16));
    }
    /* BootApp and LoadAppSeg are in this segment; their selector words
       are whatever the linker left there. */
    wr16p(t + 6, sel1);
    wr16p(t + 10, sel1);

    hfile = Win16LOpenPath(path, 0);
    if (hfile == 0xFFFF) return -1;

    g_sl = m;
    /* `trace=NAME` names a self-loading module too: its loader runs here,
       during the load, before any task of its own does. */
    traced = w16_trace_wanted(m->name);
    if (traced) g_trace = g_trace_quiet ? 2 : 1;
    args[0] = m->db_sel;
    args[1] = hfile;
    kprintf("selfload: \"%s\" BootApp(hModule 0x%04x, hFile %u)\n", m->name,
            (uint32_t)m->db_sel, (uint32_t)hfile);
    rv = win16_call_ds(((DWORD)sel1 << 16) | rd16p(t + 4), ds, args, 2);
    kprintf("selfload: BootApp returned %04x\n", (uint32_t)(rv & 0xFFFF));

    /*
     * BootApp loads every segment marked PRELOAD itself, and says so by
     * setting 0x0004 in the segment's flags in the database - read off
     * the loader's own `or byte [si+4], 4` once a segment is in. Windows
     * called LoadAppSeg for the rest when one was first touched; nothing
     * here is ever not present, so each is loaded now, in order. Asked
     * again for one that is already in, the loader refuses.
     */
    if (!(rv & 0xFFFF)) {
        kprintf("selfload: \"%s\" BootApp refused\n", m->name);
        ok = 0;
    }
    segtab = rd16p(m->db_mem + 0x22);
    for (i = 2; i <= m->nsegments && ok; i++) {
        const uint8_t *e = m->db_mem + segtab + 10 * (i - 1);

        if (!(rd16p(e + 4) & 0x0004)) {
            args[0] = m->db_sel;
            args[1] = hfile;
            args[2] = (WORD)i;
            rv = win16_call_ds(((DWORD)sel1 << 16) | rd16p(t + 8), ds, args, 3);
            if (!(rv & 0xFFFF) || !(rd16p(e + 4) & 0x0004)) {
                kprintf("selfload: \"%s\" would not load segment %d\n",
                        m->name, i);
                ok = 0;
                break;
            }
        }
        /* The handle is the block it was given; the loader may only
           have reallocated it, which keeps the handle. */
        if ((rd16p(e + 8) | 3) != (m->seg[i - 1].sel | 3)) {
            kprintf("selfload: segment %d is 0x%04x in the database, not "
                    "0x%04x\n", i, (uint32_t)rd16p(e + 8),
                    (uint32_t)m->seg[i - 1].sel);
            ok = 0;
        }
    }
    g_sl = NULL;
    if (traced) g_trace = 0;
    Win16LClose(hfile);
    if (ok) {
        /* The entry point names a segment, and the segment is a
           different selector now than when ne_load read the header. */
        int cs_seg = (int)rd16p(m->image + m->hdr + 0x16);

        if (cs_seg >= 1 && cs_seg <= m->nsegments)
            m->cs = m->seg[cs_seg - 1].sel;
        kprintf("selfload: \"%s\" loaded its %d segments, entry "
                "0x%04x:0x%04x\n", m->name, m->nsegments, (uint32_t)m->cs,
                (uint32_t)m->ip);
    }
    return ok ? 0 : -1;
}
