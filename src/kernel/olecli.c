/*
 * olecli.c - the OLE CLIENT half, milestone 16.35.
 *
 * See olecli.h for the three measurements this rests on. The short
 * form, because every rule below follows from one of them:
 *
 *   - no client in this distribution dereferences an OLEOBJECT, so the
 *     handle is ours to choose;
 *   - OLE 1.0 activation is DDE between two live tasks and this kernel
 *     never has two, so everything that would reach a server is a
 *     refusal with the API's own code;
 *   - and a STATIC object needs no server at all, so its whole life
 *     works: from the clipboard, drawn, queried, streamed and deleted.
 *
 * **THE CHECK IS IN TWO HALVES AND NEITHER CAN SEE THE OTHER'S
 * FAILURE**, which is 16.32's pairing for the third time.
 * `olecli_selftest` below is the arithmetic - documents, the object
 * table, the clipboard path, the refusals - and it runs on a machine
 * with no disk and no 16-bit code. What it CANNOT reach is the two
 * vtables, because only a 16-bit module can supply one: a stream is
 * the program's own `Get` and `Put`, and a notification is the
 * program's own `CallBack`. Those are `apitest.exe`'s half, and they
 * are the half that says this kernel can call OUT as well as in.
 */

#include "task.h"
#include "types.h"
#include "olecli.h"
#include "win16.h"
#include "win16seg.h"
#include "win16kernel.h"
#include "clipboard.h"
#include "metafile.h"
#include "gdi.h"
#include "dib.h"
#include "gdiobj.h"
#include "serial.h"

#define OLE_DOCS    8
#define OLE_OBJECTS 32

#define OBJ_SIG     0x4F4C4543ul        /* 'OLEC' - see obj_of */

/*
 * METAFILEPICT, measured against the vendor's own windows.h rather than
 * remembered: eight bytes, the mapping mode first and the metafile
 * handle last. It is what a CF_METAFILEPICT handle points at and is
 * the only thing that says how large a pasted picture means to be.
 */
#pragma pack(push, 1)
typedef struct {
    int16_t  mm;
    int16_t  xExt;
    int16_t  yExt;
    uint16_t hMF;
} METAFILEPICT16;
#pragma pack(pop)
typedef char metafilepict_is_8_bytes[sizeof(METAFILEPICT16) == 8 ? 1 : -1];

struct ole_doc {
    int  in_use;
    int  task;
    char cls[48];
    char name[80];
};

struct ole_obj {
    int   in_use;
    int   task;
    int   doc;                  /* index into g_doc, or -1              */
    LONG  type;                 /* OT_STATIC here, always               */
    WORD  sel;                  /* the block the program was handed     */
    DWORD client;               /* its OLECLIENT, for the callback      */
    WORD  fmt;                  /* the presentation format              */
    WORD  data;                 /* and the handle, which THIS OWNS      */
    RECT  bounds;
    WORD  update;
    char  name[80];
    char  cls[48];
};

static struct ole_doc g_doc[OLE_DOCS];
static struct ole_obj g_obj[OLE_OBJECTS];
static int g_said_link;                 /* the refusal, said once       */
static int g_said_server;

/* ------------------------------------------------------------------ */

