/*
 * metafile.c - a device context that records, and a player that turns
 * the recording back into calls.
 *
 * See metafile.h for what a record IS: the high byte of its number is
 * how many words the original call pushed, and its parameters are that
 * call's PASCAL stack frame read upwards. Everything below follows from
 * those two sentences, which is why they are stated once there rather
 * than repeated at every case.
 *
 * **THE RECORDING DC HAS NO SURFACE, AND THAT IS THE SAFETY NET.** Its
 * width and height are zero, so `dc_clipped` rejects every pixel before
 * anything dereferences a null pointer - which means a drawing entry
 * point this file forgot to intercept draws nothing rather than
 * faulting. What it does not mean is that such a call is harmless: the
 * record simply is not in the file, and the picture comes back missing
 * a piece. The list of intercepted calls is the measured one - the
 * twenty-six record kinds PRINTMAN.EXE's own metafile contains - and
 * anything outside it is a gap rather than a refusal.
 */

#include "task.h"
#include "metafile.h"
#include "gdiobj.h"
#include "dib.h"
#include "dosfs.h"
#include "font.h"
#include "kalloc.h"
#include "serial.h"
#include "vfs.h"
#include "win16kernel.h"
#include "win16seg.h"

#define META_MAX       16      /* open at once */
#define META_OBJ_MAX   64      /* objects inside one */
#define H_META_TAG     0xC000

struct meta {
    int       in_use;
    int       recording;
    int       by_task;          /* 16-bit code made it; see meta_task_ended */
    uint16_t *w;
    uint32_t  n;                /* words used, header included */
    uint32_t  cap;
    uint32_t  maxrec;
    uint16_t  nobj;
    HGDIOBJ   obj[META_OBJ_MAX];
    HDC       hdc;              /* the recording DC, while one is open */
    char      path[80];         /* a disk metafile, or "" */
    WORD      gsel;             /* the global block GlobalLock copied it to */
};

static struct meta g_mf[META_MAX];

/* There is no libc here, so the places that want a zeroed structure say
   so in a loop rather than through a call that does not exist. */
static void zero(void *p, int n)
{
    uint8_t *b = (uint8_t *)p;
    int i;

    for (i = 0; i < n; i++) b[i] = 0;
}

/*
 * A DWORD inside the word array, which is where `mtSize` and every
 * raster operation live. Written out rather than cast through a packed
 * structure so that nothing here depends on what the compiler does with
 * an unaligned member.
 */
static uint32_t rd32(const uint16_t *w)
{
    return (uint32_t)w[0] | ((uint32_t)w[1] << 16);
}

static void wr32(uint16_t *w, uint32_t v)
{
    w[0] = (uint16_t)v;
    w[1] = (uint16_t)(v >> 16);
}

static HMETAFILE mf_handle(int i)
{
    return (HMETAFILE)(H_META_TAG | (i + 1));
}

static struct meta *mf_get(HMETAFILE h)
{
    int i;

    if ((h & 0xF000) != H_META_TAG) return NULL;
    i = (h & 0x0FFF) - 1;
    if (i < 0 || i >= META_MAX || !g_mf[i].in_use) return NULL;
    return &g_mf[i];
}

static struct meta *mf_alloc(HMETAFILE *out)
{
    int i;

    for (i = 0; i < META_MAX; i++) {
        if (g_mf[i].in_use) continue;
        zero(&g_mf[i], (int)sizeof(g_mf[i]));
        g_mf[i].in_use = 1;
        g_mf[i].by_task = task_cur();
        *out = mf_handle(i);
        return &g_mf[i];
    }
    kprintf("gdi: no room for another metafile\n");
    return NULL;
}

static void mf_free(struct meta *m)
{
    if (m->gsel) {
        while (W16GlobalUnlock(m->gsel)) {}
        W16GlobalFree(m->gsel);
    }
    if (m->w) kfree(m->w);
    zero(m, (int)sizeof(*m));
}

static int mf_room(struct meta *m, uint32_t words)
{
    uint32_t want = m->n + words;
    uint32_t cap = m->cap ? m->cap : 512;
    uint16_t *p;
    uint32_t i;

    if (want <= m->cap) return 1;
    while (cap < want) cap *= 2;

    p = (uint16_t *)kalloc(cap * 2);
    if (!p) {
        kprintf("gdi: metafile cannot grow to %u words\n", cap);
        return 0;
    }
    for (i = 0; i < m->n; i++) p[i] = m->w[i];
    if (m->w) kfree(m->w);
    m->w = p;
    m->cap = cap;
    return 1;
}

/* The nine-word header, rewritten whenever the totals change. */
static void mf_header(struct meta *m)
{
    m->w[0] = m->path[0] ? 2 : 1;
    m->w[1] = 9;
    m->w[2] = META_VERSION_30;
    wr32(&m->w[3], m->n);
    m->w[5] = m->nobj;
    wr32(&m->w[6], m->maxrec);
    m->w[8] = 0;
}

/* ------------------------------------------------------------------ */
/* Recording                                                           */
/* ------------------------------------------------------------------ */

