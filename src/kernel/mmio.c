/*
 * mmio.c - MMSYSTEM's chunked file I/O, milestone 16.31.
 *
 * See mmio.h for what this is and why it is two things behind one name.
 * The short form is that the whole file is the buffer: a MEMORY file
 * already is one, and a disk file is read into one at open and written
 * back at close, so there is one cursor and one set of chunk
 * operations rather than two of each.
 *
 * **WHAT THAT COSTS, STATED RATHER THAN HIDDEN.** A file larger than
 * MMIO_MAX_FILE is refused by name rather than streamed, and a file
 * opened to read is read entirely at open even by a caller that wants
 * one chunk of it. That is 16.29's trade for MCI, made again for the
 * same reason: the distribution's own WAVs are between five and sixteen
 * kilobytes and the memory floor is four gigabytes.
 */

#include "task.h"
#include "types.h"
#include "mmio.h"
#include "vfs.h"
#include "dosfs.h"
#include "win16.h"
#include "win16seg.h"
#include "win16kernel.h"
#include "serial.h"
#include "kalloc.h"

/*
 * Eight, and every one of them given back when the task ends.
 *
 * **A FIXED-SIZE TABLE WITH NOTHING THAT FREES A SLOT IS A COUNTDOWN**,
 * which this project has now found the hard way six times and written
 * beside the table three times - the registry in 16.23, the icons in
 * 16.27 and here. What is different about this one is the same thing
 * that was different about the metafiles: a leaked slot is a leaked
 * BLOCK as well, because a disk file's buffer is a global allocation
 * and a dirty one has not been written back.
 */
#define MMIO_FILES 8

struct mmio {
    int      in_use;
    int      task;
    DWORD    flags;         /* as opened */
    DWORD    ioproc;        /* FOURCC_MEM, or 0 for a file */

    /*
     * The buffer, which IS the file. `sel` is a Win16 selector in every
     * case - ours for a disk file, the caller's for a memory one - so
     * `pchBuffer` is a far pointer the program can dereference and
     * mmioGetInfo has something true to say.
     */
    WORD     sel;
    uint32_t off;           /* offset of byte 0 within that selector */
    uint32_t cap;           /* cchBuffer */
    uint32_t len;           /* valid bytes, which is pchEndRead */
    uint32_t pos;           /* pchNext */
    uint32_t grow;          /* adwInfo[0], the memory file's expansion */
    int      own;           /* we allocated the block, so we free it */
    int      dirty;         /* a disk file whose buffer has been written */

    char     path[128];
};

static struct mmio g_mmio[MMIO_FILES];

static struct mmio *mmio_of(WORD h)
{
    int i = (int)h - 1;

    if (i < 0 || i >= MMIO_FILES || !g_mmio[i].in_use) return NULL;
    return &g_mmio[i];
}

/* The flat address of byte `at` of the file. */
static uint8_t *mem_at(struct mmio *m, uint32_t at)
{
    DWORD far_ptr = ((DWORD)m->sel << 16) | ((m->off + at) & 0xFFFF);

    return (uint8_t *)w16_ptr(far_ptr);
}

static DWORD far_of(struct mmio *m, uint32_t at)
{
    return ((DWORD)m->sel << 16) | ((m->off + at) & 0xFFFF);
}

/* ------------------------------------------------------------------ */
/* Opening                                                            */
/* ------------------------------------------------------------------ */

static struct mmio *slot(void)
{
    int i;

    for (i = 0; i < MMIO_FILES; i++)
        if (!g_mmio[i].in_use) return &g_mmio[i];

    kprintf("mmio: all %d handles are open\n", MMIO_FILES);
    return NULL;
}

static void copy_path(struct mmio *m, const char *p)
{
    int i = 0;

    while (p && p[i] && i < (int)sizeof(m->path) - 1) {
        m->path[i] = p[i];
        i++;
    }
    m->path[i] = 0;
}

/*
 * A disk file, read whole into a global block. The block is the
 * program's to look at through mmioGetInfo, which is why it is a Win16
 * allocation rather than a kalloc.
 */
