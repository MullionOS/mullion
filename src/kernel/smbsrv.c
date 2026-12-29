/*
 * smbsrv.c - an SMB 2 and 3 server for the folders this machine shares,
 * milestone 45. See include/smbsrv.h.
 *
 * Written from MS-SMB2 and MS-NLMP. One message is answered at a time on
 * each of a few connections, all from the message loop: smbsrv_tick
 * accepts, gathers a message, answers it - compounded requests included -
 * and sends without waiting, so a slow client holds nobody up and the VFS
 * is only ever touched from the cooperative side, which owns it.
 *
 * Offered: SMB 2.0.2, 2.1, 3.0, 3.0.2 and 3.1.1, with 3.1.1's preauth
 * hash, signing REQUIRED - HMAC-SHA256 for 2.x and AES-CMAC for 3.x - and
 * NTLMv2 in SPNEGO, the mechListMIC included, for a logon checked against
 * the shares' passwords. Not yet: encryption, the IPC$ share list,
 * oplocks and leases, change notification, and SMB1 beyond the one
 * negotiate that asks for SMB 2.
 */

#include "types.h"
#include "smbsrv.h"
#include "sock.h"
#include "vfs.h"
#include "crypto.h"
#include "ntlm.h"
#include "kalloc.h"
#include "serial.h"
#include "timer.h"
#include "rtc.h"
#include "fwcfg.h"
#include "profile.h"
#include "win16kernel.h"
#include "win16seg.h"
#include "ldt.h"
#include "net.h"
#include "netpub.h"

#define PORT        445
#define CONNS       8
#define TREES       8
#define OPENS       32
#define HDR         64
#define XFORM       52              /* a transform header */
#define IO_MAX      65536u
#define BUF_MAX     (4 + 52 + 4 * HDR + IO_MAX + 4096)

#define FLAG_RESPONSE   0x01u
#define FLAG_ASYNC      0x02u
#define FLAG_RELATED    0x04u
#define FLAG_SIGNED     0x08u

#define ST_OK                   0x00000000u
#define ST_NO_MORE_FILES        0x80000006u
#define ST_BUFFER_OVERFLOW      0x80000005u
#define ST_NOT_IMPLEMENTED      0xC0000002u
#define ST_INVALID_INFO_CLASS   0xC0000003u
#define ST_INFO_LENGTH_MISMATCH 0xC0000004u
#define ST_INVALID_HANDLE       0xC0000008u
#define ST_INVALID_PARAMETER    0xC000000Du
#define ST_NO_SUCH_FILE         0xC000000Fu
#define ST_INVALID_DEVICE_REQ   0xC0000010u
#define ST_END_OF_FILE          0xC0000011u
#define ST_MORE_PROCESSING      0xC0000016u
#define ST_ACCESS_DENIED        0xC0000022u
#define ST_NAME_INVALID         0xC0000033u
#define ST_NAME_NOT_FOUND       0xC0000034u
#define ST_NAME_COLLISION       0xC0000035u
#define ST_PATH_NOT_FOUND       0xC000003Au
#define ST_LOGON_FAILURE        0xC000006Du
#define ST_DISK_FULL            0xC000007Fu
#define ST_FILE_IS_A_DIRECTORY  0xC00000BAu
#define ST_NOT_SUPPORTED        0xC00000BBu
#define ST_BAD_NETWORK_NAME     0xC00000CCu
#define ST_DIRECTORY_NOT_EMPTY  0xC0000101u
#define ST_NOT_A_DIRECTORY      0xC0000103u
#define ST_FILE_CLOSED          0xC0000128u
#define ST_FS_DRIVER_REQUIRED   0xC000019Cu
#define ST_USER_SESSION_DELETED 0xC0000203u
#define ST_NOT_FOUND            0xC0000225u
#define ST_PIPE_EMPTY           0xC00000D9u
#define ST_NETWORK_NAME_DELETED 0xC00000C9u
#define ST_OBJECT_NAME_NOT_FOUND ST_NAME_NOT_FOUND

#define ATTR_NORMAL     0x80u

struct share {
    int     used;
    char    name[16];
    char    path[96];               /* "C:\SHARED", no trailing backslash */
    char    remark[48];
    uint8_t ro[16], full[16];
    int     has_ro, has_full;
};

struct open {
    int      used;
    uint64_t id;
    int      tree;
    int      dir;
    int      writable;
    int      del_on_close;
    char     path[160];
    struct vfs_file *f;
    int      cursor;                /* the next directory entry, -2 . -1 .. */
    int      ended;
    int      pipe;                  /* IPC$'s srvsvc */
};

struct conn {
    int      used;
    int      sock;
    uint8_t *rx, *tx;
    uint32_t rxlen, txlen, txsent;

    uint16_t dialect;
    uint8_t  cguid[16];
    uint32_t ccaps;
    uint16_t csec;
    uint8_t  preauth[64];           /* the connection's, 3.1.1 */
    uint8_t  spreauth[64];          /* the session's, while it is made */

    /* the session: one a connection */
    uint64_t session;
    int      authed;
    int      access[SMBSRV_SHARES]; /* SMBSRV_RO or SMBSRV_FULL, per share */
    uint8_t  key[16], sign_key[16];
    uint8_t  challenge[8];
    uint32_t nflags;
    uint8_t  mechlist[96];
    uint32_t mechlist_len;
    int      bare;                  /* NTLMSSP with no SPNEGO round it */
    uint32_t idle_since;            /* timer_ms of the last message */

    /* encryption, December 2026: the cipher agreed at negotiate (0 none,
       1 AES-128-CCM, 2 AES-128-GCM), whether the session is sealed, and
       whether the request being answered came sealed - which is what
       says the answer goes sealed too */
    int      cipher, encrypt, sealed;
    struct aes_gcm c2s, s2c;        /* ServerIn and ServerOut */
    uint64_t nonce;
    uint8_t  nonce_salt[4];

    struct { int used, share, access; uint32_t id; } tree[TREES];
    uint32_t next_tree;
    struct open open[OPENS];
    uint64_t next_open;

    uint8_t *pipe;                  /* the answer a pipe holds for READ */
    uint32_t plen, poff;
};

static struct share g_share[SMBSRV_SHARES];
static struct conn  g_conn[CONNS];
static int  g_listen = -1;
static uint8_t g_guid[16];
static char g_name[16] = "MULLION", g_domain[16] = "WORKGROUP";
static char g_comment[48];
static int  g_named;                /* the names read, and the name settled */

/* ---- bytes ---------------------------------------------------------- */

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }
static uint32_t get16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t get32(const uint8_t *p) { return get16(p) | get16(p + 2) << 16; }
static uint64_t get64(const uint8_t *p) { return get32(p) | (uint64_t)get32(p + 4) << 32; }
static void copy(uint8_t *d, const uint8_t *s, uint32_t n) { while (n--) *d++ = *s++; }
static void zero(uint8_t *d, uint32_t n) { while (n--) *d++ = 0; }
static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static char up(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }

static void scpy(char *d, const char *s, int max)
{
    int i = 0;

    while (s[i] && i < max - 1) { d[i] = s[i]; i++; }
    d[i] = 0;
}

static int same_ci(const char *a, const char *b)
{
    while (*a && up(*a) == up(*b)) { a++; b++; }
    return up(*a) == up(*b);
}

/* UTF-16 to 8-bit, refusing what is not Latin-1 or a path separator in
   the wrong place: 0, or -1. */
static int from16(const uint8_t *p, uint32_t bytes, char *out, int max)
{
    uint32_t i;
    int n = 0;

    for (i = 0; i + 1 < bytes; i += 2) {
        uint32_t c = get16(p + i);

        if (c > 0xFF || c < 0x20 || n >= max - 1) return -1;
        out[n++] = c == '/' ? '\\' : (char)c;
    }
    out[n] = 0;
    return 0;
}

static uint32_t to16(const char *s, uint8_t *out, uint32_t max)
{
    uint32_t n = 0;

    while (*s && n + 2 <= max) { put16(out + n, (uint8_t)*s++); n += 2; }
    return n;
}

static uint64_t filetime(int64_t t)
{
    if (!t) t = 315532800;                       /* 1980 */
    return ((uint64_t)t + 11644473600ull) * 10000000ull;
}

static int64_t unix_of(uint64_t ft)
{
    return (int64_t)(ft / 10000000ull) - 11644473600ll;
}

/* ---- shares --------------------------------------------------------- */

/*
 * **ENCRYPTION, WHENEVER THE CLIENT CAN**, decided December 2026: a 3.x
 * client that offers a cipher gets its session sealed, as Windows' own
 * server does for a share marked to encrypt, and a 2.x one is still
 * served signed. [network] ShareEncryption in SYSTEM.INI is Require,
 * which refuses a client that cannot encrypt, or Off; WfW had no such
 * setting, so it is a key rather than a control in its dialog.
 */
enum { ENC_OFF, ENC_PREFER, ENC_REQUIRE };
static int g_enc = ENC_PREFER;

/*
 * A computer name: one to fifteen letters, digits, hyphens and
 * underscores - NetBIOS's fifteen, and characters that are a DNS label
 * too, since mDNS answers NAME.local - not beginning or ending with a
 * hyphen, and not only digits, which would read as an address.
 */
static int name_ok(const char *s)
{
    int i, alpha = 0;

    for (i = 0; s[i]; i++) {
        char ch = up(s[i]);

        if (i >= 15) return 0;
        if (ch >= 'A' && ch <= 'Z') alpha = 1;
        else if (ch == '-' || ch == '_') alpha = 1;
        else if (!(ch >= '0' && ch <= '9')) return 0;
    }
    return i > 0 && alpha && s[0] != '-' && s[i - 1] != '-';
}

/* A workgroup: the same characters, spaces allowed inside, fifteen. */
static int group_ok(const char *s)
{
    int i;

    for (i = 0; s[i]; i++) {
        char ch = up(s[i]);

        if (i >= 15) return 0;
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')
              || ch == '-' || ch == '_' || (ch == ' ' && i))) return 0;
    }
    return i > 0 && s[i - 1] != ' ';
}

/*
 * The computer's name, workgroup and comment, WfW's [network] keys in
 * SYSTEM.INI. **A machine that has never been named gets a name of its
 * own** - MULLION and four hex digits of its network card's address,
 * MULLION-3F2A - written back so that it stays when the card changes,
 * because every Mullion answering as MULLION makes two on one network
 * one name to Windows (the person whose project this is, December 2026).
 * Until a card's address is known it is MULLION and not yet written.
 */
static void names(void)
{
    char v[48];
    int i;

    if (g_named) return;
    profile_get(w16_system_ini(), "network", "ShareEncryption", "Prefer", v,
                sizeof v);
    g_enc = up(v[0]) == 'R' ? ENC_REQUIRE : up(v[0]) == 'O' && up(v[1]) == 'F'
          ? ENC_OFF : ENC_PREFER;
    profile_get(w16_system_ini(), "network", "Workgroup", "WORKGROUP", v, sizeof v);
    for (i = 0; v[i]; i++) v[i] = up(v[i]);
    if (group_ok(v)) scpy(g_domain, v, sizeof g_domain);
    profile_get(w16_system_ini(), "network", "Comment", "", v, sizeof v);
    scpy(g_comment, v, sizeof g_comment);
    profile_get(w16_system_ini(), "network", "ComputerName", "", v, sizeof v);
    for (i = 0; v[i]; i++) v[i] = up(v[i]);
    if (name_ok(v)) {
        scpy(g_name, v, sizeof g_name);
        g_named = 1;
        return;
    }
    {
        static const char hex[] = "0123456789ABCDEF";
        const struct net_dev *d = net_device();
        char n[16] = "MULLION-";

        if (!d || !(d->mac[0] | d->mac[1] | d->mac[2] | d->mac[3]
                    | d->mac[4] | d->mac[5])) {
            scpy(g_name, "MULLION", sizeof g_name);
            return;                         /* asked again later */
        }
        n[8] = hex[d->mac[4] >> 4]; n[9] = hex[d->mac[4] & 15];
        n[10] = hex[d->mac[5] >> 4]; n[11] = hex[d->mac[5] & 15];
        n[12] = 0;
        scpy(g_name, n, sizeof g_name);
        g_named = 1;
        profile_write(w16_system_ini(), "network", "ComputerName", n);
        kprintf("smbsrv: this computer named %s\n", n);
    }
}

