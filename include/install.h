#ifndef INSTALL_H
#define INSTALL_H

/*
 * install.c - Install Mullion, milestone 25: the system this machine is
 * running from a stick, written onto a disk inside it so that it starts
 * without the stick.
 *
 * The whole disk is taken: a GPT with a BIOS boot partition, an EFI
 * system partition, MULLIONDSK holding slots A and B as the stick's
 * MULLIONSYS does, and the rest as C:, labelled MULLION. Every piece of
 * GRUB the disk needs is in the booted slot (tools/mkslot.sh), so a
 * stick installs the release it runs and an update brings the
 * installer's half along.
 */

void install_init(void);    /* the window class, at boot */
void install_open(void);    /* Program Manager's Install Mullion */

/* The desktop is up. A harness that asked through fw_cfg for
   opt/mullion/autoinstall gets an unattended install onto the first disk
   that can take one, and the machine switched off when it is done. */
void install_boot(void);

/* Milestone 44: the stick's C: grown to fill the stick, at the first
   boot, before anything opens a file on it - see install.c. And the
   boot line's grow=off, which leaves it. */
void install_grow_stick(void);
void install_grow_disable(void);

#endif
