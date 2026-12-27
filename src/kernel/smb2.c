/*
 * smb2.c - an SMB 2 and 3 client, milestone 42.
 *
 * What a Windows machine shares a folder with, and what Samba speaks for
 * Linux and macOS: request and response over one TCP connection to port
 * 445, each a 64-byte header and a body. Written from Microsoft's
 * published protocol document, MS-SMB2, and checked against Samba.
 *
 * The dialects offered are 2.0.2 to 3.1.1 and the server picks. Every
 * request after the logon is SIGNED - HMAC-SHA256 for 2.x, AES-CMAC for
 * 3.x, the 3.1.1 key bound to the whole negotiation by a SHA-512 chain
 * over it - and every signed answer is checked, because Windows 11 asks
 * for signing on every connection and an unsigned answer is one anybody
 * on the wire could have written.
 *
 * Deliberately not here: encryption, which a share has to ask for and is
 * refused by name until it is written; compounding, credits beyond one
 * request at a time, leases and oplocks, durable handles, DFS, and
 * multichannel. One request is in flight at a time and each costs one
 * credit, so a read or a write is at most 64K.
 */

#include "smb2.h"
#include "net.h"
#include "kalloc.h"
#include "crypto.h"
#include "serial.h"

#define CMD_NEGOTIATE        0
#define CMD_SESSION_SETUP    1
#define CMD_LOGOFF           2
#define CMD_TREE_CONNECT     3
#define CMD_TREE_DISCONNECT  4
#define CMD_CREATE           5
#define CMD_CLOSE            6
#define CMD_READ             8
#define CMD_WRITE            9
#define CMD_QUERY_DIRECTORY  14
#define CMD_QUERY_INFO       16
#define CMD_SET_INFO         17

#define FLAG_RESPONSE        0x1u
#define FLAG_ASYNC           0x2u
#define FLAG_SIGNED          0x8u

#define HDR                  64
#define XFORM                52     /* the transform header */
#define IO_MAX               65536u
#define BUF_MAX              (4 + XFORM + HDR + 64 + IO_MAX + 1024)

#define WAIT_MS              30000

struct smb2_conn {
    int      sock;
    int      dead;
    uint16_t dialect;
    uint64_t msgid;
    uint64_t session;
    uint32_t tree;
    int      signing;
    int      can_write;
    uint32_t status;
    uint32_t max_read, max_write;
    uint8_t  session_key[16];
    uint8_t  sign_key[16];
    uint8_t  preauth[64];

    /*
     * **ENCRYPTION**, AES-128-GCM or AES-128-CCM. `cipher` is the one
     * the server chose - 3.1.1's negotiate context, or CCM in 3.0 when
     * its answer carries the encryption capability - and `encrypt_all`
     * and the tree's
     * flag say a message must go in a transform header - the session's
     * ENCRYPT_DATA, or the share's. The two keys are the KDF's with the
     * preauth hash, one a direction; a nonce is a counter and four bytes
     * of this connection's, never repeated under one key.
     */
    int      cipher;            /* 0 none, 1 AES-128-CCM, 2 AES-128-GCM */
    int      encrypt_all, encrypt_tree;
    struct aes_gcm c2s, s2c;
    uint8_t  nonce_salt[4];
    uint64_t nonce_count;
    uint8_t  *etx;
    uint8_t  *tx, *rx;
    uint32_t rxlen;             /* the last message, without its 4 bytes */
};

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, v); put16(p + 2, v >> 16);
}

static void put64(uint8_t *p, uint64_t v)
{
    put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32));
}

static uint32_t get16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t get32(const uint8_t *p) { return get16(p) | get16(p + 2) << 16; }

static uint64_t get64(const uint8_t *p)
{
    return get32(p) | (uint64_t)get32(p + 4) << 32;
}

static void copy(uint8_t *d, const uint8_t *s, uint32_t n)
{
    while (n--) *d++ = *s++;
}