const char *smbsrv_comment(void)
{
    names();
    return g_comment;
}

/* ---- NETCFG, the Network applet's module (spec/netcfg.spec) --------- */

static uint32_t room16(DWORD fp)
{
    uint16_t sel = (uint16_t)(fp >> 16), off = (uint16_t)fp;
    uint32_t lim = ldt_limit(sel);

    return off > lim ? 0 : lim - off + 1;
}

/* 0 the computer name, 1 the workgroup, 2 the comment, 3 the default
   logon name: copied to BUF, the length answered. */
WORD W16NetCfgGet(DWORD buf, WORD which, WORD max)
{
    char *d = (char *)w16_ptr(buf), u[32];
    const char *s = "";
    uint32_t lim = room16(buf);
    int i;

    names();
    switch (which) {
    case 0: s = g_name; break;
    case 1: s = g_domain; break;
    case 2: s = g_comment; break;
    case 3:
        profile_get(w16_system_ini(), "network", "UserName", "", u, sizeof u);
        s = u;
        break;
    }
    for (i = 0; s[i]; i++) ;
    if (d && max) {
        int k;

        if (lim < max) max = (WORD)lim;
        for (k = 0; k < max - 1 && s[k]; k++) d[k] = s[k];
        d[k] = 0;
    }
    return (WORD)i;
}

/* The applet's OK: 0 saved, 1 a name that cannot be one, 2 a workgroup
   that cannot be one. A new name withdraws the old one from the network
   and announces this one, which netpub.c does on its next tick. */
WORD W16NetCfgSet(DWORD name, DWORD group, DWORD comment, DWORD user)
{
    const char *n = (const char *)w16_ptr(name), *g = (const char *)w16_ptr(group);
    const char *c = (const char *)w16_ptr(comment), *u = (const char *)w16_ptr(user);
    char nu[16], gu[16];
    int i, renamed;

    if (!n || !name_ok(n)) return 1;
    if (!g || !group_ok(g)) return 2;
    for (i = 0; n[i]; i++) nu[i] = up(n[i]);
    nu[i] = 0;
    for (i = 0; g[i]; i++) gu[i] = up(g[i]);
    gu[i] = 0;
    names();
    renamed = !same_ci(nu, g_name) || !same_ci(gu, g_domain);
    profile_write(w16_system_ini(), "network", "ComputerName", nu);
    profile_write(w16_system_ini(), "network", "Workgroup", gu);
    profile_write(w16_system_ini(), "network", "Comment", c && c[0] ? c : NULL);
    profile_write(w16_system_ini(), "network", "UserName", u && u[0] ? u : NULL);
    if (renamed) netpub_withdraw();
    g_named = 0;
    names();
    kprintf("smbsrv: this computer is %s in workgroup %s\n", g_name, g_domain);
    return 0;
}

int smbsrv_share_add(const char *name, const char *path, const char *remark,
                     const uint8_t *ro_hash, const uint8_t *full_hash)
{
    int i, free = -1, k;

    names();
    if (!name[0] || slen(name) > 12) return -1;
    for (i = 0; i < SMBSRV_SHARES; i++) {
        if (g_share[i].used && same_ci(g_share[i].name, name)) return -1;
        if (!g_share[i].used && free < 0) free = i;
    }
    if (free < 0) return -1;
    zero((uint8_t *)&g_share[free], sizeof g_share[free]);
    g_share[free].used = 1;
    scpy(g_share[free].name, name, sizeof g_share[free].name);
    scpy(g_share[free].path, path, sizeof g_share[free].path);
    k = slen(g_share[free].path);
    while (k > 3 && g_share[free].path[k - 1] == '\\') g_share[free].path[--k] = 0;
    scpy(g_share[free].remark, remark ? remark : "", sizeof g_share[free].remark);
    if (ro_hash) { copy(g_share[free].ro, ro_hash, 16); g_share[free].has_ro = 1; }
    if (full_hash) { copy(g_share[free].full, full_hash, 16); g_share[free].has_full = 1; }
    kprintf("smbsrv: sharing %s as \\\\%s\\%s%s%s\n", g_share[free].path, g_name,
            g_share[free].name, g_share[free].has_full ? ", full access" : "",
            g_share[free].has_ro ? ", read-only access" : "");
    return 0;
}

int smbsrv_share_remove(const char *name)
{
    int i;

    for (i = 0; i < SMBSRV_SHARES; i++)
        if (g_share[i].used && same_ci(g_share[i].name, name)) {
            int k, t, o;

            /* whoever is connected to it is disconnected: its files
               closed and its tree gone, so the next request is refused */
            for (k = 0; k < CONNS; k++) {
                struct conn *c = &g_conn[k];

                if (!c->used) continue;
                for (t = 0; t < TREES; t++) {
                    if (!c->tree[t].used || c->tree[t].share != i) continue;
                    for (o = 0; o < OPENS; o++)
                        if (c->open[o].used && c->open[o].tree == t) {
                            if (c->open[o].f) vfs_close(c->open[o].f);
                            c->open[o].used = 0;
                        }
                    c->tree[t].used = 0;
                }
                c->access[i] = 0;
            }
            g_share[i].used = 0;
            kprintf("smbsrv: %s no longer shared\n", name);
            return 0;
        }
    return -1;
}

int smbsrv_share_get(int n, char *name, int nmax, char *path, int pmax)
{
    int i;

    for (i = 0; i < SMBSRV_SHARES; i++) {
        if (!g_share[i].used) continue;
        if (n-- == 0) {
            if (name) scpy(name, g_share[i].name, nmax);
            if (path) scpy(path, g_share[i].path, pmax);
            return 0;
        }
    }
    return -1;
}

const char *smbsrv_shared_as(const char *path)
{
    int i;

    for (i = 0; i < SMBSRV_SHARES; i++)
        if (g_share[i].used && same_ci(g_share[i].path, path)) return g_share[i].name;
    return 0;
}

const char *smbsrv_computer_name(void)
{
    names();
    return g_name;
}

const char *smbsrv_workgroup(void)
{
    names();
    return g_domain;
}

int smbsrv_share_count(void)
{
    int i, n = 0;

    for (i = 0; i < SMBSRV_SHARES; i++) n += g_share[i].used;
    return n;
}

/* ---- connections ---------------------------------------------------- */

static void conn_close(struct conn *c)
{
    int i;

    for (i = 0; i < OPENS; i++)
        if (c->open[i].used && c->open[i].f) vfs_close(c->open[i].f);
    sock_destroy(c->sock);
    if (c->rx) kfree(c->rx);
    if (c->tx) kfree(c->tx);
    if (c->pipe) kfree(c->pipe);
    zero((uint8_t *)c, sizeof *c);
    kprintf("smbsrv: a connection closed\n");
}

static void preauth_add(uint8_t h[64], const uint8_t *msg, uint32_t len)
{
    struct sha512 s;

    sha512_init(&s);
    sha512_update(&s, h, 64);
    sha512_update(&s, msg, len);
    sha512_final(&s, h);
}

static void sign_msg(struct conn *c, uint8_t *msg, uint32_t len, uint8_t out[16])
{
    uint8_t save[16], h[SHA256_LEN], mac[16];

    /* OUT may be the signature field itself, so the result is put there
       only once the field is back as it was */
    copy(save, msg + 48, 16);
    zero(msg + 48, 16);
    if (c->dialect < 0x0300) {
        hmac_sha256(c->key, 16, msg, len, h);
        copy(mac, h, 16);
    } else {
        aes_cmac(c->sign_key, msg, len, mac);
    }
    copy(msg + 48, save, 16);
    copy(out, mac, 16);
}

/* ---- SPNEGO and NTLM ------------------------------------------------ */

static const uint8_t OID_NTLM[] = { 0x06, 0x0A, 0x2B, 0x06, 0x01, 0x04, 0x01,
                                    0x82, 0x37, 0x02, 0x02, 0x0A };

static uint32_t der_len(uint8_t *p, uint32_t n)
{
    if (n < 0x80) { p[0] = (uint8_t)n; return 1; }
    if (n < 0x100) { p[0] = 0x81; p[1] = (uint8_t)n; return 2; }
    p[0] = 0x82; p[1] = (uint8_t)(n >> 8); p[2] = (uint8_t)n; return 3;
}

/* TAG, then the length of BODY, then BODY: written at OUT, its size. */
static uint32_t der_wrap(uint8_t *out, uint8_t tag, const uint8_t *body,
                         uint32_t n)
{
    uint32_t k;

    out[0] = tag;
    k = 1 + der_len(out + 1, n);
    copy(out + k, body, n);
    return k + n;
}

/* A DER element's header at P (within END): the body and its length. */
static const uint8_t *der_in(const uint8_t *p, const uint8_t *end,
                             uint8_t *tag, uint32_t *len)
{
    uint32_t n;

    if (p + 2 > end) return 0;
    *tag = p[0];
    n = p[1];
    p += 2;
    if (n & 0x80) {
        uint32_t k = n & 0x7F, i;

        if (k > 3 || p + k > end) return 0;
        for (n = 0, i = 0; i < k; i++) n = n << 8 | *p++;
    }
    if (p + n > end) return 0;
    *len = n;
    return p;
}

/* The MechTypeList out of a NegTokenInit, kept for the mechListMIC. */
static void keep_mechlist(struct conn *c, const uint8_t *b, uint32_t n)
{
    const uint8_t *e = b + n, *p;
    uint8_t t;
    uint32_t l;

    c->mechlist_len = 0;
    if (!(p = der_in(b, e, &t, &l)) || t != 0x60) return;
    if (!(p = der_in(p, e, &t, &l)) || t != 0x06) return;      /* SPNEGO */
    p += l;
    if (!(p = der_in(p, e, &t, &l)) || t != 0xA0) return;      /* NegTokenInit */
    if (!(p = der_in(p, e, &t, &l)) || t != 0x30) return;
    if (!(p = der_in(p, e, &t, &l)) || t != 0xA0) return;      /* mechTypes */
    {
        const uint8_t *q = p;
        uint32_t ll;

        if (!(p = der_in(q, e, &t, &ll)) || t != 0x30) return;
        ll += (uint32_t)(p - q);
        if (ll > sizeof c->mechlist) return;
        copy(c->mechlist, q, ll);
        c->mechlist_len = ll;
    }
}

/* The NTLMSSP message inside whatever wraps it, by its signature. */
static const uint8_t *find_ntlm(const uint8_t *b, uint32_t n, uint32_t *len)
{
    uint32_t i;

    for (i = 0; i + 12 <= n; i++)
        if (b[i] == 'N' && b[i + 1] == 'T' && b[i + 2] == 'L' && b[i + 3] == 'M'
            && b[i + 4] == 'S' && b[i + 5] == 'S' && b[i + 6] == 'P' && !b[i + 7]) {
            *len = n - i;
            return b + i;
        }
    return 0;
}

#define NF_UNICODE   0x00000001u
#define NF_TARGET    0x00000004u
#define NF_SIGN      0x00000010u
#define NF_SEAL      0x00000020u
#define NF_NTLM      0x00000200u
#define NF_ALWAYS    0x00008000u
#define NF_DOMAIN    0x00010000u
#define NF_ESS       0x00080000u
#define NF_TINFO     0x00800000u
#define NF_VERSION   0x02000000u
#define NF_128       0x20000000u
#define NF_KEYX      0x40000000u
#define NF_56        0x80000000u

static uint32_t av(uint8_t *p, uint32_t id, const char *s)
{
    uint32_t n = to16(s, p + 4, 64);

    put16(p, id);
    put16(p + 2, n);
    return 4 + n;
}

