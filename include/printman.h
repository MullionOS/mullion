#ifndef WIN311_PRINTMAN_H
#define WIN311_PRINTMAN_H

/* Print Manager, the printers and their queue - see printman.c. */
void printman_init(void);       /* the classes, made outside any task */
void printman_open(void);       /* Main's icon, or Print Manager raised */
void printman_open_auto(void);  /* a document waiting: opened as an icon */
int  printman_is_open(void);

#endif