static void zero(uint8_t *d, uint32_t n)
{
    while (n--) *d++ = 0;
}

/* ---- Messages ------------------------------------------------------- */

/* The header of a request, in c->tx after the four transport bytes. */
static uint8_t *begin(struct smb2_conn *c, int cmd)
{
    uint8_t *h = c->tx + 4;

    zero(h, HDR);
    h[0] = 0xFE; h[1] = 'S'; h[2] = 'M'; h[3] = 'B';
    put16(h + 4, HDR);
    put16(h + 6, c->dialect == 0x0202 ? 0 : 1);    /* credit charge */
    put16(h + 12, (uint32_t)cmd);
    put16(h + 14, 32);                              /* credits asked */
    put64(h + 24, c->msgid);
    put32(h + 32, 0xFEFF);                          /* process id */
    put32(h + 36, c->tree);
    put64(h + 40, c->session);
    return h + HDR;
}

static void sign(struct smb2_conn *c, uint8_t *msg, uint32_t len,
                 uint8_t out[16])
{
    uint8_t save[16], h[SHA256_LEN];

    copy(save, msg + 48, 16);
    zero(msg + 48, 16);
    if (c->dialect < 0x0300) {
        hmac_sha256(c->session_key, 16, msg, len, h);
        copy(out, h, 16);
    } else {
        aes_cmac(c->sign_key, msg, len, out);
    }
    copy(msg + 48, save, 16);
}

/* Send the request whose body is BLEN bytes, and wait for its answer.
   The status, or one of ours when there was none. */