static void copy_str(char *dst, int max, const char *src)
{
    int i = 0;

    while (src && src[i] && i < max - 1) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

static int str_eq(const char *a, const char *b)
{
    int i = 0;

    if (!a || !b) return 0;
    while (a[i] && a[i] == b[i]) i++;
    return a[i] == b[i];
}

static struct ole_doc *doc_of(LONG h)
{
    int i = (int)h - 1;

    if (i < 0 || i >= OLE_DOCS || !g_doc[i].in_use) return NULL;
    return &g_doc[i];
}

/*
 * **A FAR POINTER IS FOUND BY ITS SELECTOR, NOT TRUSTED.** The program
 * holds a block this file allocated, so the selector is the whole of
 * the identity - and a pointer that names no slot is OLE_ERROR_OBJECT
 * rather than a read of whatever is at that address. That is the same
 * search 16.12 settled for a dialog, and for the same reason: an index
 * written into memory the program can reach is an index the program
 * can corrupt.
 */
static struct ole_obj *obj_of(DWORD lp)
{
    WORD sel = (WORD)((lp >> 16) & 0xFFFF);
    int i;

    if (!sel) return NULL;
    for (i = 0; i < OLE_OBJECTS; i++)
        if (g_obj[i].in_use && g_obj[i].sel == sel) return &g_obj[i];
    return NULL;
}

/* The far pointer a program is given for a slot. */
static DWORD obj_ptr(const struct ole_obj *o)
{
    return (DWORD)o->sel << 16;
}

/*
 * **THE FAR POINTER IS A SHIFT, AND GlobalLock IS NOT USED FOR IT.**
 * 16.5 settled that a global handle IS its selector here, because
 * nothing moves - so the far pointer for a block is the handle shifted
 * up, and `W16GlobalLock` would only add a lock count nothing ever
 * takes off again. That matters rather than being tidy: 16.31 recorded
 * that a block still locked cannot be freed, so a file that locked to
 * read and never unlocked would leak every selector it ever touched,
 * and say so once per free.
 */
static DWORD glob_fp(WORD h)
{
    return (DWORD)h << 16;
}

/*
 * **THE OBJECT OWNS ITS PRESENTATION, SO IT TAKES A COPY.** The
 * clipboard's handle belongs to the clipboard and `EmptyClipboard` is
 * entitled to free it - 16.10 settled that - and an object outlives the
 * paste that made it. A slot pointing at a handle somebody else freed
 * is the plausible wrong answer this project keeps meeting.
 */
static WORD dup_global(WORD src)
{
    DWORD bytes = W16GlobalSize(src);
    WORD dst;
    const uint8_t *s;
    uint8_t *d;
    DWORD i;

    if (!src || !bytes) return 0;
    dst = W16GlobalAlloc(0x0002 /* GMEM_MOVEABLE */, bytes);
    if (!dst) return 0;

    s = (const uint8_t *)w16_ptr(glob_fp(src));
    d = (uint8_t *)w16_ptr(glob_fp(dst));
    if (!s || !d) { W16GlobalFree(dst); return 0; }
    for (i = 0; i < bytes; i++) d[i] = s[i];
    return dst;
}

static void obj_free(struct ole_obj *o)
{
    if (o->data) W16GlobalFree(o->data);
    if (o->sel)  W16GlobalFree(o->sel);
    o->in_use = 0;
    o->data = 0;
    o->sel = 0;
}

/*
 * A new slot, with the block the program will hold. The block is a real
 * Win16 global allocation because the caller is handed a FAR POINTER
 * and a kernel static has none - which is 16.31's own gotcha, met again
 * one subsystem along.
 *
 * `lpvtbl` is left ZERO. The measurement in olecli.h is what makes that
 * defensible rather than lazy: not one of the five binaries examined
 * calls through an OLEOBJECT's vtable, because the documented route is
 * the OleXxx entry points and the vtable was OLECLI.DLL's own dispatch.
 */
static struct ole_obj *obj_new(int doc, const char *name, const char *cls)
{
    WORD sel;
    uint8_t *blk;
    int i;

    for (i = 0; i < OLE_OBJECTS; i++)
        if (!g_obj[i].in_use) break;
    if (i == OLE_OBJECTS) {
        kprintf("ole: all %d objects are in use\n", OLE_OBJECTS);
        return NULL;
    }

    sel = W16GlobalAlloc(0x0042 /* MOVEABLE|ZEROINIT */, 16);
    if (!sel) return NULL;
    blk = (uint8_t *)w16_ptr(glob_fp(sel));
    if (!blk) { W16GlobalFree(sel); return NULL; }

    *(uint32_t *)(blk + 0) = 0;                 /* lpvtbl: see above    */
    *(uint32_t *)(blk + 4) = OBJ_SIG;
    *(uint16_t *)(blk + 8) = (uint16_t)i;

    g_obj[i].in_use = 1;
    g_obj[i].task   = task_cur();
    g_obj[i].doc    = doc;
    g_obj[i].type   = OT_STATIC;
    g_obj[i].sel    = sel;
    g_obj[i].client = 0;
    g_obj[i].fmt    = 0;
    g_obj[i].data   = 0;
    g_obj[i].update = oleupdate_always;
    g_obj[i].bounds.left = g_obj[i].bounds.top = 0;
    g_obj[i].bounds.right = g_obj[i].bounds.bottom = 0;
    copy_str(g_obj[i].name, (int)sizeof(g_obj[i].name), name ? name : "");
    copy_str(g_obj[i].cls,  (int)sizeof(g_obj[i].cls),  cls  ? cls  : "Static");
    return &g_obj[i];
}

/*
 * The one protocol a static object answers to. A caller asking for
 * something else is told so rather than quietly given an object that
 * cannot do what it was asked for.
 */
static int proto_ok(const char *p)
{
    if (!p || !p[0]) return 1;                  /* NULL means "any"     */
    return str_eq(p, "StdFileEditing") || str_eq(p, "Static");
}

/* ------------------------------------------------------------------ */
/* Calling out: the two vtables a program supplies.                    */
/* ------------------------------------------------------------------ */

/*
 * **ON THE CALLER'S STACK, WITH THE CALLER'S DS**, which is 16.19's
 * rule and the fifth place in this kernel to need it - and the one
 * 16.33 found EnumFontFamilies had been getting wrong since 16.15. A
 * callback's first statement is usually a write to a static, and a
 * static is an offset into DS.
 */
DWORD ole_call_vtbl(DWORD fn, const WORD *args, int n)
{
    struct win16_ctx cc;

    if (!fn || !win16_context(&cc)) return 0;
    return win16_call_on(fn, cc.ss, cc.sp, cc.ds, args, n);
}

/* The far pointer at `slot` of the vtable a structure names. */
DWORD ole_vtbl_entry(DWORD lpstruct, int slot)
{
    const uint32_t *p = (const uint32_t *)w16_ptr(lpstruct);
    const uint32_t *v;

    if (!p) return 0;
    v = (const uint32_t *)w16_ptr(*p);          /* the vtable itself    */
    if (!v) return 0;
    return v[slot];
}

/*
 * OLESTREAMVTBL is Get then Put - measured, because a reader that has
 * them the other way round reads a file by writing over it.
 */
#define STREAM_GET 0
#define STREAM_PUT 1

static DWORD stream_io(DWORD stream, int slot, DWORD buf, DWORD count)
{
    DWORD fn = ole_vtbl_entry(stream, slot);
    WORD args[6];

    if (!fn) return 0;
    args[0] = (WORD)((stream >> 16) & 0xFFFF);
    args[1] = (WORD)(stream & 0xFFFF);
    args[2] = (WORD)((buf >> 16) & 0xFFFF);
    args[3] = (WORD)(buf & 0xFFFF);
    args[4] = (WORD)((count >> 16) & 0xFFFF);   /* high word first      */
    args[5] = (WORD)(count & 0xFFFF);
    return ole_call_vtbl(fn, args, 6);
}

/*
 * The client's one entry point. A static object has nothing to report
 * that a server would have caused, so the only notification this file
 * ever sends is OLE_RELEASE_NOTIFY when the object goes - which is what
 * a client frees its own bookkeeping on.
 */
static void client_notify(struct ole_obj *o, WORD note)
{
    DWORD fn, lp;
    WORD args[5];

    if (!o->client) return;
    fn = ole_vtbl_entry(o->client, 0);
    if (!fn) return;

    lp = obj_ptr(o);
    args[0] = (WORD)((o->client >> 16) & 0xFFFF);
    args[1] = (WORD)(o->client & 0xFFFF);
    args[2] = note;
    args[3] = (WORD)((lp >> 16) & 0xFFFF);
    args[4] = (WORD)(lp & 0xFFFF);
    ole_call_vtbl(fn, args, 5);
}

/* ------------------------------------------------------------------ */
/* Documents                                                          */
/* ------------------------------------------------------------------ */

int W16OleRegisterClientDoc(DWORD cls, DWORD doc, LONG reserved, DWORD lph)
{
    const char *c = (const char *)w16_ptr(cls);
    const char *d = (const char *)w16_ptr(doc);
    LONG *out = (LONG *)w16_ptr(lph);
    int i;

    (void)reserved;
    if (!out) return OLE_ERROR_HANDLE;
    if (!d || !d[0]) return OLE_ERROR_NAME;

    for (i = 0; i < OLE_DOCS; i++)
        if (!g_doc[i].in_use) break;
    if (i == OLE_DOCS) {
        kprintf("ole: all %d client documents are in use\n", OLE_DOCS);
        return OLE_ERROR_MEMORY;
    }

    g_doc[i].in_use = 1;
    g_doc[i].task   = task_cur();
    copy_str(g_doc[i].cls,  (int)sizeof(g_doc[i].cls),  c ? c : "");
    copy_str(g_doc[i].name, (int)sizeof(g_doc[i].name), d);
    *out = (LONG)(i + 1);
    return OLE_OK;
}

/*
 * Revoking a document takes its objects with it. Windows required the
 * client to release them first and this is what happened if it did not;
 * here it is also what stops an object handle outliving the document it
 * names, which is the rule every table in this kernel follows since
 * 16.23.
 */
int W16OleRevokeClientDoc(LONG h)
{
    struct ole_doc *d = doc_of(h);
    int idx, i;

    if (!d) return OLE_ERROR_HANDLE;
    idx = (int)(d - g_doc);

    for (i = 0; i < OLE_OBJECTS; i++)
        if (g_obj[i].in_use && g_obj[i].doc == idx) obj_free(&g_obj[i]);

    d->in_use = 0;
    return OLE_OK;
}

int W16OleRenameClientDoc(LONG h, DWORD name)
{
    struct ole_doc *d = doc_of(h);
    const char *n = (const char *)w16_ptr(name);

    if (!d) return OLE_ERROR_HANDLE;
    if (!n || !n[0]) return OLE_ERROR_NAME;
    copy_str(d->name, (int)sizeof(d->name), n);
    return OLE_OK;
}

/*
 * Reverted and Saved are a client telling the system what it just did
 * to its own file, so that a server could be told in turn. There is no
 * server, so what is left of the promise is that the handle has to be
 * one this file recognises - which is the whole of what a caller can
 * check, and is the test 16.31 applied to every façade.
 */
int W16OleRevertClientDoc(LONG h)
{
    return doc_of(h) ? OLE_OK : OLE_ERROR_HANDLE;
}

int W16OleSavedClientDoc(LONG h)
{
    struct ole_doc *d = doc_of(h);
    int idx, i;

    if (!d) return OLE_ERROR_HANDLE;
    idx = (int)(d - g_doc);
    for (i = 0; i < OLE_OBJECTS; i++)
        if (g_obj[i].in_use && g_obj[i].doc == idx)
            client_notify(&g_obj[i], OLE_SAVED);
    return OLE_OK;
}

/*
 * The enumerator is IN-OUT: a caller passes NULL to start and the
 * previous object to continue, and the end is a NULL written back with
 * OLE_OK rather than an error - which is what a caller's loop tests.
 */
int W16OleEnumObjects(LONG h, DWORD lplpobj)
{
    struct ole_doc *d = doc_of(h);
    DWORD *out = (DWORD *)w16_ptr(lplpobj);
    int idx, i, from = 0;

    if (!d || !out) return OLE_ERROR_HANDLE;
    idx = (int)(d - g_doc);

    if (*out) {
        struct ole_obj *prev = obj_of(*out);

        if (!prev) return OLE_ERROR_OBJECT;
        from = (int)(prev - g_obj) + 1;
    }

    for (i = from; i < OLE_OBJECTS; i++)
        if (g_obj[i].in_use && g_obj[i].doc == idx) {
            *out = obj_ptr(&g_obj[i]);
            return OLE_OK;
        }

    *out = 0;
    return OLE_OK;
}

/* ------------------------------------------------------------------ */
/* From the clipboard - the one creation path that needs no server     */
/* ------------------------------------------------------------------ */

/* What this kernel can turn into a picture, in the order a real OLE
   preferred them: a metafile says how large it means to be, a DIB
   carries its own colours, and a bitmap is the device's own. */
static WORD clip_picture(void)
{
    if (IsClipboardFormatAvailable(CF_METAFILEPICT)) return CF_METAFILEPICT;
    if (IsClipboardFormatAvailable(CF_DIB))          return CF_DIB;
    if (IsClipboardFormatAvailable(CF_BITMAP))       return CF_BITMAP;
    return 0;
}

int W16OleQueryCreateFromClip(DWORD proto, WORD render, WORD fmt)
{
    const char *p = (const char *)w16_ptr(proto);

    (void)fmt;
    if (!proto_ok(p)) return OLE_ERROR_PROTOCOL;
    if (render == olerender_none) return OLE_OK;
    return clip_picture() ? OLE_OK : OLE_ERROR_FORMAT;
}

/*
 * **A LINK NEEDS A SERVER TO LINK TO.** ObjectLink only reaches the
 * clipboard from a running server, and nothing in this distribution can
 * be running while a client is - so the format is never there and the
 * answer is never anything else. Said once rather than on every paste,
 * on the `sysname.c` terms: name what was wanted rather than leaving a
 * silence.
 */
int W16OleQueryLinkFromClip(DWORD proto, WORD render, WORD fmt)
{
    const char *p = (const char *)w16_ptr(proto);

    (void)render; (void)fmt;
    if (!proto_ok(p)) return OLE_ERROR_PROTOCOL;
    if (!g_said_link) {
        g_said_link = 1;
        kprintf("ole: a link wants a running server to link to, and this "
                "kernel never has two Win16 tasks at once\n");
    }
    return OLE_ERROR_FORMAT;
}

static int create_from_clip(DWORD proto, DWORD client, LONG hdoc, DWORD name,
                            DWORD lplpobj, WORD render, WORD want)
{
    const char *p = (const char *)w16_ptr(proto);
    const char *n = (const char *)w16_ptr(name);
    DWORD *out = (DWORD *)w16_ptr(lplpobj);
    struct ole_doc *d = doc_of(hdoc);
    struct ole_obj *o;
    WORD have, src, copy;

    if (!out) return OLE_ERROR_HANDLE;
    if (!d) return OLE_ERROR_HANDLE;
    if (!proto_ok(p)) return OLE_ERROR_PROTOCOL;
    if (!n || !n[0]) return OLE_ERROR_NAME;

    have = want ? want : clip_picture();
    if (!have || !IsClipboardFormatAvailable(have)) return OLE_ERROR_FORMAT;

    /*
     * **THE CALLER HAS THE CLIPBOARD OPEN**, which is the documented
     * contract for every OleCreate...FromClip and is what
     * GetClipboardData enforces since 16.10. A client pastes between
     * its own OpenClipboard and CloseClipboard, and one that did not
     * gets OLE_ERROR_CLIPBOARD rather than an empty object.
     */
    src = (WORD)GetClipboardData(have);
    if (!src) return OLE_ERROR_CLIPBOARD;

    /* The object owns its picture, so it takes a copy - see dup_global. */
    copy = dup_global(src);
    if (!copy) return OLE_ERROR_MEMORY;

    o = obj_new((int)(d - g_doc), n, "Static");
    if (!o) { W16GlobalFree(copy); return OLE_ERROR_MEMORY; }

    o->client = client;
    o->fmt    = have;
    o->data   = copy;

    /*
     * A metafile says how large it means to be and the other two do
     * not, so the bounds come out of the METAFILEPICT when there is one
     * and are left empty otherwise - which `OleQueryBounds` then
     * reports honestly rather than inventing an extent.
     */
    if (have == CF_METAFILEPICT) {
        const METAFILEPICT16 *mp =
            (const METAFILEPICT16 *)w16_ptr(glob_fp(copy));

        if (mp) {
            o->bounds.right  = mp->xExt;
            o->bounds.bottom = mp->yExt;
        }
    }

    if (render == olerender_none) {
        W16GlobalFree(o->data);
        o->data = 0;
        o->fmt  = 0;
    }

    *out = obj_ptr(o);
    return OLE_OK;
}

int W16OleCreateFromClip(DWORD proto, DWORD client, LONG hdoc, DWORD name,
                         DWORD lplpobj, WORD render, WORD fmt)
{
    return create_from_clip(proto, client, hdoc, name, lplpobj, render, fmt);
}

int W16OleCreateLinkFromClip(DWORD proto, DWORD client, LONG hdoc,
                             DWORD name, DWORD lplpobj, WORD render, WORD fmt)
{
    (void)client; (void)hdoc; (void)name; (void)render; (void)fmt;
    return W16OleQueryLinkFromClip(proto, render, fmt);
}

/*
 * And back the other way. **THE CALLER HAS ALREADY OPENED AND EMPTIED
 * THE CLIPBOARD**, which is the documented contract and is not a
 * detail to tidy away: 16.10 refuses a second OpenClipboard even to the
 * window that already holds it, so a version that opened one here would
 * fail for every caller that did as it was told.
 *
 * The clipboard takes ownership of what it is given - 16.10's rule
 * again - so this hands over a COPY and keeps its own.
 */
int W16OleCopyToClipboard(DWORD obj)
{
    struct ole_obj *o = obj_of(obj);
    WORD copy;

    if (!o) return OLE_ERROR_OBJECT;
    if (!o->data || !o->fmt) return OLE_ERROR_BLANK;

    copy = dup_global(o->data);
    if (!copy) return OLE_ERROR_MEMORY;
    if (!SetClipboardData(o->fmt, (HANDLE16)copy)) {
        W16GlobalFree(copy);
        return OLE_ERROR_CLIPBOARD;      /* the caller did not open it */
    }
    return OLE_OK;
}

/* ------------------------------------------------------------------ */
/* Creating one that would need a server - every one a refusal         */
/* ------------------------------------------------------------------ */

/*
 * **THE REFUSAL IS THE HONEST ANSWER AND IT HAS A NAME.** A client asks
 * for an object of a class, which means starting that class's server
 * and talking DDE to it; `WinExec` here does not return until the
 * program it started has exited, so the two tasks cannot both be live.
 * OLE_ERROR_LAUNCH is the code the API gives for a server that would
 * not start, and it is what a 1993 client already knew how to report.
 *
 * Answering OLE_OK and handing back an object that can do nothing is
 * the shape this project keeps meeting: a plausible wrong answer, which
 * a caller then draws, saves and reopens.
 */
static int no_server(const char *what, DWORD cls)
{
    const char *c = (const char *)w16_ptr(cls);

    if (!g_said_server) {
        g_said_server = 1;
        kprintf("ole: %s wants a server for \"%s\" - and a client and its "
                "server cannot both be running here, because WinExec does "
                "not return until the program it started has exited\n",
                what, (c && c[0]) ? c : "?");
    }
    return OLE_ERROR_LAUNCH;
}

int W16OleCreate(DWORD proto, DWORD client, DWORD cls, LONG hdoc, DWORD name,
                 DWORD lplpobj, WORD render, WORD fmt)
{
    (void)proto; (void)client; (void)hdoc; (void)name; (void)lplpobj;
    (void)render; (void)fmt;
    return no_server("OleCreate", cls);
}

int W16OleCreateFromFile(DWORD proto, DWORD client, DWORD cls, DWORD file,
                         LONG hdoc, DWORD name, DWORD lplpobj, WORD render,
                         WORD fmt)
{
    (void)proto; (void)client; (void)file; (void)hdoc; (void)name;
    (void)lplpobj; (void)render; (void)fmt;
    return no_server("OleCreateFromFile", cls);
}

int W16OleCreateLinkFromFile(DWORD proto, DWORD client, DWORD cls, DWORD file,
                             DWORD item, LONG hdoc, DWORD name, DWORD lplpobj,
                             WORD render, WORD fmt)
{
    (void)proto; (void)client; (void)file; (void)item; (void)hdoc;
    (void)name; (void)lplpobj; (void)render; (void)fmt;
    return no_server("OleCreateLinkFromFile", cls);
}

int W16OleCreateFromTemplate(DWORD proto, DWORD client, DWORD file, LONG hdoc,
                             DWORD name, DWORD lplpobj, WORD render, WORD fmt)
{
    (void)proto; (void)client; (void)hdoc; (void)name; (void)lplpobj;
    (void)render; (void)fmt;
    return no_server("OleCreateFromTemplate", file);
}

int W16OleCreateInvisible(DWORD proto, DWORD client, DWORD cls, LONG hdoc,
                          DWORD name, DWORD lplpobj, WORD render, WORD fmt,
                          BOOL activate)
{
    (void)proto; (void)client; (void)hdoc; (void)name; (void)lplpobj;
    (void)render; (void)fmt; (void)activate;
    return no_server("OleCreateInvisible", cls);
}

int W16OleCopyFromLink(DWORD obj, DWORD proto, DWORD client, LONG hdoc,
                       DWORD name, DWORD lplpobj)
{
    (void)proto; (void)client; (void)hdoc; (void)name; (void)lplpobj;
    /* A link is what this would copy from, and there are none. */
    return obj_of(obj) ? OLE_ERROR_NOT_LINK : OLE_ERROR_OBJECT;
}

/* ------------------------------------------------------------------ */
/* The stream                                                         */
/* ------------------------------------------------------------------ */

/*
 * **THE FORMAT IS OURS AND IT CARRIES A SIGNATURE**, which is 16.23's
 * REGISTRY.TXT argument one subsystem along: what is between
 * OleSaveToStream and OleLoadFromStream is invisible to everything
 * except this file, because the bytes go to the PROGRAM through its own
 * vtable and come back the same way. So the only thing the format has
 * to do is refuse a stream it did not write, rather than misread one -
 * and OLE_ERROR_STREAM is the documented way to say so.
 *
 * The cost, recorded rather than discovered: a document saved here
 * cannot be opened by a real Windows 3.11 and the reverse. Nothing in
 * this distribution can notice, because decision 9 means it contains no
 * document that would carry one.
 */
#define STREAM_SIG   0x57333153ul       /* 'W31S'                       */
#define STREAM_VER   1

static int put32(DWORD stream, DWORD v)
{
    WORD h = W16GlobalAlloc(0x0002, 4);
    uint32_t *p;
    DWORD n;

    if (!h) return 0;
    p = (uint32_t *)w16_ptr(glob_fp(h));
    if (!p) { W16GlobalFree(h); return 0; }
    *p = v;
    n = stream_io(stream, STREAM_PUT, glob_fp(h), 4);
    W16GlobalFree(h);
    return n == 4;
}

static int get32(DWORD stream, DWORD *out)
{
    WORD h = W16GlobalAlloc(0x0042, 4);
    const uint32_t *p;
    DWORD n;

    if (!h) return 0;
    n = stream_io(stream, STREAM_GET, glob_fp(h), 4);
    p = (const uint32_t *)w16_ptr(glob_fp(h));
    if (p && n == 4) *out = *p;
    W16GlobalFree(h);
    return n == 4;
}

/* A counted block, which is how the name, the class and the picture all
   travel: a length this file wrote and then exactly that many bytes. */
static int put_block(DWORD stream, const void *data, DWORD bytes)
{
    WORD h;
    uint8_t *p;
    const uint8_t *s = (const uint8_t *)data;
    DWORD n, i;

    if (!put32(stream, bytes)) return 0;
    if (!bytes) return 1;

    h = W16GlobalAlloc(0x0002, bytes);
    if (!h) return 0;
    p = (uint8_t *)w16_ptr(glob_fp(h));
    if (!p) { W16GlobalFree(h); return 0; }
    for (i = 0; i < bytes; i++) p[i] = s[i];
    n = stream_io(stream, STREAM_PUT, glob_fp(h), bytes);
    W16GlobalFree(h);
    return n == bytes;
}

int W16OleSaveToStream(DWORD obj, DWORD stream)
{
    struct ole_obj *o = obj_of(obj);
    DWORD bytes = 0;
    const void *data = NULL;

    if (!o) return OLE_ERROR_OBJECT;
    if (!stream || !ole_vtbl_entry(stream, STREAM_PUT)) return OLE_ERROR_STREAM;

    if (o->data) {
        bytes = W16GlobalSize(o->data);
        data  = (const void *)w16_ptr(glob_fp(o->data));
        if (!data) bytes = 0;
    }

    if (!put32(stream, STREAM_SIG))        return OLE_ERROR_STREAM;
    if (!put32(stream, STREAM_VER))        return OLE_ERROR_STREAM;
    if (!put32(stream, (DWORD)o->type))    return OLE_ERROR_STREAM;
    if (!put32(stream, o->fmt))            return OLE_ERROR_STREAM;
    if (!put32(stream, (DWORD)(uint16_t)o->bounds.right))  return OLE_ERROR_STREAM;
    if (!put32(stream, (DWORD)(uint16_t)o->bounds.bottom)) return OLE_ERROR_STREAM;
    if (!put_block(stream, o->cls, 48))    return OLE_ERROR_STREAM;
    if (!put_block(stream, data, bytes))   return OLE_ERROR_STREAM;
    return OLE_OK;
}

int W16OleLoadFromStream(DWORD stream, DWORD proto, DWORD client, LONG hdoc,
                         DWORD name, DWORD lplpobj)
{
    const char *p = (const char *)w16_ptr(proto);
    const char *n = (const char *)w16_ptr(name);
    DWORD *out = (DWORD *)w16_ptr(lplpobj);
    struct ole_doc *d = doc_of(hdoc);
    struct ole_obj *o;
    DWORD sig = 0, ver = 0, type = 0, fmt = 0, w = 0, h = 0, cb = 0, got;
    char cls[48];
    WORD data = 0;

    if (!out) return OLE_ERROR_HANDLE;
    if (!d) return OLE_ERROR_HANDLE;
    if (!proto_ok(p)) return OLE_ERROR_PROTOCOL;
    if (!n || !n[0]) return OLE_ERROR_NAME;
    if (!stream || !ole_vtbl_entry(stream, STREAM_GET)) return OLE_ERROR_STREAM;

    if (!get32(stream, &sig) || sig != STREAM_SIG) {
        kprintf("ole: this stream was not written here, and a stream read "
                "as the wrong format is an object made of the right bytes "
                "from the wrong places\n");
        return OLE_ERROR_STREAM;
    }
    if (!get32(stream, &ver) || ver != STREAM_VER) return OLE_ERROR_STREAM;
    if (!get32(stream, &type)) return OLE_ERROR_STREAM;
    if (!get32(stream, &fmt))  return OLE_ERROR_STREAM;
    if (!get32(stream, &w))    return OLE_ERROR_STREAM;
    if (!get32(stream, &h))    return OLE_ERROR_STREAM;

    if (!get32(stream, &cb) || cb != 48) return OLE_ERROR_STREAM;
    {
        WORD hb = W16GlobalAlloc(0x0042, 48);
        const char *s;

        if (!hb) return OLE_ERROR_MEMORY;
        got = stream_io(stream, STREAM_GET, glob_fp(hb), 48);
        s = (const char *)w16_ptr(glob_fp(hb));
        if (got == 48 && s) copy_str(cls, (int)sizeof(cls), s);
        else cls[0] = 0;
        W16GlobalFree(hb);
        if (got != 48) return OLE_ERROR_STREAM;
    }

    if (!get32(stream, &cb)) return OLE_ERROR_STREAM;
    if (cb) {
        if (cb > 0xFF00ul) return OLE_ERROR_MEMORY;
        data = W16GlobalAlloc(0x0042, cb);
        if (!data) return OLE_ERROR_MEMORY;
        got = stream_io(stream, STREAM_GET, glob_fp(data), cb);
        if (got != cb) { W16GlobalFree(data); return OLE_ERROR_STREAM; }
    }

    o = obj_new((int)(d - g_doc), n, cls);
    if (!o) { if (data) W16GlobalFree(data); return OLE_ERROR_MEMORY; }

    o->client        = client;
    o->type          = (LONG)type;
    o->fmt           = (WORD)fmt;
    o->data          = data;
    o->bounds.right  = (int)(int16_t)w;
    o->bounds.bottom = (int)(int16_t)h;

    *out = obj_ptr(o);
    return OLE_OK;
}

/* ------------------------------------------------------------------ */
/* Asking an object about itself                                       */
/* ------------------------------------------------------------------ */

int W16OleQueryType(DWORD obj, DWORD lptype)
{
    struct ole_obj *o = obj_of(obj);
    LONG *out = (LONG *)w16_ptr(lptype);

    if (!o) return OLE_ERROR_OBJECT;
    if (!out) return OLE_ERROR_HANDLE;
    *out = o->type;
    return OLE_OK;
}

/*
 * **THE COUNT EXCLUDES THE TERMINATOR ON THE WAY OUT AND INCLUDES THE
 * BUFFER ON THE WAY IN**, which is the in-out shape 16.24 recorded for
 * GetClassName next door - and the opposite sense from RegQueryValue in
 * 16.23, which is why the two are worth stating side by side.
 */
int W16OleQueryName(DWORD obj, DWORD buf, DWORD lpcb)
{
    struct ole_obj *o = obj_of(obj);
    char *b = (char *)w16_ptr(buf);
    uint16_t *cb = (uint16_t *)w16_ptr(lpcb);
    int i = 0;

    if (!o) return OLE_ERROR_OBJECT;
    if (!b || !cb) return OLE_ERROR_HANDLE;
    if (*cb == 0) return OLE_ERROR_MEMORY;      /* nowhere to put it */

    while (o->name[i] && i < (int)*cb - 1) { b[i] = o->name[i]; i++; }
    b[i] = 0;
    *cb = (uint16_t)i;
    return OLE_OK;
}

/* The size the object would occupy in a stream, which is what a client
   asks before it writes one. It has to agree with what SaveToStream
   actually puts there, so it is computed from the same list. */
int W16OleQuerySize(DWORD obj, DWORD lpsize)
{
    struct ole_obj *o = obj_of(obj);
    DWORD *out = (DWORD *)w16_ptr(lpsize);
    DWORD n;

    if (!o) return OLE_ERROR_OBJECT;
    if (!out) return OLE_ERROR_HANDLE;

    n  = 6 * 4;                         /* sig, version, type, fmt, w, h */
    n += 4 + 48;                        /* the class name                */
    n += 4 + (o->data ? W16GlobalSize(o->data) : 0);
    *out = n;
    return OLE_OK;
}

int W16OleQueryBounds(DWORD obj, DWORD lprc)
{
    struct ole_obj *o = obj_of(obj);
    RECT *r = (RECT *)w16_ptr(lprc);

    if (!o) return OLE_ERROR_OBJECT;
    if (!r) return OLE_ERROR_HANDLE;
    *r = o->bounds;
    return OLE_OK;
}

int W16OleSetBounds(DWORD obj, DWORD lprc)
{
    struct ole_obj *o = obj_of(obj);
    const RECT *r = (const RECT *)w16_ptr(lprc);

    if (!o) return OLE_ERROR_OBJECT;
    if (!r) return OLE_ERROR_HANDLE;
    o->bounds = *r;
    return OLE_OK;
}

/*
 * **OleQueryOpen ASKS WHETHER A SERVER IS EDITING THIS OBJECT**, which
 * is a different question from whether one could be, and its answer
 * here is never yes. OLE_ERROR_NOT_OPEN is the documented no.
 */
int W16OleQueryOpen(DWORD obj)
{
    return obj_of(obj) ? OLE_ERROR_NOT_OPEN : OLE_ERROR_OBJECT;
}

/* A static object has nothing behind it that could have changed, so it
   is never out of date - which is a true answer rather than a stub. */
int W16OleQueryOutOfDate(DWORD obj)
{
    return obj_of(obj) ? OLE_OK : OLE_ERROR_OBJECT;
}

int W16OleQueryProtocol(DWORD obj, DWORD proto)
{
    struct ole_obj *o = obj_of(obj);
    const char *p = (const char *)w16_ptr(proto);

    if (!o) return OLE_ERROR_OBJECT;
    return proto_ok(p) ? OLE_OK : OLE_ERROR_PROTOCOL;
}

/*
 * Nothing here is asynchronous, so a release is always complete and the
 * error is always none. That is the same true-rather-than-convenient
 * answer 16.3 gave LockSegment: the only thing these calls promise is
 * that nothing is still outstanding, and nothing ever is.
 */
int W16OleQueryReleaseStatus(DWORD obj)
{
    return obj_of(obj) ? OLE_OK : OLE_ERROR_OBJECT;
}

int W16OleQueryReleaseError(DWORD obj)
{
    return obj_of(obj) ? OLE_OK : OLE_ERROR_OBJECT;
}

WORD W16OleQueryReleaseMethod(DWORD obj)
{
    (void)obj;
    return OLE_NONE;
}

/* The version OLECLI.DLL published: 1.1 in the high word, the build in
   the low. A client compares it against its own to decide what it may
   call, and a zero here reads as "older than anything". */
DWORD W16OleQueryClientVersion(void)
{
    return 0x0101003Bul;
}

/* ------------------------------------------------------------------ */
/* Telling one about itself                                            */
/* ------------------------------------------------------------------ */

/*
 * The host names are what a server would have put in its own caption
 * while editing - "Paintbrush Picture in CARDFILE.CRD". There is no
 * server, so they are LOGGED rather than dropped: what the client calls
 * itself and its document is the one fact in the exchange with any
 * content, which is the `sysname.c` idiom olesvr.c already follows.
 */
int W16OleSetHostNames(DWORD obj, DWORD app, DWORD doc)
{
    struct ole_obj *o = obj_of(obj);
    const char *a = (const char *)w16_ptr(app);
    const char *d = (const char *)w16_ptr(doc);

    if (!o) return OLE_ERROR_OBJECT;
    kprintf("ole: object \"%s\" is \"%s\" in \"%s\"\n",
            o->name, (d && d[0]) ? d : "?", (a && a[0]) ? a : "?");
    return OLE_OK;
}

/* A target device describes the printer a server should render for.
   Printing is a non-goal, so this is remembered as having been asked
   and nothing else - and the handle is the CALLER'S, which is why it is
   not freed here. */
int W16OleSetTargetDevice(DWORD obj, WORD htd)
{
    (void)htd;
    return obj_of(obj) ? OLE_OK : OLE_ERROR_OBJECT;
}

int W16OleSetColorScheme(DWORD obj, DWORD lppal)
{
    (void)lppal;
    return obj_of(obj) ? OLE_OK : OLE_ERROR_OBJECT;
}

int W16OleRename(DWORD obj, DWORD name)
{
    struct ole_obj *o = obj_of(obj);
    const char *n = (const char *)w16_ptr(name);

    if (!o) return OLE_ERROR_OBJECT;
    if (!n || !n[0]) return OLE_ERROR_NAME;
    copy_str(o->name, (int)sizeof(o->name), n);
    return OLE_OK;
}

/*
 * The update option belongs to a LINK, and a static object is not one -
 * so setting it is OLE_ERROR_STATIC, which is the documented refusal
 * and is what tells a client to grey its Links dialog rather than
 * offering a choice that does nothing.
 */
int W16OleSetLinkUpdateOptions(DWORD obj, WORD opt)
{
    struct ole_obj *o = obj_of(obj);

    if (!o) return OLE_ERROR_OBJECT;
    if (opt > oleupdate_oncall) return OLE_ERROR_OPTION;
    if (o->type != OT_LINK) return OLE_ERROR_STATIC;
    o->update = opt;
    return OLE_OK;
}

int W16OleGetLinkUpdateOptions(DWORD obj, DWORD lpopt)
{
    struct ole_obj *o = obj_of(obj);
    uint16_t *out = (uint16_t *)w16_ptr(lpopt);

    if (!o) return OLE_ERROR_OBJECT;
    if (!out) return OLE_ERROR_HANDLE;
    if (o->type != OT_LINK) return OLE_ERROR_STATIC;
    *out = o->update;
    return OLE_OK;
}

/* ------------------------------------------------------------------ */
/* Its presentation                                                    */
/* ------------------------------------------------------------------ */

/*
 * **THE HANDLE STAYS THE OBJECT'S.** A caller reads what it is given
 * and must not free it, which is the same contract GetClipboardData has
 * carried since 16.10 - and is why this hands back the object's own
 * handle rather than a copy nobody would ever release.
 */
int W16OleGetData(DWORD obj, WORD fmt, DWORD lph)
{
    struct ole_obj *o = obj_of(obj);
    uint16_t *out = (uint16_t *)w16_ptr(lph);

    if (!o) return OLE_ERROR_OBJECT;
    if (!out) return OLE_ERROR_HANDLE;
    if (!o->data) return OLE_ERROR_BLANK;
    if (fmt && fmt != o->fmt) return OLE_ERROR_FORMAT;
    *out = o->data;
    return OLE_OK;
}

/*
 * And SetData takes ownership, which is the mirror of it: the caller
 * hands over a handle and must not free it afterwards. A format the
 * object is not already holding is OLE_ERROR_STATIC, because changing
 * what a static object IS would need the server that made it.
 */
int W16OleSetData(DWORD obj, WORD fmt, WORD h)
{
    struct ole_obj *o = obj_of(obj);

    if (!o) return OLE_ERROR_OBJECT;
    if (!h) return OLE_ERROR_HANDLE;
    if (o->fmt && fmt != o->fmt) return OLE_ERROR_STATIC;

    if (o->data) W16GlobalFree(o->data);
    o->data = h;
    o->fmt  = fmt;
    client_notify(o, OLE_CHANGED);
    return OLE_OK;
}

/* Zero asks for the first and anything else for the one after it; zero
   comes back at the end. One format, so the walk is short. */
WORD W16OleEnumFormats(DWORD obj, WORD fmt)
{
    struct ole_obj *o = obj_of(obj);

    if (!o || !o->fmt) return 0;
    return fmt ? 0 : o->fmt;
}

BOOL W16OleIsDcMeta(WORD hdc)
{
    return dc_meta((HDC)hdc) ? TRUE : FALSE;
}

/*
 * **DRAWING IT IS THE WHOLE POINT OF A STATIC OBJECT**, and every piece
 * of it already existed: the metafile player from 16.25, the DIB reader
 * from 16.14 and the mapping modes from 16.18.
 *
 * A metafile carries its own coordinate space, so it is played through
 * a viewport that maps the picture's extent onto the rectangle the
 * caller asked for - which is the documented way and is exactly what
 * SetWindowExt was the most-wanted GDI entry point for. A DIB and a
 * bitmap carry pixels, so they are stretched.
 */
int W16OleDraw(DWORD obj, WORD hdc, DWORD lprc, DWORD lpwrc, WORD hdcfmt)
{
    struct ole_obj *o = obj_of(obj);
    const RECT *rc = (const RECT *)w16_ptr(lprc);
    HDC dc = (HDC)hdc;
    int x, y, w, h;

    (void)lpwrc; (void)hdcfmt;
    if (!o) return OLE_ERROR_OBJECT;
    if (!rc) return OLE_ERROR_HANDLE;
    if (!o->data || !o->fmt) return OLE_ERROR_BLANK;

    x = rc->left;
    y = rc->top;
    w = rc->right - rc->left;
    h = rc->bottom - rc->top;
    if (w <= 0 || h <= 0) return OLE_ERROR_DRAW;

    if (o->fmt == CF_METAFILEPICT) {
        const METAFILEPICT16 *mp =
            (const METAFILEPICT16 *)w16_ptr(glob_fp(o->data));
        HMETAFILE hmf;
        int ex, ey, lvl;

        if (!mp) return OLE_ERROR_BLANK;
        hmf = (HMETAFILE)mp->hMF;
        if (!hmf) return OLE_ERROR_METAFILE;

        ex = mp->xExt ? mp->xExt : w;
        ey = mp->yExt ? mp->yExt : h;

        lvl = SaveDC(dc);
        SetMapMode(dc, MM_ANISOTROPIC);
        SetWindowOrg(dc, 0, 0);
        SetWindowExt(dc, ex, ey);
        SetViewportOrg(dc, x, y);
        SetViewportExt(dc, w, h);
        PlayMetaFile(dc, hmf);
        RestoreDC(dc, lvl);
        return OLE_OK;
    }

    /*
     * A CF_DIB handle is a PACKED DIB - the header, the colour table
     * and the bits in one block - which is exactly the form
     * StretchDIBits takes a null `bits` for, so nothing here has to
     * repeat 16.14's arithmetic about where the bits begin.
     */
    if (o->fmt == CF_DIB) {
        const uint8_t *bi = (const uint8_t *)w16_ptr(glob_fp(o->data));
        struct dib d;

        if (!bi) return OLE_ERROR_BLANK;
        if (!dib_parse(bi, W16GlobalSize(o->data), &d)) return OLE_ERROR_DRAW;
        return StretchDIBits(dc, x, y, w, h, 0, 0, d.w, d.h,
                             NULL, bi, DIB_RGB_COLORS, SRCCOPY) > 0
                   ? OLE_OK : OLE_ERROR_DRAW;
    }

    if (o->fmt == CF_BITMAP) {
        HDC mem;
        HGDIOBJ old;
        int bw = 0, bh = 0, ok;

        gdi_bitmap_size((HBITMAP)o->data, &bw, &bh);
        if (bw <= 0 || bh <= 0) return OLE_ERROR_BLANK;

        mem = CreateCompatibleDC(dc);
        if (!mem) return OLE_ERROR_MEMORY;
        old = SelectObject(mem, (HGDIOBJ)o->data);
        ok = StretchBlt(dc, x, y, w, h, mem, 0, 0, bw, bh, SRCCOPY);
        SelectObject(mem, old);
        DeleteDC(mem);
        return ok ? OLE_OK : OLE_ERROR_DRAW;
    }

    return OLE_ERROR_FORMAT;
}

/* ------------------------------------------------------------------ */
/* Its life                                                            */
/* ------------------------------------------------------------------ */

int W16OleClone(DWORD obj, DWORD client, LONG hdoc, DWORD name,
                DWORD lplpobj)
{
    struct ole_obj *o = obj_of(obj);
    const char *n = (const char *)w16_ptr(name);
    DWORD *out = (DWORD *)w16_ptr(lplpobj);
    struct ole_doc *d = doc_of(hdoc);
    struct ole_obj *c;

    if (!o) return OLE_ERROR_OBJECT;
    if (!out || !d) return OLE_ERROR_HANDLE;
    if (!n || !n[0]) return OLE_ERROR_NAME;

    /* The table is a fixed array and the source's slot is in use, so
       obj_new cannot take it and `o` cannot move - which is worth
       saying rather than defending against with a re-lookup that would
       read as though it could. */
    c = obj_new((int)(d - g_doc), n, o->cls);
    if (!c) return OLE_ERROR_MEMORY;

    c->client = client;
    c->type   = o->type;
    c->fmt    = o->fmt;
    c->bounds = o->bounds;
    c->update = o->update;
    c->data   = o->data ? dup_global(o->data) : 0;
    if (o->data && !c->data) { obj_free(c); return OLE_ERROR_MEMORY; }

    *out = obj_ptr(c);
    return OLE_OK;
}

/*
 * **EQUAL MEANS THE SAME OBJECT, NOT THE SAME PICTURE**, and the return
 * is inverted from what the name suggests: OLE_OK for equal and
 * OLE_ERROR_NOT_EQUAL otherwise, which a caller testing it as a boolean
 * has exactly backwards. That is the same trap DeleteAtom set in 16.25.
 */
int W16OleEqual(DWORD a, DWORD b)
{
    struct ole_obj *x = obj_of(a);
    struct ole_obj *y = obj_of(b);

    if (!x || !y) return OLE_ERROR_OBJECT;
    if (x != y) return OLE_ERROR_NOT_EQUAL;
    return OLE_OK;
}

/* Converting a static object to another class would need the class's
   server, and there is none - so what is available is a rename of what
   it already is, and anything else is refused by name. */
int W16OleObjectConvert(DWORD obj, DWORD proto, DWORD client, LONG hdoc,
                        DWORD name, DWORD lplpobj)
{
    const char *p = (const char *)w16_ptr(proto);

    if (!obj_of(obj)) return OLE_ERROR_OBJECT;
    if (!proto_ok(p)) return OLE_ERROR_PROTOCOL;
    return W16OleClone(obj, client, hdoc, name, lplpobj);
}

int W16OleDelete(DWORD obj)
{
    struct ole_obj *o = obj_of(obj);

    if (!o) return OLE_ERROR_OBJECT;
    client_notify(o, OLE_RELEASE_NOTIFY);
    obj_free(o);
    return OLE_OK;
}

int W16OleRelease(DWORD obj)
{
    struct ole_obj *o = obj_of(obj);

    if (!o) return OLE_ERROR_OBJECT;
    obj_free(o);
    return OLE_OK;
}

/* ------------------------------------------------------------------ */
/* And everything a server would have answered                         */
/* ------------------------------------------------------------------ */

/*
 * Each of these is a client asking the object's server to do something,
 * and the code says which part of that cannot happen: LAUNCH for
 * starting it, COMM for talking to it, TASK for the task that is not
 * there. A static object also has a documented answer of its own -
 * OLE_ERROR_STATIC - and it is the right one wherever the call would be
 * refused even with a server present.
 */
int W16OleActivate(DWORD obj, WORD verb, BOOL show, BOOL takefocus,
                   WORD hwnd, DWORD lprc)
{
    struct ole_obj *o = obj_of(obj);

    (void)verb; (void)show; (void)takefocus; (void)hwnd; (void)lprc;
    if (!o) return OLE_ERROR_OBJECT;
    if (o->type == OT_STATIC) return OLE_ERROR_STATIC;
    return OLE_ERROR_LAUNCH;
}

int W16OleExecute(DWORD obj, WORD hcmd, WORD reserved)
{
    (void)hcmd; (void)reserved;
    return obj_of(obj) ? OLE_ERROR_COMM : OLE_ERROR_OBJECT;
}

int W16OleClose(DWORD obj)
{
    struct ole_obj *o = obj_of(obj);

    if (!o) return OLE_ERROR_OBJECT;
    if (o->type == OT_STATIC) return OLE_ERROR_STATIC;
    return OLE_ERROR_NOT_OPEN;
}

int W16OleUpdate(DWORD obj)
{
    struct ole_obj *o = obj_of(obj);

    if (!o) return OLE_ERROR_OBJECT;
    if (o->type == OT_STATIC) return OLE_ERROR_STATIC;
    return OLE_ERROR_LAUNCH;
}

int W16OleReconnect(DWORD obj)
{
    struct ole_obj *o = obj_of(obj);

    if (!o) return OLE_ERROR_OBJECT;
    if (o->type == OT_STATIC) return OLE_ERROR_STATIC;
    return OLE_ERROR_LAUNCH;
}

int W16OleRequestData(DWORD obj, WORD fmt)
{
    struct ole_obj *o = obj_of(obj);

    (void)fmt;
    if (!o) return OLE_ERROR_OBJECT;
    if (o->type == OT_STATIC) return OLE_ERROR_STATIC;
    return OLE_ERROR_COMM;
}

/*
 * Locking a server keeps it running between objects, which is the one
 * call in this file whose whole purpose is a second live task.
 */
int W16OleLockServer(DWORD obj, DWORD lph)
{
    LONG *out = (LONG *)w16_ptr(lph);

    if (!obj_of(obj)) return OLE_ERROR_OBJECT;
    if (out) *out = 0;
    return OLE_ERROR_TASK;
}

int W16OleUnlockServer(LONG h)
{
    (void)h;
    return OLE_ERROR_TASK;
}

/* ------------------------------------------------------------------ */

/*
 * What a finished task left behind. Ninth table to have its sweep
 * written beside it rather than after the bug, which is the rule 16.23
 * set - and here it matters twice over, because an object holds a
 * global block AND a selector, so a leaked slot is memory as well as a
 * countdown.
 */
void olecli_task_ended(int task)
{
    int i;

    for (i = 0; i < OLE_OBJECTS; i++)
        if (g_obj[i].in_use && g_obj[i].task == task) obj_free(&g_obj[i]);
    for (i = 0; i < OLE_DOCS; i++)
        if (g_doc[i].task == task) g_doc[i].in_use = 0;
}

/* ------------------------------------------------------------------ */
/* The arithmetic half of the check                                    */
/* ------------------------------------------------------------------ */

/*
 * **EVERY OUT-PARAMETER HERE IS IN A WIN16 GLOBAL BLOCK**, because a
 * kernel static has no far pointer and `seg_linear` says so by halting
 * - which is 16.31's own gotcha and the reason this probe has the shape
 * `mmio_selftest` and `drop_selftest` have. It also means the
 * far-pointer marshalling is on the path rather than bypassed, which is
 * the whole reason those two were written this way.
 *
 * What this half CANNOT reach is the two vtables: a stream is the
 * program's own Get and Put and a notification is its own CallBack, and
 * only a 16-bit module can supply either. That is `apitest.exe`'s half
 * and it is where the calling OUT is checked.
 */
struct ole_probe {
    LONG   doc;
    DWORD  obj;
    DWORD  obj2;
    DWORD  enumerated;
    LONG   type;
    DWORD  size;
    RECT   rc;
    uint16_t cb;
    uint16_t opt;
    uint16_t data;
    char   name[64];
    METAFILEPICT16 pict;
};

#define PF(field) (probe_fp + (DWORD)((const uint8_t *)&p->field \
                                      - (const uint8_t *)p))

