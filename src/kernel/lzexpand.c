/*
 * lzexpand.c - LZEXPAND.DLL, written here.
 *
 * **WHAT ASKED FOR IT**: Office 4.2's SETUP.EXE, which imports LZCopy,
 * LZOpenFile and LZClose and nothing else from it. It is the bootstrap
 * that copies the fourteen files SETUP.LST names into a temporary
 * directory and then starts ACMSETUP from there - and LZEXPAND is
 * Windows' own library, not on the CD, because every 1993 installer
 * could count on it. Decision 9 keeps Microsoft's copy out, so this is
 * the library rather than a loader for theirs: the 16.19 answer for
 * LoadLibrary and the 16.29 one for MCI drivers, one library along.
 *
 * **WHAT IT READS**: files squeezed by the era's COMPRESS.EXE, whose
 * format is public: a fourteen-byte header -
 *
 *     "SZDD" 88 F0 27 33     magic
 *     'A'                    the method, the only one there is
 *     c                      the letter the name lost to its '_'
 *     n (4 bytes, LE)        the expanded length
 *
 * - and then LZSS: a control byte whose bits, low first, say whether the
 * next item is a literal byte (1) or a back-reference (0) of two bytes,
 * the low eight bits of a twelve-bit window offset, then its high four
 * and the length less three. The window is 4096 bytes of SPACES and the
 * first byte is written at 4096 - 16, both of which a decoder has to get
 * right before a single file comes out right.
 *
 * **A FILE THAT IS NOT COMPRESSED IS COPIED AS IT IS**, which is what
 * the library promised: an installer calls LZCopy on everything and
 * does not ask first. Office's CD layout is all plain files, so for the
 * caller that asked, the decompressor is the part that does not run.
 *
 * **KWAJ IS NOT READ**. Office's floppy set and the 3.11 media are KWAJ,
 * a later COMPRESS's format with several methods, and their own setup
 * programs decompress it. A KWAJ file handed to this library is copied
 * raw and said so in the log, which is what a library that only knew
 * SZDD would have done with it.
 *
 * An LZ handle is 1024 plus a slot, so it can never be a DOS handle -
 * those are small numbers - and every entry point tells the two apart by
 * the number alone, which is how the caller is entitled to hand either.
 */

#include "lzexpand.h"
#include "dosfs.h"
#include "win16seg.h"
#include "ldt.h"
#include "serial.h"

#define LZ_BIAS     1024
#define LZ_MAX      16
#define LZ_WIN      4096
#define LZ_START    (LZ_WIN - 16)
#define LZ_HDR      14

#define OF_READ     0x0000
#define OF_ACCESS   0x0003
#define OF_PARSE    0x0100
#define OF_DELETE   0x0200
#define OF_CREATE   0x1000
#define OF_EXIST    0x4000

#define HFILE_ERR   0xFFFF

/* Where the compressed bytes come from: a DOS handle, or memory for the
   boot check. */
struct lz_src {
    WORD           handle;
    const uint8_t *mem;
    uint32_t       memlen, mempos;
    uint8_t        buf[512];
    int            len, pos;
};

struct lz_state {
    int      used;
    struct lz_src in;
    uint8_t  win[LZ_WIN];
    int      wpos;
    int      ctrl, bits;
    int      match, msrc;
    uint32_t out, size;
    char     missing;
};

static struct lz_state g_lz[LZ_MAX];

static int src_byte(struct lz_src *s)
{
    if (s->mem) return s->mempos < s->memlen ? s->mem[s->mempos++] : -1;
    if (s->pos >= s->len) {
        s->len = dos_read(s->handle, s->buf, sizeof(s->buf));
        s->pos = 0;
        if (s->len <= 0) { s->len = 0; return -1; }
    }
    return s->buf[s->pos++];
}

/* Back to the first compressed byte, with the window as it starts. */
static void lz_reset(struct lz_state *z)
{
    int i;

    for (i = 0; i < LZ_WIN; i++) z->win[i] = ' ';
    z->wpos = LZ_START;
    z->bits = 0;
    z->match = 0;
    z->out = 0;
    if (z->in.mem) z->in.mempos = LZ_HDR;
    else {
        dos_seek(z->in.handle, LZ_HDR, 0);
        z->in.len = z->in.pos = 0;
    }
}

/* The next expanded byte, or -1 at the end. A back-reference is kept
   half-done between calls, which is what lets LZRead stop anywhere. */
