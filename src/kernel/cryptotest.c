/*
 * cryptotest.c - the acceptance check for milestone 12.12's primitives.
 *
 * This is the most important self-check in the project, for a reason
 * that has nothing to do with how hard the code was to write.
 *
 * Everywhere else, wrong code produces a visible symptom. A wrong
 * cluster chain reads the wrong file. A wrong checksum drops a packet.
 * A wrong cipher produces thirty-two bytes that are indistinguishable
 * from thirty-two correct bytes, because both are supposed to look like
 * noise - so there is NO symptom, at any point, until somebody else's
 * machine refuses to talk to ours or, far worse, talks to ours while an
 * eavesdropper reads along.
 *
 * So every primitive is checked against a value computed elsewhere.
 * The vectors below are the published ones - FIPS 180-4 and 197, RFC
 * 4231, RFC 5869, RFC 7748, and the GCM specification's own cases - and
 * every one of them was run against a reference implementation on the
 * development host before being written down here, because a
 * misremembered vector makes correct code look broken and is a whole
 * afternoon spent debugging something that works.
 *
 * Two of the checks are deliberately negative. A cipher that never
 * refuses anything would pass every positive test in this file.
 */

#include "crypto.h"
#include "serial.h"

static int g_pass, g_fail;

static uint32_t unhex(const char *h, uint8_t *out, uint32_t max)
{
    uint32_t n = 0;
    int hi = -1;

    while (*h && n < max) {
        char c = *h++;
        int v;

        if (c >= '0' && c <= '9')      v = c - '0';
        else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
        else continue;                  /* spaces, for readability */

        if (hi < 0) hi = v;
        else { out[n++] = (uint8_t)((hi << 4) | v); hi = -1; }
    }

    return n;
}

static void check(const char *what, const uint8_t *got, const char *want,
                  uint32_t len)
{
    uint8_t expect[80];
    uint32_t n = unhex(want, expect, sizeof(expect));
    uint32_t i;

    if (n != len) {
        kprintf("crypto: %s, vector is %u bytes and result is %u, FAILED\n",
                what, n, len);
        g_fail++;
        return;
    }

    for (i = 0; i < len; i++)
        if (got[i] != expect[i]) {
            kprintf("crypto: %s differs at byte %u (%02x, wanted %02x), "
                    "FAILED\n", what, i, got[i], expect[i]);
            g_fail++;
            return;
        }

    g_pass++;
}

static void check_true(const char *what, int cond)
{
    if (cond) g_pass++;
    else {
        kprintf("crypto: %s, FAILED\n", what);
        g_fail++;
    }
}

static uint32_t fill(uint8_t *p, uint32_t n, uint8_t v)
{
    uint32_t i;

    for (i = 0; i < n; i++) p[i] = v;
    return n;
}

static uint32_t copy_str(uint8_t *p, const char *s)
{
    uint32_t n = 0;

    while (s[n]) { p[n] = (uint8_t)s[n]; n++; }
    return n;
}

/* ------------------------------------------------------------------ */

static void test_sha256(void)
{
    uint8_t buf[1024], out[SHA256_LEN];
    uint32_t n;

    n = copy_str(buf, "abc");
    sha256_hash(buf, n, out);
    check("sha256(\"abc\")", out,
          "ba7816bf 8f01cfea 414140de 5dae2223"
          "b00361a3 96177a9c b410ff61 f20015ad", SHA256_LEN);

    sha256_hash(buf, 0, out);
    check("sha256 of nothing", out,
          "e3b0c442 98fc1c14 9afbf4c8 996fb924"
          "27ae41e4 649b934c a495991b 7852b855", SHA256_LEN);

    /*
     * Fifty-six bytes, which is the case that matters: the padding and
     * the length no longer fit in the same block, so the message runs
     * into a SECOND block that contains no message at all. A hash that
     * gets this wrong is right for every short input anyone tries.
     */
    n = copy_str(buf, "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq");
    sha256_hash(buf, n, out);
    check("sha256 across a padding block", out,
          "248d6a61 d20638b8 e5c02693 0c3e6039"
          "a33ce459 64ff2167 f6ecedd4 19db06c1", SHA256_LEN);

    /* And a long one fed in awkward pieces, which is what exercises the
       buffering in sha256_update rather than the compression function. */
    n = fill(buf, 1000, 'a');
    {
        struct sha256 s;
        uint32_t at = 0, step = 1;

        sha256_init(&s);
        while (at < n) {
            uint32_t take = n - at < step ? n - at : step;

            sha256_update(&s, buf + at, take);
            at += take;
            step = step * 3 + 1;
        }
        sha256_final(&s, out);
    }
    check("sha256 fed in uneven pieces", out,
          "41edece4 2d63e8d9 bf515a9b a6932e1c"
          "20cbc9f5 a5d13464 5adb5db1 b9737ea3", SHA256_LEN);
}