static uint32_t transact(struct smb2_conn *c, uint32_t blen)
{
    uint8_t *h = c->tx + 4, hb[4];
    uint32_t len = HDR + blen, got, want, n;
    uint64_t id = c->msgid;

    if (c->dead) return c->status = NT_MULLION_NO_SERVER;
    c->tx[0] = 0;
    c->tx[1] = (uint8_t)(len >> 16);
    c->tx[2] = (uint8_t)(len >> 8);
    c->tx[3] = (uint8_t)len;
    if (c->encrypt_all || (c->encrypt_tree && get16(h + 12) > CMD_TREE_CONNECT)) {
        /* In a transform header, which takes the signature's place. */
        uint8_t *e = c->etx, *t = c->etx + 4;
        uint32_t el = XFORM + len;

        e[0] = 0;
        e[1] = (uint8_t)(el >> 16);
        e[2] = (uint8_t)(el >> 8);
        e[3] = (uint8_t)el;
        zero(t, XFORM);
        t[0] = 0xFD; t[1] = 'S'; t[2] = 'M'; t[3] = 'B';
        put64(t + 20, ++c->nonce_count);
        copy(t + 28, c->nonce_salt, 4);
        put32(t + 36, len);
        put16(t + 42, 1);                       /* encrypted */
        put64(t + 44, c->session);
        /* CCM's nonce is the field's first eleven bytes, GCM's twelve. */
        if (c->cipher == 1) {
            t[31] = 0;
            aes_ccm_seal(&c->c2s.aes, t + 20, t + 20, 32, h, len,
                         t + XFORM, t + 4);
        } else {
            aes_gcm_seal(&c->c2s, t + 20, t + 20, 32, h, len, t + XFORM,
                         t + 4);
        }
        c->msgid++;
        if (tcp_send(c->sock, e, el + 4, WAIT_MS) != (int)(el + 4))
            goto gone;
    } else {
        if (c->signing) {
            uint8_t mac[16];

            put32(h + 16, get32(h + 16) | FLAG_SIGNED);
            sign(c, h, len, mac);
            copy(h + 48, mac, 16);
        }
        c->msgid++;
        if (tcp_send(c->sock, c->tx, len + 4, WAIT_MS) != (int)(len + 4))
            goto gone;
    }

    for (;;) {
        int sealed = 0;

        /* The transport header: a zero, then a 24-bit length. */
        for (got = 0; got < 4; got += n) {
            int r = tcp_recv(c->sock, hb + got, 4 - got, WAIT_MS);

            if (r <= 0) goto gone;
            n = (uint32_t)r;
        }
        want = (uint32_t)hb[1] << 16 | (uint32_t)hb[2] << 8 | hb[3];
        if (hb[0] != 0 || want < HDR || want > BUF_MAX - 4) goto gone;
        for (got = 0; got < want; got += n) {
            int r = tcp_recv(c->sock, c->rx + got, want - got, WAIT_MS);

            if (r <= 0) goto gone;
            n = (uint32_t)r;
        }
        c->rxlen = want;

        if (c->rx[0] == 0xFD && c->rx[1] == 'S') {
            /* An answer in a transform header: opened only if its tag
               verifies under the server's key and it is our session. */
            uint32_t ol;

            if (!c->cipher || !c->session || want < XFORM + HDR
                || get64(c->rx + 44) != c->session
                || (ol = get32(c->rx + 36)) != want - XFORM) {
                kprintf("smb: an encrypted answer this connection cannot "
                        "read, connection closed\n");
                goto bad;
            }
            if ((c->cipher == 1
                 ? aes_ccm_open(&c->s2c.aes, c->rx + 20, c->rx + 20, 32,
                                c->rx + XFORM, ol, c->etx, c->rx + 4)
                 : aes_gcm_open(&c->s2c, c->rx + 20, c->rx + 20, 32,
                                c->rx + XFORM, ol, c->etx, c->rx + 4)) != 0) {
                kprintf("smb: an encrypted answer whose tag is wrong, "
                        "connection closed\n");
                goto bad;
            }
            copy(c->rx, c->etx, ol);
            want = ol;
            c->rxlen = ol;
            sealed = 1;
        }
        if (c->rx[0] != 0xFE || c->rx[1] != 'S' || c->rx[2] != 'M'
            || c->rx[3] != 'B' || get64(c->rx + 24) != id)
            goto bad;
        c->status = get32(c->rx + 8);

        /* An interim answer: the real one follows on the same id. */
        if ((get32(c->rx + 16) & FLAG_ASYNC) && c->status == NT_PENDING)
            continue;

        if (sealed) {
            /* The tag has said what a signature would. */
        } else if (c->encrypt_all || (c->encrypt_tree && get16(c->rx + 12)
                                      > CMD_TREE_CONNECT)) {
            /* What must be encrypted may not come back in the clear -
               except an error, for the reason an unsigned one may. */
            if ((c->status & 0xC0000000u) != 0xC0000000u) {
                kprintf("smb: an answer in the clear on an encrypted "
                        "session, connection closed\n");
                goto bad;
            }
        } else if (get32(c->rx + 16) & FLAG_SIGNED && c->signing) {
            uint8_t mac[16];
            int i;

            sign(c, c->rx, want, mac);
            for (i = 0; i < 16 && mac[i] == c->rx[48 + i]; i++) ;
            if (i != 16) {
                kprintf("smb: an answer whose signature is wrong, "
                        "connection closed\n");
                goto bad;
            }
        } else if (c->signing && (c->status & 0xC0000000u) != 0xC0000000u
                   && get16(c->rx + 12) != CMD_SESSION_SETUP) {
            /* An error may come unsigned - a session the server has
               already ended cannot be signed for - and costs only the
               operation it answers; a success may not. */
            kprintf("smb: an unsigned answer on a signed session, "
                    "connection closed\n");
            goto bad;
        }
        return c->status;
    }

gone:
    kprintf("smb: the server stopped answering\n");
    c->dead = 1;
    return c->status = NT_MULLION_NO_SERVER;
bad:
    c->dead = 1;
    return c->status = NT_MULLION_BAD_REPLY;
}

/* The body of the answer, and whether it is at least SIZE bytes. */
static const uint8_t *answer(struct smb2_conn *c, uint32_t size)
{
    if (c->rxlen < HDR + size) return NULL;
    return c->rx + HDR;
}