static WORD open_file(struct mmio *m, const char *path, DWORD flags)
{
    struct vfs_file *f = 0;
    char  joined[160];
    const char *full = dos_resolve(path, joined, (int)sizeof(joined));
    uint32_t size = 0;
    WORD  handle;
    DWORD fp;

    if (flags & MMIO_CREATE) {
        if (vfs_create(full, &f) != 0 || !f) {
            kprintf("mmio: cannot create \"%s\"\n", full);
            return MMIOERR_CANNOTOPEN;
        }
        vfs_close(f);
        size = 0;
    } else {
        if (vfs_open(full, &f) != 0 || !f) return MMIOERR_FILENOTFOUND;
        size = f->size;
        if (size > MMIO_MAX_FILE) {
            vfs_close(f);
            kprintf("mmio: \"%s\" is %u bytes, which is past the %u this "
                    "reads whole\n", full, size, MMIO_MAX_FILE);
            return MMIOERR_OUTOFMEMORY;
        }
    }

    /*
     * A segment describes at most 64K, which is what bounds a file this
     * can offer the program as a far pointer. Larger is refused by name
     * rather than handed over as a pointer that wraps at the limit -
     * 16.5's rule for GlobalAlloc, one module along.
     */
    if (size > 0xFF00u) {
        if (f) vfs_close(f);
        kprintf("mmio: \"%s\" is %u bytes and a selector describes at "
                "most 64K\n", full, size);
        return MMIOERR_OUTOFMEMORY;
    }

    handle = W16GlobalAlloc(0x0002 /* GMEM_MOVEABLE */,
                            size ? size : 1u);
    if (!handle) {
        if (f) vfs_close(f);
        return MMIOERR_OUTOFMEMORY;
    }
    fp = W16GlobalLock(handle);
    if (!fp) {
        W16GlobalFree(handle);
        if (f) vfs_close(f);
        return MMIOERR_OUTOFMEMORY;
    }

    m->sel = (WORD)(fp >> 16);
    m->off = fp & 0xFFFF;
    m->cap = size ? size : 1u;
    m->len = size;
    m->pos = 0;
    m->own = 1;

    if (f) {
        if (size && vfs_read(f, mem_at(m, 0), size) != (int)size) {
            vfs_close(f);
            W16GlobalFree(handle);
            return MMIOERR_CANNOTREAD;
        }
        vfs_close(f);
    }

    copy_path(m, full);
    return 0;
}

/*
 * A memory file, whose buffer the CALLER supplies. Nothing is allocated
 * and nothing is freed: `pchBuffer` is a block the program made and
 * locked, and what this owes it is only that the block it gets back
 * from mmioGetInfo is the current one.
 */
static WORD open_mem(struct mmio *m, struct mmioinfo16 *info, DWORD flags)
{
    if (!info->pchBuffer || info->cchBuffer <= 0) {
        kprintf("mmio: a 'MEM ' file with no buffer\n");
        return MMIOERR_CANNOTOPEN;
    }

    m->sel  = (WORD)(info->pchBuffer >> 16);
    m->off  = info->pchBuffer & 0xFFFF;
    m->cap  = (uint32_t)info->cchBuffer;
    m->len  = m->cap;           /* all of it is readable, which is what a
                                   memory file means by pchEndRead */
    m->pos  = 0;
    m->grow = info->adwInfo[0];
    m->own  = 0;

    if ((flags & 3) != MMIO_READ && !m->grow)
        kprintf("mmio: a writable 'MEM ' file with adwInfo[0] zero cannot "
                "grow past %u bytes\n", m->cap);
    return 0;
}

WORD W16mmioOpen(DWORD name, DWORD info, DWORD flags)
{
    struct mmioinfo16 *in = (struct mmioinfo16 *)w16_ptr(info);
    const char *path = (const char *)w16_ptr(name);
    struct mmio *m;
    WORD err;

    /*
     * MMIO_PARSE, MMIO_EXIST, MMIO_DELETE and MMIO_GETTEMP are the
     * filename half of the call rather than the I/O half, and nothing
     * in the distribution passes one. Refused by name, so that a caller
     * which does is told rather than handed a file it did not ask for.
     */
    if (flags & (MMIO_PARSE | MMIO_EXIST | MMIO_DELETE | MMIO_GETTEMP)) {
        kprintf("mmio: mmioOpen flags 0x%08x - PARSE, EXIST, DELETE and "
                "GETTEMP are not here\n", flags);
        if (in) in->wErrorRet = MMIOERR_CANNOTOPEN;
        return 0;
    }

    m = slot();
    if (!m) {
        if (in) in->wErrorRet = MMIOERR_OUTOFMEMORY;
        return 0;
    }

    m->in_use = 1;
    m->task   = task_cur();
    m->flags  = flags;
    m->ioproc = in ? in->fccIOProc : 0;
    m->dirty  = 0;
    m->grow   = 0;
    m->path[0] = 0;

    if (in && in->fccIOProc == FOURCC_MEM)
        err = open_mem(m, in, flags);
    else if (in && in->fccIOProc && in->fccIOProc != MMIO_FOURCC('D','O','S',' ')) {
        kprintf("mmio: I/O procedure '%c%c%c%c' is not one this kernel "
                "has\n", (char)(in->fccIOProc), (char)(in->fccIOProc >> 8),
                (char)(in->fccIOProc >> 16), (char)(in->fccIOProc >> 24));
        err = MMIOERR_CANNOTOPEN;
    } else if (!path || !path[0]) {
        kprintf("mmio: mmioOpen with no filename and no 'MEM ' buffer\n");
        err = MMIOERR_CANNOTOPEN;
    } else {
        m->ioproc = 0;
        err = open_file(m, path, flags);
    }

    if (err) {
        m->in_use = 0;
        if (in) in->wErrorRet = err;
        return 0;
    }

    if (in) in->wErrorRet = 0;
    return (WORD)((m - g_mmio) + 1);
}

