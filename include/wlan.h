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

#endif