int meta_record_parts(HMETAFILE h, uint16_t fn,
                      const uint16_t *head, int nhead,
                      const void *bytes, int nbytes,
                      const uint16_t *tail, int ntail)
{
    struct meta *m = mf_get(h);
    uint32_t words, bwords;
    uint16_t *rec;
    int i;

    if (!m || !m->recording) return 0;
    if (nhead < 0) nhead = 0;
    if (nbytes < 0) nbytes = 0;
    if (ntail < 0) ntail = 0;

    bwords = ((uint32_t)nbytes + 1) / 2;
    words = 3 + (uint32_t)nhead + bwords + (uint32_t)ntail;
    if (!mf_room(m, words)) return 0;

    rec = &m->w[m->n];
    wr32(rec, words);
    rec[2] = fn;
    for (i = 0; i < nhead; i++) rec[3 + i] = head[i];

    if (nbytes) {
        uint8_t *dst = (uint8_t *)&rec[3 + nhead];
        const uint8_t *src = (const uint8_t *)bytes;

        for (i = 0; i < nbytes; i++) dst[i] = src[i];
        if (nbytes & 1) dst[nbytes] = 0;
    }
    for (i = 0; i < ntail; i++) rec[3 + nhead + bwords + i] = tail[i];

    m->n += words;
    if (words > m->maxrec) m->maxrec = words;
    mf_header(m);
    return 1;
}

int meta_record(HMETAFILE h, uint16_t fn, const uint16_t *parms, int n)
{
    return meta_record_parts(h, fn, parms, n, NULL, 0, NULL, 0);
}

/*
 * **AN OBJECT IS CREATED INTO THE METAFILE THE FIRST TIME IT IS
 * SELECTED**, which is what Windows did and is the only thing that can
 * work: a program makes a pen with CreatePen and the metafile has never
 * heard of it until something draws with it.
 *
 * The font is the one that cannot be recorded faithfully and says so.
 * `CreateFontIndirect` here answers with a stock face - there is one
 * font at one size, which "A font we are allowed to ship" settles - so
 * the handle a program selected carries no LOGFONT to write down. What
 * goes in the record is the font that will actually be DRAWN with,
 * which is the truthful thing to record and is what makes a recording
 * played back here identical to the same calls made directly.
 */
static int mf_create(struct meta *m, HMETAFILE h, HGDIOBJ obj)
{
    uint16_t p[25];
    int style, width, hatch;
    COLORREF colour;
    LOGFONT16 lf;
    int i;

    if (m->nobj >= META_OBJ_MAX) {
        kprintf("gdi: metafile already holds %d objects\n", META_OBJ_MAX);
        return 0;
    }

    switch (gdi_object_kind(obj)) {
    case GDIK_PEN:
        gdi_pen_of((HPEN)obj, &style, &width, &colour);
        p[0] = (uint16_t)style;
        p[1] = (uint16_t)width;
        p[2] = (uint16_t)width;
        p[3] = (uint16_t)colour;
        p[4] = (uint16_t)(colour >> 16);
        if (!meta_record(h, META_CREATEPENINDIRECT, p, 5)) return 0;
        break;

    case GDIK_BRUSH:
        gdi_brush_of((HBRUSH)obj, &style, &hatch, &colour);
        p[0] = (uint16_t)style;
        p[1] = (uint16_t)colour;
        p[2] = (uint16_t)(colour >> 16);
        p[3] = (uint16_t)hatch;
        if (!meta_record(h, META_CREATEBRUSHINDIRECT, p, 4)) return 0;
        break;

    case GDIK_FONT:
        /* What the font was made from - so a recording of a TrueType
           face plays back as that face - and for the system font, its
           own name, which maps back to it. */
        if (!gdi_font_logfont((HFONT)obj, &lf)) zero(&lf, (int)sizeof(lf));
        if (!lf.lfFaceName[0])
            for (i = 0; i < (int)sizeof FONT_FACE_NAME - 1; i++)
                lf.lfFaceName[i] = FONT_FACE_NAME[i];
        if (!meta_record_parts(h, META_CREATEFONTINDIRECT, NULL, 0,
                               &lf, (int)sizeof(lf), NULL, 0))
            return 0;
        break;

    case GDIK_PALETTE: {
        PALETTEENTRY e[16];
        int n = (int)GetPaletteEntries((HPALETTE)obj, 0, 0, NULL);

        if (n > (int)(sizeof(e) / sizeof(e[0]))) n = (int)(sizeof(e) / sizeof(e[0]));
        if (n <= 0) return 0;
        GetPaletteEntries((HPALETTE)obj, 0, (UINT)n, e);
        p[0] = META_VERSION_30;
        p[1] = (uint16_t)n;
        if (!meta_record_parts(h, META_CREATEPALETTE, p, 2,
                               e, n * (int)sizeof(e[0]), NULL, 0))
            return 0;
        break;
    }

    default:
        kprintf("gdi: a metafile cannot record object kind %d\n",
                gdi_object_kind(obj));
        return 0;
    }

    m->obj[m->nobj++] = obj;
    mf_header(m);
    return 1;
}

static int mf_index(struct meta *m, HMETAFILE h, HGDIOBJ obj)
{
    int i;

    for (i = 0; i < m->nobj; i++)
        if (m->obj[i] == obj) return i;
    if (!mf_create(m, h, obj)) return -1;
    return m->nobj - 1;
}

int meta_select(HMETAFILE h, HGDIOBJ obj)
{
    struct meta *m = mf_get(h);
    uint16_t idx;
    int i;

    if (!m || !m->recording) return 0;
    i = mf_index(m, h, obj);
    if (i < 0) return 0;
    idx = (uint16_t)i;
    return meta_record(h, META_SELECTOBJECT, &idx, 1);
}

