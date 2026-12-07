# olecli.spec - the OLE CLIENT half, milestone 16.35.
#
# 16.31 built the server half and recorded why it was a façade: no OLE
# client in this distribution could run. This is the other end of that
# sentence, and the application it gets running is CARDFILE.EXE -
# **37 entry points from running, and all thirty-seven are OLECLI.**
# Nothing else in the module is missing, which is the shape 16.23
# recorded for REGEDIT and the registry: an application that is nothing
# but the subsystem cannot pass by accident.
#
# See olecli.h for the three measurements these rest on. The one that
# shapes this file is the second: OLE 1.0 activation is DDE between two
# LIVE applications, and `WinExec` here does not return until the
# program it started has exited - so a client and its server can never
# both be running. Every entry whose job is to reach a server is
# therefore a refusal with the API's own code, and the API is unusually
# helpful about which: OLE_ERROR_LAUNCH for a server that would not
# start, OLE_ERROR_COMM for a conversation, OLE_ERROR_TASK for the task.
#
# **THE ENUMS ARE ONE BYTE WIDE AND THE STACK SLOT IS TWO.** Compiling
# the vendor's own ole.h says `sizeof(OLEOPT_RENDER)` is 1, and so are
# OLEOPT_UPDATE, OLE_RELEASE_METHOD and OLE_NOTIFICATION - Watcom sizes
# an enum to the smallest type that holds it. That is NOT what the
# argument count below must copy: PASCAL pushes anything narrower than
# an int as a whole word, which is why every one of them is `w`. A spec
# line that read the sizeof instead would clean the wrong number of
# bytes off the caller's stack, and a misread 16-bit stack does not
# crash - it produces a plausible wrong number.
#
# And two of the handle types are LONGs where the names suggest
# handles: LHCLIENTDOC and LHSERVER are both `l`, measured the same way.

# ---- documents -----------------------------------------------------
41 OLEREGISTERCLIENTDOC  pplp       int   W16OleRegisterClientDoc
42 OLEREVOKECLIENTDOC    l          int   W16OleRevokeClientDoc
43 OLERENAMECLIENTDOC    lp         int   W16OleRenameClientDoc
44 OLEREVERTCLIENTDOC    l          int   W16OleRevertClientDoc
45 OLESAVEDCLIENTDOC     l          int   W16OleSavedClientDoc
47 OLEENUMOBJECTS        lp         int   W16OleEnumObjects

# ---- from the clipboard: the one creation path that needs no server -
10 OLEQUERYCREATEFROMCLIP pww       int   W16OleQueryCreateFromClip
9  OLEQUERYLINKFROMCLIP   pww       int   W16OleQueryLinkFromClip
12 OLECREATEFROMCLIP      pplppww   int   W16OleCreateFromClip
11 OLECREATELINKFROMCLIP  pplppww   int   W16OleCreateLinkFromClip
13 OLECOPYTOCLIPBOARD     p         int   W16OleCopyToClipboard

# ---- and the creations that would need one ------------------------
34 OLECREATE             ppplppww   int   W16OleCreate
38 OLECREATEFROMFILE     pppplppww  int   W16OleCreateFromFile
39 OLECREATELINKFROMFILE ppppplppww int   W16OleCreateLinkFromFile
33 OLECREATEFROMTEMPLATE ppplppww   int   W16OleCreateFromTemplate
58 OLECREATEINVISIBLE    ppplppwwb  int   W16OleCreateInvisible
7  OLECOPYFROMLINK       ppplpp     int   W16OleCopyFromLink

# ---- the stream, which calls back into the program -----------------
3  OLESAVETOSTREAM       pp         int   W16OleSaveToStream
4  OLELOADFROMSTREAM     ppplpp     int   W16OleLoadFromStream

# ---- asking an object about itself ---------------------------------
14 OLEQUERYTYPE          pp         int   W16OleQueryType
48 OLEQUERYNAME          ppp        int   W16OleQueryName
56 OLEQUERYSIZE          pp         int   W16OleQuerySize
18 OLEQUERYBOUNDS        pp         int   W16OleQueryBounds
20 OLEQUERYOPEN          p          int   W16OleQueryOpen
31 OLEQUERYOUTOFDATE     p          int   W16OleQueryOutOfDate
30 OLEQUERYPROTOCOL      pp         int   W16OleQueryProtocol
35 OLEQUERYRELEASESTATUS p          int   W16OleQueryReleaseStatus
36 OLEQUERYRELEASEERROR  p          int   W16OleQueryReleaseError
37 OLEQUERYRELEASEMETHOD p          word  W16OleQueryReleaseMethod
59 OLEQUERYCLIENTVERSION -          dword W16OleQueryClientVersion

# ---- telling one about itself --------------------------------------
17 OLESETBOUNDS          pp         int   W16OleSetBounds
15 OLESETHOSTNAMES       ppp        int   W16OleSetHostNames
16 OLESETTARGETDEVICE    pw         int   W16OleSetTargetDevice
49 OLESETCOLORSCHEME     pp         int   W16OleSetColorScheme
46 OLERENAME             pp         int   W16OleRename
25 OLESETLINKUPDATEOPTIONS pw       int   W16OleSetLinkUpdateOptions
24 OLEGETLINKUPDATEOPTIONS pp       int   W16OleGetLinkUpdateOptions

# ---- its presentation ----------------------------------------------
28 OLEGETDATA            pwp        int   W16OleGetData
29 OLESETDATA            pww        int   W16OleSetData
26 OLEENUMFORMATS        pw         word  W16OleEnumFormats
19 OLEDRAW               pwppw      int   W16OleDraw
60 OLEISDCMETA           w          bool  W16OleIsDcMeta

# ---- its life -------------------------------------------------------
6  OLECLONE              pplpp      int   W16OleClone
8  OLEEQUAL              pp         int   W16OleEqual
32 OLEOBJECTCONVERT      ppplpp     int   W16OleObjectConvert
2  OLEDELETE             p          int   W16OleDelete
40 OLERELEASE            p          int   W16OleRelease

# ---- and everything a server would have answered --------------------
21 OLEACTIVATE           pwbbwp     int   W16OleActivate
57 OLEEXECUTE            pww        int   W16OleExecute
27 OLECLOSE              p          int   W16OleClose
22 OLEUPDATE             p          int   W16OleUpdate
23 OLERECONNECT          p          int   W16OleReconnect
50 OLEREQUESTDATA        pw         int   W16OleRequestData
54 OLELOCKSERVER         pp         int   W16OleLockServer
55 OLEUNLOCKSERVER       l          int   W16OleUnlockServer
