/*
 * ddeml.c - DDEML, the DDE Management Library, as a module this kernel is.
 *
 * DDEML.DLL is Microsoft's and decision 9 keeps it out, so the kernel is
 * the library - 16.19's answer for LoadLibrary and 16.29's for MCI. Nine
 * binaries on the media on hand import it: ClipBook and ClipSrv, Hearts,
 * Chat, WinMeter, and Access, MS Query and two libraries of the Office
 * CD. Twenty-three of its thirty-eight entry points are wanted, and the
 * fifteen that all of them want are what this is built around.
 *
 * **WHAT THE HANDLES ARE.** A string handle is a GLOBAL ATOM, which is
 * what 3.1's library used, so two programs agree about a name the way
 * raw DDE always did and the comparison is without regard to case. A
 * data handle names a shared global block (GMEM_DDESHARE), whose far
 * pointer is its selector shifted - 16.35. An instance, a conversation
 * and a conversation list are slots in tables here, each with a tag in
 * its high bits so that one kind is never taken for another.
 *
 * **A CALLBACK RUNS IN THE TASK THAT REGISTERED IT.** Each instance has
 * a hidden window made in its own task, and a callback is reached by
 * sending that window a message - which the kernel answers on the
 * owning task's stack when that is another task (task.c's ctx_send), and
 * directly when it is the caller's own. So a server's callback runs with
 * the server's stack and data segment, as 3.1's did through the
 * library's own windows.
 *
 * **TWO KINDS OF PARTNER.** Between two DDEML programs a transaction is
 * a direct call of the other side's callback. With a plain-DDE server -
 * Program Manager above all, which installers built on DDEML talk to -
 * the conversation is real WM_DDE messages, sent from the instance's
 * window: INITIATE, EXECUTE, REQUEST, POKE and TERMINATE, waiting for the
 * answer with a message loop as 3.1's synchronous transactions did.
 * What is not here: a plain-DDE CLIENT reaching a DDEML server, monitor
 * instances, and NetDDE, which is the network.
 */

#include "types.h"
#include "user.h"
#include "window.h"
#include "atom.h"
#include "task.h"
#include "timer.h"
#include "serial.h"
#include "win16.h"
#include "win16seg.h"
#include "win16kernel.h"
#include "ddeml16.h"

#define XTYPF_NOBLOCK   0x0002
#define XTYPF_NODATA    0x0004
#define XTYPF_ACKREQ    0x0008
#define XTYP_ERROR           0x8002
#define XTYP_ADVDATA         0x4010
#define XTYP_ADVREQ          0x2022
#define XTYP_ADVSTART        0x1030
#define XTYP_ADVSTOP         0x8040
#define XTYP_EXECUTE         0x4050
#define XTYP_CONNECT         0x1062
#define XTYP_CONNECT_CONFIRM 0x8072
#define XTYP_XACT_COMPLETE   0x8080
#define XTYP_POKE            0x4090
#define XTYP_REGISTER        0x80A2
#define XTYP_REQUEST         0x20B0
#define XTYP_DISCONNECT      0x80C2
#define XTYP_UNREGISTER      0x80D2
#define XTYP_WILDCONNECT     0x20E2

#define DMLERR_NO_ERROR             0x0000
#define DMLERR_DLL_NOT_INITIALIZED  0x4003
#define DMLERR_DLL_USAGE            0x4004
#define DMLERR_EXECACKTIMEOUT       0x4005
#define DMLERR_INVALIDPARAMETER     0x4006
#define DMLERR_MEMORY_ERROR         0x4008
#define DMLERR_NOTPROCESSED         0x4009
#define DMLERR_NO_CONV_ESTABLISHED  0x400A
#define DMLERR_DATAACKTIMEOUT       0x4002
#define DMLERR_POKEACKTIMEOUT       0x400B

#define CBF_FAIL_SELFCONNECTIONS  0x00001000L
#define CBF_FAIL_CONNECTIONS      0x00002000L
#define CBF_FAIL_ADVISES          0x00004000L
#define CBF_FAIL_EXECUTES         0x00008000L
#define CBF_FAIL_POKES            0x00010000L
#define CBF_FAIL_REQUESTS         0x00020000L
#define CBF_SKIP_CONNECT_CONFIRMS 0x00040000L
#define CBF_SKIP_REGISTRATIONS    0x00080000L
#define CBF_SKIP_UNREGISTRATIONS  0x00100000L
#define CBF_SKIP_DISCONNECTS      0x00200000L
#define APPCMD_CLIENTONLY         0x00000010L
#define APPCLASS_MONITOR          0x00000001L

#define DNS_REGISTER    1
#define DNS_UNREGISTER  2
#define HDATA_APPOWNED  1
#define TIMEOUT_ASYNC   0xFFFFFFFFul

#define ST_CONNECTED  1
#define ST_ADVISE     2
#define ST_ISLOCAL    4
#define ST_CLIENT     16
#define ST_TERMINATED 32
#define ST_INLIST     64
#define ST_ISSELF     256
#define XST_CONNECTED 2

#define DDE_FACK      0x8000
#define DDE_FACKREQ   0x8000
#define DDE_FRESPONSE 0x1000
#define DDE_FRELEASE  0x2000

#define WM_DDE_INITIATE   0x03E0
#define WM_DDE_TERMINATE  0x03E1
#define WM_DDE_ADVISE     0x03E2
#define WM_DDE_UNADVISE   0x03E3
#define WM_DDE_ACK        0x03E4
#define WM_DDE_DATA       0x03E5
#define WM_DDE_REQUEST    0x03E6
#define WM_DDE_POKE       0x03E7
#define WM_DDE_EXECUTE    0x03E8

/* The library's own messages to an instance's window, in the WM_USER
   range: a callback to be made, and an asynchronous transaction's end. */
#define DM_CALL  0x7F40
#define DM_XACT  0x7F41

#define GMEM_DDE (0x0002 | 0x0040 | 0x2000)   /* moveable, zeroed, shared */

#define INST_MAX  16
#define CONV_MAX  64
#define DATA_MAX  256
#define SVC_MAX   32
#define LINK_MAX  64
#define LIST_MAX  8
#define REQ_MAX   16
#define XACT_MAX  16

#define TAG_CONV  0x0DC00000ul
#define TAG_DATA  0x0DA00000ul
#define TAG_LIST  0x0DB00000ul

