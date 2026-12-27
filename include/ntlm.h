#ifndef WIN311_NTLM_H
#define WIN311_NTLM_H

#include "types.h"

/*
 * NTLMv2 inside SPNEGO, the way a client that is not in a domain proves
 * itself to a Windows machine or a Samba server. Milestone 42; see
 * ntlm.c. No network in it: the caller carries the tokens, so the host
 * check and a boot check can hand it a server's challenge as bytes.
 */
struct ntlm {
    /* What the person typed. A password is Windows-1252, as everything
       a Win16 program spells is, and is turned into UTF-16 here. */
    char    user[64];
    char    domain[64];
    char    password[128];

    /* Or the NT hash of it, which is all NTLMv2 needs and what a saved
       connection keeps - as Wi-Fi keeps a network's key rather than its
       passphrase. Used when HAVE_HASH is set; see ntlm_hash. */
    uint8_t nt_hash[16];
    int     have_hash;

    /* The key both ends now share: the 16 bytes SMB 2 signs with, and
       derives SMB 3's keys from. Set by ntlm_second. */
    uint8_t session_key[16];

    /* The server's names out of its challenge, for a message that has
       to say which machine refused. */
    char    server[64];

    /* Fixed by a check rather than chosen at random: the client
       challenge and the key a session hands over, and the time. Zero
       is "choose": crypto_random and the clock. */
    int     fixed;
    uint8_t client_challenge[8];
    uint8_t exported_key[16];
    uint64_t filetime;
};

/* The first token, the NEGOTIATE message wrapped in SPNEGO's
   NegTokenInit. Its length, or negative when OUT is too small. */
int ntlm_first(struct ntlm *n, uint8_t *out, int max);

/* The second, AUTHENTICATE in a NegTokenResp, answering the server's
   token IN - which holds its CHALLENGE, in SPNEGO or bare. Its length,
   or negative: -1 for a token that is not a challenge, -2 for one this
   cannot answer. */
int ntlm_second(struct ntlm *n, const uint8_t *in, int inlen,
                uint8_t *out, int max);

/* Whether the server's last SPNEGO token said no outright. */
int ntlm_rejected(const uint8_t *in, int inlen);

/* The NT hash of a Windows-1252 password: MD4 of its UTF-16. */
void ntlm_hash(const char *password, uint8_t out[16]);

void ntlm_selftest(void);

#endif
