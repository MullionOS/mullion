/*
 * shellexec.c - ShellExecute, FindExecutable and the two icon extractors.
 *
 * Milestone 16.36. **ShellExecute IS THE MOST-WANTED ENTRY POINT THIS
 * KERNEL DID NOT ANSWER** - six of the 245 binaries in the distribution
 * import it and three of those are among the twenty-four desktop
 * applications, which after 16.35 is the joint top of the missing list.
 * PACKAGER.EXE is the application it gets running; PROGMAN and WINFILE
 * want it too, and so does this project's own File Manager the day it
 * grows a way to open a document.
 *
 * **IT IS THE REGISTRY PLUS WinExec AND ALMOST NOTHING ELSE**, which is
 * only true because 16.23 built the first and 16.7 built the second. What
 * is left is the lookup - an extension to a class, a class to a command -
 * and the substitution of the filename into the command's `%1`.
 *
 * **THE RETURN VALUE IS SHARED WITH WinExec, AND THAT IS NOT A
 * COINCIDENCE**: above 32 means it started and 32 or below is an error
 * code, and the small codes ARE WinExec's - 2 for a file that is not
 * there, 11 for one that is not a program. The vendor's own 3.x
 * `shellapi.h` adds only six of its own, numbered 26 to 31, which is
 * what says the rest were meant to be read as WinExec's.
 *
 * PACKAGER's own call site is what settles that reading rather than the
 * documentation: it compares the result against 32, and then tests for
 * **31** specifically and puts up a different message for it. So
 * SE_ERR_NOASSOC is the one failure a 1993 program distinguished, and it
 * is exactly the failure a machine with an empty registry produces.
 */

#include "shellexec.h"
#include "registry.h"
#include "winexec.h"
#include "icon.h"
#include "neres.h"
#include "vfs.h"
#include "kalloc.h"
#include "dosfs.h"
#include "serial.h"
#include "profile.h"
#include "win16kernel.h"

/* ------------------------------------------------------------------ */
/* The association lookup                                             */
/* ------------------------------------------------------------------ */

static int is_sep(char c) { return c == '\\' || c == '/' || c == ':'; }

/* The extension including its dot, or NULL. A name with no dot after
   the last separator has none - "C:\WIN311\README" rather than a file
   called "README" in a directory called "WIN311.OLD". */
static const char *ext_of(const char *path)
{
    const char *dot = NULL;
    int i;

    if (!path) return NULL;
    for (i = 0; path[i]; i++) {
        if (is_sep(path[i])) dot = NULL;
        else if (path[i] == '.') dot = path + i;
    }
    return dot;
}

static void strlcpy_(char *dst, const char *src, int max)
{
    int i;

    if (max <= 0) return;
    for (i = 0; i < max - 1 && src && src[i]; i++) dst[i] = src[i];
    dst[i] = 0;
}

/*
 * **AND WHERE THE DATABASE HAS NOTHING, WIN.INI's [Extensions]**, which
 * is where 3.1 kept most associations and where its ShellExecute looked
 * next: "txt=notepad.exe ^.txt", the caret standing for the file's name
 * without its extension. Ours did not look, so a .TXT that File Manager
 * drew as a document was "not associated" when it was opened. The word
 * holding the caret becomes %1, which build_cmdline fills in. Only for
 * opening: [Extensions] has no verbs.
 */
static int is_blank(char c) { return c == ' ' || c == '\t'; }

static int extensions_command(const char *e, const char *verb,
                              char *out, int max)
{
    char line[128];
    int i, n = 0, w;

    if (verb && verb[0] && !(verb[0] == 'o' && verb[1] == 'p')) return 0;
    if (!e || !e[0] || !e[1]) return 0;
    profile_get(w16_win_ini(), "Extensions", e + 1, "", line,
                (int)sizeof line);
    if (!line[0]) return 0;
    for (i = 0; line[i] && n < max - 3; ) {
        if (is_blank(line[i])) { out[n++] = line[i++]; continue; }
        for (w = i; line[w] && !is_blank(line[w]); w++)
            if (line[w] == '^') break;
        if (line[w] == '^') {
            out[n++] = '%';
            out[n++] = '1';
            while (line[i] && !is_blank(line[i])) i++;
            continue;
        }
        while (line[i] && !is_blank(line[i]) && n < max - 1)
            out[n++] = line[i++];
    }
    out[n] = 0;
    kprintf("shell: \"%s\" opens through [Extensions]: %s\n", e, out);
    return n > 0;
}