struct dinst {
    int    used;
    DWORD  proc;                /* the 16-bit callback */
    DWORD  afcmd;
    int    task;
    HWND   hwnd;
    WORD   lasterr;
};

struct dconv {
    int    used;
    int    inst;
    int    partner;             /* the other side's slot, or -1 for raw */
    int    client;
    int    list;                /* a conversation list's slot, or -1 */
    DWORD  svc, topic;
    DWORD  user;
    HWND   raw;                 /* a plain-DDE server's window */
    volatile int got;           /* a raw answer arrived */
    WORD   status, hdata;
    int    dead;
};

struct ddata {
    int    used;
    int    inst;
    WORD   sel;
    DWORD  size;
    WORD   fmt;
    DWORD  item;
    int    owned;               /* HDATA_APPOWNED: the program frees it */
};

struct dsvc  { int used; int inst; DWORD hsz; };
struct dlink { int used; int conv; DWORD item; WORD fmt; int nodata; };
struct dlist { int used; int inst; };

struct dreq {
    int    used;
    DWORD  proc;
    WORD   type, fmt;
    DWORD  conv, hsz1, hsz2, data, d1, d2;
    DWORD  ret;
};

struct dxact {
    int    used;
    int    inst;
    WORD   fmt;
    DWORD  conv, topic, item, data, id, status;
};

static struct dinst g_inst[INST_MAX];
static struct dconv g_conv[CONV_MAX];
static struct ddata g_data[DATA_MAX];
static struct dsvc  g_svc[SVC_MAX];
static struct dlink g_link[LINK_MAX];
static struct dlist g_list[LIST_MAX];
static struct dreq  g_req[REQ_MAX];
static struct dxact g_xact[XACT_MAX];
static ATOM  g_class;
static DWORD g_xact_id = 1;

/* ---- handles ---------------------------------------------------------- */

static struct dinst *inst_of(DWORD id)
{
    if (id < 1 || id > INST_MAX || !g_inst[id - 1].used) return NULL;
    return &g_inst[id - 1];
}

static int conv_slot(DWORD h)
{
    DWORD i = h - TAG_CONV - 1;

    if ((h & 0xFFF00000ul) != TAG_CONV || i >= CONV_MAX
        || !g_conv[i].used) return -1;
    return (int)i;
}

static DWORD conv_handle(int i) { return i < 0 ? 0 : TAG_CONV + 1 + i; }

static int data_slot(DWORD h)
{
    DWORD i = h - TAG_DATA - 1;

    if ((h & 0xFFF00000ul) != TAG_DATA || i >= DATA_MAX
        || !g_data[i].used) return -1;
    return (int)i;
}

static DWORD data_handle(int i) { return i < 0 ? 0 : TAG_DATA + 1 + i; }

static void set_err(int ii, WORD e) { if (ii >= 0) g_inst[ii].lasterr = e; }

/* ---- strings ---------------------------------------------------------- */

static int hsz_name(DWORD hsz, char *buf, int max)
{
    if (!hsz || hsz > 0xFFFF) { buf[0] = 0; return 0; }
    return (int)atom_name(1, (ATOM)hsz, buf, max);
}

static int name_ieq(const char *a, const char *b)
{
    while (*a && *b) {
        int x = *a++, y = *b++;
        if (x >= 'a' && x <= 'z') x -= 32;
        if (y >= 'a' && y <= 'z') y -= 32;
        if (x != y) return 0;
    }
    return !*a && !*b;
}

/* Two string handles name the same string, or either is the wildcard. */
static int hsz_match(DWORD want, DWORD have)
{
    char a[256], b[256];

    if (!want) return 1;
    if (want == have) return 1;
    hsz_name(want, a, (int)sizeof a);
    hsz_name(have, b, (int)sizeof b);
    return a[0] && name_ieq(a, b);
}

/* ---- data ------------------------------------------------------------- */

static void copy_far(uint8_t *dst, const uint8_t *src, DWORD n)
{
    while (n--) *dst++ = *src++;
}

static int data_new(int ii, DWORD size, WORD fmt, DWORD item, int owned)
{
    int i;
    WORD sel;

    for (i = 0; i < DATA_MAX; i++)
        if (!g_data[i].used) break;
    if (i == DATA_MAX) {
        kprintf("dde: all %d data handles are in use\n", DATA_MAX);
        return -1;
    }
    sel = W16GlobalAlloc(GMEM_DDE, size ? size : 1);
    if (!sel) return -1;
    g_data[i].used = 1;
    g_data[i].inst = ii;
    g_data[i].sel = sel;
    g_data[i].size = size;
    g_data[i].fmt = fmt;
    g_data[i].item = item;
    g_data[i].owned = owned;
    return i;
}

static uint8_t *data_bytes(int d)
{
    return (uint8_t *)w16_ptr((DWORD)g_data[d].sel << 16);
}

static void data_free(int d)
{
    if (d < 0 || !g_data[d].used) return;
    W16GlobalFree(g_data[d].sel);
    g_data[d].used = 0;
}

/* A copy of a data handle for another instance, which frees it. */
static int data_copy(int d, int ii)
{
    int n;

    if (d < 0) return -1;
    n = data_new(ii, g_data[d].size, g_data[d].fmt, g_data[d].item, 0);
    if (n >= 0) copy_far(data_bytes(n), data_bytes(d), g_data[d].size);
    return n;
}

/* ---- calling a callback ----------------------------------------------- */

static DWORD call_direct(struct dreq *r)
{
    struct win16_ctx c;
    WORD a[14];

    if (!r->proc || !win16_context(&c)) return 0;
    a[0] = r->type;
    a[1] = r->fmt;
    a[2] = (WORD)(r->conv >> 16);  a[3]  = (WORD)r->conv;
    a[4] = (WORD)(r->hsz1 >> 16);  a[5]  = (WORD)r->hsz1;
    a[6] = (WORD)(r->hsz2 >> 16);  a[7]  = (WORD)r->hsz2;
    a[8] = (WORD)(r->data >> 16);  a[9]  = (WORD)r->data;
    a[10] = (WORD)(r->d1 >> 16);   a[11] = (WORD)r->d1;
    a[12] = (WORD)(r->d2 >> 16);   a[13] = (WORD)r->d2;
    return win16_call_on(r->proc, c.ss, c.sp, c.ds, a, 14);
}

/*
 * A callback of instance II, in its own task: a message to its window,
 * which the kernel answers on that task's stack when it is another's.
 * The arguments are in a slot rather than in lParam, which is thirty-two
 * bits where a pointer here is sixty-four.
 */
