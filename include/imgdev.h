#ifndef WIN311_IMGDEV_H
#define WIN311_IMGDEV_H

#include "types.h"

/*
 * DISK IMAGES AS DRIVES - see imgdev.c. A floppy's .IMG or a CD's .ISO,
 * a file on a mounted volume, presented as a block device and mounted
 * at a drive letter of its own.
 */
#define IMG_MAX 8

/*
 * Mount the image at `path` on `letter`, or on the letter it would have
 * - A: or B: for a floppy, the first free from D: for anything else -
 * when `letter` is 0. 0 and the letter it went on in `*got`, or a
 * negative error: -1 no such file, -2 the letter is taken, -3 nothing
 * here reads it, -4 no room.
 */
int img_mount(const char *path, char letter, char *got);

/* Take the image on `letter` out: 0, -1 not an image, -2 a file on it is
   open. */
int img_unmount(char letter);

/* The n-th mounted image: 1 and its letter and file, or 0. */
int img_at(int n, char *letter, char *path, int max);

/* Whether `name` ends in an extension that is a disk image here. */
int img_is_image(const char *name);

/* Mount, read and take out the two images mkdisk.sh puts on C:. */
void img_selftest(void);

/* The same past 4 GB, when tools/mkbigdisk.sh's disk is attached. */
void img_big_selftest(void);

#endif
