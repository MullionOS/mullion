#ifndef WINSOCK16_H
#define WINSOCK16_H

#include "types.h"
#include "gdi.h"

/*
 * winsock.c - WINSOCK, Windows Sockets 1.1 for 16-bit programs, over the
 * kernel's own sockets (sock.h). Named winsock16.h so that it cannot be
 * mistaken for the vendor's header, which a Win16 program includes.
 * The ordinals are the specification's, read out of Open Watcom's
 * winsock.lib by tools/mkwin16names.py.
 */
WORD  W16WskAccept(WORD s, DWORD addr, DWORD addrlen);
int   W16WskBind(WORD s, DWORD addr, int len);
int   W16WskCloseSocket(WORD s);
int   W16WskConnect(WORD s, DWORD addr, int len);
int   W16WskGetPeerName(WORD s, DWORD addr, DWORD addrlen);
int   W16WskGetSockName(WORD s, DWORD addr, DWORD addrlen);
int   W16WskGetSockOpt(WORD s, int level, int opt, DWORD val, DWORD len);
DWORD W16WskHtonl(DWORD v);
WORD  W16WskHtons(WORD v);
DWORD W16WskNtohl(DWORD v);
WORD  W16WskNtohs(WORD v);
DWORD W16WskInetAddr(DWORD cp);
DWORD W16WskInetNtoa(DWORD in);
int   W16WskIoctlSocket(WORD s, LONG cmd, DWORD argp);
int   W16WskListen(WORD s, int backlog);
int   W16WskRecv(WORD s, DWORD buf, int len, int flags);
int   W16WskRecvFrom(WORD s, DWORD buf, int len, int flags, DWORD from,
                     DWORD fromlen);
int   W16WskSelect(int nfds, DWORD r, DWORD w, DWORD e, DWORD timeout);
int   W16WskSend(WORD s, DWORD buf, int len, int flags);
int   W16WskSendTo(WORD s, DWORD buf, int len, int flags, DWORD to, int tolen);
int   W16WskSetSockOpt(WORD s, int level, int opt, DWORD val, int len);
int   W16WskShutdown(WORD s, int how);
WORD  W16WskSocket(int af, int type, int protocol);
DWORD W16WskGetHostByAddr(DWORD addr, int len, int type);
DWORD W16WskGetHostByName(DWORD name);
DWORD W16WskGetProtoByName(DWORD name);
DWORD W16WskGetProtoByNumber(int proto);
DWORD W16WskGetServByName(DWORD name, DWORD proto);
DWORD W16WskGetServByPort(int port, DWORD proto);
int   W16WskGetHostName(DWORD name, int len);
int   W16WskAsyncSelect(WORD s, WORD hwnd, WORD msg, LONG events);
WORD  W16WskAsyncGetHostByAddr(WORD hwnd, WORD msg, DWORD addr, int len,
                               int type, DWORD buf, int buflen);
WORD  W16WskAsyncGetHostByName(WORD hwnd, WORD msg, DWORD name, DWORD buf,
                               int buflen);
WORD  W16WskAsyncGetProtoByNumber(WORD hwnd, WORD msg, int proto, DWORD buf,
                                  int buflen);
WORD  W16WskAsyncGetProtoByName(WORD hwnd, WORD msg, DWORD name, DWORD buf,
                                int buflen);
WORD  W16WskAsyncGetServByPort(WORD hwnd, WORD msg, int port, DWORD proto,
                               DWORD buf, int buflen);
WORD  W16WskAsyncGetServByName(WORD hwnd, WORD msg, DWORD name, DWORD proto,
                               DWORD buf, int buflen);
int   W16WskCancelAsyncRequest(WORD h);
DWORD W16WskSetBlockingHook(DWORD proc);
int   W16WskUnhookBlockingHook(void);
int   W16WskGetLastError(void);
void  W16WskSetLastError(int e);
int   W16WskCancelBlockingCall(void);
BOOL  W16WskIsBlocking(void);
int   W16WskStartup(WORD version, DWORD data);
int   W16WskCleanup(void);
int   W16WskFDIsSet(WORD s, DWORD set);

void  winsock_tick(void);               /* msgq.c: WSAAsyncSelect's messages */
void  winsock_task_ended(int task);     /* window.c's sweep */

#endif
