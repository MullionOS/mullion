/*
 * The I2C bus interface the ported dwiic and ihidev are written against,
 * milestone 40. OpenBSD's own i2cvar.h and i2c_io.h carry a four-clause
 * licence this tree has not taken on, so this is written here from what
 * the ported files call - the names and the shape of each call, which
 * are an interface, and nothing else. MIT licence, as the tree.
 */
#ifndef WIFI_DEV_I2C_I2CVAR_H
#define WIFI_DEV_I2C_I2CVAR_H

#include "bsd.h"

/* An operation: bit 1 clear reads, set writes; bit 0 ends with a STOP;
   bit 2 is SMBus block mode. The values are this file's; what matters
   is that the predicates below agree with them. */
typedef int i2c_op_t;
#define I2C_OP_READ             0
#define I2C_OP_READ_WITH_STOP   1
#define I2C_OP_WRITE            2
#define I2C_OP_WRITE_WITH_STOP  3
#define I2C_OP_READ_P(op)       (((op) & 2) == 0)
#define I2C_OP_WRITE_P(op)      (((op) & 2) != 0)
#define I2C_OP_STOP_P(op)       (((op) & 1) != 0)
#define I2C_OP_BLKMODE_P(op)    (((op) & 4) != 0)

typedef uint16_t i2c_addr_t;

#define I2C_F_POLL              0x01    /* spin rather than sleep */

struct i2c_controller {
    void        *ic_cookie;
    int        (*ic_acquire_bus)(void *, int);
    void       (*ic_release_bus)(void *, int);
    int        (*ic_exec)(void *, i2c_op_t, i2c_addr_t, const void *, size_t,
                          void *, size_t, int);
    void      *(*ic_intr_establish)(void *, void *, int, int (*)(void *),
                                    void *, const char *);
    void       (*ic_intr_disestablish)(void *, void *);
    const char *(*ic_intr_string)(void *, void *);
};
typedef struct i2c_controller *i2c_tag_t;

/* What a controller hands to the bus it attaches. */
struct i2cbus_attach_args {
    const char  *iba_name;
    i2c_tag_t    iba_tag;
    void       (*iba_bus_scan)(struct device *, struct i2cbus_attach_args *,
                               void *);
    void        *iba_bus_scan_arg;
};

/* What the bus hands to a device on it. ia_size is the HID descriptor's
   register for an ihidev; ia_cookie its name; ia_intr an interrupt or
   NULL, and ia_poll asks for polling. */
struct i2c_attach_args {
    i2c_tag_t    ia_tag;
    i2c_addr_t   ia_addr;
    int          ia_size;
    const char  *ia_name;
    void        *ia_cookie;
    void        *ia_intr;
    int          ia_poll;
};

#define iic_acquire_bus(ic, f)  (*(ic)->ic_acquire_bus)((ic)->ic_cookie, (f))
#define iic_release_bus(ic, f)  (*(ic)->ic_release_bus)((ic)->ic_cookie, (f))
#define iic_exec(ic, op, a, c, cl, b, bl, f) \
    (*(ic)->ic_exec)((ic)->ic_cookie, (op), (a), (c), (cl), (b), (bl), (f))
#define iic_intr_establish(ic, ih, lvl, fn, arg, name) \
    (*(ic)->ic_intr_establish)((ic)->ic_cookie, (ih), (lvl), (fn), (arg), \
                               (name))
#define iic_intr_disestablish(ic, ih) \
    (*(ic)->ic_intr_disestablish)((ic)->ic_cookie, (ih))
#define iic_intr_string(ic, ih) \
    (*(ic)->ic_intr_string)((ic)->ic_cookie, (ih))

int iicbus_print(void *, const char *);

#endif
