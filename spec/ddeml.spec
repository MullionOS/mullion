# ddeml.spec - DDEML, the DDE Management Library, as a module this
# kernel is. See src/kernel/ddeml.c. Ordinals are DDEML.DLL's own, out
# of the generated name table; the argument letters are the vendor's
# ddeml.h, checked by tools/retfscan.py against the real module's retf.
#
# A string handle is a global atom and every other handle a DWORD, so the
# columns are mostly d. The library's own window procedures, 28 to 35, 38
# and 39, are its internals and no program imports them.

1   WEP                    w         int    W16DdeWep
2   DDEINITIALIZE          ppdd      word   W16DdeInitialize
3   DDEUNINITIALIZE        d         bool   W16DdeUninitialize
4   DDECONNECTLIST         ddddp     dword  W16DdeConnectList
5   DDEQUERYNEXTSERVER     dd        dword  W16DdeQueryNextServer
6   DDEDISCONNECTLIST      d         bool   W16DdeDisconnectList
7   DDECONNECT             dddp      dword  W16DdeConnect
8   DDEDISCONNECT          d         bool   W16DdeDisconnect
9   DDEQUERYCONVINFO       ddp       word   W16DdeQueryConvInfo
10  DDESETUSERHANDLE       ddd       bool   W16DdeSetUserHandle
11  DDECLIENTTRANSACTION   pdddwwdp  dword  W16DdeClientTransaction
12  DDEABANDONTRANSACTION  ddd       bool   W16DdeAbandonTransaction
13  DDEPOSTADVISE          ddd       bool   W16DdePostAdvise
14  DDECREATEDATAHANDLE    dpdddww   dword  W16DdeCreateDataHandle
15  DDEADDDATA             dpdd      dword  W16DdeAddData
16  DDEGETDATA             dpdd      dword  W16DdeGetData
17  DDEACCESSDATA          dp        dword  W16DdeAccessData
18  DDEUNACCESSDATA        d         bool   W16DdeUnaccessData
19  DDEFREEDATAHANDLE      d         bool   W16DdeFreeDataHandle
20  DDEGETLASTERROR        d         word   W16DdeGetLastError
21  DDECREATESTRINGHANDLE  dpw       dword  W16DdeCreateStringHandle
22  DDEFREESTRINGHANDLE    dd        bool   W16DdeFreeStringHandle
23  DDEQUERYSTRING         ddpdw     dword  W16DdeQueryString
24  DDEKEEPSTRINGHANDLE    dd        bool   W16DdeKeepStringHandle
26  DDEENABLECALLBACK      ddw       bool   W16DdeEnableCallback
27  DDENAMESERVICE         dddw      dword  W16DdeNameService
36  DDECMPSTRINGHANDLES    dd        int    W16DdeCmpStringHandles
37  DDERECONNECT           d         dword  W16DdeReconnect