/*
 * SHA-512 and SHA-384, FIPS 180-4's own vectors, cross-checked against
 * Python's hashlib. The 112-byte message is SHA-512's version of the
 * 56-byte case above: the 128-bit length no longer fits beside the
 * padding, so a second block holds no message at all. And a million
 * bytes, fed a thousand at a time, carries the length past what one
 * 32-bit count of bits could hold.
 */
static void test_sha512(void)
{
    static const char two_blocks[] =
        "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmn"
        "hijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";
    uint8_t buf[1024], out[SHA512_LEN];
    uint32_t n;

    n = copy_str(buf, "abc");
    sha512_hash(buf, n, out);
    check("sha512(\"abc\")", out,
          "ddaf35a1 93617aba cc417349 ae204131 12e6fa4e 89a97ea2 0a9eeee6 4b55d39a"
          "2192992a 274fc1a8 36ba3c23 a3feebbd 454d4423 643ce80e 2a9ac94f a54ca49f",
          SHA512_LEN);
    sha384_hash(buf, n, out);
    check("sha384(\"abc\")", out,
          "cb00753f 45a35e8b b5a03d69 9ac65007 272c32ab 0eded163"
          "1a8b605a 43ff5bed 8086072b a1e7cc23 58baeca1 34c825a7", SHA384_LEN);

    sha512_hash(buf, 0, out);
    check("sha512 of nothing", out,
          "cf83e135 7eefb8bd f1542850 d66d8007 d620e405 0b5715dc 83f4a921 d36ce9ce"
          "47d0d13c 5d85f2b0 ff8318d2 877eec2f 63b931bd 47417a81 a538327a f927da3e",
          SHA512_LEN);

    n = copy_str(buf, two_blocks);
    sha512_hash(buf, n, out);
    check("sha512 across a padding block", out,
          "8e959b75 dae313da 8cf4f728 14fc143f 8f7779c6 eb9f7fa1 7299aead b6889018"
          "501d289e 4900f7e4 331b99de c4b5433a c7d329ee b6dd2654 5e96e55b 874be909",
          SHA512_LEN);
    sha384_hash(buf, n, out);
    check("sha384 across a padding block", out,
          "09330c33 f71147e8 3d192fc7 82cd1b47 53111b17 3b3b05d2"
          "2fa08086 e3b0f712 fcc7c71a 557e2db9 66c3e9fa 91746039", SHA384_LEN);

    n = fill(buf, 1000, 'a');
    {
        struct sha512 s;
        int i;

        sha512_init(&s);
        for (i = 0; i < 1000; i++) sha512_update(&s, buf, n);
        sha512_final(&s, out);
    }
    check("sha512 of a million bytes", out,
          "e718483d 0ce76964 4e2e42c7 bc15b463 8e1f98b1 3b204428 5632a803 afa973eb"
          "de0ff244 877ea60a 4cb0432c e577c31b eb009c5c 2c49aa2e 4eadb217 ad8cc09b",
          SHA512_LEN);
}

