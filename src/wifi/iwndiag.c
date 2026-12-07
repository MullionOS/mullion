/*
 * WHAT iwn's FIRMWARE SAYS ABOUT EACH FRAME IT SENT, which the driver
 * reduces to one counter: a frame is "an output error" whatever the
 * reason, and iwn has twenty reasons: no acknowledgement after every
 * retry is the radio, the station or passive-channel codes are the
 * firmware's view of the association, and a frame acknowledged yet never
 * answered is the encryption.
 *
 * **WRITTEN FOR THE PROBOOK'S 6205, AND WHAT IT WAS.** It joined, keyed
 * and lost every data frame for weeks, and the cause was in bsdglue.c
 * rather than here or in the card: the interface had no link-level
 * address, so iwn_init loaded the station's MAC from the real-mode
 * vector table and the router ignored a stranger. A second glue fault
 * then jammed the transmit queue on a bodiless frame. The probes, the
 * command log and the frame dumps that found both are gone. What stays
 * is the status tally, and three workarounds chosen while the address
 * was wrong. Two were then shown unnecessary and are switches that
 * default off - CCMP in software, coexistence sent disabled. The third,
 * the key's station address filled in, is what iwlwifi sends anyway and
 * stays.
 *
 * if_iwn.c stays byte-identical - see NOTICE.md - so this does not edit
 * it. The driver reaches its TX-done handler through sc->ops.tx_done, a
 * pointer in its own softc, and this wraps that pointer: it reads the
 * status the handler is about to read, counts it, and calls the original.
 * It also says once, after the join, what the card was configured with
 * and which calibration results the init firmware handed back, because
 * transmit quality is exactly what those results are for.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#include <sys/param.h>
#include <sys/mbuf.h>
#include <sys/socket.h>
#include <sys/systm.h>
#include <sys/malloc.h>
#include <sys/device.h>
#include <sys/task.h>
#include <sys/endian.h>
#include <machine/bus.h>
#include <machine/intr.h>
#include <dev/pci/pcireg.h>
#include <dev/pci/pcivar.h>
#include <net/if.h>
#include <net/if_media.h>
#include <netinet/in.h>
#include <netinet/if_ether.h>
#include <net80211/ieee80211_var.h>
#include <net80211/ieee80211_amrr.h>
#include <net80211/ieee80211_ra.h>
#include <net80211/ieee80211_radiotap.h>
/* The register header defines this table rather than declaring it, and
   if_iwn.c owns the copy; this file never reads its own. */
#define iwn_mcs2ridx iwndiag_mcs2ridx_unused
#include <dev/pci/if_iwnreg.h>
#include <dev/pci/if_iwnvar.h>

void iwn_diag_attach(struct device *self);
void iwn_diag_report(void);

/*
 * **CCMP IN SOFTWARE ON iwn, AS A SWITCH.** if_iwn.c reads this through
 * iwnhook.h wherever it would compare a cipher with CCMP. With it set,
 * iwn uses the path it already has for TKIP: the key stays in net80211,
 * frames are encrypted and decrypted there and the card holds no key,
 * which is how Linux runs this hardware with swcrypto=1. It was the
 * default for a week, chosen because the ProBook's 6205 never had a
 * protected frame acknowledged - and that was the station's address,
 * not the card's CCM engine: with the address right the card's own CCMP
 * works. WIFI.INI's `Crypto=software` still turns it on.
 */
int iwn_hw_ccmp = IEEE80211_CIPHER_CCMP;

void iwn_use_software_ccmp(int on)
{
    iwn_hw_ccmp = on ? -1 : IEEE80211_CIPHER_CCMP;
}

static struct iwn_softc *g_sc;
static void (*g_tx_done)(struct iwn_softc *, struct iwn_rx_desc *,
                         struct iwn_rx_data *);
static unsigned g_status[256];      /* frames by firmware status */
static unsigned g_agg;              /* aggregated completions */
static unsigned g_failed_noted;
static int g_config_noted;