static DWORD callback(int ii, WORD type, WORD fmt, DWORD conv, DWORD hsz1,
                      DWORD hsz2, DWORD data, DWORD d1, DWORD d2)
{
    struct dinst *in;
    struct dreq *r;
    DWORD ret;
    int k;

    if (ii < 0 || !g_inst[ii].used) return 0;
    in = &g_inst[ii];
    if (!in->proc || (in->afcmd & APPCLASS_MONITOR)) return 0;
    for (k = 0; k < REQ_MAX && g_req[k].used; k++) { }
    if (k == REQ_MAX) {
        kprintf("dde: callbacks nested %d deep, refused\n", REQ_MAX);
        return 0;
    }
    r = &g_req[k];
    r->used = 1;
    r->proc = in->proc;
    r->type = type; r->fmt = fmt; r->conv = conv;
    r->hsz1 = hsz1; r->hsz2 = hsz2; r->data = data; r->d1 = d1; r->d2 = d2;
    r->ret = 0;
    if (in->hwnd) SendMessage(in->hwnd, DM_CALL, 0, (LPARAM)k);
    else r->ret = call_direct(r);
    ret = r->ret;
    r->used = 0;
    return ret;
}

/* ---- the plain-DDE side ----------------------------------------------- */

static int g_pend_inst = -1;     /* an INITIATE under way, for this one */
static HWND g_pend_server;

static int raw_conv_of(HWND own, HWND server)
{
    int i;

    for (i = 0; i < CONV_MAX; i++)
        if (g_conv[i].used && g_conv[i].raw == server
            && g_conv[i].inst >= 0 && g_inst[g_conv[i].inst].hwnd == own)
            return i;
    return -1;
}

static void raw_message(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    int c;

    if (msg == WM_DDE_ACK && g_pend_inst >= 0
        && g_inst[g_pend_inst].hwnd == h) {
        if (!g_pend_server) g_pend_server = (HWND)wp;
        else PostMessage((HWND)wp, WM_DDE_TERMINATE, (WPARAM)h, 0);
        return;
    }
    c = raw_conv_of(h, (HWND)wp);
    if (c < 0) return;
    switch (msg) {
    case WM_DDE_ACK:
        g_conv[c].status = LOWORD(lp);
        g_conv[c].hdata = 0;
        g_conv[c].got = 1;
        break;
    case WM_DDE_DATA:
        g_conv[c].status = DDE_FACK;
        g_conv[c].hdata = LOWORD(lp);
        g_conv[c].got = 1;
        break;
    case WM_DDE_TERMINATE:
        g_conv[c].dead = 1;
        g_conv[c].got = 1;
        break;
    }
}

/* Messages pumped until a raw answer arrives or the time runs out. */
static int raw_wait(int c, DWORD ms)
{
    uint32_t t0 = timer_ms();
    MSG m;

    if (ms < 1000 || ms > 60000) ms = 10000;
    while (!g_conv[c].got && timer_ms() - t0 < ms) {
        if (PeekMessage(&m, 0, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) {
                PostQuitMessage((int)m.wParam);
                break;
            }
            TranslateMessage(&m);
            DispatchMessage(&m);
        } else {
            ctx_yield();
        }
    }
    return g_conv[c].got;
}

/* A conversation with whatever plain-DDE window answers an INITIATE. */
static int raw_connect(int ii, DWORD svc, DWORD topic)
{
    HWND order[MAX_WINDOWS];
    int n = win_paint_order(order, MAX_WINDOWS), i, c;
    HWND own = g_inst[ii].hwnd;

    if (!own) return -1;
    g_pend_inst = ii;
    g_pend_server = 0;
    for (i = n - 1; i >= 0 && !g_pend_server; i--) {
        struct window *w = win_get(order[i]);

        if (!w || (w->style & WS_CHILD) || order[i] == own) continue;
        SendMessage(order[i], WM_DDE_INITIATE, (WPARAM)own,
                    MAKELONG((WORD)svc, (WORD)topic));
    }
    g_pend_inst = -1;
    if (!g_pend_server) return -1;

    for (c = 0; c < CONV_MAX && g_conv[c].used; c++) { }
    if (c == CONV_MAX) return -1;
    g_conv[c].used = 1;
    g_conv[c].inst = ii;
    g_conv[c].partner = -1;
    g_conv[c].client = 1;
    g_conv[c].list = -1;
    g_conv[c].svc = svc;
    g_conv[c].topic = topic;
    g_conv[c].user = 0;
    g_conv[c].raw = g_pend_server;
    g_conv[c].got = 0;
    g_conv[c].dead = 0;
    kprintf("dde: a plain-DDE conversation with window %u\n",
            (unsigned)g_pend_server);
    return c;
}

/* One block of BYTES bytes, the first HDR of them zero, for a message. */
static WORD raw_block(DWORD bytes)
{
    return W16GlobalAlloc(GMEM_DDE, bytes ? bytes : 1);
}