/*
 * **THE LOOKUP IS TWO KEYS AND THE FIRST ONE IS THE EXTENSION.** `.BMP`
 * holds the class name and `<class>\shell\open\command` holds the
 * command line, which is the pair 16.23 measured out of the shipped
 * binaries' own data segments rather than reading off the SDK.
 *
 * A verb other than "open" is looked up the same way, because the path
 * has the verb in it: `<class>\shell\print\command` is how a program
 * asks for the printing command. PACKAGER passes a NULL verb, which
 * means "open".
 */
int shell_find_command(const char *file, const char *verb,
                       char *out, int max)
{
    const char *e = ext_of(file);
    char cls[REG_VALUE_MAX];
    char key[REG_PATH_MAX];
    int n;

    if (out && max > 0) out[0] = 0;
    if (!e || !out || max <= 0) return 0;

    /*
     * **A REFUSAL THAT SAYS NOTHING COSTS A DAY**, which is 16.33's
     * lesson about GlobalReAlloc: "nothing is associated" is what a
     * program reports, and which of the two keys was missing is what
     * somebody reading the log needs. They are different problems - an
     * extension nobody registered, or a class with no open command.
     */
    if (reg_get(e, cls, (int)sizeof cls) < 0 || !cls[0]) {
        if (extensions_command(e, verb, out, max)) return 1;
        kprintf("shell: no class registered for \"%s\"\n", e);
        return 0;
    }

    if (!verb || !verb[0]) verb = "open";

    /* Built rather than concatenated in place, so a class name longer
       than the buffer is refused rather than truncated into a key that
       names something else. */
    n = 0;
    {
        const char *parts[4];
        int i;

        parts[0] = cls;
        parts[1] = "\\shell\\";
        parts[2] = verb;
        parts[3] = "\\command";
        for (i = 0; i < 4; i++) {
            int j;

            for (j = 0; parts[i][j]; j++) {
                if (n >= (int)sizeof key - 1) return 0;
                key[n++] = parts[i][j];
            }
        }
        key[n] = 0;
    }

    if (reg_get(key, out, max) < 0 || !out[0]) {
        out[0] = 0;
        if (extensions_command(e, verb, out, max)) return 1;
        kprintf("shell: \"%s\" is registered as \"%s\" and \"%s\" has no "
                "command\n", e, cls, key);
        return 0;
    }
    return 1;
}

/*
 * **`%1` IS WHERE THE FILENAME GOES, AND A COMMAND WITH NO `%1` GETS IT
 * APPENDED.** That is what the era's shells did and what makes an
 * association usable either way: `pbrush.exe %1` and `notepad.exe` both
 * end up starting the program on the file.
 *
 * Any extra parameters the caller supplied follow, which is how
 * PACKAGER passes a command line of its own through an association.
 */
static int build_cmdline(const char *cmd, const char *file,
                         const char *params, char *out, int max)
{
    int n = 0, i, subst = 0;

#define PUT(c) do { if (n >= max - 1) return 0; out[n++] = (c); } while (0)
#define PUTS(s) do { const char *p_ = (s); \
                     while (p_ && *p_) PUT(*p_++); } while (0)

    for (i = 0; cmd[i]; i++) {
        if (cmd[i] == '%' && cmd[i + 1] == '1') {
            PUTS(file);
            subst = 1;
            i++;
        } else {
            PUT(cmd[i]);
        }
    }

    if (!subst && file && file[0]) { PUT(' '); PUTS(file); }
    if (params && params[0])       { PUT(' '); PUTS(params); }

    out[n] = 0;
    return 1;
#undef PUTS
#undef PUT
}

/*
 * **ShellExecute WITH A PROGRAM AS ITS FILE STARTS IT DIRECTLY**, which
 * is not a shortcut: `open` on an executable means run it, and every
 * shell of the era did exactly that rather than looking for an `.EXE`
 * association. So the extension is tested first, and only a file that
 * is not itself a program goes to the registry.
 */
static int is_program(const char *file)
{
    const char *e = ext_of(file);
    char c1, c2, c3;

    if (!e || !e[1] || !e[2] || !e[3] || e[4]) return 0;
    c1 = e[1]; c2 = e[2]; c3 = e[3];
    if (c1 >= 'a' && c1 <= 'z') c1 = (char)(c1 - 32);
    if (c2 >= 'a' && c2 <= 'z') c2 = (char)(c2 - 32);
    if (c3 >= 'a' && c3 <= 'z') c3 = (char)(c3 - 32);

    if (c1 == 'E' && c2 == 'X' && c3 == 'E') return 1;
    if (c1 == 'C' && c2 == 'O' && c3 == 'M') return 1;
    if (c1 == 'B' && c2 == 'A' && c3 == 'T') return 1;
    if (c1 == 'P' && c2 == 'I' && c3 == 'F') return 1;
    return 0;
}

