/*
 * tls.c - TLS 1.3, client side. RFC 8446.
 *
 * The shape of the thing, because the specification does not present it
 * in the order it happens:
 *
 *   -> ClientHello                    in the clear
 *   <- ServerHello                    in the clear
 *      ... both sides now have the shared secret, and everything after
 *          this point is encrypted under keys derived from it ...
 *   <- EncryptedExtensions
 *   <- Certificate
 *   <- CertificateVerify              proves they hold the leaf's key
 *   <- Finished                       proves they derived the same keys
 *   -> Finished
 *      ... application data, under a second set of keys ...
 *
 * THE TRANSCRIPT IS THE SPINE. Almost every secret is derived from a
 * running hash of every handshake message seen so far, in order, as
 * they appeared on the wire. Both Finished messages are checks that the
 * two sides hashed the same thing, which is what makes tampering with
 * any earlier message fatal rather than silent. Getting one byte into
 * or out of that hash produces a handshake that fails at the very last
 * step with no indication of which message was wrong, so every place
 * the transcript is updated is marked below.
 *
 * WHAT MAKES THIS SECURE IS THE CERTIFICATE, NOT THE ENCRYPTION. The
 * key exchange gives a channel nobody can read. It says nothing at all
 * about who is at the other end - an attacker in the middle negotiates
 * exactly as well as the real server does. The only thing that
 * distinguishes them is the signature in CertificateVerify chaining to
 * a root we already trusted, so cert_verify_chain failing has to end
 * the connection. It does, and there is no way to ask it not to.
 */

#include "tls.h"
#include "net.h"
#include "crypto.h"
#include "x509.h"
#include "timer.h"
#include "rtc.h"
#include "serial.h"

#define TLS_CONNS        2
#define REC_MAX      16640      /* 2^14 plus the expansion a record may add */
#define HS_MAX       16384      /* a certificate chain, reassembled */

/* Record types. */
#define REC_CHANGE_CIPHER  20
#define REC_ALERT          21
#define REC_HANDSHAKE      22
#define REC_APPDATA        23

/* Handshake types. */
#define HS_CLIENT_HELLO     1
#define HS_SERVER_HELLO     2
#define HS_NEW_TICKET       4
#define HS_ENCRYPTED_EXT    8
#define HS_CERTIFICATE     11
#define HS_CERT_VERIFY     15
#define HS_FINISHED        20

#define EXT_SERVER_NAME         0
#define EXT_SUPPORTED_GROUPS   10
#define EXT_SIG_ALGS           13
#define EXT_SUPPORTED_VERSIONS 43
#define EXT_KEY_SHARE          51

#define GROUP_X25519       0x001D
#define SUITE_AES128_GCM   0x1301
#define SIG_RSA_PSS_SHA256 0x0804

struct tls {
    int      in_use;
    int      handle;
    int      tcp;
    int      failed;

    uint8_t  priv[32];
    uint8_t  pub[32];
    uint8_t  client_random[32];
    uint8_t  session_id[32];

    struct sha256 transcript;

    uint8_t  hs_secret[SHA256_LEN];
    uint8_t  master[SHA256_LEN];
    uint8_t  c_hs[SHA256_LEN], s_hs[SHA256_LEN];
    uint8_t  c_ap[SHA256_LEN], s_ap[SHA256_LEN];

    struct aes_gcm rx_aead, tx_aead;
    uint8_t  rx_iv[12], tx_iv[12];
    uint64_t rx_seq, tx_seq;
    int      rx_on, tx_on;

    /* One record in, one record out. */
    uint8_t  rec[REC_MAX];
    uint32_t reclen;
    uint8_t  rectype;

    /* Handshake messages, reassembled across records. */
    uint8_t  hs[HS_MAX];
    uint32_t hslen, hsat;

    /* Decrypted application data waiting for the reader. */
    uint8_t  app[REC_MAX];
    uint32_t applen, appat;

    int      peer_closed;
};

static struct tls g_tls[TLS_CONNS];
static int        g_next_handle = 1;
static const char *g_error = "no error";