static void preauth(struct smb2_conn *c, const uint8_t *msg, uint32_t len)
{
    struct sha512 s;

    if (c->dialect != 0x0311) return;
    sha512_init(&s);
    sha512_update(&s, c->preauth, 64);
    sha512_update(&s, msg, len);
    sha512_final(&s, c->preauth);
}

/* ---- Negotiate, logon, share ----------------------------------------- */

static int negotiate(struct smb2_conn *c)
{
    static const uint16_t dialects[5] = { 0x0202, 0x0210, 0x0300, 0x0302,
                                          0x0311 };
    uint8_t *b = begin(c, CMD_NEGOTIATE), *x;
    const uint8_t *a;
    int i;

    put16(b, 36);
    put16(b + 2, 5);
    put16(b + 4, 1);                    /* signing enabled */
    /* GLOBAL_CAP_ENCRYPTION as well as the cipher context, which is
       what Windows' client sends and what Samba decides by. */
    put32(b + 8, 0x40);                 /* capabilities */
    crypto_random(b + 12, 16);          /* client guid */
    put32(b + 28, HDR + 48);            /* contexts at 112 */
    put16(b + 32, 2);
    for (i = 0; i < 5; i++) put16(b + 36 + 2 * i, dialects[i]);
    zero(b + 46, 2);                    /* pad to eight */

    /* PREAUTH_INTEGRITY_CAPABILITIES: SHA-512 and a salt. */
    x = b + 48;
    put16(x, 1);
    put16(x + 2, 38);
    put32(x + 4, 0);
    put16(x + 8, 1);
    put16(x + 10, 32);
    put16(x + 12, 1);
    crypto_random(x + 14, 32);

    /* ENCRYPTION_CAPABILITIES, at the next eight: GCM, then CCM. */
    zero(b + 48 + 46, 2);
    x = b + 48 + 48;
    put16(x, 2);
    put16(x + 2, 6);
    put32(x + 4, 0);
    put16(x + 8, 2);
    put16(x + 10, 2);
    put16(x + 12, 1);

    /* The negotiate costs nothing, and is the first link of 3.1.1's
       chain whatever the server goes on to choose. */
    put16(c->tx + 4 + 6, 0);
    c->dialect = 0x0311;
    zero(c->preauth, 64);
    preauth(c, c->tx + 4, HDR + 48 + 48 + 14);
    c->dialect = 0;
    if (transact(c, 48 + 48 + 14) != NT_SUCCESS) return -1;
    a = answer(c, 64);
    if (!a) return -1;
    c->dialect = (uint16_t)get16(a + 4);
    if (c->dialect != 0x0202 && c->dialect != 0x0210 && c->dialect != 0x0300
        && c->dialect != 0x0302 && c->dialect != 0x0311) {
        kprintf("smb: the server chose dialect %x, which was not offered\n",
                c->dialect);
        return -1;
    }
    preauth(c, c->rx, c->rxlen);

    /* Which cipher the server chose, out of its own contexts. */
    if (c->dialect == 0x0311) {
        uint32_t off = get32(a + 60), cnt = get16(a + 6), k;

        for (k = 0; k < cnt && off + 8 <= c->rxlen; k++) {
            uint32_t ty = get16(c->rx + off), dl = get16(c->rx + off + 2);

            if (off + 8 + dl > c->rxlen) break;
            if (ty == 2 && dl >= 4 && get16(c->rx + off + 8) == 1
                && (get16(c->rx + off + 10) == 1
                    || get16(c->rx + off + 10) == 2))
                c->cipher = (int)get16(c->rx + off + 10);
            off = (off + 8 + dl + 7) & ~7u;
        }
    }
    if ((c->dialect == 0x0300 || c->dialect == 0x0302)
        && (get32(a + 24) & 0x40))     /* GLOBAL_CAP_ENCRYPTION: CCM */
        c->cipher = 1;
    c->max_read = get32(a + 32);
    c->max_write = get32(a + 36);
    if (c->max_read > IO_MAX) c->max_read = IO_MAX;
    if (c->max_write > IO_MAX) c->max_write = IO_MAX;
    if (c->max_read < 4096 || c->max_write < 4096) return -1;
    return 0;
}

