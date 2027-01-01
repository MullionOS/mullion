#ifndef WIN311_DOSDPMI_H
#define WIN311_DOSDPMI_H

#include "types.h"

struct x86;

/*
 * The DPMI host and the XMS driver an interpreted DOS program finds -
 * milestone 18.11. See dosdpmi.c. dosrm.c owns the machine and lends the
 * host what DOS owns: conventional memory, and the end of the program.
 */
struct dpmih_dos {
    uint16_t (*alloc)(uint16_t paras, uint16_t *largest);
    int      (*free)(uint16_t seg);
    int      (*resize)(uint16_t seg, uint16_t paras, uint16_t *largest);
    void     (*refuse)(int key, const char *what, uint32_t a, uint32_t b);
    void     (*terminate)(int code);
    uint16_t (*psp)(void);              /* the running program's PSP      */
};

/* The traps the host's stubs use, F1 D0 to F1 DF. */
#define DPMIH_TRAP_LO 0xD0
#define DPMIH_TRAP_HI 0xDF

/* When a program starts: its machine, and how much memory past the
   first megabyte the buffer has. With none there is no host and no XMS. */
void dpmih_start(struct x86 *c, const struct dpmih_dos *dos);
void dpmih_stop(void);

/* The client ended - a child program that was one returned to its
   parent - and what it had goes. */
void dpmih_client_end(void);

/* INT 2Fh in real mode: 1687h, 4300h, 4310h. Answers 1 if it was ours. */
int  dpmih_int2f(struct x86 *c);

/* One of the host's own traps, in either mode. */
void dpmih_trap(struct x86 *c, uint8_t n);

/* Extended memory lent to a native child and given back - see
   dpmi_host. A handle, or 0 with none to lend. */
int  dpmih_ext_lend(uint32_t *at, uint32_t *size);
void dpmih_ext_return(int h);

/* Whether a DPMI client is running, for the log. */
int  dpmih_active(void);

/* Whether there is an EMS driver: the device EMMXXXX0 opens. */
int  dpmih_ems(void);

/* Whether a DOS or BIOS call whose frame says CS:IP came from a 32-bit
   client with its own bases, and so takes 32-bit offsets. */
int  dpmih_dos_off32(uint16_t cs, uint16_t ip);

#endif
