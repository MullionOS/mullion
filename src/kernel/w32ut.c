/*
 * w32ut.c - Win32s's universal thunk, stage 4: how a Win32s program calls
 * a 16-bit library of its own and is called back by it.
 *
 * Win32s had no way for 32-bit code to reach 16-bit code but this one, and
 * a program that wanted to - Photoshop 3 for its TWAIN and its hardware -
 * shipped a 16-bit half and a 32-bit half that agree on a buffer:
 *
 *   UTRegister(module, dll16, init, proc, &thunk32, callback32, buf)
 *       loads the 16-bit library, calls its INIT with a 16-bit callback
 *       and BUF made into a 16:16 pointer, and hands back THUNK32.
 *   thunk32(buf, user, list)
 *       calls the 16-bit PROC with BUF as 16:16 and USER as it is - and
 *       every pointer LIST names, a null-ended list of the addresses of
 *       pointers inside the buffer, made 16:16 for the call and put back
 *       after it.
 *   the 16-bit callback(buf, user, list)
 *       is the same the other way: CALLBACK32 called with BUF flat, the
 *       pointers LIST names made flat for the call.
 *
 * ~~Making a flat pointer into a 16:16 one is a selector on the region at
 * that address, 64K or to the region's end, given back after the call.~~
 * Making a flat pointer into a 16:16 one is the region's own tile for it
 * - see to16 and W16UTLinearToSelectorOffset.
 * Making a 16:16 pointer flat is the selector's base and the offset when
 * that lands inside the region, and otherwise the 16-bit memory mapped
 * into it - see alias_of. ~~A 16-bit library handing the 32-bit side
 * memory of its own is something Win32s could not translate either~~:
 * it could, having one address space, and Photoshop's 16-bit plug-ins
 * depend on it.
 *
 * The 32-bit thunk is a stub in the region's kernel data, `mov eax, n;
 * int 30h; ret 12`, its index above the import table's; the 16-bit
 * callback is the built-in WIN311 module's UT16CALLBACK, a thunk like any
 * other, told which registration it is by the one being called through,
 * since only one call is ever in flight.
 */

#include "win32.h"
#include "nedll.h"
#include "win16.h"
#include "ldt.h"
#include "serial.h"
#include "vm.h"

uint8_t *w32_base(void);
const char *w32_module_name(uint32_t hmod);
uint32_t w32_set_error(uint32_t err);

#define MAX_UT     8
#define UT_INDEX   0x7E000000u
#define MAX_XLAT   16

static struct ut {
    uint32_t hmod;          /* the 32-bit module that registered it */
    uint16_t lib;           /* the 16-bit library */
    DWORD    proc16;        /* its procedure, 16:16 */
    uint32_t cb32;          /* the program's callback, or nought */
    uint32_t stub;          /* the thunk handed back */
} g_ut[MAX_UT];
static int g_nut, g_cur = -1;

void w32_ut_start(void) { g_nut = 0; g_cur = -1; }

static uint32_t region_linear(void) { return (uint32_t)(uint64_t)w32_base(); }

/* ---- pointers across the boundary ---------------------------------- */

DWORD W16UTLinearToSelectorOffset(DWORD lin);

/*
 * **A FLAT POINTER IS MADE 16:16 ON THE REGION'S 64K TILES**, as
 * UTLinearToSelectorOffset makes one, so two pointers into one 64K share
 * a selector and differ in the offset. Win32s's were; a 16-bit library
 * may take the selector of one and the offset of another - Andromeda's
 * 3-D filter, through Photoshop's 16-bit half, read two of its stack
 * variables that way, and with a selector based at each pointer it read
 * past the region's end. The tiles are kept, so nothing is given back.
 */
static DWORD to16(uint32_t flat)
{
    return flat ? W16UTLinearToSelectorOffset(flat) : 0;
}