int meta_select_palette(HMETAFILE h, HGDIOBJ pal)
{
    struct meta *m = mf_get(h);
    uint16_t idx;
    int i;

    if (!m || !m->recording) return 0;
    i = mf_index(m, h, pal);
    if (i < 0) return 0;
    idx = (uint16_t)i;
    return meta_record(h, META_SELECTPALETTE, &idx, 1);
}

/*
 * **A DELETED OBJECT HAS TO LEAVE THE METAFILE AS WELL**, or a handle
 * the heap has since recycled into somebody else's pen is still in the
 * table and the next select of that value records the wrong index.
 * There are at most sixteen open metafiles, so asking all of them costs
 * a loop rather than a design.
 *
 * The slot is emptied and NOT reused, because **an index in a metafile
 * is assigned by the order of the create records** - see the player,
 * where the same fact is what makes an unrecognised create still take a
 * slot.
 */
void meta_deleted(HGDIOBJ obj)
{
    int i, j;

    for (i = 0; i < META_MAX; i++) {
        struct meta *m = &g_mf[i];
        if (!m->in_use || !m->recording) continue;
        for (j = 0; j < m->nobj; j++) {
            uint16_t idx;
            if (m->obj[j] != obj) continue;
            idx = (uint16_t)j;
            meta_record(mf_handle(i), META_DELETEOBJECT, &idx, 1);
            m->obj[j] = 0;
        }
    }
}

/* ------------------------------------------------------------------ */
/* The four that make one                                              */
/* ------------------------------------------------------------------ */

HDC CreateMetaFile(const char *path)
{
    HMETAFILE h;
    struct meta *m = mf_alloc(&h);
    HDC hdc;
    int i;

    if (!m) return 0;

    if (path && path[0]) {
        for (i = 0; path[i] && i < (int)sizeof(m->path) - 1; i++)
            m->path[i] = path[i];
        m->path[i] = 0;
    }

    if (!mf_room(m, 9)) { mf_free(m); return 0; }
    m->n = 9;
    mf_header(m);
    m->recording = 1;

    hdc = dc_create_meta(h);
    if (!hdc) { mf_free(m); return 0; }
    m->hdc = hdc;
    return hdc;
}

/*
 * **A DISK METAFILE IS WRITTEN WHOLE AT THE CLOSE**, which is the same
 * reasoning 16.23 recorded for an INI write: the header carries totals
 * that are not known until the last record has gone in, so a file
 * written progressively has to be seeked back over anyway - and a
 * rewrite is the only version that cannot leave a file half edited.
 */
HMETAFILE CloseMetaFile(HDC hdc)
{
    HMETAFILE h = dc_meta(hdc);
    struct meta *m = mf_get(h);
    uint16_t end[1];

    if (!m || !m->recording) {
        kprintf("gdi: CloseMetaFile on a DC that is not recording\n");
        return 0;
    }

    (void)end;
    meta_record(h, META_EOF, NULL, 0);
    m->recording = 0;
    m->hdc = 0;
    dc_end_meta(hdc);

    if (m->path[0]) {
        char joined[VFS_MAX_PATH];
        const char *p = dos_resolve(m->path, joined, (int)sizeof(joined));
        struct vfs_file *f;

        if (vfs_create(p, &f) == 0) {
            vfs_write(f, m->w, m->n * 2);
            vfs_close(f);
        } else {
            kprintf("gdi: CloseMetaFile cannot write \"%s\"\n", p);
        }
    }

    kprintf("gdi: metafile closed, %u words, %u object(s)\n",
            m->n, m->nobj);
    return h;
}

BOOL DeleteMetaFile(HMETAFILE hmf)
{
    struct meta *m = mf_get(hmf);

    if (!m) return FALSE;
    if (m->recording) {
        kprintf("gdi: DeleteMetaFile while still recording\n");
        return FALSE;
    }
    mf_free(m);
    return TRUE;
}

/*
 * A metafile off the disk. **A .WMF usually carries a PLACEABLE header**
 * - twenty-two bytes of bounding box and an aspect ratio in front of the
 * real one, with the key 0x9AC6CDD7 - which is a convention rather than
 * part of the format, so it is recognised and stepped over rather than
 * refused. Nothing here writes one.
 */
HMETAFILE GetMetaFile(const char *path)
{
    char joined[VFS_MAX_PATH];
    const char *p;
    struct vfs_file *f;
    uint8_t hdr[22];
    HMETAFILE h;
    struct meta *m;
    uint32_t words;
    int got;

    if (!path || !path[0]) return 0;
    p = dos_resolve(path, joined, (int)sizeof(joined));
    if (vfs_open(p, &f) != 0) {
        kprintf("gdi: GetMetaFile(\"%s\") not found\n", p);
        return 0;
    }

    got = vfs_read(f, hdr, 22);
    if (got < 18) { vfs_close(f); return 0; }

    if (rd32((const uint16_t *)hdr) == META_PLACEABLE_KEY) {
        /* The real header starts at 22; what we already read past it
           has to be put back by seeking rather than parsed twice. */
        if (vfs_seek(f, 22, 0) < 0) { vfs_close(f); return 0; }
        if (vfs_read(f, hdr, 18) < 18) { vfs_close(f); return 0; }
    } else if (vfs_seek(f, 0, 0) < 0 || vfs_read(f, hdr, 18) < 18) {
        vfs_close(f);
        return 0;
    }

    words = rd32((const uint16_t *)(hdr + 6));
    if (hdr[2] != 9 || words < 9 || words > 1u << 22) {
        kprintf("gdi: \"%s\" is not a metafile\n", p);
        vfs_close(f);
        return 0;
    }

    m = mf_alloc(&h);
    if (!m) { vfs_close(f); return 0; }
    if (!mf_room(m, words)) { mf_free(m); vfs_close(f); return 0; }

    for (got = 0; got < 9; got++)
        m->w[got] = (uint16_t)(hdr[got * 2] | (hdr[got * 2 + 1] << 8));
    if (vfs_read(f, &m->w[9], (words - 9) * 2) < (int)((words - 9) * 2)) {
        kprintf("gdi: \"%s\" is shorter than its header says\n", p);
        mf_free(m);
        vfs_close(f);
        return 0;
    }
    vfs_close(f);

    m->n = words;
    m->nobj = m->w[5];
    m->maxrec = rd32(&m->w[6]);
    return h;
}

