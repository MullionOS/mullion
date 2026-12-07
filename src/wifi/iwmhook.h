/*
 * iwmhook.h - forced in front of if_iwm.c by the Makefile (-include), so
 * that the file itself stays byte-identical. See NOTICE.md.
 *
 * **THE SNIFFER'S TAP.** iwm hands every frame it keeps to net80211
 * through ieee80211_inputm, which if_iwm.c calls and does not define. So
 * here that name becomes wifi_sniff_inputm (wifi.c), which logs the frame
 * when the card is in monitor mode and then calls the real one - the one
 * place every received frame passes, and nothing in iwm changed.
 *
 * Every header if_iwm.c would include before net80211's is included here
 * first, so net80211's own declaration of ieee80211_inputm is behind its
 * guard when the macro appears, and the macro reaches only iwm's calls.
 */
#ifndef WIN311_IWMHOOK_H
#define WIN311_IWMHOOK_H

#include <sys/param.h>
#include <sys/sockio.h>
#include <sys/mbuf.h>
#include <sys/rwlock.h>
#include <sys/socket.h>
#include <sys/systm.h>
#include <sys/malloc.h>
#include <sys/device.h>
#include <sys/task.h>
#include <sys/endian.h>
#include <machine/bus.h>
#include <machine/intr.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <net/if_media.h>
#include <netinet/in.h>
#include <netinet/if_ether.h>
#include <net80211/ieee80211_var.h>
#include <net80211/ieee80211_proto.h>

void wifi_sniff_inputm(struct ifnet *, struct mbuf *, struct ieee80211_node *,
                       struct ieee80211_rxinfo *, struct mbuf_list *);
#define ieee80211_inputm wifi_sniff_inputm

#endif
