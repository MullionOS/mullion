/*
 * x509.c - certificates: parsing them, and deciding whether to believe
 * one.
 *
 * This is the file that makes TLS worth doing. The key exchange gives a
 * channel nobody can read; an attacker in the middle can give us one of
 * those too. The only thing that separates the real server from them is
 * that the real server can produce a chain of signatures ending at a
 * certificate authority compiled into this kernel, and they cannot.
 *
 * So the rule here is that EVERY FAILURE IS FATAL. There is no "warn
 * and continue" path, no way for a caller to ask for the check to be
 * skipped, and no partial success: x509_verify_chain either returns
 * zero, having walked signatures all the way to a stored root and
 * matched the hostname and the dates, or it refuses and the leaf's
 * public key is never handed back. A key extracted from a certificate
 * that did not verify is worse than no key at all, because everything
 * downstream would then work perfectly.
 *
 * DER, briefly, since the whole file is made of it: every value is a
 * tag byte, a length, and that many bytes. Lengths under 128 are one
 * byte; above that the first byte is 0x80 plus the number of length
 * bytes that follow. Everything nests. A parser that trusts a length
 * without checking it against the buffer it came from is a parser that
 * reads other people's memory on demand, so der_tlv checks every one.
 */

#include "x509.h"
#include "crypto.h"
#include "rtc.h"
#include "serial.h"

#define MAX_CHAIN   8

static const char *g_error = "no error";

const char *x509_error(void) { return g_error; }

static int oops(const char *why)
{
    g_error = why;
    return -1;
}

/* ------------------------------------------------------------------ */

#define T_BOOLEAN       0x01
#define T_INTEGER       0x02
#define T_BITSTRING     0x03
#define T_OCTETSTRING   0x04
#define T_OID           0x06
#define T_UTCTIME       0x17
#define T_GENTIME       0x18
#define T_SEQUENCE      0x30

/*
 * One tag-length-value. `at` moves past the whole thing; `body` and
 * `blen` describe the value. `start` is where the TLV began, which
 * callers need when what they want is the encoded bytes including the
 * header - a signature covers those, not just the contents.
 */
static int der_tlv(const uint8_t *p, uint32_t len, uint32_t *at,
                   uint8_t *tag, const uint8_t **body, uint32_t *blen)
{
    uint32_t i = *at;
    uint32_t l;

    if (i + 2 > len) return -1;
    *tag = p[i++];

    if (p[i] < 0x80) {
        l = p[i++];
    } else {
        uint32_t nb = p[i++] & 0x7F;
        uint32_t k;

        if (nb == 0 || nb > 4 || i + nb > len) return -1;
        l = 0;
        for (k = 0; k < nb; k++) l = (l << 8) | p[i++];
    }

    if (l > len || i + l > len) return -1;       /* the only check that
                                                    matters, twice over */
    *body = p + i;
    *blen = l;
    *at = i + l;
    return 0;
}

static int der_expect(const uint8_t *p, uint32_t len, uint32_t *at,
                      uint8_t want, const uint8_t **body, uint32_t *blen)
{
    uint8_t tag;

    if (der_tlv(p, len, at, &tag, body, blen) != 0) return -1;
    return tag == want ? 0 : -1;
}

static int same_bytes(const uint8_t *a, uint32_t alen,
                      const uint8_t *b, uint32_t blen)
{
    uint32_t i;

    if (alen != blen) return 0;
    for (i = 0; i < alen; i++) if (a[i] != b[i]) return 0;
    return 1;
}

/* ------------------------------------------------------------------ */

/* The object identifiers this file recognises, as the bytes that appear
   inside an OID's value - shorter to compare than to decode. */
static const uint8_t oid_rsa_encryption[] =
    { 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x01 };
static const uint8_t oid_sha256_rsa[] =
    { 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x0B };
/* sha384WithRSAEncryption and sha512WithRSAEncryption: the same arc,
   twelve and thirteen. GitHub's chain uses the first at two links. */
static const uint8_t oid_sha384_rsa[] =
    { 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x0C };
static const uint8_t oid_sha512_rsa[] =
    { 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x0D };
static const uint8_t oid_basic_constraints[] = { 0x55, 0x1D, 0x13 };
static const uint8_t oid_subject_alt_name[]  = { 0x55, 0x1D, 0x11 };