static int lz_byte(struct lz_state *z)
{
    int c;

    if (z->out >= z->size) return -1;

    if (!z->match) {
        if (!z->bits) {
            if ((z->ctrl = src_byte(&z->in)) < 0) return -1;
            z->bits = 8;
        }
        z->bits--;
        if (z->ctrl & 1) {
            z->ctrl >>= 1;
            if ((c = src_byte(&z->in)) < 0) return -1;
            goto emit;
        } else {
            int b1, b2;

            z->ctrl >>= 1;
            if ((b1 = src_byte(&z->in)) < 0) return -1;
            if ((b2 = src_byte(&z->in)) < 0) return -1;
            z->msrc  = b1 | ((b2 & 0xF0) << 4);
            z->match = (b2 & 0x0F) + 3;
        }
    }

    c = z->win[z->msrc];
    z->msrc = (z->msrc + 1) & (LZ_WIN - 1);
    z->match--;

emit:
    z->win[z->wpos] = (uint8_t)c;
    z->wpos = (z->wpos + 1) & (LZ_WIN - 1);
    z->out++;
    return c;
}

/* Reads and checks the header: 1 for SZDD, 0 for anything that is not
   compressed this way, or a negative LZERROR. */
static int lz_header(struct lz_src *s, uint32_t *size, char *missing)
{
    static const uint8_t magic[8] = { 'S','Z','D','D',0x88,0xF0,0x27,0x33 };
    uint8_t h[LZ_HDR];
    int i, c;

    for (i = 0; i < LZ_HDR; i++) {
        if ((c = src_byte(s)) < 0) return 0;      /* too short: plain */
        h[i] = (uint8_t)c;
    }
    if (h[0] == 'K' && h[1] == 'W' && h[2] == 'A' && h[3] == 'J') {
        kprintf("lz: a KWAJ file, which only its own setup expands; "
                "handled as uncompressed\n");
        return 0;
    }
    for (i = 0; i < 8; i++)
        if (h[i] != magic[i]) return 0;
    if (h[8] != 'A') {
        kprintf("lz: SZDD method '%c' is not one there is\n", h[8]);
        return LZERROR_UNKNOWNALG;
    }
    *missing = (char)h[9];
    *size = (uint32_t)h[10] | ((uint32_t)h[11] << 8)
          | ((uint32_t)h[12] << 16) | ((uint32_t)h[13] << 24);
    return 1;
}

static struct lz_state *lz_get(WORD h)
{
    int i = (int)h - LZ_BIAS;

    if (i < 0 || i >= LZ_MAX || !g_lz[i].used) return NULL;
    return &g_lz[i];
}

static int is_lz(WORD h)
{
    return h >= LZ_BIAS && h < LZ_BIAS + LZ_MAX;
}

int W16LZInit(WORD src)
{
    struct lz_src probe;
    uint32_t size = 0;
    char missing = 0;
    int r, i;

    if (is_lz(src)) return lz_get(src) ? (int)src : LZERROR_BADINHANDLE;
    if (dos_seek(src, 0, 0) < 0) return LZERROR_BADINHANDLE;

    probe.handle = src;
    probe.mem = NULL;
    probe.len = probe.pos = 0;
    r = lz_header(&probe, &size, &missing);
    if (r < 0) return r;
    if (r == 0) {
        dos_seek(src, 0, 0);
        return (int)src;
    }

    for (i = 0; i < LZ_MAX; i++) if (!g_lz[i].used) break;
    if (i == LZ_MAX) {
        kprintf("lz: all %d LZ handles are open\n", LZ_MAX);
        return LZERROR_GLOBALLOC;
    }

    g_lz[i].used = 1;
    g_lz[i].in.handle = src;
    g_lz[i].in.mem = NULL;
    g_lz[i].size = size;
    g_lz[i].missing = missing;
    lz_reset(&g_lz[i]);
    kprintf("lz: handle %d is compressed, %u bytes expanded\n",
            (int)src, size);
    return LZ_BIAS + i;
}

/*
 * The name with its last letter replaced by '_', which is how COMPRESS
 * marked a file: FOO.EXE is FOO.EX_, FOO.C is FOO.C_ and FOO is FOO._ .
 */
static int squeezed_name(const char *name, char *out, int max)
{
    int i, dot = -1, n;

    for (n = 0; name[n]; n++) {
        if (name[n] == '.') dot = n;
        if (name[n] == '\\' || name[n] == '/' || name[n] == ':') dot = -1;
    }
    if (n + 3 > max) return 0;
    for (i = 0; i < n; i++) out[i] = name[i];
    if (dot < 0)               { out[n++] = '.'; out[n++] = '_'; }
    else if (n - dot - 1 < 3)  out[n++] = '_';
    else                       out[n - 1] = '_';
    out[n] = 0;
    return 1;
}

