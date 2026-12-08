/*
 * wlan.h - the WLAN module, written here: what a settings program asks
 * the Wi-Fi stack. See wlan.c.
 */
#ifndef WIN311_WLAN_H
#define WIN311_WLAN_H

#include "types.h"

WORD W16WlanGetStatus(DWORD status);
WORD W16WlanGetNetworks(DWORD nets, WORD max);
BOOL W16WlanConnect(DWORD ssid, DWORD pass);
BOOL W16WlanConnectOn(DWORD ssid, DWORD pass, WORD channel);
void W16WlanDisconnect(void);

/* The password list's side (pwl.h): saving a network's key there,
   joining with one, forgetting one. */
WORD W16WlanSaveKey(DWORD ssid, DWORD pass);
BOOL W16WlanConnectSaved(DWORD ssid, WORD channel);
void W16WlanForgetKey(DWORD ssid);

/* For logon.c: are there passwords in WIFI.INI in plain text, on a
   machine with a card to use them; and the list has just been opened -
   move them into it, and join the startup network if the boot waited. */
int  wlan_plaintext(void);
void wlan_unlocked(void);

#endif
