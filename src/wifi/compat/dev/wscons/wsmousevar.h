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

/*
 * A touchpad, which imt and hidmt describe and then report as contacts:
 * where each finger is, and the pad's own button. wscons turns those
 * into pointer motion, taps and scrolling in its wstpad; here
 * i2cglue.c does, with a smaller set of gestures of its own.
 */
struct wsmousehw {
    int type;           /* WSMOUSE_TYPE_ */
    int hw_type;        /* WSMOUSEHW_ */
    int x_min, x_max, y_min, y_max;
    int h_res, v_res;   /* device units a millimetre, or 0 */
    int mt_slots;
    int flags;
};

struct wsmouse_param;

struct wsmousehw *wsmouse_get_hw(struct device *);
int  wsmouse_configure(struct device *, struct wsmouse_param *, u_int);
int  wsmouse_id_to_slot(struct device *, int);
void wsmouse_buttons(struct device *, u_int);
void wsmouse_mtstate(struct device *, int, int, int, int);
void wsmouse_input_sync(struct device *);
void wsmouse_set_mode(struct device *, int);

#define WSMOUSE_ABS_X   0
#define WSMOUSE_ABS_Y   1
void wsmouse_set(struct device *, int, int, int);

/* Buttons in wscons's order - bit 0 left, 1 middle, 2 right - and the
   motion with y counting up. */
void i2cglue_wsmouse_input(struct device *, u_int, int, int, int, int);
#define WSMOUSE_INPUT(dev, btns, dx, dy, dz, dw) \
    i2cglue_wsmouse_input((dev), (btns), (dx), (dy), (dz), (dw))

#endif
