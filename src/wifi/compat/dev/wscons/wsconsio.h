/*
 * The wscons ioctl names hidms answers, milestone 40 - written here, as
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

struct wsmouse_calibcoords {
    int minx, miny, maxx, maxy;
    int swapxy;
    int resx, resy;
    int samplelen;
};

#endif