/* ------------------------------------------------------------------ */
/* Closing, and the write-back that goes with it                      */
/* ------------------------------------------------------------------ */

static WORD write_back(struct mmio *m)
{
    struct vfs_file *f = 0;

    if (!m->dirty || !m->path[0]) return 0;

    if (vfs_create(m->path, &f) != 0 || !f) {
        kprintf("mmio: cannot write \"%s\" back\n", m->path);
        return MMIOERR_CANNOTWRITE;
    }
    if (m->len && vfs_write(f, mem_at(m, 0), m->len) != (int)m->len) {
        vfs_close(f);
        return MMIOERR_CANNOTWRITE;
    }
    vfs_close(f);
    m->dirty = 0;
    kprintf("mmio: \"%s\" written, %u bytes\n", m->path, m->len);
    return 0;
}

WORD W16mmioClose(WORD h, WORD flags)
{
    struct mmio *m = mmio_of(h);
    WORD err;

    (void)flags;
    if (!m) return MMIOERR_CANNOTCLOSE;

    err = write_back(m);

    /*
     * **UNLOCKED BEFORE IT IS FREED.** The buffer was locked when it was
     * made, because that is how a far pointer into it is obtained, and
     * `GlobalFree` says so about a block still locked - which is right,
     * because a locked block is one somebody claims to be holding a
     * pointer into.
     */
    if (m->own && m->sel) {
        W16GlobalUnlock(m->sel);
        W16GlobalFree(m->sel);
    }
    m->in_use = 0;
    return err;
}

WORD W16mmioFlush(WORD h, WORD flags)
{
    struct mmio *m = mmio_of(h);

    (void)flags;
    if (!m) return MMIOERR_CANNOTWRITE;
    return write_back(m);
}

/* ------------------------------------------------------------------ */
/* Reading, writing and seeking                                       */
/* ------------------------------------------------------------------ */

LONG W16mmioRead(WORD h, DWORD buf, LONG n)
{
    struct mmio *m = mmio_of(h);
    uint8_t *dst = (uint8_t *)w16_ptr(buf);
    uint32_t want, i;

    if (!m || !dst || n <= 0) return -1;

    want = (uint32_t)n;
    if (m->pos >= m->len) return 0;
    if (want > m->len - m->pos) want = m->len - m->pos;

    for (i = 0; i < want; i++) dst[i] = mem_at(m, m->pos + i)[0];
    m->pos += want;
    return (LONG)want;
}

/*
 * Growing, which is the memory file's whole reason for existing.
 *
 * **THE BLOCK MAY MOVE, AND THAT IS WHY mmioGetInfo IS IMPORTED.**
 * Until 17.9 `W16GlobalReAlloc` answered with a NEW handle when it grew,
 * so the selector the program locked was not the one it had afterwards.
 * It keeps the handle now, moving the block by rewriting the descriptor -
 * so the selector usually survives, and mmioGetInfo still tells the
 * truth either way.
 *
 * **AND THE LOCK GOES WITH THE HANDLE.** A kept handle keeps its lock
 * count, so locking it again here would leave it a level deeper on
 * every growth and refuse the free at close. Only a block that really
 * is new is locked.
 */
static int grow_to(struct mmio *m, uint32_t need)
{
    uint32_t want = m->cap;
    WORD fresh;
    DWORD fp;

    if (need <= m->cap) return 1;
    if (!m->grow && !m->own) return 0;

    while (want < need) {
        uint32_t step = m->grow ? m->grow : m->cap;

        if (!step) step = 1024;
        if (want > 0xFF00u - step) break;
        want += step;
    }
    if (want < need || want > 0xFF00u) return 0;

    fresh = W16GlobalReAlloc(m->sel, want, 0x0002 /* GMEM_MOVEABLE */);
    if (!fresh) return 0;

    fp = (fresh == m->sel) ? ((DWORD)fresh << 16) | m->off
                           : W16GlobalLock(fresh);
    if (!fp) return 0;

    m->sel = (WORD)(fp >> 16);
    m->off = fp & 0xFFFF;
    m->cap = want;
    return 1;
}

LONG W16mmioWrite(WORD h, DWORD buf, LONG n)
{
    struct mmio *m = mmio_of(h);
    const uint8_t *src = (const uint8_t *)w16_ptr(buf);
    uint32_t i;

    if (!m || !src || n < 0) return -1;
    if ((m->flags & 3) == MMIO_READ) return -1;
    if (n == 0) return 0;

    if (m->pos + (uint32_t)n > m->cap && !grow_to(m, m->pos + (uint32_t)n)) {
        kprintf("mmio: cannot expand past %u bytes\n", m->cap);
        return -1;
    }

    for (i = 0; i < (uint32_t)n; i++) mem_at(m, m->pos + i)[0] = src[i];
    m->pos += (uint32_t)n;
    if (m->pos > m->len) m->len = m->pos;
    m->dirty = 1;
    return n;
}

