/*
 * WI-FI: FINDING THE CARD, JOINING A NETWORK, AND THE THREAD THE STACK
 * RUNS ON.
 *
 * OpenBSD attaches a driver through autoconf and is configured by
 * ifconfig; neither exists here, so this file is both. It finds an Intel
 * card a ported driver - iwn or iwm - matches, attaches it, and makes the
 * same requests ifconfig would - SIOCS80211NWID, SIOCS80211WPAPSK,
 * SIOCS80211WPAPARMS and SIOCSIFFLAGS - with what C:\WIN311\WIFI.INI
 * says:
 *
 *     [Network]
 *     SSID=HomeNetwork
 *     Passphrase=correct horse battery staple
 *
 * With no SSID the card is brought up anyway and net80211 scans; what it
 * finds is printed every ten seconds, which is the first thing a boot on
 * a new machine needs to say.
 *
 * Everything runs on one kernel thread, wifi_main: the driver's attach,
 * the firmware load, the timeouts and tasks net80211 schedules, and the
 * DHCP that follows a join. Only the card's interrupt runs elsewhere.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#include <sys/param.h>
#include <sys/mbuf.h>
#include <sys/tree.h>
#include <net/if.h>
#include <net/if_media.h>
#include <netinet/if_ether.h>
#include <dev/pci/pcivar.h>
#include <net80211/ieee80211_var.h>
#include <net80211/ieee80211_ioctl.h>
#include <net80211/ieee80211_amrr.h>
#include <net80211/ieee80211_ra.h>
#include <net80211/ieee80211_radiotap.h>
#include <crypto/md5.h>
#include <crypto/sha1.h>
#include <crypto/sha2.h>
#include <crypto/hmac.h>
#include "wifi_kern.h"

void bsd_run_timers(void);
void bsd_run_mountroot(void);
void bsd_run_link(void);
void bsd_preload_firmware(const char *prefix);
struct ifnet *bsd_attached_ifp(void);
extern unsigned long g_intr_real, g_intr_polled;
extern int g_intr_irq;

extern const struct cfattach iwn_ca, iwm_ca, iwx_ca;
void iwn_diag_attach(struct device *self);
void iwn_diag_report(void);
void iwn_use_software_ccmp(int on);   /* iwndiag.c, through iwnhook.h */
void iwn_use_bt_coex(int on);         /* iwndiag.c */
void bsd_mem_counts(unsigned long *blocks, unsigned long *bytes,
                    unsigned long *mbufs);

/* In the Windows directory, wherever vfs.c found it. */
static const char *wifi_ini(void)
{
    static char path[32];

    return wk_sys_path("WIFI.INI", path, sizeof path);
}

#define WIFI_INI (wifi_ini())

typedef int  (*match_fn)(struct device *, void *, void *);
typedef void (*attach_fn)(struct device *, struct device *, void *);

/*
 * A WPA passphrase becomes the 256-bit key by PBKDF2-HMAC-SHA1 over the
 * SSID, 4096 rounds - IEEE 802.11i, annex H. ifconfig does this in user
 * space on OpenBSD; the kernel only ever sees the key.
 */
static void wpa_psk(const char *pass, const uint8_t *ssid, int ssidlen,
                    uint8_t out[32])
{
    uint8_t block[SHA1_DIGEST_LENGTH * 2];
    int b;

    for (b = 1; b <= 2; b++) {
        HMAC_SHA1_CTX ctx;
        uint8_t u[SHA1_DIGEST_LENGTH], t[SHA1_DIGEST_LENGTH];
        uint8_t cnt[4] = { 0, 0, 0, (uint8_t)b };
        int i, j;

        HMAC_SHA1_Init(&ctx, (const uint8_t *)pass, strlen(pass));
        HMAC_SHA1_Update(&ctx, ssid, ssidlen);
        HMAC_SHA1_Update(&ctx, cnt, 4);
        HMAC_SHA1_Final(u, &ctx);
        memcpy(t, u, sizeof t);
        for (i = 1; i < 4096; i++) {
            HMAC_SHA1_Init(&ctx, (const uint8_t *)pass, strlen(pass));
            HMAC_SHA1_Update(&ctx, u, sizeof u);
            HMAC_SHA1_Final(u, &ctx);
            for (j = 0; j < SHA1_DIGEST_LENGTH; j++) t[j] ^= u[j];
        }
        memcpy(block + (b - 1) * SHA1_DIGEST_LENGTH, t, SHA1_DIGEST_LENGTH);
    }
    memcpy(out, block, 32);
    explicit_bzero(block, sizeof block);
}

static int wifi_ioctl(struct ifnet *ifp, u_long cmd, void *data)
{
    int s = splnet();
    int e = ifp->if_ioctl(ifp, cmd, (caddr_t)data);

    splx(s);
    if (e && e != ENETRESET)
        printf("%s: request 0x%lx answered %d\n", ifp->if_xname, cmd, e);
    return e;
}

/* What WIFI.INI said, read by wifi_start on the boot thread - or, since
   the password list (pwl.h), the network's key itself, g_key, when
   g_haskey says so. */
static char g_ssid[40], g_pass[80];
static uint8_t g_key[32];
static int g_haskey;

/*
 * And, if it names one, the only CHANNEL to join on: `Channel=6`. A router
 * that offers one name on both bands is joined on whichever is louder,
 * which is the 5 GHz one; this is how a 2.4 GHz join is asked for, as
 * `ifconfig iwn0 chan 6` would. Absent or 0, any channel.
 */
static int g_chan;