const char *tls_error(void) { return g_error; }

static int fail(struct tls *t, const char *why)
{
    if (t) t->failed = 1;
    g_error = why;
    return -1;
}

/* ------------------------------------------------------------------ */

static void put8(uint8_t *p, uint32_t *at, uint8_t v)  { p[(*at)++] = v; }

static void put16(uint8_t *p, uint32_t *at, uint16_t v)
{
    p[(*at)++] = (uint8_t)(v >> 8);
    p[(*at)++] = (uint8_t)v;
}

static void putbuf(uint8_t *p, uint32_t *at, const void *src, uint32_t n)
{
    const uint8_t *s = (const uint8_t *)src;
    uint32_t i;

    for (i = 0; i < n; i++) p[(*at)++] = s[i];
}

static uint16_t get16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }

static uint32_t get24(const uint8_t *p)
{
    return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
}

static uint32_t cstr_len(const char *s)
{
    uint32_t n = 0;
    while (s[n]) n++;
    return n;
}

/* ------------------------------------------------------------------ */

/*
 * Everything the transcript sees goes through here, so that the one
 * thing that must never be got wrong happens in one place.
 */
static void transcript(struct tls *t, const void *p, uint32_t n)
{
    sha256_update(&t->transcript, p, n);
}

/*
 * The transcript hash AS OF NOW, without ending the transcript - taken
 * five separate times during a handshake, each at a different message,
 * and each one wrong if taken a message early or late. sha256_final
 * consumes the state, so this works on a copy; the copy is field by
 * field because a struct assignment of a hundred bytes is a call to a
 * memcpy this kernel does not have.
 */
static void transcript_now(struct tls *t, uint8_t out[SHA256_LEN])
{
    struct sha256 copy;
    uint32_t i;

    for (i = 0; i < 8; i++) copy.h[i] = t->transcript.h[i];
    for (i = 0; i < SHA256_BLOCK; i++) copy.buf[i] = t->transcript.buf[i];
    copy.used  = t->transcript.used;
    copy.total = t->transcript.total;

    sha256_final(&copy, out);
}

/* ------------------------------------------------------------------ */

static int read_full(struct tls *t, uint8_t *p, uint32_t n, uint32_t timeout)
{
    uint32_t got = 0;

    while (got < n) {
        int r = tcp_recv(t->tcp, p + got, n - got, timeout);

        if (r == 0) return fail(t, "the peer closed mid-record");
        if (r < 0)  return fail(t, "the connection failed mid-record");
        got += (uint32_t)r;
    }

    return 0;
}

/*
 * The nonce is the static IV with the sequence number exclusive-ored
 * into its tail - not appended, and not the sequence number alone. Each
 * direction counts separately and both reset to zero every time the
 * keys change, which is why rx_seq and tx_seq are cleared wherever a
 * key is installed.
 */
static void nonce_for(const uint8_t iv[12], uint64_t seq, uint8_t out[12])
{
    int i;

    for (i = 0; i < 12; i++) out[i] = iv[i];
    for (i = 0; i < 8; i++) out[11 - i] ^= (uint8_t)(seq >> (i * 8));
}

/*
 * One record in. On return t->rec holds the payload and t->rectype the
 * REAL content type - which, once encryption is on, is not the type in
 * the record header: that always says application_data, so that a
 * middlebox watching the outside of the connection learns nothing about
 * what stage the handshake is at.
 */