/*
 * A picture whose answer can be worked out on paper, and **whose black
 * part is only a PIECE of its own extent** - which is the whole reason
 * this is shaped the way it is.
 *
 * The first version filled the picture's entire 100 by 50 extent and
 * drew it into a rectangle at the origin, and it could not fail: the
 * picture is larger than the rectangle, so a draw that ignored the
 * scale entirely still covered every pixel. The wrong-direction run
 * found that rather than any reasoning about it, which is the fourteenth
 * time in this project the failing thing turned out to be the check -
 * and it is 16.31's pad byte exactly, where the odd chunk was last so
 * ignoring it cost nothing.
 *
 * So: a black rectangle at 20,10 to 80,40 inside a 100 by 50 extent,
 * drawn into a 20 by 10 box that is NOT at the origin.
 *
 * **AND THE TRANSFORM ROUNDS**, which is the second thing the first
 * version got wrong: `dc.c` maps through `MulDiv`, which rounds to
 * nearest rather than truncating. Rectangle's right and bottom are
 * exclusive, so the picture covers logical x 20..79 and y 10..39;
 * device x is round(lx/5) + 20 and device y is round(ly/5) + 10, so
 * that is device 24..36 by 12..18 - thirteen by seven, NINETY-ONE
 * pixels, every one inside the box and none outside it. Truncating
 * gives 72 and the difference is the whole of what rounding buys.
 *
 * Each plausible mistake still moves one of the two counts: a scale
 * that is ignored puts the picture off the surface entirely, and an
 * origin that is ignored puts all ninety-one of them outside the box.
 */