/*
 * **THE SNIFFER.** Asked for on the boot line - see wifi_monitor_request
 * in wifi_kern.h - and built from iwm's own monitor mode, which sets the
 * firmware's filters to pass everything on the channel, control frames
 * included. What it cannot see is a frame with a bad checksum: iwm drops
 * those before net80211 is told. Every frame that reaches
 * ieee80211_inputm passes through wifi_sniff_inputm on the way, by
 * iwmhook.h, and the ones to or from the station WIFI.INI names are
 * logged one line each, with the card's own microsecond timestamp.
 */
static int wifi_configure(struct ieee80211com *ic);
static int g_monitor_req = -1;          /* -1 off; 0 channel from WIFI.INI */
static int g_monitor;                   /* the channel, once it is on */
static uint8_t g_mon_station[6];
static int g_mon_have_station;
static unsigned long g_mon_frames, g_mon_logged;

void wifi_monitor_request(int channel)
{
    g_monitor_req = channel > 0 ? channel : 0;
}

/* "a0:88:b4:43:9f:7c" into six bytes, or 0. */
static int parse_mac(const char *s, uint8_t out[6])
{
    int i, v, d;

    for (i = 0; i < 6; i++) {
        v = 0;
        for (d = 0; d < 2; d++, s++) {
            int c = *s;

            v <<= 4;
            if (c >= '0' && c <= '9') v |= c - '0';
            else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
            else return 0;
        }
        out[i] = (uint8_t)v;
        if (i < 5 && *s++ != ':') return 0;
    }
    return 1;
}

static const char *frame_name(uint8_t fc0)
{
    static const char *const mgt[16] = {
        "assoc req", "assoc resp", "reassoc req", "reassoc resp",
        "probe req", "probe resp", "mgmt 6", "mgmt 7", "beacon", "atim",
        "disassoc", "auth", "deauth", "action", "action noack", "mgmt 15",
    };
    static const char *const ctl[16] = {
        "ctl 0", "ctl 1", "ctl 2", "ctl 3", "ctl 4", "ctl 5", "ctl 6",
        "ctl wrapper", "block ack req", "block ack", "ps-poll", "rts", "cts",
        "ACK", "cf-end", "cf-end ack",
    };
    static const char *const dat[16] = {
        "data", "data+cf", "data+cf", "data+cf", "null", "null+cf", "null+cf",
        "null+cf", "QoS data", "QoS data+cf", "QoS data+cf", "QoS data+cf",
        "QoS null", "data 13", "QoS null+cf", "QoS null+cf",
    };
    unsigned sub = fc0 >> 4;

    switch (fc0 & IEEE80211_FC0_TYPE_MASK) {
    case IEEE80211_FC0_TYPE_MGT:  return mgt[sub];
    case IEEE80211_FC0_TYPE_CTL:  return ctl[sub];
    case IEEE80211_FC0_TYPE_DATA: return dat[sub];
    }
    return "reserved";
}

void wifi_sniff_inputm(struct ifnet *ifp, struct mbuf *m,
                       struct ieee80211_node *ni,
                       struct ieee80211_rxinfo *rxi, struct mbuf_list *ml)
{
    if (g_monitor && m && m->m_len >= 10) {
        const uint8_t *f = mtod(m, const uint8_t *);
        int has2 = m->m_len >= 16 &&
                   !((f[0] & IEEE80211_FC0_TYPE_MASK) ==
                         IEEE80211_FC0_TYPE_CTL &&
                     ((f[0] >> 4) == 12 || (f[0] >> 4) == 13));
        int mine = !g_mon_have_station ||
                   memcmp(f + 4, g_mon_station, 6) == 0 ||
                   (has2 && memcmp(f + 10, g_mon_station, 6) == 0);
        int beacon = (f[0] & 0xfc) == 0x80;

        g_mon_frames++;
        if (mine && !(beacon && !g_mon_have_station)) {
            char a2[24];

            g_mon_logged++;
            if (has2) snprintf(a2, sizeof a2, " from %s", ether_sprintf(
                                   (u_char *)(uintptr_t)(f + 10)));
            else a2[0] = 0;
            printf("mon: %10u us %-13s fc %02x %02x%s%s%s%s len %3d to %s%s "
                   "seq %4u, signal %d\n",
                   (unsigned)rxi->rxi_tstamp, frame_name(f[0]), f[0], f[1],
                   (f[1] & IEEE80211_FC1_RETRY) ? " retry" : "",
                   (f[1] & IEEE80211_FC1_PROTECTED) ? " prot" : "",
                   (f[1] & IEEE80211_FC1_DIR_TODS) ? " tods" : "",
                   (f[1] & IEEE80211_FC1_DIR_FROMDS) ? " fromds" : "",
                   m->m_pkthdr.len, ether_sprintf((u_char *)(uintptr_t)(f + 4)),
                   a2,
                   m->m_len >= 24 && (f[0] & IEEE80211_FC0_TYPE_MASK) !=
                       IEEE80211_FC0_TYPE_CTL
                       ? (unsigned)(letoh16(*(const uint16_t *)(f + 22)) >> 4)
                       : 0u,
                   rxi->rxi_rssi);
        }
    }
    ieee80211_inputm(ifp, m, ni, rxi, ml);
}

/* Instead of a join: monitor mode on one channel, which iwm takes to RUN
   by itself once the interface is up. */