static void test_hmac(void)
{
    uint8_t key[200], msg[80], out[SHA256_LEN];
    uint32_t klen, mlen;

    klen = fill(key, 20, 0x0b);
    mlen = copy_str(msg, "Hi There");
    hmac_sha256(key, klen, msg, mlen, out);
    check("hmac rfc4231 case 1", out,
          "b0344c61 d8db3853 5ca8afce af0bf12b"
          "881dc200 c9833da7 26e9376c 2e32cff7", SHA256_LEN);

    klen = copy_str(key, "Jefe");
    mlen = copy_str(msg, "what do ya want for nothing?");
    hmac_sha256(key, klen, msg, mlen, out);
    check("hmac rfc4231 case 2", out,
          "5bdcc146 bf60754e 6a042426 089575c7"
          "5a003f08 9d273983 9dec58b9 64ec3843", SHA256_LEN);

    /*
     * A key LONGER than the hash block, which must be hashed down
     * rather than truncated. This is the one case RFC 4231 includes
     * because it is the one everybody gets wrong, and truncating passes
     * every other test in this function.
     */
    klen = fill(key, 131, 0xaa);
    mlen = copy_str(msg,
                    "Test Using Larger Than Block-Size Key - Hash Key First");
    hmac_sha256(key, klen, msg, mlen, out);
    check("hmac with an oversized key", out,
          "60e43159 1ee0b67f 0d8a26aa cbf5b77f"
          "8e0bc621 3728c514 0546040f 0ee37f54", SHA256_LEN);
}

static void test_hkdf(void)
{
    uint8_t ikm[32], salt[16], info[16], prk[SHA256_LEN], okm[42];
    uint32_t ilen, slen, nlen, i;

    ilen = fill(ikm, 22, 0x0b);
    for (slen = 0; slen < 13; slen++) salt[slen] = (uint8_t)slen;
    for (nlen = 0; nlen < 10; nlen++) info[nlen] = (uint8_t)(0xf0 + nlen);

    hkdf_extract(salt, slen, ikm, ilen, prk);
    check("hkdf rfc5869 case 1 extract", prk,
          "07770936 2c2e32df 0ddc3f0d c47bba63"
          "90b6c73b b50f9c31 22ec844a d7c2b3e5", SHA256_LEN);

    hkdf_expand(prk, info, nlen, okm, sizeof(okm));
    check("hkdf rfc5869 case 1 expand", okm,
          "3cb25f25 faacd57a 90434f64 d0362f2a"
          "2d2d0a90 cf1a5a4c 5db02d56 ecc4c5bf"
          "34007208 d5b88718 5865", (uint32_t)sizeof(okm));

    /* Forty-two bytes is more than one hash, which is what makes the
       counter loop matter; the blocks must chain, not repeat. */
    for (i = 0; i < SHA256_LEN; i++)
        if (okm[i] != okm[i + 10]) break;
    check_true("hkdf expand chains its blocks", i < SHA256_LEN);
}

static void test_aes(void)
{
    uint8_t key[32], in[16], out[16];
    struct aes a;
    int i;

    for (i = 0; i < 16; i++) key[i] = (uint8_t)i;
    unhex("00112233445566778899aabbccddeeff", in, sizeof(in));

    aes_init(&a, key, 16);
    aes_encrypt_block(&a, in, out);
    check("aes-128 fips-197", out, "69c4e0d8 6a7b0430 d8cdb780 70b4c55a", 16);

    for (i = 0; i < 32; i++) key[i] = (uint8_t)i;
    aes_init(&a, key, 32);
    aes_encrypt_block(&a, in, out);
    check("aes-256 fips-197", out, "8ea2b7ca 516745bf eafc4990 4b496089", 16);
}

