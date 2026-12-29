/*
 * The wscons ioctl names hidms and hidmt answer, milestone 40 - written here, as
 * wscons is not ported: Mullion's pointer is ps2.c's, and the I2C mouse
 * reaches it through i2cglue.c. MIT licence, as the tree.
 */
#ifndef WIFI_DEV_WSCONS_WSCONSIO_H
#define WIFI_DEV_WSCONS_WSCONSIO_H

#define WSMOUSE_TYPE_TOUCHPAD   1
#define WSMOUSE_TYPE_TPANEL     2

#define WSMOUSEIO_GTYPE         0x5701
#define WSMOUSEIO_SCALIBCOORDS  0x5702
#define WSMOUSEIO_GCALIBCOORDS  0x5703
#define WSMOUSEIO_SETMODE       0x5704

/* What a touchpad driver says it is, and the two modes hidmt accepts;
   Mullion's pointer is always the compat one. */
#define WSMOUSE_COMPAT          0
#define WSMOUSE_NATIVE          1

#define WSMOUSEHW_RAW           0
#define WSMOUSEHW_MOUSE         1
#define WSMOUSEHW_TOUCHPAD      2
#define WSMOUSEHW_CLICKPAD      3
#define WSMOUSEHW_TPANEL        4

struct wsmouse_calibcoords {
    int minx, miny, maxx, maxy;
    int swapxy;
    int resx, resy;
    int samplelen;
};

#endif