static void wifi_monitor_setup(struct ieee80211com *ic)
{
    struct ifnet *ifp = &ic->ic_if;
    struct ieee80211chanreq cr;

    if (!(ic->ic_caps & IEEE80211_C_MONITOR)) {
        printf("%s: this card has no monitor mode, joining as usual\n",
               ifp->if_xname);
        g_monitor = 0;
        wifi_configure(ic);
        return;
    }
    ic->ic_opmode = IEEE80211_M_MONITOR;
    /* net80211 works out which channels are usable when the driver
       attaches - before iwm has read its channel table off the card -
       and again when a scan begins. A monitor never scans, so without
       this every channel is refused, which is what the first sniffer
       boot said. */
    ieee80211_setmode(ic, IEEE80211_MODE_AUTO);
    memset(&cr, 0, sizeof cr);
    strlcpy(cr.i_name, ifp->if_xname, sizeof cr.i_name);
    cr.i_channel = (uint16_t)g_monitor;
    if (wifi_ioctl(ifp, SIOCS80211CHANNEL, &cr) == EINVAL) {
        printf("%s: channel %d is not one this card may use; no monitor\n",
               ifp->if_xname, g_monitor);
        g_monitor = 0;
        ic->ic_opmode = IEEE80211_M_STA;
        wifi_configure(ic);
        return;
    }
    /* The BSS node lateattach makes is never set up: its back-pointer
       is filled in by ieee80211_setup_node, which a scan or a join
       calls, and a monitor does neither. iwm_auth hands it to
       iwm_setrates in monitor mode all the same, which reads the card
       through ni_ic - the EliteBook's first sniffer boot took a general
       protection fault there. So the node gets what a join would have
       given it: the card, the channel, our address and its rates. */
    {
        struct ieee80211_node *ni = ic->ic_bss;
        ni->ni_ic = ic;
        ni->ni_chan = ic->ic_ibss_chan;
        IEEE80211_ADDR_COPY(ni->ni_macaddr, ic->ic_myaddr);
        IEEE80211_ADDR_COPY(ni->ni_bssid, ic->ic_myaddr);
        ni->ni_rates = ic->ic_sup_rates[IEEE80211_IS_CHAN_5GHZ(ni->ni_chan)
                                        ? IEEE80211_MODE_11A
                                        : IEEE80211_MODE_11G];
        ni->ni_txrate = 0;
    }
    if (g_mon_have_station)
        printf("%s: MONITOR MODE on channel %d, logging every frame to or "
               "from %s\n", ifp->if_xname, g_monitor,
               ether_sprintf(g_mon_station));
    else
        printf("%s: MONITOR MODE on channel %d, logging every frame but "
               "beacons - WIFI.INI's [Monitor] Station names one station\n",
               ifp->if_xname, g_monitor);
}

/* WPA off, as `ifconfig iwn0 -wpa -wpakey` - for an open network, or
   none, after a join that turned it on. */
static void wifi_wpa_off(struct ifnet *ifp)
{
    struct ieee80211_wpaparams wpa;
    struct ieee80211_wpapsk psk;

    memset(&wpa, 0, sizeof wpa);
    strlcpy(wpa.i_name, ifp->if_xname, sizeof wpa.i_name);
    wifi_ioctl(ifp, SIOCS80211WPAPARMS, &wpa);
    memset(&psk, 0, sizeof psk);
    strlcpy(psk.i_name, ifp->if_xname, sizeof psk.i_name);
    wifi_ioctl(ifp, SIOCS80211WPAPSK, &psk);
}

/* The network named in WIFI.INI, handed over as ifconfig would. */
static int wifi_configure(struct ieee80211com *ic)
{
    struct ifnet *ifp = &ic->ic_if;
    char *ssid = g_ssid, *pass = g_pass;
    struct ifreq ifr;
    struct ieee80211_nwid nwid;
    struct ieee80211_wpapsk psk;
    struct ieee80211_wpaparams wpa;
    int n;

    if (!ssid[0]) {
        printf("%s: no network named in %s, scanning only\n",
               ifp->if_xname, WIFI_INI);
        return 0;
    }
    n = (int)strlen(ssid);
    if (n > IEEE80211_NWID_LEN) n = IEEE80211_NWID_LEN;

    memset(&nwid, 0, sizeof nwid);
    nwid.i_len = (uint8_t)n;
    memcpy(nwid.i_nwid, ssid, n);
    memset(&ifr, 0, sizeof ifr);
    strlcpy(ifr.ifr_name, ifp->if_xname, sizeof ifr.ifr_name);
    ifr.ifr_data = (caddr_t)&nwid;
    wifi_ioctl(ifp, SIOCS80211NWID, &ifr);

    /* Always said, pinned or not: a channel asked for once stays asked
       for in net80211 until it is asked for differently. */
    {
        struct ieee80211chanreq cr;

        memset(&cr, 0, sizeof cr);
        strlcpy(cr.i_name, ifp->if_xname, sizeof cr.i_name);
        cr.i_channel = g_chan > 0 ? (uint16_t)g_chan : IEEE80211_CHAN_ANY;
        if (wifi_ioctl(ifp, SIOCS80211CHANNEL, &cr) == EINVAL) {
            printf("%s: channel %d is not one this card may use, joining on "
                   "any\n", ifp->if_xname, g_chan);
            cr.i_channel = IEEE80211_CHAN_ANY;
            wifi_ioctl(ifp, SIOCS80211CHANNEL, &cr);
        } else if (g_chan > 0) {
            printf("%s: joining on channel %d only\n", ifp->if_xname, g_chan);
        }
    }

    if (g_haskey || pass[0]) {
        int plen = (int)strlen(pass);

        if (!g_haskey && (plen < 8 || plen > 63)) {
            printf("%s: a WPA passphrase is 8 to 63 characters, this "
                   "one is %d\n", ifp->if_xname, plen);
            return -1;
        }
        memset(&wpa, 0, sizeof wpa);
        strlcpy(wpa.i_name, ifp->if_xname, sizeof wpa.i_name);
        wpa.i_enabled = 1;
        wpa.i_protos = IEEE80211_WPA_PROTO_WPA2;
        wpa.i_akms = IEEE80211_WPA_AKM_PSK;
        wpa.i_ciphers = IEEE80211_WPA_CIPHER_CCMP;
        wpa.i_groupcipher = IEEE80211_WPA_CIPHER_CCMP;
        wifi_ioctl(ifp, SIOCS80211WPAPARMS, &wpa);

        memset(&psk, 0, sizeof psk);
        strlcpy(psk.i_name, ifp->if_xname, sizeof psk.i_name);
        psk.i_enabled = 1;
        if (g_haskey) memcpy(psk.i_psk, g_key, sizeof psk.i_psk);
        else wpa_psk(pass, (const uint8_t *)ssid, n, psk.i_psk);
        explicit_bzero(g_pass, sizeof g_pass);
        explicit_bzero(g_key, sizeof g_key);
        g_haskey = 0;
        wifi_ioctl(ifp, SIOCS80211WPAPSK, &psk);
        explicit_bzero(&psk, sizeof psk);
        printf("%s: joining \"%s\" with WPA2-PSK\n", ifp->if_xname, ssid);
    } else {
        wifi_wpa_off(ifp);
        printf("%s: joining open network \"%s\"\n", ifp->if_xname, ssid);
    }
    return 0;
}

