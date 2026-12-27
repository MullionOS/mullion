/*
 * dosfs.c - the Win16 file API, sitting on top of the VFS.
 *
 * This is a CONSUMER of the VFS, not the interface to it. That is the
 * whole point of the layering: Win16 code can only express 8.3 names and
 * drive letters, so if this were the interface then a filesystem which
 * knows about long names would have nowhere to put them, and our own File
 * Manager could never show one.
 *
 * A FAT32 volume therefore works for 16-bit code without any of this
 * knowing that FAT32 exists. VFAT keeps the 8.3 name in the ordinary
 * directory entry and the long name in preceding entries, which is why a
 * driver that ignored the long ones entirely would still be a working
 * filesystem for a Win16 program. That is by design in the format, and it
 * is what makes modern storage cost Win16 nothing.
 *
 * Handles are the small integers DOS used, not pointers: an HFILE goes
 * back to 16-bit code in AX, and a pointer does not fit in one.
 */

#include "win16kernel.h"
#include "seg.h"
#include "vfs.h"
#include "ldt.h"
#include "win16.h"
#include "win16seg.h"
#include "serial.h"
#include "dosfs.h"

/* Word holds about twenty open at once and Excel more; since several
   programs run together this is everybody's, as DOS's file table was. */
#define DOS_MAX_HANDLES 120

/* The value Win16 returned for "no". -1 in a WORD, because that is what
   an application compares against. */
#define HFILE_ERROR     0xFFFF

/* OpenFile styles, the ones that mean anything without a write path. */
#define OF_READ         0x0000
#define OF_WRITE        0x0001
#define OF_READWRITE    0x0002
#define OF_CREATE       0x1000
#define OF_EXIST        0x4000
#define OF_PARSE        0x0100
#define OF_DELETE       0x0200
#define OF_REOPEN       0x8000

/*
 * **A DOS HANDLE IS A CURSOR OVER A RANGE OF BYTES, AND WHERE THE
 * BYTES COME FROM IS THE HANDLE'S OWN BUSINESS.**
 *
 * It was a `struct vfs_file *` until 16.26, which is right for every
 * handle a program gets by opening a file and wrong for the one it
 * gets from `AccessResource` - which answers a handle positioned at a
 * RESOURCE inside the module, and the module is already in memory.
 * Windows could give a real file handle there because the module was a
 * file on disk it had open anyway; here a module may be a boot module
 * with no file behind it at all.
 *
 * So the table holds a small structure with a kind. A memory handle
 * reads and seeks exactly like a file one and refuses to be written,
 * which is what a resource is: read-only bytes with a position.
 */
#define DH_NONE  0
#define DH_FILE  1
#define DH_MEM   2

struct dos_handle {
    int               kind;
    struct vfs_file  *f;        /* DH_FILE                             */
    const uint8_t    *mem;      /* DH_MEM                              */
    uint32_t          size;
    uint32_t          pos;
};

static struct dos_handle g_handles[DOS_MAX_HANDLES];

/*
 * A far pointer from 16-bit code, as something the kernel can read. The
 * LDT is asked where the selector points, so a bad selector produces a
 * null rather than a wild address.
 */
static const char *far_string(DWORD ptr)
{
    uint16_t sel = (uint16_t)(ptr >> 16);
    uint16_t off = (uint16_t)ptr;

    return (const char *)seg_pointer(ldt_flat(sel, off));
}

static int handle_slot(void)
{
    int i;

    for (i = 0; i < DOS_MAX_HANDLES; i++)
        if (g_handles[i].kind == DH_NONE) return i;
    return -1;
}

static int handle_alloc(struct vfs_file *f)
{
    int i = handle_slot();

    if (i < 0) return -1;
    g_handles[i].kind = DH_FILE;
    g_handles[i].f    = f;
    g_handles[i].mem  = NULL;
    g_handles[i].size = f ? vfs_size32(f->size) : 0;
    g_handles[i].pos  = 0;
    /* Handles 0, 1 and 2 were stdin, stdout and stderr under DOS and
       applications assumed it, so real files start at 5. */
    return i + 5;
}

/*
 * A handle over bytes that are already in memory. The caller keeps
 * ownership: nothing here frees the range, because what this is for is
 * a resource inside a loaded module and that memory belongs to the
 * module for as long as it runs.
 */
int dos_handle_mem(const void *base, uint32_t size)
{
    int i = handle_slot();

    if (!base || i < 0) return -1;
    g_handles[i].kind = DH_MEM;
    g_handles[i].f    = NULL;
    g_handles[i].mem  = (const uint8_t *)base;
    g_handles[i].size = size;
    g_handles[i].pos  = 0;
    return i + 5;
}

static struct dos_handle *handle_get(WORD h)
{
    int i = (int)h - 5;

    if (i < 0 || i >= DOS_MAX_HANDLES) return NULL;
    if (g_handles[i].kind == DH_NONE) return NULL;
    return &g_handles[i];
}

