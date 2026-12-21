/*
 * nedll.c - loading an NE dynamic link library. Milestone 16.24.
 *
 * See nedll.h for what a DLL is and for why 16.19's decision not to write
 * this was right about LoadLibrary and wrong in general.
 *
 * ---------------------------------------------------------------------
 * A LIBRARY IS LOADED DURING ITS IMPORTER'S RELOCATION PASS
 *
 * which is the one structural thing about this that is not obvious.
 * `apply_relocs` is inside `ne_load`, and it is where an import becomes
 * an address - so by the time anybody could sensibly "load the
 * libraries first", the loader is already halfway through needing them.
 *
 * So `resolve()` asks for a library by name and gets it loaded on
 * demand, recursively, which is what a real loader does and is why
 * there is a depth cap: a library may import a library, and a pair that
 * import each other would otherwise not terminate.
 *
 * ---------------------------------------------------------------------
 * WHAT IS AND IS NOT IN THIS REPOSITORY
 *
 * `RECORDER.DLL` and `PBRUSH.DLL` are Microsoft's, so decision 9 keeps
 * them out of the distribution exactly as it keeps out the applications
 * that import them - the `$(wildcard)` hook in the Makefile is how
 * somebody's own lawfully held copy arrives, and `build/` is ignored.
 *
 * **The check is therefore a library of our own**, built by Open Watcom
 * and imported statically by `apitest.exe`, on the same terms the
 * vendor's runtime is used everywhere else: a format we generate
 * ourselves is a format we can be consistently wrong about, so the
 * bytes this reads were laid out by somebody else's linker.
 */

#include "task.h"
#include "nedll.h"
#include "neload.h"
#include "winexec.h"
#include "win16.h"
#include "win16kernel.h"
#include "vfs.h"
#include "kalloc.h"
#include "serial.h"
#include "ldt.h"
#include "seg.h"
#include "neres.h"
#include "win16name.h"
#include "dosfs.h"
#include "user.h"

struct dll {
    int              in_use;
    /*
     * **A LIBRARY THAT COULD NOT LOAD IS REMEMBERED AS SUCH.** Its
     * importer has one relocation record per imported entry point -
     * fourteen of them for RECORDER.EXE - and each one asks
     * independently, so without this the file is read, relocated and
     * refused fourteen times and the log says so fourteen times. Once
     * is a diagnosis; fourteen is a flood with the cause scrolled off
     * the top, which is the shape 16.4 recorded for a window procedure
     * nobody owned.
     */
    int              failed;
    int              refs;
    unsigned         users;         /* the tasks whose imports it satisfies */
    uint16_t         hinst;         /* the DGROUP selector */
    uint16_t         stand_sel;     /* or, with no DGROUP, a stand-in */
    uint8_t         *stand_mem;
    char             name[16];
    uint8_t         *image;         /* NULL when it came from a boot module */
    struct ne_module mod;
};

static struct dll g_dll[NE_DLL_MAX];
static int        g_depth;

/* ---- names ---------------------------------------------------------- */

static char upper(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
}

static char lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static int name_len(const char *s)
{
    int n = 0;
    while (s && s[n]) n++;
    return n;
}