LONG W16mmioSeek(WORD h, LONG off, int origin)
{
    struct mmio *m = mmio_of(h);
    int32_t at;

    if (!m) return -1;

    switch (origin) {
    case MMIO_SEEK_SET: at = off; break;
    case MMIO_SEEK_CUR: at = (int32_t)m->pos + off; break;
    case MMIO_SEEK_END: at = (int32_t)m->len + off; break;
    default: return -1;
    }
    if (at < 0) return -1;

    /*
     * Seeking PAST the end is legal and is how a chunk is reserved: the
     * bytes between are not written until something writes them, which
     * for a buffer that is already allocated means they are already
     * there.
     */
    if ((uint32_t)at > m->cap && !grow_to(m, (uint32_t)at)) return -1;
    m->pos = (uint32_t)at;
    return (LONG)m->pos;
}

/* ------------------------------------------------------------------ */
/* What the caller may see of the buffer                              */
/* ------------------------------------------------------------------ */

static void fill_info(struct mmio *m, struct mmioinfo16 *in)
{
    int i;

    in->dwFlags     = m->flags | (m->own ? MMIO_ALLOCBUF : 0);
    in->fccIOProc   = m->ioproc;
    in->pIOProc     = 0;
    in->wErrorRet   = 0;
    in->htask       = 0;
    in->cchBuffer   = (LONG)m->cap;
    in->pchBuffer   = far_of(m, 0);
    in->pchNext     = far_of(m, m->pos);
    in->pchEndRead  = far_of(m, m->len);
    in->pchEndWrite = far_of(m, m->cap);
    in->lBufOffset  = 0;
    in->lDiskOffset = (LONG)m->pos;
    for (i = 0; i < 3; i++) in->adwInfo[i] = 0;
    in->adwInfo[0]  = m->grow;
    in->dwReserved1 = 0;
    in->dwReserved2 = 0;
    in->hmmio       = (WORD)((m - g_mmio) + 1);
}

WORD W16mmioGetInfo(WORD h, DWORD info, WORD flags)
{
    struct mmio *m = mmio_of(h);
    struct mmioinfo16 *in = (struct mmioinfo16 *)w16_ptr(info);

    (void)flags;
    if (!m || !in) return MMIOERR_CANNOTREAD;
    fill_info(m, in);
    return 0;
}

/*
 * The way back: a caller that walked the buffer itself writes pchNext
 * back and this is where the cursor learns about it. With the whole
 * file in the buffer there is nothing else to reconcile, which is why
 * mmioAdvance below is the same three lines.
 */
static WORD take_next(struct mmio *m, struct mmioinfo16 *in)
{
    uint32_t next;

    if (!in->pchNext) return 0;
    if ((WORD)(in->pchNext >> 16) != m->sel) return MMIOERR_CANNOTSEEK;

    next = (in->pchNext & 0xFFFF) - m->off;
    if (next > m->cap) return MMIOERR_CANNOTSEEK;
    m->pos = next;
    if (m->pos > m->len) m->len = m->pos;
    return 0;
}

WORD W16mmioSetInfo(WORD h, DWORD info, WORD flags)
{
    struct mmio *m = mmio_of(h);
    struct mmioinfo16 *in = (struct mmioinfo16 *)w16_ptr(info);

    (void)flags;
    if (!m || !in) return MMIOERR_CANNOTWRITE;
    return take_next(m, in);
}

WORD W16mmioAdvance(WORD h, DWORD info, WORD flags)
{
    struct mmio *m = mmio_of(h);
    struct mmioinfo16 *in = (struct mmioinfo16 *)w16_ptr(info);
    WORD err;

    if (!m) return MMIOERR_CANNOTREAD;
    if (!in) return 0;

    err = take_next(m, in);
    if (err) return err;
    if (flags & MMIO_EMPTYBUF) m->dirty = 1;

    /* There is never anything to fetch: the buffer is the file. */
    fill_info(m, in);
    return 0;
}

WORD W16mmioSetBuffer(WORD h, DWORD buf, LONG len, WORD flags)
{
    (void)buf; (void)len; (void)flags;
    if (!mmio_of(h)) return MMIOERR_CANNOTWRITE;
    /*
     * A refusal rather than a pretence: the buffer here IS the file, so
     * handing this one a different block would mean copying the file
     * into it and losing whatever the caller has already written. It is
     * imported by nothing in the distribution.
     */
    kprintf("mmio: mmioSetBuffer - the buffer here is the file, and is "
            "not one a caller may replace\n");
    return MMIOERR_CANNOTWRITE;
}

DWORD W16mmioInstallIOProc(DWORD fcc, DWORD proc, DWORD flags)
{
    (void)proc; (void)flags;
    kprintf("mmio: mmioInstallIOProc('%c%c%c%c') - the I/O procedures "
            "here are the two built in\n",
            (char)fcc, (char)(fcc >> 8), (char)(fcc >> 16), (char)(fcc >> 24));
    return 0;
}

