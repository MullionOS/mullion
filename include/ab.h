#ifndef AB_H
#define AB_H

/*
 * ab.c - the updatable stick's two system slots, milestone 24.3.
 *
 * mullion.img carries the system twice, in /slots/A and /slots/B on its
 * MULLIONSYS partition. GRUB picks one by its environment block,
 * /boot/grub/grubenv: `slot` is the good one, `next` asks for one try of
 * the other, and `tried` says a try is under way. The kernel is told
 * which it booted by `slot=A` or `slot=B` on its command line, and once
 * the desktop is up it CONFIRMS a tried slot, which makes it the good
 * one. A try that never reaches the desktop is never confirmed, so the
 * next boot finds `tried` still set and goes back to `slot` by itself.
 *
 * The live image, mullion.iso, has one system and passes no slot, and
 * then none of this does anything.
 */

#define AB_ENV_LEN 1024

void ab_set_booted(char slot);      /* from the command line */
char ab_booted(void);               /* 'A', 'B', or 0 off the live image */
void ab_confirm(void);              /* the desktop is up */
char ab_sys_letter(void);           /* MULLIONSYS's drive letter, or 0 */
/* Ask GRUB for one try of SLOT at the next boot, or with 0 take a request
   back: 0, or -1 having said why. Milestone 24.4. */
int  ab_set_next(char slot);
void ab_selftest(void);

/*
 * GRUB's environment block, as bytes, with no file in it: a header line,
 * name=value lines, and '#' to fill it to exactly AB_ENV_LEN - GRUB
 * writes it in place by its sectors, so its length must never change.
 * get answers 0 and the value; set answers 0, or -1 if it would not fit,
 * and an empty value removes the line.
 */
int ab_env_get(const char *env, const char *key, char *out, int outmax);
int ab_env_set(char *env, const char *key, const char *val);

#endif