static void name_copy(char *dst, const char *src, int max)
{
    int i = 0;

    if (max <= 0) return;
    while (src && src[i] && i < max - 1) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

/*
 * **A MODULE'S NAME IS ITS FILE'S NAME WITHOUT DIRECTORY OR EXTENSION**,
 * so a static import of MSSETUP and LoadLibrary("MSSETUP.DLL") - or
 * "C:\SETUP\MSSETUP.DLL" - are one module, and Windows handed back the
 * one already loaded. Compared whole, Office 4.2's setup got a SECOND
 * MSSETUP beside the one ACMSETUP imports, and its FindResource on the
 * copy reported a template missing as "Script or DLL has been corrupted".
 */
static int base_eq(const char *a, const char *b)
{
    const char *p;
    int i;

    for (p = a; *p; p++) if (*p == '\\' || *p == '/' || *p == ':') a = p + 1;
    for (p = b; *p; p++) if (*p == '\\' || *p == '/' || *p == ':') b = p + 1;
    for (i = 0; a[i] && a[i] != '.' && b[i] && b[i] != '.'; i++)
        if (upper(a[i]) != upper(b[i])) return 0;
    return (!a[i] || a[i] == '.') && (!b[i] || b[i] == '.');
}

static struct dll *find(const char *name)
{
    int i;

    for (i = 0; i < NE_DLL_MAX; i++)
        if ((g_dll[i].in_use || g_dll[i].failed)
            && base_eq(g_dll[i].name, name))
            return &g_dll[i];
    return NULL;
}

int ne_dll_loaded(const char *name)
{
    struct dll *d = name ? find(name) : NULL;

    return d && d->in_use;
}

int ne_dll_is_inst(uint16_t hinst)
{
    int i;

    if (!hinst) return 0;
    for (i = 0; i < NE_DLL_MAX; i++)
        if (g_dll[i].in_use && g_dll[i].hinst == hinst) return 1;
    return 0;
}

uint16_t ne_dll_hinst(const char *name)
{
    struct dll *d = name ? find(name) : NULL;

    return d && d->in_use ? d->hinst : 0;
}

/* ---- finding the file ----------------------------------------------- */

/*
 * **THE SEARCH ORDER IS THE ERA'S, AND THE FIRST ENTRY IS WHY.** Windows
 * looked in the directory the application came from before anything
 * else, which is precisely what a COMPANION library needs: RECORDER.DLL
 * is not a system component, it is one half of Recorder and it sits
 * beside it.
 *
 * A boot module comes first here because a machine with no disk has
 * nothing else - the same arrangement 12.21 made for the dynamic linker's
 * interpreter, and for the same reason.
 */
static const char *DIRS[] = {
    "",                     /* the current directory, which ne_run sets */
    "*\\SYSTEM\\",           /* a leading * is the Windows directory */
    "*\\",
    "C:\\",
};

/*
 * The whole file. **A RELATIVE NAME IS RESOLVED AGAINST THE CURRENT
 * DIRECTORY FIRST**: the VFS needs a drive letter, so the first entry of
 * DIRS - the empty prefix that means "here" - had never found anything,
 * and every companion library so far had been a boot module. Office
 * 4.2's ACMSETUP.EXE is the first whose libraries are only on a disk.
 *
 * And it reads the whole file rather than the first 256K, which was a
 * size chosen when the largest library here was RECORDER.DLL; Office's
 * are larger. Size is not a constraint on this project.
 */
static uint8_t *read_file(const char *path, uint32_t *size)
{
    char joined[VFS_MAX_PATH];

    return vfs_read_all(dos_resolve(path, joined, (int)sizeof(joined)),
                        16u * 1024 * 1024, size, 1);
}

/*
 * The image, and whether it has to be freed afterwards. A boot module's
 * image belongs to GRUB and must not be; one read off a volume is ours.
 */
/*
 * **AN EXTENSION THE CALLER SPELLED IS PART OF THE FILENAME**, which is
 * 17.6's finding and had been wrong since this file was written. A
 * static import names a MODULE - `RECORDER`, with no extension - so
 * appending `.DLL` is right for every caller 16.24 had. `LoadLibrary`
 * is handed a FILENAME, and the one name in 16.19's own measurement of
 * what it gets passed that carries an extension of its own is
 * `main.cpl`: stripped to `MAIN` and given a `.DLL` back, it was looked
 * for as a file nobody has. Nothing could notice until there was a
 * `.CPL` to find.
 *
 * So the extension is appended only when the spelling has none.
 */
static int has_ext(const char *s)
{
    int i;

    for (i = 0; s[i]; i++)
        if (s[i] == '.') return 1;
    return 0;
}

/* The full path of the last library read off a disk, which is what its
   GetModuleFileName answers - MSSETUP.DLL refuses to start if it is told
   anything less than a full path. */
static char g_dll_path[VFS_MAX_PATH];

/* The directory of the program WinExec is loading, with its trailing
   backslash, or empty - see the fourth step of dll_image. */
static char g_task_dir[VFS_MAX_PATH];
/* The file LoadLibrary was handed by its full path, tried before the
   search: Acrobat loads its plug-ins out of a folder of their own. */
static char g_dll_explicit[VFS_MAX_PATH];

/* How deep inside a library's entry point the loader is: InitTask asks,
   because a library is not a task (win16kernel.c). */
static int g_lib_entry;
int ne_dll_in_entry(void) { return g_lib_entry > 0; }

void ne_dll_task_dir(const char *path, char *saved, int max)
{
    int i, slash = -1;

    if (saved) name_copy(saved, g_task_dir, max);
    g_task_dir[0] = 0;
    if (!path) return;
    for (i = 0; path[i] && i < (int)sizeof(g_task_dir) - 1; i++) {
        g_task_dir[i] = path[i];
        if (path[i] == '\\') slash = i;
    }
    g_task_dir[slash + 1] = 0;
}

static const uint8_t *dll_image(const char *name, uint32_t *size,
                                uint8_t **owned)
{
    char file[VFS_MAX_PATH];
    const uint8_t *img;
    int i, d, add = !has_ext(name);

    *owned = NULL;

    /* The path names the library it was given for and nothing it imports:
       taken once, so the imports loaded while this one is relocated are
       searched for by their own names. Left set, PSUT16.DLL's import of
       WIN32S16 was read from PSUT16.DLL again. */
    if (g_dll_explicit[0]) {
        uint8_t *buf;

        name_copy(file, g_dll_explicit, (int)sizeof(file));
        g_dll_explicit[0] = 0;
        buf = read_file(file, size);
        if (buf) {
            name_copy(g_dll_path, file, (int)sizeof(g_dll_path));
            kprintf("dll: \"%s\" from %s, as its caller named it\n", name,
                    g_dll_path);
            *owned = buf;
            return buf;
        }
    }

    /* A boot module, named the way the ISO names them. */
    {
        int n = name_len(name);

        for (i = 0; i < n && i < (int)sizeof(file) - 5; i++)
            file[i] = lower(name[i]);
        file[i] = 0;
        if (add) {
            const char *ext = ".dll";
            int j;
            for (j = 0; ext[j]; j++) file[i + j] = ext[j];
            file[i + 4] = 0;
        }
        img = mod_image(file, size);
        if (img) return img;
    }

    for (d = 0; d < (int)(sizeof(DIRS) / sizeof(DIRS[0])); d++) {
        int n = 0, j;
        uint8_t *buf;
        const char *pre = DIRS[d];

        if (*pre == '*') {
            const char *sys = vfs_system_dir();
            for (j = 0; sys[j] && n < (int)sizeof(file) - 6; j++)
                file[n++] = sys[j];
            pre++;
        }
        for (j = 0; pre[j] && n < (int)sizeof(file) - 6; j++)
            file[n++] = pre[j];
        for (j = 0; name[j] && n < (int)sizeof(file) - 6; j++)
            file[n++] = upper(name[j]);
        if (add) {
            const char *ext = ".DLL";
            for (j = 0; ext[j]; j++) file[n++] = ext[j];
        }
        file[n] = 0;

        buf = read_file(file, size);
        if (buf) {
            const char *full = dos_resolve(file, g_dll_path,
                                           (int)sizeof(g_dll_path));
            if (full != g_dll_path)
                name_copy(g_dll_path, full, (int)sizeof(g_dll_path));
            kprintf("dll: \"%s\" from %s\n", name, g_dll_path);
            *owned = buf;
            return buf;
        }
    }

    /*
     * **THE DIRECTORY OF THE PROGRAM BEING LOADED**, which 3.1's
     * LoadLibrary searched fourth, after the current, Windows and system
     * directories. WWINTL.DLL sits beside WINWORD.EXE and nowhere else,
     * and while Word is being relocated the RUNNING task is whoever
     * started it - so this is what WinExec says it is loading, not the
     * caller below.
     */
    if (g_task_dir[0]) {
        int n = 0, j;
        uint8_t *buf;

        for (j = 0; g_task_dir[j] && n < (int)sizeof(file) - 1; j++)
            file[n++] = g_task_dir[j];
        for (j = 0; name[j] && n < (int)sizeof(file) - 6; j++)
            file[n++] = upper(name[j]);
        if (add) {
            const char *ext = ".DLL";
            for (j = 0; ext[j]; j++) file[n++] = ext[j];
        }
        file[n] = 0;
        buf = read_file(file, size);
        if (buf) {
            name_copy(g_dll_path, file, (int)sizeof(g_dll_path));
            kprintf("dll: \"%s\" from %s, beside its program\n",
                    name, g_dll_path);
            *owned = buf;
            return buf;
        }
    }

    /*
     * **AND THE DIRECTORY THE CALLER CAME FROM**, which Windows searched
     * as the directory of the running program. Office 4.2's setup loads
     * its PowerPoint library from its temporary directory long after it
     * has changed to another one, and the module asking - MSSETUP.DLL,
     * from that same directory - is what still knows where it is.
     */
    {
        struct win16_ctx c;
        const char *mp;
        int n = 0, j, slash = -1;
        uint8_t *buf;

        if (win16_context(&c) && c.ds && (mp = w16_module_path(c.ds))[0]) {
            for (j = 0; mp[j] && j < (int)sizeof(file) - 1; j++)
                if (mp[j] == '\\') slash = j;
            if (slash > 0) {
                for (j = 0; j <= slash; j++) file[n++] = mp[j];
                for (j = 0; name[j] && n < (int)sizeof(file) - 6; j++)
                    file[n++] = upper(name[j]);
                if (add) {
                    const char *ext = ".DLL";
                    for (j = 0; ext[j]; j++) file[n++] = ext[j];
                }
                file[n] = 0;
                buf = read_file(file, size);
                if (buf) {
                    name_copy(g_dll_path, file, (int)sizeof(g_dll_path));
                    kprintf("dll: \"%s\" from %s, beside its caller\n",
                            name, g_dll_path);
                    *owned = buf;
                    return buf;
                }
            }
        }
    }

    return NULL;
}

/* ---- loading -------------------------------------------------------- */

static struct dll *load(const char *name)
{
    const uint8_t *image;
    uint8_t *owned = NULL;
    uint32_t size = 0;
    struct dll *d = NULL;
    int before;
    int i;
    char path[VFS_MAX_PATH];

    if (g_depth >= NE_DLL_DEPTH) {
        kprintf("dll: \"%s\" is more than %d libraries deep\n",
                name, NE_DLL_DEPTH);
        return NULL;
    }

    for (i = 0; i < NE_DLL_MAX; i++)
        if (!g_dll[i].in_use && !g_dll[i].failed) { d = &g_dll[i]; break; }
    /*
     * **AND A FAILURE REMEMBERED GIVES WAY TO A LIBRARY THAT LOADS.**
     * Photoshop 3 offers every plug-in in its folder to LoadLibrary, and
     * its 32-bit ones are NE files to nobody - so they filled the table
     * as remembered failures, and KPT20HUB.DLL, which Kai's Power Tools
     * loads when its filter is chosen, found no room. Forgetting one
     * costs at most its being tried again.
     */
    for (i = 0; !d && i < NE_DLL_MAX; i++)
        if (!g_dll[i].in_use && g_dll[i].failed) {
            d = &g_dll[i];
            d->failed = 0;
        }
    if (!d) {
        kprintf("dll: %d libraries loaded, no room for \"%s\"\n",
                NE_DLL_MAX, name);
        return NULL;
    }

    image = dll_image(name, &size, &owned);
    if (!image) return NULL;

    /*
     * **WHERE IT CAME FROM IS KEPT BEFORE ITS IMPORTS ARE LOADED**,
     * because loading one finds a file of its own and writes the same
     * buffer. Gallery Effects' samplers import MSVIDEO.DLL, which lives
     * in the system directory, and were told by GetModuleFileName that
     * they lived there too - so each looked for its help and wrote its
     * settings beside MSVIDEO rather than beside itself.
     */
    name_copy(path, g_dll_path, (int)sizeof(path));

    /*
     * **THE SLOT IS TAKEN BEFORE THE LOAD, NOT AFTER.** A library that
     * imports from itself - or from one that imports back - would
     * otherwise be loaded twice and get two sets of selectors, and the
     * second copy's globals would be the ones nobody's code writes to.
     * The depth cap is what stops a genuine cycle; this is what stops
     * an ordinary diamond duplicating.
     */
    d->in_use  = 1;
    d->refs    = 0;
    d->users   = task_cur() ? 1u << (task_cur() - 1) : 0;
    d->image   = owned;
    name_copy(d->name, name, (int)sizeof(d->name));

    /*
     * **THE TALLY IS NOT RESET, AND THAT IS DELIBERATE.** The importer's
     * load is already counting what it could not resolve, and a library
     * this one needs is part of the same question: "recorder.exe cannot
     * start because RECORDER.DLL wants something we do not have" is the
     * true report, and resetting here would throw the first half of it
     * away. What is taken is the DIFFERENCE, which is what says whether
     * THIS library is the one that came up short.
     */
    before = win16_missing_count();

    g_depth++;
    i = ne_load(&d->mod, image, size);
    g_depth--;

    if (i != 0) {
        kprintf("dll: \"%s\" would not load\n", name);
        d->in_use = 0;
        d->failed = 1;
        if (owned) kfree(owned);
        d->image = NULL;
        return NULL;
    }

    if (owned && d->mod.dgroup >= 1 && d->mod.dgroup <= d->mod.nsegments)
        w16_module_name(d->mod.seg[d->mod.dgroup - 1].sel, path);

    if (owned && ne_selfload(&d->mod, path) != 0) {
        kprintf("dll: \"%s\" loaded itself and failed\n", name);
        ne_unload(&d->mod);
        d->in_use = 0;
        d->failed = 1;
        kfree(owned);
        d->image = NULL;
        return NULL;
    }

    if (!d->mod.is_dll) {
        /*
         * A file with the right name that is an APPLICATION is not a
         * library, and running its entry point would start a second
         * task inside the loader. Refused by what the header says
         * rather than by what the file is called.
         */
        kprintf("dll: \"%s\" is an application, not a library\n", name);
        ne_unload(&d->mod);
        d->in_use = 0;
        d->failed = 1;
        if (owned) kfree(owned);
        d->image = NULL;
        return NULL;
    }

    /*
     * **A LIBRARY ONE ENTRY POINT SHORT IS NOT ENTERED**, which is the
     * rule the boot loop and WinExec have both followed since 16.1 and
     * this had to learn separately: a segment with an unwritten fixup in
     * it is a far call to nothing.
     *
     * It matters more here than for an application, because the first
     * thing that happens to a library is that the loader calls INTO it -
     * so an unresolved import in LibMain's own segment is a fault
     * during the load, inside a module nobody has run yet, and the
     * report is worth a great deal more than the crash. RECORDER.DLL is
     * exactly that: two of segment 2's relocations are unresolved and
     * segment 2 is where LibMain lives.
     */
    if (win16_missing_count() > before) {
        kprintf("dll: \"%s\" not entered, %d entry point(s) short\n",
                name, win16_missing_count() - before);
        ne_unload(&d->mod);
        d->in_use = 0;
        d->failed = 1;
        if (owned) kfree(owned);
        d->image = NULL;
        return NULL;
    }

    d->hinst = (d->mod.dgroup >= 1 && d->mod.dgroup <= d->mod.nsegments)
             ? d->mod.seg[d->mod.dgroup - 1].sel : 0;

    /*
     * **A LIBRARY WITH CODE AND NO DGROUP STILL HAS A HANDLE**, December
     * 2026. The Visual Basic 3 runtime is NOAUTODATA - it runs on the data
     * segment of the VB program calling it - so it had an instance of
     * nought, and GetModuleHandle("VBRUN300") answered nought for a
     * library it had just loaded. Every VB3 program asks exactly that
     * before anything else and quits on the answer. In Windows such a
     * library's handle was its module handle; here it is a stand-in
     * selector, as a resources-only library's is, keyed to its name and
     * its resources.
     */
    if (!d->hinst && !d->mod.stub_sel) {
        d->stand_mem = (uint8_t *)kalloc_low(16);
        d->stand_sel = d->stand_mem
                     ? ldt_alloc(seg_linear(d->stand_mem), 16, 0) : 0;
        if (d->stand_sel) {
            d->hinst = d->stand_sel;
            w16_module_name(d->hinst, owned ? path : d->mod.name);
            ne_res_register(d->hinst, d->mod.image, d->mod.size, d->mod.hdr);
        }
    }

    /* Resources only: the loader's stand-in is the instance, and there
       is no LibMain to call. */
    if (d->mod.stub_sel) {
        d->hinst = d->mod.stub_sel;
        if (owned) w16_module_name(d->hinst, path);
        kprintf("dll: \"%s\" loaded, resources only, instance 0x%04x\n",
                name, (uint32_t)d->hinst);
        return d;
    }

    /*
     * **A LIBRARY'S ENTRY POINT IS NOT A PASCAL FUNCTION**, which was
     * measured rather than assumed - by disassembling RECORDER.DLL's,
     * the method 16.17 used for `INT 2Fh` and 16.14 for SetDIBitsToDevice,
     * and it took one command:
     *
     *     0:  inc bp; push bp; mov bp,sp; push ds; push si; push di
     *     7:  xor ax,ax
     *     9:  jcxz 0x17            <- the heap size is in CX
     *     b:  push ds; push ax; push cx
     *     e:  call far [LocalInit]
     *    ...
     *    2e:  retf                 <- and no immediate, so nothing
     *                                 was passed on the stack at all
     *
     * So the arguments arrive in REGISTERS: DI the instance, DS the
     * data segment, CX the heap size, ES:SI the command line. A version
     * that pushed four PASCAL arguments leaves them on the stack unread
     * and hands the library whatever CX happened to hold - which is a
     * LocalInit over a range nobody chose. That is what the first
     * version of this did, and it returned 1 by luck.
     *
     * The stack is the kernel's own scratch, which is exactly what
     * `win16_call` is for: a library has none of its own and runs on
     * whichever one its caller is standing on.
     */
    {
        DWORD r;

        win16_enter_regs(d->mod.heap, d->hinst, 0, 0);
        g_lib_entry++;
        r = win16_call_ds(((DWORD)d->mod.cs << 16) | d->mod.ip,
                          d->stand_sel ? 0 : d->hinst, 0, 0);
        g_lib_entry--;
        win16_enter_regs(0, 0, 0, 0);

        /*
         * **A LibMain THAT ANSWERS ZERO HAS REFUSED TO INITIALISE**, and
         * that is a refusal to honour rather than a value to ignore: a
         * library that could not set itself up is one whose exported
         * functions must not be called.
         */
        if ((r & 0xFFFF) == 0) {
            kprintf("dll: \"%s\" LibMain returned 0, not loaded\n", name);
            ne_unload(&d->mod);
            d->in_use = 0;
            d->failed = 1;
            if (owned) kfree(owned);
            d->image = NULL;
            return NULL;
        }
        kprintf("dll: \"%s\" loaded, instance 0x%04x, LibMain %u\n",
                name, (uint32_t)d->hinst, (uint32_t)(r & 0xFFFF));
    }

    return d;
}

static struct dll *get(const char *name)
{
    struct dll *d;

    if (!name || !name[0]) return NULL;
    d = find(name);
    if (d) {
        if (!d->in_use) return NULL;      /* remembered, and remembered bad */
        if (task_cur()) d->users |= 1u << (task_cur() - 1);
        return d;
    }
    return load(name);
}

/* ---- resolving an import against one --------------------------------- */

DWORD ne_dll_by_ordinal(const char *module, int ordinal)
{
    struct dll *d = get(module);

    if (!d) return 0;
    return ne_entry_addr(&d->mod, (uint16_t)ordinal);
}

DWORD ne_dll_by_name(const char *module, const char *name)
{
    struct dll *d = get(module);
    uint16_t ord;

    if (!d) return 0;
    ord = ne_export_ordinal(&d->mod, name);
    if (!ord) return 0;
    return ne_entry_addr(&d->mod, ord);
}

/* ---- LoadLibrary ----------------------------------------------------- */

uint16_t ne_dll_load(const char *name)
{
    struct dll *d = get(name);

    if (!d) return 0;
    d->refs++;
    return d->hinst;
}

/* The same, for a caller that named the file by a path with a folder in
   it: that file is tried first, and the search is the fallback. */
uint16_t ne_dll_load_path(const char *name, const char *path)
{
    uint16_t h;

    name_copy(g_dll_explicit, path, (int)sizeof(g_dll_explicit));
    h = ne_dll_load(name);
    g_dll_explicit[0] = 0;
    return h;
}

/*
 * **AN EXPORT OF A LOADED LIBRARY, BY NAME.** 17.6, and it is two calls
 * that already existed joined by one lookup: `ne_export_ordinal` reads
 * the module's own resident and non-resident name tables - which 16.24
 * wrote because a library's exports may be in either - and
 * `ne_entry_addr` turns the ordinal that gives into a far address
 * through the entry table 16.3 walks.
 *
 * What was missing is this: `GetProcAddress` resolved against the
 * modules BUILT INTO this kernel and had no route into a file at all.
 * Nothing had asked, because 16.24's two libraries are imported
 * STATICALLY - the loader resolves those, by ordinal, during the
 * importer's own relocation pass. **A `.CPL` is the first thing here
 * whose entry point is found by NAME at run time**, which is what
 * CONTROL.EXE's own `GetProcAddress(h, "CPlApplet")` asks for.
 */
DWORD ne_dll_proc(uint16_t hinst, const char *name)
{
    int i;

    if (!name || !name[0]) return 0;

    for (i = 0; i < NE_DLL_MAX; i++) {
        uint16_t ord;

        if (!g_dll[i].in_use || g_dll[i].hinst != hinst) continue;

        ord = ne_export_ordinal(&g_dll[i].mod, name);
        if (!ord) {
            kprintf("dll: \"%s\" exports no \"%s\"\n", g_dll[i].name, name);
            return 0;
        }
        return ne_entry_addr(&g_dll[i].mod, ord);
    }
    return 0;
}

/* The same by ordinal: GetProcAddress with a MAKEINTRESOURCE, and a
   self-loading module's loader resolving what it imports. */
DWORD ne_dll_proc_ord(uint16_t hinst, int ord)
{
    int i;

    for (i = 0; i < NE_DLL_MAX; i++)
        if (g_dll[i].in_use && g_dll[i].hinst == hinst)
            return ne_entry_addr(&g_dll[i].mod, (uint16_t)ord);
    return 0;
}

void ne_dll_free(uint16_t hinst)
{
    int i;

    for (i = 0; i < NE_DLL_MAX; i++) {
        if (!g_dll[i].in_use || g_dll[i].hinst != hinst) continue;
        if (g_dll[i].refs > 0) g_dll[i].refs--;
        return;
    }
}

/* ---- giving them back ------------------------------------------------ */

/*
 * **A LIBRARY OUTLIVES NOTHING HERE, AND THE COUNT IS WHY IT IS STILL
 * COUNTED.** One task runs at a time, so a library loaded to satisfy a
 * task's imports has exactly one user and goes when that task does -
 * which is the countdown rule applied where the slots are, eight of
 * them and one boot able to load several.
 *
 * The reference count is not decoration: the moment two tasks can run,
 * a library shared between them must not be unloaded by whichever
 * finishes first, and that is a change to this function rather than a
 * change to the design.
 */
int ne_dll_task_ended(int task)
{
    int i, n = 0;

    for (i = 0; i < NE_DLL_MAX; i++) {
        struct dll *d = &g_dll[i];

        if (!d->in_use) continue;
        if (task) d->users &= ~(1u << (task - 1));
        if (d->users) continue;         /* another task still imports it */
        if (d->refs > 0) continue;      /* somebody called LoadLibrary */

        win_module_gone(d->hinst);      /* the classes it registered */
        if (d->stand_sel) {
            ne_res_release(d->stand_sel);
            w16_module_gone(d->stand_sel);
            ldt_free(d->stand_sel);
            kfree(d->stand_mem);
            d->stand_sel = 0;
            d->stand_mem = NULL;
        }
        ne_unload(&d->mod);
        if (d->image) kfree(d->image);
        d->in_use = 0;
        d->image = NULL;
        n++;
    }
    return n;
}