static int record_read(struct tls *t, uint32_t timeout)
{
    uint8_t hdr[5];
    uint32_t len;

    for (;;) {
        if (read_full(t, hdr, 5, timeout) != 0) return -1;

        len = get16(hdr + 3);
        if (len > REC_MAX) return fail(t, "a record longer than the maximum");
        if (read_full(t, t->rec, len, timeout) != 0) return -1;

        t->reclen  = len;
        t->rectype = hdr[0];

        /*
         * A ChangeCipherSpec means nothing in 1.3 and is sent only so
         * that middleboxes expecting 1.2 see what they expect. It must
         * be dropped without being hashed into the transcript.
         */
        if (t->rectype == REC_CHANGE_CIPHER) continue;

        if (t->rx_on && t->rectype == REC_APPDATA) {
            uint8_t nonce[12];

            if (len < 17) return fail(t, "an encrypted record with no room "
                                         "for its tag");
            len -= 16;

            nonce_for(t->rx_iv, t->rx_seq, nonce);
            if (aes_gcm_open(&t->rx_aead, nonce, hdr, 5, t->rec, len,
                             t->rec, t->rec + len) != 0)
                return fail(t, "a record failed its authentication tag");
            t->rx_seq++;

            /*
             * The real type is the last non-zero byte: the padding is
             * zeroes and the type sits just before it. A record that is
             * all zeroes has no type and is a protocol error rather
             * than an empty one.
             */
            while (len && t->rec[len - 1] == 0) len--;
            if (!len) return fail(t, "an encrypted record with no content "
                                     "type");
            t->rectype = t->rec[--len];
            t->reclen  = len;
        }

        if (t->rectype == REC_ALERT) {
            if (t->reclen >= 2) {
                /* 0 is close_notify at warning level, which is the
                   ordinary end of a stream rather than a failure. */
                if (t->rec[1] == 0) {
                    t->peer_closed = 1;
                    return 0;
                }
                kprintf("tls: alert level %u description %u\n",
                        t->rec[0], t->rec[1]);
            }
            return fail(t, "the peer sent a fatal alert");
        }

        return 0;
    }
}

/*
 * Static, not automatic. A record is sixteen kilobytes and a kernel
 * thread's stack is eight, so two of these as locals is not a tight fit
 * - it is a silent walk off the end of the stack into whatever is
 * below. The cost is that one record may be in flight at a time, which
 * is true anyway because tls_send is synchronous.
 */
static uint8_t g_out[REC_MAX + 5];
static uint8_t g_inner[REC_MAX];

static int record_write(struct tls *t, uint8_t type, const void *data,
                        uint32_t len, uint32_t timeout)
{
    uint8_t *out = g_out;
    uint32_t at = 0;
    int r;

    if (!t->tx_on) {
        if (len > REC_MAX) return fail(t, "a record too long to send");
        put8(out, &at, type);
        put16(out, &at, 0x0303);
        put16(out, &at, (uint16_t)len);
        putbuf(out, &at, data, len);
    } else {
        uint8_t nonce[12];
        uint8_t *inner = g_inner;
        uint32_t ilen = len + 1;

        if (ilen + 16 > REC_MAX) return fail(t, "a record too long to send");

        {
            uint32_t k = 0;

            putbuf(inner, &k, data, len);
            put8(inner, &k, type);                  /* the real type, inside */
        }

        /* The header has to exist before the encryption, because it is
           the associated data the tag covers. */
        put8(out, &at, REC_APPDATA);
        put16(out, &at, 0x0303);
        put16(out, &at, (uint16_t)(ilen + 16));

        nonce_for(t->tx_iv, t->tx_seq, nonce);
        aes_gcm_seal(&t->tx_aead, nonce, out, 5, inner, ilen,
                     out + 5, out + 5 + ilen);
        t->tx_seq++;
        at += ilen + 16;
    }

    r = tcp_send(t->tcp, out, at, timeout);
    if (r != (int)at) return fail(t, "could not send a record");
    return 0;
}

/* ------------------------------------------------------------------ */

/*
 * The next handshake message, reassembled: one record can hold several
 * messages and one message can span several records, and both happen in
 * practice - a certificate chain is routinely larger than a record.
 */
