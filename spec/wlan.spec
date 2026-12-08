# wlan.spec - the WLAN module, this project's own: what a Win16 settings
# program asks the Wi-Fi stack. 1993 had no wireless networking, so
# there is no Microsoft interface to reproduce; the ordinals are ours.
# See wlan.c for the two structures that cross.

1   WLANGETSTATUS    p     word   W16WlanGetStatus
2   WLANGETNETWORKS  pw    word   W16WlanGetNetworks
3   WLANCONNECT      pp    bool   W16WlanConnect
4   WLANDISCONNECT   -     void   W16WlanDisconnect
5   WLANCONNECTON    ppw   bool   W16WlanConnectOn
6   WLANSAVEKEY      pp    word   W16WlanSaveKey
7   WLANCONNECTSAVED pw    bool   W16WlanConnectSaved
8   WLANFORGETKEY    p     void   W16WlanForgetKey
