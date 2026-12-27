/*
 * ntlm.c - NTLMv2 inside SPNEGO, milestone 42.
 *
 * A machine that is not in a domain proves who it is to a Windows file
 * server, or to Samba, with NTLMv2: the server sends eight random bytes,
 * the client answers with an HMAC-MD5 over them keyed by a hash of its
 * password, and both ends then hold a session key nobody sent. SMB 2 and
 * 3 carry the exchange inside SPNEGO, which is a small DER envelope
 * saying which mechanism is in use.
 *
 * Written from Microsoft's published protocol documents, MS-NLMP and
 * RFC 4178, and checked two ways: at boot against MS-NLMP 4.2.4's own
 * worked example, and end to end by a Samba server accepting the answer,
 * which is the check that says it is NTLM rather than something that
 * agrees with itself.
 *
 * What is NOT here, each a decision: NTLMv1 and LM, which a server since
 * Windows Vista refuses and which give the password away; the MIC and
 * SPNEGO's mechListMIC, which a server asks for only of a client that
 * offered them; Kerberos, which needs a domain.
 */

#include "ntlm.h"
#include "crypto.h"
#include "rtc.h"
#include "serial.h"

#define NTLMSSP_NEGOTIATE_UNICODE        0x00000001u
#define NTLMSSP_REQUEST_TARGET           0x00000004u
#define NTLMSSP_NEGOTIATE_SIGN           0x00000010u
#define NTLMSSP_NEGOTIATE_NTLM           0x00000200u
#define NTLMSSP_NEGOTIATE_ALWAYS_SIGN    0x00008000u
#define NTLMSSP_NEGOTIATE_EXTENDED_SS    0x00080000u
#define NTLMSSP_NEGOTIATE_TARGET_INFO    0x00800000u
#define NTLMSSP_NEGOTIATE_128            0x20000000u
#define NTLMSSP_NEGOTIATE_KEY_EXCH       0x40000000u
#define NTLMSSP_NEGOTIATE_56             0x80000000u

#define OUR_FLAGS (NTLMSSP_NEGOTIATE_UNICODE | NTLMSSP_REQUEST_TARGET | \
                   NTLMSSP_NEGOTIATE_SIGN | NTLMSSP_NEGOTIATE_NTLM | \
                   NTLMSSP_NEGOTIATE_ALWAYS_SIGN | \
                   NTLMSSP_NEGOTIATE_EXTENDED_SS | \
                   NTLMSSP_NEGOTIATE_TARGET_INFO | NTLMSSP_NEGOTIATE_128 | \
                   NTLMSSP_NEGOTIATE_KEY_EXCH | NTLMSSP_NEGOTIATE_56)

#define AV_EOL            0
#define AV_NB_COMPUTER    1
#define AV_TIMESTAMP      7

/* The largest target information answered. A Windows server sends about
   two hundred bytes; HMAC-MD5 here refuses past a kilobyte in all. */
#define TI_MAX            800

static const uint8_t g_sig[8] = { 'N', 'T', 'L', 'M', 'S', 'S', 'P', 0 };

/* 1.3.6.1.5.5.2, SPNEGO; 1.3.6.1.4.1.311.2.2.10, NTLMSSP. */
static const uint8_t g_oid_spnego[] = { 0x06, 0x06, 0x2b, 0x06, 0x01, 0x05,
                                        0x05, 0x02 };
static const uint8_t g_oid_ntlm[] = { 0x06, 0x0a, 0x2b, 0x06, 0x01, 0x04,
                                      0x01, 0x82, 0x37, 0x02, 0x02, 0x0a };

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint32_t get16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }

static uint32_t get32(const uint8_t *p)
{
    return get16(p) | get16(p + 2) << 16;
}

static void copy(uint8_t *d, const uint8_t *s, uint32_t n)
{
    while (n--) *d++ = *s++;
}

/* A Windows-1252 string as UTF-16LE, upper-cased when asked: NTLM keys
   the hash with the user name in capitals and the domain as typed. */
