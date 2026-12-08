/*
 * pwl.c - THE PASSWORD LIST. See pwl.h for why it exists and what it
 * promises; this is how.
 *
 * THE FILE, MULLION.PWL in the Windows directory, little-endian:
 *
 *     0   "MPWL"
 *     4   version, 1                  5..7 nought
 *     8   PBKDF2 rounds
 *    12   salt, 16 random bytes
 *    28   nonce, 12 random bytes, new at every save
 *    40   GCM tag, 16 bytes
 *    56   length of what follows
 *    60   the list, sealed: "name<TAB>value<LF>" for each entry
 *
 * Bytes 0 to 39 are the additional data, so the rounds and the salt
 * cannot be changed without the tag failing either. The rounds are in
 * the file so that a later release can ask for more without leaving an
 * older list unreadable.
 *
 * A SAVE NEVER LEAVES NO LIST. It is written to MULLION.NEW, the old
 * list removed and the new one renamed into its place; a machine
 * switched off between the two finds MULLION.NEW, which is read when
 * MULLION.PWL is not there.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#include "pwl.h"
#include "crypto.h"
#include "vfs.h"
#include "kalloc.h"
#include "serial.h"
#include "timer.h"
#include "fwcfg.h"
#include "win16seg.h"
#include "ldt.h"

/*
 * 600,000 rounds is what OWASP asks of PBKDF2-HMAC-SHA256: about half a
 * second on the oldest machine this has to run on, once, at logon - and
 * a guess at the password costs an attacker the same half second. A
 * harness may ask for fewer through fw_cfg, because the same arithmetic
 * under emulation takes many seconds.
 */
#define ROUNDS      600000
#define ENTRIES     64
#define NAME_MAX    80
#define VALUE_MAX   160
#define PLAIN_MAX   (ENTRIES * (NAME_MAX + VALUE_MAX + 2))
#define HDR         60
#define AAD         40

static char     g_name[ENTRIES][NAME_MAX];
static char     g_value[ENTRIES][VALUE_MAX];
static int      g_count;
static uint8_t  g_key[32];
static uint8_t  g_salt[16];
static uint32_t g_rounds;
static int      g_open;
static uint8_t  g_buf[HDR + PLAIN_MAX + 16];
static uint8_t  g_plain[PLAIN_MAX];

static void wipe(void *p, uint32_t n)
{
    volatile uint8_t *v = (volatile uint8_t *)p;

    while (n--) *v++ = 0;
}

/* ------------------------------------------------------------------ */
/* PBKDF2-HMAC-SHA256, with the two pads hashed once rather than once a */
/* round - which halves the work and changes nothing else.              */

static void st_copy(struct sha256 *d, const struct sha256 *s)
{
    int i;

    for (i = 0; i < 8; i++) d->h[i] = s->h[i];
    for (i = 0; i < SHA256_BLOCK; i++) d->buf[i] = s->buf[i];
    d->used = s->used;
    d->total = s->total;
}

struct hmac { struct sha256 in, out; };

static void hmac_key(struct hmac *h, const uint8_t *key, uint32_t len)
{
    uint8_t k[SHA256_BLOCK], pad[SHA256_BLOCK];
    uint32_t i;

    for (i = 0; i < SHA256_BLOCK; i++) k[i] = 0;
    if (len > SHA256_BLOCK) sha256_hash(key, len, k);
    else for (i = 0; i < len; i++) k[i] = key[i];
    for (i = 0; i < SHA256_BLOCK; i++) pad[i] = k[i] ^ 0x36;
    sha256_init(&h->in);
    sha256_update(&h->in, pad, SHA256_BLOCK);
    for (i = 0; i < SHA256_BLOCK; i++) pad[i] = k[i] ^ 0x5c;
    sha256_init(&h->out);
    sha256_update(&h->out, pad, SHA256_BLOCK);
    wipe(k, sizeof k);
    wipe(pad, sizeof pad);
}