int W16LZOpenFile(DWORD name, DWORD ofstruct, WORD style)
{
    const char *path = (const char *)w16_ptr(name);
    char alt[260];
    WORD h;

    if (!path) return LZERROR_BADINHANDLE;

    h = dos_openfile(path, ofstruct, style);

    /* Not there: the same name as COMPRESS would have left it. */
    if (h == HFILE_ERR &&
        !(style & (OF_CREATE | OF_EXIST | OF_PARSE | OF_DELETE)) &&
        (style & OF_ACCESS) == OF_READ &&
        squeezed_name(path, alt, (int)sizeof(alt))) {
        h = dos_openfile(alt, ofstruct, style);
        if (h != HFILE_ERR)
            kprintf("lz: LZOpenFile(\"%s\") found as \"%s\"\n", path, alt);
    }
    if (h == HFILE_ERR) return LZERROR_BADINHANDLE;

    /* Only a file opened for reading may be compressed. */
    if ((style & (OF_CREATE | OF_EXIST | OF_PARSE | OF_DELETE)) ||
        (style & OF_ACCESS) != OF_READ)
        return (int)h;

    {
        int r = W16LZInit(h);
        if (r < 0) Win16LClose(h);
        return r;
    }
}

LONG W16LZSeek(WORD h, LONG off, int origin)
{
    struct lz_state *z;
    LONG at;

    if (!is_lz(h)) return (LONG)dos_seek(h, off, origin);
    if (!(z = lz_get(h))) return LZERROR_BADINHANDLE;

    if (origin == 1)      at = (LONG)z->out + off;
    else if (origin == 2) at = (LONG)z->size + off;
    else                  at = off;
    if (at < 0 || (uint32_t)at > z->size) return LZERROR_BADVALUE;

    if ((uint32_t)at < z->out) lz_reset(z);
    while (z->out < (uint32_t)at)
        if (lz_byte(z) < 0) return LZERROR_READ;
    return at;
}

int W16LZRead(WORD h, DWORD buf, int count)
{
    struct lz_state *z;
    uint16_t sel = (uint16_t)(buf >> 16), off = (uint16_t)buf;
    uint8_t *dst = (uint8_t *)w16_ptr(buf);
    uint32_t room;
    int n = 0, c;

    if (!dst || count < 0) return LZERROR_BADVALUE;
    room = ldt_limit(sel);
    room = (off > room) ? 0 : room - off + 1;
    if ((uint32_t)count > room) count = (int)room;

    if (!is_lz(h)) {
        int r = dos_read(h, dst, (uint32_t)count);
        return r < 0 ? LZERROR_READ : r;
    }
    if (!(z = lz_get(h))) return LZERROR_BADINHANDLE;

    while (n < count && (c = lz_byte(z)) >= 0) dst[n++] = (uint8_t)c;
    return n;
}

void W16LZClose(WORD h)
{
    struct lz_state *z = lz_get(h);

    if (z) {
        Win16LClose(z->in.handle);
        z->used = 0;
    } else if (!is_lz(h)) {
        Win16LClose(h);
    }
}

/*
 * The whole file, expanded or not, from one handle to another. A source
 * that is a plain DOS handle is checked here as LZInit would, because an
 * installer hands over whatever OpenFile gave it - and if that made an
 * LZ slot, the slot is given back without closing the caller's handle.
 */
LONG W16LZCopy(WORD src, WORD dst)
{
    static uint8_t buf[4096];
    struct lz_state *z;
    int made = 0, h, n, c;
    LONG total = 0;

    if (is_lz(src)) {
        if (!(z = lz_get(src))) return LZERROR_BADINHANDLE;
    } else {
        h = W16LZInit(src);
        if (h < 0) return h;
        if (h == (int)src) {
            /* Plain: bytes in, bytes out. */
            while ((n = dos_read(src, buf, sizeof(buf))) > 0) {
                if (dos_write(dst, buf, (uint32_t)n) != n) return LZERROR_WRITE;
                total += n;
            }
            if (n < 0) return LZERROR_READ;
            kprintf("lz: copied %lu bytes, not compressed\n", (unsigned long)total);
            return total;
        }
        z = lz_get((WORD)h);
        made = 1;
    }

    for (;;) {
        n = 0;
        while (n < (int)sizeof(buf) && (c = lz_byte(z)) >= 0)
            buf[n++] = (uint8_t)c;
        if (!n) break;
        if (dos_write(dst, buf, (uint32_t)n) != n) {
            if (made) z->used = 0;
            return LZERROR_WRITE;
        }
        total += n;
    }
    if (z->out != z->size) {
        kprintf("lz: compressed file ended at %u of %u bytes\n",
                z->out, z->size);
        if (made) z->used = 0;
        return LZERROR_READ;
    }
    if (made) z->used = 0;
    kprintf("lz: expanded %lu bytes\n", (unsigned long)total);
    return total;
}

