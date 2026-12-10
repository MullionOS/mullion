/*
 * ddeml16.h - DDEML, the DDE Management Library, as a module this kernel
 * is. See ddeml.c. Named so as not to be taken for the vendor's header.
 */
#ifndef WIN311_DDEML16_H
#define WIN311_DDEML16_H

#include "types.h"

WORD  W16DdeInitialize(DWORD pid, DWORD proc, DWORD afcmd, DWORD res);
BOOL  W16DdeUninitialize(DWORD id);
DWORD W16DdeConnectList(DWORD id, DWORD svc, DWORD topic, DWORD list,
                        DWORD pcc);
DWORD W16DdeQueryNextServer(DWORD list, DWORD prev);
BOOL  W16DdeDisconnectList(DWORD list);
DWORD W16DdeConnect(DWORD id, DWORD svc, DWORD topic, DWORD pcc);
BOOL  W16DdeDisconnect(DWORD hconv);
WORD  W16DdeQueryConvInfo(DWORD hconv, DWORD xact, DWORD pinfo);
BOOL  W16DdeSetUserHandle(DWORD hconv, DWORD id, DWORD user);
DWORD W16DdeClientTransaction(DWORD pdata, DWORD cb, DWORD hconv,
                              DWORD item, WORD fmt, WORD type,
                              DWORD timeout, DWORD presult);
BOOL  W16DdeAbandonTransaction(DWORD id, DWORD hconv, DWORD xact);
BOOL  W16DdePostAdvise(DWORD id, DWORD topic, DWORD item);
DWORD W16DdeCreateDataHandle(DWORD id, DWORD src, DWORD cb, DWORD off,
                             DWORD item, WORD fmt, WORD flags);
DWORD W16DdeAddData(DWORD h, DWORD src, DWORD cb, DWORD off);
DWORD W16DdeGetData(DWORD h, DWORD dst, DWORD max, DWORD off);
DWORD W16DdeAccessData(DWORD h, DWORD pcb);
BOOL  W16DdeUnaccessData(DWORD h);
BOOL  W16DdeFreeDataHandle(DWORD h);
WORD  W16DdeGetLastError(DWORD id);
DWORD W16DdeCreateStringHandle(DWORD id, DWORD psz, WORD codepage);
BOOL  W16DdeFreeStringHandle(DWORD id, DWORD hsz);
DWORD W16DdeQueryString(DWORD id, DWORD hsz, DWORD psz, DWORD max,
                        WORD codepage);
BOOL  W16DdeKeepStringHandle(DWORD id, DWORD hsz);
BOOL  W16DdeEnableCallback(DWORD id, DWORD hconv, WORD cmd);
DWORD W16DdeNameService(DWORD id, DWORD hsz1, DWORD hsz2, WORD cmd);
int   W16DdeCmpStringHandles(DWORD a, DWORD b);
DWORD W16DdeReconnect(DWORD hconv);
int   W16DdeWep(WORD code);

/* Every instance a finished task left behind, given back. */
void  dde_task_ended(int task);

/* The library checked against arithmetic, at boot. */
void  ddeml_selftest(void);

#endif