/*
 * **net80211's OWN COUNTERS, WHEN THEY MOVE.** A frame the driver hands
 * up can still be dropped inside net80211 - outside a block-ack window,
 * from the wrong BSS, unencrypted where a key is in force - and those
 * drops count in ic_stats and nowhere else. The ProBook's router got our
 * DHCP request, checked the address it would offer, and the offer never
 * arrived; every driver drop counts an error and none did. So the
 * counters that changed are printed by name. The names are generated
 * from struct ieee80211_stats, and the assertion is what says the struct
 * is still 73 32-bit counters in that order.
 */
static const char *const STAT_NAMES[] = {
    "rx_badversion",
    "rx_tooshort",
    "rx_wrongbss",
    "rx_dup",
    "rx_wrongdir",
    "rx_mcastecho",
    "rx_notassoc",
    "rx_nowep",
    "rx_unencrypted",
    "rx_wepfail",
    "rx_decap",
    "rx_mgtdiscard",
    "rx_ctl",
    "rx_rstoobig",
    "rx_elem_missing",
    "rx_elem_toobig",
    "rx_elem_toosmall",
    "rx_badchan",
    "rx_chanmismatch",
    "rx_nodealloc",
    "rx_ssidmismatch",
    "rx_auth_unsupported",
    "rx_auth_fail",
    "rx_assoc_bss",
    "rx_assoc_notauth",
    "rx_assoc_capmismatch",
    "rx_assoc_norate",
    "rx_deauth",
    "rx_disassoc",
    "rx_badsubtype",
    "rx_nombuf",
    "rx_decryptcrc",
    "rx_ahdemo_mgt",
    "rx_bad_auth",
    "tx_nombuf",
    "tx_nonode",
    "tx_unknownmgt",
    "scan_active",
    "scan_passive",
    "node_timeout",
    "crypto_nomem",
    "rx_assoc_badrsnie",
    "rx_unauth",
    "tx_noauth",
    "rx_eapol_key",
    "rx_eapol_replay",
    "rx_eapol_badmic",
    "rx_remmicfail",
    "rx_locmicfail",
    "tkip_replays",
    "tkip_icv_errs",
    "ccmp_replays",
    "ccmp_dec_errs",
    "cmac_replays",
    "cmac_icv_errs",
    "pbac_errs",
    "ht_nego_no_mandatory_mcs",
    "ht_nego_no_basic_mcs",
    "ht_nego_bad_crypto",
    "ht_prot_change",
    "ht_rx_ba_agreements",
    "ht_tx_ba_agreements",
    "ht_rx_frame_below_ba_winstart",
    "ht_rx_frame_above_ba_winend",
    "ht_rx_ba_window_slide",
    "ht_rx_ba_window_jump",
    "ht_rx_ba_no_buf",
    "ht_rx_ba_frame_lost",
    "ht_rx_ba_window_gap_timeout",
    "ht_rx_ba_timeout",
    "ht_tx_ba_timeout",
    "vht_nego_no_mandatory_mcs",
    "vht_nego_no_basic_mcs",
};
typedef char wifi_stat_names_match[
    sizeof(struct ieee80211_stats) == nitems(STAT_NAMES) * sizeof(u_int32_t)
    ? 1 : -1];

static void wifi_stats(struct ieee80211com *ic)
{
    static u_int32_t last[nitems(STAT_NAMES)];
    const u_int32_t *now = (const u_int32_t *)&ic->ic_stats;
    char line[160];
    int at = 0;
    unsigned i;

    for (i = 0; i < nitems(STAT_NAMES); i++) {
        if (now[i] == last[i]) continue;
        last[i] = now[i];
        if (at > (int)sizeof line - 40) {
            printf("%s: net80211%s\n", ic->ic_if.if_xname, line);
            at = 0;
        }
        at += snprintf(line + at, sizeof line - at, " %s %u",
                       STAT_NAMES[i], now[i]);
    }
    if (at) printf("%s: net80211%s\n", ic->ic_if.if_xname, line);
}