HMETAFILE CopyMetaFile(HMETAFILE src, const char *path)
{
    struct meta *s = mf_get(src);
    struct meta *d;
    HMETAFILE h;
    uint32_t i;

    if (!s) return 0;
    d = mf_alloc(&h);
    if (!d) return 0;
    if (!mf_room(d, s->n)) { mf_free(d); return 0; }
    for (i = 0; i < s->n; i++) d->w[i] = s->w[i];
    d->n = s->n;
    d->nobj = s->nobj;
    d->maxrec = s->maxrec;

    if (path && path[0]) {
        char joined[VFS_MAX_PATH];
        const char *p;
        struct vfs_file *f;

        for (i = 0; path[i] && i < sizeof(d->path) - 1; i++)
            d->path[i] = path[i];
        d->path[i] = 0;
        p = dos_resolve(d->path, joined, (int)sizeof(joined));
        mf_header(d);
        if (vfs_create(p, &f) == 0) {
            vfs_write(f, d->w, d->n * 2);
            vfs_close(f);
        }
    }
    return h;
}

/*
 * **THE BITS ARE A GLOBAL BLOCK, AND WHICH SIDE OWNS THEM IS THE WHOLE
 * OF THESE TWO CALLS.** SetMetaFileBits takes what arrived on the
 * clipboard and makes a metafile of it; GetMetaFileBits gives the caller
 * a handle it may put on the clipboard and must not free afterwards.
 * The clipboard in 16.10 is the only other place in this kernel that holds
 * a global block it did not allocate, and it is holding one for exactly
 * the same reason.
 *
 * In Windows an HMETAFILE for a memory metafile WAS the global handle.
 * Here it is a handle of its own, on the same terms 16.17 settled for an
 * HDROP: a program cannot look inside one, so what it is is ours to
 * choose, and choosing a separate handle is what lets the player read a
 * metafile that came off a disk and one that came off the clipboard
 * through one path.
 */
/*
 * **AND A PROGRAM DOES LOOK INSIDE ONE**, which the paragraph above
 * said it could not: PowerPoint 4 locks the HMETAFILE it has just closed
 * and reads the records through the pointer, which in 3.1 was simply the
 * memory the metafile lived in. Refused, the pointer was null and
 * PowerPoint faulted on its first read. So the global calls accept a
 * metafile handle: the first lock copies its words into a global block
 * that belongs to the metafile, and the lock, the size and the unlock
 * are that block's. A GlobalFree of the handle is a DeleteMetaFile.
 */
WORD meta_global(WORD h)
{
    struct meta *m = mf_get((HMETAFILE)h);
    uint8_t *p;
    uint32_t i;

    if (!m || m->recording) return 0;
    if (m->gsel) return m->gsel;
    if (m->n * 2 > 0x10000) {
        kprintf("gdi: a metafile of %u bytes does not fit one segment\n",
                m->n * 2);
        return 0;
    }
    mf_header(m);
    m->gsel = W16GlobalAlloc(0x0042, m->n * 2);     /* GMEM_MOVEABLE|ZEROINIT */
    if (!m->gsel) return 0;
    p = (uint8_t *)w16_ptr((DWORD)m->gsel << 16);
    if (!p) return 0;
    for (i = 0; i < m->n; i++) {
        p[i * 2] = (uint8_t)m->w[i];
        p[i * 2 + 1] = (uint8_t)(m->w[i] >> 8);
    }
    return m->gsel;
}

int meta_is(WORD h)
{
    return mf_get((HMETAFILE)h) != NULL;
}

DWORD meta_bytes(WORD h)
{
    struct meta *m = mf_get((HMETAFILE)h);

    return m ? m->n * 2 : 0;
}

const uint16_t *meta_bits(HMETAFILE hmf, uint32_t *words)
{
    struct meta *m = mf_get(hmf);

    if (!m) return NULL;
    if (words) *words = m->n;
    return m->w;
}

HMETAFILE meta_from_bits(const uint16_t *words, uint32_t nwords)
{
    HMETAFILE h;
    struct meta *m;
    uint32_t claimed, i;

    if (!words || nwords < 9) return 0;
    if (words[1] != 9) {
        kprintf("gdi: SetMetaFileBits on something that is not a metafile\n");
        return 0;
    }
    claimed = rd32(&words[3]);
    if (claimed < 9 || claimed > nwords) claimed = nwords;

    m = mf_alloc(&h);
    if (!m) return 0;
    if (!mf_room(m, claimed)) { mf_free(m); return 0; }
    for (i = 0; i < claimed; i++) m->w[i] = words[i];
    m->n = claimed;
    m->nobj = m->w[5];
    m->maxrec = rd32(&m->w[6]);
    return h;
}