static int hs_next(struct tls *t, uint8_t *type, const uint8_t **body,
                   uint32_t *len, uint32_t timeout)
{
    for (;;) {
        if (t->hslen - t->hsat >= 4) {
            const uint8_t *p = t->hs + t->hsat;
            uint32_t n = get24(p + 1);

            if (t->hslen - t->hsat >= 4 + n) {
                *type = p[0];
                *body = p + 4;
                *len  = n;

                /* The transcript covers the message INCLUDING its four
                   byte header, and excluding anything the record layer
                   wrapped round it. */
                transcript(t, p, 4 + n);
                t->hsat += 4 + n;
                return 0;
            }
        }

        /* Compact what is left, then read more. */
        if (t->hsat) {
            uint32_t i, left = t->hslen - t->hsat;

            for (i = 0; i < left; i++) t->hs[i] = t->hs[t->hsat + i];
            t->hslen = left;
            t->hsat = 0;
        }

        if (record_read(t, timeout) != 0) return -1;
        if (t->peer_closed) return fail(t, "the peer closed mid-handshake");
        if (t->rectype != REC_HANDSHAKE)
            return fail(t, "expected a handshake message");
        if (t->hslen + t->reclen > HS_MAX)
            return fail(t, "a handshake message larger than the buffer");

        {
            uint32_t i;

            for (i = 0; i < t->reclen; i++) t->hs[t->hslen + i] = t->rec[i];
            t->hslen += t->reclen;
        }
    }
}

/* ------------------------------------------------------------------ */

static void install_keys(struct aes_gcm *aead, uint8_t iv[12],
                         const uint8_t secret[SHA256_LEN])
{
    uint8_t key[16];

    hkdf_expand_label(secret, "key", NULL, 0, key, 16);
    hkdf_expand_label(secret, "iv",  NULL, 0, iv, 12);
    aes_gcm_init(aead, key, 16);
}

/*
 * The key schedule, RFC 8446 section 7.1. Every arrow in that diagram
 * is one of these two calls, and the empty-string hash appears because
 * Derive-Secret with no messages still hashes something.
 */
static void key_schedule(struct tls *t, const uint8_t shared[32])
{
    uint8_t zeros[SHA256_LEN];
    uint8_t early[SHA256_LEN], derived[SHA256_LEN];
    uint8_t empty_hash[SHA256_LEN];
    uint8_t hello_hash[SHA256_LEN];
    int i;

    for (i = 0; i < SHA256_LEN; i++) zeros[i] = 0;
    sha256_hash(NULL, 0, empty_hash);

    hkdf_extract(NULL, 0, zeros, SHA256_LEN, early);          /* no PSK */
    derive_secret(early, "derived", empty_hash, derived);

    hkdf_extract(derived, SHA256_LEN, shared, 32, t->hs_secret);

    transcript_now(t, hello_hash);                /* ClientHello..ServerHello */
    derive_secret(t->hs_secret, "c hs traffic", hello_hash, t->c_hs);
    derive_secret(t->hs_secret, "s hs traffic", hello_hash, t->s_hs);

    derive_secret(t->hs_secret, "derived", empty_hash, derived);
    hkdf_extract(derived, SHA256_LEN, zeros, SHA256_LEN, t->master);
}

/* ------------------------------------------------------------------ */