/* The CHALLENGE message, at OUT: its length. */
static uint32_t ntlm_challenge(struct conn *c, uint32_t cflags, uint8_t *out)
{
    uint8_t *ti;
    uint32_t tn, tin = 0, n;
    uint32_t fl = NF_UNICODE | NF_TARGET | NF_NTLM | NF_ALWAYS | NF_DOMAIN
                  | NF_ESS | NF_TINFO | NF_VERSION | NF_128 | NF_56;

    fl |= cflags & (NF_SIGN | NF_SEAL | NF_KEYX);
    c->nflags = fl;
    crypto_random(c->challenge, 8);
    zero(out, 56);
    copy(out, (const uint8_t *)"NTLMSSP", 8);
    put32(out + 8, 2);
    tn = to16(g_domain, out + 56, 64);
    put16(out + 12, tn); put16(out + 14, tn); put32(out + 16, 56);
    put32(out + 20, fl);
    copy(out + 24, c->challenge, 8);
    ti = out + 56 + tn;
    tin += av(ti + tin, 2, g_domain);
    tin += av(ti + tin, 1, g_name);
    tin += av(ti + tin, 4, g_domain);
    tin += av(ti + tin, 3, g_name);
    put16(ti + tin, 7); put16(ti + tin + 2, 8);
    put64(ti + tin + 4, filetime(rtc_unix_time()));
    tin += 12;
    put16(ti + tin, 0); put16(ti + tin + 2, 0);
    tin += 4;
    put16(out + 40, tin); put16(out + 42, tin); put32(out + 44, 56 + tn);
    out[48] = 6; out[49] = 1; put16(out + 50, 7601); out[55] = 15;
    n = 56 + tn + tin;
    return n;
}

static uint8_t g_scratch[2048];

/* The AUTHENTICATE message checked against every share's passwords: 0
   with the session key made and the access per share set, or -1. */
static int ntlm_check(struct conn *c, const uint8_t *m, uint32_t n)
{
    uint32_t ntl, nto, dl, dof, ul, uof, kl, kof, i, k;
    uint8_t ident[256], rk[16], proof[16], base[16];
    uint32_t idn = 0;
    int any = 0, s;

    if (n < 64 || get32(m + 8) != 3) return -1;
    ntl = get16(m + 20); nto = get32(m + 24);
    dl = get16(m + 28); dof = get32(m + 32);
    ul = get16(m + 36); uof = get32(m + 40);
    kl = get16(m + 52); kof = get32(m + 56);
    if (nto + ntl > n || dof + dl > n || uof + ul > n || kof + kl > n) return -1;
    if (ntl < 48 || ntl - 16 + 8 > sizeof g_scratch) return -1;    /* NTLMv2 */
    if (ul + dl > sizeof ident) return -1;

    /* UPPER(user) + domain, in UTF-16 as sent. */
    for (i = 0; i + 1 < ul; i += 2) {
        uint32_t ch = get16(m + uof + i);

        if (ch >= 'a' && ch <= 'z') ch -= 32;
        put16(ident + idn, ch);
        idn += 2;
    }
    copy(ident + idn, m + dof, dl);
    idn += dl;
    copy(g_scratch, c->challenge, 8);
    copy(g_scratch + 8, m + nto + 16, ntl - 16);

    for (s = 0; s < SMBSRV_SHARES; s++) {
        const uint8_t *hs[2];
        int lv[2], h;

        c->access[s] = 0;
        if (!g_share[s].used) continue;
        hs[0] = g_share[s].has_full ? g_share[s].full : 0; lv[0] = SMBSRV_FULL;
        hs[1] = g_share[s].has_ro ? g_share[s].ro : 0;     lv[1] = SMBSRV_RO;
        for (h = 0; h < 2; h++) {
            if (!hs[h]) continue;
            hmac_md5(hs[h], 16, ident, idn, rk);
            hmac_md5(rk, 16, g_scratch, 8 + ntl - 16, proof);
            for (k = 0; k < 16 && proof[k] == m[nto + k]; k++) ;
            if (k != 16) continue;
            c->access[s] = lv[h];
            if (!any) {
                hmac_md5(rk, 16, proof, 16, base);
                if ((c->nflags & NF_KEYX) && kl == 16)
                    rc4(base, 16, m + kof, c->key, 16);
                else
                    copy(c->key, base, 16);
            }
            any = 1;
            break;
        }
    }
    zero(rk, 16);
    return any ? 0 : -1;
}

/* The mechListMIC the server owes: MS-NLMP's signature over the client's
   MechTypeList, with the server-to-client keys and sequence number 0. */
static void mech_mic(struct conn *c, uint8_t out[16])
{
    static const char sm[] = "session key to server-to-client signing key magic constant";
    static const char em[] = "session key to server-to-client sealing key magic constant";
    uint8_t buf[80], sk[16], ek[16], mac[16];
    uint32_t n = 16, i;

    copy(buf, c->key, 16);
    copy(buf + 16, (const uint8_t *)sm, sizeof sm);
    md5_hash(buf, 16 + sizeof sm, sk);
    copy(buf + 16, (const uint8_t *)em, sizeof em);
    md5_hash(buf, 16 + sizeof em, ek);
    zero(g_scratch, 4);
    copy(g_scratch + 4, c->mechlist, c->mechlist_len);
    hmac_md5(sk, 16, g_scratch, 4 + c->mechlist_len, mac);
    put32(out, 1);
    if (c->nflags & NF_KEYX) rc4(ek, 16, mac, out + 4, 8);
    else copy(out + 4, mac, 8);
    put32(out + 12, 0);
    (void)n; (void)i;
}

/* ---- IPC$'s srvsvc: DCE/RPC, NetrShareEnum ------------------------ */

#define PIPE_MAX  8192

static const uint8_t g_srvsvc[16] = {
    0xc8, 0x4f, 0x32, 0x4b, 0x70, 0x16, 0xd3, 0x01,
    0x12, 0x78, 0x5a, 0x47, 0xbf, 0x6e, 0xe1, 0x88,
};
static const uint8_t g_ndr[16] = {
    0x04, 0x5d, 0x88, 0x8a, 0xeb, 0x1c, 0xc9, 0x11,
    0x9f, 0xe8, 0x08, 0x00, 0x2b, 0x10, 0x48, 0x60,
};

static int same16(const uint8_t *a, const uint8_t *b)
{
    int i;

    for (i = 0; i < 16; i++) if (a[i] != b[i]) return 0;
    return 1;
}

static void rpc_header(uint8_t *p, int type, uint32_t len, uint32_t call)
{
    p[0] = 5; p[1] = 0; p[2] = (uint8_t)type; p[3] = 0x03;
    p[4] = 0x10; p[5] = 0; p[6] = 0; p[7] = 0;
    put16(p + 8, len);
    put16(p + 10, 0);
    put32(p + 12, call);
}

/* A conformant varying string, NUL included, padded to four. */
static uint32_t ndr_str(uint8_t *p, const char *s)
{
    uint32_t n = (uint32_t)slen(s) + 1, k;

    put32(p, n); put32(p + 4, 0); put32(p + 8, n);
    for (k = 0; k < n; k++) put16(p + 12 + 2 * k, (uint8_t)s[k]);
    k = 12 + 2 * n;
    while (k & 3) p[k++] = 0;
    return k;
}

/* The answer to one PDU, at OUT: its length, or 0 to send nothing. */
static uint32_t rpc_answer(const uint8_t *in, uint32_t n, uint8_t *out)
{
    uint32_t call, at;

    if (n < 16 || in[0] != 5 || get16(in + 8) > n) return 0;
    call = get32(in + 12);
    if (in[2] == 11 || in[2] == 14) {                   /* BIND, ALTER_CONTEXT */
        uint32_t nc = in[24], i, p = 28;
        static const char addr[] = "\\PIPE\\srvsvc";

        put16(out + 16, 4280); put16(out + 18, 4280);
        put32(out + 20, in[2] == 11 ? 0x12345 : get32(in + 20));
        at = 24;
        if (in[2] == 11) {
            put16(out + at, sizeof addr);
            copy(out + at + 2, (const uint8_t *)addr, sizeof addr);
            at += 2 + sizeof addr;
        } else {
            put16(out + at, 0);
            at += 2;
        }
        while (at & 3) out[at++] = 0;
        out[at] = (uint8_t)nc; out[at + 1] = 0; put16(out + at + 2, 0);
        at += 4;
        for (i = 0; i < nc && p + 24 <= n; i++) {
            uint32_t nt = in[p + 2], t, ok = 0;

            for (t = 0; t < nt && p + 24 + 20 * (t + 1) <= n; t++)
                if (same16(in + p + 4, g_srvsvc)
                    && same16(in + p + 24 + 20 * t, g_ndr)) ok = 1;
            if (ok) {
                put16(out + at, 0); put16(out + at + 2, 0);
                copy(out + at + 4, g_ndr, 16); put32(out + at + 20, 2);
            } else {
                put16(out + at, 2); put16(out + at + 2, 2);
                zero(out + at + 4, 20);
            }
            at += 24;
            p += 24 + 20 * nt;
        }
        rpc_header(out, in[2] == 11 ? 12 : 15, at, call);
        return at;
    }
    if (in[2] == 0 && n >= 24 && get16(in + 22) == 15) {   /* NetrShareEnum */
        const uint8_t *st = in + 24;
        uint32_t sn = n - 24, q = 0, resume = 0, nsh = 0, s, base, e;

        /* the request, far enough to find the resume handle */
        if (q + 4 <= sn && get32(st)) {
            uint32_t cnt = sn >= 16 ? get32(st + 12) : 0;

            q = 16 + 2 * cnt;
            q = (q + 3) & ~3u;
        } else {
            q = 4;
        }
        q += 8;                                         /* level, union */
        if (q + 4 <= sn && get32(st + q)) q += 12; else q += 4;
        q += 4;                                         /* preferred length */
        if (q + 4 <= sn) resume = get32(st + q) != 0;

        at = 24;
        put32(out + at, 1); put32(out + at + 4, 1); put32(out + at + 8, 0x20000);
        at += 12;
        for (s = 0; s < SMBSRV_SHARES; s++) nsh += g_share[s].used;
        nsh += 1;                                       /* IPC$ */
        put32(out + at, nsh); put32(out + at + 4, 0x20004); put32(out + at + 8, nsh);
        at += 12;
        base = at;
        at += 12 * nsh;
        for (s = 0, e = 0; s <= SMBSRV_SHARES; s++) {
            const char *nm, *rm;
            uint32_t ty;

            if (s < SMBSRV_SHARES) {
                if (!g_share[s].used) continue;
                nm = g_share[s].name; rm = g_share[s].remark; ty = 0;
            } else {
                nm = "IPC$"; rm = "Remote IPC"; ty = 0x80000003u;
            }
            if (at + 300 > PIPE_MAX) break;
            put32(out + base + 12 * e, 0x20008 + 8 * e);
            put32(out + base + 12 * e + 4, ty);
            put32(out + base + 12 * e + 8, 0x2000C + 8 * e);
            at += ndr_str(out + at, nm);
            at += ndr_str(out + at, rm);
            e++;
        }
        put32(out + at, nsh); at += 4;                   /* TotalEntries */
        if (resume) { put32(out + at, 0x20100); put32(out + at + 4, 0); at += 8; }
        else { put32(out + at, 0); at += 4; }
        put32(out + at, 0); at += 4;                     /* WERROR */
        rpc_header(out, 2, at, call);
        put32(out + 16, at - 24);
        put16(out + 20, get16(in + 20));
        out[22] = 0; out[23] = 0;
        return at;
    }
    /* anything else: a fault, nca_op_rng_error */
    rpc_header(out, 3, 32, call);
    put32(out + 16, 0); put16(out + 20, n >= 22 ? get16(in + 20) : 0);
    out[22] = 0; out[23] = 0;
    put32(out + 24, 0x1C010002u); put32(out + 28, 0);
    return 32;
}

/* ---- the operations ------------------------------------------------- */

struct req {
    struct conn *c;
    const uint8_t *h;               /* the request's header */
    uint32_t len;                   /* the request, header included */
    uint8_t *r;                     /* the response's header */
    uint32_t rlen;                  /* its body so far, header included */
    uint32_t status;
    uint64_t related_fid;           /* a compound's file, from CREATE */
};

