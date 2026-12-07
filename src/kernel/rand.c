/*
 * rand.c - bytes nobody can predict, which is a much harder thing to
 * provide than it looks and the one part of TLS with no test vector.
 *
 * Every other primitive in this milestone can be checked against a
 * value somebody else computed. This one cannot: the whole property
 * being asked for is that the output is NOT a function of anything
 * knowable, so a self-check can prove the plumbing works and can never
 * prove the entropy is real. That asymmetry is why this file says what
 * it is doing out loud at boot rather than quietly returning bytes.
 *
 * It matters more than it might seem. The X25519 private key and the
 * ClientHello random both come from here, and a predictable private key
 * does not weaken the encryption - it removes it. An observer who can
 * guess the key reads the session and there is no other line of defence.
 *
 * TWO SOURCES, AND ONLY ONE OF THEM IS ANY GOOD.
 *
 * RDSEED and RDRAND are the processor's own entropy, and on the hardware
 * this project targets they are usually there: RDRAND arrived with Ivy
 * Bridge in 2012, which is inside the 2011-2016 floor but not at the
 * bottom of it. A Sandy Bridge has neither.
 *
 * The fallback is timing jitter, and it is WEAK. It samples the cycle
 * counter across work whose duration varies with cache state, interrupt
 * arrival and whatever else the machine is doing. There is real entropy
 * in that and nobody sensible claims to know how much. It is here so
 * that a machine without RDRAND degrades rather than refuses, and it is
 * announced as unsafe because a quiet fallback is how a system ends up
 * trusted for something it cannot do.
 *
 * Both are whitened through SHA-256 rather than used directly, and the
 * state is ratcheted after every block, so reading the state does not
 * reveal what was handed out before it.
 */

#include "crypto.h"
#include "cpu.h"
#include "serial.h"

static uint8_t  g_state[SHA256_LEN];
static uint64_t g_counter;
static int      g_seeded;
static int      g_hardware;

static uint64_t rdtsc(void)
{
    uint32_t lo, hi;

    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

/*
 * Both instructions report failure in the carry flag rather than by
 * blocking, because the hardware pool can be drained. Intel's guidance
 * is to retry a bounded number of times and then treat it as absent -
 * NOT to loop forever, which is how a boot hangs on a busy machine.
 */
static int rdseed64(uint64_t *out)
{
    unsigned char ok = 0;
    int i;

    for (i = 0; i < 32; i++) {
        __asm__ volatile ("rdseed %0; setc %1"
                          : "=r"(*out), "=qm"(ok) :: "cc");
        if (ok) return 1;
    }

    return 0;
}

static int rdrand64(uint64_t *out)
{
    unsigned char ok = 0;
    int i;

    for (i = 0; i < 32; i++) {
        __asm__ volatile ("rdrand %0; setc %1"
                          : "=r"(*out), "=qm"(ok) :: "cc");
        if (ok) return 1;
    }

    return 0;
}

static int hw_random(uint64_t *out)
{
    if (cpu_has(CPU_RDSEED) && rdseed64(out)) return 1;
    if (cpu_has(CPU_RDRAND) && rdrand64(out)) return 1;
    return 0;
}

/*
 * The fallback. Each sample times a loop whose length varies, and keeps
 * the difference between consecutive cycle counts. On a machine doing
 * nothing else the low bits still move, because cache misses, the
 * memory controller and interrupt arrival are not synchronised to
 * anything the code can see. How much of that is entropy and how much
 * is wishful thinking is not knowable from in here, which is the point.
 */
static void jitter(struct sha256 *s)
{
    volatile uint64_t scratch = 0;
    int i;

    for (i = 0; i < 512; i++) {
        uint64_t before = rdtsc();
        uint64_t after;
        int j, n = (int)(before & 0x3F) + 16;

        for (j = 0; j < n; j++) scratch += (uint64_t)j * 2654435761u;

        after = rdtsc();
        {
            uint64_t d = after - before;

            sha256_update(s, &d, sizeof(d));
        }
    }

    sha256_update(s, (const void *)&scratch, sizeof(scratch));
}

static void reseed(void)
{
    struct sha256 s;
    uint64_t v;
    int i;

    sha256_init(&s);

    for (i = 0; i < 32; i++)
        if (hw_random(&v)) {
            g_hardware = 1;
            sha256_update(&s, &v, sizeof(v));
        }

    /* The jitter goes in whether or not there is hardware. It cannot
       make the result worse and it is all there is otherwise. */
    jitter(&s);

    sha256_final(&s, g_state);
    g_seeded = 1;
}

void crypto_random(void *out, uint32_t len)
{
    uint8_t *p = (uint8_t *)out;

    if (!g_seeded) reseed();

    while (len) {
        struct sha256 s;
        uint8_t block[SHA256_LEN];
        uint8_t ctr[8];
        uint64_t v;
        uint32_t n, i;

        sha256_init(&s);
        sha256_update(&s, g_state, SHA256_LEN);

        for (i = 0; i < 8; i++) ctr[i] = (uint8_t)(g_counter >> (i * 8));
        g_counter++;
        sha256_update(&s, ctr, 8);

        /* A fresh hardware sample per block where there is one, so that
           knowing the state at one moment does not predict the next. */
        if (hw_random(&v)) sha256_update(&s, &v, sizeof(v));
        sha256_final(&s, block);

        /* Ratchet the state forward through a one-way function, so an
           attacker who reads it later cannot recover what was already
           handed out. */
        {
            struct sha256 r;
            uint8_t tag = 1;

            sha256_init(&r);
            sha256_update(&r, g_state, SHA256_LEN);
            sha256_update(&r, &tag, 1);
            sha256_final(&r, g_state);
        }

        n = len < SHA256_LEN ? len : SHA256_LEN;
        for (i = 0; i < n; i++) p[i] = block[i];
        p += n;
        len -= n;
    }
}

int crypto_random_is_hardware(void)
{
    if (!g_seeded) reseed();
    return g_hardware;
}
