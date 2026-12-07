#ifndef WIN311_OLECLI_H
#define WIN311_OLECLI_H

#include "types.h"

/*
 * olecli.h - the OLE CLIENT half, milestone 16.35.
 *
 * 16.31 built the server half and recorded why it was a façade: no OLE
 * client in this distribution could run, the four binaries that import
 * OLECLI being 38 to 48 entry points away. This is the other end of
 * that sentence.
 *
 * **CARDFILE.EXE was 37 entry points from running and ALL THIRTY-SEVEN
 * WERE OLECLI** - nothing else in the whole module was missing - which
 * is the shape 16.23 recorded for REGEDIT and the registry: an
 * application that is nothing but the subsystem cannot pass by
 * accident. It runs now, so 16.31's stated reason is stale and that
 * file says so; what still holds is the second measurement below, and
 * it is a stronger reason than the one it replaces.
 *
 * ------------------------------------------------------------------
 * THREE THINGS WERE MEASURED BEFORE ANY OF THIS WAS WRITTEN
 * ------------------------------------------------------------------
 *
 * **1. NO CLIENT IN THIS DISTRIBUTION DEREFERENCES AN OLEOBJECT.** The
 * header declares one as a pointer to a vtable pointer with
 * twenty-nine entries behind it, so the obvious reading is that a
 * client dispatches through it. Disassembling every indirect far call
 * in CARDFILE, WRITE, PACKAGER, CALC and SOUNDREC says otherwise:
 * CARDFILE has six and all six are its C runtime - an exit list walked
 * backwards, Watcom's init dispatcher, and one program callback. Not
 * one reads `lpvtbl`. They all go through the OleXxx entry points,
 * which is what the documentation told everybody to do; the vtable was
 * OLECLI.DLL's own dispatch.
 *
 * So **an LPOLEOBJECT here is a handle of our choosing**, which is
 * 16.17's decision about the inside of an HDROP and 16.19's about a
 * module handle, for the third time. It is a real Win16 global block,
 * because a far pointer is what the caller is given and a kernel
 * static has none - 16.31's own gotcha - and its `lpvtbl` is ZERO with
 * a signature behind it, so `obj_of` validates rather than trusts.
 *
 * **2. OLE 1.0 ACTIVATION IS DDE BETWEEN TWO LIVE APPLICATIONS, AND
 * THIS KERNEL NEVER HAS TWO.** `WinExec` does not return until the
 * program it started has exited - which is not a shortcut but what
 * cooperative scheduling means here, and is the whole of 16.7 - so a
 * client and its server cannot both be running. Every call whose job
 * is to reach a server is therefore a REFUSAL, and the API names the
 * codes itself: OLE_ERROR_LAUNCH for a server that will not start,
 * OLE_ERROR_COMM for a conversation that cannot be had, OLE_ERROR_TASK
 * for the task that is not there. Answering OLE_OK to OleActivate and
 * then doing nothing is the failure this project keeps meeting: a
 * plausible wrong answer.
 *
 * **3. AND A STATIC OBJECT NEEDS NO SERVER AT ALL**, which is what
 * makes this milestone more than a list of refusals. OT_STATIC is a
 * picture and nothing else - a metafile or a bitmap that was pasted,
 * with no server behind it and no way to edit it - and it is exactly
 * what OleCreateFromClip produces on a machine where the clipboard
 * carries a picture and no OwnerLink. This kernel has had a clipboard
 * since 16.10, a metafile player since 16.25 and a DIB reader since
 * 16.14, so the whole of a static object's life works: create it from
 * the clipboard, ask its type, its name, its size and its bounds, draw
 * it, copy it back to the clipboard, save it to the program's stream,
 * load it again and delete it.
 *
 * **That is the claim: a static object is complete and everything a
 * server would have answered is refused by name.**
 *
 * ------------------------------------------------------------------
 * AND THE STREAM FORMAT IS OURS
 * ------------------------------------------------------------------
 *
 * `OleSaveToStream` hands bytes to the PROGRAM through its own
 * OLESTREAM vtable, and `OleLoadFromStream` reads them back the same
 * way, so what is between them is invisible to everything except this
 * file - 16.23's argument for REGISTRY.TXT, one subsystem along. It
 * carries a signature for the same reason that file does: a stream
 * some other OLE wrote has to be REFUSED rather than misread, and
 * OLE_ERROR_STREAM is the documented way to say so.
 *
 * The honest cost, recorded rather than discovered: **a document
 * written here cannot be opened by a real Windows 3.11, and one
 * written there cannot be opened here.** Nothing in this distribution
 * can be affected by that, because decision 9 means the distribution
 * contains no document and no application that would read one.
 */

