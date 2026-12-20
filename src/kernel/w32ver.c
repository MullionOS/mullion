/*
 * w32ver.c - what Photoshop 3's plug-ins ask for beyond the program
 * itself, stage 5: VERSION's three calls, a file's version resource read
 * in either of its two shapes, and the few KERNEL32 and COMDLG32 calls
 * only a plug-in makes.
 *
 * A version resource is a tree of blocks, each a length, a value length
 * and a key, the value and the children after it on four-byte
 * boundaries. Win16 wrote the key in bytes; Win32 added a type word and
 * wrote it in UTF-16, and counts a text value's length in characters
 * rather than bytes. An NE file carries the first and a PE the second, and
 * VerQueryValueA reads either - a text value of the second converted to
 * bytes in the room GetFileVersionInfoSizeA asked for beyond the block,
 * which is where Windows NT put its own copies.
 */

#include "win32.h"
#include "pe.h"
#include "vfs.h"
#include "dosfs.h"
#include "neres.h"
#include "commdlg.h"
#include "kalloc.h"
#include "serial.h"

#define RT_VERSION_   16
#define VER_FILE_MAX  (16u * 1024 * 1024)

static uint32_t rd16(const uint8_t *b) { return (uint32_t)b[0] | (uint32_t)b[1] << 8; }
static void wr32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16); b[3] = (uint8_t)(v >> 24);
}
static int up(int c) { return (c >= 'a' && c <= 'z') ? c - 'a' + 'A' : c; }

/* A file's version resource, copied into OUT when it is not null: its
   length, or 0 when the file has none. NE and PE both. */
static uint32_t file_version(const char *name, uint8_t *out, uint32_t max)
{
    char joined[VFS_MAX_PATH];
    struct ne_image im;
    struct pe_image pe;
    const uint8_t *res;
    uint8_t *buf, *lay;
    uint32_t size = 0, len = 0, i, rva;
    uint16_t id;

    if (!name || !name[0]) return 0;
    buf = vfs_read_all(dos_resolve(name, joined, (int)sizeof(joined)),
                       VER_FILE_MAX, &size, 0);
    if (!buf) return 0;
    if (pe_probe(buf, size, &pe) == 0 && pe.rsrc_rva && pe.size <= VER_FILE_MAX
        && (lay = (uint8_t *)kalloc(pe.size)) != 0) {
        /* laid out at nought: what pe_resource reads is the image */
        if (pe_load(buf, size, &pe, lay, pe.size, 0) == 0
            && pe_resource(lay, 0, &pe, RT_VERSION_, 0, 1, 0, &rva, &len) == 0
            && rva + len <= pe.size) {
            if (out) for (i = 0; i < len && i < max; i++) out[i] = lay[rva + i];
        } else {
            len = 0;
        }
        kfree(lay);
    } else if (ne_image_open(&im, buf, size) &&
               ne_image_res_enum(&im, RT_VERSION_, 0, &id) == 0 &&
               (res = ne_image_res(&im, RT_VERSION_, NULL, id, NULL, &len)) != NULL) {
        if (out) for (i = 0; i < len && i < max; i++) out[i] = res[i];
    } else {
        len = 0;
    }
    kfree(buf);
    return len;
}

/* Twice the block, so that a text value of a Win32 block has room for
   its bytes beside it. */
uint32_t W32GetFileVersionInfoSizeA(const uint32_t *a)
{
    const char *name = w32_str(a[0]);
    uint32_t *h = a[1] ? (uint32_t *)w32_mem(a[1], 4) : 0;
    uint32_t n = file_version(name, 0, 0);

    if (h) *h = 0;
    kprintf("w32: GetFileVersionInfoSizeA(\"%s\") = %u\n", name ? name : "", n);
    return n ? 2 * n : 0;
}

uint32_t W32GetFileVersionInfoA(const uint32_t *a)
{
    uint8_t *dst = a[3] ? (uint8_t *)w32_mem(a[3], a[2] ? a[2] : 1) : 0;

    return dst && file_version(w32_str(a[0]), dst, a[2]) ? 1 : 0;
}

/* The shape of a block: where its key, value and children are. */
struct vblock { uint32_t at, end, key, value, vlen, kids; int wide; };

static void vblock(const uint8_t *b, uint32_t at, int wide, struct vblock *v)
{
    uint32_t k;

    v->at = at;
    v->wide = wide;
    v->end = at + rd16(b + at);
    v->key = at + (wide ? 6 : 4);
    k = v->key;
    if (wide) { while (rd16(b + k)) k += 2; k += 2; }
    else      { while (b[k]) k++; k++; }
    v->value = (k - at + 3) & ~3u;
    v->value += at;
    v->vlen = rd16(b + at + 2);
    if (wide && rd16(b + at + 4) == 1) v->vlen *= 2;    /* text, in characters */
    v->kids = (v->value + v->vlen - at + 3) & ~3u;
    v->kids += at;
}

