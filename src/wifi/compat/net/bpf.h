/* bpf, which is compiled out (NBPFILTER is 0); the link types are named
   by code that tests a packet tag nobody sets here. MIT licence, as the
   tree. */
#ifndef WIFI_NET_BPF_H
#define WIFI_NET_BPF_H
#include "bsd.h"
#define DLT_EN10MB           1
#define DLT_IEEE802_11       105
#define DLT_IEEE802_11_RADIO 127
#endif