/* OLESTATUS, from the vendor's own ole.h - the four this file returns
   most are separated out because each one is a decision rather than a
   code. */
#define OLE_OK                       0
#define OLE_WAIT_FOR_RELEASE         1
#define OLE_BUSY                     2
#define OLE_ERROR_MEMORY             4
#define OLE_ERROR_STREAM             5   /* a stream we did not write   */
#define OLE_ERROR_STATIC             6   /* asked of a picture          */
#define OLE_ERROR_BLANK              7
#define OLE_ERROR_DRAW               8
#define OLE_ERROR_METAFILE           9
#define OLE_ERROR_CLIPBOARD         11
#define OLE_ERROR_FORMAT            12
#define OLE_ERROR_OBJECT            13
#define OLE_ERROR_OPTION            14
#define OLE_ERROR_PROTOCOL          15
#define OLE_ERROR_NOT_EQUAL         17
#define OLE_ERROR_HANDLE            18
#define OLE_ERROR_NOT_LINK          24
#define OLE_ERROR_GENERIC           19
#define OLE_ERROR_NAME              29
#define OLE_ERROR_NOT_OPEN          34
#define OLE_ERROR_LAUNCH            35   /* no server would start       */
#define OLE_ERROR_COMM              36   /* and none to converse with   */
#define OLE_ERROR_TASK              50   /* because there is no task    */

/* Object types. OT_STATIC is the one that works here. */
#define OT_LINK                      1L
#define OT_EMBEDDED                  2L
#define OT_STATIC                    3L

/* OLEOPT_RENDER. The vendor's enum is one byte wide and PASCAL pushes
   it as a word, which is why the spec file counts two - see the note
   in olecli.spec. */
#define olerender_none               0
#define olerender_draw               1
#define olerender_format             2

/* OLEOPT_UPDATE */
#define oleupdate_always             0
#define oleupdate_onsave             1
#define oleupdate_oncall             2

/* OLE_RELEASE_METHOD, of which a static object only ever reports two */
#define OLE_NONE                     0
#define OLE_DELETE                   1

/* OLE_NOTIFICATION, for the client's own CallBack */
#define OLE_CHANGED                  0
#define OLE_SAVED                    1
#define OLE_CLOSED                   2
#define OLE_RENAMED                  3
#define OLE_QUERY_PAINT              4
#define OLE_RELEASE_NOTIFY           5
#define OLE_QUERY_RETRY              6

/* Documents */
int   W16OleRegisterClientDoc(DWORD cls, DWORD doc, LONG reserved, DWORD lph);
int   W16OleRevokeClientDoc(LONG h);
int   W16OleRenameClientDoc(LONG h, DWORD name);
int   W16OleRevertClientDoc(LONG h);
int   W16OleSavedClientDoc(LONG h);
int   W16OleEnumObjects(LONG h, DWORD lplpobj);

/* Making one, from the clipboard - the path that needs no server */
int   W16OleQueryCreateFromClip(DWORD proto, WORD render, WORD fmt);
int   W16OleQueryLinkFromClip(DWORD proto, WORD render, WORD fmt);
int   W16OleCreateFromClip(DWORD proto, DWORD client, LONG hdoc, DWORD name,
                           DWORD lplpobj, WORD render, WORD fmt);
int   W16OleCreateLinkFromClip(DWORD proto, DWORD client, LONG hdoc,
                               DWORD name, DWORD lplpobj, WORD render,
                               WORD fmt);
int   W16OleCopyToClipboard(DWORD obj);

/* Making one that needs a server - every one of these is a refusal */
int   W16OleCreate(DWORD proto, DWORD client, DWORD cls, LONG hdoc,
                   DWORD name, DWORD lplpobj, WORD render, WORD fmt);
int   W16OleCreateFromFile(DWORD proto, DWORD client, DWORD cls, DWORD file,
                           LONG hdoc, DWORD name, DWORD lplpobj, WORD render,
                           WORD fmt);
int   W16OleCreateLinkFromFile(DWORD proto, DWORD client, DWORD cls,
                               DWORD file, DWORD item, LONG hdoc, DWORD name,
                               DWORD lplpobj, WORD render, WORD fmt);
