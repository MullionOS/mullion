#ifndef WIN311_OLESVR_H
#define WIN311_OLESVR_H

#include "types.h"

/*
 * olesvr.h - the OLE SERVER half, milestone 16.31.
 *
 * **A SERVER THAT REGISTERS ITSELF IS WORTH SOMETHING ONLY IF SOMETHING
 * CAN ASK IT FOR AN OBJECT**, and what asks is an OLE CLIENT. So the
 * question that decided this file was not how many binaries import
 * OLESVR, it was how many import OLECLI and whether any of them can
 * run: four do - CARDFILE, PACKAGER, WRITE and a library none of them
 * loads here - and they were 38, 48 and 44 entry points from running.
 *
 * **THAT WAS TRUE WHEN IT WAS MEASURED AND IS NOT NOW.** 16.35 built
 * the client half, and CARDFILE - which was the closest of the four -
 * runs. So the eight entry points below are still bookkeeping, and
 * still over a vtable nothing calls, but the reason has changed: it is
 * no longer that no client can run, it is that OLE 1.0 activation is
 * DDE between two LIVE applications and this kernel never has two.
 * The sentence is corrected rather than left, on the terms 16.26 set:
 * a recorded reason goes stale as quietly as a recorded caller.
 *
 * So nothing in this distribution will ever ask a registered server for
 * anything, and what the eight entry points below actually do is
 * bookkeeping: register and revoke a server, register, revoke and
 * rename a document, say a document was saved, block and unblock. Not
 * one of them moves an object. The object transfer is all on the client
 * side and in callbacks through a vtable nothing here will call -
 * with ONE exception, found on the first real machine: a revoke ends
 * in a call to the server's own Release, because that callback is
 * where a server like SOUNDREC learns it may close. See olesvr.c.
 *
 * **That is the shape 16.19 took for `LoadLibrary` and 16.3 took for
 * `LockSegment`: a promise over something that cannot happen has
 * already been kept.**
 *
 * And the answer is OLE_OK rather than a refusal, which is measured
 * rather than convenient. SOUNDREC.EXE's call site tests it and, on
 * anything else, clears the handle and puts up a message box - so a
 * refusal here is not "OLE does not work", it is an error box on every
 * start about a feature nothing in this distribution could use. That is
 * the argument 16.2 made for MessageBox, arriving at the opposite
 * answer from 16.18's `CreateDC` on a printer because the caller's
 * intent is different.
 */

#define OLE_OK                    0
#define OLE_ERROR_MEMORY          4
#define OLE_ERROR_HANDLE         18
#define OLE_ERROR_GENERIC        19
#define OLE_ERROR_NAME           29

#define OLE_SERVER_MULTI          0
#define OLE_SERVER_SINGLE         1

int  W16OleRegisterServer(DWORD cls, DWORD srvr, DWORD lph, WORD inst,
                          WORD use);
int  W16OleRevokeServer(LONG h);
int  W16OleBlockServer(LONG h);
int  W16OleUnblockServer(LONG h, DWORD lpf);
int  W16OleRegisterServerDoc(LONG h, DWORD name, DWORD doc, DWORD lphdoc);
int  W16OleRevokeServerDoc(LONG hdoc);
int  W16OleRenameServerDoc(LONG hdoc, DWORD name);
int  W16OleSavedServerDoc(LONG hdoc);

/* What a finished task registered, released beside the table rather
   than after the bug - see the note in olesvr.c. */
void olesvr_task_ended(int task);

#endif /* WIN311_OLESVR_H */