static void hmac_run(const struct hmac *h, const uint8_t *a, uint32_t alen,
                     const uint8_t *b, uint32_t blen, uint8_t out[32])
{
    struct sha256 s;
    uint8_t inner[32];

    st_copy(&s, &h->in);
    sha256_update(&s, a, alen);
    if (blen) sha256_update(&s, b, blen);
    sha256_final(&s, inner);
    st_copy(&s, &h->out);
    sha256_update(&s, inner, 32);
    sha256_final(&s, out);
    wipe(inner, sizeof inner);
}

void pbkdf2_sha256(const uint8_t *pass, uint32_t passlen,
                   const uint8_t *salt, uint32_t saltlen, uint32_t rounds,
                   uint8_t *out, uint32_t outlen)
{
    struct hmac h;
    uint32_t block, i, j, n;

    hmac_key(&h, pass, passlen);
    for (block = 1; outlen; block++) {
        uint8_t cnt[4], u[32], t[32];

        cnt[0] = (uint8_t)(block >> 24); cnt[1] = (uint8_t)(block >> 16);
        cnt[2] = (uint8_t)(block >> 8);  cnt[3] = (uint8_t)block;
        hmac_run(&h, salt, saltlen, cnt, 4, u);
        for (j = 0; j < 32; j++) t[j] = u[j];
        for (i = 1; i < rounds; i++) {
            hmac_run(&h, u, 32, 0, 0, u);
            for (j = 0; j < 32; j++) t[j] ^= u[j];
        }
        n = outlen < 32 ? outlen : 32;
        for (j = 0; j < n; j++) *out++ = t[j];
        outlen -= n;
        wipe(u, sizeof u);
        wipe(t, sizeof t);
    }
    wipe(&h, sizeof h);
}

/* ------------------------------------------------------------------ */
/* The file                                                            */

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint32_t get32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16
         | (uint32_t)p[3] << 24;
}

static const char *path_of(const char *tail, char *out, int max)
{
    const char *d = vfs_system_dir();
    int n = 0;

    if (!d || !d[0]) return 0;
    while (*d && n < max - 14) out[n++] = *d++;
    if (n && out[n - 1] != '\\') out[n++] = '\\';
    while (*tail && n < max - 1) out[n++] = *tail++;
    out[n] = 0;
    return out;
}

/* The whole file into g_buf, from MULLION.PWL or MULLION.NEW; its length,
   or -1. */
static int read_file(void)
{
    static const char *const names[] = { "MULLION.PWL", "MULLION.NEW", 0 };
    char path[64];
    int k;

    for (k = 0; names[k]; k++) {
        struct vfs_file *f;
        int got = 0, r;

        if (!path_of(names[k], path, sizeof path)) return -1;
        if (vfs_open(path, &f) != 0) continue;
        while (got < (int)sizeof g_buf
               && (r = vfs_read(f, g_buf + got, sizeof g_buf - got)) > 0)
            got += r;
        vfs_close(f);
        if (got >= HDR) return got;
    }
    return -1;
}

int pwl_exists(void)
{
    char path[64];
    struct vfs_dirent de;

    return (path_of("MULLION.PWL", path, sizeof path)
            && vfs_stat(path, &de) == 0)
        || (path_of("MULLION.NEW", path, sizeof path)
            && vfs_stat(path, &de) == 0);
}

int pwl_unlocked(void) { return g_open; }

/* The list, out of plain text. */
static void parse(const uint8_t *p, uint32_t n)
{
    uint32_t i = 0;

    g_count = 0;
    while (i < n && g_count < ENTRIES) {
        int a = 0, b = 0;
        while (i < n && p[i] != '\t' && p[i] != '\n') {
            if (a < NAME_MAX - 1) g_name[g_count][a++] = (char)p[i];
            i++;
        }
        g_name[g_count][a] = 0;
        if (i < n && p[i] == '\t') i++;
        while (i < n && p[i] != '\n') {
            if (b < VALUE_MAX - 1) g_value[g_count][b++] = (char)p[i];
            i++;
        }
        g_value[g_count][b] = 0;
        if (i < n) i++;
        if (a) g_count++;
    }
}

/* Sealing what is in memory with the key in memory, under a new nonce,
   into a file that replaces the old one. */