static int session_setup(struct smb2_conn *c, struct ntlm *auth)
{
    static uint8_t tok[2048];
    int len = ntlm_first(auth, tok, sizeof tok), round;
    uint32_t st, flags;
    const uint8_t *a;

    for (round = 0; round < 3; round++) {
        uint8_t *b;

        if (len < 0) return -1;
        b = begin(c, CMD_SESSION_SETUP);
        put16(b, 25);
        b[2] = 0;
        b[3] = 1;                           /* signing enabled */
        put32(b + 4, 0);
        put32(b + 8, 0);
        put16(b + 12, HDR + 24);
        put16(b + 14, (uint32_t)len);
        put64(b + 16, 0);
        copy(b + 24, tok, (uint32_t)len);
        preauth(c, c->tx + 4, HDR + 24 + (uint32_t)len);
        st = transact(c, 24 + (uint32_t)len);
        a = answer(c, 8);
        if (!a) return -1;
        if (st == NT_MORE_PROCESSING) {
            uint32_t off = get16(a + 4), bl = get16(a + 6);

            preauth(c, c->rx, c->rxlen);
            c->session = get64(c->rx + 40);
            if (off < HDR || off + bl > c->rxlen) return -1;
            len = ntlm_second(auth, c->rx + off, (int)bl, tok, sizeof tok);
            continue;
        }
        if (st != NT_SUCCESS) return -1;

        c->session = get64(c->rx + 40);
        flags = get16(a + 2);
        if ((flags & 0x0004) && !c->cipher) {  /* ENCRYPT_DATA, no cipher */
            c->status = NT_MULLION_ENCRYPTED;
            return -1;
        }
        if (flags & 0x0003) return 0;        /* a guest or nobody: no key */

        copy(c->session_key, auth->session_key, 16);
        if (c->dialect == 0x0311) {
            uint8_t k[16];

            smb_kdf(c->session_key, "SMBSigningKey", 14, c->preauth, 64,
                    c->sign_key);
            smb_kdf(c->session_key, "SMBC2SCipherKey", 16, c->preauth, 64, k);
            aes_gcm_init(&c->c2s, k, 16);
            smb_kdf(c->session_key, "SMBS2CCipherKey", 16, c->preauth, 64, k);
            aes_gcm_init(&c->s2c, k, 16);
            zero(k, 16);
            crypto_random(c->nonce_salt, 4);
        } else if (c->dialect >= 0x0300) {
            smb_kdf(c->session_key, "SMB2AESCMAC", 12, "SmbSign", 8,
                    c->sign_key);
            if (c->cipher == 1) {               /* 3.0's CCM keys */
                uint8_t k[16];

                smb_kdf(c->session_key, "SMB2AESCCM", 11, "ServerIn ", 10,
                        k);
                aes_gcm_init(&c->c2s, k, 16);
                smb_kdf(c->session_key, "SMB2AESCCM", 11, "ServerOut", 10,
                        k);
                aes_gcm_init(&c->s2c, k, 16);
                zero(k, 16);
                crypto_random(c->nonce_salt, 4);
            }
        }
        c->signing = 1;
        if (flags & 0x0004) c->encrypt_all = 1;

        /* The last answer is signed with the key just made, which is
           what says the server knew the password too. */
        if (get32(c->rx + 16) & FLAG_SIGNED) {
            uint8_t mac[16];
            int i;

            sign(c, c->rx, c->rxlen, mac);
            for (i = 0; i < 16 && mac[i] == c->rx[48 + i]; i++) ;
            if (i != 16) {
                kprintf("smb: the logon answer's signature is wrong\n");
                c->status = NT_MULLION_BAD_REPLY;
                return -1;
            }
        }
        return 0;
    }
    return -1;
}

