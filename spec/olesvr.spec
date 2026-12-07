# olesvr.spec - the OLE SERVER half, milestone 16.31.
#
# **A SERVER THAT REGISTERS ITSELF IS WORTH SOMETHING ONLY IF SOMETHING
# CAN ASK IT FOR AN OBJECT**, and what asks is an OLE CLIENT. Four
# binaries in the distribution import OLECLI - CARDFILE, PACKAGER,
# WRITE and a library none of them loads here - and when this was
# written they were 38, 48 and 44 entry points from running.
#
# **16.35 BUILT THE CLIENT HALF AND CARDFILE NOW RUNS**, so that reason
# is stale and this one replaces it: these eight are still bookkeeping
# over a vtable nothing calls, because OLE 1.0 activation is DDE
# between two LIVE applications and WinExec here does not return until
# the program it started has exited. A client and its server are never
# both running, so a registered server is never asked for anything.
# The one call made through it is Release, at revoke: that is how a
# server learns it may close - see olesvr.c.
#
# That is 16.19's answer for `LoadLibrary` one module along: a promise
# over something that cannot happen has already been kept.
#
# **The answer is OLE_OK rather than a refusal, and that is measured.**
# SOUNDREC.EXE's own call site tests it and, on anything else, clears
# the handle and puts up a message box - so refusing would be an error
# box on every start about a feature nothing in this distribution could
# use. Same argument as 16.2's MessageBox, opposite answer from 16.18's
# CreateDC on a printer, because the caller's intent is different.
#
# LHSERVER and LHSERVERDOC are LONGs rather than handles, which is the
# one thing about this interface a reader would get wrong from the
# names alone.
2  OLEREGISTERSERVER     pppww  int  W16OleRegisterServer
3  OLEREVOKESERVER       l      int  W16OleRevokeServer
4  OLEBLOCKSERVER        l      int  W16OleBlockServer
5  OLEUNBLOCKSERVER      lp     int  W16OleUnblockServer
6  OLEREGISTERSERVERDOC  lppp   int  W16OleRegisterServerDoc
7  OLEREVOKESERVERDOC    l      int  W16OleRevokeServerDoc
8  OLERENAMESERVERDOC    lp     int  W16OleRenameServerDoc
10 OLESAVEDSERVERDOC     l      int  W16OleSavedServerDoc
11 OLEREVOKEOBJECT       p      word W16OleRevokeObject