static const char *status_name(unsigned s)
{
    switch (s) {
    case IWN_TX_STATUS_SUCCESS:               return "sent";
    case IWN_TX_STATUS_DIRECT_DONE:           return "sent directly";
    case IWN_TX_STATUS_POSTPONE_DELAY:        return "postponed: delay";
    case IWN_TX_STATUS_POSTPONE_FEW_BYTES:    return "postponed: few bytes";
    case IWN_TX_STATUS_POSTPONE_BT_PRIO:      return "postponed: Bluetooth";
    case IWN_TX_STATUS_POSTPONE_QUIET_PERIOD: return "postponed: quiet period";
    case IWN_TX_STATUS_POSTPONE_CALC_TTAK:    return "postponed: TKIP key";
    case IWN_TX_STATUS_FAIL_CROSSED_RETRY:    return "crossed retry";
    case IWN_TX_STATUS_FAIL_SHORT_LIMIT:      return "no CTS after every retry";
    case IWN_TX_STATUS_FAIL_LONG_LIMIT:       return "no acknowledgement after every retry";
    case IWN_TX_STATUS_FAIL_FIFO_UNDERRUN:    return "FIFO underrun";
    case IWN_TX_STATUS_FAIL_DRAIN_FLOW:       return "drain flow";
    case IWN_TX_STATUS_FAIL_RFKILL_FLUSH:     return "flushed by the radio switch";
    case IWN_TX_STATUS_FAIL_LIFE_EXPIRE:      return "lifetime expired";
    case IWN_TX_STATUS_FAIL_DEST_PS:          return "receiver in power save";
    case IWN_TX_STATUS_FAIL_HOST_ABORTED:     return "aborted by the host";
    case IWN_TX_STATUS_FAIL_BT_RETRY:         return "Bluetooth retry";
    case IWN_TX_STATUS_FAIL_STA_INVALID:      return "station not in the firmware's table";
    case IWN_TX_STATUS_FAIL_FRAG_DROPPED:     return "fragment dropped";
    case IWN_TX_STATUS_FAIL_TID_DISABLE:      return "TID disabled";
    case IWN_TX_STATUS_FAIL_FIFO_FLUSHED:     return "FIFO flushed";
    case IWN_TX_STATUS_FAIL_INSUFFICIENT_CF_POLL: return "insufficient CF poll";
    case IWN_TX_STATUS_FAIL_PASSIVE_NO_RX:    return "passive channel, nothing heard yet";
    case IWN_TX_STATUS_FAIL_NO_BEACON_ON_RADAR: return "radar channel, no beacon heard";
    default:                                  return "unknown";
    }
}

static void diag_tx_done(struct iwn_softc *sc, struct iwn_rx_desc *desc,
                         struct iwn_rx_data *data)
{
    const struct iwn5000_tx_stat *stat = (const void *)(desc + 1);

    if (desc->qid >= sc->first_agg_txq) {
        g_agg++;
    } else if (stat->nframes == 1) {
        unsigned s = letoh32(stat->stat.status) & 0xff;
        int ok = s == IWN_TX_STATUS_SUCCESS || s == IWN_TX_STATUS_DIRECT_DONE;

        g_status[s]++;
        if (!ok && g_failed_noted < 12) {
            g_failed_noted++;
            printf("%s: frame on queue %u %s (0x%02x): %u bytes, %u ack "
                   "and %u RTS failures, rate 0x%02x flags 0x%02x, "
                   "power 0x%08x 0x%08x\n", sc->sc_dev.dv_xname,
                   (unsigned)desc->qid, status_name(s), s,
                   (unsigned)letoh16(stat->len), (unsigned)stat->ackfailcnt,
                   (unsigned)stat->rtsfailcnt, (unsigned)stat->rate,
                   (unsigned)stat->rflags,
                   (unsigned)letoh32(stat->power[0]),
                   (unsigned)letoh32(stat->power[1]));
        }
    }
    g_tx_done(sc, desc, data);
}

/*
 * EVERY NODE COMMAND, which is how the pairwise key reaches the card: a
 * protected frame is the one case in which the firmware consults its
 * station table's key, and protected frames are what fail. The command is
 * named field by field - never the key itself, only whether it is set -
 * with the answer the firmware gave.
 */
static int (*g_add_node)(struct iwn_softc *, struct iwn_node_info *, int);
static unsigned g_nodes_noted;

