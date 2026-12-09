#ifndef UPDATE_H
#define UPDATE_H

#include "types.h"

/*
 * update.c - the updater, milestone 24.4: a check in the background, and
 * a new release written into the slot that is not running.
 *
 * WHAT IT ASKS AND WHAT IT TELLS. A check is one HTTPS GET of a manifest
 * - GitHub's "latest release" asset - with a User-Agent of "Mullion" and
 * nothing else: no version, no machine, no identifier. That is the
 * whole of what leaves the machine, and it is a rule rather than a
 * default (decided December 2026: no telemetry, ever).
 *
 * WHAT IT BELIEVES. The manifest is signed with the project's Ed25519
 * release key, which lives offline and whose public half is compiled in
 * (keys/release.pub, through tools/relsign.py header). A manifest is
 * believed only when that signature verifies over every byte before it;
 * then it must name a release NEWER than the one running and an expiry
 * not yet passed - so an old manifest replayed cannot roll a machine
 * back or hold it on a release with a known hole for ever. Every file is
 * held to its SHA-256 and its size from the manifest. TLS is privacy;
 * the signature is what the trust rests on.
 *
 * WHERE IT WRITES. Only on mullion.img, booted from a slot (ab.h): the
 * files go into the other slot, its old contents first removed, and
 * `next` is set in GRUB's block last of all - so a download that fails
 * half way leaves nothing asked for, and a release that does not come
 * up is never confirmed and the good slot boots again by itself.
 *
 * WHO DOES WHAT. A kernel thread waits for the network, checks, and
 * downloads into memory; the DISK is written from the message loop
 * (update_tick), which is where the boot log is written too, so that no
 * second thread ever touches the file system.
 *
 * TWO CHANNELS, 24.6. "Release", the default, asks UPDATE_SOURCE and
 * believes the release key alone. "Test builds" asks that AND the test
 * channel's manifest, UPDATE_TEST_SOURCE - a pre-release whose files each
 * test build replaces - and believes the second only with the TEST key
 * (keys/test.pub), whose secret half stays on the builder's machine.
 * Whichever believed manifest is newer is installed. A test build is
 * numbered after the release it follows - 2026.12.1.7 is the seventh
 * commit after 2026.12.1 - so it sorts after that release and before the
 * next, and a machine on Test builds takes the next release when it
 * comes. On Release, nothing signed with the test key is ever fetched,
 * let alone believed: `pick` is that rule, and the self-check holds it.
 * A machine moved back to Release keeps the test build it has until a
 * release newer than it arrives.
 *
 * SETTINGS, in UPDATE.INI in the Windows directory, section [Update]:
 *   Mode=Install | Notify | Off     default Install
 *   Channel=Release | Test          default Release
 *   Source=URL                      the manifest; default UPDATE_SOURCE
 *   TestSource=URL                  the test channel's; UPDATE_TEST_SOURCE
 *   Delay=seconds                   after the network is up; default 300
 *   Interval=hours                  between checks; default 24
 *
 * THREE CHANNELS, December 2026. "Dev builds" asks a third manifest,
 * UPDATE_DEV_SOURCE - the `dev` pre-release, built from the `dev` branch -
 * also believed only with the test key, and takes the newest believed of
 * the three. Each channel takes everything the ones before it take: Test
 * never asks for the dev manifest, as Release never asks for either.
 *   Channel=Dev                     and DevSource=URL, UPDATE_DEV_SOURCE
 *
 * A slot is numbered whenever it is built from this repository - after
 * the last release tag, with the commits since (tools/buildver.sh) - so
 * every build sorts. A slot whose VERSION says "dev" is one built where
 * that could not be worked out: it is checked and reported on and never
 * installed over, except on the dev channel, which exists to follow the
 * dev builds.
 */

#define UPDATE_SOURCE \
    "https://github.com/MullionOS/mullion/releases/latest/download/MANIFEST.TXT"
#define UPDATE_TEST_SOURCE \
    "https://github.com/MullionOS/mullion/releases/download/test/MANIFEST.TXT"
#define UPDATE_DEV_SOURCE \
    "https://github.com/MullionOS/mullion/releases/download/dev/MANIFEST.TXT"

void        update_boot(void);      /* the desktop is up: read the settings,
                                       start the thread */
void        update_tick(void);      /* the message loop: write what is ready */
const char *update_status(void);    /* one line, for the settings applet */
/* One sentence for Program Manager to put in a message box - an update
   installed, or one available - taken once. */
int         update_take_alert(char *out, int max);

/* UPDATE, the settings applet's module (spec/update.spec), 24.5. */
WORD W16UpdateGetInfo(DWORD buf, WORD which, WORD max);
void W16UpdateReload(void);
BOOL W16UpdateCheckNow(void);
WORD W16UpdateProgress(void);
void        update_selftest(void);

#endif