LONG W16mmioSendMessage(WORD h, WORD msg, LONG p1, LONG p2)
{
    (void)h; (void)p1; (void)p2;
    kprintf("mmio: mmioSendMessage(%u) - there is no installable I/O "
            "procedure to send one to\n", (uint32_t)msg);
    return 0;
}

WORD W16mmioRename(DWORD from, DWORD to, DWORD info, DWORD flags)
{
    (void)from; (void)to; (void)info; (void)flags;
    /* Imported by MCIWAVE.DRV, which this kernel replaces rather than
       loads, and by nothing else in the distribution. */
    kprintf("mmio: mmioRename - not here\n");
    return MMIOERR_CANNOTOPEN;
}

DWORD W16mmioStringToFOURCC(DWORD s, WORD flags)
{
    const char *p = (const char *)w16_ptr(s);
    char c[4];
    int i;

    for (i = 0; i < 4; i++) {
        char ch = (p && p[i]) ? p[i] : ' ';

        if ((flags & 0x0010 /* MMIO_TOUPPER */) && ch >= 'a' && ch <= 'z')
            ch = (char)(ch - 'a' + 'A');
        c[i] = ch;
        if (p && !p[i]) {
            for (; i < 4; i++) c[i] = ' ';
            break;
        }
    }
    return MMIO_FOURCC(c[0], c[1], c[2], c[3]);
}

/* ------------------------------------------------------------------ */
/* Chunks                                                             */
/* ------------------------------------------------------------------ */

/*
 * **A CHUNK IS EIGHT BYTES AND SOMETIMES TWELVE**, and which decides
 * where its data starts: 'RIFF' and 'LIST' carry a form type after the
 * size and everything else does not. That is the one thing about the
 * format a reader has to branch on, and it is the same rule riff.c
 * follows - which is why riff.c is still its own file: it has no VFS,
 * no handles and no MMIO in it, so it can be checked on a fabricated
 * image the way region.c is checked on a pixel grid.
 *
 * And the second: **a chunk's size does not count its pad byte.** An
 * odd-length chunk is followed by one, and a reader that skips the size
 * alone finds the next chunk one byte out - a header made of the last
 * byte of data and the first three of a name.
 */