static DWORD raw_transaction(int c, const uint8_t *src, DWORD cb,
                             DWORD item, WORD fmt, WORD type, DWORD timeout,
                             DWORD *status)
{
    struct dconv *cv = &g_conv[c];
    HWND own = g_inst[cv->inst].hwnd;
    WORD h = 0;
    uint8_t *p;

    cv->got = 0;
    cv->hdata = 0;
    switch (type) {
    case XTYP_EXECUTE:
        h = raw_block(cb + 1);
        if (!h) return 0;
        p = (uint8_t *)w16_ptr((DWORD)h << 16);
        if (src) copy_far(p, src, cb);
        p[cb] = 0;
        PostMessage(cv->raw, WM_DDE_EXECUTE, (WPARAM)own, MAKELONG(0, h));
        break;
    case XTYP_REQUEST:
        PostMessage(cv->raw, WM_DDE_REQUEST, (WPARAM)own,
                    MAKELONG(fmt, (WORD)item));
        break;
    case XTYP_POKE:
        h = raw_block(cb + 4);
        if (!h) return 0;
        p = (uint8_t *)w16_ptr((DWORD)h << 16);
        p[0] = 0; p[1] = (uint8_t)(DDE_FRELEASE >> 8);
        p[2] = (uint8_t)fmt; p[3] = (uint8_t)(fmt >> 8);
        if (src) copy_far(p + 4, src, cb);
        PostMessage(cv->raw, WM_DDE_POKE, (WPARAM)own,
                    MAKELONG(h, (WORD)item));
        break;
    default:
        kprintf("dde: transaction 0x%x with a plain-DDE server is not "
                "here\n", type);
        return 0;
    }

    if (!raw_wait(c, timeout)) {
        set_err(cv->inst, type == XTYP_REQUEST ? DMLERR_DATAACKTIMEOUT
                : type == XTYP_POKE ? DMLERR_POKEACKTIMEOUT
                : DMLERR_EXECACKTIMEOUT);
        return 0;
    }
    /* The block we posted is ours to free whatever the answer was; a
       server that took it with fRelease would have freed a POKE, but the
       servers here do not. */
    if (h && type == XTYP_EXECUTE) W16GlobalFree(h);
    *status = cv->status;

    if (type == XTYP_REQUEST && cv->hdata) {
        const uint8_t *q = (const uint8_t *)w16_ptr((DWORD)cv->hdata << 16);
        DWORD size = W16GlobalSize(cv->hdata);
        WORD flags = (WORD)(q[0] | q[1] << 8);
        int d = size > 4 ? data_new(cv->inst, size - 4,
                                    (WORD)(q[2] | q[3] << 8), item, 0) : -1;

        if (d >= 0) copy_far(data_bytes(d), q + 4, size - 4);
        if (flags & DDE_FACKREQ)
            PostMessage(cv->raw, WM_DDE_ACK, (WPARAM)own,
                        MAKELONG(DDE_FACK, (WORD)item));
        if (flags & DDE_FRELEASE) W16GlobalFree(cv->hdata);
        cv->hdata = 0;
        return data_handle(d);
    }
    return (cv->status & DDE_FACK) ? 1 : 0;
}

/* ---- the instance's window -------------------------------------------- */

static LRESULT dde_wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == DM_CALL) {
        int k = (int)lp;

        if (k >= 0 && k < REQ_MAX && g_req[k].used)
            g_req[k].ret = call_direct(&g_req[k]);
        return 0;
    }
    if (msg == DM_XACT) {
        int k = (int)lp;

        if (k >= 0 && k < XACT_MAX && g_xact[k].used) {
            struct dxact *x = &g_xact[k];

            x->used = 0;
            callback(x->inst, XTYP_XACT_COMPLETE, x->fmt, x->conv, x->topic,
                     x->item, x->data, x->id, x->status);
        }
        return 0;
    }
    if (msg >= WM_DDE_INITIATE && msg <= WM_DDE_EXECUTE) {
        raw_message(h, msg, wp, lp);
        return 0;
    }
    return DefWindowProc(h, msg, wp, lp);
}

/* ---- instances -------------------------------------------------------- */

static int inst_new(DWORD proc, DWORD afcmd, int with_window)
{
    int i;

    for (i = 0; i < INST_MAX && g_inst[i].used; i++) { }
    if (i == INST_MAX) {
        kprintf("dde: all %d instances are in use\n", INST_MAX);
        return -1;
    }
    if (with_window && !g_class) {
        WNDCLASS wc;
        int k;

        for (k = 0; k < (int)sizeof wc; k++) ((char *)&wc)[k] = 0;
        wc.lpfnWndProc = dde_wndproc;
        wc.lpszClassName = "DDEMLMom";
        g_class = RegisterClass(&wc);
    }
    g_inst[i].used = 1;
    g_inst[i].proc = proc;
    g_inst[i].afcmd = afcmd;
    g_inst[i].task = task_cur();
    g_inst[i].lasterr = 0;
    g_inst[i].hwnd = with_window
        ? CreateWindow("DDEMLMom", "", WS_POPUP, 0, 0, 0, 0, 0, 0, 0, NULL)
        : 0;
    return i;
}

static void conv_end(int c, int tell);

static void inst_end(int ii, int tell)
{
    int k;

    for (k = 0; k < CONV_MAX; k++)
        if (g_conv[k].used && g_conv[k].inst == ii) conv_end(k, tell);
    for (k = 0; k < SVC_MAX; k++)
        if (g_svc[k].used && g_svc[k].inst == ii) g_svc[k].used = 0;
    for (k = 0; k < DATA_MAX; k++)
        if (g_data[k].used && g_data[k].inst == ii) data_free(k);
    for (k = 0; k < LIST_MAX; k++)
        if (g_list[k].used && g_list[k].inst == ii) g_list[k].used = 0;
    for (k = 0; k < XACT_MAX; k++)
        if (g_xact[k].used && g_xact[k].inst == ii) g_xact[k].used = 0;
    if (g_inst[ii].hwnd) DestroyWindow(g_inst[ii].hwnd);
    g_inst[ii].used = 0;
}

WORD W16DdeInitialize(DWORD pid, DWORD proc, DWORD afcmd, DWORD res)
{
    DWORD *id = (DWORD *)w16_ptr(pid);
    int ii;

    (void)res;
    if (!id) return DMLERR_INVALIDPARAMETER;
    if (*id) {
        /* A second call with the instance re-initialises its flags. */
        struct dinst *in = inst_of(*id);

        if (!in) return DMLERR_INVALIDPARAMETER;
        in->afcmd = afcmd;
        return DMLERR_NO_ERROR;
    }
    if (!proc) return DMLERR_INVALIDPARAMETER;
    ii = inst_new(proc, afcmd, 1);
    if (ii < 0) return DMLERR_DLL_USAGE;
    *id = (DWORD)(ii + 1);
    kprintf("dde: instance %d for task %d, flags 0x%x\n", ii + 1,
            task_cur(), (unsigned)afcmd);
    return DMLERR_NO_ERROR;
}

BOOL W16DdeUninitialize(DWORD id)
{
    if (!inst_of(id)) return FALSE;
    inst_end((int)id - 1, 1);
    return TRUE;
}

void dde_task_ended(int task)
{
    int i;

    for (i = 0; i < INST_MAX; i++)
        if (g_inst[i].used && g_inst[i].task == task) {
            kprintf("dde: instance %d given back with its task\n", i + 1);
            inst_end(i, 0);
        }
}

WORD W16DdeGetLastError(DWORD id)
{
    struct dinst *in = inst_of(id);
    WORD e;

    if (!in) return DMLERR_DLL_NOT_INITIALIZED;
    e = in->lasterr;
    in->lasterr = 0;
    return e;
}