static void test_gcm(void)
{
    struct aes_gcm g;
    uint8_t key[16], nonce[12], pt[64], ct[64], back[64], tag[16], aad[32];
    uint32_t ptlen, aadlen;
    int i;

    /* The all-zero case, which catches a GHASH that is wrong in a way
       every non-trivial input would hide. */
    for (i = 0; i < 16; i++) key[i] = 0;
    for (i = 0; i < 12; i++) nonce[i] = 0;
    for (i = 0; i < 16; i++) pt[i] = 0;

    aes_gcm_init(&g, key, 16);
    aes_gcm_seal(&g, nonce, NULL, 0, pt, 16, ct, tag);
    check("gcm zero key and zero block", ct,
          "0388dace 60b6a392 f328c2b9 71b2fe78", 16);
    check("gcm zero key tag", tag,
          "ab6e47d4 2cec13bd f53a67b2 1257bddf", 16);

    /* And the case with additional data, a nonce that is not zero, and
       a plaintext that is not a multiple of the block - three things
       the first case says nothing about. */
    unhex("feffe992 8665731c 6d6a8f94 67308308", key, sizeof(key));
    unhex("cafebabe facedbad decaf888", nonce, sizeof(nonce));
    ptlen = unhex("d9313225 f88406e5 a55909c5 aff5269a"
                  "86a7a953 1534f7da 2e4c303d 8a318a72"
                  "1c3c0c95 95680953 2fcf0e24 49a6b525"
                  "b16aedf5 aa0de657 ba637b39", pt, sizeof(pt));
    aadlen = unhex("feedface deadbeef feedface deadbeef abaddad2",
                   aad, sizeof(aad));

    aes_gcm_init(&g, key, 16);
    aes_gcm_seal(&g, nonce, aad, aadlen, pt, ptlen, ct, tag);
    check("gcm with aad and a partial block", ct,
          "42831ec2 21777424 4b7221b7 84d0d49c"
          "e3aa212f 2c02a4e0 35c17e23 29aca12e"
          "21d514b2 5466931c 7d8f6a5a ac84aa05"
          "1ba30b39 6a0aac97 3d58e091", ptlen);
    check("gcm with aad tag", tag,
          "5bc94fbc 3221a5db 94fae95a e7121a47", 16);

    /* It has to come back. */
    check_true("gcm opens what it sealed",
               aes_gcm_open(&g, nonce, aad, aadlen, ct, ptlen, back, tag) == 0);
    for (i = 0; i < (int)ptlen; i++)
        if (back[i] != pt[i]) break;
    check_true("gcm round trip is exact", i == (int)ptlen);

    /*
     * AND IT HAS TO REFUSE. Everything above would pass on an
     * implementation whose tag check always returned success, which is
     * to say on encryption with no authentication at all - and that is
     * precisely the failure an attacker needs. One bit, in each of the
     * three places it could be flipped.
     */
    tag[7] ^= 0x01;
    check_true("gcm refuses a corrupted tag",
               aes_gcm_open(&g, nonce, aad, aadlen, ct, ptlen, back, tag) != 0);
    tag[7] ^= 0x01;

    ct[3] ^= 0x80;
    check_true("gcm refuses corrupted ciphertext",
               aes_gcm_open(&g, nonce, aad, aadlen, ct, ptlen, back, tag) != 0);
    ct[3] ^= 0x80;

    aad[0] ^= 0x20;
    check_true("gcm refuses corrupted associated data",
               aes_gcm_open(&g, nonce, aad, aadlen, ct, ptlen, back, tag) != 0);
    aad[0] ^= 0x20;
}

static void test_x25519(void)
{
    uint8_t a_priv[32], b_priv[32], a_pub[32], b_pub[32];
    uint8_t s1[32], s2[32], scalar[32], point[32], out[32];
    int i;

    unhex("77076d0a 7318a57d 3c16c172 51b26645"
          "df4c2f87 ebc0992a b177fba5 1db92c2a", a_priv, sizeof(a_priv));
    unhex("5dab087e 624a8a4b 79e17f8b 83800ee6"
          "6f3bb129 2618b6fd 1c2f8b27 ff88e0eb", b_priv, sizeof(b_priv));

    x25519_base(a_pub, a_priv);
    check("x25519 rfc7748 public key A", a_pub,
          "8520f009 8930a754 748b7ddc b43ef75a"
          "0dbf3a0d 26381af4 eba4a98e aa9b4e6a", 32);

    x25519_base(b_pub, b_priv);
    check("x25519 rfc7748 public key B", b_pub,
          "de9edb7d 7b7dc1b4 d35b61c2 ece43537"
          "3f8343c8 5b78674d adfc7e14 6f882b4f", 32);

    x25519(s1, a_priv, b_pub);
    check("x25519 rfc7748 shared secret", s1,
          "4a5d9d5b a4ce2de1 728e3bf4 80350f25"
          "e07e21c9 47d19e33 76f09b3c 1e161742", 32);

    /* A u coordinate that is not the base point, which is the only way
       to exercise the ladder on an arbitrary input. */
    unhex("a546e36b f0527c9d 3b16154b 82465edd"
          "62144c0a c1fc5a18 506a2244 ba449ac4", scalar, sizeof(scalar));
    unhex("e6db6867 583030db 3594c1a4 24b15f7c"
          "726624ec 26b3353b 10a903a6 d0ab1c4c", point, sizeof(point));
    x25519(out, scalar, point);
    check("x25519 rfc7748 section 5.2", out,
          "c3da5537 9de9c690 8e94ea4d f28d084f"
          "32eccf03 491c71f7 54b40755 77a28552", 32);

    /*
     * And the property the whole thing exists for, with keys nobody
     * chose in advance: two parties reach the same secret from opposite
     * directions. A fixed vector proves the arithmetic; this proves the
     * arithmetic is the right arithmetic.
     */
    crypto_random(a_priv, 32);
    crypto_random(b_priv, 32);
    x25519_base(a_pub, a_priv);
    x25519_base(b_pub, b_priv);
    x25519(s1, a_priv, b_pub);
    x25519(s2, b_priv, a_pub);

    for (i = 0; i < 32; i++) if (s1[i] != s2[i]) break;
    check_true("x25519 agrees on a random pair", i == 32);

    /* A low-order point has to be refused: the "secret" it produces is
       one the other side chose. */
    for (i = 0; i < 32; i++) point[i] = 0;
    check_true("x25519 refuses a low-order point",
               x25519(out, a_priv, point) != 0);
}

