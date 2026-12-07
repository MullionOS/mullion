#ifndef WIN311_CTLMSG_H
#define WIN311_CTLMSG_H

/*
 * The control message numbers as the vendor's own Win16 header gives
 * them, generated into ctlmsg_gen.c by tools/mkctlmsg.py.
 *
 * **THE POINT IS THE COMPARISON, NOT THE TABLE.** A control message is
 * WM_USER plus a small number, and which small number is a fact about
 * Windows rather than a name this project may choose - 16.16 typed four
 * of the LB_ values in from Win32's numbering and got LB_GETCARETINDEX
 * and LB_SETITEMHEIGHT swapped with their neighbours. apitest passed,
 * because it used our own constants on both sides of the check.
 *
 * That is 16.14's LOADMENU ordinal again, and it gets 16.14's answer: two
 * tables from two sources compared at boot, so neither can be quietly
 * edited into agreement. `ctlmsg_check` is that comparison.
 */

struct ctlmsg {
    const char *name;
    unsigned    value;
};

extern const struct ctlmsg g_ctlmsgs[];
extern const int           g_ctlmsg_count;

/* Compare what user.h defines against what the vendor published, and
   say how many agree. Called from control_init. */
void ctlmsg_check(void);

#endif