static int save(void)
{
    struct aes_gcm g;
    struct vfs_file *f;
    char path[64], tmp[64];
    uint32_t n = 0;
    int i, k, ok;

    for (i = 0; i < g_count; i++) {
        for (k = 0; g_name[i][k]; k++) g_plain[n++] = (uint8_t)g_name[i][k];
        g_plain[n++] = '\t';
        for (k = 0; g_value[i][k]; k++) g_plain[n++] = (uint8_t)g_value[i][k];
        g_plain[n++] = '\n';
    }

    g_buf[0] = 'M'; g_buf[1] = 'P'; g_buf[2] = 'W'; g_buf[3] = 'L';
    g_buf[4] = 1; g_buf[5] = g_buf[6] = g_buf[7] = 0;
    put32(g_buf + 8, g_rounds);
    for (i = 0; i < 16; i++) g_buf[12 + i] = g_salt[i];
    crypto_random(g_buf + 28, 12);
    put32(g_buf + 56, n);
    aes_gcm_init(&g, g_key, 32);
    aes_gcm_seal(&g, g_buf + 28, g_buf, AAD, g_plain, n, g_buf + HDR,
                 g_buf + 40);
    wipe(&g, sizeof g);
    wipe(g_plain, n);

    if (!path_of("MULLION.NEW", tmp, sizeof tmp)
        || !path_of("MULLION.PWL", path, sizeof path))
        return -1;
    vfs_unlink(tmp);
    if (vfs_create(tmp, &f) != 0) {
        kprintf("pwl: %s would not be created\n", tmp);
        return -1;
    }
    ok = vfs_write(f, g_buf, HDR + n) == (int)(HDR + n);
    vfs_close(f);
    if (!ok) { vfs_unlink(tmp); return -1; }
    vfs_unlink(path);
    if (vfs_rename(tmp, path) != 0) {
        kprintf("pwl: %s would not be renamed\n", tmp);
        return -1;
    }
    return 0;
}

static uint32_t g_test_rounds;      /* pwl_disktest's, briefly */

static uint32_t rounds_wanted(void)
{
    int r = fwcfg_int("opt/mullion/pwlrounds");

    if (g_test_rounds) return g_test_rounds;
    return r > 0 ? (uint32_t)r : ROUNDS;
}

int pwl_create(const char *password)
{
    uint32_t len = 0;

    while (password[len]) len++;
    g_rounds = rounds_wanted();
    crypto_random(g_salt, sizeof g_salt);
    pbkdf2_sha256((const uint8_t *)password, len, g_salt, sizeof g_salt,
                  g_rounds, g_key, 32);
    g_count = 0;
    g_open = 1;
    if (save() != 0) { pwl_lock(); return -1; }
    kprintf("pwl: a password list made, %u rounds\n", g_rounds);
    return 0;
}

int pwl_unlock(const char *password)
{
    struct aes_gcm g;
    uint32_t len = 0, n, ms;
    int got, i;

    got = read_file();
    if (got < 0) return pwl_exists() ? -3 : -2;
    if (g_buf[0] != 'M' || g_buf[1] != 'P' || g_buf[2] != 'W'
        || g_buf[3] != 'L' || g_buf[4] != 1)
        return -3;
    n = get32(g_buf + 56);
    if (n > PLAIN_MAX || HDR + n > (uint32_t)got) return -3;
    g_rounds = get32(g_buf + 8);
    if (g_rounds < 1 || g_rounds > 50000000) return -3;
    for (i = 0; i < 16; i++) g_salt[i] = g_buf[12 + i];

    while (password[len]) len++;
    ms = timer_ms();
    pbkdf2_sha256((const uint8_t *)password, len, g_salt, sizeof g_salt,
                  g_rounds, g_key, 32);
    aes_gcm_init(&g, g_key, 32);
    i = aes_gcm_open(&g, g_buf + 28, g_buf, AAD, g_buf + HDR, n, g_plain,
                     g_buf + 40);
    wipe(&g, sizeof g);
    if (i != 0) {
        wipe(g_key, sizeof g_key);
        kprintf("pwl: the password did not open the list\n");
        return -1;
    }
    parse(g_plain, n);
    wipe(g_plain, n);
    g_open = 1;
    kprintf("pwl: the list is open, %d entries, %u rounds in %u ms\n",
            g_count, g_rounds, timer_ms() - ms);
    return 0;
}

