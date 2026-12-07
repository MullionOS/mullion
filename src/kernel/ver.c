/*
 * ver.c - VER.DLL, written here: what version a file says it is, and
 * where an installer should put a new one.
 *
 * **WHAT ASKED FOR IT**: Office 4.2's MSSETUP.DLL, which imports four of
 * the library's entry points and is refused until it has them - so no
 * Office setup can start without them. VER is a Windows library that
 * every installer of the era counted on, like LZEXPAND, and decision 9
 * keeps Microsoft's copy out; this is the library rather than a loader
 * for theirs. Four of the twenty-four shipped applications import it as
 * well.
 *
 * **A VERSION RESOURCE IS A TREE OF BLOCKS**, RT_VERSION in an NE file:
 *
 *     WORD  cbBlock    the whole block, children included
 *     WORD  cbValue    the value's length in bytes
 *     char  szKey[]    NUL-terminated, then padded to four bytes
 *     BYTE  value[]    padded to four bytes
 *     ...   children   blocks of the same shape, to cbBlock
 *
 * The root's key is "VS_VERSION_INFO" and its value the 52-byte
 * VS_FIXEDFILEINFO; under it "StringFileInfo" holds one block per
 * language - "040904E4" - holding the strings, and "VarFileInfo" holds
 * "Translation". VerQueryValue walks a path of keys through that tree
 * and answers with a pointer INTO THE CALLER'S OWN COPY, which is why
 * the alignment is counted from the start of the block it was handed.
 */

#include "ver.h"
#include "lzexpand.h"
#include "neres.h"
#include "vfs.h"
#include "dosfs.h"
#include "kalloc.h"
#include "ldt.h"
#include "win16seg.h"
#include "win16kernel.h"
#include "serial.h"

#define VER_FILE_MAX   (16u * 1024 * 1024)

static int up(int c) { return (c >= 'a' && c <= 'z') ? c - 'a' + 'A' : c; }

/* The version resource of a file on a disk, copied into `out` when it is
   not NULL: its length, or 0 when the file has none. */
static uint32_t file_version(const char *name, uint8_t *out, uint32_t max)
{
    char joined[VFS_MAX_PATH];
    struct ne_image im;
    const uint8_t *res;
    uint8_t *buf;
    uint32_t size = 0, len = 0, i;
    uint16_t id;

    if (!name || !name[0]) return 0;
    buf = vfs_read_all(dos_resolve(name, joined, (int)sizeof(joined)),
                       VER_FILE_MAX, &size, 0);
    if (!buf) return 0;

    if (ne_image_open(&im, buf, size) &&
        ne_image_res_enum(&im, RT_VERSION, 0, &id) == 0 &&
        (res = ne_image_res(&im, RT_VERSION, NULL, id, NULL, &len)) != NULL) {
        if (out) for (i = 0; i < len && i < max; i++) out[i] = res[i];
    } else {
        len = 0;
    }
    kfree(buf);
    return len;
}

DWORD W16GetFileVersionInfoSize(DWORD name, DWORD handle)
{
    DWORD *h = (DWORD *)w16_ptr(handle);
    uint32_t n = file_version((const char *)w16_ptr(name), NULL, 0);

    if (h) *h = 0;
    kprintf("ver: GetFileVersionInfoSize(\"%s\") = %u\n",
            (const char *)w16_ptr(name), n);
    return n;
}

