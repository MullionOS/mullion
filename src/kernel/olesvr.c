/*
 * olesvr.c - the OLE SERVER half, milestone 16.31.
 *
 * See olesvr.h for the measurement this rests on. The short form: no
 * OLE client in this distribution can run, so a registered server is
 * never asked for anything, and these eight entry points are the
 * bookkeeping around a vtable nothing will call - except Release,
 * which a revoke has to end in. See call_release below.
 *
 * **WHAT IS KEPT IS WHAT A PROGRAM CAN READ BACK**, which is the test
 * applied to every façade in this project since 16.3: the handles have
 * to be real, distinct and refusable, because a caller checks them.
 * SOUNDREC registers a server, registers a document inside it, renames
 * that document as the file it is editing changes, says it was saved,
 * and revokes both on the way out - so a handle it was given has to be
 * one this file still recognises several minutes later, and one it was
 * not given has to be refused.
 *
 * The class name is LOGGED rather than dropped, on the `sysname.c`
 * terms: what a program claims to be able to serve is the one fact in
 * the whole exchange that has any content, and a silent success says
 * nothing.
 */

#include "task.h"
#include "types.h"
#include "olesvr.h"
#include "olecli.h"
#include "win16.h"
#include "win16seg.h"
#include "serial.h"

#define OLE_SERVERS 4
#define OLE_DOCS    8

struct ole_server {
    int  in_use;
    int  task;
    DWORD vtbl;                 /* the caller's OLESERVER: Release only */
    WORD  inst;
    WORD  use;
    int   blocked;
    char  cls[48];
};

struct ole_doc {
    int  in_use;
    int  task;
    int  server;                /* index, or -1 */
    DWORD vtbl;                 /* the caller's OLESERVERDOC         */
    char name[80];
};

static struct ole_server g_srv[OLE_SERVERS];
static struct ole_doc    g_doc[OLE_DOCS];