static void handle_free(WORD h)
{
    int i = (int)h - 5;

    if (i >= 0 && i < DOS_MAX_HANDLES) {
        g_handles[i].kind = DH_NONE;
        g_handles[i].f    = NULL;
        g_handles[i].mem  = NULL;
    }
}

/*
 * Read and seek, for either kind. A memory handle is a position in a
 * range and a file handle is the VFS's, and the two are kept apart
 * HERE rather than at the five call sites - which is the same reason
 * `plot_pen` exists in gdi and `overlay_suspend` in user: a rule every
 * caller has to remember is not a rule.
 */
static int handle_read(struct dos_handle *h, void *buf, uint32_t n)
{
    if (h->kind == DH_FILE) return vfs_read(h->f, buf, n);

    if (h->pos >= h->size) return 0;
    if (n > h->size - h->pos) n = h->size - h->pos;
    {
        uint8_t *d = (uint8_t *)buf;
        uint32_t i;
        for (i = 0; i < n; i++) d[i] = h->mem[h->pos + i];
    }
    h->pos += n;
    return (int)n;
}

static int handle_seek(struct dos_handle *h, int32_t off, int whence)
{
    int32_t at;

    if (h->kind == DH_FILE) return vfs_seek(h->f, off, whence);

    if (whence == 1)      at = (int32_t)h->pos + off;
    else if (whence == 2) at = (int32_t)h->size + off;
    else                  at = off;

    if (at < 0) return -1;
    h->pos = (uint32_t)at;
    return at;
}

static WORD lcreat_path(const char *path, WORD attr);

/*
 * The same three operations for a KERNEL buffer, which is what a library
 * this kernel implements in place of a Windows DLL needs - LZEXPAND moves
 * bytes between two of a program's handles and never through a far
 * pointer of the program's.
 */
int dos_read(WORD handle, void *buf, uint32_t n)
{
    struct dos_handle *h = handle_get(handle);
    return h ? handle_read(h, buf, n) : -1;
}

int dos_write(WORD handle, const void *buf, uint32_t n)
{
    struct dos_handle *h = handle_get(handle);
    if (!h || h->kind != DH_FILE) return -1;
    return vfs_write(h->f, buf, n);
}

int32_t dos_seek(WORD handle, int32_t off, int whence)
{
    struct dos_handle *h = handle_get(handle);
    return h ? handle_seek(h, off, whence) : -1;
}

/*
 * **WHICH DRIVE A HANDLE IS ON, AND WHETHER IT IS A FILE AT ALL**,
 * which is what INT 21h's IOCTL device-information call asks - see
 * dosint.c. The answer is zero-based, so C: is two, and -1 says the
 * handle names nothing.
 *
 * It is here rather than in dosint.c because this is where the DOS
 * handle table lives, and a second table keyed by handle is how the two
 * would come to disagree.
 */
/* The open file behind a DOS handle, or NULL for a device or nothing. */
struct vfs_file *dos_handle_file(WORD h)
{
    struct dos_handle *dh = handle_get(h);

    return (dh && dh->kind == DH_FILE) ? dh->f : NULL;
}

int dos_handle_drive(WORD h)
{
    struct dos_handle *dh = handle_get(h);
    struct vfs_file *f = (dh && dh->kind == DH_FILE) ? dh->f : NULL;

    if (!f || !f->mount) return -1;
    {
        char c = f->mount->letter;

        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        if (c < 'A' || c > 'Z') return -1;
        return c - 'A';
    }
}

/* ------------------------------------------------------------------ */

/*
 * _lopen. The mode now means something: a caller asking to write gets a
 * writable handle where the volume allows it, and is refused where it
 * does not - which is what the real one did on a write-protected disk.
 */
/*
 * **A RELATIVE PATH IS RESOLVED AGAINST THE CURRENT DIRECTORY**, which
 * 16.21 created and nothing consulted: `dos_curdir` went in for
 * DlgDirList, and every other caller went on treating a bare name as a
 * path the VFS could resolve on its own - which it cannot, because a
 * path here starts with a drive letter.
 *
 * WINTUTOR.EXE is what noticed. It opens "wintutor.dat" with no drive
 * and no directory, which is what a program of the era did for a file
 * beside itself, and got `not found` for a file that was there.
 *
 * A name with a colon or a leading backslash is already absolute and is
 * left alone; anything else is joined to wherever the current directory
 * is. That is the whole of what DOS did, and doing it in one place is
 * what stops the next caller having to remember.
 */
/*
 * **"." AND ".." ARE FOLDED OUT**, as DOS's own name canonicalisation
 * did: "C:\.\WORD.PRN" is "C:\WORD.PRN" and "C:\." is "C:\". Word 6
 * builds its Print to File name as the directory, ".", and the name,
 * and then asks for the attributes of the directory part - which was
 * "C:\." here and not found, so it called "word" not a valid filename.
 * Only a path from a drive's root is folded; "C:FOO" is relative to
 * that drive's directory and has nothing to fold against.
 */