/* What a scan has found, while nothing has been joined. */
static void wifi_report(struct ieee80211com *ic)
{
    struct ieee80211_node *ni;
    int count = 0;

    RBT_FOREACH(ni, ieee80211_tree, &ic->ic_tree) {
        char ssid[IEEE80211_NWID_LEN + 1];
        int n = ni->ni_esslen > IEEE80211_NWID_LEN ? IEEE80211_NWID_LEN
                                                   : ni->ni_esslen;

        if (ni == ic->ic_bss) continue;
        memcpy(ssid, ni->ni_essid, n);
        ssid[n] = 0;
        printf("%s: seen \"%s\" %s channel %u signal %u%s\n",
               ic->ic_if.if_xname, ssid, ether_sprintf(ni->ni_bssid),
               ieee80211_chan2ieee(ic, ni->ni_chan), ni->ni_rssi,
               (ni->ni_rsnprotos & IEEE80211_PROTO_RSN) ? " WPA2" :
               (ni->ni_capinfo & IEEE80211_CAPINFO_PRIVACY) ? " encrypted"
                                                           : " open");
        count++;
    }
    printf("%s: %d networks in range, state %d\n", ic->ic_if.if_xname,
           count, ic->ic_state);
}

/*
 * **THE SNAPSHOT A SETTINGS PROGRAM READS.** net80211's node tree
 * belongs to this thread, so once a second it is copied here, one entry
 * per network name - the strongest access point when several share one
 * - and wifi_networks hands out the copy under the interrupt flag. A
 * signal is a percentage: iwm reports against ic_max_rssi, iwn in dBm,
 * which is mapped the way the era's utilities did, -100 dBm to nought
 * and -50 dBm and above to a hundred.
 */
#define SNAP_MAX 48
static struct wk_net g_snap[SNAP_MAX];
static int g_snap_n;
static struct wk_status g_snap_st;
static struct ieee80211com *g_ic;

static int wifi_signal(struct ieee80211com *ic, struct ieee80211_node *ni)
{
    int r = ni->ni_rssi, q;

    if (ic->ic_max_rssi) {
        q = r * 100 / ic->ic_max_rssi;
    } else {
        int dbm = r < 128 ? -r : r - 256;

        q = 2 * (dbm + 100);
    }
    return q < 0 ? 0 : q > 100 ? 100 : q;
}

static void wifi_snapshot(struct ieee80211com *ic)
{
    struct wk_net nets[SNAP_MAX];
    struct wk_status st;
    struct ieee80211_node *ni;
    int n = 0, i, len;
    uint64_t fl;

    RBT_FOREACH(ni, ieee80211_tree, &ic->ic_tree) {
        struct wk_net e;

        len = ni->ni_esslen > IEEE80211_NWID_LEN ? IEEE80211_NWID_LEN
                                                 : ni->ni_esslen;
        if (len == 0 || ni->ni_essid[0] == 0) continue;     /* hidden */
        memset(&e, 0, sizeof e);
        memcpy(e.ssid, ni->ni_essid, len);
        memcpy(e.bssid, ni->ni_bssid, 6);
        e.channel = (uint8_t)ieee80211_chan2ieee(ic, ni->ni_chan);
        e.signal = (uint8_t)wifi_signal(ic, ni);
        e.security = (ni->ni_rsnprotos & IEEE80211_PROTO_RSN) ? WK_SEC_WPA2
                   : (ni->ni_capinfo & IEEE80211_CAPINFO_PRIVACY)
                     ? WK_SEC_OTHER : WK_SEC_OPEN;
        /* One entry a name AND A BAND: a router offering one name on
           2.4 and 5 GHz is two networks to choose between, and joining
           by name alone always took the louder. */
        for (i = 0; i < n; i++)
            if (strcmp(nets[i].ssid, e.ssid) == 0 &&
                (nets[i].channel > 14) == (e.channel > 14)) break;
        if (i < n) {
            if (e.signal > nets[i].signal) nets[i] = e;
        } else if (n < SNAP_MAX) {
            nets[n++] = e;
        }
    }

    memset(&st, 0, sizeof st);
    len = ic->ic_des_esslen > IEEE80211_NWID_LEN ? IEEE80211_NWID_LEN
                                                 : ic->ic_des_esslen;
    memcpy(st.ssid, ic->ic_des_essid, len);
    if (ic->ic_state == IEEE80211_S_RUN && ic->ic_bss) {
        st.state = WK_STATE_CONNECTED;
        st.signal = (uint8_t)wifi_signal(ic, ic->ic_bss);
        st.channel = (uint8_t)ieee80211_chan2ieee(ic, ic->ic_bss->ni_chan);
        /* No handshake on an open network, and nothing marks its port
           valid in station mode - so it is ready once it is joined. */
        st.stage = (ic->ic_bss->ni_port_valid ||
                    !(ic->ic_flags & IEEE80211_F_RSNON))
                   ? WK_STAGE_READY : WK_STAGE_KEYS;
    } else {
        st.state = len ? WK_STATE_JOINING : WK_STATE_IDLE;
        st.stage = !len ? WK_STAGE_NONE
                 : ic->ic_state == IEEE80211_S_AUTH ? WK_STAGE_AUTH
                 : ic->ic_state == IEEE80211_S_ASSOC ? WK_STAGE_ASSOC
                 : WK_STAGE_SCANNING;
    }

    fl = wk_irq_save();
    memcpy(g_snap, nets, n * sizeof nets[0]);
    g_snap_n = n;
    g_snap_st = st;
    wk_irq_restore(fl);
}

int wifi_networks(struct wk_net *out, int max)
{
    uint64_t fl = wk_irq_save();
    int n = g_snap_n < max ? g_snap_n : max;

    memcpy(out, g_snap, n * sizeof g_snap[0]);
    wk_irq_restore(fl);
    return n;
}