/*
 * **AND A KEY UPDATE NAMES ITS STATION BY ADDRESS AS WELL AS BY ID.**
 * iwn_set_key sends the pairwise key as an update of node 0 with every
 * other field zero, the MAC address included; iwlwifi always sends the
 * station's whole record, address and all, with the modify mask saying
 * which part changes. The ProBook's 6205 installs that key, answers 0,
 * and then sends no protected frame anyone acknowledges - so the address
 * goes in here when the driver left it empty: the access point's for the
 * BSS node, the broadcast address for the broadcast node.
 */

/*
 * **BLUETOOTH COEXISTENCE SENT DISABLED, AS A SWITCH.** iwn tells the
 * 6205 that its Bluetooth partner has priority (IWN_BT_COEX_BT_PRIO),
 * and Linux's bt_coex_active=0 is this command. It was the default for
 * a week on evidence that turned out to be a glue fault: the probe's
 * bodiless data frame "never completing" was the zero-length DMA
 * segment, not a firmware yielding data frames to Bluetooth, and with
 * both fixed the ProBook works with iwn's own command. WIFI.INI's
 * `BtCoex=off` still sends it.
 *
 * iwn_config sends coexistence and then adds the broadcast node with a
 * waited call, which comes through diag_add_node - so the disabled
 * command goes in there, after iwn's, on every init.
 */
int iwn_cmd(struct iwn_softc *, int, const void *, int, int);  /* if_iwn.c */
static int g_btcoex_off;
static int g_btcoex_noted;

void iwn_use_bt_coex(int on)
{
    g_btcoex_off = !on;
}

static void btcoex_disable(struct iwn_softc *sc)
{
    struct iwn_bluetooth cmd;
    int rc;

    memset(&cmd, 0, sizeof cmd);
    cmd.flags = 0;                          /* coexistence off */
    cmd.lead_time = IWN_BT_LEAD_TIME_DEF;
    cmd.max_kill = IWN_BT_MAX_KILL_DEF;
    rc = iwn_cmd(sc, IWN_CMD_BT_COEX, &cmd, sizeof cmd, 0);
    if (g_btcoex_noted++ < 4)
        printf("%s: Bluetooth coexistence sent disabled, answered %d\n",
               sc->sc_dev.dv_xname, rc);
}

static int diag_add_node(struct iwn_softc *sc, struct iwn_node_info *node,
                         int async)
{
    static const uint8_t zero[IEEE80211_ADDR_LEN];
    struct ieee80211com *ic = &sc->sc_ic;
    int rc, i, keyset = 0, filled = 0;

    /* The broadcast node added waited is iwn_config's, just after its
       own coexistence command. */
    if (g_btcoex_off && !async && node->id == sc->broadcast_id &&
        !(sc->sc_flags & IWN_FLAG_ADV_BT_COEX))
        btcoex_disable(sc);

    if ((node->flags & IWN_FLAG_SET_KEY) &&
        memcmp(node->macaddr, zero, sizeof zero) == 0) {
        if (node->id == sc->broadcast_id)
            memset(node->macaddr, 0xff, IEEE80211_ADDR_LEN);
        else if (ic->ic_bss && node->id == ((struct iwn_node *)ic->ic_bss)->id)
            IEEE80211_ADDR_COPY(node->macaddr, ic->ic_bss->ni_macaddr);
        filled = memcmp(node->macaddr, zero, sizeof zero) != 0;
    }
    rc = g_add_node(sc, node, async);

    for (i = 0; i < (int)sizeof node->key; i++)
        if (node->key[i]) keyset = 1;
    if (g_nodes_noted++ < 12)
        printf("%s: node command: id %u control 0x%02x modify 0x%02x key "
               "flags 0x%04x key index %u key %s, address %s, ht 0x%08x "
               "mask 0x%08x, %s%s, answered %d\n", sc->sc_dev.dv_xname,
               (unsigned)node->id, (unsigned)node->control,
               (unsigned)node->flags, (unsigned)letoh16(node->kflags),
               (unsigned)node->kid, keyset ? "present" : "empty",
               ether_sprintf(node->macaddr), (unsigned)letoh32(node->htflags),
               (unsigned)letoh32(node->htmask), async ? "async" : "waited",
               filled ? ", the address filled in" : "", rc);
    return rc;
}

