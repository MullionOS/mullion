#ifndef PWL_H
#define PWL_H

#include "types.h"

/*
 * pwl.c - THE PASSWORD LIST: saved passwords, encrypted with a key that
 * only the person's own logon password can make. Decided in December
 * 2026 by the person whose project this is, after agreeing that a Wi-Fi
 * password in WIFI.INI in plain text is as far from safe as it can be.
 *
 * WfW 3.11 did this with a logon box and a .PWL file per user; this is
 * one MULLION.PWL in the Windows directory, and modern arithmetic where
 * 1993's was famously weak: PBKDF2-HMAC-SHA256 turns the password and a
 * random salt into a key, and AES-256-GCM seals the list with it - so a
 * wrong password, a damaged file and a tampered one all fail the same
 * way, and nothing in the file says anything without the password. The
 * password itself is never stored; the key stays in memory while the
 * list is unlocked, to seal it again when something is saved.
 *
 * A key built into Mullion would protect nothing - the source is public
 * - and a TPM cannot be the base, because many supported machines have
 * none; one may be offered later as an option where there is one.
 *
 * An entry is a name and a value, both printable text without a tab or
 * a line break: "wifi:Name" and the network's key in hex, for one.
 */
int  pwl_exists(void);                  /* is there a list on the disk */
int  pwl_unlocked(void);
int  pwl_unlock(const char *password);  /* 0; -1 wrong; -2 none; -3 bad file */
int  pwl_create(const char *password);  /* 0, or -1 if it could not be written */
void pwl_lock(void);                    /* forget the key */

int  pwl_get(const char *name, char *out, int max);     /* 1 if found */
int  pwl_set(const char *name, const char *value);      /* 0 when written;
                                                           NULL removes */

/* PBKDF2-HMAC-SHA256, RFC 8018 - for the self-check, and for anything
   else that turns a password into a key. */
void pbkdf2_sha256(const uint8_t *pass, uint32_t passlen,
                   const uint8_t *salt, uint32_t saltlen, uint32_t rounds,
                   uint8_t *out, uint32_t outlen);

/* A new password for the list, which must be open or opened by the old
   one: 0; -1 the old one is wrong; -2 no list; -4 not written. And the
   list gone, files and key; how many entries it holds while open. */
int  pwl_change(const char *old_password, const char *new_password);
int  pwl_delete(void);
int  pwl_count(void);

/* The PWLIST module, for Control Panel's Passwords applet. */
WORD W16PwlGetState(void);              /* 0 no list, 1 shut, 2 open */
WORD W16PwlCount(void);
WORD W16PwlChange(DWORD old_password, DWORD new_password);
WORD W16PwlCreate(DWORD password);      /* 0, or 4 if not written */
BOOL W16PwlDelete(void);

void pwl_selftest(void);
void pwl_disktest(void);      /* on a volume of ours with no list */

#endif