static int send_client_hello(struct tls *t, const char *host, uint32_t timeout)
{
    uint8_t msg[512];
    uint32_t at = 0, body, ext, len;
    uint32_t hlen = cstr_len(host);

    put8(msg, &at, HS_CLIENT_HELLO);
    at += 3;                                    /* length, filled in below */
    body = at;

    put16(msg, &at, 0x0303);                    /* the version 1.3 pretends */
    putbuf(msg, &at, t->client_random, 32);

    /*
     * A session id that means nothing. 1.3 has no session ids; sending
     * 32 random bytes and having the server echo them is what makes the
     * exchange look enough like 1.2 for middleboxes to leave it alone.
     */
    put8(msg, &at, 32);
    putbuf(msg, &at, t->session_id, 32);

    put16(msg, &at, 2);                         /* cipher suites, in bytes */
    put16(msg, &at, SUITE_AES128_GCM);

    put8(msg, &at, 1);                          /* compression methods */
    put8(msg, &at, 0);

    at += 2;                                    /* extensions length */
    ext = at;

    /* Server name. Every CDN needs it to know which certificate to
       send, so without it a shared host answers with the wrong one. */
    put16(msg, &at, EXT_SERVER_NAME);
    put16(msg, &at, (uint16_t)(hlen + 5));
    put16(msg, &at, (uint16_t)(hlen + 3));
    put8(msg, &at, 0);                          /* host_name */
    put16(msg, &at, (uint16_t)hlen);
    putbuf(msg, &at, host, hlen);

    put16(msg, &at, EXT_SUPPORTED_GROUPS);
    put16(msg, &at, 4);
    put16(msg, &at, 2);
    put16(msg, &at, GROUP_X25519);

    put16(msg, &at, EXT_SIG_ALGS);
    put16(msg, &at, 4);
    put16(msg, &at, 2);
    put16(msg, &at, SIG_RSA_PSS_SHA256);

    put16(msg, &at, EXT_SUPPORTED_VERSIONS);
    put16(msg, &at, 3);
    put8(msg, &at, 2);
    put16(msg, &at, 0x0304);                    /* and this is the real one */

    /*
     * The key share goes in the very first message, before the server
     * has said anything. That is what removes a round trip from 1.2,
     * and it works because the client guesses the group - a guess that
     * is only ever wrong if the server refuses X25519.
     */
    put16(msg, &at, EXT_KEY_SHARE);
    put16(msg, &at, 38);
    put16(msg, &at, 36);
    put16(msg, &at, GROUP_X25519);
    put16(msg, &at, 32);
    putbuf(msg, &at, t->pub, 32);

    len = at - ext;
    msg[ext - 2] = (uint8_t)(len >> 8);
    msg[ext - 1] = (uint8_t)len;

    len = at - body;
    msg[1] = (uint8_t)(len >> 16);
    msg[2] = (uint8_t)(len >> 8);
    msg[3] = (uint8_t)len;

    transcript(t, msg, at);
    return record_write(t, REC_HANDSHAKE, msg, at, timeout);
}

static int parse_server_hello(struct tls *t, const uint8_t *p, uint32_t len,
                              uint8_t peer_pub[32])
{
    static const uint8_t hrr[32] = {
        0xCF, 0x21, 0xAD, 0x74, 0xE5, 0x9A, 0x61, 0x11,
        0xBE, 0x1D, 0x8C, 0x02, 0x1E, 0x65, 0xB8, 0x91,
        0xC2, 0xA2, 0x11, 0x16, 0x7A, 0xBB, 0x8C, 0x5E,
        0x07, 0x9E, 0x09, 0xE2, 0xC8, 0xA8, 0x33, 0x9C
    };
    uint32_t at = 0, extend;
    int i, same = 1, got_share = 0, got_version = 0;

    if (len < 38) return fail(t, "a ServerHello too short to be one");

    at += 2;                                    /* legacy version */

    /*
     * A HelloRetryRequest is a ServerHello with one specific random
     * value - the hash of a string, chosen so it cannot occur by
     * accident. It means the server wants a different group, and since
     * the only group offered is one every conforming server supports,
     * this is a refusal rather than a negotiation.
     */
    for (i = 0; i < 32; i++) if (p[at + i] != hrr[i]) same = 0;
    if (same) return fail(t, "the server asked for a different group");
    at += 32;

    {
        uint8_t sidlen = p[at++];

        if (sidlen > 32 || at + sidlen > len)
            return fail(t, "a malformed session id echo");
        at += sidlen;
    }

    if (at + 3 > len) return fail(t, "a truncated ServerHello");
    if (get16(p + at) != SUITE_AES128_GCM)
        return fail(t, "the server chose a cipher suite we did not offer");
    at += 2;
    at += 1;                                    /* compression */

    if (at + 2 > len) return fail(t, "a ServerHello with no extensions");
    extend = at + 2 + get16(p + at);
    at += 2;
    if (extend > len) return fail(t, "extensions past the end of the message");

    while (at + 4 <= extend) {
        uint16_t type = get16(p + at);
        uint16_t elen = get16(p + at + 2);
        const uint8_t *e = p + at + 4;

        if (at + 4 + elen > extend) return fail(t, "a truncated extension");

        if (type == EXT_SUPPORTED_VERSIONS) {
            if (elen != 2 || get16(e) != 0x0304)
                return fail(t, "the server did not choose TLS 1.3");
            got_version = 1;
        } else if (type == EXT_KEY_SHARE) {
            if (elen < 4) return fail(t, "a malformed key share");
            if (get16(e) != GROUP_X25519)
                return fail(t, "the server chose a group we did not offer");
            if (get16(e + 2) != 32 || elen != 36)
                return fail(t, "a key share of the wrong length");
            for (i = 0; i < 32; i++) peer_pub[i] = e[4 + i];
            got_share = 1;
        }

        at += 4 + elen;
    }

    /*
     * Without supported_versions this is a 1.2 ServerHello however it
     * looks, and 1.2 is not implemented - which is the right answer
     * rather than a limitation. A client that cannot be talked down to
     * an older protocol cannot be talked down.
     */
    if (!got_version) return fail(t, "no TLS 1.3 in the reply");
    if (!got_share)   return fail(t, "the server sent no key share");
    return 0;
}

