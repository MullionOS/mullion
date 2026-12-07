/*
 * iwnhook.h - forced in front of if_iwn.c by the Makefile (-include), so
 * that the file itself stays byte-identical. See NOTICE.md.
 *
 * **WHETHER iwn TREATS CCMP AS THE CARD'S OR AS net80211's.** if_iwn.c
 * compares a key's cipher with IEEE80211_CIPHER_CCMP in exactly five
 * places - set_key, delete_key, two in the TX path, one in RX - and in
 * each the answer "not CCMP" is the path it already takes for TKIP: the
 * key stays in software, the frame is encrypted by net80211 before the
 * driver sees it, a received frame is decrypted by net80211, and no key
 * ever goes into the card. Here the constant becomes a variable, so the
 * same five comparisons ask iwndiag.c's iwn_hw_ccmp instead: the real
 * value is hardware CCMP as upstream, anything else is software.
 *
 * Every header if_iwn.c would include before net80211's is included here
 * first, so the enum that defines the constant is already behind its
 * guard when the macro appears, and the macro reaches only the code.
 */
#ifndef WIN311_IWNHOOK_H
#define WIN311_IWNHOOK_H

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

extern int iwn_hw_ccmp;
#undef IEEE80211_CIPHER_CCMP
#define IEEE80211_CIPHER_CCMP iwn_hw_ccmp

#endif