/*
 * **A 16:16 POINTER OUTSIDE THE REGION IS MAPPED INTO IT.** Win32s had
 * one flat address space with the 16-bit heap in it, so a pointer the
 * 16-bit side handed over was memory the 32-bit side could use as it
 * was. Here a program sees its region alone, so the pages the 16-bit
 * segment lies on, from the pointer's page to the segment's end, are
 * aliased into a window of the region: the same frames, so a write on
 * either side is seen on the other. Photoshop 3 runs its 16-bit plug-ins
 * through a 16-bit half of its own that hands back each plug-in's
 * resources this way, and none of them could be registered without it.
 *
 * The windows are few and reused, and every page is pointed back at its
 * own frame before the region is given back - a region freed with a page
 * of it still aliased would leave the kernel's map pointing elsewhere.
 */
#define MAX_ALIAS 16
static struct alias { uint32_t lin, pages, at, used; } g_alias[MAX_ALIAS];
static uint32_t g_alias_tick;

static void alias_drop(struct alias *a)
{
    uint32_t i, base = region_linear();

    for (i = 0; i < a->pages; i++)
        vm_retarget((uint64_t)base + a->at + i * 4096u,
                    (uint64_t)base + a->at + i * 4096u);
    w32_release(a->at);
    a->pages = 0;
}

static uint32_t alias_of(uint32_t lin, uint32_t end)
{
    uint32_t page = lin & ~0xFFFu, n = (end - page + 4095u) >> 12, i, at;
    uint32_t base = region_linear();
    struct alias *a = 0;

    for (i = 0; i < MAX_ALIAS; i++) {
        struct alias *g = &g_alias[i];

        if (g->pages && g->lin <= page && g->lin + (g->pages << 12) >= end) {
            g->used = ++g_alias_tick;
            return g->at + (lin - g->lin);
        }
    }
    for (i = 0; i < MAX_ALIAS; i++)
        if (!g_alias[i].pages) { a = &g_alias[i]; break; }
    if (!a) {
        a = &g_alias[0];
        for (i = 1; i < MAX_ALIAS; i++)
            if (g_alias[i].used < a->used) a = &g_alias[i];
        alias_drop(a);
    }
    at = w32_reserve(0, n << 12, W32_BLOCK);
    if (!at) return 0;
    for (i = 0; i < n; i++) {
        uint64_t phys = vm_lookup((uint64_t)page + i * 4096u);

        if (!phys || vm_retarget((uint64_t)base + at + i * 4096u, phys & ~0xFFFull)) {
            while (i--) vm_retarget((uint64_t)base + at + i * 4096u,
                                    (uint64_t)base + at + i * 4096u);
            w32_release(at);
            return 0;
        }
    }
    a->lin = page;
    a->pages = n;
    a->at = at;
    a->used = ++g_alias_tick;
    return at + (lin - page);
}

static uint32_t to_flat(DWORD fp)
{
    uint16_t sel = (uint16_t)(fp >> 16);
    uint32_t lin, seg, base = region_linear(), flat;

    if (!fp) return 0;
    seg = ldt_base(sel);
    lin = seg + (fp & 0xFFFF);
    if (lin >= base && w32_mem(lin - base, 1)) return lin - base;
    flat = ldt_limit(sel) >= (fp & 0xFFFF) ? alias_of(lin, seg + ldt_limit(sel) + 1) : 0;
    if (!flat)
        kprintf("w32: a 16:16 pointer %08x could not be made flat\n", fp);
    return flat;
}

static uint32_t rd32(const uint8_t *b)
{
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16
         | (uint32_t)b[3] << 24;
}
static void wr32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16); b[3] = (uint8_t)(v >> 24);
}

/* ---- the 32-bit side ------------------------------------------------- */

static uint32_t make_stub(int n)
{
    uint32_t at = w32_kdata(16);
    uint8_t *c = at ? (uint8_t *)w32_mem(at, 16) : 0;

    if (!c) return 0;
    c[0] = 0xB8; wr32(c + 1, UT_INDEX + (uint32_t)n);
    c[5] = 0xCD; c[6] = 0x30;
    c[7] = 0xC2; c[8] = 12; c[9] = 0;
    return at;
}

/* The directory a 32-bit module was loaded from, with a backslash. */
static void module_dir(uint32_t hmod, char *out, int max)
{
    const char *n = w32_module_name(hmod);
    int i, cut = 0;

    if (!n) n = w32_module_name(0);
    out[0] = 0;
    if (!n) return;
    for (i = 0; n[i] && i < max - 1; i++) {
        out[i] = n[i];
        if (n[i] == '\\' || n[i] == ':') cut = i + 1;
    }
    out[cut] = 0;
}