/*
 * **A WINDOWS APPLICATION IS A PROGRAM WHATEVER IT IS CALLED.** Office
 * Manager starts PowerPoint by ShellExecuting the server path PowerPoint
 * registered, `c:\msoffice\powerpnt\PowerPnt.dll` - which is an NE
 * application in a file named like a library - and our extension test
 * sent it to the registry, found nothing associated with .DLL, and Office
 * Manager said it could not find POWERPNT.EXE. So a file with no
 * association is opened and asked: an NE header whose module is not a
 * library is a program, and is run.
 */
static int is_ne_application(const char *file)
{
    char resolved[VFS_MAX_PATH];
    struct vfs_file *f;
    uint8_t h[64];
    uint32_t lfanew;
    int ok = 0;

    if (vfs_open(dos_resolve(file, resolved, (int)sizeof resolved), &f) != 0
        || !f) return 0;
    if (vfs_read(f, h, 64) == 64 && h[0] == 'M' && h[1] == 'Z') {
        lfanew = (uint32_t)h[0x3C] | ((uint32_t)h[0x3D] << 8)
               | ((uint32_t)h[0x3E] << 16) | ((uint32_t)h[0x3F] << 24);
        if (lfanew && vfs_seek(f, (int32_t)lfanew, 0) >= 0
            && vfs_read(f, h, 16) == 16 && h[0] == 'N' && h[1] == 'E'
            && !(h[0x0D] & 0x80))
            ok = 1;
    }
    vfs_close(f);
    return ok;
}

WORD ShellExecuteA(HWND hwnd, const char *op, const char *file,
                   const char *params, const char *dir, int show)
{
    char cmd[REG_VALUE_MAX];
    char line[REG_VALUE_MAX + 96];

    (void)hwnd;
    (void)dir;                  /* see the note in shellexec.h */

    if (!file || !file[0]) return 2;             /* no such file */

    if (is_program(file)) {
        if (!build_cmdline(file, "", params, line, (int)sizeof line))
            return 8;                            /* no room: out of memory */
        return (WORD)WinExec(line, show);
    }

    if (!shell_find_command(file, op, cmd, (int)sizeof cmd)) {
        if (is_ne_application(file)) {
            if (!build_cmdline(file, "", params, line, (int)sizeof line))
                return 8;
            kprintf("shell: \"%s\" is a Windows application, started\n",
                    file);
            return (WORD)WinExec(line, show);
        }
        kprintf("shell: nothing is associated with \"%s\"\n", file);
        return SE_ERR_NOASSOC;
    }

    if (!build_cmdline(cmd, file, params, line, (int)sizeof line))
        return 8;

    kprintf("shell: \"%s\" opens with \"%s\"\n", file, line);
    return (WORD)WinExec(line, show);
}

/*
 * **FindExecutable IS ShellExecute's FIRST HALF WITHOUT THE SECOND**,
 * which is the whole reason it is here rather than in a milestone of its
 * own: a program that wants to know WHICH program handles a file, and
 * not to run it, asks this. PROGMAN uses it to fill in a program item.
 *
 * What it writes back is the executable alone, so the command's
 * arguments are cut off at the first space - which is the same split
 * WinExec makes and for the same reason.
 */
WORD FindExecutableA(const char *file, const char *dir, char *result)
{
    char cmd[REG_VALUE_MAX];
    int i;

    (void)dir;
    if (result) result[0] = 0;
    if (!file || !result) return 2;

    if (is_program(file)) { strlcpy_(result, file, 128); return 33; }

    if (!shell_find_command(file, NULL, cmd, (int)sizeof cmd)) {
        if (is_ne_application(file)) { strlcpy_(result, file, 128); return 33; }
        return SE_ERR_NOASSOC;
    }

    for (i = 0; cmd[i] && cmd[i] != ' '; i++) ;
    cmd[i] = 0;
    strlcpy_(result, cmd, 128);
    return 33;
}

/* ------------------------------------------------------------------ */
/* An icon out of a file                                              */
/* ------------------------------------------------------------------ */

