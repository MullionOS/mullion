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
 * Making a flat pointer into a 16:16 one is a selector on the region at
 * that address, 64K or to the region's end, given back after the call.
 * Making a 16:16 pointer flat is the selector's base and the offset, which
 * has to land inside the region - a 16-bit library handing the 32-bit side
 * memory of its own is something Win32s could not translate either.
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

struct sels { uint16_t s[MAX_XLAT + 1]; int n; };

static DWORD to16(struct sels *t, uint32_t flat)
{
    uint32_t room = 0x10000;
    uint16_t sel;

    if (!flat || t->n == MAX_XLAT + 1 || !w32_mem(flat, 1)) return 0;
    while (room > 1 && !w32_mem(flat, room)) room >>= 1;
    sel = ldt_alloc(region_linear() + flat, room, 0);
    if (!sel) return 0;
    t->s[t->n++] = sel;
    return (DWORD)sel << 16;
}

static void free_sels(struct sels *t)
{
    while (t->n) ldt_free(t->s[--t->n]);
}

static uint32_t to_flat(DWORD fp)
{
    uint32_t lin, base = region_linear();

    if (!fp) return 0;
    lin = ldt_base((uint16_t)(fp >> 16)) + (fp & 0xFFFF);
    if (lin < base || !w32_mem(lin - base, 1)) {
        kprintf("w32: a 16:16 pointer %08x outside the program's memory\n", fp);
        return 0;
    }
    return lin - base;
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
        struct sels t;
        WORD args[4];
        DWORD r, buf;

        if (!init16 || !cb) { ne_dll_free(u->lib); return w32_set_error(127), 0; }
        t.n = 0;
        buf = to16(&t, a[6]);
        args[0] = (WORD)(cb >> 16); args[1] = (WORD)cb;
        args[2] = (WORD)(buf >> 16); args[3] = (WORD)buf;
        g_cur = g_nut;
        r = win16_call(init16, args, 4);
        g_cur = -1;
        free_sels(&t);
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
static int xlat_to16(uint32_t list, struct sels *t, uint32_t *where, uint32_t *old)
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
        wr32(p, to16(t, old[n]));
        n++;
    }
    return n;
}

uint32_t w32_ut_call(uint32_t index, const uint32_t *a)
{
    int k = (int)(index - UT_INDEX), n, i, outer = g_cur;
    uint32_t where[MAX_XLAT], old[MAX_XLAT];
    struct sels t;
    WORD args[4];
    DWORD r, buf;

    if (k < 0 || k >= g_nut || !g_ut[k].lib) return 0;
    t.n = 0;
    buf = to16(&t, a[0]);
    n = xlat_to16(a[2], &t, where, old);
    args[0] = (WORD)(buf >> 16); args[1] = (WORD)buf;
    args[2] = (WORD)(a[1] >> 16); args[3] = (WORD)a[1];
    g_cur = k;
    r = win16_call(g_ut[k].proc16, args, 4);
    g_cur = outer;
    for (i = 0; i < n; i++) {
        uint8_t *p = (uint8_t *)w32_mem(where[i], 4);
        if (p) wr32(p, old[i]);
    }
    free_sels(&t);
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
 * hold on to what it was given - on the region's own 64K tiles, so one
 * selector serves every address in a tile and they are few: as many as
 * the region has tiles, given back when the program ends.
 */
#define TILES 256
static uint16_t g_tile[TILES];

void w32_ut_end(void)
{
    int i;

    for (i = 0; i < TILES; i++)
        if (g_tile[i]) { ldt_free(g_tile[i]); g_tile[i] = 0; }
}

DWORD W16UTSelectorOffsetToLinear(DWORD fp)
{
    return fp ? to_flat(fp) : 0;
}

DWORD W16UTLinearToSelectorOffset(DWORD lin)
{
    uint32_t t = lin >> 16, room = 0x10000;

    if (!lin || t >= TILES || !w32_mem(lin, 1)) return 0;
    if (!g_tile[t]) {
        while (room > 1 && !w32_mem(t << 16, room)) room >>= 1;
        g_tile[t] = ldt_alloc(region_linear() + (t << 16), room, 0);
        if (!g_tile[t]) return 0;
    }
    return (DWORD)g_tile[t] << 16 | (lin & 0xFFFF);
}
