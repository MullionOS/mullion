/*
 * THE CIPHERS THIS PORT LEAVES OUT: WEP, TKIP and 802.11w's BIP.
 *
 * WPA2 with CCMP is what every network a person would join today offers,
 * and WEP and TKIP are broken - so a network that asks for one of them is
 * refused here rather than joined insecurely. BIP protects management
 * frames and is optional on a WPA2 network; refusing its key makes
 * net80211 go without it.
 *
 * Each set_key answers an error, which net80211 reads as "this cipher is
 * not available"; an encrypt or decrypt that is reached anyway drops the
 * frame, because a frame sent in the clear when a key was asked for is
 * the one thing that must not happen.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#include <sys/param.h>
#include <sys/mbuf.h>
#include <net/if.h>
#include <net/if_media.h>
#include <netinet/if_ether.h>
#include <net80211/ieee80211_var.h>
#include <net80211/ieee80211_crypto.h>

int ieee80211_wep_set_key(struct ieee80211com *ic, struct ieee80211_key *k)
{
    return ENOTSUP;
}

void ieee80211_wep_delete_key(struct ieee80211com *ic, struct ieee80211_key *k) { }

struct mbuf *ieee80211_wep_encrypt(struct ieee80211com *ic, struct mbuf *m,
                                   struct ieee80211_key *k)
{
    m_freem(m);
    return NULL;
}

struct mbuf *ieee80211_wep_decrypt(struct ieee80211com *ic, struct mbuf *m,
                                   struct ieee80211_key *k)
{
    m_freem(m);
    return NULL;
}

int ieee80211_tkip_set_key(struct ieee80211com *ic, struct ieee80211_key *k)
{
    return ENOTSUP;
}

void ieee80211_tkip_delete_key(struct ieee80211com *ic, struct ieee80211_key *k) { }

struct mbuf *ieee80211_tkip_encrypt(struct ieee80211com *ic, struct mbuf *m,
                                    struct ieee80211_key *k)
{
    m_freem(m);
    return NULL;
}

int ieee80211_tkip_get_tsc(uint64_t *prsc, uint64_t **prsc0, struct mbuf *m,
                           struct ieee80211_key *k)
{
    return EINVAL;
}

struct mbuf *ieee80211_tkip_decrypt(struct ieee80211com *ic, struct mbuf *m,
                                    struct ieee80211_key *k)
{
    m_freem(m);
    return NULL;
}

int ieee80211_bip_set_key(struct ieee80211com *ic, struct ieee80211_key *k)
{
    return ENOTSUP;
}

void ieee80211_bip_delete_key(struct ieee80211com *ic, struct ieee80211_key *k) { }

struct mbuf *ieee80211_bip_encap(struct ieee80211com *ic, struct mbuf *m,
                                 struct ieee80211_key *k)
{
    m_freem(m);
    return NULL;
}

struct mbuf *ieee80211_bip_decap(struct ieee80211com *ic, struct mbuf *m,
                                 struct ieee80211_key *k)
{
    m_freem(m);
    return NULL;
}