/* A Windows-1252 string as UTF-16LE. */
static uint32_t utf16(const char *s, uint8_t *out, uint32_t max)
{
    uint32_t n = 0;

    for (; *s && n + 2 <= max; s++) {
        out[n++] = (uint8_t)*s;
        out[n++] = 0;
    }
    return n;
}

static int tree_connect(struct smb2_conn *c, const char *server,
                        const char *share)
{
    uint8_t *b = begin(c, CMD_TREE_CONNECT);
    uint32_t n = 0, access;
    const uint8_t *a;

    put16(b, 9);
    put16(b + 2, 0);
    put16(b + 4, HDR + 8);
    n += utf16("\\\\", b + 8 + n, 512 - n);
    n += utf16(server, b + 8 + n, 512 - n);
    n += utf16("\\", b + 8 + n, 512 - n);
    n += utf16(share, b + 8 + n, 512 - n);
    put16(b + 6, n);
    if (transact(c, 8 + n) != NT_SUCCESS || !(a = answer(c, 16))) return -1;
    c->tree = get32(c->rx + 36);
    if (get32(a + 4) & 0x8000) {        /* SMB2_SHAREFLAG_ENCRYPT_DATA */
        if (!c->cipher || !c->signing) {
            c->status = NT_MULLION_ENCRYPTED;
            return -1;
        }
        c->encrypt_tree = 1;
    }
    access = get32(a + 12);
    c->can_write = (access & (SMB_WRITE_DATA | 0x40000000u | 0x10000000u))
                   != 0;
    return 0;
}

struct smb2_conn *smb2_connect(uint32_t ip, uint16_t port,
                               const char *server, const char *share,
                               struct ntlm *auth, uint32_t *status)
{
    struct smb2_conn *c = kalloc(sizeof *c);
    uint32_t i;

    if (!c) { *status = NT_MULLION_NO_SERVER; return NULL; }
    for (i = 0; i < sizeof *c; i++) ((uint8_t *)c)[i] = 0;
    c->tx = kalloc(BUF_MAX);
    c->rx = kalloc(BUF_MAX);
    c->etx = kalloc(BUF_MAX);
    c->sock = -1;
    if (!c->tx || !c->rx || !c->etx) goto fail;

    c->sock = tcp_connect(ip, port, 10000);
    if (c->sock < 0) {
        c->status = NT_MULLION_NO_SERVER;
        goto fail;
    }
    if (negotiate(c) < 0) {
        if (c->status == NT_SUCCESS) c->status = NT_MULLION_BAD_REPLY;
        goto fail;
    }
    if (session_setup(c, auth) < 0) {
        if (c->status == NT_SUCCESS || c->status == NT_MORE_PROCESSING)
            c->status = NT_MULLION_BAD_REPLY;
        goto fail;
    }
    if (tree_connect(c, server, share) < 0) goto fail;
    kprintf("smb: \\\\%s\\%s, dialect %x.%x%x, %s, %s\n", server, share,
            c->dialect >> 8, (c->dialect >> 4) & 15, c->dialect & 15,
            c->encrypt_all || c->encrypt_tree ? "encrypted"
            : c->signing ? "signed" : "UNSIGNED - a guest logon",
            c->can_write ? "read-write" : "read-only");
    *status = NT_SUCCESS;
    return c;

fail:
    *status = c->status ? c->status : NT_MULLION_NO_SERVER;
    smb2_disconnect(c);
    return NULL;
}