BOOL W16DdeEnableCallback(DWORD id, DWORD hconv, WORD cmd)
{
    (void)hconv; (void)cmd;
    return inst_of(id) != NULL;     /* nothing is ever queued here */
}

/* ---- string handles --------------------------------------------------- */

DWORD W16DdeCreateStringHandle(DWORD id, DWORD psz, WORD codepage)
{
    const char *s = (const char *)w16_ptr(psz);

    (void)codepage;
    if (!inst_of(id) || !s || !s[0]) return 0;
    return (DWORD)atom_add(1, s);
}

BOOL W16DdeFreeStringHandle(DWORD id, DWORD hsz)
{
    if (!inst_of(id) || !hsz || hsz > 0xFFFF) return FALSE;
    atom_delete(1, (ATOM)hsz);
    return TRUE;
}

BOOL W16DdeKeepStringHandle(DWORD id, DWORD hsz)
{
    char b[256];

    if (!inst_of(id) || !hsz_name(hsz, b, (int)sizeof b)) return FALSE;
    atom_add(1, b);
    return TRUE;
}

DWORD W16DdeQueryString(DWORD id, DWORD hsz, DWORD psz, DWORD max,
                        WORD codepage)
{
    char b[256];
    char *out = (char *)w16_ptr(psz);
    int n, i;

    (void)codepage;
    if (!inst_of(id)) return 0;
    n = hsz_name(hsz, b, (int)sizeof b);
    if (!out) return (DWORD)n;
    if (!max) return 0;
    for (i = 0; i < n && (DWORD)i < max - 1; i++) out[i] = b[i];
    out[i] = 0;
    return (DWORD)i;
}

int W16DdeCmpStringHandles(DWORD a, DWORD b)
{
    char x[256], y[256];
    int i;

    if (a == b) return 0;
    hsz_name(a, x, (int)sizeof x);
    hsz_name(b, y, (int)sizeof y);
    for (i = 0;; i++) {
        int p = x[i], q = y[i];
        if (p >= 'a' && p <= 'z') p -= 32;
        if (q >= 'a' && q <= 'z') q -= 32;
        if (p != q) return p < q ? -1 : 1;
        if (!p) return 0;
    }
}

/* ---- data handles ----------------------------------------------------- */

DWORD W16DdeCreateDataHandle(DWORD id, DWORD src, DWORD cb, DWORD off,
                             DWORD item, WORD fmt, WORD flags)
{
    const uint8_t *s = (const uint8_t *)w16_ptr(src);
    int d;

    if (!inst_of(id)) return 0;
    d = data_new((int)id - 1, off + cb, fmt, item, flags & HDATA_APPOWNED);
    if (d < 0) {
        set_err((int)id - 1, DMLERR_MEMORY_ERROR);
        return 0;
    }
    if (s && cb) copy_far(data_bytes(d) + off, s, cb);
    return data_handle(d);
}

DWORD W16DdeAddData(DWORD h, DWORD src, DWORD cb, DWORD off)
{
    const uint8_t *s = (const uint8_t *)w16_ptr(src);
    int d = data_slot(h);

    if (d < 0) return 0;
    if (off + cb > g_data[d].size) {
        if (W16GlobalReAlloc(g_data[d].sel, off + cb, 0x0042) !=
            g_data[d].sel) return 0;
        g_data[d].size = off + cb;
    }
    if (s && cb) copy_far(data_bytes(d) + off, s, cb);
    return h;
}

DWORD W16DdeGetData(DWORD h, DWORD dst, DWORD max, DWORD off)
{
    uint8_t *out = (uint8_t *)w16_ptr(dst);
    int d = data_slot(h);
    DWORD n;

    if (d < 0 || off > g_data[d].size) return 0;
    n = g_data[d].size - off;
    if (!out) return n;
    if (n > max) n = max;
    copy_far(out, data_bytes(d) + off, n);
    return n;
}

DWORD W16DdeAccessData(DWORD h, DWORD pcb)
{
    DWORD *cb = (DWORD *)w16_ptr(pcb);
    int d = data_slot(h);

    if (d < 0) return 0;
    if (cb) *cb = g_data[d].size;
    return (DWORD)g_data[d].sel << 16;
}

BOOL W16DdeUnaccessData(DWORD h)
{
    return data_slot(h) >= 0;
}

BOOL W16DdeFreeDataHandle(DWORD h)
{
    int d = data_slot(h);

    if (d < 0) return FALSE;
    data_free(d);
    return TRUE;
}

/* ---- the name service ------------------------------------------------- */

DWORD W16DdeNameService(DWORD id, DWORD hsz1, DWORD hsz2, WORD cmd)
{
    int ii = (int)id - 1, k, j;

    (void)hsz2;
    if (!inst_of(id)) return 0;
    if (cmd & DNS_REGISTER) {
        if (!hsz1) return 0;
        for (k = 0; k < SVC_MAX && g_svc[k].used; k++) { }
        if (k == SVC_MAX) return 0;
        g_svc[k].used = 1;
        g_svc[k].inst = ii;
        g_svc[k].hsz = hsz1;
        {
            char b[64];

            hsz_name(hsz1, b, (int)sizeof b);
            kprintf("dde: instance %d serves \"%s\"\n", ii + 1, b);
        }
        for (j = 0; j < INST_MAX; j++)
            if (j != ii && g_inst[j].used
                && !(g_inst[j].afcmd & CBF_SKIP_REGISTRATIONS))
                callback(j, XTYP_REGISTER, 0, 0, hsz1, hsz1, 0, 0, 0);
    }
    if (cmd & DNS_UNREGISTER) {
        for (k = 0; k < SVC_MAX; k++)
            if (g_svc[k].used && g_svc[k].inst == ii
                && (!hsz1 || g_svc[k].hsz == hsz1)) {
                g_svc[k].used = 0;
                for (j = 0; j < INST_MAX; j++)
                    if (j != ii && g_inst[j].used
                        && !(g_inst[j].afcmd & CBF_SKIP_UNREGISTRATIONS))
                        callback(j, XTYP_UNREGISTER, 0, 0, g_svc[k].hsz,
                                 g_svc[k].hsz, 0, 0, 0);
            }
    }
    return 1;
}

/* ---- conversations ---------------------------------------------------- */