struct cert {
    const uint8_t *tbs;         uint32_t tbs_len;    /* with its header */
    const uint8_t *issuer;      uint32_t issuer_len; /* with its header */
    const uint8_t *subject;     uint32_t subject_len;
    const uint8_t *san;         uint32_t san_len;
    const uint8_t *sig;         uint32_t sig_len;
    uint32_t sig_hash;          /* the digest's length: 32, 48 or 64 */
    struct x509_key key;
    int64_t  not_before, not_after;
    int      is_ca;
    int      has_basic_constraints;
};

/* ------------------------------------------------------------------ */

static int digits2(const uint8_t *p)
{
    if (p[0] < '0' || p[0] > '9' || p[1] < '0' || p[1] > '9') return -1;
    return (p[0] - '0') * 10 + (p[1] - '0');
}

/*
 * A certificate time, in either of the two encodings X.509 uses. The
 * two-digit form is the interesting one: fifty and above means the
 * nineteen hundreds. That rule is written into RFC 5280 and it is why
 * certificates cannot express a date after 2049 in UTCTime at all.
 */
static int parse_time(uint8_t tag, const uint8_t *p, uint32_t len,
                      int64_t *out)
{
    int year, mon, day, hour, min, sec;
    uint32_t at;

    if (tag == T_UTCTIME) {
        if (len < 11) return -1;
        year = digits2(p);
        if (year < 0) return -1;
        year += (year >= 50) ? 1900 : 2000;
        at = 2;
    } else if (tag == T_GENTIME) {
        int c;

        if (len < 13) return -1;
        c = digits2(p);
        year = digits2(p + 2);
        if (c < 0 || year < 0) return -1;
        year = c * 100 + year;
        at = 4;
    } else {
        return -1;
    }

    mon  = digits2(p + at);
    day  = digits2(p + at + 2);
    hour = digits2(p + at + 4);
    min  = digits2(p + at + 6);
    sec  = (len >= at + 9 && p[at + 8] >= '0' && p[at + 8] <= '9')
           ? digits2(p + at + 8) : 0;

    if (mon < 1 || mon > 12 || day < 1 || day > 31) return -1;
    if (hour < 0 || min < 0 || sec < 0) return -1;

    *out = rtc_time_from_civil(year, mon, day, hour, min, sec);
    return 0;
}

/* ------------------------------------------------------------------ */

static int parse_spki(const uint8_t *p, uint32_t len, struct x509_key *k)
{
    uint32_t at = 0, inner;
    const uint8_t *body, *alg, *bits, *oid, *num;
    uint32_t blen, alen, bitlen, oidlen, numlen;
    uint8_t tag;

    at = 0;
    if (der_expect(p, len, &at, T_SEQUENCE, &body, &blen) != 0)
        return oops("a malformed public key");

    at = 0;
    if (der_expect(body, blen, &at, T_SEQUENCE, &alg, &alen) != 0)
        return oops("a malformed key algorithm");

    inner = 0;
    if (der_expect(alg, alen, &inner, T_OID, &oid, &oidlen) != 0)
        return oops("a key algorithm with no identifier");
    if (!same_bytes(oid, oidlen, oid_rsa_encryption,
                    (uint32_t)sizeof(oid_rsa_encryption)))
        return oops("a certificate key that is not RSA");

    if (der_expect(body, blen, &at, T_BITSTRING, &bits, &bitlen) != 0)
        return oops("a malformed key bit string");

    /* A BIT STRING starts with a count of unused trailing bits, which
       for a key is always zero and is not part of the key. */
    if (bitlen < 1 || bits[0] != 0) return oops("a key with padding bits");
    bits++;
    bitlen--;

    inner = 0;
    if (der_expect(bits, bitlen, &inner, T_SEQUENCE, &body, &blen) != 0)
        return oops("a malformed RSA key");

    at = 0;
    if (der_tlv(body, blen, &at, &tag, &num, &numlen) != 0 ||
        tag != T_INTEGER)
        return oops("an RSA key with no modulus");

    /* DER integers are signed, so a modulus with the top bit set gets a
       leading zero to keep it positive. It is not part of the number. */
    while (numlen > 1 && num[0] == 0) { num++; numlen--; }
    if (numlen > RSA_MAX_BYTES) return oops("an RSA modulus over 4096 bits");
    k->nlen = numlen;
    for (inner = 0; inner < numlen; inner++) k->n[inner] = num[inner];

    if (der_tlv(body, blen, &at, &tag, &num, &numlen) != 0 ||
        tag != T_INTEGER)
        return oops("an RSA key with no exponent");
    while (numlen > 1 && num[0] == 0) { num++; numlen--; }
    if (numlen > (uint32_t)sizeof(k->e)) return oops("an absurd RSA exponent");
    k->elen = numlen;
    for (inner = 0; inner < numlen; inner++) k->e[inner] = num[inner];

    return 0;
}