void smb2_disconnect(struct smb2_conn *c)
{
    if (!c) return;
    if (c->sock >= 0 && !c->dead && c->tx && c->rx) {
        if (c->tree) {
            uint8_t *b = begin(c, CMD_TREE_DISCONNECT);

            put16(b, 4); put16(b + 2, 0);
            transact(c, 4);
        }
        if (c->session && !c->dead) {
            uint8_t *b = begin(c, CMD_LOGOFF);

            put16(b, 4); put16(b + 2, 0);
            transact(c, 4);
        }
    }
    if (c->sock >= 0) tcp_close(c->sock);
    zero(c->session_key, 16);
    zero(c->sign_key, 16);
    if (c->tx) kfree(c->tx);
    if (c->rx) kfree(c->rx);
    if (c->etx) kfree(c->etx);
    kfree(c);
}

uint32_t smb2_status(struct smb2_conn *c) { return c ? c->status : 0; }
int      smb2_dead(struct smb2_conn *c) { return !c || c->dead; }
uint16_t smb2_dialect(struct smb2_conn *c) { return c ? c->dialect : 0; }
int      smb2_signing(struct smb2_conn *c) { return c && c->signing; }
int      smb2_encrypted(struct smb2_conn *c)
{
    return c && (c->encrypt_all || c->encrypt_tree);
}
int      smb2_can_write(struct smb2_conn *c) { return c && c->can_write; }

uint32_t smb2_max_io(struct smb2_conn *c)
{
    uint32_t m = c->max_read < c->max_write ? c->max_read : c->max_write;

    return m;
}

/* ---- Files ------------------------------------------------------------ */

int smb2_create(struct smb2_conn *c, const uint8_t *path, uint32_t plen,
                uint32_t access, uint32_t attr, uint32_t disposition,
                uint32_t options, uint8_t fid[16], struct smb2_info *info)
{
    uint8_t *b = begin(c, CMD_CREATE);
    const uint8_t *a;

    if (plen > 2048) return -1;
    put16(b, 57);
    b[2] = 0;
    b[3] = 0;                               /* no oplock */
    put32(b + 4, 2);                        /* impersonation */
    put64(b + 8, 0);
    put64(b + 16, 0);
    put32(b + 24, access | SMB_SYNCHRONIZE);
    put32(b + 28, attr);
    put32(b + 32, SMB_SHARE_ALL);
    put32(b + 36, disposition);
    put32(b + 40, options);
    put16(b + 44, HDR + 56);
    put16(b + 46, plen);
    put32(b + 48, 0);
    put32(b + 52, 0);
    copy(b + 56, path, plen);
    if (!plen) b[56] = 0;
    if (transact(c, 56 + (plen ? plen : 1)) != NT_SUCCESS
        || !(a = answer(c, 88)))
        return -1;
    copy(fid, a + 64, 16);
    if (info) {
        info->write_time = get64(a + 24);
        info->size = get64(a + 48);
        info->attr = get32(a + 56);
    }
    return 0;
}

int smb2_close(struct smb2_conn *c, const uint8_t fid[16])
{
    uint8_t *b = begin(c, CMD_CLOSE);

    put16(b, 24);
    put16(b + 2, 0);
    put32(b + 4, 0);
    copy(b + 8, fid, 16);
    return transact(c, 24) == NT_SUCCESS ? 0 : -1;
}

int smb2_read(struct smb2_conn *c, const uint8_t fid[16], uint64_t off,
              void *buf, uint32_t len)
{
    uint8_t *b = begin(c, CMD_READ);
    const uint8_t *a;
    uint32_t st, doff, dlen;

    if (len > c->max_read) len = c->max_read;
    put16(b, 49);
    b[2] = 0x50;
    b[3] = 0;
    put32(b + 4, len);
    put64(b + 8, off);
    copy(b + 16, fid, 16);
    put32(b + 32, 0);
    put32(b + 36, 0);
    put32(b + 40, 0);
    put16(b + 44, 0);
    put16(b + 46, 0);
    b[48] = 0;
    st = transact(c, 49);
    if (st == NT_END_OF_FILE) return 0;
    /* A pipe's message longer than the read answers BUFFER_OVERFLOW with
       the part that fitted, which is data rather than a refusal. */
    if ((st != NT_SUCCESS && st != NT_BUFFER_OVERFLOW)
        || !(a = answer(c, 16)))
        return -1;
    doff = a[2];
    dlen = get32(a + 4);
    if (dlen > len || doff + dlen > c->rxlen) return -1;
    copy(buf, c->rx + doff, dlen);
    return (int)dlen;
}