static int slen_(const char *s)
{
    int n = 0;

    while (s[n]) n++;
    return n;
}

static void canon(char *p)
{
    char out[VFS_MAX_PATH];
    int o = 3, i = 3, trail;

    if (!p[0] || p[1] != ':' || (p[2] != '\\' && p[2] != '/')) return;
    out[0] = p[0]; out[1] = ':'; out[2] = '\\';
    trail = p[i] && (p[slen_(p) - 1] == '\\' || p[slen_(p) - 1] == '/');
    while (p[i]) {
        int s = i, n;

        while (p[i] && p[i] != '\\' && p[i] != '/') i++;
        n = i - s;
        if (p[i]) i++;
        if (n == 0 || (n == 1 && p[s] == '.')) continue;
        if (n == 2 && p[s] == '.' && p[s + 1] == '.') {
            if (o > 3) {
                o--;                            /* the separator */
                while (o > 3 && out[o - 1] != '\\') o--;
            }
            continue;
        }
        if (o + n + 1 >= (int)sizeof out) break;
        while (n--) out[o++] = p[s++];
        out[o++] = '\\';
    }
    if (o > 3 && !trail) o--;                   /* no separator after the last */
    out[o] = 0;
    for (i = 0; i <= o; i++) p[i] = out[i];
}

const char *dos_resolve(const char *path, char *buf, int max)
{
    int i = 0, j;

    if (!path || !path[0]) return path;
    if (path[1] == ':') {
        for (j = 0; path[j] && i < max - 1; j++) buf[i++] = path[j];
        buf[i] = 0;
        canon(buf);
        return buf;
    }

    /*
     * A path from the root with no drive is on the CURRENT drive. Passed
     * through bare, Excel's ChDir("\") made the current directory "\"
     * itself, and every name after it came out as "\:\BOOK1.XLS".
     */
    if (path[0] == '\\' || path[0] == '/') {
        if (max < 3) return path;
        buf[i++] = dos_curdir()[0];
        buf[i++] = ':';
        for (j = 0; path[j] && i < max - 1; j++) buf[i++] = path[j];
        buf[i] = 0;
        canon(buf);
        return buf;
    }

    for (j = 0; dos_curdir()[j] && i < max - 1; j++) buf[i++] = dos_curdir()[j];
    for (j = 0; path[j] && i < max - 1; j++) buf[i++] = path[j];
    buf[i] = 0;
    canon(buf);
    return buf;
}

/*
 * The half of _lopen that starts from a path the caller has already
 * resolved, so that OpenFile - which SEARCHES for a bare name, where
 * _lopen does not - can hand over what it found rather than the name it
 * was given and have it resolved a second time against somewhere else.
 */
WORD Win16LOpenPath(const char *path, WORD mode)
{
    struct vfs_file *f;
    int writing = ((mode & 3) == OF_WRITE || (mode & 3) == OF_READWRITE);
    int h;

    if (!path) {
        kprintf("dos: _lopen with an unreachable filename\n");
        return HFILE_ERROR;
    }

    if (writing && !vfs_writable(path)) {
        kprintf("dos: _lopen(\"%s\") wants write, the volume is read-only\n",
                path);
        return HFILE_ERROR;
    }

    if ((writing ? vfs_open_rw(path, &f) : vfs_open(path, &f)) != 0) {
        kprintf("dos: _lopen(\"%s\") not found\n", path);
        return HFILE_ERROR;
    }

    h = handle_alloc(f);
    if (h < 0) {
        vfs_close(f);
        kprintf("dos: out of file handles\n");
        return HFILE_ERROR;
    }

    kprintf("dos: _lopen(\"%s\") = %d, %lu bytes\n", path, h,
            (unsigned long)f->size);
    return (WORD)h;
}

WORD Win16LOpen(DWORD name, WORD mode)
{
    char joined[VFS_MAX_PATH];
    const char *path = far_string(name);

    if (!path) {
        kprintf("dos: _lopen with an unreachable filename\n");
        return HFILE_ERROR;
    }
    return Win16LOpenPath(dos_resolve(path, joined, (int)sizeof(joined)),
                          mode);
}

/* Whether some handle other than `self` still has this file open - which
   is what a duplicate from AH=45h makes possible. */
static int file_shared(const struct dos_handle *self)
{
    int i;

    for (i = 0; i < DOS_MAX_HANDLES; i++)
        if (&g_handles[i] != self && g_handles[i].kind == DH_FILE
            && g_handles[i].f == self->f)
            return 1;
    return 0;
}

WORD Win16LClose(WORD handle)
{
    struct dos_handle *h = handle_get(handle);

    if (!h) return HFILE_ERROR;

    if (h->kind == DH_FILE && !file_shared(h)) vfs_close(h->f);
    handle_free(handle);
    return 0;
}