static uint32_t utf16(const char *s, int upper, uint8_t *out, uint32_t max)
{
    static const uint16_t hi[32] = {    /* 0x80-0x9F, Windows-1252 */
        0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
        0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
        0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
        0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178,
    };
    uint32_t n = 0;

    for (; *s && n + 2 <= max; s++) {
        uint32_t c = (unsigned char)*s;

        if (c >= 0x80 && c < 0xA0) c = hi[c - 0x80];
        if (upper) {
            if (c >= 'a' && c <= 'z') c -= 32;
            else if (c >= 0xE0 && c <= 0xFE && c != 0xF7) c -= 32;
            else if (c == 0x0161 || c == 0x0153 || c == 0x017E) c -= 1;
            else if (c == 0xFF) c = 0x0178;
        }
        out[n++] = (uint8_t)c;
        out[n++] = (uint8_t)(c >> 8);
    }
    return n;
}

/* ---- DER, as little of it as SPNEGO needs -------------------------- */

static int der_len(uint8_t *out, uint32_t len)
{
    if (len < 0x80) { out[0] = (uint8_t)len; return 1; }
    if (len < 0x100) { out[0] = 0x81; out[1] = (uint8_t)len; return 2; }
    out[0] = 0x82; out[1] = (uint8_t)(len >> 8); out[2] = (uint8_t)len;
    return 3;
}

/*
 * A DER builder that works back to front: each layer is pushed in front
 * of what is already there, so wrapping is a prefix and nothing has to
 * move. Everything from `at` to `end` is the value built so far.
 */
struct back { uint8_t *b; uint32_t at, end; int bad; };

static void bpush(struct back *k, const uint8_t *d, uint32_t n)
{
    if (k->bad || n > k->at) { k->bad = 1; return; }
    k->at -= n;
    copy(k->b + k->at, d, n);
}

static void bwrap(struct back *k, uint8_t tag)
{
    uint8_t h[4];
    int hl = der_len(h + 1, k->end - k->at);

    h[0] = tag;
    bpush(k, h, (uint32_t)hl + 1);
}

/* The value built, moved to the front of the buffer; its length. */
static int bdone(struct back *k)
{
    uint32_t n = k->end - k->at;

    if (k->bad) return -1;
    copy(k->b, k->b + k->at, n);
    return (int)n;
}

/* A tag and its length at P, within END; the content's start and size. */
static int der_read(const uint8_t *p, const uint8_t *end, uint8_t *tag,
                    const uint8_t **body, uint32_t *len)
{
    uint32_t n;

    if (end - p < 2) return -1;
    *tag = p[0];
    n = p[1];
    p += 2;
    if (n & 0x80) {
        int k = (int)(n & 0x7F);

        if (k < 1 || k > 3 || end - p < k) return -1;
        n = 0;
        while (k--) n = n << 8 | *p++;
    }
    if ((uint32_t)(end - p) < n) return -1;
    *body = p;
    *len = n;
    return 0;
}

void ntlm_hash(const char *password, uint8_t out[16])
{
    uint8_t pw[256];
    uint32_t i, n = utf16(password, 0, pw, sizeof pw);

    md4_hash(pw, n, out);
    for (i = 0; i < sizeof pw; i++) pw[i] = 0;
}

/* ---- The two client messages ---------------------------------------- */

int ntlm_first(struct ntlm *n, uint8_t *out, int max)
{
    static const uint8_t mech_hdr[4] = { 0xa0, 0x0e, 0x30, 0x0c };
    uint8_t neg[32];
    struct back k;

    (void)n;
    copy(neg, g_sig, 8);
    put32(neg + 8, 1);
    put32(neg + 12, OUR_FLAGS);
    put32(neg + 16, 0); put32(neg + 20, 0);   /* domain: none */
    put32(neg + 24, 0); put32(neg + 28, 0);   /* workstation: none */

    k.b = out; k.at = k.end = (uint32_t)max; k.bad = max < 0;
    bpush(&k, neg, 32);                       /* mechToken [2] OCTET */
    bwrap(&k, 0x04);
    bwrap(&k, 0xa2);
    bpush(&k, g_oid_ntlm, sizeof g_oid_ntlm); /* mechTypes [0] SEQ { } */
    bpush(&k, mech_hdr, 4);
    bwrap(&k, 0x30);                          /* NegTokenInit */
    bwrap(&k, 0xa0);
    bpush(&k, g_oid_spnego, sizeof g_oid_spnego);
    bwrap(&k, 0x60);                          /* [APPLICATION 0] */
    return bdone(&k);
}