void iwn_diag_attach(struct device *self)
{
    struct iwn_softc *sc = (struct iwn_softc *)self;

    if (!sc->ops.tx_done) return;
    g_sc = sc;
    g_tx_done = sc->ops.tx_done;
    sc->ops.tx_done = diag_tx_done;
    if (sc->ops.add_node) {
        g_add_node = sc->ops.add_node;
        sc->ops.add_node = diag_add_node;
    }
    printf("%s: radio config 0x%04x, transmit chains 0x%x, receive 0x%x, "
           "calibration version %u, hardware type %u, firmware %s\n",
           sc->sc_dev.dv_xname, (unsigned)sc->rfcfg,
           (unsigned)sc->txchainmask, (unsigned)sc->rxchainmask,
           (unsigned)sc->calib_ver, (unsigned)sc->hw_type,
           sc->fwname ? sc->fwname : "?");
    printf("%s: CCMP %s\n", sc->sc_dev.dv_xname,
           iwn_hw_ccmp == IEEE80211_CIPHER_CCMP
               ? "in the card, as upstream"
               : "in software, the card holding no keys (Crypto=software)");
}

/* Once joined: the configuration the join used. Then the tally of what
   the firmware said about each frame, whenever it has changed. */
void iwn_diag_report(void)
{
    static unsigned last_total = ~0u;
    struct iwn_softc *sc = g_sc;
    struct ieee80211com *ic;
    unsigned total = g_agg, i;
    char line[256];
    int n;

    if (!sc) return;
    ic = &sc->sc_ic;
    if (!g_config_noted && ic->ic_state == IEEE80211_S_RUN && ic->ic_bss) {
        struct ieee80211_channel *c = ic->ic_bss->ni_chan;
        unsigned chan = ieee80211_chan2ieee(ic, c);

        g_config_noted = 1;
        printf("%s: channel %u flags 0x%04x, EEPROM power %d dBm (5 GHz "
               "limit %d), crystal 0x%08x\n", sc->sc_dev.dv_xname, chan,
               (unsigned)c->ic_flags,
               chan < IEEE80211_CHAN_MAX ? (int)sc->maxpwr[chan] : -1,
               (int)sc->maxpwr5GHz, (unsigned)letoh32(sc->eeprom_crystal));
        printf("%s: RXON chan %u flags 0x%08x filter 0x%08x rxchain 0x%04x\n",
               sc->sc_dev.dv_xname, (unsigned)sc->rxon.chan,
               (unsigned)letoh32(sc->rxon.flags),
               (unsigned)letoh32(sc->rxon.filter),
               (unsigned)letoh16(sc->rxon.rxchain));
        n = snprintf(line, sizeof line, "%s: calibration results kept:",
                     sc->sc_dev.dv_xname);
        for (i = 0; i < nitems(sc->calibcmd); i++)
            if (sc->calibcmd[i].buf && n < (int)sizeof line - 24)
                n += snprintf(line + n, sizeof line - n, " code %u (%u bytes)",
                              (unsigned)sc->calibcmd[i].buf[0],
                              (unsigned)sc->calibcmd[i].len);
        printf("%s%s\n", line, n > 0 && line[n - 1] == ':' ? " none" : "");
    }

    for (i = 0; i < 256; i++) total += g_status[i];
    if (total == last_total) return;
    last_total = total;
    n = snprintf(line, sizeof line, "%s: frames by firmware status:",
                 sc->sc_dev.dv_xname);
    for (i = 0; i < 256; i++)
        if (g_status[i] && n < (int)sizeof line - 48)
            n += snprintf(line + n, sizeof line - n, " %s %u,",
                          status_name(i), g_status[i]);
    if (g_agg && n < (int)sizeof line - 32)
        n += snprintf(line + n, sizeof line - n, " aggregated %u,", g_agg);
    if (n > 0 && line[n - 1] == ',') line[n - 1] = 0;
    printf("%s\n", line);
}