uint32_t meta_first(HMETAFILE hmf)
{
    struct meta *m = mf_get(hmf);

    return (m && m->n > 9) ? 9 : 0;
}

uint32_t meta_next(HMETAFILE hmf, uint32_t off)
{
    struct meta *m = mf_get(hmf);
    uint32_t size;

    if (!m || off < 9 || off + 3 > m->n) return 0;
    size = rd32(&m->w[off]);
    if (size < 3 || off + size > m->n) return 0;
    if (m->w[off + 2] == META_EOF) return 0;
    return off + size;
}

uint32_t meta_objects(HMETAFILE hmf)
{
    struct meta *m = mf_get(hmf);

    return m ? m->nobj : 0;
}

uint32_t meta_maxrecord(HMETAFILE hmf)
{
    struct meta *m = mf_get(hmf);

    return m ? m->maxrec : 0;
}

/* ------------------------------------------------------------------ */
/* Playing                                                             */
/* ------------------------------------------------------------------ */

static int is_create(uint16_t fn)
{
    switch (fn) {
    case META_CREATEPENINDIRECT:
    case META_CREATEFONTINDIRECT:
    case META_CREATEBRUSHINDIRECT:
    case META_CREATEBITMAPINDIRECT:
    case META_CREATEPATTERNBRUSH:
    case META_DIBCREATEPATTERNBRUSH:
    case META_CREATEPALETTE:
    case META_CREATEREGION:
    case 0x00F8:                        /* META_CREATEBRUSH */
    case 0x06FE:                        /* META_CREATEBITMAP */
        return 1;
    default:
        return 0;
    }
}

/*
 * **AN INDEX IS ASSIGNED BY THE ORDER OF THE CREATE RECORDS, SO A
 * CREATE THIS PLAYER DOES NOT UNDERSTAND MUST STILL TAKE A SLOT.**
 *
 * Skipping one is the obvious thing to do with a record nobody can
 * perform and it is the one thing that cannot be done: every object
 * created afterwards would move down by one, and the next
 * META_SELECTOBJECT would select somebody else's pen. The picture then
 * comes out drawn in the wrong colour with nothing anywhere to say why,
 * which is the failure shape this project keeps meeting.
 */
static int slot_for(HGDIOBJ *table, int ntable)
{
    int i;

    for (i = 0; i < ntable; i++)
        if (!table[i]) return i;
    return -1;
}

static void put_obj(HGDIOBJ *table, int ntable, HGDIOBJ o)
{
    int i = slot_for(table, ntable);

    if (i < 0) {
        kprintf("gdi: metafile has more objects than the table holds\n");
        if (o) DeleteObject(o);
        return;
    }
    table[i] = o;
}

/* An object slot that holds nothing: an unrecognised create, which has
   to occupy its place. -1 rather than 0, because 0 means empty. */
#define META_EMPTY   ((HGDIOBJ)0xFFFF)

static void play_text(HDC hdc, const uint16_t *p, int np)
{
    int count = (int)p[0];
    int swords = (count + 1) / 2;
    const char *s = (const char *)&p[1];

    if (count < 0 || 1 + swords + 2 > np) return;
    TextOut(hdc, (int16_t)p[1 + swords + 1], (int16_t)p[1 + swords],
            s, count);
}

/*
 * META_EXTTEXTOUT, whose layout was MEASURED rather than derived - see
 * metafile.h. Y, X, the count and the options, then a rectangle when
 * the options say there is one, then the string.
 */
#define ETO_OPAQUE   0x0002
#define ETO_CLIPPED  0x0004

static void play_exttext(HDC hdc, const uint16_t *p, int np)
{
    int y = (int16_t)p[0], x = (int16_t)p[1];
    int count = (int)p[2];
    UINT opts = p[3];
    int at = 4;

    if (np < 4) return;
    if (opts & (ETO_OPAQUE | ETO_CLIPPED)) at += 4;
    if (at + (count + 1) / 2 > np) return;
    TextOut(hdc, x, y, (const char *)&p[at], count);
}

static void play_dib_stretch(HDC hdc, const uint16_t *p, int np)
{
    DWORD rop = (DWORD)p[0] | ((DWORD)p[1] << 16);
    UINT usage = p[2];
    int sh = (int16_t)p[3], sw = (int16_t)p[4];
    int sy = (int16_t)p[5], sx = (int16_t)p[6];
    int dh = (int16_t)p[7], dw = (int16_t)p[8];
    int dy = (int16_t)p[9], dx = (int16_t)p[10];
    const void *bmi = &p[11];

    if (np < 12) return;
    StretchDIBits(hdc, dx, dy, dw, dh, sx, sy, sw, sh,
                  NULL, bmi, usage, rop);
}