static int tree_of(struct conn *c, uint32_t id)
{
    int i;

    for (i = 0; i < TREES; i++) if (c->tree[i].used && c->tree[i].id == id) return i;
    return -1;
}

static struct open *open_of(struct req *q, const uint8_t *fid)
{
    uint64_t v = get64(fid + 8);
    int i;

    if (v == 0xFFFFFFFFFFFFFFFFull) v = q->related_fid;
    for (i = 0; i < OPENS; i++)
        if (q->c->open[i].used && q->c->open[i].id == v) return &q->c->open[i];
    return 0;
}

static uint32_t fail(struct req *q, uint32_t st)
{
    uint8_t *b = q->r + HDR;

    q->status = st;
    zero(b, 9);
    put16(b, 9);
    q->rlen = HDR + 9;
    return st;
}

/* "C:\SHARE" plus the client's relative path. */
static int full_path(struct req *q, int tree, const char *rel, char *out, int max)
{
    struct share *s = &g_share[q->c->tree[tree].share];
    int n;

    scpy(out, s->path, max);
    n = slen(out);
    while (*rel == '\\') rel++;
    if (*rel) {
        if (n + 1 + slen(rel) >= max) return -1;
        if (out[n - 1] != '\\') out[n++] = '\\';
        scpy(out + n, rel, max - n);
    }
    /* ".." may not climb out of the share */
    {
        const char *p = rel;

        while (*p) {
            if (p[0] == '.' && p[1] == '.' && (!p[2] || p[2] == '\\'))
                return -1;
            while (*p && *p != '\\') p++;
            while (*p == '\\') p++;
        }
    }
    return 0;
}

static void info_times(uint8_t *p, const struct vfs_dirent *de)
{
    uint64_t t = filetime(de->mtime);

    put64(p, t); put64(p + 8, t); put64(p + 16, t); put64(p + 24, t);
}

static uint32_t attrs(const struct vfs_dirent *de)
{
    uint32_t a = de->attr & 0x37;

    return a ? a : ATTR_NORMAL;
}

/* What the directory says - and the size the open handle says, because
   a file being written learns its length in the directory only when it
   is closed. */
static int stat_open(struct open *o, struct vfs_dirent *de)
{
    if (vfs_stat(o->path, de) == 0) {
        if (o->f) {
            int64_t at = vfs_seek64(o->f, 0, VFS_SEEK_CUR);
            int64_t end = vfs_seek64(o->f, 0, VFS_SEEK_END);

            if (end >= 0) de->size = (uint64_t)end;
            if (at >= 0) vfs_seek64(o->f, at, VFS_SEEK_SET);
        }
        return 0;
    }
    zero((uint8_t *)de, sizeof *de);
    if (o->dir) { de->attr = VFS_ATTR_DIRECTORY; return 0; }
    return -1;
}

static void do_negotiate(struct req *q)
{
    struct conn *c = q->c;
    const uint8_t *b = q->h + HDR;
    uint32_t nd = get16(b + 2), i, best = 0, off, ctxoff, nctx;
    uint8_t *r = q->r + HDR;
    int ccm = 0, gcm = 0;

    if (q->len < HDR + 36 + 2 * nd) { fail(q, ST_INVALID_PARAMETER); return; }
    c->csec = (uint16_t)get16(b + 4);
    c->ccaps = get32(b + 8);
    copy(c->cguid, b + 12, 16);
    for (i = 0; i < nd; i++) {
        uint32_t d = get16(b + 36 + 2 * i);

        if ((d == 0x0202 || d == 0x0210 || d == 0x0300 || d == 0x0302
             || d == 0x0311) && d > best) best = d;
    }
    if (!best) { fail(q, ST_NOT_SUPPORTED); return; }
    c->dialect = (uint16_t)best;

    zero(r, 64);
    put16(r, 65);
    put16(r + 2, 0x03);                         /* signing required */
    put16(r + 4, best);
    copy(r + 8, g_guid, 16);
    put32(r + 24, 0);
    names();
    c->cipher = 0;
    /* 3.0 and 3.0.2 say they can encrypt with the capability, and the
       cipher is CCM; 3.1.1 agrees one in a context below */
    if (g_enc != ENC_OFF && (best == 0x0300 || best == 0x0302)
        && (c->ccaps & 0x40)) {
        put32(r + 24, 0x40);
        c->cipher = 1;
    }
    put32(r + 28, IO_MAX);
    put32(r + 32, IO_MAX);
    put32(r + 36, IO_MAX);
    put64(r + 40, filetime(rtc_unix_time()));
    put16(r + 56, HDR + 64);
    put16(r + 58, 0);
    q->rlen = HDR + 64;
    /*
     * **THE LOGON METHODS ARE OFFERED HERE, AS SPNEGO.** With this buffer
     * empty a Windows client sends NTLMSSP bare at the session setup and
     * resets the connection when the challenge comes back wrapped - Samba's
     * client wraps either way, so only Windows showed it (December 2026,
     * the EliteBook's first share).
     */
    {
        static const uint8_t SPNEGO[] = { 0x06, 0x06, 0x2B, 0x06, 0x01, 0x05,
                                          0x05, 0x02 };
        uint8_t a[32], b2[48], c2[56], d[64];
        uint32_t k;

        k = der_wrap(a, 0x30, OID_NTLM, sizeof OID_NTLM);   /* mechTypes */
        k = der_wrap(b2, 0xA0, a, k);
        k = der_wrap(c2, 0x30, b2, k);                       /* NegTokenInit */
        k = der_wrap(d, 0xA0, c2, k);
        copy(a, SPNEGO, sizeof SPNEGO);
        copy(a + sizeof SPNEGO, d, k);
        k = der_wrap(q->r + HDR + 64, 0x60, a, sizeof SPNEGO + k);
        put16(r + 58, k);
        q->rlen = HDR + 64 + k;
    }

    if (best == 0x0311) {
        /* the client's contexts: its hash, and whether it can encrypt */
        ctxoff = get32(b + 28);
        nctx = get16(b + 32);
        for (i = 0, off = ctxoff; i < nctx && off + 8 <= q->len; i++) {
            uint32_t ty = get16(q->h + off), dl = get16(q->h + off + 2), k;

            if (off + 8 + dl > q->len) break;
            if (ty == 2)
                for (k = 0; k < get16(q->h + off + 8) && 10 + 2 * k + 2 <= dl + 8; k++) {
                    uint32_t ci = get16(q->h + off + 10 + 2 * k);
                    if (ci == 1) ccm = 1;
                    if (ci == 2) gcm = 1;
                }
            off = (off + 8 + dl + 7) & ~7u;
        }
        if (g_enc != ENC_OFF) c->cipher = gcm ? 2 : ccm ? 1 : 0;

        /* ours: SHA-512 and a salt */
        q->rlen = (q->rlen + 7) & ~7u;
        put32(r + 60, q->rlen);
        put16(r + 6, 1);
        {
            uint8_t *x = q->r + q->rlen;

            put16(x, 1);
            put16(x + 2, 38);
            put32(x + 4, 0);
            put16(x + 8, 1);
            put16(x + 10, 32);
            put16(x + 12, 1);
            crypto_random(x + 14, 32);
            q->rlen += 8 + 38;
        }
        if (c->cipher) {                        /* the cipher chosen */
            uint8_t *x;

            q->rlen = (q->rlen + 7) & ~7u;
            x = q->r + q->rlen;
            put16(x, 2);
            put16(x + 2, 4);
            put32(x + 4, 0);
            put16(x + 8, 1);
            put16(x + 10, (uint32_t)c->cipher);
            q->rlen += 8 + 4;
            put16(r + 6, 2);
        }
    }
}

static void do_session_setup(struct req *q)
{
    struct conn *c = q->c;
    const uint8_t *b = q->h + HDR, *tok, *nt;
    uint32_t off = get16(b + 12), n = get16(b + 14), ntn;
    uint8_t *r = q->r + HDR, *out = q->r + HDR + 8;
    static uint8_t msg[512], inner[700];
    uint32_t mn, in, on;

    if (off + n > q->len || n < 8) { fail(q, ST_INVALID_PARAMETER); return; }
    tok = q->h + off;
    if (!(nt = find_ntlm(tok, n, &ntn))) { fail(q, ST_LOGON_FAILURE); return; }

    if (get32(nt + 8) == 1) {                   /* NEGOTIATE */
        if (tok[0] == 0x60) keep_mechlist(c, tok, n);
        if (!c->session) {
            crypto_random(&c->session, 8);
            c->session |= 1;
        }
        mn = ntlm_challenge(c, get32(nt + 12), msg);
        c->bare = tok == nt;
        if (c->bare) {
            copy(out, msg, mn);
            on = mn;
            q->status = ST_MORE_PROCESSING;
            goto reply;
        }
        /* NegTokenResp: accept-incomplete, NTLMSSP, the challenge */
        in = 0;
        inner[in++] = 0xA0; inner[in++] = 3;
        inner[in++] = 0x0A; inner[in++] = 1; inner[in++] = 1;
        in += der_wrap(inner + in, 0xA1, OID_NTLM, sizeof OID_NTLM);
        {
            static uint8_t os[600];
            uint32_t k = der_wrap(os, 0x04, msg, mn);

            in += der_wrap(inner + in, 0xA2, os, k);
        }
        {
            static uint8_t sq[720];
            uint32_t k = der_wrap(sq, 0x30, inner, in);

            on = der_wrap(out, 0xA1, sq, k);
        }
        q->status = ST_MORE_PROCESSING;
    } else if (get32(nt + 8) == 3) {            /* AUTHENTICATE */
        int mic = 0;
        uint32_t i;

        if (ntlm_check(c, nt, ntn) != 0) {
            kprintf("smbsrv: a logon whose password is no share's\n");
            fail(q, ST_LOGON_FAILURE);
            return;
        }
        /* did the client's NegTokenResp carry a mechListMIC? */
        {
            const uint8_t *e = tok + n, *p;
            uint8_t t;
            uint32_t l;

            if ((p = der_in(tok, e, &t, &l)) && t == 0xA1
                && (p = der_in(p, e, &t, &l)) && t == 0x30) {
                const uint8_t *se = p + l;

                while (p < se) {
                    const uint8_t *b2 = der_in(p, se, &t, &l);

                    if (!b2) break;
                    if (t == 0xA3) mic = 1;
                    p = b2 + l;
                }
            }
        }
        (void)i;
        mic = mic && c->mechlist_len;
        on = 0;
        in = 0;
        if (c->bare) goto authed;
        inner[in++] = 0xA0; inner[in++] = 3;
        inner[in++] = 0x0A; inner[in++] = 1; inner[in++] = 0;
        if (mic) {
            uint8_t m[16], os[24];
            uint32_t k;

            mech_mic(c, m);
            k = der_wrap(os, 0x04, m, 16);
            in += der_wrap(inner + in, 0xA3, os, k);
        }
        {
            static uint8_t sq[64];
            uint32_t k = der_wrap(sq, 0x30, inner, in);

            on = der_wrap(out, 0xA1, sq, k);
        }
authed:
        c->authed = 1;
        if (c->dialect == 0x0311)
            smb_kdf(c->key, "SMBSigningKey", 14, c->spreauth, 64, c->sign_key);
        else if (c->dialect >= 0x0300)
            smb_kdf(c->key, "SMB2AESCMAC", 12, "SmbSign", 8, c->sign_key);
        c->encrypt = 0;
        if (c->cipher) {
            uint8_t k[16];

            if (c->dialect == 0x0311) {
                smb_kdf(c->key, "SMBC2SCipherKey", 16, c->spreauth, 64, k);
                aes_gcm_init(&c->c2s, k, 16);
                smb_kdf(c->key, "SMBS2CCipherKey", 16, c->spreauth, 64, k);
                aes_gcm_init(&c->s2c, k, 16);
            } else {
                smb_kdf(c->key, "SMB2AESCCM", 11, "ServerIn ", 10, k);
                aes_gcm_init(&c->c2s, k, 16);
                smb_kdf(c->key, "SMB2AESCCM", 11, "ServerOut", 10, k);
                aes_gcm_init(&c->s2c, k, 16);
            }
            zero(k, 16);
            crypto_random(c->nonce_salt, 4);
            c->nonce = 0;
            c->encrypt = 1;
        } else if (g_enc == ENC_REQUIRE) {
            kprintf("smbsrv: a logon refused, the client cannot encrypt\n");
            c->authed = 0;
            fail(q, ST_ACCESS_DENIED);
            return;
        }
        q->status = ST_OK;
        kprintf("smbsrv: a logon, dialect %x, %s\n", c->dialect,
                c->encrypt ? (c->cipher == 2 ? "encrypted with AES-128-GCM"
                              : "encrypted with AES-128-CCM") : "signed");
    } else {
        fail(q, ST_LOGON_FAILURE);
        return;
    }
reply:
    zero(r, 8);
    put16(r, 9);
    /* SESSION_FLAG_ENCRYPT_DATA: everything after this answer sealed */
    put16(r + 2, c->encrypt && q->status == ST_OK ? 0x0004 : 0);
    put16(r + 4, HDR + 8);
    put16(r + 6, on);
    q->rlen = HDR + 8 + on;
    put64(q->r + 40, c->session);
}