/*
 * Ed25519. The first three are RFC 8032 section 7.1's own tests; the
 * fourth is a thousand bytes under a key of ours, signed by OpenSSL - an
 * implementation that is not this one. Then the refusals, which matter
 * more than the passes for a check whose whole job is to say no: a bit
 * flipped in the message, in R, in S and in the key; somebody else's
 * key; an S with L added, which is the same signature written another
 * way and which RFC 8032 requires be refused; and a key whose y is not
 * below p.
 */
static void test_ed25519(void)
{
    static const char *pub[4] = {
        "d75a9801 82b10ab7 d54bfed3 c964073a 0ee172f3 daa62325 af021a68 f707511a",
        "3d4017c3 e843895a 92b70aa7 4d1b7ebc 9c982ccf 2ec4968c c0cd55f1 2af4660c",
        "fc51cd8e 6218a1a3 8da47ed0 0230f058 0816ed13 ba3303ac 5deb9115 48908025",
        "03a107bf f3ce10be 1d70dd18 e74bc099 67e4d630 9ba50d5f 1ddc8664 125531b8"
    };
    static const char *sig[4] = {
        "e5564300 c360ac72 9086e2cc 806e828a 84877f1e b8e5d974 d873e065 22490155"
        "5fb88215 90a33bac c61e3970 1cf9b46b d25bf5f0 595bbe24 65514143 8e7a100b",
        "92a009a9 f0d4cab8 720e820b 5f642540 a2b27b54 16503f8f b3762223 ebdb69da"
        "085ac1e4 3e15996e 458f3613 d0f11d8c 387b2eae b4302aee b00d2916 12bb0c00",
        "6291d657 deec2402 4827e69c 3abe01a3 0ce548a2 84743a44 5e3680d7 db5ac3ac"
        "18ff9b53 8d16f290 ae67f760 984dc659 4a7c15e9 716ed28d c027bece ea1ec40a",
        "57f3ec07 f8bbd550 466b91c7 aac979a1 9ac84a09 0cc067df 8a713a75 04a8925c"
        "33aab667 51857c52 8b2ec9db 03cb2e55 8325ad1c 329cf308 76fb8953 99baac07"
    };
    static const uint8_t L_LE[32] = {
        0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7, 0xa2,
        0xde, 0xf9, 0xde, 0x14, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x10
    };
    static uint8_t msg[1000];
    uint8_t pk[4][32], sg[4][64], t[64], tk[32];
    uint32_t mlen[4] = { 0, 1, 2, 1000 };
    const uint8_t *m[4];
    int i, ok, c;

    for (i = 0; i < 1000; i++) msg[i] = (uint8_t)((i * 7 + 3) & 255);
    {
        static uint8_t m2[1] = { 0x72 }, m3[2] = { 0xaf, 0x82 };

        m[0] = m2; m[1] = m2; m[2] = m3; m[3] = msg;
    }
    for (i = 0; i < 4; i++) {
        unhex(pub[i], pk[i], 32);
        unhex(sig[i], sg[i], 64);
    }

    for (i = 0, ok = 1; i < 4; i++)
        if (ed25519_verify(sg[i], m[i], mlen[i], pk[i]) != 0) {
            kprintf("crypto: ed25519 vector %d refused\n", i + 1);
            ok = 0;
        }
    check_true("ed25519 accepts rfc8032 and openssl vectors", ok);

    msg[500] ^= 1;
    check_true("ed25519 refuses a changed message",
               ed25519_verify(sg[3], msg, 1000, pk[3]) != 0);
    msg[500] ^= 1;

    for (i = 0; i < 64; i++) t[i] = sg[1][i];
    t[3] ^= 0x10;
    check_true("ed25519 refuses a bit flipped in R",
               ed25519_verify(t, m[1], 1, pk[1]) != 0);
    t[3] ^= 0x10;
    t[40] ^= 0x01;
    check_true("ed25519 refuses a bit flipped in S",
               ed25519_verify(t, m[1], 1, pk[1]) != 0);

    for (i = 0; i < 32; i++) tk[i] = pk[1][i];
    tk[7] ^= 0x04;
    check_true("ed25519 refuses a bit flipped in the key",
               ed25519_verify(sg[1], m[1], 1, tk) != 0);
    check_true("ed25519 refuses somebody else's key",
               ed25519_verify(sg[1], m[1], 1, pk[2]) != 0);

    /* S + L: the same point equation, a different encoding */
    for (i = 0; i < 64; i++) t[i] = sg[1][i];
    for (i = 0, c = 0; i < 32; i++) {
        c += t[32 + i] + L_LE[i];
        t[32 + i] = (uint8_t)c;
        c >>= 8;
    }
    check_true("ed25519 refuses S with L added",
               ed25519_verify(t, m[1], 1, pk[1]) != 0);

    /*
     * A key whose y is not below p. A signature that merely fails would
     * prove nothing about the check, so this one VERIFIES if the check is
     * missing: the key is the point (sqrt(-1), 0), of order four, written
     * with y = p rather than y = 0, and the signature was searched for on
     * the host (tools/edncan.py, RFC 8032's reference arithmetic) so that
     * k is a multiple of four and [k]A vanishes.
     */
    {
        static const uint8_t mm[7] = { 'm', 'u', 'l', 'l', 'i', 'o', 'n' };

        tk[0] = 0xed;
        for (i = 1; i < 31; i++) tk[i] = 0xff;
        tk[31] = 0x7f;
        unhex("d4b4f578 4868c302 04032467 17ec169f f79e2660 8ea126a1 ab69ee77 d1b16712"
              "03000000 00000000 00000000 00000000 00000000 00000000 00000000 00000000",
              t, 64);
        check_true("ed25519 refuses a key whose y is not below p",
                   ed25519_verify(t, mm, 7, tk) != 0);
    }
}