void wifi_status(struct wk_status *st)
{
    uint64_t fl = wk_irq_save();

    *st = g_snap_st;
    wk_irq_restore(fl);
    if (!g_ic) st->state = WK_STATE_NOCARD;
}

/*
 * **A JOIN OR A LEAVE IS A REQUEST**, carried out on this thread between
 * one turn of the loop and the next, as everything that touches the
 * stack is. The name and the passphrase are copied in under the
 * interrupt flag; the passphrase is wiped once it has become a PSK, as
 * the boot's was.
 */
#define REQ_JOIN  1
#define REQ_LEAVE 2
static volatile int g_req;
static char g_req_ssid[40], g_req_pass[80];
static uint8_t g_req_key[32];
static int g_req_chan, g_req_haskey;

int wifi_join(const char *ssid, const char *pass, int channel)
{
    uint64_t fl;
    int sl = (int)strlen(ssid), pl = pass ? (int)strlen(pass) : 0;

    if (!g_ic || sl < 1 || sl > IEEE80211_NWID_LEN) return 0;
    if (pl && (pl < 8 || pl > 63)) return 0;
    fl = wk_irq_save();
    strlcpy(g_req_ssid, ssid, sizeof g_req_ssid);
    strlcpy(g_req_pass, pass ? pass : "", sizeof g_req_pass);
    g_req_haskey = 0;
    g_req_chan = channel > 0 && channel < 256 ? channel : 0;
    g_req = REQ_JOIN;
    wk_irq_restore(fl);
    return 1;
}

/*
 * A join with the key made already. Asked for before the card has
 * attached - the password list is unlocked at logon, which may be first
 * - it waits as a request, and the stack's thread takes it with the
 * rest.
 */
int wifi_join_key(const char *ssid, const uint8_t psk[32], int channel)
{
    uint64_t fl;
    int sl = (int)strlen(ssid);

    if (sl < 1 || sl > IEEE80211_NWID_LEN) return 0;
    fl = wk_irq_save();
    strlcpy(g_req_ssid, ssid, sizeof g_req_ssid);
    g_req_pass[0] = 0;
    memcpy(g_req_key, psk, sizeof g_req_key);
    g_req_haskey = 1;
    g_req_chan = channel > 0 && channel < 256 ? channel : 0;
    g_req = REQ_JOIN;
    wk_irq_restore(fl);
    return 1;
}

void wifi_psk(const char *pass, const char *ssid, uint8_t out[32])
{
    int n = (int)strlen(ssid);

    if (n > IEEE80211_NWID_LEN) n = IEEE80211_NWID_LEN;
    wpa_psk(pass, (const uint8_t *)ssid, n, out);
}

void wifi_leave(void)
{
    if (g_ic) g_req = REQ_LEAVE;
}

static void wifi_request(struct ieee80211com *ic)
{
    struct ifnet *ifp = &ic->ic_if;
    struct ifreq ifr;
    struct ieee80211_nwid nwid;
    uint64_t fl;
    int req;

    fl = wk_irq_save();
    req = g_req;
    g_req = 0;
    if (req == REQ_JOIN) {
        strlcpy(g_ssid, g_req_ssid, sizeof g_ssid);
        strlcpy(g_pass, g_req_pass, sizeof g_pass);
        memcpy(g_key, g_req_key, sizeof g_key);
        g_haskey = g_req_haskey;
        g_chan = g_req_chan;
    }
    explicit_bzero(g_req_pass, sizeof g_req_pass);
    explicit_bzero(g_req_key, sizeof g_req_key);
    g_req_haskey = 0;
    wk_irq_restore(fl);

    memset(&ifr, 0, sizeof ifr);
    strlcpy(ifr.ifr_name, ifp->if_xname, sizeof ifr.ifr_name);
    ifp->if_flags &= ~IFF_UP;
    wifi_ioctl(ifp, SIOCSIFFLAGS, &ifr);

    if (req == REQ_JOIN) {
        printf("%s: asked to join \"%s\"\n", ifp->if_xname, g_ssid);
        wifi_configure(ic);
    } else {
        printf("%s: asked to leave the network\n", ifp->if_xname);
        g_ssid[0] = 0;
        memset(&nwid, 0, sizeof nwid);
        ifr.ifr_data = (caddr_t)&nwid;
        wifi_ioctl(ifp, SIOCS80211NWID, &ifr);
        ifr.ifr_data = NULL;
        wifi_wpa_off(ifp);
    }
    explicit_bzero(g_pass, sizeof g_pass);
    explicit_bzero(g_key, sizeof g_key);
    g_haskey = 0;

    ifp->if_flags |= IFF_UP;
    wifi_ioctl(ifp, SIOCSIFFLAGS, &ifr);
    wifi_snapshot(ic);
}

/*
 * The ported drivers, each asked about each card by its own match
 * function - so which PCI ids a driver takes is the driver's list, not a
 * copy of it here. iwn is the ProBook's Centrino 6205 and its relatives;
 * iwm the EliteBook's 8260 and the 7260 to 9560 around it; iwx, since
 * December 2026, Wi-Fi 6, 6E and 7 - the 22000 series, AX200 to AX211,
 * and BE200 - which no machine here has run.
 */
static const struct {
    const char            *name;
    const struct cfattach *ca;
    void                 (*diag)(struct device *);  /* see iwndiag.c */
    void                 (*report)(void);
    void                 (*tick)(void);             /* once a second */
} DRIVERS[] = {
    { "iwn", &iwn_ca, iwn_diag_attach, iwn_diag_report, NULL },
    { "iwm", &iwm_ca, NULL, NULL, NULL },
    { "iwx", &iwx_ca, NULL, NULL, NULL },
};

static int g_driver = -1;