BOOL W16GetFileVersionInfo(DWORD name, DWORD handle, DWORD len, DWORD data)
{
    uint8_t *dst = (uint8_t *)w16_ptr(data);
    uint16_t sel = (uint16_t)(data >> 16), off = (uint16_t)data;
    uint32_t room;

    (void)handle;
    if (!dst) return FALSE;
    room = ldt_limit(sel);
    room = (off > room) ? 0 : room - off + 1;
    if (len > room) len = room;
    return file_version((const char *)w16_ptr(name), dst, len) ? TRUE : FALSE;
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

/* Where a block's value starts, relative to the block. */
static uint32_t value_at(const uint8_t *b, uint32_t at)
{
    uint32_t k = at + 4;

    while (b[k]) k++;
    k++;                                    /* the NUL */
    return (k + 3) & ~3u;
}

/*
 * The block under `parent` (an offset into `base`) whose key is the
 * `n`-character name at `key`, or -1. Keys are compared without regard
 * to case, which is how the strings were compared then.
 */
static long child(const uint8_t *base, uint32_t parent, const char *key, int n)
{
    uint32_t end = parent + rd16(base + parent);
    uint32_t at = value_at(base, parent) + rd16(base + parent + 2);

    at = (at + 3) & ~3u;
    while (at + 4 < end) {
        uint16_t cb = rd16(base + at);
        const char *k = (const char *)base + at + 4;
        int i;

        if (cb < 4) break;
        for (i = 0; i < n && k[i] && up(k[i]) == up(key[i]); i++) ;
        if (i == n && !k[n]) return (long)at;
        at = (at + cb + 3) & ~3u;
    }
    return -1;
}

BOOL W16VerQueryValue(DWORD block, DWORD subblock, DWORD buffer, DWORD cb)
{
    const uint8_t *base = (const uint8_t *)w16_ptr(block);
    const char *path = (const char *)w16_ptr(subblock);
    DWORD *out = (DWORD *)w16_ptr(buffer);
    WORD *outlen = (WORD *)w16_ptr(cb);
    uint32_t at = 0, v;

    if (!base || !path || !out) return FALSE;

    while (*path) {
        int n = 0;
        long c;

        while (*path == '\\') path++;
        while (path[n] && path[n] != '\\') n++;
        if (!n) break;
        c = child(base, at, path, n);
        if (c < 0) {
            char k[40];
            int i;

            for (i = 0; i < n && i < (int)sizeof(k) - 1; i++) k[i] = path[i];
            k[i] = 0;
            kprintf("ver: VerQueryValue has no \"%s\"\n", k);
            if (outlen) *outlen = 0;
            return FALSE;
        }
        at = (uint32_t)c;
        path += n;
    }

    v = value_at(base, at);
    *out = (block & 0xFFFF0000u) | (WORD)((block & 0xFFFF) + v);
    if (outlen) *outlen = rd16(base + at + 2);
    return rd16(base + at + 2) ? TRUE : FALSE;
}

/*
 * **WHERE A FILE BEING INSTALLED SHOULD GO**, and whether a copy is
 * already somewhere else. A shared file belongs where Windows keeps
 * shared files - the system directory, unless a copy is already in the
 * Windows directory - and anything else in the application's own. The
 * current copy is looked for in the destination, the Windows directory
 * and the system directory; none found is a zero-length string.
 */
#define VFFF_ISSHAREDFILE  0x0001
#define VFF_CURNEDEST      0x0001
#define VFF_BUFFTOOSMALL   0x0004

static int exists_in(const char *dir, const char *name)
{
    char p[VFS_MAX_PATH];
    struct vfs_dirent e;
    int i = 0, j;

    for (j = 0; dir[j] && i < (int)sizeof(p) - 2; j++) p[i++] = dir[j];
    if (i && p[i - 1] != '\\') p[i++] = '\\';
    for (j = 0; name[j] && i < (int)sizeof(p) - 1; j++) p[i++] = name[j];
    p[i] = 0;
    return vfs_stat(p, &e) == 0;
}

static int same_dir(const char *a, const char *b)
{
    int i = 0, j = 0;

    for (;;) {
        int ca = a[i], cb = b[j];
        if (ca == '\\' && !a[i + 1]) ca = 0;
        if (cb == '\\' && !b[j + 1]) cb = 0;
        if (up(ca) != up(cb)) return 0;
        if (!ca) return 1;
        i++; j++;
    }
}

static int put(char *dst, WORD *len, const char *s)
{
    int n = 0, i;

    while (s[n]) n++;
    if (!dst || !len || *len < n + 1) {
        if (len) *len = (WORD)(n + 1);
        return VFF_BUFFTOOSMALL;
    }
    for (i = 0; i <= n; i++) dst[i] = s[i];
    *len = (WORD)(n + 1);
    return 0;
}

WORD W16VerFindFile(WORD flags, DWORD file, DWORD windir, DWORD appdir,
                    DWORD curdir, DWORD curlen, DWORD destdir, DWORD destlen)
{
    const char *name = (const char *)w16_ptr(file);
    const char *win = (const char *)w16_ptr(windir);
    const char *app = (const char *)w16_ptr(appdir);
    const char *sys = w16_system_dir();
    const char *dest, *cur = "";
    WORD r = 0;

    if (!name) return 0;
    if (!win || !win[0]) win = w16_windows_dir();
    if (!app) app = "";

    if (flags & VFFF_ISSHAREDFILE)
        dest = exists_in(win, name) ? win : sys;
    else
        dest = app;

    if (dest[0] && exists_in(dest, name)) cur = dest;
    else if (exists_in(win, name))        cur = win;
    else if (exists_in(sys, name))        cur = sys;

    if (cur[0] && !same_dir(cur, dest)) r |= VFF_CURNEDEST;
    r |= (WORD)put((char *)w16_ptr(curdir), (WORD *)w16_ptr(curlen), cur);
    r |= (WORD)put((char *)w16_ptr(destdir), (WORD *)w16_ptr(destlen), dest);

    kprintf("ver: VerFindFile(%s\"%s\") goes to \"%s\", current \"%s\"\n",
            (flags & VFFF_ISSHAREDFILE) ? "shared " : "", name, dest, cur);
    return r;
}

/*
 * Against arithmetic, on a block built here: the root with a four-byte
 * value and one child "Sub" holding the string "Hi". Every offset in it
 * was worked out on paper, so the walk, the padding and the pointer
 * arithmetic are each checked rather than agreeing with themselves.
 */
int ver_selftest(void)
{
    static const uint8_t blk[] = {
        /* 0: root, 44 bytes, value 4 */
        44, 0, 4, 0, 'V','S','_','V','E','R','S','I','O','N','_','I','N','F',
        'O', 0,                         /* key ends at 20 */
        0x11, 0x22, 0x33, 0x44,         /* value at 20 */
        /* 24: child, 20 bytes, value 3 */
        20, 0, 3, 0, 'S','u','b', 0,    /* key ends at 32 */
        'H','i', 0, 0,                  /* value at 32, padded */
        0, 0, 0, 0,
    };
    int score = 0;
    long c;

    if (value_at(blk, 0) == 20) score |= 1;
    c = child(blk, 0, "sub", 3);
    if (c == 24) score |= 2;
    if (c == 24 && value_at(blk, 24) == 32 && blk[32] == 'H') score |= 4;
    if (child(blk, 0, "Su", 2) < 0) score |= 8;     /* a prefix is not a key */

    kprintf("ver: selftest %s, %d of 15\n", score == 15 ? "OK" : "WRONG", score);
    return score == 15;
}

/*
 * **THE NAME OF A LANGUAGE**, for the handful an installer of the era
 * asked about; anything else is "Language Neutral", which is what VER
 * answered for a code it did not know. The answer is the length.
 */
WORD W16VerLanguageName(WORD lang, DWORD buf, WORD max)
{
    static const struct { WORD id; const char *name; } names[] = {
        { 0x0409, "English (United States)" }, { 0x0809, "English (British)" },
        { 0x0407, "German" },  { 0x040C, "French" },  { 0x0410, "Italian" },
        { 0x040A, "Spanish (Traditional Sort)" }, { 0x0413, "Dutch" },
        { 0x041D, "Swedish" }, { 0x0414, "Norwegian (Bokmal)" },
        { 0x0406, "Danish" },  { 0x040B, "Finnish" }, { 0x0416, "Portuguese (Brazilian)" },
        { 0x0411, "Japanese" },
    };
    const char *n = "Language Neutral";
    char *out = (char *)w16_ptr(buf);
    int i;

    for (i = 0; i < (int)(sizeof(names) / sizeof(names[0])); i++)
        if (names[i].id == lang) n = names[i].name;
    if (!out || !max) return 0;
    for (i = 0; n[i] && i < max - 1; i++) out[i] = n[i];
    out[i] = 0;
    return (WORD)i;
}

/*
 * **A FILE COPIED INTO PLACE**, expanded through LZEXPAND if it was
 * squeezed - which is VerInstallFile's whole job for a fresh install.
 * What is NOT done is the version comparison: a source older than the
 * file already there would be refused with VIF_SRCOLD in 3.1, and here
 * it is installed. A stated difference, for an installer that only ever
 * installs onto a clean machine.
 */
#define VIF_CANNOTCREATE   0x00000800ul
#define VIF_CANNOTREADSRC  0x00010000ul

DWORD W16VerInstallFile(WORD flags, DWORD srcname, DWORD destname,
                        DWORD srcdir, DWORD destdir, DWORD curdir,
                        DWORD tmpfile, DWORD tmplen)
{
    char src[VFS_MAX_PATH], dst[VFS_MAX_PATH];
    const char *sn = (const char *)w16_ptr(srcname);
    const char *dn = (const char *)w16_ptr(destname);
    const char *sd = (const char *)w16_ptr(srcdir);
    const char *dd = (const char *)w16_ptr(destdir);
    char *tmp = (char *)w16_ptr(tmpfile);
    WORD *tl = (WORD *)w16_ptr(tmplen);
    int i = 0, j, hs, hd;
    LONG n;

    (void)flags; (void)curdir;
    if (!sn || !dn || !sd || !dd) return VIF_CANNOTREADSRC;

    for (j = 0; sd[j] && i < (int)sizeof(src) - 2; j++) src[i++] = sd[j];
    if (i && src[i - 1] != '\\') src[i++] = '\\';
    for (j = 0; sn[j] && i < (int)sizeof(src) - 1; j++) src[i++] = sn[j];
    src[i] = 0;
    i = 0;
    for (j = 0; dd[j] && i < (int)sizeof(dst) - 2; j++) dst[i++] = dd[j];
    if (i && dst[i - 1] != '\\') dst[i++] = '\\';
    for (j = 0; dn[j] && i < (int)sizeof(dst) - 1; j++) dst[i++] = dn[j];
    dst[i] = 0;

    if (tmp && tl && *tl) tmp[0] = 0;
    if (tl) *tl = 1;

    hs = (int)dos_openfile(src, 0, 0);
    if (hs == 0xFFFF) return VIF_CANNOTREADSRC;
    hd = (int)dos_openfile(dst, 0, 0x1000 /* OF_CREATE */);
    if (hd == 0xFFFF) { Win16LClose((WORD)hs); return VIF_CANNOTCREATE; }

    n = W16LZCopy((WORD)hs, (WORD)hd);
    W16LZClose((WORD)hs);
    Win16LClose((WORD)hd);
    kprintf("ver: VerInstallFile %s -> %s, %s\n", src, dst,
            n < 0 ? "failed" : "done");
    return n < 0 ? VIF_CANNOTREADSRC : 0;
}