int   W16OleCreateFromTemplate(DWORD proto, DWORD client, DWORD file,
                               LONG hdoc, DWORD name, DWORD lplpobj,
                               WORD render, WORD fmt);
int   W16OleCreateInvisible(DWORD proto, DWORD client, DWORD cls, LONG hdoc,
                            DWORD name, DWORD lplpobj, WORD render, WORD fmt,
                            BOOL activate);
int   W16OleCopyFromLink(DWORD obj, DWORD proto, DWORD client, LONG hdoc,
                         DWORD name, DWORD lplpobj);

/* The stream, which calls back into the program */
int   W16OleSaveToStream(DWORD obj, DWORD stream);
int   W16OleLoadFromStream(DWORD stream, DWORD proto, DWORD client,
                           LONG hdoc, DWORD name, DWORD lplpobj);

/* Asking an object about itself */
int   W16OleQueryType(DWORD obj, DWORD lptype);
int   W16OleQueryName(DWORD obj, DWORD buf, DWORD lpcb);
int   W16OleQuerySize(DWORD obj, DWORD lpsize);
int   W16OleQueryBounds(DWORD obj, DWORD lprc);
int   W16OleQueryOpen(DWORD obj);
int   W16OleQueryOutOfDate(DWORD obj);
int   W16OleQueryProtocol(DWORD obj, DWORD proto);
int   W16OleQueryReleaseStatus(DWORD obj);
int   W16OleQueryReleaseError(DWORD obj);
WORD  W16OleQueryReleaseMethod(DWORD obj);
DWORD W16OleQueryClientVersion(void);

/* Telling one about itself */
int   W16OleSetBounds(DWORD obj, DWORD lprc);
int   W16OleSetHostNames(DWORD obj, DWORD app, DWORD doc);
int   W16OleSetTargetDevice(DWORD obj, WORD htd);
int   W16OleSetColorScheme(DWORD obj, DWORD lppal);
int   W16OleRename(DWORD obj, DWORD name);
int   W16OleSetLinkUpdateOptions(DWORD obj, WORD opt);
int   W16OleGetLinkUpdateOptions(DWORD obj, DWORD lpopt);

/* Its presentation */
int   W16OleGetData(DWORD obj, WORD fmt, DWORD lph);
int   W16OleSetData(DWORD obj, WORD fmt, WORD h);
WORD  W16OleEnumFormats(DWORD obj, WORD fmt);
int   W16OleDraw(DWORD obj, WORD hdc, DWORD lprc, DWORD lpwrc, WORD hdcfmt);
BOOL  W16OleIsDcMeta(WORD hdc);

/* Its life */
int   W16OleClone(DWORD obj, DWORD client, LONG hdoc, DWORD name,
                  DWORD lplpobj);
int   W16OleEqual(DWORD a, DWORD b);
int   W16OleObjectConvert(DWORD obj, DWORD proto, DWORD client, LONG hdoc,
                          DWORD name, DWORD lplpobj);
int   W16OleDelete(DWORD obj);
int   W16OleRelease(DWORD obj);

/* And the ones that would need the server that is not there */
int   W16OleActivate(DWORD obj, WORD verb, BOOL show, BOOL takefocus,
                     WORD hwnd, DWORD lprc);
int   W16OleExecute(DWORD obj, WORD hcmd, WORD reserved);
int   W16OleClose(DWORD obj);
int   W16OleUpdate(DWORD obj);
int   W16OleReconnect(DWORD obj);
int   W16OleRequestData(DWORD obj, WORD fmt);
int   W16OleLockServer(DWORD obj, DWORD lph);
int   W16OleUnlockServer(LONG h);

/* What a finished task left behind, swept beside the table rather than
   after the bug - the rule 16.23 set and the ninth table to follow it. */
void  olecli_task_ended(int task);

/* The arithmetic half of the check: the documents, the object table,
   the clipboard path and the refusals. The stream and the client's own
   CallBack are apitest's half, because only 16-bit code can supply a
   vtable - see the note at the head of olecli.c. */
void  olecli_selftest(void);

/* Calling a vtable a 16-bit program supplied: the far pointer at `slot`
   of the table a structure names, and a call to it on the caller's
   stack with the caller's DS. Shared with olesvr.c, which needs the
   same two to call a server's Release. */
DWORD ole_vtbl_entry(DWORD lpstruct, int slot);
DWORD ole_call_vtbl(DWORD fn, const WORD *args, int n);

#endif /* WIN311_OLECLI_H */