LONG W16CopyLZFile(WORD src, WORD dst)
{
    return W16LZCopy(src, dst);
}

/* Both were for allocating LZCopy's buffers ahead of a run of copies;
   there is nothing to allocate. */
int  W16LZStart(void) { return 1; }
void W16LZDone(void)  { }

/*
 * What the file will be called once expanded: its name with the '_'
 * put back to the letter the header kept. A file that is not compressed
 * keeps its name.
 */
int W16GetExpandedName(DWORD src, DWORD dst)
{
    const char *name = (const char *)w16_ptr(src);
    char *out = (char *)w16_ptr(dst);
    char missing = 0;
    int i, compressed = 0;
    WORD h;

    if (!name || !out) return LZERROR_BADVALUE;

    h = dos_openfile(name, 0, OF_READ);
    if (h != HFILE_ERR) {
        struct lz_src s;
        uint32_t size;

        s.handle = h; s.mem = NULL; s.len = s.pos = 0;
        compressed = lz_header(&s, &size, &missing) == 1;
        Win16LClose(h);
    }

    for (i = 0; name[i] && i < 127; i++) out[i] = name[i];
    out[i] = 0;
    if (compressed && i > 0 && out[i - 1] == '_') {
        if (missing) out[i - 1] = missing;
        else out[--i] = 0;
        if (i > 0 && out[i - 1] == '.') out[i - 1] = 0;
    }
    return 1;
}

int lz_expand_mem(const uint8_t *in, uint32_t n, uint8_t *out, uint32_t max)
{
    static struct lz_state z;
    uint32_t i = 0;
    int r, c;

    z.in.mem = in; z.in.memlen = n; z.in.mempos = 0;
    r = lz_header(&z.in, &z.size, &z.missing);
    if (r <= 0) return r ? r : LZERROR_BADVALUE;
    lz_reset(&z);
    while (i < max && (c = lz_byte(&z)) >= 0) out[i++] = (uint8_t)c;
    return z.out == z.size ? (int)i : LZERROR_READ;
}

/*
 * Against arithmetic, because there is no COMPRESS.EXE here to make a
 * file with: a stream worked out on paper. Three literals A B C, then a
 * back-reference of seven to where the A went - 0xFF0, the window's
 * starting point - which OVERLAPS itself and so must come out ABCABCA;
 * then a reference of three to offset zero, which nothing has written,
 * so it must be three spaces.
 */
int lz_selftest(void)
{
    static const uint8_t good[] = {
        'S','Z','D','D',0x88,0xF0,0x27,0x33,'A','T', 13,0,0,0,
        0x07, 'A','B','C', 0xF0,0xF4, 0x00,0x00,
    };
    static const char want[] = "ABCABCABCA   ";
    uint8_t out[32], bad[sizeof(good)], name[16];
    int score = 0, n, i;

    n = lz_expand_mem(good, sizeof(good), out, sizeof(out));
    if (n == 13) score |= 1;
    for (i = 0; i < 13 && n == 13 && out[i] == (uint8_t)want[i]; i++) ;
    if (i == 13) score |= 2;

    /* A method that is not 'A' is refused rather than guessed at. */
    for (i = 0; i < (int)sizeof(good); i++) bad[i] = good[i];
    bad[8] = 'B';
    if (lz_expand_mem(bad, sizeof(bad), out, sizeof(out)) == LZERROR_UNKNOWNALG)
        score |= 4;

    /* A stream shorter than its header says is a read error, not a
       short file. */
    if (lz_expand_mem(good, sizeof(good) - 2, out, sizeof(out)) == LZERROR_READ)
        score |= 8;

    /* And the names COMPRESS left. */
    if (squeezed_name("SETUP.EXE", (char *)name, 16) &&
        name[8] == '_' && name[9] == 0) score |= 16;
    if (squeezed_name("A.C", (char *)name, 16) &&
        name[3] == '_' && name[4] == 0) score |= 32;
    if (squeezed_name("README", (char *)name, 16) &&
        name[6] == '.' && name[7] == '_' && name[8] == 0) score |= 64;

    kprintf("lz: selftest %s, %d of 127\n", score == 127 ? "OK" : "WRONG",
            score);
    return score == 127;
}