static void test_random(void)
{
    uint8_t a[32], b[32];
    int i, same = 1;

    crypto_random(a, sizeof(a));
    crypto_random(b, sizeof(b));

    for (i = 0; i < 32; i++) if (a[i] != b[i]) same = 0;

    /*
     * This proves the generator is not stuck. It does NOT prove the
     * output is unpredictable, and no check run on this machine could -
     * which is the whole reason the line below says where the entropy
     * came from rather than declaring the matter settled.
     */
    check_true("crypto_random does not repeat itself", !same);
}

/* ------------------------------------------------------------------ */

/*
 * SMB's primitives, milestone 42. MD4 and MD5 are RFC 1320 and 1321's own
 * cases, the eighty-digit one crossing a block; HMAC-MD5 is RFC 2202, the
 * third case a key longer than a block; RC4 is RFC 6229's keystream for a
 * forty-bit and a 128-bit key; AES-CMAC is RFC 4493 at all four lengths.
 * Every one was computed by OpenSSL on the host before it was written
 * here. The NTLMv2 case is MS-NLMP 4.2.4's: the NT hash of "Password",
 * the response key, the proof and the session key, which says MD4, the
 * UTF-16 and HMAC-MD5 agree with each other as NTLM uses them. The KDF
 * value was printed by Python's hmac, which says only that the bytes are
 * put together as written - what says they are SMB's is a server
 * accepting what is signed with them.
 */
