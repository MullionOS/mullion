/* A link-level socket address, which net80211 names and never fills in
   here. MIT licence, as the tree. */
#ifndef WIFI_NET_IF_DL_H
#define WIFI_NET_IF_DL_H
#include "bsd.h"
struct sockaddr_dl {
    uint8_t  sdl_len, sdl_family;
    uint16_t sdl_index;
    uint8_t  sdl_type, sdl_nlen, sdl_alen, sdl_slen;
    char     sdl_data[24];
};
#define LLADDR(s) ((caddr_t)((s)->sdl_data + (s)->sdl_nlen))
#endif