/*
 * **A DUPLICATE HANDLE SHARES ITS FILE, POSITION AND ALL**, which is
 * what DOS's AH=45h made - two numbers for one open file, so that one
 * can be closed to flush a file while the other goes on using it. The
 * position lives in the vfs_file here, so sharing the file IS sharing
 * the position; close releases the file only with its last handle.
 * OLE 2's storage library asks for one. `into`, when not -1, is AH=46h:
 * that number, closed first if it was open.
 */
int dos_dup(WORD handle, int into)
{
    struct dos_handle *h = handle_get(handle);
    int i;

    if (!h) return -1;
    if (into >= 0) {
        i = into - 5;
        if (i < 0 || i >= DOS_MAX_HANDLES) return -1;
        if (into == (int)handle) return into;
        if (g_handles[i].kind != DH_NONE) Win16LClose((WORD)into);
    } else {
        i = handle_slot();
        if (i < 0) return -1;
    }
    g_handles[i].kind = h->kind;        /* field by field: no memcpy here */
    g_handles[i].f    = h->f;
    g_handles[i].mem  = h->mem;
    g_handles[i].size = h->size;
    g_handles[i].pos  = h->pos;
    return i + 5;
}

/*
 * _lread into a far pointer. The buffer is bounded by what the LDT says
 * the selector covers, so a program asking to read more than its own
 * segment holds gets a short read rather than a segment overrun - which
 * is the same thing the real one did, for the same reason.
 */
WORD Win16LRead(WORD handle, DWORD buffer, WORD count)
{
    struct dos_handle *f = handle_get(handle);
    uint16_t sel = (uint16_t)(buffer >> 16);
    uint16_t off = (uint16_t)buffer;
    uint8_t *dst;
    uint32_t room;
    int n;

    if (!f) return HFILE_ERROR;

    dst = (uint8_t *)seg_pointer(ldt_flat(sel, off));
    if (!dst) {
        kprintf("dos: _lread to an unreachable buffer 0x%04x:0x%04x\n",
                (uint32_t)sel, (uint32_t)off);
        return HFILE_ERROR;
    }

    room = ldt_limit(sel);
    room = (off > room) ? 0 : room - off + 1;
    if (count > room) {
        kprintf("dos: _lread of %u clipped to %u by the selector limit\n",
                (uint32_t)count, room);
        count = (WORD)room;
    }

    n = handle_read(f, dst, count);
    if (n < 0) return HFILE_ERROR;
    return (WORD)n;
}

/*
 * _lcreat. The second argument is DOS's attribute byte rather than a
 * mode - 0 ordinary, 1 read-only, 2 hidden, 4 system - and the call
 * empties a file that is already there, which is why an application
 * could use it to overwrite its own output without deleting first.
 *
 * The attribute is accepted and dropped. Honouring read-only would mean
 * a file this kernel then refuses to open for writing, which is a
 * permission model rather than a file API, and there is nothing here to
 * enforce it on behalf of.
 */
WORD Win16LCreat(DWORD name, WORD attr)
{
    const char *path = far_string(name);

    if (!path) {
        kprintf("dos: _lcreat with an unreachable filename\n");
        return HFILE_ERROR;
    }
    return lcreat_path(path, attr);
}

/* `attr` is DOS's: read-only 1, hidden 2, system 4 - see vfs_create_attr
   for why the hidden bit matters. */
static WORD lcreat_path(const char *path, WORD attr)
{
    struct vfs_file *f;
    int h;

    if (vfs_create_attr(path, (uint8_t)(attr & 0x07), &f) != 0) {
        kprintf("dos: _lcreat(\"%s\") failed\n", path);
        return HFILE_ERROR;
    }

    h = handle_alloc(f);
    if (h < 0) {
        vfs_close(f);
        kprintf("dos: out of file handles\n");
        return HFILE_ERROR;
    }

    kprintf("dos: _lcreat(\"%s\", attributes %u) = %d\n", path,
            (unsigned)attr, h);
    return (WORD)h;
}

/*
 * _lwrite, the mirror of _lread and bounded the same way: what the
 * selector covers is what may be read out of it, so a program asking to
 * write more than its own segment holds writes what it has rather than
 * walking off the end of it.
 */
