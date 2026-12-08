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
 * **AND SINCE DECEMBER 2026 THEY ARE NOT KEPT IN WIFI.INI.** A saved
 * network's KEY - PBKDF2 of the passphrase over the name, which joins
 * that network and nothing else, and does not give back a password
 * somebody may use elsewhere - goes into the password list (pwl.h), and
 * [Saved Networks] says "*" for it. A passphrase found in the file from
 * before is moved into the list the first time the list is open.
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
#include "pwl.h"
#include "logon.h"
#include "profile.h"
#include "vfs.h"
#include "user.h"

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

/* ------------------------------------------------------------------ */
/* The password list                                                   */

static const char *ini(char *out, int max)
{
    const char *d = vfs_system_dir();
    const char *t = "\\WIFI.INI";
    int n = 0;

    if (!d || !d[0]) return 0;
    while (*d && n < max - 10) out[n++] = *d++;
    while (*t && n < max - 1) out[n++] = *t++;
    out[n] = 0;
    return out;
}

static void entry(const char *ssid, char *out)
{
    const char *p = "wifi:";
    int n = 0;

    while (*p) out[n++] = *p++;
    while (*ssid && n < 70) out[n++] = *ssid++;
    out[n] = 0;
}

static void wipe(void *p, unsigned n)
{
    volatile uint8_t *v = (volatile uint8_t *)p;

    while (n--) *v++ = 0;
}

/* A network's key into the list, from its passphrase. */
static int store(const char *ssid, const char *pass)
{
    static const char hex[] = "0123456789abcdef";
    uint8_t k[32];
    char e[80], h[65];
    int i, r, n = 0;

    while (pass[n]) n++;
    if (n < 8 || n > 63) return -1;
    wifi_psk(pass, ssid, k);
    for (i = 0; i < 32; i++) {
        h[2 * i] = hex[k[i] >> 4];
        h[2 * i + 1] = hex[k[i] & 15];
    }
    h[64] = 0;
    entry(ssid, e);
    r = pwl_set(e, h);
    wipe(k, sizeof k);
    wipe(h, sizeof h);
    return r;
}

static int load(const char *ssid, uint8_t k[32])
{
    char e[80], h[80];
    int i;

    entry(ssid, e);
    if (!pwl_get(e, h, sizeof h)) return 0;
    for (i = 0; i < 64; i++) {
        int c = h[i], v = c >= '0' && c <= '9' ? c - '0'
                        : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (v < 0) { wipe(h, sizeof h); return 0; }
        if (i & 1) k[i / 2] |= (uint8_t)v;
        else k[i / 2] = (uint8_t)(v << 4);
    }
    wipe(h, sizeof h);
    return 1;
}

/* The list open, made first if there is none - asked of the person, as
   WfW asked when a password was first saved. */
static int list_open(void)
{
    if (pwl_unlocked()) return 1;
    if (!pwl_exists()) return logon_create(GetActiveWindow(), LOGON_SAVE);
    return logon_unlock(GetActiveWindow());
}

/* 1 when the key is in the list; 0 when it is not saved, the person
   having chosen not to make or open the list. */
WORD W16WlanSaveKey(DWORD ssid, DWORD pass)
{
    char s[40], p[80];
    int ok = 0;

    if (!get_str(ssid, s, sizeof s) || !s[0]) return 0;
    if (!get_str(pass, p, sizeof p)) p[0] = 0;
    if (list_open()) ok = store(s, p) == 0;
    wipe(p, sizeof p);
    kprintf("wlan: %s a network's key\n", ok ? "saved" : "did not save");
    return ok ? 1 : 0;
}

BOOL W16WlanConnectSaved(DWORD ssid, WORD channel)
{
    char s[40];
    uint8_t k[32];
    int ok;

    if (!get_str(ssid, s, sizeof s) || !s[0]) return FALSE;
    if (!pwl_unlocked() && !(pwl_exists() && logon_unlock(GetActiveWindow())))
        return FALSE;
    if (!load(s, k)) return FALSE;
    ok = wifi_join_key(s, k, channel);
    wipe(k, sizeof k);
    return ok ? TRUE : FALSE;
}

void W16WlanForgetKey(DWORD ssid)
{
    char s[40], e[80];

    if (!get_str(ssid, s, sizeof s) || !s[0] || !pwl_unlocked()) return;
    entry(s, e);
    pwl_set(e, NULL);
}

static int has_card(void)
{
    struct wk_status st;

    wifi_status(&st);
    return st.state != WK_STATE_NOCARD;
}

/* A passphrase in WIFI.INI: in [Network], or as a saved network's
   value that is neither empty - an open network - nor "*". */
int wlan_plaintext(void)
{
    static char keys[1024];
    char path[48], v[80];
    const char *k;

    if (!has_card() || !ini(path, sizeof path)) return 0;
    if (profile_get(path, "Network", "Passphrase", "", v, sizeof v) > 0
        && v[0]) {
        wipe(v, sizeof v);
        return 1;
    }
    keys[0] = keys[1] = 0;
    profile_get(path, "Saved Networks", NULL, "", keys, sizeof keys);
    for (k = keys; *k; ) {
        int n = 0;
        profile_get(path, "Saved Networks", k, "", v, sizeof v);
        if (v[0] && !(v[0] == '*' && !v[1])) { wipe(v, sizeof v); return 1; }
        while (k[n]) n++;
        k += n + 1;
    }
    return 0;
}

void wlan_unlocked(void)
{
    static char keys[1024];
    char path[48], v[80], ssid[40], ch[8];
    const char *k;
    int moved = 0, joined_at_boot = 0, chan = 0, i;
    uint8_t key[32];

    if (!ini(path, sizeof path)) return;

    /* Every saved passphrase into the list, and "*" where it was. */
    keys[0] = keys[1] = 0;
    profile_get(path, "Saved Networks", NULL, "", keys, sizeof keys);
    for (k = keys; *k; ) {
        int n = 0;
        profile_get(path, "Saved Networks", k, "", v, sizeof v);
        if (v[0] && !(v[0] == '*' && !v[1]) && store(k, v) == 0) {
            profile_write(path, "Saved Networks", k, "*");
            moved++;
        }
        wipe(v, sizeof v);
        while (k[n]) n++;
        k += n + 1;
    }

    /* [Network]'s own, which the boot used if it was there. */
    profile_get(path, "Network", "SSID", "", ssid, sizeof ssid);
    if (profile_get(path, "Network", "Passphrase", "", v, sizeof v) > 0 && v[0]) {
        joined_at_boot = 1;
        if (ssid[0] && store(ssid, v) == 0) {
            profile_write(path, "Saved Networks", ssid, "*");
            profile_write(path, "Network", "Passphrase", NULL);
            moved++;
        }
    }
    wipe(v, sizeof v);
    if (moved) {
        profile_flush();
        kprintf("wlan: %d passwords moved from WIFI.INI into the password "
                "list\n", moved);
    }

    /* And the startup network, if the boot waited for its key. */
    if (joined_at_boot || !ssid[0] || !has_card() || !load(ssid, key)) return;
    profile_get(path, "Network", "Channel", "", ch, sizeof ch);
    for (i = 0; ch[i] >= '0' && ch[i] <= '9' && chan < 1000; i++)
        chan = chan * 10 + (ch[i] - '0');
    wifi_join_key(ssid, key, chan);
    wipe(key, sizeof key);
    kprintf("wlan: joining the startup network with its saved key\n");
}