/* ------------------------------------------------------------------ */

/*
 * What CertificateVerify signs. Not the transcript directly: a fixed
 * prefix comes first, and it exists so that a signature made by a TLS
 * server can never be mistaken for a signature made in some other
 * protocol that also signs a hash - the sixty-four spaces and the
 * context string are what separate the two universes.
 */
static uint32_t verify_content(uint8_t *out, const uint8_t hash[SHA256_LEN])
{
    static const char ctx[] = "TLS 1.3, server CertificateVerify";
    uint32_t at = 0, i;

    for (i = 0; i < 64; i++) out[at++] = 0x20;
    for (i = 0; i < sizeof(ctx) - 1; i++) out[at++] = (uint8_t)ctx[i];
    out[at++] = 0;
    for (i = 0; i < SHA256_LEN; i++) out[at++] = hash[i];

    return at;
}

static void finished_mac(const uint8_t secret[SHA256_LEN],
                         const uint8_t hash[SHA256_LEN],
                         uint8_t out[SHA256_LEN])
{
    uint8_t fk[SHA256_LEN];

    hkdf_expand_label(secret, "finished", NULL, 0, fk, SHA256_LEN);
    hmac_sha256(fk, SHA256_LEN, hash, SHA256_LEN, out);
}

/* ------------------------------------------------------------------ */

static struct tls *by_handle(int handle)
{
    int i;

    for (i = 0; i < TLS_CONNS; i++)
        if (g_tls[i].in_use && g_tls[i].handle == handle) return &g_tls[i];

    return NULL;
}

static int g_reached;

int tls_reached(void) { return g_reached; }

