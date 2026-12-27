#ifndef WIN311_POWER_H
#define WIN311_POWER_H

/*
 * power.h - the battery, the AC adapter and the lid, milestone 40.
 *
 * ACPICA reads them (src/acpica/glue/power.c) and reports what it read
 * here; the Power applet and Program Manager ask. Plain C types and no
 * include, because both the kernel and the ACPICA side include it - see
 * acpibridge.h for why that matters.
 */

struct power_status {
    int      acpi;          /* ACPICA is up and reading these */
    int      ac;            /* 1 on AC power, 0 on battery, -1 unknown */
    int      batteries;     /* how many are present */
    int      percent;       /* charge, 0 to 100; -1 unknown */
    int      charging;      /* 1 while any battery charges */
    int      level;         /* POWER_HIGH, POWER_LOW or POWER_CRITICAL */
    int      lid;           /* 1 open, 0 closed, -1 there is none */
    unsigned battery_events;    /* status notifications seen */
    unsigned lid_events;        /* the lid opened or closed */
};

#define POWER_HIGH      0
#define POWER_LOW       1   /* at or under the firmware's warning level */
#define POWER_CRITICAL  2   /* at or under its low level, or flagged so */

/* What is known now. */
void power_get(struct power_status *st);

/* Said by the ACPICA side after it has read everything again. */
void power_report(const struct power_status *st);

/* The lid opened (1) or closed (0). */
void power_lid_event(int open);

/* A low-battery warning not yet said, and none now: raised once when the
   charge falls to critical on battery, and again only after AC or a
   higher level. Program Manager's timer asks. */
int  power_take_warning(void);

#endif