/* The CHALLENGE inside the server's token: SPNEGO's responseToken, or a
   bare one from a server that answered without the envelope. */
static const uint8_t *find_challenge(const uint8_t *in, int inlen,
                                     uint32_t *clen)
{
    const uint8_t *p = in, *end = in + inlen, *body, *e2;
    uint8_t tag;
    uint32_t len;

    if (inlen >= 8 && in[0] == 'N' && in[1] == 'T') {
        *clen = (uint32_t)inlen;
        return in;
    }
    if (der_read(p, end, &tag, &body, &len) || tag != 0xa1) return NULL;
    if (der_read(body, body + len, &tag, &body, &len) || tag != 0x30)
        return NULL;
    for (p = body, e2 = body + len; p < e2; p = body + len) {
        if (der_read(p, e2, &tag, &body, &len)) return NULL;
        if (tag == 0xa2) {
            const uint8_t *t;
            uint32_t tl;

            if (der_read(body, body + len, &tag, &t, &tl) || tag != 0x04)
                return NULL;
            *clen = tl;
            return t;
        }
    }
    return NULL;
}

int ntlm_rejected(const uint8_t *in, int inlen)
{
    const uint8_t *p, *end = in + inlen, *body, *e2;
    uint8_t tag;
    uint32_t len;

    if (inlen < 2 || der_read(in, end, &tag, &body, &len) || tag != 0xa1)
        return 0;
    if (der_read(body, body + len, &tag, &body, &len) || tag != 0x30)
        return 0;
    for (p = body, e2 = body + len; p < e2; p = body + len) {
        if (der_read(p, e2, &tag, &body, &len)) return 0;
        if (tag == 0xa0) {                     /* negState */
            const uint8_t *v;
            uint32_t vl;

            if (der_read(body, body + len, &tag, &v, &vl) || tag != 0x0a
                || vl != 1)
                return 0;
            return v[0] == 2;                  /* reject */
        }
    }
    return 0;
}

/* The names in an AV pair list, for messages; and the timestamp. */
static int av_find(const uint8_t *ti, uint32_t tl, uint32_t id,
                   const uint8_t **v, uint32_t *vl)
{
    uint32_t at = 0;

    while (at + 4 <= tl) {
        uint32_t a = get16(ti + at), l = get16(ti + at + 2);

        if (a == AV_EOL || at + 4 + l > tl) break;
        if (a == id) { *v = ti + at + 4; *vl = l; return 0; }
        at += 4 + l;
    }
    return -1;
}