int smb2_write(struct smb2_conn *c, const uint8_t fid[16], uint64_t off,
               const void *buf, uint32_t len)
{
    uint8_t *b = begin(c, CMD_WRITE);
    const uint8_t *a;

    if (len > c->max_write) len = c->max_write;
    put16(b, 49);
    put16(b + 2, HDR + 48);
    put32(b + 4, len);
    put64(b + 8, off);
    copy(b + 16, fid, 16);
    put32(b + 32, 0);
    put32(b + 36, 0);
    put16(b + 40, 0);
    put16(b + 42, 0);
    put32(b + 44, 0);
    copy(b + 48, buf, len);
    if (transact(c, 48 + len) != NT_SUCCESS || !(a = answer(c, 16)))
        return -1;
    return (int)get32(a + 4);
}

int smb2_query_dir(struct smb2_conn *c, const uint8_t fid[16], int restart,
                   void *buf, uint32_t max)
{
    uint8_t *b = begin(c, CMD_QUERY_DIRECTORY);
    const uint8_t *a;
    uint32_t st, off, len;

    if (max > c->max_read) max = c->max_read;
    put16(b, 33);
    b[2] = 0x03;                            /* FileBothDirectoryInformation */
    b[3] = restart ? 0x01 : 0;
    put32(b + 4, 0);
    copy(b + 8, fid, 16);
    put16(b + 24, HDR + 32);
    put16(b + 26, 2);
    put32(b + 28, max);
    b[32] = '*';
    b[33] = 0;
    st = transact(c, 34);
    if (st == NT_NO_MORE_FILES) return 0;
    if (st != NT_SUCCESS || !(a = answer(c, 8))) return -1;
    off = get16(a + 2);
    len = get32(a + 4);
    if (len > max || off + len > c->rxlen) return -1;
    copy(buf, c->rx + off, len);
    return (int)len;
}

int smb2_set_info(struct smb2_conn *c, const uint8_t fid[16], int cls,
                  const void *data, uint32_t len)
{
    uint8_t *b = begin(c, CMD_SET_INFO);

    if (len > 1024) return -1;
    put16(b, 33);
    b[2] = 1;                               /* SMB2_0_INFO_FILE */
    b[3] = (uint8_t)cls;
    put32(b + 4, len);
    put16(b + 8, HDR + 32);
    put16(b + 10, 0);
    put32(b + 12, 0);
    copy(b + 16, fid, 16);
    copy(b + 32, data, len);
    return transact(c, 32 + len) == NT_SUCCESS ? 0 : -1;
}

int smb2_query_fs(struct smb2_conn *c, const uint8_t fid[16], int cls,
                  void *buf, uint32_t max)
{
    uint8_t *b = begin(c, CMD_QUERY_INFO);
    const uint8_t *a;
    uint32_t st, off, len;

    put16(b, 41);
    b[2] = 2;                               /* SMB2_0_INFO_FILESYSTEM */
    b[3] = (uint8_t)cls;
    put32(b + 4, max);
    put16(b + 8, 0);
    put16(b + 10, 0);
    put32(b + 12, 0);
    put32(b + 16, 0);
    put32(b + 20, 0);
    copy(b + 24, fid, 16);
    b[40] = 0;
    st = transact(c, 41);
    if ((st != NT_SUCCESS && st != NT_BUFFER_OVERFLOW)
        || !(a = answer(c, 8)))
        return -1;
    off = get16(a + 2);
    len = get32(a + 4);
    if (len > max || off + len > c->rxlen) return -1;
    copy(buf, c->rx + off, len);
    return (int)len;
}