static void do_tree_connect(struct req *q)
{
    struct conn *c = q->c;
    const uint8_t *b = q->h + HDR;
    uint32_t off = get16(b + 4), n = get16(b + 6);
    char path[128], *name;
    int s, t, lv;
    uint8_t *r = q->r + HDR;

    if (off + n > q->len || from16(q->h + off, n, path, sizeof path) != 0) {
        fail(q, ST_BAD_NETWORK_NAME);
        return;
    }
    name = path + slen(path);
    while (name > path && name[-1] != '\\') name--;
    for (s = 0; s < SMBSRV_SHARES; s++)
        if (g_share[s].used && same_ci(g_share[s].name, name)) break;
    if (same_ci(name, "IPC$")) {
        s = -1;
        lv = SMBSRV_RO;
    } else if (s == SMBSRV_SHARES) {
        fail(q, ST_BAD_NETWORK_NAME);
        return;
    } else {
        lv = c->access[s];
    }
    if (!lv) { fail(q, ST_ACCESS_DENIED); return; }
    for (t = 0; t < TREES && c->tree[t].used; t++) ;
    if (t == TREES) { fail(q, ST_INVALID_PARAMETER); return; }
    c->tree[t].used = 1;
    c->tree[t].share = s;
    c->tree[t].access = lv;
    c->tree[t].id = ++c->next_tree;
    put32(q->r + 36, c->tree[t].id);
    zero(r, 16);
    put16(r, 16);
    r[2] = s < 0 ? 0x02 : 0x01;                 /* a pipe, or a disk */
    put32(r + 4, 0);
    put32(r + 12, lv == SMBSRV_FULL ? 0x001F01FFu : 0x001200A9u);
    q->rlen = HDR + 16;
    kprintf("smbsrv: \\\\%s\\%s connected, %s\n", g_name, s < 0 ? "IPC$" : g_share[s].name,
            lv == SMBSRV_FULL ? "full access" : "read-only");
}

static void simple(struct req *q)
{
    uint8_t *r = q->r + HDR;

    zero(r, 4);
    put16(r, 4);
    q->rlen = HDR + 4;
}

static void do_tree_disconnect(struct req *q)
{
    int t = tree_of(q->c, get32(q->h + 36)), i;

    if (t < 0) { fail(q, ST_NETWORK_NAME_DELETED); return; }
    for (i = 0; i < OPENS; i++)
        if (q->c->open[i].used && q->c->open[i].tree == t) {
            if (q->c->open[i].f) vfs_close(q->c->open[i].f);
            q->c->open[i].used = 0;
        }
    q->c->tree[t].used = 0;
    simple(q);
}

static int is_root(struct req *q, int tree, const char *path)
{
    return same_ci(path, g_share[q->c->tree[tree].share].path);
}

static void do_create(struct req *q)
{
    struct conn *c = q->c;
    const uint8_t *b = q->h + HDR;
    int t = tree_of(c, get32(q->h + 36)), i, exists, isdir;
    uint32_t access = get32(b + 24), disp = get32(b + 36), opts = get32(b + 40);
    uint32_t noff = get16(b + 44), nlen = get16(b + 46), action = 1;
    char rel[160], path[160];
    struct vfs_dirent de;
    struct open *o = 0;
    uint8_t *r = q->r + HDR;
    int want_write = (access & 0x52050116u) != 0;

    if (t < 0) { fail(q, ST_NETWORK_NAME_DELETED); return; }
    if (c->tree[t].share < 0) {                                         /* IPC$ */
        char nm[32];
        const char *p;

        if (noff + nlen > q->len || from16(q->h + noff, nlen, nm, sizeof nm) != 0) {
            fail(q, ST_NAME_INVALID);
            return;
        }
        for (p = nm; *p == '\\'; p++) ;
        if (!same_ci(p, "srvsvc")) { fail(q, ST_NAME_NOT_FOUND); return; }
        for (i = 0; i < OPENS && c->open[i].used; i++) ;
        if (i == OPENS) { fail(q, ST_INVALID_PARAMETER); return; }
        if (!c->pipe && !(c->pipe = kalloc(PIPE_MAX))) { fail(q, ST_INVALID_PARAMETER); return; }
        o = &c->open[i];
        zero((uint8_t *)o, sizeof *o);
        o->used = 1;
        o->pipe = 1;
        o->tree = t;
        o->id = ++c->next_open;
        q->related_fid = o->id;
        c->plen = c->poff = 0;
        zero(r, 88);
        put16(r, 89);
        put32(r + 4, 1);
        put32(r + 56, ATTR_NORMAL);
        put64(r + 64, o->id);
        put64(r + 72, o->id);
        q->rlen = HDR + 89;
        return;
    }
    if (noff + nlen > q->len || from16(q->h + noff, nlen, rel, sizeof rel) != 0
        || full_path(q, t, rel, path, sizeof path) != 0) {
        fail(q, ST_NAME_INVALID);
        return;
    }
    if (want_write && c->tree[t].access != SMBSRV_FULL) { fail(q, ST_ACCESS_DENIED); return; }
    for (i = 0; i < OPENS && c->open[i].used; i++) ;
    if (i == OPENS) { fail(q, ST_INVALID_PARAMETER); return; }
    o = &c->open[i];

    if (is_root(q, t, path)) {
        zero((uint8_t *)&de, sizeof de);
        de.attr = VFS_ATTR_DIRECTORY;
        exists = 1;
    } else {
        exists = vfs_stat(path, &de) == 0;
    }
    isdir = exists && (de.attr & VFS_ATTR_DIRECTORY);

    if (exists && disp == 2) { fail(q, ST_NAME_COLLISION); return; }
    if (!exists && (disp == 1 || disp == 4)) {
        /* a missing parent is a missing path */
        char par[160];
        int k;

        scpy(par, path, sizeof par);
        k = slen(par);
        while (k > 0 && par[k - 1] != '\\') k--;
        if (k > 0) par[k - 1] = 0;
        fail(q, is_root(q, t, par) || (vfs_stat(par, &de) == 0) ?
                ST_NAME_NOT_FOUND : ST_PATH_NOT_FOUND);
        return;
    }
    if (isdir && (opts & 0x40)) { fail(q, ST_FILE_IS_A_DIRECTORY); return; }
    if (exists && !isdir && (opts & 0x01)) { fail(q, ST_NOT_A_DIRECTORY); return; }

    zero((uint8_t *)o, sizeof *o);
    scpy(o->path, path, sizeof o->path);
    o->tree = t;
    o->cursor = -2;

    if (!exists) {
        if (c->tree[t].access != SMBSRV_FULL) { fail(q, ST_ACCESS_DENIED); return; }
        if (opts & 0x01) {
            if (vfs_mkdir(path) != 0) { fail(q, ST_ACCESS_DENIED); return; }
            o->dir = 1;
        } else {
            if (vfs_create(path, &o->f) != 0) { fail(q, ST_ACCESS_DENIED); return; }
            o->writable = 1;
        }
        action = 2;
    } else if (isdir) {
        o->dir = 1;
    } else {
        if (disp == 0 || disp == 4 || disp == 5) {
            if (c->tree[t].access != SMBSRV_FULL) { fail(q, ST_ACCESS_DENIED); return; }
            if (vfs_create(path, &o->f) != 0) { fail(q, ST_ACCESS_DENIED); return; }
            o->writable = 1;
            action = disp == 0 ? 0 : 3;
        } else if (want_write) {
            if (vfs_open_rw(path, &o->f) != 0) { fail(q, ST_ACCESS_DENIED); return; }
            o->writable = 1;
        } else if (vfs_open(path, &o->f) != 0) {
            fail(q, ST_ACCESS_DENIED);
            return;
        }
    }
    if (opts & 0x1000) {
        if (c->tree[t].access != SMBSRV_FULL) {
            if (o->f) vfs_close(o->f);
            fail(q, ST_ACCESS_DENIED);
            return;
        }
        o->del_on_close = 1;
    }
    o->used = 1;
    o->id = ++c->next_open;
    q->related_fid = o->id;

    stat_open(o, &de);
    if (is_root(q, t, path)) { zero((uint8_t *)&de, sizeof de); de.attr = VFS_ATTR_DIRECTORY; }
    zero(r, 88);
    put16(r, 89);
    put32(r + 4, action);
    info_times(r + 8, &de);
    put64(r + 40, o->dir ? 0 : (de.size + 4095) & ~4095ull);
    put64(r + 48, o->dir ? 0 : de.size);
    put32(r + 56, attrs(&de));
    put64(r + 64, o->id);
    put64(r + 72, o->id);
    q->rlen = HDR + 89;
}

static void close_open(struct req *q, struct open *o)
{
    if (o->f) { vfs_commit(o->f); vfs_close(o->f); o->f = 0; }
    if (o->del_on_close) {
        if (vfs_unlink(o->path) != 0)
            kprintf("smbsrv: %s could not be deleted\n", o->path);
    }
    o->used = 0;
    (void)q;
}

static void do_close(struct req *q)
{
    struct open *o = open_of(q, q->h + HDR + 8);
    struct vfs_dirent de;
    uint8_t *r = q->r + HDR;
    int post = get16(q->h + HDR + 2) & 1;

    if (!o) { fail(q, ST_FILE_CLOSED); return; }
    zero(r, 60);
    put16(r, 60);
    if (post) {
        if (o->f) vfs_commit(o->f);
        if (stat_open(o, &de) == 0) {
            put16(r + 2, 1);
            info_times(r + 8, &de);
            put64(r + 40, (de.size + 4095) & ~4095ull);
            put64(r + 48, de.size);
            put32(r + 56, attrs(&de));
        }
    }
    close_open(q, o);
    q->rlen = HDR + 60;
}

static void do_read(struct req *q)
{
    const uint8_t *b = q->h + HDR;
    struct open *o = open_of(q, b + 16);
    uint32_t len = get32(b + 4), got;
    uint64_t off = get64(b + 8);
    uint8_t *r = q->r + HDR;
    int n;

    if (!o) { fail(q, ST_FILE_CLOSED); return; }
    if (len > IO_MAX) len = IO_MAX;
    if (o->pipe) {
        struct conn *c = q->c;

        got = c->plen - c->poff;
        if (!got) { fail(q, ST_PIPE_EMPTY); return; }
        if (got > len) got = len;
        copy(r + 16, c->pipe + c->poff, got);
        c->poff += got;
        zero(r, 16);
        put16(r, 17);
        r[2] = HDR + 16;
        put32(r + 4, got);
        put32(r + 8, c->plen - c->poff);
        q->rlen = HDR + 16 + got;
        if (c->poff < c->plen) q->status = ST_BUFFER_OVERFLOW;
        return;
    }
    if (!o->f) { fail(q, o->dir ? ST_INVALID_DEVICE_REQ : ST_ACCESS_DENIED); return; }
    if (vfs_seek64(o->f, (int64_t)off, VFS_SEEK_SET) < 0) { fail(q, ST_END_OF_FILE); return; }
    n = vfs_read(o->f, r + 16, len);
    if (n < 0) { fail(q, ST_ACCESS_DENIED); return; }
    got = (uint32_t)n;
    if (!got && len) { fail(q, ST_END_OF_FILE); return; }
    zero(r, 16);
    put16(r, 17);
    r[2] = HDR + 16;
    put32(r + 4, got);
    q->rlen = HDR + 16 + got;
}