WORD Win16LWrite(WORD handle, DWORD buffer, WORD count)
{
    struct dos_handle *h = handle_get(handle);
    uint16_t sel = (uint16_t)(buffer >> 16);
    uint16_t off = (uint16_t)buffer;
    const uint8_t *src;
    uint32_t room;
    int n;

    /* A resource is read-only, which is what a memory handle IS - so a
       write to one is refused rather than dropped. */
    if (!h) return HFILE_ERROR;
    if (h->kind != DH_FILE) {
        kprintf("dos: _lwrite to a read-only handle\n");
        return HFILE_ERROR;
    }

    src = (const uint8_t *)seg_pointer(ldt_flat(sel, off));
    if (!src) {
        kprintf("dos: _lwrite from an unreachable buffer 0x%04x:0x%04x\n",
                (uint32_t)sel, (uint32_t)off);
        return HFILE_ERROR;
    }

    room = ldt_limit(sel);
    room = (off > room) ? 0 : room - off + 1;
    if (count > room) {
        kprintf("dos: _lwrite of %u clipped to %u by the selector limit\n",
                (uint32_t)count, room);
        count = (WORD)room;
    }

    /* A count of zero truncates the file at the current position, as
       it did in DOS - see the VFS's truncate. */
    if (!count) {
        if (vfs_truncate(h->f) != 0) {
            kprintf("dos: _lwrite of zero bytes - this volume cannot "
                    "truncate\n");
            return HFILE_ERROR;
        }
        return 0;
    }

    n = vfs_write(h->f, src, count);
    if (n < 0) return HFILE_ERROR;
    return (WORD)n;
}

/* A resource handed out as a DOS handle has nothing to commit and is
   still an open handle, so it answers yes. */
int dos_commit(WORD handle)
{
    struct dos_handle *h = handle_get(handle);

    if (!h) return -1;
    if (h->kind != DH_FILE) return 0;
    return vfs_commit(h->f);
}

/* _llseek. The whence values are DOS's, which are the ones the VFS uses. */
DWORD Win16LSeek(WORD handle, DWORD offset, WORD origin)
{
    struct dos_handle *h = handle_get(handle);
    int at;

    if (!h) return 0xFFFFFFFFul;

    at = handle_seek(h, (int32_t)offset, (int)origin);
    if (at < 0) return 0xFFFFFFFFul;
    return (DWORD)at;
}

/*
 * **OpenFile SEARCHES AND _lopen DOES NOT**, and that is the whole
 * difference between them rather than a refinement of one. The
 * documented order is the current directory, then the Windows
 * directory, then the Windows system directory, then PATH - and it is
 * how a 1993 program finds a file it did not put anywhere in
 * particular.
 *
 * MPLAYER.EXE is what found this missing, in 16.29. It asks
 * `OpenFile("SYSTEM.INI", ...)` to see which MCI drivers are installed;
 * ours resolved that against the current directory alone, answered no,
 * and MPLAYER put up its own "There are no MCI device drivers installed
 * on your system" - which is true of what it could see and wrong about
 * why, the CONTROL.EXE shape again.
 *
 * PATH is not searched, and that is a decision rather than an omission:
 * there is no environment anybody has set here, so the list would be
 * empty and searching it is a loop over nothing.
 *
 * **OFSTRUCT IS FILLED IN AS OF 16.31, AND szPathName GETS THE SHORT
 * NAME.** It is a fixed field inside a structure the CALLER supplies
 * and a 1993 application sized its buffers for 8.3, which is why
 * "Storage and filesystems" names it as one of the two places a long
 * name could leak into Win16. Nothing changes about that: every path
 * that reaches here was built out of a name a Win16 program spelled,
 * and `vfs_dirent.long_name` has no route to this function.
 *
 * SOUNDREC.EXE is what found it missing. It asks `OpenFile(name, &of,
 * OF_EXIST)` and then uses `of.szPathName` for everything afterwards -
 * so with the structure left alone it read its own uninitialised stack
 * and put up "Cannot open '!(\xd0\xc1'." about a file it had just been
 * told was there. A plausible wrong answer, in the one place where the
 * program had done nothing wrong.
 */
static int has_path(const char *p)
{
    int i;

    for (i = 0; p && p[i]; i++)
        if (p[i] == '\\' || p[i] == '/' || p[i] == ':') return 1;
    return 0;
}

static const char *open_search(const char *name, char *buf, int max)
{
    static const char *const dirs[3] = { 0, 0, 0 };
    char joined[VFS_MAX_PATH];
    struct vfs_dirent e;
    const char *where[3];
    int n = 0, i, j, k;

    (void)dirs;

    /* 1. The current directory, which is what `dos_resolve` already
          means and is where a caller that said nothing is asking. */
    if (vfs_stat(dos_resolve(name, joined, (int)sizeof(joined)), &e) == 0) {
        for (i = 0; joined[i] && i < max - 1; i++) buf[i] = joined[i];
        buf[i] = 0;
        /* dos_resolve may have returned the name unchanged. */
        return (joined[0] ? buf : name);
    }

    where[n++] = w16_windows_dir();
    where[n++] = w16_system_dir();

    for (k = 0; k < n; k++) {
        j = 0;
        for (i = 0; where[k][i] && j < max - 2; i++) buf[j++] = where[k][i];
        buf[j++] = '\\';
        for (i = 0; name[i] && j < max - 1; i++) buf[j++] = name[i];
        buf[j] = 0;

        if (vfs_stat(buf, &e) == 0) {
            kprintf("dos: OpenFile(\"%s\") found as \"%s\"\n", name, buf);
            return buf;
        }
    }

    return name;
}