uint32_t W32UTRegister(const uint32_t *a)
{
    const char *dll = a[1] ? w32_str(a[1]) : 0;
    const char *init = a[2] ? w32_str(a[2]) : 0;
    const char *proc = a[3] ? w32_str(a[3]) : 0;
    uint8_t *out = (uint8_t *)w32_mem(a[4], 4);
    char path[128], base[16];
    struct ut *u;
    int i, n = 0, start = 0;

    if (!dll || !proc || !out) return w32_set_error(87), 0;
    if (g_nut == MAX_UT) return 0;
    for (i = 0; i < g_nut; i++)                /* one per module, as Win32s */
        if (g_ut[i].hmod == a[0] && g_ut[i].lib) return 0;

    module_dir(a[0], path, sizeof(path));
    for (i = 0; dll[i]; i++) if (dll[i] == '\\' || dll[i] == ':') start = i + 1;
    if (start) path[0] = 0;
    n = 0;
    while (path[n]) n++;
    for (i = 0; dll[i] && n < (int)sizeof(path) - 1; i++) path[n++] = dll[i];
    path[n] = 0;
    for (i = start, n = 0; dll[i] && n < (int)sizeof(base) - 1; i++)
        base[n++] = (dll[i] >= 'a' && dll[i] <= 'z') ? (char)(dll[i] - 32) : dll[i];
    base[n] = 0;

    u = &g_ut[g_nut];
    u->hmod = a[0];
    u->cb32 = a[5];
    u->lib = ne_dll_load_path(base, path);
    if (!u->lib) {
        kprintf("w32: UTRegister could not load the 16-bit %s\n", path);
        return w32_set_error(2), 0;
    }
    u->proc16 = ne_dll_proc(u->lib, proc);
    if (!u->proc16) { ne_dll_free(u->lib); return w32_set_error(127), 0; }
    u->stub = make_stub(g_nut);
    if (!u->stub) { ne_dll_free(u->lib); return w32_set_error(8), 0; }

    if (init) {
        DWORD init16 = ne_dll_proc(u->lib, init), cb = win16_thunk_by_name("WIN311", "UT16CALLBACK");
        WORD args[4];
        DWORD r, buf;

        if (!init16 || !cb) { ne_dll_free(u->lib); return w32_set_error(127), 0; }
        buf = to16(a[6]);
        args[0] = (WORD)(cb >> 16); args[1] = (WORD)cb;
        args[2] = (WORD)(buf >> 16); args[3] = (WORD)buf;
        g_cur = g_nut;
        r = win16_call(init16, args, 4);
        g_cur = -1;
        if (!r) {
            kprintf("w32: the 16-bit %s's %s refused to start\n", base, init);
            ne_dll_free(u->lib);
            return 0;
        }
    }
    wr32(out, u->stub);
    kprintf("w32: universal thunk to the 16-bit %s.%s\n", base, proc);
    g_nut++;
    return 1;
}

uint32_t W32UTUnRegister(const uint32_t *a)
{
    int i;

    for (i = 0; i < g_nut; i++)
        if (g_ut[i].hmod == a[0] && g_ut[i].lib) {
            ne_dll_free(g_ut[i].lib);
            g_ut[i].lib = 0;
        }
    return 0;
}

/*
 * The pointers a list names, made the other kind in place: the list is
 * null-ended and each entry is where a pointer lies. OLD keeps what was
 * there, to put back after the call.
 */
static int xlat_to16(uint32_t list, uint32_t *where, uint32_t *old)
{
    int n = 0;

    while (list && n < MAX_XLAT) {
        const uint8_t *e = (const uint8_t *)w32_mem(list + 4u * (uint32_t)n, 4);
        uint8_t *p;

        if (!e || !rd32(e)) break;
        p = (uint8_t *)w32_mem(rd32(e), 4);
        if (!p) break;
        where[n] = rd32(e);
        old[n] = rd32(p);
        wr32(p, to16(old[n]));
        n++;
    }
    return n;
}

