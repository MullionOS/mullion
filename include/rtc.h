#ifndef RTC_H
#define RTC_H

#include "types.h"

/*
 * The CMOS real-time clock, which is the PC/AT's own part and therefore
 * as period-correct as anything in this tree. It is here because a file
 * written without a date is a file that displays as 1980-00-00, and that
 * looks broken in a way a user would notice.
 *
 * The timer counts ticks since boot and answers "how long ago"; this
 * answers "when", and those are different questions. Nothing else needs
 * it yet.
 */

struct rtc_time {
    uint16_t year;      /* full, e.g. 2026 */
    uint8_t  month;     /* 1-12 */
    uint8_t  day;       /* 1-31 */
    uint8_t  hour;      /* 0-23 */
    uint8_t  minute;
    uint8_t  second;
    int      valid;     /* 0 when there is no usable clock */
};

void rtc_init(void);
void rtc_now(struct rtc_time *out);
void rtc_probe(struct rtc_time *out);   /* before rtc_init: the log's date */

/*
 * The same instant in the two words a FAT directory entry holds. Both
 * are zero when the clock could not be read, which is the legal way to
 * say "no date" and is what the entries carried before this existed.
 */
/*
 * Set the clock. Zero on success, -1 when there is no clock and -2 when
 * the value is not a date - which is refused rather than written,
 * because a clock holding month 13 goes on counting and every later
 * reading is then wrong somewhere that has nothing to do with it.
 *
 * **THIS IS THE HARDWARE'S CLOCK**, so a date set here is the one the
 * firmware reports to whatever boots next. See rtc.c for why that is
 * not gated the way 12.4's disk write is: nothing does it unless
 * somebody asks for it in a dialog.
 */
int rtc_set(const struct rtc_time *in);

void rtc_fat_stamp(uint16_t *date, uint16_t *time);

/*
 * The same, for an instant that is not now - which is what a DOS
 * directory search needs, `vfs_dirent` carrying an `mtime` in seconds
 * rather than in the entry's own words. `rtc_fat_stamp` is this called
 * with the clock, so there is one copy of the arithmetic.
 */
void rtc_fat_pack(int64_t unix_time, uint16_t *date, uint16_t *time);

/*
 * And the inverse, for a directory entry that is being READ: the two
 * words become seconds since 1970, which is the form `vfs_dirent`
 * carries. Zero in means zero out, because a zero date is how FAT says
 * there is none.
 */
int64_t rtc_from_fat(uint16_t date, uint16_t time);

/*
 * Seconds since 1970 back into fields, which is what SHOWING a stored
 * date needs - a file listing's column, where `rtc_now` answers about
 * the present. `valid` is false for a zero time, which is the "no date"
 * `vfs_dirent.mtime` documents.
 */
void rtc_civil_from_time(int64_t t, struct rtc_time *out);

/*
 * The conversions, checked against each other and against dates worked
 * out on paper. Prints its own score.
 */
void rtc_selftest(void);

/*
 * Seconds since 1970, which is what comparing two dates wants: a
 * certificate says it is valid between two instants, and answering
 * "is now between them" with six separate fields is six chances to get
 * a comparison backwards. Zero when there is no usable clock, and a
 * caller that cares has to notice - see x509.c, which refuses to judge
 * a validity period it cannot place itself inside.
 */
int64_t rtc_unix_time(void);

/*
 * The time to the hundredth, which DOS's get-time reports and the CMOS
 * clock does not have. **IT NEVER RUNS BACKWARDS**: the seconds and the
 * hundredths come from one count - the CMOS second, anchored to the
 * millisecond timer - where three copies of INT 21h 2Ch had taken the
 * second from the clock and the hundredths from uptime, so 22.97 was
 * followed by 22.02 whenever the two rolled over at different moments.
 * Duke Nukem 3D measures an interval that way and waited minutes.
 * Fills `out` and returns the hundredths, 0 to 99.
 */
int rtc_now_cs(struct rtc_time *out);

/*
 * The same conversion, for a date that did not come from this machine's
 * clock - a certificate's validity period, for instance. Shared rather
 * than copied because the leap-year arithmetic is exactly the kind of
 * thing that drifts between two copies and is then wrong in one of
 * them for one day in four years.
 */
int64_t rtc_time_from_civil(int year, int month, int day,
                            int hour, int minute, int second);

/*
 * The CMOS a DOS program reads through ports 70h and 71h: the clock's
 * registers in BCD and 24-hour form, status A with no update in
 * progress, status B saying so, status D saying the battery is good,
 * and nought for the rest. **A PROGRAM NEVER WRITES THE REAL ONE** -
 * both DOS paths keep the index and drop the data - so a game that
 * sets the clock or scribbles on the setup bytes changes nothing
 * outside itself. Rise of the Triad reads the time this way.
 */
uint8_t rtc_cmos_dos(uint8_t index);

#endif