int tls_connect(uint32_t ip, uint16_t port, const char *host,
                uint32_t timeout_ms)
{
    struct tls *t = NULL;
    uint8_t peer_pub[32], shared[32];
    uint8_t type;
    const uint8_t *body;
    uint32_t len;
    uint8_t cert_hash[SHA256_LEN];      /* ClientHello..Certificate */
    uint8_t cv_hash[SHA256_LEN];        /* ClientHello..CertificateVerify */
    uint8_t fin_hash[SHA256_LEN];       /* ClientHello..server Finished */
    uint8_t mac[SHA256_LEN];
    static struct x509_key leaf;        /* half a kilobyte; not a local */
    int i, got_cert = 0, got_verify = 0;

    g_reached = 0;
    for (i = 0; i < TLS_CONNS; i++)
        if (!g_tls[i].in_use) { t = &g_tls[i]; break; }
    if (!t) return fail(NULL, "no free TLS connection");

    for (i = 0; i < (int)sizeof(*t); i++) ((uint8_t *)t)[i] = 0;
    t->in_use = 1;
    t->handle = g_next_handle++;

    crypto_random(t->priv, 32);
    crypto_random(t->client_random, 32);
    crypto_random(t->session_id, 32);
    x25519_base(t->pub, t->priv);

    sha256_init(&t->transcript);

    t->tcp = tcp_connect(ip, port, timeout_ms);
    if (t->tcp < 0) { t->in_use = 0; return fail(NULL, "no TCP connection"); }
    g_reached = 1;

    if (send_client_hello(t, host, timeout_ms) != 0) goto out;

    /* ---- ServerHello, still in the clear ---- */

    if (hs_next(t, &type, &body, &len, timeout_ms) != 0) goto out;
    if (type != HS_SERVER_HELLO) { fail(t, "expected a ServerHello"); goto out; }
    if (parse_server_hello(t, body, len, peer_pub) != 0) goto out;

    if (x25519(shared, t->priv, peer_pub) != 0) {
        fail(t, "the server's key share is a low-order point");
        goto out;
    }

    key_schedule(t, shared);

    /*
     * From here the connection is encrypted in both directions, under
     * the handshake keys. Note that the transcript used for those keys
     * stopped at ServerHello - everything after it is both hashed into
     * the transcript AND protected by keys derived from where the
     * transcript was before it.
     */
    install_keys(&t->rx_aead, t->rx_iv, t->s_hs);
    t->rx_seq = 0;
    t->rx_on = 1;

    /* ---- EncryptedExtensions, Certificate, CertificateVerify ---- */

    if (hs_next(t, &type, &body, &len, timeout_ms) != 0) goto out;
    if (type != HS_ENCRYPTED_EXT) {
        fail(t, "expected EncryptedExtensions");
        goto out;
    }

    for (;;) {
        if (hs_next(t, &type, &body, &len, timeout_ms) != 0) goto out;

        if (type == HS_CERTIFICATE) {
            uint32_t at, listend;

            /*
             * The transcript hash the signature covers is the one up to
             * and INCLUDING this message, so it has to be taken here
             * rather than after CertificateVerify arrives.
             */
            if (len < 4) { fail(t, "a malformed Certificate"); goto out; }
            at = 1 + body[0];                   /* request context */
            if (at + 3 > len) { fail(t, "a malformed Certificate"); goto out; }
            listend = at + 3 + get24(body + at);
            at += 3;
            if (listend > len) { fail(t, "a truncated chain"); goto out; }

            if (x509_verify_chain(body + at, listend - at, host,
                                  rtc_unix_time(), &leaf) != 0) {
                fail(t, x509_error());
                goto out;
            }

            /*
             * The hash the signature covers ends HERE, at the
             * Certificate message. Taking it one message later - after
             * CertificateVerify, which is the obvious place because
             * that is where it is used - produces a signature check
             * that fails with no clue as to why.
             */
            transcript_now(t, cert_hash);
            got_cert = 1;

        } else if (type == HS_CERT_VERIFY) {
            uint8_t content[64 + 34 + SHA256_LEN];
            uint32_t clen;
            uint16_t alg;

            if (!got_cert) {
                fail(t, "a CertificateVerify with no certificate");
                goto out;
            }
            if (len < 4) { fail(t, "a malformed CertificateVerify"); goto out; }

            alg = get16(body);
            if (alg != SIG_RSA_PSS_SHA256) {
                fail(t, "a signature algorithm we did not offer");
                goto out;
            }
            if (get16(body + 2) != len - 4) {
                fail(t, "a signature of the wrong length");
                goto out;
            }

            clen = verify_content(content, cert_hash);

            /*
             * THIS is the step that makes the connection mean anything.
             * Everything before it proves somebody can do arithmetic;
             * this proves they hold the private key belonging to a
             * certificate that chains to a root we already trusted.
             */
            if (rsa_pss_verify(&leaf, content, clen, body + 4, len - 4) != 0) {
                fail(t, "the server cannot prove it holds the certificate");
                goto out;
            }

            /* And the server's Finished covers up to and including
               this message, so its hash is taken here rather than
               where it is checked. */
            transcript_now(t, cv_hash);
            got_verify = 1;

        } else if (type == HS_FINISHED) {
            uint8_t want[SHA256_LEN];

            if (!got_verify) {
                fail(t, "a Finished with no proof of identity");
                goto out;
            }

            if (len != SHA256_LEN) {
                fail(t, "a Finished of the wrong length");
                goto out;
            }

            finished_mac(t->s_hs, cv_hash, want);
            for (i = 0; i < SHA256_LEN; i++)
                if (want[i] != body[i]) break;
            if (i != SHA256_LEN) {
                fail(t, "the server's Finished does not match");
                goto out;
            }
            break;

        } else {
            fail(t, "an unexpected handshake message");
            goto out;
        }
    }

    /* ---- our Finished, and then the application keys ---- */

    /* And now everything through the server's Finished, which is what
       both the application keys and our own Finished are built on. */
    transcript_now(t, fin_hash);

    derive_secret(t->master, "c ap traffic", fin_hash, t->c_ap);
    derive_secret(t->master, "s ap traffic", fin_hash, t->s_ap);

    {
        uint8_t msg[4 + SHA256_LEN];
        uint32_t at = 0;

        finished_mac(t->c_hs, fin_hash, mac);

        put8(msg, &at, HS_FINISHED);
        put8(msg, &at, 0);
        put16(msg, &at, SHA256_LEN);
        putbuf(msg, &at, mac, SHA256_LEN);

        /* Under the HANDSHAKE keys, which is the last thing they carry. */
        install_keys(&t->tx_aead, t->tx_iv, t->c_hs);
        t->tx_seq = 0;
        t->tx_on = 1;

        if (record_write(t, REC_HANDSHAKE, msg, at, timeout_ms) != 0) goto out;
    }

    install_keys(&t->tx_aead, t->tx_iv, t->c_ap);
    t->tx_seq = 0;
    install_keys(&t->rx_aead, t->rx_iv, t->s_ap);
    t->rx_seq = 0;

    return t->handle;

out:
    if (t->tcp >= 0) tcp_close(t->tcp);
    t->in_use = 0;
    return -1;
}