/*
 * What the caller gets back, and the only part of OpenFile a program
 * can read other than the handle. `fFixedDisk` is 1 for the same reason
 * `GetDriveType` answers DRIVE_FIXED: everything mounted here is a
 * fixed disk, and saying otherwise is a lie an installer might act on.
 */
static void fill_of(DWORD ofstruct, const char *path, WORD err)
{
    struct ofstruct16 *of = (struct ofstruct16 *)w16_ptr(ofstruct);
    int i;

    if (!of) return;

    of->cBytes     = (uint8_t)sizeof(struct ofstruct16);
    of->fFixedDisk = 1;
    of->nErrCode   = err;
    for (i = 0; i < 4; i++) of->reserved[i] = 0;

    for (i = 0; path && path[i] && i < (int)sizeof(of->szPathName) - 1; i++)
        of->szPathName[i] = path[i];
    of->szPathName[i] = 0;
}

WORD Win16OpenFile(DWORD name, DWORD ofstruct, WORD style)
{
    const char *path = far_string(name);
    char again[sizeof(((struct ofstruct16 *)0)->szPathName)];

    /*
     * **OF_REOPEN TAKES THE NAME FROM THE OFSTRUCT**, the szPathName an
     * earlier OpenFile left there, and the first argument is ignored -
     * Office 4.2's SETUP.EXE passes a pointer to a stray "a" beside it.
     * Copied out first, because the open fills the same field in.
     */
    if (style & OF_REOPEN) {
        struct ofstruct16 *of = (struct ofstruct16 *)w16_ptr(ofstruct);
        int i;

        if (!of) return HFILE_ERROR;
        for (i = 0; i < (int)sizeof(again) - 1 && of->szPathName[i]; i++)
            again[i] = of->szPathName[i];
        again[i] = 0;
        path = again;
        style &= (WORD)~OF_REOPEN;
    }

    if (!path) return HFILE_ERROR;
    return dos_openfile(path, ofstruct, style);
}

/*
 * OpenFile with the name already in the kernel's hands, which is what
 * LZOpenFile needs: it asks for the name a program spelled and then, if
 * that is not there, for the same name with its last letter replaced by
 * an underscore - a string no program wrote and so not a far pointer.
 */
WORD dos_openfile(const char *path, DWORD ofstruct, WORD style)
{
    char found[VFS_MAX_PATH];
    struct vfs_dirent e;
    WORD h;

    /* OF_CREATE makes the file whatever else was asked for, and the
       documented behaviour is that it wins over the access mode. */
    if (style & OF_CREATE) {
        h = lcreat_path(path, 0);
        fill_of(ofstruct, path, h == HFILE_ERROR ? 5 : 0);
        return h;
    }

    /*
     * **OF_PARSE TOUCHES NOTHING**: "fills the OFSTRUCT structure but
     * carries out no other action", which is how a program turns a name
     * somebody typed into a full path and asks whether it is a valid
     * one. It was answered as OF_EXIST, so a name for a file that did
     * not exist yet - which is every Save As - came back as an error,
     * and Recorder said "The specified filename is not valid" about
     * R1.REC (17.9). The current directory resolves a relative name, a
     * leading backslash takes the current drive, the result is upper
     * case, and only a component that is not an 8.3 name refuses.
     */
    if (style & OF_PARSE) {
        char full[VFS_MAX_PATH];
        /*
         * **AN EMPTY NAME PARSES TO THE CURRENT DIRECTORY**, never to an
         * empty path. PowerPoint 4 parses one to find where its Open
         * dialog starts and then drops the path's last character - with
         * an empty answer that wrote a nought one byte BEFORE its buffer,
         * into the high byte of the COMMDLG handle beside it, and
         * GetProcAddress(0x0001, "GETOPENFILENAME") found nothing.
         */
        const char *r = path[0] ? dos_resolve(path, found, (int)sizeof(found))
                                : dos_curdir();
        int i = 0, j = 0, seg = 0, dot = -1, bad = 0, dotdir = 0;

        if (r[0] == '\\' || r[0] == '/') {
            full[i++] = dos_curdir()[0];
            full[i++] = ':';
        }
        for (j = 0; r[j] && i < (int)sizeof(full) - 1; j++) {
            char c = r[j] == '/' ? '\\' : r[j];

            if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
            full[i++] = c;
            if (c == '\\' || c == ':') {
                seg = 0; dot = -1; dotdir = 0;
                continue;
            }
            /* "." and ".." are directories rather than names. */
            if (c == '.' && (seg == 0 || dotdir)) { dotdir = 1; continue; }
            if (dotdir) bad = 1;
            if (c == '.') {
                if (dot >= 0) bad = 1;
                dot = seg;
            } else if (c <= ' ' || c == '*' || c == '?' || c == '"' ||
                       c == '<' || c == '>' || c == '|' || c == '+' ||
                       c == '=' || c == ';' || c == ',' || c == '[' ||
                       c == ']') {
                bad = 1;
            }
            seg++;
            if (dot < 0 ? seg > 8 : (seg - dot - 1) > 3) bad = 1;
        }
        full[i] = 0;
        fill_of(ofstruct, full, bad ? 3 : 0);
        kprintf("dos: OpenFile(\"%s\", parse) = %s\n", full,
                bad ? "not a valid name" : "ok");
        return bad ? HFILE_ERROR : 0;
    }

    if (!has_path(path))
        path = open_search(path, found, (int)sizeof(found));

    /*
     * **OF_DELETE DELETES**, and was opening instead: Word removes the
     * scratch files GetTempFileName made for it with OpenFile(OF_REOPEN
     * | OF_DELETE) as it exits, so every one of them stayed in the root
     * and every exit leaked a handle. Through the VFS, so a volume this
     * project did not build refuses it.
     */
    if (style & OF_DELETE) {
        int rc = vfs_unlink(path);

        kprintf("dos: OpenFile(\"%s\", delete) %s\n", path,
                rc ? "refused" : "done");
        fill_of(ofstruct, path, rc ? 2 : 0);
        return rc ? HFILE_ERROR : 1;
    }

    if (style & OF_EXIST) {
        if (vfs_stat(path, &e) != 0) {
            kprintf("dos: OpenFile(\"%s\", exist) = no\n", path);
            fill_of(ofstruct, path, 2 /* ERROR_FILE_NOT_FOUND */);
            return HFILE_ERROR;
        }
        kprintf("dos: OpenFile(\"%s\", exist) = yes, %lu bytes\n",
                path, (unsigned long)e.size);
        fill_of(ofstruct, path, 0);
        return 0;
    }

    h = Win16LOpenPath(path, style);
    fill_of(ofstruct, path, h == HFILE_ERROR ? 2 : 0);
    return h;
}