BOOL meta_play_record(HDC hdc, HGDIOBJ *table, int ntable,
                      const uint16_t *rec)
{
    uint32_t size = rd32(rec);
    uint16_t fn = rec[2];
    const uint16_t *p = rec + 3;
    int np = (int)size - 3;
    static uint16_t said[8];
    int i;

    if (size < 3) return FALSE;

    switch (fn) {
    case META_EOF:            return TRUE;

    case META_SAVEDC:         SaveDC(hdc); return TRUE;
    case META_RESTOREDC:
        if (np >= 1) RestoreDC(hdc, (int16_t)p[0]);
        return TRUE;

    case META_SETBKMODE:      SetBkMode(hdc, (int16_t)p[0]); return TRUE;
    case META_SETMAPMODE:     SetMapMode(hdc, (int16_t)p[0]); return TRUE;
    case META_SETROP2:        SetROP2(hdc, (int16_t)p[0]); return TRUE;
    case META_SETPOLYFILLMODE: SetPolyFillMode(hdc, (int16_t)p[0]); return TRUE;
    case META_SETSTRETCHBLTMODE: SetStretchBltMode(hdc, (int16_t)p[0]);
        return TRUE;
    case META_SETTEXTALIGN:   SetTextAlign(hdc, p[0]); return TRUE;

    case META_SETBKCOLOR:
        SetBkColor(hdc, (COLORREF)p[0] | ((COLORREF)p[1] << 16));
        return TRUE;
    case META_SETTEXTCOLOR:
        SetTextColor(hdc, (COLORREF)p[0] | ((COLORREF)p[1] << 16));
        return TRUE;

    case META_SETWINDOWORG:   SetWindowOrg(hdc, (int16_t)p[1], (int16_t)p[0]);
        return TRUE;
    /* The extra and the break count, stored the other way round like
       every record's - PowerPoint's slide pictures carry one. */
    case META_SETTEXTJUSTIFICATION:
        SetTextJustification(hdc, (int16_t)p[1], (int16_t)p[0]);
        return TRUE;
    case META_SETWINDOWEXT:   SetWindowExt(hdc, (int16_t)p[1], (int16_t)p[0]);
        return TRUE;
    case META_SETVIEWPORTORG: SetViewportOrg(hdc, (int16_t)p[1], (int16_t)p[0]);
        return TRUE;
    case META_SETVIEWPORTEXT: SetViewportExt(hdc, (int16_t)p[1], (int16_t)p[0]);
        return TRUE;

    case META_MOVETO:         MoveTo(hdc, (int16_t)p[1], (int16_t)p[0]);
        return TRUE;
    case META_LINETO:         LineTo(hdc, (int16_t)p[1], (int16_t)p[0]);
        return TRUE;

    case META_RECTANGLE:
        Rectangle(hdc, (int16_t)p[3], (int16_t)p[2],
                       (int16_t)p[1], (int16_t)p[0]);
        return TRUE;
    case META_ELLIPSE:
        Ellipse(hdc, (int16_t)p[3], (int16_t)p[2],
                     (int16_t)p[1], (int16_t)p[0]);
        return TRUE;
    case META_ROUNDRECT:
        RoundRect(hdc, (int16_t)p[5], (int16_t)p[4],
                       (int16_t)p[3], (int16_t)p[2],
                       (int16_t)p[1], (int16_t)p[0]);
        return TRUE;
    case META_SETPIXEL:
        SetPixel(hdc, (int16_t)p[3], (int16_t)p[2],
                 (COLORREF)p[0] | ((COLORREF)p[1] << 16));
        return TRUE;
    case META_PATBLT:
        PatBlt(hdc, (int16_t)p[5], (int16_t)p[4],
                    (int16_t)p[3], (int16_t)p[2],
                    (DWORD)p[0] | ((DWORD)p[1] << 16));
        return TRUE;

    case META_INTERSECTCLIPRECT:
        IntersectClipRect(hdc, (int16_t)p[3], (int16_t)p[2],
                               (int16_t)p[1], (int16_t)p[0]);
        return TRUE;
    case META_EXCLUDECLIPRECT:
        ExcludeClipRect(hdc, (int16_t)p[3], (int16_t)p[2],
                             (int16_t)p[1], (int16_t)p[0]);
        return TRUE;
    case META_OFFSETCLIPRGN:
        OffsetClipRgn(hdc, (int16_t)p[1], (int16_t)p[0]);
        return TRUE;

    case META_POLYLINE:
    case META_POLYGON: {
        int n = (int16_t)p[0];
        if (n < 2 || 1 + n * 2 > np) return TRUE;
        if (fn == META_POLYLINE) Polyline(hdc, (const POINT *)&p[1], n);
        else                     Polygon(hdc, (const POINT *)&p[1], n);
        return TRUE;
    }

    case META_TEXTOUT:        play_text(hdc, p, np); return TRUE;
    case META_EXTTEXTOUT:     play_exttext(hdc, p, np); return TRUE;
    case META_STRETCHDIB:     play_dib_stretch(hdc, p, np); return TRUE;

    case META_SELECTOBJECT: {
        int idx = (int16_t)p[0];
        if (idx < 0 || idx >= ntable) return TRUE;
        if (table[idx] && table[idx] != META_EMPTY)
            SelectObject(hdc, table[idx]);
        return TRUE;
    }

    case META_SELECTPALETTE: {
        int idx = (int16_t)p[0];
        if (idx < 0 || idx >= ntable) return TRUE;
        if (table[idx] && table[idx] != META_EMPTY)
            SelectPalette(hdc, (HPALETTE)table[idx], FALSE);
        return TRUE;
    }

    case META_REALIZEPALETTE: RealizePalette(hdc); return TRUE;

    case META_DELETEOBJECT: {
        int idx = (int16_t)p[0];
        if (idx < 0 || idx >= ntable || !table[idx]) return TRUE;
        if (table[idx] != META_EMPTY) DeleteObject(table[idx]);
        table[idx] = 0;
        return TRUE;
    }

    case META_CREATEPENINDIRECT: {
        COLORREF c = (COLORREF)p[3] | ((COLORREF)p[4] << 16);
        if (np < 5) { put_obj(table, ntable, META_EMPTY); return TRUE; }
        put_obj(table, ntable, CreatePen((int16_t)p[0], (int16_t)p[1], c));
        return TRUE;
    }

    case META_CREATEBRUSHINDIRECT: {
        COLORREF c = (COLORREF)p[1] | ((COLORREF)p[2] << 16);
        HBRUSH b;
        if (np < 4) { put_obj(table, ntable, META_EMPTY); return TRUE; }
        if (p[0] == BS_HATCHED)     b = CreateHatchBrush((int16_t)p[3], c);
        else if (p[0] == BS_NULL)   b = (HBRUSH)GetStockObject(NULL_BRUSH);
        else                        b = CreateSolidBrush(c);
        put_obj(table, ntable, (HGDIOBJ)b);
        return TRUE;
    }

    case META_CREATEFONTINDIRECT: {
        LOGFONT16 lf;
        int bytes = np * 2;
        zero(&lf, (int)sizeof(lf));
        if (bytes > (int)sizeof(lf)) bytes = (int)sizeof(lf);
        for (i = 0; i < bytes; i++)
            ((uint8_t *)&lf)[i] = ((const uint8_t *)p)[i];
        lf.lfFaceName[LF_FACESIZE - 1] = 0;
        put_obj(table, ntable, (HGDIOBJ)gdi_create_font(&lf));
        return TRUE;
    }

    case META_CREATEPALETTE:
        if (np < 2) { put_obj(table, ntable, META_EMPTY); return TRUE; }
        put_obj(table, ntable,
                (HGDIOBJ)CreatePalette((const LOGPALETTE16 *)p));
        return TRUE;

    case META_ESCAPE:
        /* Printer escapes, which is what a metafile recorded for a page
           carries. There is no printer here and printing is a non-goal,
           so the record is stepped over rather than refused: an escape
           that cannot be performed is what a display driver did with
           one too. */
        return TRUE;

    default:
        if (is_create(fn)) put_obj(table, ntable, META_EMPTY);
        for (i = 0; i < 8; i++) {
            if (said[i] == fn) return TRUE;
            if (said[i]) continue;
            said[i] = fn;
            kprintf("gdi: metafile record 0x%x is not implemented%s\n",
                    fn, is_create(fn) ? " (its object slot is kept)" : "");
            break;
        }
        return TRUE;
    }
}