int ntlm_second(struct ntlm *n, const uint8_t *in, int inlen,
                uint8_t *out, int max)
{
    static uint8_t blob[28 + TI_MAX + 4], msg[1600];
    const uint8_t *c, *ti, *v;
    uint32_t clen, flags, tl, tlo, bl, i, vl, ul, dl, at;
    uint8_t pw[256], ud[256], nt[16], rk[16], proof[16], base[16];
    uint8_t ekey[16], uname[128], dname[128];
    uint64_t ft;

    c = find_challenge(in, inlen, &clen);
    if (!c || clen < 48 || get32(c + 8) != 2) return -1;
    for (i = 0; i < 8; i++) if (c[i] != g_sig[i]) return -1;
    flags = get32(c + 20);
    tl = get16(c + 40);
    tlo = get32(c + 44);
    if (tlo > clen || tl > clen - tlo || tl > TI_MAX) return -2;
    ti = c + tlo;

    n->server[0] = 0;
    if (av_find(ti, tl, AV_NB_COMPUTER, &v, &vl) == 0) {
        for (i = 0; i < vl / 2 && i < sizeof n->server - 1; i++)
            n->server[i] = v[2 * i + 1] ? '?' : (char)v[2 * i];
        n->server[i] = 0;
    }

    /* NTOWFv2: HMAC-MD5 keyed by the NT hash, over the user in capitals
       and the domain as typed. */
    if (n->have_hash) copy(nt, n->nt_hash, 16);
    else md4_hash(pw, utf16(n->password, 0, pw, sizeof pw), nt);
    ul = utf16(n->user, 1, ud, sizeof ud);
    dl = utf16(n->domain, 0, ud + ul, (uint32_t)sizeof ud - ul);
    hmac_md5(nt, 16, ud, ul + dl, rk);
    for (i = 0; i < sizeof pw; i++) pw[i] = 0;
    for (i = 0; i < 16; i++) nt[i] = 0;

    /* The blob: version, the time, our challenge, and the server's own
       target information returned to it unchanged. */
    if (n->fixed) ft = n->filetime;
    else if (av_find(ti, tl, AV_TIMESTAMP, &v, &vl) == 0 && vl == 8)
        ft = (uint64_t)get32(v) | (uint64_t)get32(v + 4) << 32;
    else
        ft = (uint64_t)rtc_unix_time() * 10000000ull + 116444736000000000ull;
    if (!n->fixed) {
        crypto_random(n->client_challenge, 8);
        crypto_random(n->exported_key, 16);
    }
    bl = 0;
    blob[bl++] = 1; blob[bl++] = 1;
    for (i = 0; i < 6; i++) blob[bl++] = 0;
    for (i = 0; i < 8; i++) blob[bl++] = (uint8_t)(ft >> (8 * i));
    copy(blob + bl, n->client_challenge, 8); bl += 8;
    for (i = 0; i < 4; i++) blob[bl++] = 0;
    copy(blob + bl, ti, tl); bl += tl;
    for (i = 0; i < 4; i++) blob[bl++] = 0;

    hmac_md5_2(rk, 16, c + 24, 8, blob, bl, proof);
    hmac_md5(rk, 16, proof, 16, base);

    /* The key: the one both ends derived, or one of ours handed over
       under it when the server agreed to an exchange. */
    if (flags & NTLMSSP_NEGOTIATE_KEY_EXCH) {
        rc4(base, 16, n->exported_key, ekey, 16);
        copy(n->session_key, n->exported_key, 16);
    } else {
        copy(n->session_key, base, 16);
    }

    /* AUTHENTICATE: a 64-byte header, then the payload. The LM response
       is 24 zeros, which is what MS-NLMP asks of a client answering a
       challenge that carried the time. */
    at = 64;
    copy(msg, g_sig, 8);
    put32(msg + 8, 3);
    for (i = 0; i < 24; i++) msg[at + i] = 0;
    put16(msg + 12, 24); put16(msg + 14, 24); put32(msg + 16, at);
    at += 24;
    if (at + 16 + bl > sizeof msg) return -2;
    copy(msg + at, proof, 16);
    copy(msg + at + 16, blob, bl);
    put16(msg + 20, 16 + bl); put16(msg + 22, 16 + bl); put32(msg + 24, at);
    at += 16 + bl;
    dl = utf16(n->domain, 0, dname, sizeof dname);
    ul = utf16(n->user, 0, uname, sizeof uname);
    copy(msg + at, dname, dl);
    put16(msg + 28, dl); put16(msg + 30, dl); put32(msg + 32, at);
    at += dl;
    copy(msg + at, uname, ul);
    put16(msg + 36, ul); put16(msg + 38, ul); put32(msg + 40, at);
    at += ul;
    put16(msg + 44, 0); put16(msg + 46, 0); put32(msg + 48, at);
    if (flags & NTLMSSP_NEGOTIATE_KEY_EXCH) {
        copy(msg + at, ekey, 16);
        put16(msg + 52, 16); put16(msg + 54, 16); put32(msg + 56, at);
        at += 16;
    } else {
        put16(msg + 52, 0); put16(msg + 54, 0); put32(msg + 56, at);
    }
    put32(msg + 60, flags & OUR_FLAGS);

    /* NegTokenResp { responseToken [2] OCTET STRING } */
    {
        struct back k;

        k.b = out; k.at = k.end = (uint32_t)max; k.bad = max < 0;
        bpush(&k, msg, at);
        bwrap(&k, 0x04);
        bwrap(&k, 0xa2);
        bwrap(&k, 0x30);
        bwrap(&k, 0xa1);
        return bdone(&k) < 0 ? -2 : (int)(k.end - k.at);
    }
}