/*
 * **THE WHOLE FILE IS READ, WITH A CAP, AND THE CAP IS MEASURED.** A
 * resource's data can be anywhere in the image and `ne_image_res`
 * indexes a flat buffer, so there is nothing cleverer available without
 * a second reader. The largest NE in the distribution is WIN386.EXE at
 * 577,557 bytes, so a megabyte covers every file this could be pointed
 * at - and one past it is refused by name rather than read in part,
 * because a truncated image is a resource table pointing off the end.
 *
 * **AND SIXTEEN SINCE OFFICE 4.2**, whose WINWORD.EXE is 3.4 megabytes
 * and EXCEL.EXE 4.2: a Program Manager item for either came up with the
 * generic picture. Sixteen is what WinExec allows a program to be.
 */
#define ICONFILE_MAX (16u * 1024u * 1024u)

static const uint8_t *read_module(const char *path, uint32_t *out_size)
{
    struct vfs_file *f = NULL;
    struct vfs_dirent st;
    uint8_t *buf;
    uint32_t size, got = 0;

    *out_size = 0;
    if (vfs_stat(path, &st) != 0) return NULL;

    size = st.size;
    if (size < 0x40) return NULL;
    if (size > ICONFILE_MAX) {
        kprintf("shell: \"%s\" is %u bytes, past the %u this reads\n",
                path, size, ICONFILE_MAX);
        return NULL;
    }

    if (vfs_open(path, &f) != 0 || !f) return NULL;

    buf = (uint8_t *)kalloc(size);
    if (!buf) { vfs_close(f); return NULL; }

    while (got < size) {
        int n = vfs_read(f, buf + got, size - got);

        if (n <= 0) break;
        got += (uint32_t)n;
    }
    vfs_close(f);

    if (got != size) { kfree(buf); return NULL; }
    *out_size = size;
    return buf;
}

/*
 * **nIconIndex OF -1 ASKS HOW MANY ICONS THE FILE HAS**, which is the
 * one thing about this call that cannot be guessed from its arguments -
 * and is exactly how PACKAGER.EXE uses it: it asks for the count, and
 * then loops 0..count-1 adding each icon to a list box. Both halves were
 * read out of its own code rather than out of the documentation.
 *
 * The three answers a caller checks for are all small integers, so the
 * API is deliberately ambiguous between them and a real handle: 0 means
 * the file could not be read, 1 means it has no icons, and anything else
 * is an HICON. PACKAGER, being careful, treats everything up to 32 as a
 * failure.
 */
HICON ExtractIconA(const char *file, int index)
{
    const uint8_t *buf;
    uint32_t size = 0;
    struct ne_image im;
    HICON h = 0;
    char resolved[128];
    const char *path;

    if (!file || !file[0]) return 0;

    path = dos_resolve(file, resolved, (int)sizeof resolved);
    if (!path) return 0;

    buf = read_module(path, &size);
    if (!buf) return 0;

    if (!ne_image_open(&im, buf, size)) {
        /* Not an NE at all, which is an ordinary thing for a file a user
           named to be. One icon's worth of nothing, not an error. */
        kfree((void *)buf);
        return 1;
    }

    if (index < 0) {
        int n = ne_image_res_enum(&im, RT_GROUP_ICON, -1, NULL);

        kfree((void *)buf);
        return (HICON)(n > 0 ? n : 1);
    }

    h = icon_from_image(&im, index);

    /*
     * The pixels are copied out by icon_decode, which is what makes this
     * safe - see icon.h, where the same property is what lets an icon
     * outlive the task that loaded it.
     */
    kfree((void *)buf);
    return h ? h : (HICON)1;
}

/*
 * **THE FIRST ICON OF A PROGRAM THAT IS PART OF THE IMAGE**, or 0 when
 * the name is not a boot module or it carries none. The programs
 * written here arrive as boot modules rather than files, so ExtractIcon
 * - which reads a disk - cannot see them; this is what Program Manager
 * asks for an item whose icon nobody chose, as 3.1's took a program's
 * own icon by default. The image is the module's and is not freed.
 */
HICON module_icon(const char *name)
{
    const uint8_t *img;
    uint32_t size = 0;
    struct ne_image im;
    char base[32];
    int i, k = 0;

    if (!name || !name[0]) return 0;
    for (i = 0; name[i] && name[i] != ' '; i++)
        if (is_sep(name[i])) k = i + 1;
    for (i = 0; name[k] && name[k] != ' ' && i < (int)sizeof base - 1; i++)
        base[i] = name[k++];
    base[i] = 0;

    img = mod_image(base, &size);
    if (!img || !ne_image_open(&im, img, size)) return 0;
    if (ne_image_res_enum(&im, RT_GROUP_ICON, -1, NULL) <= 0) return 0;
    return icon_from_image(&im, 0);
}

