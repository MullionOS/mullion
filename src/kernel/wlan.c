/*
 * THE WLAN MODULE: five entry points a Win16 settings program calls to
 * see and steer the Wi-Fi stack.
 *
 * 1993 had no wireless networking, so there is no Microsoft interface
 * to reproduce and nothing here pretends to be one. It is a module of
 * this project's own, on the terms VER and LZEXPAND are modules - named
 * by its spec file, its thunks generated from it - so that the program
 * that uses it is an ordinary Windows application linked against an
 * import, rather than native code inside the kernel.
 *
 * What crosses is two packed structures, laid out the same way in
 * src/win16/wifi.c:
 *
 *     WLANSTATUS, 48 bytes        WLANNET, 44 bytes
 *       +0  BYTE   state            +0  char  ssid[33]
 *       +1  BYTE   stage            +33  BYTE  signal, 0 to 100
 *       +2  BYTE   signal
 *       +3  BYTE   channel         +34  BYTE  channel
 *       +4  DWORD  address         +35  BYTE  security
 *       +8  char   ssid[33]        +36  BYTE  bssid[6]
 *
 * The address is the one DHCP gave, high byte first, or nought. The
 * stage is how far a join has got - WK_STAGE_ in wifi_kern.h - which was
 * the state's high byte and always nought, so a program written before
 * it reads the state it always did.
 * Passphrases go in and never come back out.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#include "types.h"
#include "wlan.h"
#include "wifi_kern.h"
#include "win16seg.h"
#include "ldt.h"
#include "net.h"
#include "serial.h"

#define STATUS_SIZE 48
#define NET_SIZE    44
#define NETS_MAX    48

/* How many bytes a far pointer may be written through. */
static uint32_t room(DWORD fp)
{
    uint16_t sel = (uint16_t)(fp >> 16), off = (uint16_t)fp;
    uint32_t lim = ldt_limit(sel);

    return off > lim ? 0 : lim - off + 1;
}

static void put_str(uint8_t *d, const char *s, int max)
{
    int i;

    for (i = 0; i < max - 1 && s[i]; i++) d[i] = (uint8_t)s[i];
    for (; i < max; i++) d[i] = 0;
}

/* A string out of a far pointer, bounded, or 0 when there is none. */
static int get_str(DWORD fp, char *out, int max)
{
    const char *s = (const char *)w16_ptr(fp);
    uint32_t r = room(fp);
    int i;

    if (!s) return 0;
    for (i = 0; i < max - 1 && (uint32_t)i < r && s[i]; i++) out[i] = s[i];
    out[i] = 0;
    return 1;
}

WORD W16WlanGetStatus(DWORD status)
{
    uint8_t *d = (uint8_t *)w16_ptr(status);
    struct wk_status st;
    uint32_t ip;
    int i;

    wifi_status(&st);
    if (!d || room(status) < STATUS_SIZE) return (WORD)st.state;
    for (i = 0; i < STATUS_SIZE; i++) d[i] = 0;
    ip = st.state == WK_STATE_CONNECTED ? net_ip() : 0;
    d[0] = (uint8_t)st.state;
    d[1] = st.stage;
    d[2] = st.signal;
    d[3] = st.channel;
    d[4] = (uint8_t)ip;
    d[5] = (uint8_t)(ip >> 8);
    d[6] = (uint8_t)(ip >> 16);
    d[7] = (uint8_t)(ip >> 24);
    put_str(d + 8, st.ssid, 33);
    return (WORD)st.state;
}

WORD W16WlanGetNetworks(DWORD nets, WORD max)
{
    static struct wk_net got[NETS_MAX];
    uint8_t *d = (uint8_t *)w16_ptr(nets);
    uint32_t fit = room(nets) / NET_SIZE;
    int n, i, k;

    if (!d) return 0;
    if (max > fit) max = (WORD)fit;
    if (max > NETS_MAX) max = NETS_MAX;
    n = wifi_networks(got, max);
    for (i = 0; i < n; i++) {
        uint8_t *e = d + i * NET_SIZE;

        put_str(e, got[i].ssid, 33);
        e[33] = got[i].signal;
        e[34] = got[i].channel;
        e[35] = got[i].security;
        for (k = 0; k < 6; k++) e[36 + k] = got[i].bssid[k];
        e[42] = e[43] = 0;
    }
    return (WORD)n;
}

/* A join on one channel - which is how a band is chosen, a router that
   offers one name on both being two entries in the list - or on any
   when the channel is 0, which is all WlanConnect asks. */
BOOL W16WlanConnectOn(DWORD ssid, DWORD pass, WORD channel)
{
    char s[40], p[80];
    int ok;

    if (!get_str(ssid, s, sizeof s) || !s[0]) return FALSE;
    if (!get_str(pass, p, sizeof p)) p[0] = 0;
    ok = wifi_join(s, p, channel);
    {
        /* The copy of the passphrase goes as soon as the stack has its
           own; volatile so the compiler cannot drop the wipe. */
        volatile char *v = p;
        unsigned i;

        for (i = 0; i < sizeof p; i++) v[i] = 0;
    }
    return ok ? TRUE : FALSE;
}

BOOL W16WlanConnect(DWORD ssid, DWORD pass)
{
    return W16WlanConnectOn(ssid, pass, 0);
}

void W16WlanDisconnect(void)
{
    wifi_leave();
}