static void copy_str(char *dst, int max, const char *src)
{
    int i = 0;

    while (src && src[i] && i < max - 1) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

static struct ole_server *srv_of(LONG h)
{
    int i = (int)h - 1;

    if (i < 0 || i >= OLE_SERVERS || !g_srv[i].in_use) return NULL;
    return &g_srv[i];
}

static struct ole_doc *doc_of(LONG h)
{
    int i = (int)h - 1;

    if (i < 0 || i >= OLE_DOCS || !g_doc[i].in_use) return NULL;
    return &g_doc[i];
}

/* ------------------------------------------------------------------ */

int W16OleRegisterServer(DWORD cls, DWORD srvr, DWORD lph, WORD inst,
                         WORD use)
{
    const char *name = (const char *)w16_ptr(cls);
    LONG *out = (LONG *)w16_ptr(lph);
    int i;

    if (!out) return OLE_ERROR_HANDLE;
    if (!name || !name[0]) return OLE_ERROR_NAME;

    for (i = 0; i < OLE_SERVERS; i++)
        if (!g_srv[i].in_use) break;
    if (i == OLE_SERVERS) {
        kprintf("ole: all %d server registrations are in use\n", OLE_SERVERS);
        return OLE_ERROR_MEMORY;
    }

    g_srv[i].in_use  = 1;
    g_srv[i].task    = task_cur();
    g_srv[i].vtbl    = srvr;
    g_srv[i].inst    = inst;
    g_srv[i].use     = use;
    g_srv[i].blocked = 0;
    copy_str(g_srv[i].cls, (int)sizeof(g_srv[i].cls), name);

    *out = (LONG)(i + 1);
    kprintf("ole: \"%s\" registered as a %s server - and nothing in this "
            "distribution can ask it for an object\n",
            g_srv[i].cls, use == OLE_SERVER_SINGLE ? "single" : "multi");
    return OLE_OK;
}

/*
 * **A REVOKE ENDS IN A CALL TO THE PROGRAM'S OWN Release**, and that
 * call is how a server learns it may quit. Measured off SOUNDREC.EXE's
 * own exit path: with a server registered it clears its handle, calls
 * OleRevokeServer, IGNORES what comes back and returns - and only when
 * it has no server does it post itself the private message that
 * actually closes the window. So the close is in its Release, and a
 * library that never calls Release leaves a program that cannot be
 * shut by File - Exit, Alt+F4 or its system menu, which is what this
 * did until the first real machine was used rather than booted.
 *
 * With no client connected - always, here - the real library called it
 * before OleRevokeServer returned and answered OLE_OK, which is the
 * case that needs no OLE_WAIT_FOR_RELEASE and no message loop to wait
 * in. Release is slot 5 of both OLESERVERVTBL and OLESERVERDOCVTBL, out
 * of the vendor's ole.h, and takes the structure's own far pointer.
 */
#define VTBL_RELEASE 5

static void call_release(DWORD lpstruct, const char *what)
{
    DWORD fn = ole_vtbl_entry(lpstruct, VTBL_RELEASE);
    WORD args[2];

    if (!fn) {
        kprintf("ole: the %s has no Release to call\n", what);
        return;
    }
    args[0] = (WORD)((lpstruct >> 16) & 0xFFFF);
    args[1] = (WORD)(lpstruct & 0xFFFF);
    ole_call_vtbl(fn, args, 2);
}

int W16OleRevokeServer(LONG h)
{
    struct ole_server *s = srv_of(h);
    DWORD vtbl;
    int i, idx;

    if (!s) return OLE_ERROR_HANDLE;
    idx = (int)(s - g_srv);

    /*
     * A server's documents go with it. In Windows the server was
     * required to revoke them first and this is what happened if it did
     * not; here it is also what stops a document handle outliving the
     * slot it names - the same reason every other table in this kernel
     * is swept rather than trusted.
     */
    for (i = 0; i < OLE_DOCS; i++)
        if (g_doc[i].in_use && g_doc[i].server == idx) {
            g_doc[i].in_use = 0;
            call_release(g_doc[i].vtbl, "server document");
        }

    /* The slot is given back BEFORE the call, so a Release that
       registers again - or revokes again - finds a table that is
       already consistent. */
    vtbl = s->vtbl;
    s->in_use = 0;
    kprintf("ole: \"%s\" revoked, calling its Release\n", s->cls);
    call_release(vtbl, "server");
    return OLE_OK;
}

int W16OleBlockServer(LONG h)
{
    struct ole_server *s = srv_of(h);

    if (!s) return OLE_ERROR_HANDLE;
    s->blocked = 1;
    return OLE_OK;
}

/*
 * **THE FLAG IS THE WHOLE CALL**: a program unblocks in a loop and
 * stops when it is told there is nothing left queued. Answering TRUE
 * would be a loop that never ends, so the honest answer here is FALSE
 * and it is the true one - there is no client, so there is no request
 * behind it.
 */
int W16OleUnblockServer(LONG h, DWORD lpf)
{
    struct ole_server *s = srv_of(h);
    BOOL *more = (BOOL *)w16_ptr(lpf);

    if (!s) return OLE_ERROR_HANDLE;
    s->blocked = 0;
    if (more) *more = 0;
    return OLE_OK;
}

int W16OleRegisterServerDoc(LONG h, DWORD name, DWORD doc, DWORD lphdoc)
{
    struct ole_server *s = srv_of(h);
    const char *n = (const char *)w16_ptr(name);
    LONG *out = (LONG *)w16_ptr(lphdoc);
    int i;

    if (!s) return OLE_ERROR_HANDLE;
    if (!out) return OLE_ERROR_HANDLE;

    for (i = 0; i < OLE_DOCS; i++)
        if (!g_doc[i].in_use) break;
    if (i == OLE_DOCS) {
        kprintf("ole: all %d server documents are in use\n", OLE_DOCS);
        return OLE_ERROR_MEMORY;
    }

    g_doc[i].in_use = 1;
    g_doc[i].task   = task_cur();
    g_doc[i].server = (int)(s - g_srv);
    g_doc[i].vtbl   = doc;
    copy_str(g_doc[i].name, (int)sizeof(g_doc[i].name), n ? n : "");

    *out = (LONG)(i + 1);
    kprintf("ole: \"%s\" serves document \"%s\"\n", s->cls, g_doc[i].name);
    return OLE_OK;
}

int W16OleRevokeServerDoc(LONG hdoc)
{
    struct ole_doc *d = doc_of(hdoc);

    if (!d) return OLE_ERROR_HANDLE;
    d->in_use = 0;
    call_release(d->vtbl, "server document");
    return OLE_OK;
}

int W16OleRenameServerDoc(LONG hdoc, DWORD name)
{
    struct ole_doc *d = doc_of(hdoc);
    const char *n = (const char *)w16_ptr(name);

    if (!d) return OLE_ERROR_HANDLE;
    if (!n) return OLE_ERROR_NAME;
    copy_str(d->name, (int)sizeof(d->name), n);
    return OLE_OK;
}

/*
 * "The document was saved", which in Windows told every client holding
 * a link to it that the link was now to a file rather than to an
 * unsaved copy. There is no client, so there is nobody to tell - and
 * the handle is still checked, because a program that passes a stale
 * one has a bug this is the only thing that can report.
 */
int W16OleSavedServerDoc(LONG hdoc)
{
    struct ole_doc *d = doc_of(hdoc);

    if (!d) return OLE_ERROR_HANDLE;
    return OLE_OK;
}

/* ------------------------------------------------------------------ */

void olesvr_task_ended(int task)
{
    int i, n = 0;

    for (i = 0; i < OLE_DOCS; i++)
        if (g_doc[i].in_use && g_doc[i].task == task) { g_doc[i].in_use = 0; n++; }
    for (i = 0; i < OLE_SERVERS; i++)
        if (g_srv[i].in_use && g_srv[i].task == task) { g_srv[i].in_use = 0; n++; }

    if (n) kprintf("ole: %d registration(s) released with the task\n", n);
}
