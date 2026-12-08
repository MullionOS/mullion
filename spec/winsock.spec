# winsock.spec - WINSOCK, Windows Sockets 1.1 for 16-bit programs, over
# the kernel's own sockets (winsock.c). The ordinals and the names are the
# specification's, as Open Watcom's winsock.lib carries them; the argument
# sizes are winsock.h's, where an int is two bytes and SOCKET a u_int.

1   ACCEPT                  wpp     word    W16WskAccept
2   BIND                    wpi     int     W16WskBind
3   CLOSESOCKET             w       int     W16WskCloseSocket
4   CONNECT                 wpi     int     W16WskConnect
5   GETPEERNAME             wpp     int     W16WskGetPeerName
6   GETSOCKNAME             wpp     int     W16WskGetSockName
7   GETSOCKOPT              wiipp   int     W16WskGetSockOpt
8   HTONL                   d       dword   W16WskHtonl
9   HTONS                   w       word    W16WskHtons
10  INET_ADDR               p       dword   W16WskInetAddr
11  INET_NTOA               d       dword   W16WskInetNtoa
12  IOCTLSOCKET             wlp     int     W16WskIoctlSocket
13  LISTEN                  wi      int     W16WskListen
14  NTOHL                   d       dword   W16WskNtohl
15  NTOHS                   w       word    W16WskNtohs
16  RECV                    wpii    int     W16WskRecv
17  RECVFROM                wpiipp  int     W16WskRecvFrom
18  SELECT                  ipppp   int     W16WskSelect
19  SEND                    wpii    int     W16WskSend
20  SENDTO                  wpiipi  int     W16WskSendTo
21  SETSOCKOPT              wiipi   int     W16WskSetSockOpt
22  SHUTDOWN                wi      int     W16WskShutdown
23  SOCKET                  iii     word    W16WskSocket
51  GETHOSTBYADDR           pii     dword   W16WskGetHostByAddr
52  GETHOSTBYNAME           p       dword   W16WskGetHostByName
53  GETPROTOBYNAME          p       dword   W16WskGetProtoByName
54  GETPROTOBYNUMBER        i       dword   W16WskGetProtoByNumber
55  GETSERVBYNAME           pp      dword   W16WskGetServByName
56  GETSERVBYPORT           ip      dword   W16WskGetServByPort
57  GETHOSTNAME             pi      int     W16WskGetHostName
101 WSAASYNCSELECT          wwwl    int     W16WskAsyncSelect
102 WSAASYNCGETHOSTBYADDR   wwpiipi word    W16WskAsyncGetHostByAddr
103 WSAASYNCGETHOSTBYNAME   wwppi   word    W16WskAsyncGetHostByName
104 WSAASYNCGETPROTOBYNUMBER wwipi  word    W16WskAsyncGetProtoByNumber
105 WSAASYNCGETPROTOBYNAME  wwppi   word    W16WskAsyncGetProtoByName
106 WSAASYNCGETSERVBYPORT   wwippi  word    W16WskAsyncGetServByPort
107 WSAASYNCGETSERVBYNAME   wwpppi  word    W16WskAsyncGetServByName
108 WSACANCELASYNCREQUEST   w       int     W16WskCancelAsyncRequest
109 WSASETBLOCKINGHOOK      p       dword   W16WskSetBlockingHook
110 WSAUNHOOKBLOCKINGHOOK   -       int     W16WskUnhookBlockingHook
111 WSAGETLASTERROR         -       int     W16WskGetLastError
112 WSASETLASTERROR         i       void    W16WskSetLastError
113 WSACANCELBLOCKINGCALL   -       int     W16WskCancelBlockingCall
114 WSAISBLOCKING           -       bool    W16WskIsBlocking
115 WSASTARTUP              wp      int     W16WskStartup
116 WSACLEANUP              -       int     W16WskCleanup
151 __WSAFDISSET            wp      int     W16WskFDIsSet
