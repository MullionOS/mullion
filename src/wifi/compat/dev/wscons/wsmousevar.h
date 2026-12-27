/*
 * The wscons mouse interface hidms and ims attach to, milestone 40 -
 * written here from what they call, OpenBSD's own wsmousevar.h carrying
 * a four-clause licence. What a mouse reports goes to i2cglue.c and from
 * there into ps2.c's one pointer. MIT licence, as the tree.
 */
#ifndef WIFI_DEV_WSCONS_WSMOUSEVAR_H
#define WIFI_DEV_WSCONS_WSMOUSEVAR_H

#include "bsd.h"

struct proc;

struct wsmouse_accessops {
    int  (*enable)(void *);
    int  (*ioctl)(void *, u_long, caddr_t, int, struct proc *);
    void (*disable)(void *);
};

struct wsmousedev_attach_args {
    const struct wsmouse_accessops *accessops;
    void *accesscookie;
};

int wsmousedevprint(void *, const char *);

#define WSMOUSE_ABS_X   0
#define WSMOUSE_ABS_Y   1
void wsmouse_set(struct device *, int, int, int);

/* Buttons in wscons's order - bit 0 left, 1 middle, 2 right - and the
   motion with y counting up. */
void i2cglue_wsmouse_input(struct device *, u_int, int, int, int, int);
#define WSMOUSE_INPUT(dev, btns, dx, dy, dz, dw) \
    i2cglue_wsmouse_input((dev), (btns), (dx), (dy), (dz), (dw))

#endif
