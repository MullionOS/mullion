#ifndef WIN311_DBWIN_H
#define WIN311_DBWIN_H

/* Debug Messages, the kernel's log live in a window - see dbwin.c. */
void dbwin_init(void);          /* the classes, made outside any task */
void dbwin_open(void);

#endif