/* ------------------------------------------------------------------ */

/*
 * MS-NLMP 4.2.4's worked example, answered: user "User", domain
 * "Domain", password "Password", the server challenge 0123456789abcdef,
 * our challenge aa..aa, the time zero, and a random session key of 55s.
 * The proof inside the answer must be the document's, and so must the
 * session key RC4 hands over - which OpenSSL computed on the host from
 * the document's base key. And the wrapping: the answer has to be found
 * again by the same reader a server's token is.
 */
void ntlm_selftest(void)
{
    static uint8_t chal[128], out[1024];
    static const uint8_t ti[36] = {
        0x02, 0x00, 0x0c, 0x00, 'D', 0, 'o', 0, 'm', 0, 'a', 0, 'i', 0,
        'n', 0, 0x01, 0x00, 0x0c, 0x00, 'S', 0, 'e', 0, 'r', 0, 'v', 0,
        'e', 0, 'r', 0, 0, 0, 0, 0,
    };
    static const uint8_t want_proof[16] = {
        0x68, 0xcd, 0x0a, 0xb8, 0x51, 0xe5, 0x1c, 0x96,
        0xaa, 0xbc, 0x92, 0x7b, 0xeb, 0xef, 0x6a, 0x1c,
    };
    static const uint8_t want_ekey[16] = {
        0xc5, 0xda, 0xd2, 0x54, 0x4f, 0xc9, 0x79, 0x90,
        0x94, 0xce, 0x1c, 0xe9, 0x0b, 0xc9, 0xd0, 0x3e,
    };
    struct ntlm n;
    const uint8_t *a;
    uint32_t alen, i, k, ok = 0;
    int len;

    for (i = 0; i < sizeof n; i++) ((uint8_t *)&n)[i] = 0;
    copy((uint8_t *)n.user, (const uint8_t *)"User", 5);
    copy((uint8_t *)n.domain, (const uint8_t *)"Domain", 7);
    copy((uint8_t *)n.password, (const uint8_t *)"Password", 9);
    n.fixed = 1;
    for (i = 0; i < 8; i++) n.client_challenge[i] = 0xaa;
    for (i = 0; i < 16; i++) n.exported_key[i] = 0x55;

    /* The first token is SPNEGO and holds a NEGOTIATE. */
    len = ntlm_first(&n, out, sizeof out);
    if (len > 0 && out[0] == 0x60) ok |= 1;

    for (i = 0; i < 8; i++) chal[i] = g_sig[i];
    put32(chal + 8, 2);
    put16(chal + 12, 0); put16(chal + 14, 0); put32(chal + 16, 48);
    put32(chal + 20, OUR_FLAGS);
    for (i = 0; i < 8; i++) chal[24 + i] = (uint8_t)(0x01 + 0x22 * i);
    for (i = 0; i < 8; i++) chal[32 + i] = 0;
    put16(chal + 40, sizeof ti); put16(chal + 42, sizeof ti);
    put32(chal + 44, 48);
    copy(chal + 48, ti, sizeof ti);

    len = ntlm_second(&n, chal, 48 + sizeof ti, out, sizeof out);
    a = len > 0 ? find_challenge(out, len, &alen) : NULL;
    if (a && alen >= 64 && get32(a + 8) == 3) ok |= 2;
    if (a) {
        k = get32(a + 24);
        if (k + 16 <= alen) {
            for (i = 0; i < 16 && a[k + i] == want_proof[i]; i++) ;
            if (i == 16) ok |= 4;
        }
        k = get32(a + 56);
        if (get16(a + 52) == 16 && k + 16 <= alen) {
            for (i = 0; i < 16 && a[k + i] == want_ekey[i]; i++) ;
            if (i == 16) ok |= 8;
        }
    }
    for (i = 0; i < 16 && n.session_key[i] == 0x55; i++) ;
    if (i == 16) ok |= 16;
    if (n.server[0] == 'S' && n.server[5] == 'r' && !n.server[6]) ok |= 32;

    kprintf("ntlm: selftest %s, %u of 63\n", ok == 63 ? "OK" : "WRONG", ok);
}