static int conv_new(int ii, int client, DWORD svc, DWORD topic)
{
    int c;

    for (c = 0; c < CONV_MAX && g_conv[c].used; c++) { }
    if (c == CONV_MAX) {
        kprintf("dde: all %d conversations are in use\n", CONV_MAX);
        return -1;
    }
    g_conv[c].used = 1;
    g_conv[c].inst = ii;
    g_conv[c].partner = -1;
    g_conv[c].client = client;
    g_conv[c].list = -1;
    g_conv[c].svc = svc;
    g_conv[c].topic = topic;
    g_conv[c].user = 0;
    g_conv[c].raw = 0;
    g_conv[c].got = 0;
    g_conv[c].dead = 0;
    return c;
}

static void conv_end(int c, int tell)
{
    struct dconv *cv = &g_conv[c];
    int p = cv->partner, k;

    if (!cv->used) return;
    for (k = 0; k < LINK_MAX; k++)
        if (g_link[k].used && (g_link[k].conv == c || g_link[k].conv == p))
            g_link[k].used = 0;
    if (cv->raw) {
        if (tell && !cv->dead)
            PostMessage(cv->raw, WM_DDE_TERMINATE,
                        (WPARAM)g_inst[cv->inst].hwnd, 0);
    } else if (p >= 0 && g_conv[p].used) {
        int pi = g_conv[p].inst;

        g_conv[p].partner = -1;
        g_conv[p].dead = 1;
        if (tell && !(g_inst[pi].afcmd & CBF_SKIP_DISCONNECTS))
            callback(pi, XTYP_DISCONNECT, 0, conv_handle(p), 0, 0, 0, 0,
                     pi == cv->inst);
        g_conv[p].used = 0;
    }
    cv->used = 0;
}

/* The first server instance after FROM offering SVC that accepts TOPIC. */
static int try_connect(int ci, DWORD svc, DWORD topic, DWORD pcc, int *from)
{
    for (; *from < SVC_MAX; (*from)++) {
        struct dsvc *s = &g_svc[*from];
        int si, sc, cc;
        DWORD ok;

        if (!s->used || !hsz_match(svc, s->hsz)) continue;
        si = s->inst;
        if (g_inst[si].afcmd & (CBF_FAIL_CONNECTIONS | APPCMD_CLIENTONLY))
            continue;
        if (si == ci && (g_inst[si].afcmd & CBF_FAIL_SELFCONNECTIONS))
            continue;
        ok = callback(si, XTYP_CONNECT, 0, 0, topic, s->hsz, 0, pcc,
                      si == ci);
        if (!ok) continue;
        cc = conv_new(ci, 1, s->hsz, topic);
        sc = conv_new(si, 0, s->hsz, topic);
        if (cc < 0 || sc < 0) {
            if (cc >= 0) g_conv[cc].used = 0;
            if (sc >= 0) g_conv[sc].used = 0;
            return -1;
        }
        g_conv[cc].partner = sc;
        g_conv[sc].partner = cc;
        if (!(g_inst[si].afcmd & CBF_SKIP_CONNECT_CONFIRMS))
            callback(si, XTYP_CONNECT_CONFIRM, 0, conv_handle(sc), topic,
                     s->hsz, 0, 0, si == ci);
        (*from)++;
        return cc;
    }
    return -1;
}

DWORD W16DdeConnect(DWORD id, DWORD svc, DWORD topic, DWORD pcc)
{
    int ii = (int)id - 1, from = 0, c;
    char a[64], b[64];

    if (!inst_of(id)) return 0;
    hsz_name(svc, a, (int)sizeof a);
    hsz_name(topic, b, (int)sizeof b);
    c = try_connect(ii, svc, topic, pcc, &from);
    if (c < 0 && svc && topic) c = raw_connect(ii, svc, topic);
    kprintf("dde: instance %d connects to \"%s\" \"%s\": %s\n", ii + 1, a,
            b, c < 0 ? "nobody answered" : "connected");
    if (c < 0) {
        set_err(ii, DMLERR_NO_CONV_ESTABLISHED);
        return 0;
    }
    return conv_handle(c);
}

BOOL W16DdeDisconnect(DWORD hconv)
{
    int c = conv_slot(hconv);

    if (c < 0) return FALSE;
    conv_end(c, 1);
    return TRUE;
}

DWORD W16DdeReconnect(DWORD hconv)
{
    (void)hconv;
    return 0;
}

BOOL W16DdeSetUserHandle(DWORD hconv, DWORD id, DWORD user)
{
    int c = conv_slot(hconv);

    (void)id;
    if (c < 0) return FALSE;
    g_conv[c].user = user;
    return TRUE;
}

WORD W16DdeQueryConvInfo(DWORD hconv, DWORD xact, DWORD pinfo)
{
    uint8_t *p = (uint8_t *)w16_ptr(pinfo);
    int c = conv_slot(hconv), k, n, links = 0;
    struct dconv *cv;
    uint8_t buf[60];
    DWORD partner;
    WORD st;

    (void)xact;
    if (c < 0 || !p) return 0;
    cv = &g_conv[c];
    for (k = 0; k < LINK_MAX; k++)
        if (g_link[k].used && (g_link[k].conv == c
                               || g_link[k].conv == cv->partner)) links = 1;
    st = (WORD)((cv->dead ? ST_TERMINATED : ST_CONNECTED)
                | (cv->client ? ST_CLIENT : 0) | (cv->raw ? 0 : ST_ISLOCAL)
                | (links ? ST_ADVISE : 0) | (cv->list >= 0 ? ST_INLIST : 0)
                | (cv->partner >= 0 && g_conv[cv->partner].inst == cv->inst
                   ? ST_ISSELF : 0));
    partner = cv->partner >= 0 ? conv_handle(cv->partner) : 0;
    for (k = 0; k < 60; k++) buf[k] = 0;
#define PUT32(o, v) do { DWORD _v = (v); buf[o] = (uint8_t)_v; \
        buf[o + 1] = (uint8_t)(_v >> 8); buf[o + 2] = (uint8_t)(_v >> 16); \
        buf[o + 3] = (uint8_t)(_v >> 24); } while (0)
#define PUT16(o, v) do { buf[o] = (uint8_t)(v); \
        buf[o + 1] = (uint8_t)((v) >> 8); } while (0)
    PUT32(0, 60);
    PUT32(4, cv->user);
    PUT32(8, partner);
    PUT32(12, cv->svc);
    PUT32(16, cv->svc);
    PUT32(20, cv->topic);
    PUT32(24, 0);
    PUT16(28, 0);
    PUT16(30, 0);
    PUT16(32, st);
    PUT16(34, XST_CONNECTED);
    PUT16(36, g_inst[cv->inst].lasterr);
    PUT32(38, cv->list >= 0 ? TAG_LIST + 1 + cv->list : 0);
    PUT16(42, 16);