static void do_write(struct req *q)
{
    const uint8_t *b = q->h + HDR;
    uint32_t doff = get16(b + 2), len = get32(b + 4);
    uint64_t off = get64(b + 8);
    struct open *o = open_of(q, b + 16);
    uint8_t *r = q->r + HDR;
    struct vfs_dirent de;
    int n;

    if (!o) { fail(q, ST_FILE_CLOSED); return; }
    if (doff + len > q->len) { fail(q, ST_INVALID_PARAMETER); return; }
    if (o->pipe) {
        q->c->plen = rpc_answer(q->h + doff, len, q->c->pipe);
        q->c->poff = 0;
        zero(r, 16);
        put16(r, 17);
        put32(r + 4, len);
        q->rlen = HDR + 16;
        return;
    }
    if (!o->f || !o->writable) { fail(q, ST_ACCESS_DENIED); return; }
    /* a write past the end fills the gap */
    if (stat_open(o, &de) == 0 && off > de.size) {
        static const uint8_t z[512];
        uint64_t at = de.size;

        vfs_seek64(o->f, (int64_t)at, VFS_SEEK_SET);
        while (at < off) {
            uint32_t k = off - at > sizeof z ? (uint32_t)sizeof z : (uint32_t)(off - at);

            if (vfs_write(o->f, z, k) != (int)k) { fail(q, ST_DISK_FULL); return; }
            at += k;
        }
    }
    if (vfs_seek64(o->f, (int64_t)off, VFS_SEEK_SET) < 0) { fail(q, ST_INVALID_PARAMETER); return; }
    n = len ? vfs_write(o->f, q->h + doff, len) : 0;
    if (n < 0 || (uint32_t)n != len) { fail(q, ST_DISK_FULL); return; }
    zero(r, 16);
    put16(r, 17);
    put32(r + 4, len);
    q->rlen = HDR + 16;
}

/* Wildcards as Windows sends them: * and ?, case aside. */
static int match(const char *p, const char *n)
{
    if (!*p) return !*n;
    if (*p == '*') {
        while (*p == '*') p++;
        if (!*p) return 1;
        for (; *n; n++) if (match(p, n)) return 1;
        return 0;
    }
    if (!*n) return 0;
    if (*p != '?' && up(*p) != up(*n)) return 0;
    return match(p + 1, n + 1);
}

/* One directory entry in CLS, at OUT within ROOM: its length, or 0. */
static uint32_t dir_entry(uint32_t cls, const char *name, const struct vfs_dirent *de,
                          uint32_t index, uint8_t *out, uint32_t room)
{
    uint32_t fix, nl = (uint32_t)slen(name) * 2, n, at;

    switch (cls) {
    case 1:  fix = 64; break;
    case 2:  fix = 68; break;
    case 3:  fix = 94; break;
    case 12: fix = 12; break;
    case 37: fix = 104; break;
    case 38: fix = 80; break;
    default: return 0;
    }
    n = fix + nl;
    if (n > room) return 0;
    zero(out, fix);
    put32(out + 4, index);
    if (cls == 12) {
        put32(out + 8, nl);
        to16(name, out + 12, nl);
        return n;
    }
    info_times(out + 8, de);
    put64(out + 40, (de->attr & VFS_ATTR_DIRECTORY) ? 0 : de->size);
    put64(out + 48, (de->attr & VFS_ATTR_DIRECTORY) ? 0 : (de->size + 4095) & ~4095ull);
    put32(out + 56, attrs(de));
    put32(out + 60, nl);
    if (cls == 3 || cls == 37) {
        uint32_t sl = (uint32_t)slen(de->name);

        if (de->long_name[0] && sl && sl <= 12 && !same_ci(de->name, name)) {
            out[68] = (uint8_t)(sl * 2);
            to16(de->name, out + 70, 24);
        }
    }
    if (cls == 37) put64(out + 96, index + 1);
    if (cls == 38) put64(out + 72, index + 1);
    at = fix;
    to16(name, out + at, nl);
    return n;
}

static void do_query_directory(struct req *q)
{
    const uint8_t *b = q->h + HDR;
    uint32_t cls = b[2], flags = b[3], noff = get16(b + 24), nlen = get16(b + 26);
    uint32_t room = get32(b + 28), used = 0, last = 0, count = 0;
    struct open *o = open_of(q, b + 8);
    uint8_t *r = q->r + HDR, *out = q->r + HDR + 8;
    char pat[64], *name;
    struct vfs_dirent de;

    if (!o) { fail(q, ST_FILE_CLOSED); return; }
    if (!o->dir) { fail(q, ST_INVALID_PARAMETER); return; }
    if (noff + nlen > q->len || from16(q->h + noff, nlen, pat, sizeof pat) != 0) {
        fail(q, ST_INVALID_PARAMETER);
        return;
    }
    if (!pat[0]) { pat[0] = '*'; pat[1] = 0; }
    if (room > IO_MAX) room = IO_MAX;
    if (flags & 0x11) { o->cursor = -2; o->ended = 0; }
    if (o->ended) { fail(q, ST_NO_MORE_FILES); return; }

    for (;;) {
        uint32_t n, pad;

        if (o->cursor < 0) {
            zero((uint8_t *)&de, sizeof de);
            de.attr = VFS_ATTR_DIRECTORY;
            name = o->cursor == -2 ? "." : "..";
        } else {
            if (vfs_readdir(o->path, o->cursor, &de) != 0) { o->ended = 1; break; }
            name = de.long_name[0] ? de.long_name : de.name;
            if ((de.attr & VFS_ATTR_VOLUME) || !slen(name)
                || (name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2])))) {
                o->cursor++;
                continue;
            }
        }
        if (!match(pat, name)) { o->cursor++; continue; }
        pad = (used + 7) & ~7u;
        n = dir_entry(cls, name, &de, (uint32_t)(o->cursor + 2), out + pad, room > pad ? room - pad : 0);
        if (!n) {
            if (!count) {
                fail(q, cls == 1 || cls == 2 || cls == 3 || cls == 12 || cls == 37 || cls == 38 ?
                        ST_INFO_LENGTH_MISMATCH : ST_INVALID_INFO_CLASS);
                return;
            }
            break;
        }
        if (count) put32(out + last, pad - last);
        while (used < pad) out[used++] = 0;
        last = pad;
        used = pad + n;
        count++;
        o->cursor++;
        if (flags & 0x02) break;
    }
    if (!count) {
        fail(q, (o->cursor <= 0 && !(flags & 0x11)) ? ST_NO_SUCH_FILE : ST_NO_MORE_FILES);
        if (pat[0] != '*' || pat[1]) q->status = ST_NO_SUCH_FILE;
        return;
    }
    zero(r, 8);
    put16(r, 9);
    put16(r + 2, HDR + 8);
    put32(r + 4, used);
    q->rlen = HDR + 8 + used;
}

static uint32_t fs_info(struct req *q, struct open *o, uint32_t cls, uint8_t *out)
{
    struct share *s = &g_share[q->c->tree[o->tree].share];
    uint32_t cb = 0, total = 0, avail = 0, n;

    vfs_space(s->path[0], &cb, &total, &avail);
    if (!cb) cb = 4096;
    switch (cls) {
    case 1:                                 /* FileFsVolumeInformation */
        zero(out, 18);
        put64(out, filetime(0));
        put32(out + 8, 0x4D554C4Cu);
        n = to16(s->name, out + 18, 64);
        put32(out + 12, n);
        return 18 + n;
    case 3:                                 /* FileFsSizeInformation */
        put64(out, total); put64(out + 8, avail);
        put32(out + 16, cb / 512); put32(out + 20, 512);
        return 24;
    case 4:                                 /* FileFsDeviceInformation */
        put32(out, 7); put32(out + 4, 0);
        return 8;
    case 5:                                 /* FileFsAttributeInformation */
        put32(out, 0x00000003u);            /* case preserved and kept */
        put32(out + 4, 255);
        n = to16("FAT", out + 12, 16);
        put32(out + 8, n);
        return 12 + n;
    case 7:                                 /* FileFsFullSizeInformation */
        put64(out, total); put64(out + 8, avail); put64(out + 16, avail);
        put32(out + 24, cb / 512); put32(out + 28, 512);
        return 32;
    case 11:                                /* FileFsSectorSizeInformation */
        zero(out, 28);
        put32(out, 512); put32(out + 4, 512); put32(out + 8, 512);
        put32(out + 12, 512); put32(out + 16, 0x0C);
        return 28;
    }
    return 0;
}

static uint32_t file_info(struct req *q, struct open *o, uint32_t cls, uint8_t *out,
                          uint32_t room, uint32_t *st)
{
    struct vfs_dirent de;
    uint64_t alloc;
    uint32_t n;
    const char *name;

    (void)q;
    if (stat_open(o, &de) != 0) { *st = ST_FILE_CLOSED; return 0; }
    if (is_root(q, o->tree, o->path)) { zero((uint8_t *)&de, sizeof de); de.attr = VFS_ATTR_DIRECTORY; }
    alloc = o->dir ? 0 : (de.size + 4095) & ~4095ull;
    name = o->path + slen(g_share[q->c->tree[o->tree].share].path);
    switch (cls) {
    case 4:                                 /* Basic */
        info_times(out, &de); put32(out + 32, attrs(&de)); put32(out + 36, 0);
        return 40;
    case 5:                                 /* Standard */
        put64(out, alloc); put64(out + 8, o->dir ? 0 : de.size);
        put32(out + 16, 1); out[20] = (uint8_t)o->del_on_close; out[21] = (uint8_t)o->dir;
        put16(out + 22, 0);
        return 24;
    case 6:  put64(out, o->id); return 8;   /* Internal */
    case 7:  put32(out, 0); return 4;       /* Ea */
    case 8:  put32(out, 0x001F01FFu); return 4;
    case 14: put64(out, 0); return 8;
    case 16: put32(out, 0); return 4;
    case 17: put32(out, 0); return 4;
    case 34:                                /* NetworkOpen */
        info_times(out, &de); put64(out + 32, alloc); put64(out + 40, o->dir ? 0 : de.size);
        put32(out + 48, attrs(&de)); put32(out + 52, 0);
        return 56;
    case 35: put32(out, attrs(&de)); put32(out + 4, 0); return 8;
    case 22:                                /* Stream */
        if (o->dir) return 0;
        put32(out, 0); put32(out + 4, 14); put64(out + 8, de.size); put64(out + 16, alloc);
        to16("::$DATA", out + 24, 14);
        return 38;
    case 18:                                /* All */
        if (room < 100) { *st = ST_INFO_LENGTH_MISMATCH; return 0; }
        info_times(out, &de); put32(out + 32, attrs(&de)); put32(out + 36, 0);
        put64(out + 40, alloc); put64(out + 48, o->dir ? 0 : de.size);
        put32(out + 56, 1); out[60] = (uint8_t)o->del_on_close; out[61] = (uint8_t)o->dir;
        put16(out + 62, 0);
        put64(out + 64, o->id); put32(out + 72, 0); put32(out + 76, 0x001F01FFu);
        put64(out + 80, 0); put32(out + 88, 0); put32(out + 92, 0);
        n = (uint32_t)slen(name) * 2;
        if (!n) { name = "\\"; n = 2; }
        if (100 + n > room) {
            put32(out + 96, n);
            to16(name, out + 100, room - 100);
            *st = ST_BUFFER_OVERFLOW;
            return room;
        }
        put32(out + 96, n);
        to16(name, out + 100, n);
        return 100 + n;
    }
    *st = ST_INVALID_INFO_CLASS;
    return 0;
}