BOOL PlayMetaFile(HDC hdc, HMETAFILE hmf)
{
    struct meta *m = mf_get(hmf);
    HGDIOBJ table[META_OBJ_MAX];
    HPEN pen0;
    HBRUSH brush0;
    HFONT font0;
    uint32_t off;
    int i;

    if (!m || m->recording) return FALSE;

    for (i = 0; i < META_OBJ_MAX; i++) table[i] = 0;

    /*
     * **A METAFILE MUST LEAVE THE DC AS IT FOUND IT.** It selects its
     * own pens and fonts and the caller's are still selected when it
     * ends, so the objects it created cannot be deleted until they have
     * been selected out of. SaveDC and RestoreDC are what the
     * documentation tells an application to do around one, and doing it
     * here as well is what makes the deletes below safe.
     */
    SaveDC(hdc);
    pen0 = (HPEN)GetStockObject(BLACK_PEN);
    brush0 = (HBRUSH)GetStockObject(WHITE_BRUSH);
    font0 = (HFONT)GetStockObject(SYSTEM_FONT);

    for (off = meta_first(hmf); off; off = meta_next(hmf, off))
        meta_play_record(hdc, table, META_OBJ_MAX, &m->w[off]);

    SelectObject(hdc, (HGDIOBJ)pen0);
    SelectObject(hdc, (HGDIOBJ)brush0);
    SelectObject(hdc, (HGDIOBJ)font0);
    for (i = 0; i < META_OBJ_MAX; i++)
        if (table[i] && table[i] != META_EMPTY) DeleteObject(table[i]);

    RestoreDC(hdc, -1);
    return TRUE;
}

/* ------------------------------------------------------------------ */


/*
 * The sweep, written beside the table rather than after the bug - which
 * 16.23 did for the first time and this is the second. A metafile a
 * program made and never deleted is a leak of the words as well as of
 * the slot, and there are sixteen slots.
 */
void meta_task_ended(int task)
{
    int i, n = 0;

    for (i = 0; i < META_MAX; i++) {
        if (!g_mf[i].in_use || !task || g_mf[i].by_task != task) continue;
        mf_free(&g_mf[i]);
        n++;
    }
    if (n) kprintf("gdi: %d metafile(s) the task left behind\n", n);
}

/* ------------------------------------------------------------------ */
/* The check                                                           */
/* ------------------------------------------------------------------ */

/*
 * **RECORD, PLAY, AND COMPARE AGAINST THE SAME CALLS MADE DIRECTLY.**
 *
 * That is the whole design of this check and it is stronger than most
 * in this project, because the metafile is the ONLY difference between
 * the two pictures: the same sequence of GDI calls reaches the same
 * rasteriser either way, so every pixel that differs is the recording's
 * doing. A record whose parameters read in the wrong order draws
 * somewhere else; one whose object index is wrong draws in the wrong
 * colour; one that is skipped leaves a hole. None of the three can pass.
 *
 * Two memory DCs of the same size, one drawn into directly and one
 * played into, and the answer is how many of the 64x48 pixels agree.
 */
#define TW  64
#define TH  48