#undef PUT32
#undef PUT16
    /* As much as the caller's cb says its structure holds. */
    n = (int)(p[0] | p[1] << 8);
    if (n <= 0 || n > 60) n = 60;
    for (k = 0; k < n; k++) p[k] = buf[k];
    return (WORD)n;
}

/* ---- conversation lists ----------------------------------------------- */

DWORD W16DdeConnectList(DWORD id, DWORD svc, DWORD topic, DWORD list,
                        DWORD pcc)
{
    int ii = (int)id - 1, l, from = 0, c, n = 0;

    if (!inst_of(id)) return 0;
    if (list) {
        l = (int)(list - TAG_LIST - 1);
        if (l < 0 || l >= LIST_MAX || !g_list[l].used) return 0;
    } else {
        for (l = 0; l < LIST_MAX && g_list[l].used; l++) { }
        if (l == LIST_MAX) return 0;
        g_list[l].used = 1;
        g_list[l].inst = ii;
    }
    while ((c = try_connect(ii, svc, topic, pcc, &from)) >= 0) {
        g_conv[c].list = l;
        n++;
    }
    kprintf("dde: a conversation list of %d for instance %d\n", n, ii + 1);
    if (!n && !list) {
        g_list[l].used = 0;
        set_err(ii, DMLERR_NO_CONV_ESTABLISHED);
        return 0;
    }
    return TAG_LIST + 1 + (DWORD)l;
}

DWORD W16DdeQueryNextServer(DWORD list, DWORD prev)
{
    int l = (int)(list - TAG_LIST - 1), c = prev ? conv_slot(prev) + 1 : 0;

    if (l < 0 || l >= LIST_MAX || !g_list[l].used || c < 0) return 0;
    for (; c < CONV_MAX; c++)
        if (g_conv[c].used && g_conv[c].list == l) return conv_handle(c);
    return 0;
}

BOOL W16DdeDisconnectList(DWORD list)
{
    int l = (int)(list - TAG_LIST - 1), c;

    if (l < 0 || l >= LIST_MAX || !g_list[l].used) return FALSE;
    for (c = 0; c < CONV_MAX; c++)
        if (g_conv[c].used && g_conv[c].list == l) conv_end(c, 1);
    g_list[l].used = 0;
    return TRUE;
}

/* ---- transactions ----------------------------------------------------- */

static DWORD local_transaction(int c, DWORD pdata, DWORD cb, DWORD item,
                               WORD fmt, WORD type, DWORD *status)
{
    struct dconv *cv = &g_conv[c];
    int p = cv->partner, si, k, d = -1;
    DWORD r, sconv, h = 0;
    WORD kind = (WORD)(type & ~(XTYPF_NODATA | XTYPF_ACKREQ));

    if (p < 0 || !g_conv[p].used) {
        set_err(cv->inst, DMLERR_NO_CONV_ESTABLISHED);
        return 0;
    }
    si = g_conv[p].inst;
    sconv = conv_handle(p);

    /* The data the client hands over: a handle it made, or bytes. */
    if (kind == XTYP_POKE || kind == XTYP_EXECUTE) {
        if (cb == 0xFFFFFFFFul) {
            d = data_slot(pdata);
        } else {
            d = data_new(cv->inst, cb, fmt, item, 0);
            if (d >= 0 && pdata)
                copy_far(data_bytes(d), (const uint8_t *)w16_ptr(pdata), cb);
        }
        if (d < 0) {
            set_err(cv->inst, DMLERR_MEMORY_ERROR);
            return 0;
        }
        h = data_handle(d);
    }

    switch (kind) {
    case XTYP_REQUEST:
        if (g_inst[si].afcmd & CBF_FAIL_REQUESTS) break;
        r = callback(si, XTYP_REQUEST, fmt, sconv, cv->topic, item, 0, 0, 0);
        d = data_slot(r);
        if (d < 0) break;
        *status = DDE_FACK;
        /* The server's own handle passes over unless it keeps it. */
        if (g_data[d].owned) d = data_copy(d, cv->inst);
        else g_data[d].inst = cv->inst;
        return data_handle(d);
    case XTYP_POKE:
    case XTYP_EXECUTE:
        if (g_inst[si].afcmd & (kind == XTYP_POKE ? CBF_FAIL_POKES
                                : CBF_FAIL_EXECUTES)) r = 0;
        else
            r = callback(si, kind, kind == XTYP_POKE ? fmt : 0, sconv,
                         cv->topic, kind == XTYP_POKE ? item : 0, h, 0, 0);
        if (cb != 0xFFFFFFFFul || !g_data[d].owned) data_free(d);
        *status = (WORD)r;
        if (r & DDE_FACK) return 1;
        break;
    case XTYP_ADVSTART:
        if (g_inst[si].afcmd & CBF_FAIL_ADVISES) break;
        r = callback(si, XTYP_ADVSTART, fmt, sconv, cv->topic, item, 0, 0, 0);
        if (!r) break;
        for (k = 0; k < LINK_MAX && g_link[k].used; k++) { }
        if (k == LINK_MAX) break;
        g_link[k].used = 1;
        g_link[k].conv = p;
        g_link[k].item = item;
        g_link[k].fmt = fmt;
        g_link[k].nodata = (type & XTYPF_NODATA) != 0;
        *status = DDE_FACK;
        return 1;
    case XTYP_ADVSTOP:
        for (k = 0; k < LINK_MAX; k++)
            if (g_link[k].used && g_link[k].conv == p
                && hsz_match(item, g_link[k].item)
                && (!fmt || g_link[k].fmt == fmt))
                g_link[k].used = 0;
        callback(si, XTYP_ADVSTOP, fmt, sconv, cv->topic, item, 0, 0, 0);
        *status = DDE_FACK;
        return 1;
    default:
        set_err(cv->inst, DMLERR_INVALIDPARAMETER);
        return 0;
    }
    set_err(cv->inst, DMLERR_NOTPROCESSED);
    return 0;
}