static int key_is(const uint8_t *b, const struct vblock *v, const char *key, int n)
{
    uint32_t k = v->key;
    int i;

    for (i = 0; i < n; i++) {
        uint32_t c = v->wide ? rd16(b + k + 2u * (uint32_t)i) : b[k + (uint32_t)i];

        if (!c || up((int)c) != up((uint8_t)key[i])) return 0;
    }
    return v->wide ? !rd16(b + k + 2u * (uint32_t)n) : !b[k + (uint32_t)n];
}

uint32_t W32VerQueryValueA(const uint32_t *a)
{
    const uint8_t *b;
    const char *path = w32_str(a[1]);
    uint32_t *out = a[2] ? (uint32_t *)w32_mem(a[2], 4) : 0;
    uint32_t *outlen = a[3] ? (uint32_t *)w32_mem(a[3], 4) : 0;
    uint32_t total, i;
    struct vblock v;
    int wide;

    if (!a[0] || !path || !out || !(b = (const uint8_t *)w32_mem(a[0], 8))) return 0;
    total = rd16(b);
    if (!total || !(b = (const uint8_t *)w32_mem(a[0], total))) return 0;
    wide = b[6] == 'V' && b[7] == 0;
    vblock(b, 0, wide, &v);

    while (*path) {
        uint32_t at;
        int n = 0, found = 0;

        while (*path == '\\') path++;
        while (path[n] && path[n] != '\\') n++;
        if (!n) break;
        for (at = v.kids; at + 6 < v.end; ) {
            struct vblock c;
            uint32_t len = rd16(b + at);

            if (len < 6 || at + len > total) break;
            vblock(b, at, wide, &c);
            if (key_is(b, &c, path, n)) { v = c; found = 1; break; }
            at = (at + len + 3) & ~3u;
        }
        if (!found) {
            if (outlen) *outlen = 0;
            return 0;
        }
        path += n;
    }
    if (!v.vlen) return 0;
    if (wide && rd16(b + v.at + 4) == 1) {
        /* text: its bytes in the room beyond the block, at half the
           value's own offset there */
        uint8_t *dst = (uint8_t *)w32_mem(a[0] + total + v.value / 2, v.vlen / 2 + 1);

        if (!dst) return 0;
        for (i = 0; i < v.vlen / 2; i++) dst[i] = (uint8_t)rd16(b + v.value + 2 * i);
        dst[i] = 0;
        *out = a[0] + total + v.value / 2;
        if (outlen) *outlen = v.vlen / 2;
        return 1;
    }
    *out = a[0] + v.value;
    if (outlen) *outlen = v.vlen;
    return 1;
}

/* ---- the KERNEL32 and COMDLG32 a plug-in asks for -------------------- */

/* One 486, the addresses the region gives a program, and Win32's own
   64K granularity, which w32_reserve keeps to. */
uint32_t W32GetSystemInfo(const uint32_t *a)
{
    uint8_t *s = (uint8_t *)w32_mem(a[0], 36);
    int i;

    if (!s) return 0;
    for (i = 0; i < 36; i++) s[i] = 0;
    wr32(s + 4, 4096);                      /* dwPageSize                  */
    wr32(s + 8, 0x00010000u);               /* lpMinimumApplicationAddress */
    wr32(s + 12, w32_region_top() - 1);     /* lpMaximumApplicationAddress */
    wr32(s + 16, 1);                        /* dwActiveProcessorMask       */
    wr32(s + 20, 1);                        /* dwNumberOfProcessors        */
    wr32(s + 24, 486);                      /* dwProcessorType             */
    wr32(s + 28, 0x00010000u);              /* dwAllocationGranularity     */
    return 0;
}

uint32_t W32OutputDebugStringA(const uint32_t *a)
{
    const char *s = w32_str(a[0]);

    if (s) kprintf("w32: debug: %s\n", s);
    return 0;
}

/* No thread can be waiting with Win32s's one, so an object waited for
   is one that is ready - the first. */
uint32_t W32WaitForMultipleObjects(const uint32_t *a) { (void)a; return 0; }

uint32_t W32GetFileTitleA(const uint32_t *a)
{
    const char *path = w32_str(a[0]);
    char *out = a[1] ? (char *)w32_mem(a[1], (a[2] & 0xFFFF) ? (a[2] & 0xFFFF) : 1) : 0;

    if (!path || !out) return (uint32_t)-1;
    return (uint32_t)(int32_t)file_title(path, out, (int)(a[2] & 0xFFFF));
}