int tls_send(int handle, const void *data, uint32_t len, uint32_t timeout_ms)
{
    struct tls *t = by_handle(handle);
    const uint8_t *p = (const uint8_t *)data;
    uint32_t done = 0;

    if (!t || t->failed) return -1;

    while (done < len) {
        uint32_t n = len - done;

        if (n > 16384) n = 16384;
        if (record_write(t, REC_APPDATA, p + done, n, timeout_ms) != 0)
            return -1;
        done += n;
    }

    return (int)len;
}

int tls_recv(int handle, void *buf, uint32_t len, uint32_t timeout_ms)
{
    struct tls *t = by_handle(handle);
    uint8_t *out = (uint8_t *)buf;
    uint32_t n, i;

    if (!t || t->failed) return -1;

    while (t->appat >= t->applen) {
        if (t->peer_closed) return 0;

        if (record_read(t, timeout_ms) != 0) return -1;
        if (t->peer_closed) return 0;

        /*
         * A ticket after the handshake is the server offering a faster
         * reconnection, which this client cannot use. Skipping it is
         * correct; treating it as data would put protocol bytes into
         * the caller's buffer.
         */
        if (t->rectype == REC_HANDSHAKE) continue;
        if (t->rectype != REC_APPDATA)
            return fail(t, "an unexpected record type after the handshake");

        for (i = 0; i < t->reclen; i++) t->app[i] = t->rec[i];
        t->applen = t->reclen;
        t->appat = 0;
    }

    n = t->applen - t->appat;
    if (n > len) n = len;
    for (i = 0; i < n; i++) out[i] = t->app[t->appat + i];
    t->appat += n;

    return (int)n;
}

int tls_close(int handle)
{
    struct tls *t = by_handle(handle);
    static const uint8_t close_notify[2] = { 1, 0 };

    if (!t) return -1;

    if (!t->failed && t->tx_on)
        record_write(t, REC_ALERT, close_notify, 2, 2000);

    tcp_close(t->tcp);
    t->in_use = 0;
    return 0;
}