static void parse_extensions(struct cert *c, const uint8_t *p, uint32_t len)
{
    uint32_t at = 0;
    const uint8_t *seq;
    uint32_t seqlen;

    /* [3] EXPLICIT wraps a SEQUENCE OF Extension. */
    if (der_expect(p, len, &at, T_SEQUENCE, &seq, &seqlen) != 0) return;

    at = 0;
    while (at < seqlen) {
        const uint8_t *ext, *oid, *val;
        uint32_t elen, oidlen, vlen, eat = 0;
        uint8_t tag;

        if (der_expect(seq, seqlen, &at, T_SEQUENCE, &ext, &elen) != 0) return;
        if (der_expect(ext, elen, &eat, T_OID, &oid, &oidlen) != 0) continue;

        /* The critical flag is optional and we do not act on it; what
           follows either way is the OCTET STRING. */
        if (der_tlv(ext, elen, &eat, &tag, &val, &vlen) != 0) continue;
        if (tag == T_BOOLEAN &&
            der_tlv(ext, elen, &eat, &tag, &val, &vlen) != 0) continue;
        if (tag != T_OCTETSTRING) continue;

        if (same_bytes(oid, oidlen, oid_basic_constraints,
                       (uint32_t)sizeof(oid_basic_constraints))) {
            uint32_t vat = 0;
            const uint8_t *bc;
            uint32_t bclen;

            c->has_basic_constraints = 1;
            if (der_expect(val, vlen, &vat, T_SEQUENCE, &bc, &bclen) == 0) {
                uint32_t bat = 0;
                const uint8_t *flag;
                uint32_t flen;

                /* cA defaults to FALSE, so its absence is meaningful
                   and is the safe direction. */
                if (der_tlv(bc, bclen, &bat, &tag, &flag, &flen) == 0 &&
                    tag == T_BOOLEAN && flen == 1 && flag[0] != 0)
                    c->is_ca = 1;
            }
        } else if (same_bytes(oid, oidlen, oid_subject_alt_name,
                              (uint32_t)sizeof(oid_subject_alt_name))) {
            c->san = val;
            c->san_len = vlen;
        }
    }
}