void pwl_lock(void)
{
    wipe(g_key, sizeof g_key);
    wipe(g_name, sizeof g_name);
    wipe(g_value, sizeof g_value);
    g_count = 0;
    g_open = 0;
}

static int same(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static int find(const char *name)
{
    int i;

    for (i = 0; i < g_count; i++) if (same(g_name[i], name)) return i;
    return -1;
}

static int fits(const char *s, int max)
{
    int n = 0;

    for (; s[n]; n++) if (s[n] == '\t' || s[n] == '\n' || s[n] == '\r') return 0;
    return n < max;
}

int pwl_get(const char *name, char *out, int max)
{
    int i = g_open ? find(name) : -1, k;

    if (i < 0) return 0;
    for (k = 0; g_value[i][k] && k < max - 1; k++) out[k] = g_value[i][k];
    out[k] = 0;
    return 1;
}

int pwl_set(const char *name, const char *value)
{
    int i, k;

    if (!g_open || !name[0] || !fits(name, NAME_MAX)) return -1;
    if (value && !fits(value, VALUE_MAX)) return -1;
    i = find(name);
    if (!value) {
        if (i < 0) return 0;
        for (k = i; k < g_count - 1; k++) {
            int c;
            for (c = 0; c < NAME_MAX; c++) g_name[k][c] = g_name[k + 1][c];
            for (c = 0; c < VALUE_MAX; c++) g_value[k][c] = g_value[k + 1][c];
        }
        g_count--;
        wipe(g_name[g_count], NAME_MAX);
        wipe(g_value[g_count], VALUE_MAX);
    } else {
        if (i < 0) {
            if (g_count >= ENTRIES) return -1;
            i = g_count++;
            for (k = 0; name[k]; k++) g_name[i][k] = name[k];
            g_name[i][k] = 0;
        }
        for (k = 0; value[k]; k++) g_value[i][k] = value[k];
        g_value[i][k] = 0;
    }
    return save();
}

/* ------------------------------------------------------------------ */
/* The self-check: the derivation against published vectors, and the   */
/* sealing in memory - nothing here touches a disk.                     */

static int hexeq(const uint8_t *b, const char *hex, int n)
{
    int i;

    for (i = 0; i < n; i++) {
        int hi = hex[2 * i], lo = hex[2 * i + 1];
        int v = ((hi <= '9' ? hi - '0' : hi - 'a' + 10) << 4)
              | (lo <= '9' ? lo - '0' : lo - 'a' + 10);
        if (b[i] != v) return 0;
    }
    return 1;
}

void pwl_selftest(void)
{
    uint8_t out[40], key[32], plain[16], sealed[16], tag[16], back[16];
    uint8_t nonce[12] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
    struct aes_gcm g;
    unsigned score = 0;
    uint32_t ms;
    int i;

    /* PBKDF2-HMAC-SHA256's published vectors: RFC 7914 section 11's one
       round, and the widely used two and 4096 rounds, the last asking
       for 40 bytes so that a second block is made - checked against
       Python's hashlib before being written here. */
    pbkdf2_sha256((const uint8_t *)"passwd", 6, (const uint8_t *)"salt", 4,
                  1, out, 32);
    if (hexeq(out, "55ac046e56e3089fec1691c22544b605f94185216dde0465e68b9d57c20dacbc", 32))
        score |= 1;
    pbkdf2_sha256((const uint8_t *)"password", 8, (const uint8_t *)"salt", 4,
                  2, out, 32);
    if (hexeq(out, "ae4d0c95af6b46d32d0adff928f06dd02a303f8ef3c251dfd6e2d85a95474c43", 32))
        score |= 2;
    pbkdf2_sha256((const uint8_t *)"password", 8, (const uint8_t *)"salt", 4,
                  4096, out, 40);
    if (hexeq(out, "c5e478d59288c841aa530db6845c4c8d962893a001ce4e11a4963873aa98134a", 32))
        score |= 4;

    /* Sealed, opened; one bit wrong in the key, the text or the header
       each refused. */
    ms = timer_ms();
    pbkdf2_sha256((const uint8_t *)"letmein", 7, nonce, 12, 10000, key, 32);
    ms = timer_ms() - ms;
    for (i = 0; i < 16; i++) plain[i] = (uint8_t)("wifi:Home\tabcdef"[i]);
    aes_gcm_init(&g, key, 32);
    aes_gcm_seal(&g, nonce, (const uint8_t *)"MPWL", 4, plain, 16, sealed, tag);
    if (aes_gcm_open(&g, nonce, (const uint8_t *)"MPWL", 4, sealed, 16, back,
                     tag) == 0 && back[0] == 'w' && back[15] == 'f')
        score |= 8;
    sealed[3] ^= 1;
    if (aes_gcm_open(&g, nonce, (const uint8_t *)"MPWL", 4, sealed, 16, back,
                     tag) != 0)
        score |= 16;
    sealed[3] ^= 1;
    if (aes_gcm_open(&g, nonce, (const uint8_t *)"MPWX", 4, sealed, 16, back,
                     tag) != 0)
        score |= 32;
    key[0] ^= 1;
    aes_gcm_init(&g, key, 32);
    if (aes_gcm_open(&g, nonce, (const uint8_t *)"MPWL", 4, sealed, 16, back,
                     tag) != 0)
        score |= 64;
    wipe(&g, sizeof g);
    wipe(key, sizeof key);

    kprintf("pwl: selftest %s, %u of 127; 10000 rounds took %u ms, so %u "
            "would take %u ms\n", score == 127 ? "OK" : "WRONG", score, ms,
            ROUNDS, ms * (ROUNDS / 10000));
}

/*
 * The list through the disk: made, an entry saved, shut, a wrong
 * password refused, opened with the right one, the entry read back, and
 * the file searched for the entry's value in plain text. Only on a
 * Windows directory whose volume is this project's, and only where there
 * is no list already - somebody's real list is never touched - and what
 * it made it removes.
 */
static int file_has(const char *needle)
{
    int got = read_file(), i, k;

    for (i = 0; i < got; i++) {
        for (k = 0; needle[k] && i + k < got && g_buf[i + k] == (uint8_t)needle[k]; k++) { }
        if (!needle[k]) return 1;
    }
    return 0;
}

void pwl_disktest(void)
{
    static const char secret[] = "the-value-nobody-may-read";
    char path[64], out[64];
    const char *d = vfs_system_dir();
    struct vfs_mount *m;
    unsigned score = 0;

    if (!d || !d[0] || !(m = vfs_by_letter(d[0])) || !vfs_label_is_ours(m->label)
        || m->read_only) {
        kprintf("pwl: disk check skipped, no volume of ours to write to\n");
        return;
    }
    if (pwl_exists()) {
        kprintf("pwl: disk check skipped, a password list is already there\n");
        return;
    }
    g_test_rounds = 1000;
    if (pwl_create("correct horse") == 0) score |= 1;
    if (pwl_set("test:entry", secret) == 0) score |= 2;
    pwl_lock();
    if (!pwl_get("test:entry", out, sizeof out)) score |= 4;
    if (pwl_unlock("wrong horse") == -1 && !pwl_unlocked()) score |= 8;
    if (pwl_unlock("correct horse") == 0 && pwl_get("test:entry", out, sizeof out)
        && same(out, secret))
        score |= 16;
    if (pwl_exists() && !file_has(secret) && !file_has("test:entry")) score |= 32;
    /* a new password: refused with a wrong old one, taken with the
       right one, and the entry still there under the new one only */
    if (pwl_change("wrong horse", "battery staple") == -1
        && pwl_change("correct horse", "battery staple") == 0)
        score |= 64;
    pwl_lock();
    if (pwl_unlock("correct horse") == -1
        && pwl_unlock("battery staple") == 0
        && pwl_get("test:entry", out, sizeof out) && same(out, secret))
        score |= 128;
    if (pwl_set("test:entry", NULL) == 0 && !pwl_get("test:entry", out, sizeof out))
        score |= 256;
    g_test_rounds = 0;
    if (pwl_delete() == 0 && !pwl_exists() && !pwl_unlocked()) score |= 512;
    (void)path;
    kprintf("pwl: disk check %s, %u of 1023\n", score == 1023 ? "OK" : "WRONG",
            score);
}

/* ------------------------------------------------------------------ */
/* Changing the password, and taking the list away                     */

/*
 * The old password is asked for even when the list is open: whoever is
 * at the machine while somebody is away from it must not be able to
 * take the list over. A new salt with the new password, the same
 * entries, sealed again.
 */
int pwl_change(const char *old_password, const char *new_password)
{
    uint8_t check[32];
    uint32_t len = 0;
    int r, i, diff = 0;

    if (!pwl_exists()) return -2;
    if (!g_open) {
        r = pwl_unlock(old_password);
        if (r != 0) return r == -1 ? -1 : -2;
    } else {
        while (old_password[len]) len++;
        pbkdf2_sha256((const uint8_t *)old_password, len, g_salt,
                      sizeof g_salt, g_rounds, check, 32);
        for (i = 0; i < 32; i++) diff |= check[i] ^ g_key[i];
        wipe(check, sizeof check);
        if (diff) return -1;
    }
    len = 0;
    while (new_password[len]) len++;
    g_rounds = rounds_wanted();
    crypto_random(g_salt, sizeof g_salt);
    pbkdf2_sha256((const uint8_t *)new_password, len, g_salt, sizeof g_salt,
                  g_rounds, g_key, 32);
    if (save() != 0) return -4;
    kprintf("pwl: the password list has a new password\n");
    return 0;
}

int pwl_delete(void)
{
    char path[64];

    pwl_lock();
    if (path_of("MULLION.PWL", path, sizeof path)) vfs_unlink(path);
    if (path_of("MULLION.NEW", path, sizeof path)) vfs_unlink(path);
    kprintf("pwl: the password list was deleted\n");
    return pwl_exists() ? -1 : 0;
}

int pwl_count(void) { return g_open ? g_count : 0; }

/* A string out of a far pointer, bounded by its segment. */
static int far_str(DWORD fp, char *out, int max)
{
    const char *s = (const char *)w16_ptr(fp);
    uint16_t sel = (uint16_t)(fp >> 16), off = (uint16_t)fp;
    uint32_t lim = ldt_limit(sel), room = off > lim ? 0 : lim - off + 1;
    int i;

    if (!s) return 0;
    for (i = 0; i < max - 1 && (uint32_t)i < room && s[i]; i++) out[i] = s[i];
    out[i] = 0;
    return 1;
}

WORD W16PwlGetState(void)
{
    return g_open ? 2 : pwl_exists() ? 1 : 0;
}

WORD W16PwlCount(void) { return (WORD)pwl_count(); }

/* 0 changed; 1 the old password is wrong; 2 no list; 3 the new one is
   empty; 4 not written. */
WORD W16PwlChange(DWORD old_password, DWORD new_password)
{
    char a[128], b[128];
    int r;

    if (!far_str(old_password, a, sizeof a) || !far_str(new_password, b, sizeof b))
        return 2;
    if (!b[0]) { wipe(a, sizeof a); return 3; }
    r = pwl_change(a, b);
    wipe(a, sizeof a);
    wipe(b, sizeof b);
    return r == 0 ? 0 : r == -1 ? 1 : r == -2 ? 2 : 4;
}

WORD W16PwlCreate(DWORD password)
{
    char a[128];
    int r;

    if (!far_str(password, a, sizeof a) || !a[0] || pwl_exists()) return 4;
    r = pwl_create(a);
    wipe(a, sizeof a);
    return r == 0 ? 0 : 4;
}

BOOL W16PwlDelete(void)
{
    return pwl_delete() == 0;
}