static uint32_t rd32(struct mmio *m, uint32_t at)
{
    const uint8_t *p = mem_at(m, at);

    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr32(struct mmio *m, uint32_t at, uint32_t v)
{
    uint8_t *p = mem_at(m, at);

    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static int header_at(struct mmio *m, uint32_t at, uint32_t end,
                     struct mmckinfo16 *ck)
{
    if (at + 8 > end) return 0;

    ck->ckid    = rd32(m, at);
    ck->cksize  = rd32(m, at + 4);
    ck->fccType = 0;
    ck->dwFlags = 0;

    if (ck->ckid == FOURCC_RIFF || ck->ckid == FOURCC_LIST) {
        if (at + 12 > end) return 0;
        ck->fccType = rd32(m, at + 8);
        ck->dwDataOffset = at + 12;
    } else {
        ck->dwDataOffset = at + 8;
    }
    return 1;
}

WORD W16mmioDescend(WORD h, DWORD ck, DWORD parent, WORD flags)
{
    struct mmio *m = mmio_of(h);
    struct mmckinfo16 *out = (struct mmckinfo16 *)w16_ptr(ck);
    const struct mmckinfo16 *up =
        parent ? (const struct mmckinfo16 *)w16_ptr(parent) : NULL;
    uint32_t at, end;
    DWORD want_id = 0, want_type = 0;

    if (!m || !out) return MMIOERR_CHUNKNOTFOUND;

    if (flags & MMIO_FINDCHUNK)      want_id   = out->ckid;
    else if (flags & MMIO_FINDRIFF)  { want_id = FOURCC_RIFF;
                                       want_type = out->fccType; }
    else if (flags & MMIO_FINDLIST)  { want_id = FOURCC_LIST;
                                       want_type = out->fccType; }

    at  = m->pos;
    end = m->len;

    /*
     * **A PARENT BOUNDS THE SEARCH AND STARTS IT.** Descending into a
     * subchunk of a chunk the caller already has means looking inside
     * that chunk and nowhere else - so a name that is not there is
     * MMIOERR_CHUNKNOTFOUND rather than the next chunk of the file,
     * which is a plausible wrong answer of exactly the kind this
     * project keeps meeting.
     */
    if (up) {
        uint32_t stop = up->dwDataOffset + up->cksize;

        if (at < up->dwDataOffset) at = up->dwDataOffset;
        if (stop < end) end = stop;
    }

    for (;;) {
        struct mmckinfo16 got;

        if (!header_at(m, at, end, &got)) return MMIOERR_CHUNKNOTFOUND;

        if (!want_id
            || (got.ckid == want_id
                && (!want_type || got.fccType == want_type))) {
            *out = got;
            m->pos = got.dwDataOffset;
            return 0;
        }

        at = got.dwDataOffset + got.cksize;
        at += (got.cksize & 1);         /* the pad byte */
        if (at <= got.dwDataOffset) return MMIOERR_CHUNKNOTFOUND;
    }
}

WORD W16mmioAscend(WORD h, DWORD ck, WORD flags)
{
    struct mmio *m = mmio_of(h);
    struct mmckinfo16 *c = (struct mmckinfo16 *)w16_ptr(ck);
    uint32_t end;

    (void)flags;
    if (!m || !c) return MMIOERR_CANNOTSEEK;

    /*
     * **A CHUNK THIS PROGRAM CREATED HAS NO SIZE IN IT YET**, which is
     * what MMIO_DIRTY means and is the whole reason mmioAscend exists
     * rather than a seek: the size is not known until the data has been
     * written, so it is filled in on the way out.
     */
    if (c->dwFlags & MMIO_DIRTY) {
        int form = (c->ckid == FOURCC_RIFF || c->ckid == FOURCC_LIST);
        uint32_t head = c->dwDataOffset - (form ? 12u : 8u);
        uint32_t size;

        if (m->pos < c->dwDataOffset) return MMIOERR_CANNOTSEEK;

        /*
         * The size is counted from the END of the size field, so a
         * 'RIFF' or a 'LIST' includes its own form type in it and an
         * ordinary chunk does not.
         */
        size = m->pos - c->dwDataOffset + (form ? 4u : 0u);
        wr32(m, head + 4, size);
        c->cksize = size;
        c->dwFlags &= ~(DWORD)MMIO_DIRTY;
        m->dirty = 1;

        /* And the pad byte, which is part of the chunk's footprint and
           not of its size. */
        if (size & 1) {
            uint8_t zero = 0;

            if (m->pos + 1 <= m->cap || grow_to(m, m->pos + 1)) {
                mem_at(m, m->pos)[0] = zero;
                m->pos++;
                if (m->pos > m->len) m->len = m->pos;
            }
        }
        return 0;
    }

    end = c->dwDataOffset + c->cksize;
    end += (c->cksize & 1);
    if (end > m->cap && !grow_to(m, end)) return MMIOERR_CANNOTSEEK;
    m->pos = end;
    if (m->pos > m->len) m->len = m->pos;
    return 0;
}

WORD W16mmioCreateChunk(WORD h, DWORD ck, WORD flags)
{
    struct mmio *m = mmio_of(h);
    struct mmckinfo16 *c = (struct mmckinfo16 *)w16_ptr(ck);
    uint32_t head, bytes;

    if (!m || !c) return MMIOERR_CANNOTWRITE;
    if ((m->flags & 3) == MMIO_READ) return MMIOERR_CANNOTWRITE;

    if (flags & MMIO_CREATERIFF)      c->ckid = FOURCC_RIFF;
    else if (flags & MMIO_CREATELIST) c->ckid = FOURCC_LIST;

    bytes = (c->ckid == FOURCC_RIFF || c->ckid == FOURCC_LIST) ? 12u : 8u;
    head  = m->pos;

    if (head + bytes > m->cap && !grow_to(m, head + bytes))
        return MMIOERR_CANNOTWRITE;

    wr32(m, head, c->ckid);
    wr32(m, head + 4, c->cksize);
    if (bytes == 12) wr32(m, head + 8, c->fccType);

    c->dwDataOffset = head + bytes;
    c->dwFlags |= MMIO_DIRTY;

    m->pos = c->dwDataOffset;
    if (m->pos > m->len) m->len = m->pos;
    m->dirty = 1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* What a finished task left open                                     */
/* ------------------------------------------------------------------ */

void mmio_task_ended(int task)
{
    int i, n = 0;

    for (i = 0; i < MMIO_FILES; i++) {
        if (!g_mmio[i].in_use || g_mmio[i].task != task) continue;
        W16mmioClose((WORD)(i + 1), 0);
        n++;
    }
    if (n) kprintf("mmio: %d file(s) closed with the task\n", n);
}

/* ------------------------------------------------------------------ */
/* The check                                                          */
/* ------------------------------------------------------------------ */

/*
 * **ON A MEMORY FILE, BECAUSE THAT IS THE HALF A PROGRAM CAN SEE.** A
 * memory file needs no volume, no filename and nothing on a disk, so
 * this runs on a machine with no storage at all - which is the same
 * reason riff.c is checked on an image it builds byte by byte.
 *
 * Fourteen bits, and the two that matter most are the round trip - a
 * RIFF written with mmioCreateChunk and mmioAscend and read back with
 * mmioDescend - and the growth, where the block MOVES and the only way
 * to find it again is to ask.
 */
/*
 * Everything the entry points take is a FAR pointer, so the check has
 * to reach its own structures the way a program would - which is the
 * same thing `drop_selftest` does in 16.17 and `wave_selftest` in 16.28.
 * A check that handed the kernel a flat address would be checking
 * something else.
 *
 * **AND THE STRUCTURES CANNOT BE STATICS.** A segment base is 32 bits
 * in every processor mode and the kernel is linked at
 * 0xFFFFFFFF80100000, so a kernel global has no far pointer that could
 * describe it - `seg_linear` says so and halts rather than truncating,
 * which is how the first version of this check ended the boot. The
 * block is a Win16 allocation out of the low arena and the probe lives
 * INSIDE it, which is what a program's own structures are.
 */
struct mmio_probe {
    struct mmioinfo16 info;
    struct mmckinfo16 riff, fmt, data, fact, no;
    uint8_t bytes[8];
};

#define PF(field) (probe_fp + (DWORD)((const uint8_t *)&p->field \
                                      - (const uint8_t *)p))

void mmio_selftest(void)
{
    struct mmio_probe *p;
    WORD  probe_hnd, buf_hnd, h;
    DWORD probe_fp, buf_fp;
    int   score = 0, i;

    probe_hnd = W16GlobalAlloc(0x0002 /* GMEM_MOVEABLE */,
                               sizeof(struct mmio_probe));
    probe_fp  = probe_hnd ? W16GlobalLock(probe_hnd) : 0;
    buf_hnd   = W16GlobalAlloc(0x0002, 64);
    buf_fp    = buf_hnd ? W16GlobalLock(buf_hnd) : 0;
    if (!probe_fp || !buf_fp) {
        kprintf("mmio: selftest could not allocate, skipped\n");
        return;
    }

    p = (struct mmio_probe *)w16_ptr(probe_fp);
    for (i = 0; i < (int)sizeof(struct mmio_probe); i++)
        ((uint8_t *)p)[i] = 0;

    p->bytes[0] = 1; p->bytes[2] = 1;
    p->bytes[4] = 0x11; p->bytes[5] = 0x2B;

    /* 1. A memory file opens on a buffer the caller supplies. */
    p->info.fccIOProc  = FOURCC_MEM;
    p->info.pchBuffer  = buf_fp;
    p->info.cchBuffer  = 64;
    p->info.adwInfo[0] = 32;                /* the grow step */
    h = W16mmioOpen(0, PF(info), MMIO_READWRITE);
    if (h) score |= 1;
    if (!h) { kprintf("mmio: SELFTEST WRONG, could not open\n"); return; }

    /* 2. A RIFF built with the chunk calls, whose sizes are filled in on
          the way OUT rather than known in advance - which is the whole
          reason mmioAscend exists rather than a seek. */
    p->riff.fccType = MMIO_FOURCC('W', 'A', 'V', 'E');
    if (W16mmioCreateChunk(h, PF(riff), MMIO_CREATERIFF) == 0
        && p->riff.dwDataOffset == 12)
        score |= 2;

    p->fmt.ckid = MMIO_FOURCC('f', 'm', 't', ' ');
    if (W16mmioCreateChunk(h, PF(fmt), 0) == 0
        && p->fmt.dwDataOffset == 20)
        score |= 4;

    if (W16mmioWrite(h, PF(bytes), 8) == 8) score |= 8;
    if (W16mmioAscend(h, PF(fmt), 0) == 0 && p->fmt.cksize == 8)
        score |= 16;

    /* 3. **A CHUNK OF ODD LENGTH IS FOLLOWED BY A PAD BYTE**, and the
          size does not count it. Three bytes of data, so what comes
          next starts one past where the size alone would put it. */
    p->data.ckid = MMIO_FOURCC('d', 'a', 't', 'a');
    W16mmioCreateChunk(h, PF(data), 0);
    W16mmioWrite(h, PF(bytes), 3);
    if (W16mmioAscend(h, PF(data), 0) == 0
        && p->data.cksize == 3
        && W16mmioSeek(h, 0, MMIO_SEEK_CUR)
           == (LONG)(p->data.dwDataOffset + 4))
        score |= 32;

    /*
     * **AND A CHUNK AFTER THE ODD ONE, WHICH IS THE WHOLE POINT OF IT.**
     * 16.29 recorded that the generated CHECK.WAV has its `data` chunk
     * LAST, so ignoring the pad byte does not break playing it - and
     * this check made the same mistake one milestone later: with the
     * pad skipped on purpose in `mmioDescend` it still answered every
     * bit, because nothing came after the odd chunk. Something does
     * now.
     */
    p->fact.ckid = MMIO_FOURCC('f', 'a', 'c', 't');
    W16mmioCreateChunk(h, PF(fact), 0);
    W16mmioWrite(h, PF(bytes), 4);
    W16mmioAscend(h, PF(fact), 0);

    if (W16mmioAscend(h, PF(riff), 0) == 0
        && p->riff.cksize == p->fact.dwDataOffset + 4 - 8)
        score |= 64;

    /* 4. And read back, which is the half a player uses. */
    W16mmioSeek(h, 0, MMIO_SEEK_SET);
    p->riff.fccType = MMIO_FOURCC('W', 'A', 'V', 'E');
    if (W16mmioDescend(h, PF(riff), 0, MMIO_FINDRIFF) == 0
        && p->riff.dwDataOffset == 12)
        score |= 128;

    p->fmt.ckid = MMIO_FOURCC('f', 'm', 't', ' ');
    if (W16mmioDescend(h, PF(fmt), PF(riff), MMIO_FINDCHUNK) == 0
        && p->fmt.cksize == 8)
        score |= 256;

    /* 5. A chunk that is not there is REFUSED rather than answered with
          the next one along, which is the plausible wrong answer. */
    p->no.ckid = MMIO_FOURCC('n', 'o', 'p', 'e');
    W16mmioSeek(h, (LONG)p->riff.dwDataOffset, MMIO_SEEK_SET);
    if (W16mmioDescend(h, PF(no), PF(riff), MMIO_FINDCHUNK)
        == MMIOERR_CHUNKNOTFOUND)
        score |= 512;

    /*
     * 6. The data chunk's three bytes come back - and **A READ IS
     *    BOUNDED BY THE FILE AND NOT BY THE CHUNK**, which is the
     *    caller's job to know and was this check's own mistake twice
     *    over. Asking for eight from a three-byte chunk gets eight,
     *    because on a MEMORY file the whole buffer is the file: that is
     *    what `pchEndRead = pchBuffer + cchBuffer` means and it is why a
     *    reader has to honour cksize itself. What IS clipped is a read
     *    at the end of the buffer.
     */
    p->data.ckid = MMIO_FOURCC('d', 'a', 't', 'a');
    W16mmioSeek(h, (LONG)p->riff.dwDataOffset, MMIO_SEEK_SET);
    p->bytes[0] = p->bytes[1] = p->bytes[2] = 0;
    if (W16mmioDescend(h, PF(data), PF(riff), MMIO_FINDCHUNK) == 0
        && p->data.cksize == 3
        && W16mmioRead(h, PF(bytes), 3) == 3
        && p->bytes[0] == 1 && p->bytes[2] == 1
        && W16mmioRead(h, PF(bytes), 8) == 8
        && W16mmioSeek(h, -2, MMIO_SEEK_END) == 62
        && W16mmioRead(h, PF(bytes), 8) == 2)
        score |= 1024;

    /*
     * 6a. **THE CHUNK PAST THE ODD ONE**, which is what the pad byte is
     *     for. A walk that skips a chunk's size and not its pad lands
     *     one byte short and reads a header made of the last byte of
     *     data and the first three of a name - a plausible refusal
     *     rather than a visible one.
     */
    p->fact.ckid = MMIO_FOURCC('f', 'a', 'c', 't');
    W16mmioSeek(h, (LONG)p->riff.dwDataOffset, MMIO_SEEK_SET);
    if (W16mmioDescend(h, PF(fact), PF(riff), MMIO_FINDCHUNK) == 0
        && p->fact.cksize == 4
        && p->fact.dwDataOffset == p->data.dwDataOffset + 4 + 8)
        score |= 16384;

    /* 7. **THE BLOCK GROWS AND ITS FAR POINTER SURVIVES IT.** Writing
          past cchBuffer expands by adwInfo[0], which reallocates. Until
          17.9 that was a new handle and this bit asserted the pointer
          CHANGED; GlobalReAlloc keeps the handle now, by rewriting the
          descriptor, so the pointer the caller locked is the one it has
          afterwards and mmioGetInfo - SOUNDREC's one call site - says
          so. A pointer that moved would be the old bug back. */
    {
        DWORD before, after;

        W16mmioGetInfo(h, PF(info), 0);
        before = p->info.pchBuffer;

        W16mmioSeek(h, 60, MMIO_SEEK_SET);
        if (W16mmioWrite(h, PF(bytes), 8) == 8) score |= 2048;

        W16mmioGetInfo(h, PF(info), 0);
        after = p->info.pchBuffer;
        if (p->info.cchBuffer >= 68 && after == before) score |= 4096;

        /* And what was written before the move is still there. */
        W16mmioSeek(h, 0, MMIO_SEEK_SET);
        if (W16mmioDescend(h, PF(riff), 0, MMIO_FINDRIFF) == 0
            && p->riff.fccType == MMIO_FOURCC('W', 'A', 'V', 'E'))
            score |= 8192;
    }

    W16mmioClose(h, 0);

    /* The block the memory file was opened on is the CALLER's, so
       closing the file did not free it - and it is not the handle this
       started with, because growing it moved it. */
    W16GlobalUnlock((WORD)(p->info.pchBuffer >> 16));
    W16GlobalFree((WORD)(p->info.pchBuffer >> 16));
    W16GlobalUnlock(probe_hnd);
    W16GlobalFree(probe_hnd);

    if (score == 32767)
        kprintf("mmio: selftest OK, %d of %d\n", score, 32767);
    else
        kprintf("mmio: SELFTEST WRONG, %d of %d\n", score, 32767);
}