static void do_query_info(struct req *q)
{
    const uint8_t *b = q->h + HDR;
    uint32_t type = b[2], cls = b[3], room = get32(b + 4), n = 0, st = ST_OK;
    struct open *o = open_of(q, b + 24);
    uint8_t *r = q->r + HDR, *out = q->r + HDR + 8;
    static uint8_t tmp[512];

    if (!o) { fail(q, ST_FILE_CLOSED); return; }
    if (room > IO_MAX) room = IO_MAX;
    if (type == 1) {
        n = file_info(q, o, cls, tmp, sizeof tmp < room ? sizeof tmp : room, &st);
        if (st == ST_INVALID_INFO_CLASS || st == ST_FILE_CLOSED
            || st == ST_INFO_LENGTH_MISMATCH) { fail(q, st); return; }
    } else if (type == 2) {
        n = fs_info(q, o, cls, tmp);
        if (!n) { fail(q, ST_INVALID_INFO_CLASS); return; }
    } else if (type == 3) {
        /* a self-relative descriptor with a NULL DACL: everyone, all */
        zero(tmp, 20);
        tmp[0] = 1;
        put16(tmp + 2, 0x8004);
        n = 20;
    } else {
        fail(q, ST_NOT_SUPPORTED);
        return;
    }
    if (n > room) {
        if (type == 1 && cls == 18) n = room, st = ST_BUFFER_OVERFLOW;
        else { fail(q, ST_INFO_LENGTH_MISMATCH); return; }
    }
    copy(out, tmp, n);
    zero(r, 8);
    put16(r, 9);
    put16(r + 2, HDR + 8);
    put32(r + 4, n);
    q->rlen = HDR + 8 + n;
    q->status = st;
}

static void do_set_info(struct req *q)
{
    struct conn *c = q->c;
    const uint8_t *b = q->h + HDR, *in;
    uint32_t type = b[2], cls = b[3], len = get32(b + 4), off = get16(b + 8);
    struct open *o = open_of(q, b + 16);
    uint8_t *r = q->r + HDR;

    if (!o) { fail(q, ST_FILE_CLOSED); return; }
    if (off + len > q->len) { fail(q, ST_INVALID_PARAMETER); return; }
    in = q->h + off;
    if (type != 1) { fail(q, type == 3 ? ST_OK : ST_NOT_SUPPORTED); if (type == 3) { zero(r, 2); put16(r, 2); q->rlen = HDR + 2; } return; }
    if (c->tree[o->tree].access != SMBSRV_FULL) { fail(q, ST_ACCESS_DENIED); return; }

    switch (cls) {
    case 4: {                                   /* Basic */
        uint64_t wt = len >= 40 ? get64(in + 16) : 0;
        uint32_t a = len >= 40 ? get32(in + 32) : 0;

        if (wt && wt != 0xFFFFFFFFFFFFFFFFull && o->f) vfs_set_mtime(o->f, unix_of(wt));
        if (a && !o->dir && !is_root(q, o->tree, o->path))
            vfs_setattr(o->path, (uint8_t)(a & 0x27));
        break;
    }
    case 13:                                    /* Disposition */
        if (len < 1) { fail(q, ST_INFO_LENGTH_MISMATCH); return; }
        if (is_root(q, o->tree, o->path)) { fail(q, ST_ACCESS_DENIED); return; }
        if (in[0] && o->dir) {
            struct vfs_dirent de;
            int i;

            for (i = 0; vfs_readdir(o->path, i, &de) == 0; i++) {
                const char *nm = de.long_name[0] ? de.long_name : de.name;

                if (de.attr & VFS_ATTR_VOLUME) continue;
                if (nm[0] == '.' && (!nm[1] || (nm[1] == '.' && !nm[2]))) continue;
                fail(q, ST_DIRECTORY_NOT_EMPTY);
                return;
            }
        }
        o->del_on_close = in[0] != 0;
        break;
    case 19:                                    /* Allocation: nothing to do */
        break;
    case 20: {                                  /* EndOfFile */
        uint64_t end = len >= 8 ? get64(in) : 0;
        struct vfs_dirent de;

        if (!o->f || !o->writable) { fail(q, ST_ACCESS_DENIED); return; }
        if (stat_open(o, &de) == 0 && end > de.size) {
            static const uint8_t z[512];
            uint64_t at = de.size;

            vfs_seek64(o->f, (int64_t)at, VFS_SEEK_SET);
            while (at < end) {
                uint32_t k = end - at > sizeof z ? (uint32_t)sizeof z : (uint32_t)(end - at);

                if (vfs_write(o->f, z, k) != (int)k) { fail(q, ST_DISK_FULL); return; }
                at += k;
            }
        } else {
            vfs_seek64(o->f, (int64_t)end, VFS_SEEK_SET);
            if (vfs_truncate(o->f) != 0) { fail(q, ST_ACCESS_DENIED); return; }
        }
        break;
    }
    case 10: {                                  /* Rename */
        uint32_t nl = len >= 20 ? get32(in + 16) : 0;
        char rel[160], to[160];
        struct vfs_dirent de;

        if (20 + nl > len || from16(in + 20, nl, rel, sizeof rel) != 0
            || full_path(q, o->tree, rel, to, sizeof to) != 0) {
            fail(q, ST_NAME_INVALID);
            return;
        }
        if (vfs_stat(to, &de) == 0) {
            if (!in[0] || (de.attr & VFS_ATTR_DIRECTORY)) { fail(q, ST_NAME_COLLISION); return; }
            vfs_unlink(to);
        }
        if (o->f) { vfs_commit(o->f); vfs_close(o->f); o->f = 0; }
        if (vfs_rename(o->path, to) != 0) { fail(q, ST_ACCESS_DENIED); return; }
        scpy(o->path, to, sizeof o->path);
        if (!o->dir) {
            if (o->writable ? vfs_open_rw(to, &o->f) : vfs_open(to, &o->f)) o->f = 0;
        }
        break;
    }
    default:
        fail(q, ST_INVALID_INFO_CLASS);
        return;
    }
    zero(r, 2);
    put16(r, 2);
    q->rlen = HDR + 2;
}

static void do_flush(struct req *q)
{
    struct open *o = open_of(q, q->h + HDR + 8);

    if (!o) { fail(q, ST_FILE_CLOSED); return; }
    if (o->f && o->writable) vfs_commit(o->f);
    simple(q);
}

static void do_ioctl(struct req *q)
{
    struct conn *c = q->c;
    const uint8_t *b = q->h + HDR;
    uint32_t code = get32(b + 4);
    uint8_t *r = q->r + HDR, *out = q->r + HDR + 48;

    if (code == 0x00140204u) {                  /* FSCTL_VALIDATE_NEGOTIATE_INFO */
        zero(r, 48);
        put16(r, 49);
        put32(r + 4, code);
        put64(r + 8, 0xFFFFFFFFFFFFFFFFull);
        put64(r + 16, 0xFFFFFFFFFFFFFFFFull);
        put32(r + 32, HDR + 48);
        put32(r + 36, 24);
        /* the capabilities the negotiate gave, which 3.0 checks here */
        put32(out, c->cipher && c->dialect < 0x0311 ? 0x40 : 0);
        copy(out + 4, g_guid, 16);
        put16(out + 20, 0x03);
        put16(out + 22, c->dialect);
        q->rlen = HDR + 48 + 24;
        return;
    }
    if (code == 0x0011C017u) {                  /* FSCTL_PIPE_TRANSCEIVE */
        struct open *o = open_of(q, b + 8);
        uint32_t ioff = get32(b + 24), in = get32(b + 28), max = get32(b + 44), n;

        if (!o || !o->pipe) { fail(q, ST_INVALID_DEVICE_REQ); return; }
        if (ioff + in > q->len) { fail(q, ST_INVALID_PARAMETER); return; }
        c->plen = rpc_answer(q->h + ioff, in, c->pipe);
        c->poff = 0;
        n = c->plen < max ? c->plen : max;
        zero(r, 48);
        put16(r, 49);
        put32(r + 4, code);
        copy(r + 8, b + 8, 16);
        put32(r + 24, HDR + 48);
        put32(r + 32, HDR + 48);
        put32(r + 36, n);
        copy(out, c->pipe, n);
        c->poff = n;
        q->rlen = HDR + 48 + n;
        if (c->poff < c->plen) q->status = ST_BUFFER_OVERFLOW;
        return;
    }
    fail(q, code == 0x00060194u ? ST_FS_DRIVER_REQUIRED : ST_NOT_SUPPORTED);
}

/* ---- dispatch ------------------------------------------------------- */

static void handle_one(struct req *q, uint32_t cmd)
{
    struct conn *c = q->c;

    if (cmd != 0 && cmd != 1 && !c->authed) { fail(q, ST_USER_SESSION_DELETED); return; }
    if (cmd > 1 && get64(q->h + 40) != c->session) { fail(q, ST_USER_SESSION_DELETED); return; }
    switch (cmd) {
    case 0:  do_negotiate(q); break;
    case 1:  do_session_setup(q); break;
    case 2:                                     /* LOGOFF */
        c->authed = 0;
        simple(q);
        break;
    case 3:  do_tree_connect(q); break;
    case 4:  do_tree_disconnect(q); break;
    case 5:  do_create(q); break;
    case 6:  do_close(q); break;
    case 7:  do_flush(q); break;
    case 8:  do_read(q); break;
    case 9:  do_write(q); break;
    case 11: do_ioctl(q); break;
    case 13: simple(q); break;                  /* ECHO */
    case 14: do_query_directory(q); break;
    case 16: do_query_info(q); break;
    case 17: do_set_info(q); break;
    default: fail(q, ST_NOT_SUPPORTED); break;
    }
}

/* An SMB1 negotiate naming SMB 2: answered with the wildcard dialect, so
   that the client sends an SMB 2 one. */
static uint32_t smb1_negotiate(struct conn *c, const uint8_t *m, uint32_t n, uint8_t *out)
{
    uint32_t i;
    int two = 0;

    for (i = 0; i + 9 < n; i++)
        if (m[i] == 'S' && m[i + 1] == 'M' && m[i + 2] == 'B' && m[i + 3] == ' '
            && m[i + 4] == '2') two = 1;
    if (!two) return 0;
    zero(out, HDR + 65);
    out[0] = 0xFE; out[1] = 'S'; out[2] = 'M'; out[3] = 'B';
    put16(out + 4, 64);
    put32(out + 16, FLAG_RESPONSE);
    put16(out + 14, 1);
    put16(out + HDR, 65);
    put16(out + HDR + 2, 0x03);
    put16(out + HDR + 4, 0x02FF);
    copy(out + HDR + 8, g_guid, 16);
    put32(out + HDR + 28, IO_MAX);
    put32(out + HDR + 32, IO_MAX);
    put32(out + HDR + 36, IO_MAX);
    put64(out + HDR + 40, filetime(rtc_unix_time()));
    put16(out + HDR + 56, HDR + 64);
    (void)c;
    return HDR + 65;
}