/*
 * GetDriveType, which is how an application asks what a letter is. Every
 * volume here is a fixed disk, because everything is: there is no floppy
 * driver and no network redirector, and saying "removable" about a
 * partition would be a lie an installer might act on.
 */
/*
 * **ZERO IS A:, NOT THE DEFAULT DRIVE**, which is the one place this
 * entry point can be wrong and was: the SDK numbers it from zero - "0
 * is drive A, 1 is drive B, and so on" - where INT 21h numbers from one
 * and keeps zero for the current drive. The two conventions differ by
 * exactly one and this file answers both kinds of call, so the DOS
 * spelling had been applied to the Windows entry point since 11.6.
 *
 * The consequence is a wrong answer rather than a refusal, which is why
 * nothing found it: a program asking about C: passed 2, was told about
 * B:, and heard that its own drive does not exist. **Three of the
 * twenty-four import this** - CARDFILE, PROGMAN and WINFILE, which is
 * to say the two shells and the one application that writes a file
 * somebody names - and `apitest.exe`'s thirty-third pass asks it now.
 */
WORD Win16GetDriveType(WORD drive)
{
    char letter = (char)('A' + drive);

    struct vfs_mount *m;

    if (drive > 25) return 0;                   /* DRIVE_DOESNOTEXIST */
    m = vfs_by_letter(letter);
    if (!m) return 0;
    if (m->kind == VFS_KIND_FLOPPY) return 2;   /* DRIVE_REMOVABLE */
    if (m->kind == VFS_KIND_CDROM) return 4;    /* DRIVE_REMOTE, as MSCDEX */
    if (m->kind == VFS_KIND_NET) return 4;      /* DRIVE_REMOTE: a share */
    return 3;                                   /* DRIVE_FIXED */
}

/* ------------------------------------------------------------------ */
/* The current directory                                               */
/* ------------------------------------------------------------------ */

/*
 * **THERE IS ONE CURRENT DIRECTORY AND IT LIVES HERE**, which is where
 * DOS kept it and is the only place it can live without there being two
 * answers to one question. DlgDirList is what needed it first, in 16.21 -
 * a program calls it with a bare `*.*` and expects a listing of
 * somewhere - and INT 21h's 0x3B and 0x47 are the second and third
 * callers when they arrive.
 *
 * One, and saved per task by the scheduler (task.c) since tasks run
 * beside each other.
 *
 * **AND DOS KEPT ONE PER DRIVE, WHICH A PROGRAM DOES DEPEND ON.** This
 * said no program did, until Excel 5's Quick Preview: it changes into
 * its EXCELCBT directory, selects drive C: - the drive it is already on
 * - and reads the directory back to restore it later. Selecting the
 * drive put the root here, so Excel restored `C:\` before loading
 * CBTLIB4.DLL from "the current directory" and reported the tutorial
 * missing. The current directory is still one string; `g_drive_dir` is
 * only what each other drive was left at, which is what SelectDrive
 * goes back to.
 */
static char g_curdir[VFS_MAX_PATH] = "C:\\";
static char g_drive_dir[26][VFS_MAX_PATH];

const char *dos_curdir(void)
{
    return g_curdir;
}