static void pa_for(struct pci_attach_args *pa, void *dev)
{
    memset(pa, 0, sizeof *pa);
    pa->pa_tag = dev;
    pa->pa_id = (pcireg_t)wk_pci_vendor(dev) |
                (pcireg_t)wk_pci_device(dev) << 16;
    pa->pa_class = wk_pci_class(dev);
}

/* The first card a ported driver matches, or NULL; g_driver says which. */
static void *wifi_find(void)
{
    struct pci_attach_args pa;
    void *dev;
    int i;
    unsigned d;

    for (i = 0; (dev = wk_pci_at(i)) != NULL; i++) {
        if (wk_pci_vendor(dev) != 0x8086) continue;
        pa_for(&pa, dev);
        for (d = 0; d < nitems(DRIVERS); d++)
            if (((match_fn)DRIVERS[d].ca->ca_match)(NULL, NULL, &pa)) {
                g_driver = (int)d;
                return dev;
            }
    }
    printf("no Intel Wi-Fi card this port drives\n");
    return NULL;
}

/*
 * That card, attached. The driver's attach calls if_attach with the
 * interface inside its softc, and the interface is the first member of
 * struct ieee80211com - which is how net80211 itself turns one into the
 * other - so nothing here needs to know a softc's layout.
 */
static struct ieee80211com *wifi_attach(void *dev)
{
    static struct pci_attach_args pa;
    const struct cfattach *ca = DRIVERS[g_driver].ca;
    struct device *self;
    struct ifnet *ifp;

    pa_for(&pa, dev);
    self = malloc(ca->ca_devsize, M_DEVBUF, M_ZERO | M_NOWAIT);
    if (!self) return NULL;
    snprintf(self->dv_xname, sizeof self->dv_xname, "%s0",
             DRIVERS[g_driver].name);
    /*
     * NO SNOOP OFF, BEFORE THE DRIVER LOADS ITS FIRMWARE. A PCIe device
     * with Enable No Snoop set may read RAM past the processor's cache,
     * and everything this port hands a card - the firmware image above
     * all - is written through that cache. The ProBook's own firmware
     * left the same bit set for its sound chip, which then read stale
     * descriptors and never completed a period; a card reading a stale
     * firmware image would run, and fail in whatever it had read wrong.
     * Cleared here and said either way.
     */
    {
        uint8_t cap = wk_pci_find_cap(dev, 0x10);

        if (cap) {
            uint32_t v = wk_pci_read32(dev, cap + 8);

            if (v & 0x800)
                wk_pci_write32(dev, cap + 8, (v & 0xffff) & ~0x800u);
            printf("%s: PCIe device control 0x%04x%s, now 0x%04x\n",
                   DRIVERS[g_driver].name, (unsigned)(v & 0xffff),
                   (v & 0x800) ? " - no snoop was on" : "",
                   (unsigned)(wk_pci_read32(dev, cap + 8) & 0xffff));
        }
    }
    printf("%s at pci, 8086:%04x rev %u", self->dv_xname,
           wk_pci_device(dev), wk_pci_revision(dev));
    ((attach_fn)ca->ca_attach)(NULL, self, &pa);
    if (DRIVERS[g_driver].diag) DRIVERS[g_driver].diag(self);
    bsd_run_mountroot();

    ifp = bsd_attached_ifp();
    return ifp ? (struct ieee80211com *)ifp : NULL;
}

static void wifi_main(void *arg)
{
    struct ieee80211com *ic = wifi_attach(arg);
    struct ifnet *ifp;
    struct ifreq ifr;
    uint32_t last_sec, last_report;

    if (!ic || !ic->ic_if.if_ioctl) {
        printf("no Wi-Fi interface came up\n");
        for (;;) wk_sleep_ms(60000);
    }
    ifp = &ic->ic_if;
    g_ic = ic;

    /*
     * Management frame protection would mean BIP, which this port leaves
     * out - see ieee80211_nocrypto.c. An access point that requires it
     * cannot be joined; one that offers it is joined without.
     */
    ic->ic_caps &= ~IEEE80211_C_MFP;
    ifp->if_flags |= IFF_DEBUG;     /* net80211 narrates the join */

    if (g_monitor) wifi_monitor_setup(ic);
    else wifi_configure(ic);
    memset(&ifr, 0, sizeof ifr);
    strlcpy(ifr.ifr_name, ifp->if_xname, sizeof ifr.ifr_name);
    ifp->if_flags |= IFF_UP;
    printf("%s: bringing the interface up\n", ifp->if_xname);
    wifi_ioctl(ifp, SIOCSIFFLAGS, &ifr);

    last_sec = last_report = wk_ms();
    for (;;) {
        uint32_t now;

        bsd_poll_intr();
        if (g_req) wifi_request(ic);
        bsd_run_timers();
        if (!g_monitor) bsd_run_link();
        now = wk_ms();
        if (now - last_sec >= 1000) {
            last_sec = now;
            if (ifp->if_timer > 0 && --ifp->if_timer == 0 && ifp->if_watchdog)
                ifp->if_watchdog(ifp);
            wifi_snapshot(ic);
            if (DRIVERS[g_driver].tick) DRIVERS[g_driver].tick();
        }
        if (now - last_report >= 10000) {
            static unsigned long last_real = ~0ul, last_polled;

            last_report = now;
            if (g_intr_real != last_real || g_intr_polled != last_polled) {
                static int asked;

                /* The line has stopped and the poll has not: ask what is
                   holding it, three times, which says whether it stays. */
                if (g_intr_real == last_real && asked < 3) {
                    asked++;
                    wk_irq_report(g_intr_irq);
                }
                last_real = g_intr_real;
                last_polled = g_intr_polled;
                printf("%s: %lu interrupts from the line, %lu found by "
                       "polling\n", ifp->if_xname, last_real, last_polled);
            }
            wifi_stats(ic);
            {
                unsigned long blocks, bytes, mbufs;

                bsd_mem_counts(&blocks, &bytes, &mbufs);
                printf("%s: holding %lu KB of low memory in %lu blocks, "
                       "%lu packet buffers; %lu KB of the arena left\n",
                       ifp->if_xname, bytes / 1024, blocks, mbufs,
                       (unsigned long)(wk_low_free() / 1024));
            }
            if (DRIVERS[g_driver].report) DRIVERS[g_driver].report();
            if (g_monitor)
                printf("%s: monitor on channel %d: %lu frames heard, %lu "
                       "logged\n", ifp->if_xname, g_monitor, g_mon_frames,
                       g_mon_logged);
            if (ic->ic_state != IEEE80211_S_RUN) {
                wifi_report(ic);
            } else {
                /* Joined: what has moved since, when anything has. */
                static uint64_t last_out = ~0ull, last_in, last_err, last_ierr;

                if (ifp->if_opackets != last_out || ifp->if_ipackets != last_in
                    || ifp->if_oerrors != last_err
                    || ifp->if_ierrors != last_ierr) {
                    last_out = ifp->if_opackets;
                    last_in = ifp->if_ipackets;
                    last_err = ifp->if_oerrors;
                    last_ierr = ifp->if_ierrors;
                    printf("%s: %llu frames out, %llu in, %llu errors out, "
                           "%llu in (%u failed to decrypt, %u replays)\n",
                           ifp->if_xname, (unsigned long long)last_out,
                           (unsigned long long)last_in,
                           (unsigned long long)last_err,
                           (unsigned long long)last_ierr,
                           (unsigned)ic->ic_stats.is_ccmp_dec_errs,
                           (unsigned)ic->ic_stats.is_ccmp_replays);
                }
            }
        }
        wk_sleep_ms(5);
    }
}