/* The message in c->rx (after its 4-byte length) answered into c->tx. */
static void answer(struct conn *c)
{
    const uint8_t *m = c->rx + 4;
    uint32_t n = c->rxlen - 4, at = 0, outat = 4, prev_rsp = 0;
    uint64_t sess = 0;
    uint32_t tree = 0;
    struct req q;

    zero((uint8_t *)&q, sizeof q);
    q.c = c;
    if (n >= 4 && m[0] == 0xFF && m[1] == 'S' && m[2] == 'M' && m[3] == 'B') {
        uint32_t k = n > 5 && m[4] == 0x72 ? smb1_negotiate(c, m, n, c->tx + 4) : 0;

        if (!k) {
            kprintf("smbsrv: an SMB1 request that names no SMB 2 dialect\n");
            c->txlen = 0;
            return;
        }
        c->tx[0] = 0; c->tx[1] = (uint8_t)(k >> 16); c->tx[2] = (uint8_t)(k >> 8); c->tx[3] = (uint8_t)k;
        c->txlen = 4 + k;
        return;
    }
    while (at + HDR <= n) {
        const uint8_t *h = m + at;
        uint32_t next = get32(h + 20), len = next ? next : n - at, cmd, fl;
        uint8_t *r;

        if (h[0] != 0xFE || h[1] != 'S' || h[2] != 'M' || h[3] != 'B' || len < HDR
            || at + len > n) break;
        cmd = get16(h + 12);
        fl = get32(h + 16);
        if (outat != 4) {
            uint32_t pad = (outat - 4 + 7) & ~7u;

            while (outat - 4 < pad) c->tx[outat++] = 0;
            put32(c->tx + prev_rsp + 20, (outat - 4) - (prev_rsp - 4));
        }
        if (outat + HDR + 9 + IO_MAX + 512 > BUF_MAX) break;
        r = c->tx + outat;

        /* signed requests are checked once the session has a key */
        /* a session that encrypts takes nothing in the clear */
        if (c->encrypt && !c->sealed && cmd != 0 && cmd != 1) {
            c->txlen = 0;
            kprintf("smbsrv: a request in the clear on an encrypted "
                    "session refused\n");
            return;
        }
        if (c->authed && cmd != 0 && cmd != 1 && !c->sealed) {
            uint8_t mac[16];
            uint32_t k;

            if (!(fl & FLAG_SIGNED)) { c->txlen = 0; kprintf("smbsrv: an unsigned request refused\n"); return; }
            sign_msg(c, (uint8_t *)h, len, mac);
            for (k = 0; k < 16 && mac[k] == h[48 + k]; k++) ;
            if (k != 16) { c->txlen = 0; kprintf("smbsrv: a request whose signature is wrong\n"); return; }
        }
        if (c->dialect == 0x0311 && cmd == 1) {
            if (!get64(h + 40) || !c->session) copy(c->spreauth, c->preauth, 64);
            preauth_add(c->spreauth, h, len);
        }
        if (cmd == 0) preauth_add(c->preauth, h, len);

        q.h = h;
        q.len = len;
        q.r = r;
        q.status = ST_OK;
        zero(r, HDR);
        handle_one(&q, cmd);
        /* the setting up of a connection in the log - negotiate, logon,
           tree - which is what a client that gives up says nothing else
           about; not every refusal, a directory listing ending in one */
        if (cmd <= 3)
            kprintf("smbsrv: command %u answered 0x%x\n", cmd, q.status);

        r[0] = 0xFE; r[1] = 'S'; r[2] = 'M'; r[3] = 'B';
        put16(r + 4, 64);
        put16(r + 6, get16(h + 6));
        put32(r + 8, q.status);
        put16(r + 12, cmd);
        {
            uint32_t want = get16(h + 14);

            put16(r + 14, want ? (want > 256 ? 256 : want) : 1);
        }
        put32(r + 16, FLAG_RESPONSE | (fl & FLAG_RELATED));
        put32(r + 20, 0);
        copy(r + 24, h + 24, 8);
        put32(r + 32, get32(h + 32));
        if (cmd != 3) put32(r + 36, (fl & FLAG_RELATED) ? tree : get32(h + 36));
        if (cmd != 1) put64(r + 40, (fl & FLAG_RELATED) ? sess : get64(h + 40));
        tree = get32(r + 36);
        sess = get64(r + 40);
        if (q.rlen < HDR + 2) q.rlen = HDR + 9;

        if (cmd == 0) preauth_add(c->preauth, r, q.rlen);
        if (c->dialect == 0x0311 && cmd == 1 && q.status == ST_MORE_PROCESSING)
            preauth_add(c->spreauth, r, q.rlen);

        prev_rsp = outat;
        outat += q.rlen;
        at += len;
        if (!next) break;
    }
    /* sign each response of the chain, over its own length - unless it
       goes sealed, whose tag is the proof */
    if (c->authed && !c->sealed) {
        uint32_t p = 4;

        for (;;) {
            uint8_t *r = c->tx + p;
            uint32_t nx = get32(r + 20), ln = nx ? nx : outat - p, cmd = get16(r + 12);

            if (!(cmd == 1 && get32(r + 8) == ST_MORE_PROCESSING) && cmd != 0
                && get64(r + 40) == c->session) {
                put32(r + 16, get32(r + 16) | FLAG_SIGNED);
                sign_msg(c, r, ln, r + 48);
            }
            if (!nx) break;
            p += nx;
        }
    }
    n = outat - 4;
    if (c->sealed) {
        /* In a transform header, the whole chain, sealed with ServerOut:
           the nonce a counter and a salt, CCM's eleven bytes of it or
           GCM's twelve, and the header after the tag the AAD. */
        static uint8_t ct[BUF_MAX];
        uint8_t t[XFORM];

        zero(t, XFORM);
        t[0] = 0xFD; t[1] = 'S'; t[2] = 'M'; t[3] = 'B';
        put64(t + 20, ++c->nonce);
        copy(t + 28, c->nonce_salt, 4);
        put32(t + 36, n);
        put16(t + 42, 1);
        put64(t + 44, c->session);
        if (c->cipher == 1) {
            t[31] = 0;
            aes_ccm_seal(&c->s2c.aes, t + 20, t + 20, 32, c->tx + 4, n, ct,
                         t + 4);
        } else {
            aes_gcm_seal(&c->s2c, t + 20, t + 20, 32, c->tx + 4, n, ct, t + 4);
        }
        copy(c->tx + 4, t, XFORM);
        copy(c->tx + 4 + XFORM, ct, n);
        n += XFORM;
        outat = 4 + n;
    }
    c->tx[0] = 0; c->tx[1] = (uint8_t)(n >> 16); c->tx[2] = (uint8_t)(n >> 8); c->tx[3] = (uint8_t)n;
    c->txlen = outat;
    c->txsent = 0;
}

/* A request in a transform header opened in place in c->rx, after its
   four-byte length: 0, or -1 when it is not this session's or its tag
   is wrong - which ends the connection. */
static int unseal(struct conn *c)
{
    static uint8_t pt[BUF_MAX];
    uint32_t n = c->rxlen - 4, ol;
    uint8_t *t = c->rx + 4;

    if (!c->encrypt || n < XFORM + HDR || get64(t + 44) != c->session
        || get16(t + 42) != 1 || (ol = get32(t + 36)) != n - XFORM)
        return -1;
    if ((c->cipher == 1
         ? aes_ccm_open(&c->c2s.aes, t + 20, t + 20, 32, t + XFORM, ol, pt,
                        t + 4)
         : aes_gcm_open(&c->c2s, t + 20, t + 20, 32, t + XFORM, ol, pt,
                        t + 4)) != 0)
        return -1;
    copy(c->rx + 4, pt, ol);
    c->rxlen = 4 + ol;
    c->rx[1] = (uint8_t)(ol >> 16); c->rx[2] = (uint8_t)(ol >> 8);
    c->rx[3] = (uint8_t)ol;
    return 0;
}

static void listen_up(void)
{
    struct sockaddr_in sa;
    int one = 1;

    g_listen = (int)sock_create(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    if (g_listen < 0) { g_listen = -1; return; }
    sock_setopt(g_listen, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    zero((uint8_t *)&sa, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = (uint16_t)((PORT >> 8) | (PORT & 0xFF) << 8);
    if (sock_bind(g_listen, &sa) < 0 || sock_listen(g_listen, CONNS) < 0) {
        kprintf("smbsrv: port %d could not be listened on\n", PORT);
        sock_destroy(g_listen);
        g_listen = -1;
        return;
    }
    crypto_random(g_guid, 16);
    kprintf("smbsrv: listening on port %d\n", PORT);
}

void smbsrv_tick(void)
{
    int i;

    if (g_listen < 0) {
        static uint32_t last;

        if (!smbsrv_share_count() || timer_ms() - last < 2000) return;
        last = timer_ms();
        listen_up();
        if (g_listen < 0) return;
    }
    for (i = 0; i < CONNS; i++) {
        struct conn *c = &g_conn[i];
        int64_t k;

        if (!c->used) {
            struct sockaddr_in from;

            k = sock_accept(g_listen, &from);
            if (k < 0) continue;
            zero((uint8_t *)c, sizeof *c);
            c->rx = kalloc(BUF_MAX);
            c->tx = kalloc(BUF_MAX);
            if (!c->rx || !c->tx) {
                if (c->rx) kfree(c->rx);
                if (c->tx) kfree(c->tx);
                sock_destroy((int)k);
                c->rx = c->tx = 0;
                continue;
            }
            c->used = 1;
            c->sock = (int)k;
            c->idle_since = timer_ms();
            c->tree[0].used = 0;
            sock_set_nonblock(c->sock, 1);
            kprintf("smbsrv: a connection\n");
        }
        /* send what is owed first */
        if (c->txsent < c->txlen) {
            k = sock_send(c->sock, c->tx + c->txsent, c->txlen - c->txsent, 0, 0);
            if (k > 0) c->txsent += (uint32_t)k;
            else if (k != -11) { conn_close(c); continue; }
            if (c->txsent < c->txlen) continue;
            c->txlen = c->txsent = 0;
        }
        k = sock_recv(c->sock, c->rx + c->rxlen, BUF_MAX - c->rxlen, 0, 0);
        /*
         * **A CONNECTION THAT IS RESET, OR SAYS NOTHING, GIVES ITS SLOT
         * BACK.** Only an orderly close did, and the first Windows client
         * reset four connections in a row and held every slot there was:
         * the next one was refused at the port (December 2026). One that
         * never logs on goes after a minute, a logged-on one after fifteen
         * idle minutes, which is when Windows' own server lets one go.
         */
        if (k == 0 || (k < 0 && k != -11)) { conn_close(c); continue; }
        if (k > 0) {
            c->rxlen += (uint32_t)k;
            c->idle_since = timer_ms();
        } else if (timer_ms() - c->idle_since
                   > (c->authed ? 15u * 60000u : 60000u)) {
            kprintf("smbsrv: a connection idle too long\n");
            conn_close(c);
            continue;
        }
        if (c->rxlen >= 4) {
            uint32_t need = 4 + ((uint32_t)c->rx[1] << 16 | (uint32_t)c->rx[2] << 8 | c->rx[3]);

            if (c->rx[0] || need > BUF_MAX) {
                kprintf("smbsrv: a message of %u bytes, type %u, refused\n",
                        need - 4, c->rx[0]);
                conn_close(c);
                continue;
            }
            if (c->rxlen >= need) {
                uint32_t rest = c->rxlen - need, j;

                c->rxlen = need;
                c->sealed = c->rx[4] == 0xFD && c->rx[5] == 'S';
                if (c->sealed && unseal(c) != 0) {
                    kprintf("smbsrv: a sealed request that does not open, "
                            "connection closed\n");
                    conn_close(c);
                    continue;
                }
                answer(c);
                for (j = 0; j < rest; j++) c->rx[j] = c->rx[need + j];
                c->rxlen = rest;
                if (!c->txlen) { conn_close(c); continue; }
            }
        }
    }
}

void smbsrv_boot(void)
{
    char v[160], *name, *path, *pw;
    uint8_t h[16];
    int i = 0;

    /* a harness may set the encryption policy, over SYSTEM.INI's */
    names();
    if (fwcfg_str("opt/mullion/smbenc", v, sizeof v) > 0)
        g_enc = up(v[0]) == 'R' ? ENC_REQUIRE : up(v[0]) == 'O' ? ENC_OFF
              : ENC_PREFER;
    if (fwcfg_str("opt/mullion/smbshare", v, sizeof v) <= 0) return;
    name = v;
    while (v[i] && v[i] != ' ') i++;
    if (!v[i]) return;
    v[i++] = 0;
    path = v + i;
    while (v[i] && v[i] != ' ') i++;
    if (!v[i]) return;
    v[i++] = 0;
    pw = v + i;
    ntlm_hash(pw, h);
    smbsrv_share_add(name, path, "Shared by a self-test", 0, h);
    /* and C:\SUB read-only, under the same password with -ro after it,
       for the check that read-only access is what it says */
    {
        char ro[80];
        int n = slen(pw);

        if (n < 70) {
            scpy(ro, pw, sizeof ro);
            scpy(ro + n, "-ro", sizeof ro - n);
            ntlm_hash(ro, h);
            smbsrv_share_add("RO", "C:\\SUB", "Read-only, by a self-test", h, 0);
            zero((uint8_t *)ro, sizeof ro);
        }
    }
    zero(h, 16);
}