static HMETAFILE ole_test_picture(void)
{
    HDC mdc = CreateMetaFile(NULL);

    if (!mdc) return 0;

    /*
     * Rectangle rather than FillRect, because the recorder intercepts
     * what 16.25 measured PRINTMAN's own metafile to contain and
     * FillRect is not on that list - and a call the recorder does not
     * know about draws nothing rather than failing, which is the honest
     * half of that milestone's own note. A picture that recorded
     * nothing would make this check pass for the wrong reason.
     */
    SelectObject(mdc, GetStockObject(BLACK_BRUSH));
    SelectObject(mdc, GetStockObject(BLACK_PEN));
    Rectangle(mdc, 20, 10, 80, 40);
    return CloseMetaFile(mdc);
}

void olecli_selftest(void)
{
    struct ole_probe *p;
    WORD  probe_hnd, pict_hnd;
    DWORD probe_fp;
    HMETAFILE hmf;
    HDC   mem;
    HBITMAP bm, oldbm;
    int   score = 0, covered = 0, strayed = 0, x, y;

    probe_hnd = W16GlobalAlloc(0x0042 /* MOVEABLE|ZEROINIT */,
                               sizeof(struct ole_probe));
    probe_fp  = probe_hnd ? glob_fp(probe_hnd) : 0;
    if (!probe_fp) {
        kprintf("ole: selftest could not allocate, skipped\n");
        return;
    }
    p = (struct ole_probe *)w16_ptr(probe_fp);

    /* 1. A document registers, and 2. a handle nobody was given is
          refused - which is the whole of what a caller can check about
          a handle and is the test 16.31 applied to the server half. */
    copy_str(p->name, (int)sizeof(p->name), "CHECK.CRD");
    if (W16OleRegisterClientDoc(0, PF(name), 0, PF(doc)) == OLE_OK && p->doc)
        score |= 1;
    if (W16OleRevokeClientDoc(p->doc + 500) == OLE_ERROR_HANDLE) score |= 2;

    /* 3. The clipboard has no picture yet, so there is nothing to make
          an object out of - and that has to be said rather than an
          empty object handed back. */
    if (OpenClipboard(0)) { EmptyClipboard(); CloseClipboard(); }
    if (W16OleQueryCreateFromClip(0, olerender_draw, 0) == OLE_ERROR_FORMAT)
        score |= 4;

    /* Now put one there: a metafile inside a METAFILEPICT, which is
       exactly what a paste from a 1993 drawing program left. */
    hmf = ole_test_picture();
    pict_hnd = W16GlobalAlloc(0x0042, sizeof(METAFILEPICT16));
    if (hmf && pict_hnd) {
        METAFILEPICT16 *mp =
            (METAFILEPICT16 *)w16_ptr(glob_fp(pict_hnd));

        if (mp) {
            mp->mm   = MM_ANISOTROPIC;
            mp->xExt = 100;
            mp->yExt = 50;
            mp->hMF  = (uint16_t)hmf;
        }
        if (OpenClipboard(0)) {
            EmptyClipboard();
            SetClipboardData(CF_METAFILEPICT, (HANDLE16)pict_hnd);
            CloseClipboard();
        }
    }

    /* 4. And now there is. */
    if (W16OleQueryCreateFromClip(0, olerender_draw, 0) == OLE_OK) score |= 8;

    /* 5. A protocol nobody serves is refused by name rather than
          answered with an object that cannot do what was asked. */
    copy_str(p->name, (int)sizeof(p->name), "StdExecute");
    if (W16OleQueryCreateFromClip(PF(name), olerender_draw, 0)
        == OLE_ERROR_PROTOCOL)
        score |= 16;

    /* 6. The object itself - created with the clipboard OPEN, because
          that is what a client does and what GetClipboardData needs. */
    copy_str(p->name, (int)sizeof(p->name), "Picture 1");
    if (OpenClipboard(0)) {
        if (W16OleCreateFromClip(0, 0, p->doc, PF(name), PF(obj),
                                 olerender_draw, 0) == OLE_OK && p->obj)
            score |= 32;
        CloseClipboard();
    }

    /* 7. It is STATIC - which is the whole claim this milestone makes,
          and is what a client reads to decide whether to offer Edit. */
    if (W16OleQueryType(p->obj, PF(type)) == OLE_OK && p->type == OT_STATIC)
        score |= 64;

    /* 8. Its bounds came out of the METAFILEPICT rather than being
          invented: a picture says how large it means to be. */
    if (W16OleQueryBounds(p->obj, PF(rc)) == OLE_OK
        && p->rc.right == 100 && p->rc.bottom == 50)
        score |= 128;

    /* 9. Its name round-trips, and the count that comes back EXCLUDES
          the terminator - the in-out shape 16.24 recorded next door. */
    p->cb = (uint16_t)sizeof(p->name);
    p->name[0] = 0;
    if (W16OleQueryName(p->obj, PF(name), PF(cb)) == OLE_OK
        && p->cb == 9 && str_eq(p->name, "Picture 1"))
        score |= 256;

    /* 10. **AND IT DRAWS**, which is what a static object is for - and
           the two counts are what say it drew in the right PLACE at the
           right SIZE rather than merely drawing. See ole_test_picture:
           ninety-one black pixels inside the box asked for and none
           outside it, and every plausible mistake moves one or the
           other. */
    mem = CreateCompatibleDC(0);
    bm  = mem ? CreateCompatibleBitmap(0, 40, 20) : 0;
    if (mem && bm) {
        oldbm = (HBITMAP)SelectObject(mem, (HGDIOBJ)bm);
        {
            RECT all;

            all.left = 0; all.top = 0; all.right = 40; all.bottom = 20;
            FillRect(mem, &all, (HBRUSH)GetStockObject(WHITE_BRUSH));
        }
        p->rc.left = 20; p->rc.top = 10; p->rc.right = 40; p->rc.bottom = 20;
        if (W16OleDraw(p->obj, (WORD)mem, PF(rc), 0, 0) == OLE_OK) {
            for (y = 0; y < 20; y++)
                for (x = 0; x < 40; x++) {
                    if (GetPixel(mem, x, y) != 0) continue;
                    if (x >= 20 && y >= 10) covered++;
                    else strayed++;
                }
        }
        SelectObject(mem, (HGDIOBJ)oldbm);
        DeleteObject((HGDIOBJ)bm);
        DeleteDC(mem);
    }
    if (covered == 91 && strayed == 0) score |= 512;
    /* 11. Its presentation is readable, and the handle stays the
           OBJECT'S - a caller reads it and must not free it, which is
           the contract GetClipboardData has carried since 16.10. */
    if (W16OleGetData(p->obj, CF_METAFILEPICT, PF(data)) == OLE_OK
        && p->data
        && W16OleGetData(p->obj, CF_TEXT, PF(data)) == OLE_ERROR_FORMAT)
        score |= 1024;

    /* 12. The size it would occupy in a stream has to agree with what
           SaveToStream actually writes, so it is computed from the same
           list rather than guessed. */
    if (W16OleQuerySize(p->obj, PF(size)) == OLE_OK
        && p->size == 6 * 4 + 4 + 48 + 4 + W16GlobalSize(pict_hnd))
        score |= 2048;

    /* 13. A clone is a DIFFERENT object with the same picture, and
           **Equal is inverted from what its name suggests** - OLE_OK
           for equal and OLE_ERROR_NOT_EQUAL otherwise, which a caller
           testing it as a boolean has exactly backwards. Same trap
           DeleteAtom set in 16.25. */
    copy_str(p->name, (int)sizeof(p->name), "Picture 2");
    if (W16OleClone(p->obj, 0, p->doc, PF(name), PF(obj2)) == OLE_OK
        && p->obj2 && p->obj2 != p->obj
        && W16OleEqual(p->obj, p->obj) == OLE_OK
        && W16OleEqual(p->obj, p->obj2) == OLE_ERROR_NOT_EQUAL)
        score |= 4096;

    /* 14. The document's objects enumerate, and the end of the walk is
           a NULL written back with OLE_OK rather than an error - which
           is what a caller's loop tests. */
    p->enumerated = 0;
    if (W16OleEnumObjects(p->doc, PF(enumerated)) == OLE_OK
        && p->enumerated == p->obj
        && W16OleEnumObjects(p->doc, PF(enumerated)) == OLE_OK
        && p->enumerated == p->obj2
        && W16OleEnumObjects(p->doc, PF(enumerated)) == OLE_OK
        && p->enumerated == 0)
        score |= 8192;

    /* 15. **AND THE REFUSALS, EACH WITH THE CODE THAT SAYS WHY.** A
           static object cannot be activated, opened or updated because
           it has no server, and never had one; a link's update option
           is not a thing it has; and locking a server is the one call
           whose whole purpose is a second live task. */
    if (W16OleActivate(p->obj, 0, TRUE, TRUE, 0, 0) == OLE_ERROR_STATIC
        && W16OleQueryOpen(p->obj) == OLE_ERROR_NOT_OPEN
        && W16OleUpdate(p->obj) == OLE_ERROR_STATIC
        && W16OleSetLinkUpdateOptions(p->obj, oleupdate_oncall)
               == OLE_ERROR_STATIC
        && W16OleGetLinkUpdateOptions(p->obj, PF(opt)) == OLE_ERROR_STATIC
        && W16OleLockServer(p->obj, PF(size)) == OLE_ERROR_TASK)
        score |= 16384;

    /* 16. And a creation that would need a server names the code for
           the part that cannot happen rather than answering OLE_OK and
           handing back an object that does nothing. */
    copy_str(p->name, (int)sizeof(p->name), "Paint.Picture");
    if (W16OleCreate(0, 0, PF(name), p->doc, PF(name), PF(obj2),
                     olerender_draw, 0) == OLE_ERROR_LAUNCH)
        score |= 32768;

    /* 17. Deleting one takes its block with it, so the far pointer the
           program still holds names no slot afterwards - which is
           OLE_ERROR_OBJECT rather than a read of whatever the heap has
           since recycled into it. */
    if (W16OleDelete(p->obj) == OLE_OK
        && W16OleQueryType(p->obj, PF(type)) == OLE_ERROR_OBJECT)
        score |= 65536;

    /* 18. And revoking the document takes the rest, which is what stops
           an object outliving the document it names. */
    if (W16OleRevokeClientDoc(p->doc) == OLE_OK
        && W16OleQueryType(p->obj2, PF(type)) == OLE_ERROR_OBJECT)
        score |= 131072;

    if (OpenClipboard(0)) { EmptyClipboard(); CloseClipboard(); }
    W16GlobalFree(probe_hnd);

    if (score == 262143)
        kprintf("ole: selftest OK, %d of %d\n", score, 262143);
    else
        kprintf("ole: SELFTEST WRONG, %d of %d (drew %d of 91, %d astray)\n",
                score, 262143, covered, strayed);
}