/*
 * On the boot thread: everything that reads a file happens here, before
 * the stack's thread exists, because the VFS has no lock - see
 * loadfirmware in bsdglue.c. A machine with no card this port drives
 * reads nothing and starts no thread.
 */
void wired_start_thread(void);   /* wired.c */

void wifi_start(void)
{
    void *dev;

    /* A wired card's thread first, which needs none of what follows. */
    wired_start_thread();
    dev = wifi_find();

    if (!dev) return;
    if (!wk_profile_string(WIFI_INI, "Network", "SSID", g_ssid,
                           sizeof g_ssid))
        g_ssid[0] = 0;
    if (!wk_profile_string(WIFI_INI, "Network", "Passphrase", g_pass,
                           sizeof g_pass))
        g_pass[0] = 0;
    /*
     * **A KEY IN THE PASSWORD LIST WAITS FOR THE LOGON.** "*" for the
     * network in [Saved Networks] is how Wireless Networks says its key
     * is in MULLION.PWL rather than in this file (wlan.c); the boot
     * cannot open the list, so it scans and wlan_unlocked joins once
     * the person has typed the password.
     */
    if (g_ssid[0] && !g_pass[0]) {
        char v[8];

        if (wk_profile_string(WIFI_INI, "Saved Networks", g_ssid, v, sizeof v)
            && v[0] == '*' && !v[1]) {
            printf("wifi: the key for \"%s\" is in the password list; joining "
                   "when it is unlocked\n", g_ssid);
            g_ssid[0] = 0;
        }
    }
    {
        char ch[8];
        int i;

        g_chan = 0;
        if (wk_profile_string(WIFI_INI, "Network", "Channel", ch, sizeof ch))
            for (i = 0; ch[i] >= '0' && ch[i] <= '9' && g_chan < 1000; i++)
                g_chan = g_chan * 10 + (ch[i] - '0');
    }
    /* The sniffer: its channel and the one station it logs. */
    if (g_monitor_req >= 0) {
        char v[24];
        int i;

        g_monitor = g_monitor_req;
        if (!g_monitor &&
            wk_profile_string(WIFI_INI, "Monitor", "Channel", v, sizeof v))
            for (i = 0; v[i] >= '0' && v[i] <= '9' && g_monitor < 1000; i++)
                g_monitor = g_monitor * 10 + (v[i] - '0');
        if (!g_monitor) g_monitor = 64;
        if (wk_profile_string(WIFI_INI, "Monitor", "Station", v, sizeof v))
            g_mon_have_station = parse_mac(v, g_mon_station);
    }
    /* iwn runs as upstream does - CCMP in the card, iwn's own Bluetooth
       coexistence - unless WIFI.INI says Crypto=software or BtCoex=off,
       the two workarounds 19.1 chose while the station's address was
       wrong and the ProBook then showed were not needed. Said before the
       driver attaches, which is when it first asks. */
    {
        char cr[16];

        iwn_use_software_ccmp(wk_profile_string(WIFI_INI, "Network",
                                                "Crypto", cr, sizeof cr) &&
                              (cr[0] == 's' || cr[0] == 'S'));
        iwn_use_bt_coex(!(wk_profile_string(WIFI_INI, "Network", "BtCoex",
                                            cr, sizeof cr) &&
                          (cr[0] == 'o' || cr[0] == 'O') &&
                          (cr[1] == 'f' || cr[1] == 'F')));
    }
    {
        char prefix[8];

        snprintf(prefix, sizeof prefix, "%s-", DRIVERS[g_driver].name);
        bsd_preload_firmware(prefix);
    }
    wk_thread("wifi", wifi_main, dev);
}