static int parse_cert(const uint8_t *der, uint32_t derlen, struct cert *c)
{
    uint32_t at = 0, tat, start;
    const uint8_t *outer, *tbs, *field, *algseq, *oid, *sig;
    uint32_t olen, tbslen, flen, alen, oidlen, siglen;
    uint8_t tag;

    for (at = 0; at < (uint32_t)sizeof(*c); at++) ((uint8_t *)c)[at] = 0;

    at = 0;
    if (der_expect(der, derlen, &at, T_SEQUENCE, &outer, &olen) != 0)
        return oops("a certificate that is not a SEQUENCE");

    /*
     * The signature covers the tbsCertificate INCLUDING its own tag and
     * length, so what is hashed is the bytes from where the TLV started
     * to where it ended - not the body der_tlv hands back.
     */
    at = 0;
    start = at;
    if (der_expect(outer, olen, &at, T_SEQUENCE, &tbs, &tbslen) != 0)
        return oops("a certificate with no body");
    c->tbs = outer + start;
    c->tbs_len = at - start;

    if (der_expect(outer, olen, &at, T_SEQUENCE, &algseq, &alen) != 0)
        return oops("a certificate with no signature algorithm");
    {
        uint32_t aat = 0;

        if (der_expect(algseq, alen, &aat, T_OID, &oid, &oidlen) != 0)
            return oops("a malformed signature algorithm");
        if (same_bytes(oid, oidlen, oid_sha256_rsa,
                       (uint32_t)sizeof(oid_sha256_rsa)))
            c->sig_hash = 32;
        else if (same_bytes(oid, oidlen, oid_sha384_rsa,
                            (uint32_t)sizeof(oid_sha384_rsa)))
            c->sig_hash = 48;
        else if (same_bytes(oid, oidlen, oid_sha512_rsa,
                            (uint32_t)sizeof(oid_sha512_rsa)))
            c->sig_hash = 64;
        else
            return oops("a signature algorithm other than RSA with SHA-2");
    }

    if (der_expect(outer, olen, &at, T_BITSTRING, &sig, &siglen) != 0)
        return oops("a certificate with no signature");
    if (siglen < 2 || sig[0] != 0) return oops("a signature with padding bits");
    c->sig = sig + 1;
    c->sig_len = siglen - 1;

    /* ---- inside the body ---- */

    tat = 0;
    if (der_tlv(tbs, tbslen, &tat, &tag, &field, &flen) != 0)
        return oops("an empty certificate body");

    /* [0] EXPLICIT version, present on everything since 1999. */
    if (tag == 0xA0) {
        if (der_tlv(tbs, tbslen, &tat, &tag, &field, &flen) != 0)
            return oops("a certificate with no serial number");
    }
    if (tag != T_INTEGER) return oops("a certificate with no serial number");

    if (der_expect(tbs, tbslen, &tat, T_SEQUENCE, &field, &flen) != 0)
        return oops("a body with no algorithm");

    start = tat;
    if (der_expect(tbs, tbslen, &tat, T_SEQUENCE, &field, &flen) != 0)
        return oops("a certificate with no issuer");
    c->issuer = tbs + start;
    c->issuer_len = tat - start;

    if (der_expect(tbs, tbslen, &tat, T_SEQUENCE, &field, &flen) != 0)
        return oops("a certificate with no validity");
    {
        uint32_t vat = 0;
        const uint8_t *t1, *t2;
        uint32_t l1, l2;
        uint8_t tag1, tag2;

        if (der_tlv(field, flen, &vat, &tag1, &t1, &l1) != 0 ||
            der_tlv(field, flen, &vat, &tag2, &t2, &l2) != 0)
            return oops("a malformed validity period");
        if (parse_time(tag1, t1, l1, &c->not_before) != 0 ||
            parse_time(tag2, t2, l2, &c->not_after) != 0)
            return oops("a validity period that will not parse");
    }

    start = tat;
    if (der_expect(tbs, tbslen, &tat, T_SEQUENCE, &field, &flen) != 0)
        return oops("a certificate with no subject");
    c->subject = tbs + start;
    c->subject_len = tat - start;

    start = tat;
    if (der_expect(tbs, tbslen, &tat, T_SEQUENCE, &field, &flen) != 0)
        return oops("a certificate with no public key");
    if (parse_spki(tbs + start, tat - start, &c->key) != 0) return -1;

    /* Whatever optional pieces follow; only [3] matters here. */
    while (tat < tbslen) {
        start = tat;
        if (der_tlv(tbs, tbslen, &tat, &tag, &field, &flen) != 0) break;
        if (tag == 0xA3) parse_extensions(c, field, flen);
    }

    return 0;
}

/* ------------------------------------------------------------------ */

static int lower(int c)
{
    return (c >= 'A' && c <= 'Z') ? c + 32 : c;
}

/*
 * One dNSName against the host. A leading "*." matches exactly one
 * label and never a dot, so *.example.com covers www.example.com and
 * does NOT cover a.b.example.com or example.com itself - which is the
 * rule browsers settled on after wildcards were used to do exactly
 * that.
 */
static int name_matches(const uint8_t *pat, uint32_t plen, const char *host)
{
    uint32_t hlen = 0;
    uint32_t i;

    while (host[hlen]) hlen++;

    if (plen > 2 && pat[0] == '*' && pat[1] == '.') {
        uint32_t dot = 0;

        while (dot < hlen && host[dot] != '.') dot++;
        if (dot == hlen) return 0;               /* no label to swallow */

        if (plen - 1 != hlen - dot) return 0;
        for (i = 0; i < plen - 1; i++)
            if (lower(pat[1 + i]) != lower((uint8_t)host[dot + i])) return 0;
        return 1;
    }

    if (plen != hlen) return 0;
    for (i = 0; i < plen; i++)
        if (lower(pat[i]) != lower((uint8_t)host[i])) return 0;
    return 1;
}

/*
 * The subjectAltName extension, which is the only place a name may be
 * read from. The common name in the subject was used for this once and
 * has been deprecated for over a decade; accepting it now means
 * accepting certificates that no browser would.
 */