static void draw_the_picture(HDC hdc)
{
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(255, 0, 0));
    HBRUSH brush = CreateSolidBrush(RGB(0, 128, 255));
    POINT pts[3];

    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(0, 255, 0));
    SelectObject(hdc, (HGDIOBJ)pen);
    SelectObject(hdc, (HGDIOBJ)brush);

    Rectangle(hdc, 4, 4, 30, 20);
    MoveTo(hdc, 2, 40);
    LineTo(hdc, 60, 44);
    SetPixel(hdc, 62, 2, RGB(255, 255, 0));
    TextOut(hdc, 33, 6, "Wm", 2);

    pts[0].x = 40; pts[0].y = 24;
    pts[1].x = 60; pts[1].y = 24;
    pts[2].x = 50; pts[2].y = 38;
    Polygon(hdc, pts, 3);

    SelectObject(hdc, GetStockObject(BLACK_PEN));
    SelectObject(hdc, GetStockObject(WHITE_BRUSH));
    DeleteObject((HGDIOBJ)pen);
    DeleteObject((HGDIOBJ)brush);
}

static HDC scratch_dc(HBITMAP *bm)
{
    HDC hdc = CreateCompatibleDC(0);

    if (!hdc) return 0;
    *bm = CreateCompatibleBitmap(hdc, TW, TH);
    if (!*bm) { DeleteDC(hdc); return 0; }
    SelectObject(hdc, (HGDIOBJ)*bm);
    PatBlt(hdc, 0, 0, TW, TH, WHITENESS);
    return hdc;
}

int meta_selftest(void)
{
    HDC direct = 0, played = 0, rec;
    HBITMAP b1 = 0, b2 = 0;
    HMETAFILE hmf;
    int pass = 0, total = 0, same = 0, x, y;
    uint32_t words = 0;

    direct = scratch_dc(&b1);
    played = scratch_dc(&b2);
    if (!direct || !played) goto done;

    draw_the_picture(direct);

    rec = CreateMetaFile(NULL);
    total++;
    if (!rec) { kprintf("mf: CreateMetaFile refused\n"); goto done; }
    pass++;

    draw_the_picture(rec);
    hmf = CloseMetaFile(rec);

    total++;
    if (!hmf) { kprintf("mf: CloseMetaFile refused\n"); goto done; }
    pass++;

    /*
     * **A METAFILE HAS NO STOCK OBJECTS**, which is why this expects
     * four rather than the two the picture creates. Selecting
     * `GetStockObject(BLACK_PEN)` back at the end has to record a
     * CREATEPENINDIRECT like any other pen: the file is played into a
     * DC whose stock objects are not the recorder's, and an index is
     * all a record can name.
     *
     * The check said two on its first run and the code was right, which
     * is the eleventh time in this project that the failing thing was
     * the check.
     */
    total++;
    if (meta_objects(hmf) == 4) pass++;
    else kprintf("mf: %u objects recorded, wanted 4\n", meta_objects(hmf));

    total++;
    meta_bits(hmf, &words);
    if (words > 20) pass++;
    else kprintf("mf: %u words recorded\n", words);

    PlayMetaFile(played, hmf);

    for (y = 0; y < TH; y++)
        for (x = 0; x < TW; x++)
            if (GetPixel(direct, x, y) == GetPixel(played, x, y)) same++;

    total++;
    if (same == TW * TH) pass++;
    else kprintf("mf: %d of %d pixels agree after a round trip\n",
                 same, TW * TH);

    /* And the bits survive a trip out to a global block and back, which
       is the path the clipboard uses. */
    total++;
    {
        const uint16_t *w = meta_bits(hmf, &words);
        HMETAFILE copy = meta_from_bits(w, words);
        uint32_t n2 = 0;

        if (copy && meta_bits(copy, &n2) && n2 == words) pass++;
        else kprintf("mf: SetMetaFileBits round trip gave %u of %u\n",
                     n2, words);
        if (copy) DeleteMetaFile(copy);
    }

    /*
     * **AND THE HANDLE CAN BE LOCKED**, which is what PowerPoint does
     * with a metafile it has just closed: the pointer is the metafile,
     * header first, GlobalSize is its length in bytes, and the same lock
     * twice is the same block.
     */
    total++;
    {
        DWORD fp = W16GlobalLock((WORD)hmf);
        DWORD fp2 = W16GlobalLock((WORD)hmf);
        const uint8_t *p = (const uint8_t *)w16_ptr(fp);
        const uint16_t *w = meta_bits(hmf, &words);

        if (fp && fp == fp2 && p && w
            && W16GlobalSize((WORD)hmf) == (DWORD)words * 2
            && (uint32_t)(p[0] | (p[1] << 8)) == w[0] && p[2] == 9
            && (uint32_t)(p[6] | (p[7] << 8)) == ((uint32_t)words & 0xFFFF))
            pass++;
        else
            kprintf("mf: GlobalLock on a metafile handle gave %08x\n", fp);
        W16GlobalUnlock((WORD)hmf);
        W16GlobalUnlock((WORD)hmf);
    }

    /* And GlobalFree on it is a DeleteMetaFile. */
    total++;
    if (W16GlobalFree((WORD)hmf) == 0 && !meta_is((WORD)hmf)) pass++;
    else {
        kprintf("mf: GlobalFree did not take the metafile\n");
        DeleteMetaFile(hmf);
    }

done:
    if (direct) DeleteDC(direct);
    if (played) DeleteDC(played);
    if (b1) DeleteObject((HGDIOBJ)b1);
    if (b2) DeleteObject((HGDIOBJ)b2);

    kprintf("mf: %d of %d checks passed\n", pass, total);
    return pass == total;
}