DWORD W16DdeClientTransaction(DWORD pdata, DWORD cb, DWORD hconv,
                              DWORD item, WORD fmt, WORD type,
                              DWORD timeout, DWORD presult)
{
    DWORD *result = (DWORD *)w16_ptr(presult);
    int c = conv_slot(hconv), k;
    DWORD status = 0, ret;

    if (c < 0) return 0;
    if (g_conv[c].dead) {
        set_err(g_conv[c].inst, DMLERR_NO_CONV_ESTABLISHED);
        return 0;
    }
    if (g_conv[c].raw) {
        const uint8_t *src = cb == 0xFFFFFFFFul && data_slot(pdata) >= 0
            ? data_bytes(data_slot(pdata)) : (const uint8_t *)w16_ptr(pdata);
        DWORD n = cb == 0xFFFFFFFFul && data_slot(pdata) >= 0
            ? g_data[data_slot(pdata)].size : cb;

        ret = raw_transaction(c, src, n, item, fmt,
                              (WORD)(type & ~(XTYPF_NODATA | XTYPF_ACKREQ)),
                              timeout, &status);
    } else {
        ret = local_transaction(c, pdata, cb, item, fmt, type, &status);
    }

    if (timeout != TIMEOUT_ASYNC) {
        if (result) *result = status;
        return ret;
    }

    /* Asynchronous: done already, and said so later, from the queue. */
    for (k = 0; k < XACT_MAX && g_xact[k].used; k++) { }
    if (k == XACT_MAX || !g_inst[g_conv[c].inst].hwnd) {
        if (result) *result = status;
        return ret;
    }
    g_xact[k].used = 1;
    g_xact[k].inst = g_conv[c].inst;
    g_xact[k].fmt = fmt;
    g_xact[k].conv = hconv;
    g_xact[k].topic = g_conv[c].topic;
    g_xact[k].item = item;
    g_xact[k].data = (type & ~0x000Eu) == XTYP_REQUEST ? ret : 0;
    g_xact[k].id = g_xact_id++;
    g_xact[k].status = status;
    if (result) *result = g_xact[k].id;
    PostMessage(g_inst[g_conv[c].inst].hwnd, DM_XACT, 0, (LPARAM)k);
    return 1;
}

BOOL W16DdeAbandonTransaction(DWORD id, DWORD hconv, DWORD xact)
{
    int k;

    (void)hconv;
    if (!inst_of(id)) return FALSE;
    for (k = 0; k < XACT_MAX; k++)
        if (g_xact[k].used && g_xact[k].inst == (int)id - 1
            && (!xact || g_xact[k].id == xact))
            g_xact[k].used = 0;
    return TRUE;
}

BOOL W16DdePostAdvise(DWORD id, DWORD topic, DWORD item)
{
    int ii = (int)id - 1, k, n = 0;

    if (!inst_of(id)) return FALSE;
    for (k = 0; k < LINK_MAX; k++) {
        struct dlink *l = &g_link[k];
        int sc = l->conv, cc;
        DWORD r;
        int d, dc;

        if (!l->used || !g_conv[sc].used || g_conv[sc].inst != ii) continue;
        if (!hsz_match(topic, g_conv[sc].topic) || !hsz_match(item, l->item))
            continue;
        cc = g_conv[sc].partner;
        if (cc < 0 || !g_conv[cc].used) continue;
        r = callback(ii, XTYP_ADVREQ, l->fmt, conv_handle(sc),
                     g_conv[sc].topic, l->item, 0, 1, 0);
        d = data_slot(r);
        dc = (!l->nodata && d >= 0) ? data_copy(d, g_conv[cc].inst) : -1;
        if (d >= 0 && !g_data[d].owned) data_free(d);
        callback(g_conv[cc].inst, XTYP_ADVDATA, l->fmt, conv_handle(cc),
                 g_conv[cc].topic, l->item, data_handle(dc), 0, 0);
        data_free(dc);
        n++;
    }
    return TRUE;
}

int W16DdeWep(WORD code)
{
    (void)code;
    return 1;
}

/* ---- the self-check --------------------------------------------------- */

/*
 * What can be asked with no 16-bit callback: string handles and data
 * handles, through an instance with no procedure and no window. The
 * conversations want two callbacks and are apitest's.
 */
void ddeml_selftest(void)
{
    int score = 0, ii = inst_new(0, 0, 0);
    DWORD a, b, c, h;
    int d;

    if (ii < 0) {
        kprintf("dde: selftest WRONG, no instance\n");
        return;
    }
    a = atom_add(1, "MullionDde");
    b = atom_add(1, "mulliondde");
    c = atom_add(1, "Other");
    /* 1. One string, two spellings, one handle and equal. */
    if (a && a == b && W16DdeCmpStringHandles(a, b) == 0) score |= 1;
    /* 2. Different strings compare in order, without regard to case. */
    if (W16DdeCmpStringHandles(a, c) < 0 && W16DdeCmpStringHandles(c, a) > 0)
        score |= 2;
    /* 3. Matching: the wildcard, the same handle, and not another. */
    if (hsz_match(0, a) && hsz_match(a, b) && !hsz_match(c, a)) score |= 4;

    /* 4. A data handle holds what was put in, at its offset. */
    d = data_new(ii, 8, 1, a, 0);
    if (d >= 0) {
        uint8_t *p = data_bytes(d);
        int k;

        for (k = 0; k < 8; k++) p[k] = (uint8_t)(k + 1);
        h = data_handle(d);
        if (data_slot(h) == d && W16DdeGetData(h, 0, 0, 0) == 8
            && W16DdeGetData(h, 0, 0, 3) == 5) score |= 8;
        /* 5. A copy is another handle with the same bytes. */
        {
            int e = data_copy(d, ii);

            if (e >= 0 && e != d && data_bytes(e)[7] == 8) score |= 16;
            data_free(e);
        }
        /* 6. Freed, the handle names nothing. */
        W16DdeFreeDataHandle(h);
        if (data_slot(h) < 0) score |= 32;
    }
    /* 7. A conversation handle is never taken for a data handle. */
    if (conv_slot(TAG_DATA + 1) < 0 && data_slot(TAG_CONV + 1) < 0)
        score |= 64;
    /* 8. Nobody serves a name nobody registered. */
    {
        int from = 0;

        if (try_connect(ii, c, a, 0, &from) < 0) score |= 128;
    }
    atom_delete(1, (ATOM)a);
    atom_delete(1, (ATOM)b);
    atom_delete(1, (ATOM)c);
    inst_end(ii, 0);
    kprintf("dde: selftest %s, %d of 255\n", score == 255 ? "OK" : "WRONG",
            score);
}