static void test_smbcrypto(void)
{
    static const char *d80 = "1234567890123456789012345678901234567890"
                             "1234567890123456789012345678901234567890";
    static uint8_t buf[128];
    uint8_t out[32], k[80], nt[16], rk[16], ui[32];
    uint32_t n, i;

    md4_hash("", 0, out);
    check("md4 empty", out, "31d6cfe0d16ae931b73c59d7e0c089c0", 16);
    md4_hash("abc", 3, out);
    check("md4 abc", out, "a448017aaf21d8525fc10ae87aa6729d", 16);
    md4_hash(d80, 80, out);
    check("md4 80", out, "e33b4ddc9c38f2199c3e7b164fcc0536", 16);
    md5_hash("", 0, out);
    check("md5 empty", out, "d41d8cd98f00b204e9800998ecf8427e", 16);
    md5_hash("abc", 3, out);
    check("md5 abc", out, "900150983cd24fb0d6963f7d28e17f72", 16);
    md5_hash(d80, 80, out);
    check("md5 80", out, "57edf4a22be3c955ac49da2e2107b67a", 16);

    n = fill(k, 16, 0x0b);
    hmac_md5(k, n, "Hi There", 8, out);
    check("hmac-md5 rfc2202 1", out, "9294727a3638bb1c13f48ef8158bfc9d", 16);
    n = copy_str(k, "Jefe");
    hmac_md5(k, n, "what do ya want for nothing?", 28, out);
    check("hmac-md5 rfc2202 2", out, "750c783e6ab0b503eaa86e310a5db738", 16);
    n = fill(k, 80, 0xaa);
    hmac_md5(k, n, "Test Using Larger Than Block-Size Key - Hash Key First",
             54, out);
    check("hmac-md5 rfc2202 6", out, "6b1ab7fe4bd7bf8f0b62e6ce61b9d0cd", 16);

    for (i = 0; i < 5; i++) k[i] = (uint8_t)(i + 1);
    fill(buf, 32, 0);
    rc4(k, 5, buf, out, 32);
    check("rc4 40-bit", out, "b2396305f03dc027ccc3524a0a1118a8"
                             "6982944f18fc82d589c403a47a0d0919", 32);
    for (i = 0; i < 16; i++) k[i] = (uint8_t)(i + 1);
    rc4(k, 16, buf, out, 16);
    check("rc4 128-bit", out, "9ac7cc9a609d1ef7b2932899cde41b97", 16);

    unhex("2b7e151628aed2a6abf7158809cf4f3c", k, 16);
    unhex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51"
          "30c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710",
          buf, 64);
    aes_cmac(k, buf, 0, out);
    check("cmac 0", out, "bb1d6929e95937287fa37d129b756746", 16);
    aes_cmac(k, buf, 16, out);
    check("cmac 16", out, "070a16b46b4d4144f79bdd9dd04a287c", 16);
    aes_cmac(k, buf, 40, out);
    check("cmac 40", out, "dfa66747de9ae63030ca32611497c827", 16);
    aes_cmac(k, buf, 64, out);
    check("cmac 64", out, "51f0bebf7e3b9d92fc49741779363cfe", 16);

    /* MS-NLMP 4.2.4: user "User", domain "Domain", password "Password". */
    for (i = 0; i < 8; i++) {
        ui[2 * i] = (uint8_t)"Password"[i];
        ui[2 * i + 1] = 0;
    }
    md4_hash(ui, 16, nt);
    check("nt hash", nt, "a4f49c406510bdcab6824ee7c30fd852", 16);
    n = 0;
    for (i = 0; "USERDomain"[i]; i++) {
        ui[n++] = (uint8_t)"USERDomain"[i];
        ui[n++] = 0;
    }
    hmac_md5(nt, 16, ui, n, rk);
    check("ntowfv2", rk, "0c868a403bfd7a93a3001ef22ef02e3f", 16);
    n = unhex("0123456789abcdef"
              "0101000000000000" "0000000000000000" "aaaaaaaaaaaaaaaa"
              "00000000"
              "02000c0044006f006d00610069006e00"
              "01000c005300650072007600650072000000000000000000", buf, 128);
    hmac_md5_2(rk, 16, buf, 8, buf + 8, n - 8, out);
    check("ntlmv2 proof", out, "68cd0ab851e51c96aabc927bebef6a1c", 16);
    hmac_md5(rk, 16, out, 16, out + 16);
    check("ntlmv2 session key", out + 16, "8de40ccadbc14a82f15cb0ad0de95ca3",
          16);

    for (i = 0; i < 16; i++) k[i] = (uint8_t)i;
    for (i = 0; i < 64; i++) buf[i] = (uint8_t)i;
    smb_kdf(k, "SMBSigningKey", 14, buf, 64, out);
    check("smb kdf", out, "f7e5401ecc6e79ef9eab401b05004e4f", 16);

    /*
     * AES-CCM as SMB 3.0 uses it, an eleven-byte nonce and a sixteen-byte
     * tag, against Python's cryptography package, which is OpenSSL: key
     * 00..0f, nonce 20..2a, 32 bytes of associated data 40..5f, and
     * messages of 0, 5, 16 and 37 bytes of (7i + 3). Each sealed, its
     * tag compared, opened again, and opened with one bit of the tag
     * wrong - which must be refused.
     */
    {
        static const char *const ct[4] = {
            "", "dbf93ef817", "dbf93ef81720f1b23cf4688c574eded5",
            "dbf93ef81720f1b23cf4688c574eded5c6bca7356d68fe220954b92200"
            "ebcc01d66a6564dd" };
        static const char *const tg[4] = {
            "bb23f7ef1fd8cb3bc770a85a179285c3",
            "7f54dbaba7a13e3e0891f41dc8c614ca",
            "2c155b4df41736510e45c2e2ff8d5c5d",
            "50b3bc619bef2dfb7c756fd26389fd4e" };
        static const uint32_t ln[4] = { 0, 5, 16, 37 };
        static uint8_t pt[48], c2[48], back[48], aad[32], nonce[11];
        struct aes a;
        uint8_t tag[16];
        int v, good;

        for (i = 0; i < 16; i++) k[i] = (uint8_t)i;
        for (i = 0; i < 11; i++) nonce[i] = (uint8_t)(0x20 + i);
        for (i = 0; i < 32; i++) aad[i] = (uint8_t)(0x40 + i);
        aes_init(&a, k, 16);
        for (v = 0; v < 4; v++) {
            for (i = 0; i < ln[v]; i++) pt[i] = (uint8_t)(i * 7 + 3);
            aes_ccm_seal(&a, nonce, aad, 32, pt, ln[v], c2, tag);
            if (ln[v]) check("ccm ciphertext", c2, ct[v], ln[v]);
            check("ccm tag", tag, tg[v], 16);
            good = aes_ccm_open(&a, nonce, aad, 32, c2, ln[v], back, tag) == 0;
            for (i = 0; i < ln[v]; i++) if (back[i] != pt[i]) good = 0;
            tag[5] ^= 0x10;
            check_true("ccm opens its own and refuses a wrong tag", good
                       && aes_ccm_open(&a, nonce, aad, 32, c2, ln[v], back,
                                       tag) != 0);
        }
    }
}

void crypto_selftest(void)
{
    g_pass = 0;
    g_fail = 0;

    test_sha256();
    test_sha512();
    test_hmac();
    test_hkdf();
    test_aes();
    test_gcm();
    test_x25519();
    test_ed25519();
    test_smbcrypto();
    test_random();

    if (crypto_random_is_hardware())
        kprintf("crypto: entropy from the processor\n");
    else
        kprintf("crypto: NO HARDWARE ENTROPY, keys from timing jitter only "
                "- not safe against anyone who is trying\n");

    kprintf("crypto: %d of %d checks passed\n", g_pass, g_pass + g_fail);
}