static int drive_index(char c)
{
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    return (c >= 'A' && c <= 'Z') ? c - 'A' : -1;
}

void dos_set_curdir(const char *path)
{
    int i = 0, d;

    if (!path || !path[0]) return;
    while (path[i] && i < (int)sizeof(g_curdir) - 2) {
        g_curdir[i] = path[i];
        i++;
    }
    /* A directory ends in a backslash here, because everything that uses
       it appends a name to it. The root already does. */
    if (i && g_curdir[i - 1] != '\\') g_curdir[i++] = '\\';
    g_curdir[i] = 0;

    d = path[1] == ':' ? drive_index(path[0]) : -1;
    if (d >= 0)
        for (i = 0; i < VFS_MAX_PATH && (g_drive_dir[d][i] = g_curdir[i]); i++)
            ;
}

/*
 * SelectDrive: the current directory becomes wherever that drive was
 * left, or its root if it has never been visited. The current drive
 * selected again is no change at all.
 */
void dos_select_drive(char letter)
{
    int d = drive_index(letter);
    char root[4];

    if (d < 0 || drive_index(g_curdir[0]) == d) return;
    if (g_drive_dir[d][0]) { dos_set_curdir(g_drive_dir[d]); return; }
    root[0] = (char)('A' + d); root[1] = ':'; root[2] = '\\'; root[3] = 0;
    dos_set_curdir(root);
}

static int dir_is(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

/*
 * Six questions, on drive letters no volume has to exist for, with the
 * current directory put back afterwards. Bit 0 is the one Excel needed;
 * bit 1 is DOS's other half of the same rule.
 */
void dos_dir_selftest(void)
{
    char saved[VFS_MAX_PATH];
    char saved_q[VFS_MAX_PATH], saved_c[VFS_MAX_PATH];
    int i, score = 0;

    for (i = 0; (saved[i] = g_curdir[i]); i++) ;
    for (i = 0; (saved_q[i] = g_drive_dir['Q' - 'A'][i]); i++) ;
    for (i = 0; (saved_c[i] = g_drive_dir['C' - 'A'][i]); i++) ;
    g_drive_dir['Q' - 'A'][0] = 0;

    dos_set_curdir("C:\\MULLION");
    dos_select_drive('C');
    if (dir_is(g_curdir, "C:\\MULLION\\")) score |= 1 << 0;

    dos_chdir("Q:\\X");
    if (dir_is(g_curdir, "C:\\MULLION\\")) score |= 1 << 1;
    if (dir_is(dos_drive_curdir('q'), "Q:\\X\\")) score |= 1 << 2;

    dos_select_drive('Q');
    if (dir_is(g_curdir, "Q:\\X\\")) score |= 1 << 3;

    dos_select_drive('C');
    if (dir_is(g_curdir, "C:\\MULLION\\")) score |= 1 << 4;

    g_drive_dir['R' - 'A'][0] = 0;
    dos_select_drive('R');
    if (dir_is(g_curdir, "R:\\")) score |= 1 << 5;
    g_drive_dir['R' - 'A'][0] = 0;

    for (i = 0; (g_drive_dir['Q' - 'A'][i] = saved_q[i]); i++) ;
    for (i = 0; (g_drive_dir['C' - 'A'][i] = saved_c[i]); i++) ;
    dos_set_curdir(saved);

    kprintf("dosdir: selftest %s, %d of 63\n",
            score == 63 ? "OK" : "WRONG", score);
}

/* Where a drive's current directory is - the current one if it is the
   current drive, its root if it was never visited. */
const char *dos_drive_curdir(char letter)
{
    static char root[4];
    int d = drive_index(letter);

    if (d < 0 || d == drive_index(g_curdir[0])) return g_curdir;
    if (g_drive_dir[d][0]) return g_drive_dir[d];
    root[0] = (char)('A' + d); root[1] = ':'; root[2] = '\\'; root[3] = 0;
    return root;
}

/*
 * ChDir: a directory on ANOTHER drive becomes that drive's directory and
 * the current drive stays where it is - `CD D:\GAMES` on C: does not move
 * you to D:.
 */
void dos_chdir(const char *full)
{
    int d, i;

    if (!full || !full[0]) return;
    d = full[1] == ':' ? drive_index(full[0]) : -1;
    if (d < 0 || d == drive_index(g_curdir[0])) { dos_set_curdir(full); return; }
    for (i = 0; i < VFS_MAX_PATH - 2 && full[i]; i++) g_drive_dir[d][i] = full[i];
    if (i && g_drive_dir[d][i - 1] != '\\') g_drive_dir[d][i++] = '\\';
    g_drive_dir[d][i] = 0;
}

void dosfs_init(void)
{
    int i;

    for (i = 0; i < DOS_MAX_HANDLES; i++) g_handles[i].kind = DH_NONE;
    kprintf("dos: file API ready, %d handles from 5\n", DOS_MAX_HANDLES);
}