uint32_t w32_ut_call(uint32_t index, const uint32_t *a)
{
    int k = (int)(index - UT_INDEX), n, i, outer = g_cur;
    uint32_t where[MAX_XLAT], old[MAX_XLAT];
    WORD args[4];
    DWORD r, buf;

    if (k < 0 || k >= g_nut || !g_ut[k].lib) return 0;
    buf = to16(a[0]);
    n = xlat_to16(a[2], where, old);
    args[0] = (WORD)(buf >> 16); args[1] = (WORD)buf;
    args[2] = (WORD)(a[1] >> 16); args[3] = (WORD)a[1];
    g_cur = k;
    r = win16_call(g_ut[k].proc16, args, 4);
    g_cur = outer;
    for (i = 0; i < n; i++) {
        uint8_t *p = (uint8_t *)w32_mem(where[i], 4);
        if (p) wr32(p, old[i]);
    }
    return r;
}

/* ---- the 16-bit side calling back ------------------------------------- */

DWORD W16UTCallback(DWORD buf16, DWORD user, DWORD list16)
{
    uint32_t args[2], where[MAX_XLAT], old[MAX_XLAT], r;
    int n = 0, i;

    if (g_cur < 0 || !g_ut[g_cur].cb32) {
        kprintf("w32: a 16-bit callback with nothing registered to answer it\n");
        return 0;
    }
    /* the list is 16:16 addresses of 16:16 pointers, made flat in place */
    while (list16 && n < MAX_XLAT) {
        uint32_t e = to_flat(list16 + 4u * (uint32_t)n);
        uint8_t *ep = e ? (uint8_t *)w32_mem(e, 4) : 0;
        uint32_t f;
        uint8_t *p;

        if (!ep || !rd32(ep)) break;
        f = to_flat(rd32(ep));
        p = f ? (uint8_t *)w32_mem(f, 4) : 0;
        if (!p) break;
        where[n] = f;
        old[n] = rd32(p);
        wr32(p, to_flat(old[n]));
        n++;
    }
    args[0] = to_flat(buf16);
    args[1] = user;
    r = w32_call(g_ut[g_cur].cb32, args, 2);
    for (i = 0; i < n; i++) {
        uint8_t *p = (uint8_t *)w32_mem(where[i], 4);
        if (p) wr32(p, old[i]);
    }
    return r;
}

/* ---- WIN32S16's two calls ---------------------------------------------- */
/*
 * What a 16-bit library is handed through the thunk it may keep and turn
 * the other way itself. A linear address here is one in the 32-bit
 * program's region, which is what it is in Win32s, whose programs are at
 * the bottom of one address space.
 *
 * A selector made for a linear address is kept - the 16-bit side may
 * hold on to what it was given - and **THE REGION IS ONE HUGE BLOCK TO
 * IT**: a run of selectors __AHINCR apart, one per 64K, made the first
 * time one is asked for and given back when the program ends. A 16-bit
 * library walks a pointer it was handed past 64K the way it walks any
 * huge pointer, by adding __AHINCR to the selector - Andromeda's 3-D
 * filter reads Photoshop's whole picture that way from one inData - so
 * tiles made one at a time, wherever the LDT had room, sent every row
 * past the first 64K somewhere else - into the plug-in's own row buffer.
 */
static uint16_t g_huge;

void w32_ut_end(void)
{
    int i;

    if (g_huge) { ldt_free(g_huge); g_huge = 0; }
    for (i = 0; i < MAX_ALIAS; i++)
        if (g_alias[i].pages) alias_drop(&g_alias[i]);
}

DWORD W16UTSelectorOffsetToLinear(DWORD fp)
{
    return fp ? to_flat(fp) : 0;
}

DWORD W16UTLinearToSelectorOffset(DWORD lin)
{
    if (!lin || lin >= W32_REGION || !w32_mem(lin, 1)) return 0;
    if (!g_huge) {
        g_huge = ldt_alloc(region_linear(), W32_REGION, 0);
        if (!g_huge) return 0;
    }
    return (DWORD)(g_huge + (lin >> 16) * 8u) << 16 | (lin & 0xFFFF);
}