/*
 * **ExtractAssociatedIcon IS NOT IN THE ERA'S OWN SDK HEADER**, so its
 * shape was settled from two directions that agree: PACKAGER.EXE's call
 * site pushes an instance and two far pointers, and the NT-era header
 * declares `HICON ExtractAssociatedIconA(HINSTANCE, LPSTR, WORD *)` -
 * an LPSTR rather than an LPCSTR, which is the giveaway.
 *
 * **BOTH OF THOSE ARGUMENTS ARE IN AND OUT**, which is the whole of what
 * distinguishes it from ExtractIcon: given a document it finds the
 * program that opens it, and REWRITES the caller's buffer with that
 * program's path and the index within it. A caller that passed a
 * document gets back the name of an executable.
 *
 * PACKAGER sizes the buffer at 128 bytes, which is a DOS path, and puts
 * the index 128 bytes further on.
 */
HICON ExtractAssociatedIconA(char *path, int *index)
{
    char exe[128];
    HICON h;

    if (!path || !index) return 0;

    h = ExtractIconA(path, *index);
    if (h > (HICON)1) return h;

    /* Nothing in the file itself. Whatever opens it may have one. */
    if (FindExecutableA(path, NULL, exe) < 32) return 0;

    h = ExtractIconA(exe, 0);
    if (h <= (HICON)1) return 0;

    /* The caller is told where the icon actually came from, which is the
       half of the contract that makes the in-out buffer worth having. */
    strlcpy_(path, exe, 128);
    *index = 0;
    return h;
}

/* ------------------------------------------------------------------ */
/* An icon CHOOSER's view of a file, milestone 16.53                  */
/* ------------------------------------------------------------------ */

/*
 * **A CHOOSER HOLDS THE FILE, NOT THE ICONS.** `ExtractIcon` reads the
 * whole file on every call and makes one icon object out of it, which is
 * the right shape for the question it answers - a shell asking what
 * picture to put beside a document. A strip of icons is a different
 * question: PROGMAN.EXE offers 46, so filling one with ExtractIcon is
 * forty-seven reads of a hundred-and-fifteen-kilobyte file and 46 of the
 * 64 icon objects this kernel has. That is the countdown rule with a
 * measured ceiling against a table that cannot hold it.
 *
 * So the image is opened ONCE and each cell is decoded on demand and
 * given back - one icon object alive at a time whatever the file holds.
 * **That is only possible because 16.36 made a resource live in an
 * IMAGE rather than in a loaded module**, which it did for ExtractIcon
 * and which this is the second caller of.
 *
 * One file at a time, which is not a limit: Change Icon is modal and
 * this kernel has one of it.
 */
static const uint8_t *g_choose_buf;
static struct ne_image g_choose_im;
static int g_choose_count;

int iconfile_open(const char *file)
{
    char resolved[128];
    const char *path;
    uint32_t size = 0;

    iconfile_close();

    if (!file || !file[0]) return 0;

    path = dos_resolve(file, resolved, (int)sizeof resolved);
    if (!path) return 0;

    g_choose_buf = read_module(path, &size);
    if (!g_choose_buf) return 0;

    if (!ne_image_open(&g_choose_im, g_choose_buf, size)) {
        /* Not an NE at all, which is an ordinary thing for a file
           somebody typed to be. No icons rather than an error. */
        iconfile_close();
        return 0;
    }

    g_choose_count = ne_image_res_enum(&g_choose_im, RT_GROUP_ICON, -1, NULL);
    if (g_choose_count < 0) g_choose_count = 0;
    return g_choose_count;
}

/*
 * One icon out of the open file. **The caller destroys it**, which is
 * what keeps the table at one: a cell is decoded, drawn and given back
 * inside one WM_DRAWITEM.
 */
HICON iconfile_icon(int index)
{
    if (!g_choose_buf || index < 0 || index >= g_choose_count) return 0;
    return icon_from_image(&g_choose_im, index);
}

void iconfile_close(void)
{
    if (g_choose_buf) kfree((void *)g_choose_buf);
    g_choose_buf   = NULL;
    g_choose_count = 0;
}
