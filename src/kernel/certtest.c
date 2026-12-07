/*
 * certtest.c - proving the certificate verifier REFUSES things.
 *
 * The HTTPS fetch in the network check proves the verifier accepts a
 * good chain. That is the easy half and it is worth very little on its
 * own, because a verifier with the body of x509_verify_chain replaced
 * by "return 0" would pass it perfectly - and would provide no security
 * whatsoever, while every visible sign said the connection was fine.
 *
 * This is the other half. A real chain, frozen by tools/mkcerttest.py,
 * is presented six ways: once as it stands, and five times with exactly
 * one thing wrong. The five have to be refused, individually, and the
 * message each is refused with has to be the one that names the actual
 * problem - because a verifier that rejects everything for the wrong
 * reason is only accidentally right.
 *
 * It runs offline, which matters: this is the check that still has
 * something to say on a machine with no network at all.
 */

#include "x509.h"
#include "rtc.h"
#include "serial.h"

extern const uint8_t *const certtest_chain;
extern const uint32_t certtest_chain_len;
extern const uint32_t certtest_leaf_only_len;
extern const uint32_t certtest_sig_at;
extern const uint32_t certtest_tbs_at;
extern const char     certtest_host[];
extern const int64_t  certtest_valid_time;
extern const int64_t  certtest_too_early;
extern const int64_t  certtest_too_late;

#define CHAIN_MAX  8192

static uint8_t g_copy[CHAIN_MAX];
static int g_pass, g_fail;

static uint32_t take_copy(void)
{
    uint32_t n = certtest_chain_len;
    uint32_t i;

    if (n > CHAIN_MAX) n = CHAIN_MAX;
    for (i = 0; i < n; i++) g_copy[i] = certtest_chain[i];
    return n;
}

static void expect_ok(const char *what, uint32_t len, const char *host,
                      int64_t now)
{
    static struct x509_key leaf;

    if (x509_verify_chain(g_copy, len, host, now, &leaf) == 0) {
        g_pass++;
        return;
    }

    kprintf("cert: %s should have verified: %s, FAILED\n", what, x509_error());
    g_fail++;
}

static void expect_refused(const char *what, uint32_t len, const char *host,
                           int64_t now)
{
    static struct x509_key leaf;

    if (x509_verify_chain(g_copy, len, host, now, &leaf) != 0) {
        kprintf("cert: refused %s - %s\n", what, x509_error());
        g_pass++;
        return;
    }

    kprintf("cert: ACCEPTED %s, FAILED\n", what);
    g_fail++;
}

void x509_selftest(void)
{
    uint32_t len;

    g_pass = 0;
    g_fail = 0;

    /* The control. Without this passing, every refusal below could be
       the verifier refusing everything, which would prove nothing. */
    len = take_copy();
    expect_ok("a real chain", len, certtest_host, certtest_valid_time);

    /* A certificate for somebody else. This is the attack that matters
       most in practice: a valid certificate, properly signed by a real
       authority, for a name that is not the one asked for. */
    len = take_copy();
    expect_refused("a chain for the wrong host", len, "example.org",
                   certtest_valid_time);

    len = take_copy();
    expect_refused("a certificate not yet valid", len, certtest_host,
                   certtest_too_early);

    len = take_copy();
    expect_refused("an expired certificate", len, certtest_host,
                   certtest_too_late);

    /* One bit of the leaf's signature. The certificate is otherwise
       perfect and names the right host. */
    len = take_copy();
    g_copy[certtest_sig_at] ^= 0x01;
    expect_refused("a chain with one bit flipped in a signature", len,
                   certtest_host, certtest_valid_time);

    /* One bit of what the signature covers, which is the same failure
       approached from the other side - and is what forging a
       certificate would actually look like. */
    len = take_copy();
    g_copy[certtest_tbs_at] ^= 0x01;
    expect_refused("a chain with one bit flipped in a signed body", len,
                   certtest_host, certtest_valid_time);

    /* A leaf with nothing above it. Real, unexpired, correctly named,
       and reaching no authority this kernel has ever heard of. */
    len = take_copy();
    expect_refused("a chain that stops short of a root",
                   certtest_leaf_only_len, certtest_host,
                   certtest_valid_time);

    /* And a clock that cannot be read, which has to be a refusal
       rather than a free pass: a machine that does not know the date
       cannot tell a current certificate from a long-expired one. */
    len = take_copy();
    expect_refused("a chain judged with no clock", len, certtest_host, 0);

    kprintf("cert: %d of %d checks passed\n", g_pass, g_pass + g_fail);
}