static int host_matches(const struct cert *c, const char *host)
{
    uint32_t at = 0;
    const uint8_t *seq;
    uint32_t seqlen;

    if (!c->san) return 0;

    if (der_expect(c->san, c->san_len, &at, T_SEQUENCE, &seq, &seqlen) != 0)
        return 0;

    at = 0;
    while (at < seqlen) {
        const uint8_t *name;
        uint32_t nlen;
        uint8_t tag;

        if (der_tlv(seq, seqlen, &at, &tag, &name, &nlen) != 0) return 0;

        /* [2] IMPLICIT IA5String is a dNSName. Other kinds - an email
           address, an IP - are not names for this purpose. */
        if (tag == 0x82 && name_matches(name, nlen, host)) return 1;
    }

    return 0;
}

/* ------------------------------------------------------------------ */

static int check_signature(const struct cert *child, const struct x509_key *k)
{
    uint8_t hash[SHA512_LEN];

    if (child->sig_hash == 64)
        sha512_hash(child->tbs, child->tbs_len, hash);
    else if (child->sig_hash == 48)
        sha384_hash(child->tbs, child->tbs_len, hash);
    else
        sha256_hash(child->tbs, child->tbs_len, hash);
    return rsa_pkcs1_verify_digest(k, hash, child->sig_hash ? child->sig_hash : 32,
                                   child->sig, child->sig_len);
}

static const struct root_ca *root_for(const uint8_t *issuer, uint32_t len)
{
    int i;

    for (i = 0; i < g_root_count; i++)
        if (same_bytes(issuer, len, g_roots[i].subject,
                       g_roots[i].subject_len))
            return &g_roots[i];

    return NULL;
}

int x509_verify_chain(const uint8_t *entries, uint32_t len, const char *host,
                      int64_t now, struct x509_key *leaf)
{
    /* Five kilobytes of certificates, which is more than a kernel
       thread's whole stack. One verification at a time. */
    static struct cert chain[MAX_CHAIN];
    uint32_t at = 0;
    int count = 0, i;

    g_error = "no error";

    /*
     * A machine that does not know the date cannot tell a current
     * certificate from one that expired years ago, and "probably fine"
     * is not a security property.
     */
    if (now <= 0) return oops("the clock is unreadable, so dates cannot "
                              "be checked");

    /* CertificateEntry: a 24-bit length, the DER, then extensions. */
    while (at + 3 <= len && count < MAX_CHAIN) {
        uint32_t clen = ((uint32_t)entries[at] << 16)
                      | ((uint32_t)entries[at + 1] << 8) | entries[at + 2];
        uint32_t extlen;

        at += 3;
        if (at + clen > len) return oops("a certificate past the end of "
                                         "the message");
        if (parse_cert(entries + at, clen, &chain[count]) != 0) return -1;
        count++;
        at += clen;

        if (at + 2 > len) break;
        extlen = ((uint32_t)entries[at] << 8) | entries[at + 1];
        at += 2 + extlen;
        if (at > len) return oops("certificate extensions past the end");
    }

    if (!count) return oops("an empty certificate chain");

    /* The leaf has to be for the host asked for. Everything else in
       this function could pass with a certificate for another site. */
    if (!host_matches(&chain[0], host))
        return oops("the certificate is not for this host");

    for (i = 0; i < count; i++) {
        const struct root_ca *root;

        if (now < chain[i].not_before) return oops("a certificate not yet "
                                                   "valid");
        if (now > chain[i].not_after) return oops("an expired certificate");

        /*
         * Stop as soon as the issuer is somebody we already trust. That
         * is what makes the extra cross-signed certificates real chains
         * carry harmless: they are simply never reached.
         */
        root = root_for(chain[i].issuer, chain[i].issuer_len);
        if (root) {
            struct x509_key rk;
            uint32_t j;

            rk.nlen = root->n_len;
            rk.elen = root->e_len;
            for (j = 0; j < rk.nlen; j++) rk.n[j] = root->n[j];
            for (j = 0; j < rk.elen; j++) rk.e[j] = root->e[j];

            if (check_signature(&chain[i], &rk) != 0)
                return oops("a signature that does not check out against "
                            "the root");

            *leaf = chain[0].key;
            return 0;
        }

        if (i + 1 >= count) break;

        /* Otherwise the next certificate along has to be the issuer,
           and has to be allowed to be one. */
        if (!same_bytes(chain[i].issuer, chain[i].issuer_len,
                        chain[i + 1].subject, chain[i + 1].subject_len))
            return oops("a chain that does not join up");

        if (!chain[i + 1].is_ca)
            return oops("a certificate signed by something that is not a CA");

        if (check_signature(&chain[i], &chain[i + 1].key) != 0)
            return oops("a signature in the chain does not check out");
    }

    return oops("the chain does not reach a trusted root");
}
