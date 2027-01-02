/*
 * rtc.c - the CMOS real-time clock.
 *
 * Two ports: 0x70 selects a register, 0x71 reads it. That interface is
 * from the PC/AT and has not changed since, which makes this one of the
 * few places where the era-correct answer and the modern one are the
 * same piece of hardware.
 *
 * Three things make it more than two IN instructions:
 *
 *   - The chip updates itself once a second, and reading during an
 *     update gives a value that is part old and part new. Status
 *     register A bit 7 says an update is in progress.
 *   - The values may be BCD or binary, and 12-hour or 24-hour, and which
 *     one is a property of the machine rather than a constant. Status
 *     register B says which.
 *   - The century register is not standardised. It is usually 0x32, and
 *     it is usually right, and "usually" is why the year is sanity
 *     checked against a range rather than trusted.
 */

#include "rtc.h"
#include "io.h"
#include "serial.h"
#include "timer.h"

#define CMOS_ADDR       0x70
#define CMOS_DATA       0x71

#define CMOS_SECOND     0x00
#define CMOS_MINUTE     0x02
#define CMOS_HOUR       0x04
#define CMOS_DAY        0x07
#define CMOS_MONTH      0x08
#define CMOS_YEAR       0x09
#define CMOS_STATUS_A   0x0A
#define CMOS_STATUS_B   0x0B
#define CMOS_CENTURY    0x32

#define STATUS_A_UPDATING 0x80
#define STATUS_B_24HOUR   0x02
#define STATUS_B_BINARY   0x04

static int g_present;

/*
 * The high bit of the address port is the NMI mask on most chipsets, so
 * it is left clear: setting it would disable non-maskable interrupts as
 * a side effect of reading the time.
 */
static uint8_t cmos_read(uint8_t reg)
{
    outb(CMOS_ADDR, (uint8_t)(reg & 0x7F));
    io_wait();
    return inb(CMOS_DATA);
}

static void cmos_write(uint8_t reg, uint8_t val)
{
    outb(CMOS_ADDR, (uint8_t)(reg & 0x7F));
    io_wait();
    outb(CMOS_DATA, val);
    io_wait();
}

static int updating(void)
{
    return cmos_read(CMOS_STATUS_A) & STATUS_A_UPDATING;
}

static uint8_t from_bcd(uint8_t v)
{
    return (uint8_t)((v & 0x0F) + ((v >> 4) * 10));
}

/* And back, for `rtc_set`. The flag rather than two functions, because
   whether the chip is in BCD is one bit of status B that both
   directions have to read the same way. */
static uint8_t to_bcd(uint8_t v, int bcd);

uint8_t rtc_cmos_dos(uint8_t index)
{
    struct rtc_time t;
    int64_t days;

    index &= 0x7F;
    switch (index) {
    case 0x0A: return 0x26;                 /* 32768 Hz, 1024 Hz, no UIP */
    case 0x0B: return 0x02;                 /* 24-hour, BCD */
    case 0x0C: return 0x00;
    case 0x0D: return 0x80;                 /* the battery is good */
    }
    if (index > 0x09 && index != 0x32) return 0;
    rtc_now(&t);
    if (!t.valid) return 0;
    switch (index) {
    case 0x00: return to_bcd(t.second, 1);
    case 0x02: return to_bcd(t.minute, 1);
    case 0x04: return to_bcd(t.hour, 1);
    case 0x06:                              /* 1 is Sunday */
        days = rtc_time_from_civil(t.year, t.month, t.day, 0, 0, 0) / 86400;
        return (uint8_t)(((days + 4) % 7 + 7) % 7 + 1);
    case 0x07: return to_bcd(t.day, 1);
    case 0x08: return to_bcd(t.month, 1);
    case 0x09: return to_bcd((uint8_t)(t.year % 100), 1);
    case 0x32: return to_bcd((uint8_t)(t.year / 100), 1);
    }
    return 0;                               /* the alarm registers */
}

static uint8_t to_bcd(uint8_t v, int bcd)
{
    if (!bcd) return v;
    return (uint8_t)(((v / 10) << 4) | (v % 10));
}

/* One complete snapshot, taken while no update is in progress. */
static void read_raw(struct rtc_time *t, uint8_t *century)
{
    t->second = cmos_read(CMOS_SECOND);
    t->minute = cmos_read(CMOS_MINUTE);
    t->hour   = cmos_read(CMOS_HOUR);
    t->day    = cmos_read(CMOS_DAY);
    t->month  = cmos_read(CMOS_MONTH);
    t->year   = cmos_read(CMOS_YEAR);
    *century  = cmos_read(CMOS_CENTURY);
}

static int same(const struct rtc_time *a, const struct rtc_time *b)
{
    return a->second == b->second && a->minute == b->minute
        && a->hour == b->hour && a->day == b->day
        && a->month == b->month && a->year == b->year;
}

void rtc_now(struct rtc_time *out)
{
    struct rtc_time a, b;
    uint8_t ca, cb, status_b;
    int spin;

    out->valid = 0;
    if (!g_present) return;

    /*
     * Wait out an update, then read twice and accept only when the two
     * agree. Waiting alone is not enough: an update can start between
     * the check and the reads, and the second reading is what catches
     * it. Both waits are bounded, because a machine with no clock must
     * not hang the boot.
     */
    for (spin = 0; spin < 1000000 && updating(); spin++)
        ;
    if (spin >= 1000000) return;

    read_raw(&a, &ca);

    for (spin = 0; spin < 8; spin++) {
        int wait;

        for (wait = 0; wait < 1000000 && updating(); wait++)
            ;
        read_raw(&b, &cb);
        if (same(&a, &b) && ca == cb) break;
        a = b;
        ca = cb;
    }

    status_b = cmos_read(CMOS_STATUS_B);

    if (!(status_b & STATUS_B_BINARY)) {
        /* The 12-hour PM bit lives in the high bit of the hour and has
           to come off before the BCD conversion, or it corrupts the
           tens digit rather than being ignored. */
        uint8_t pm = (uint8_t)(a.hour & 0x80);

        a.second = from_bcd(a.second);
        a.minute = from_bcd(a.minute);
        a.hour   = (uint8_t)(from_bcd((uint8_t)(a.hour & 0x7F)) | pm);
        a.day    = from_bcd(a.day);
        a.month  = from_bcd(a.month);
        a.year   = from_bcd((uint8_t)a.year);
        ca       = from_bcd(ca);
    }

    if (!(status_b & STATUS_B_24HOUR) && (a.hour & 0x80))
        a.hour = (uint8_t)(((a.hour & 0x7F) % 12) + 12);

    /* A century register that reads as something impossible is one that
       is not implemented, and the usual fallback is the one every BIOS
       of this era used: two-digit years below 80 are the 2000s. */
    if (ca >= 19 && ca <= 21) a.year = (uint16_t)(ca * 100 + a.year);
    else                      a.year = (uint16_t)(a.year + (a.year < 80 ? 2000 : 1900));

    if (a.month < 1 || a.month > 12 || a.day < 1 || a.day > 31 ||
        a.hour > 23 || a.minute > 59 || a.second > 59 ||
        a.year < 1980 || a.year > 2200)
        return;

    *out = a;
    out->valid = 1;
}

/*
 * FAT packs a date into one word and a time into another: the year is
 * an offset from 1980, and the seconds field counts two at a time, which
 * is why a FAT timestamp is only ever even.
 */
/*
 * Days from 1970-01-01 to a civil date, by the standard shift-the-year
 * trick: moving the start of the year to March puts the leap day at the
 * END of the year, where it stops perturbing every month after it. The
 * era is four hundred years, which is the period over which the whole
 * Gregorian leap rule repeats exactly.
 */
static int64_t days_from_civil(int y, int m, int d)
{
    int era, yoe, doy, doe;

    y -= (m <= 2);
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = y - era * 400;                            /* 0..399 */
    doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;    /* 0..146096 */

    return (int64_t)era * 146097 + doe - 719468;
}

int64_t rtc_time_from_civil(int year, int month, int day,
                            int hour, int minute, int second)
{
    return days_from_civil(year, month, day) * 86400
           + (int64_t)hour * 3600 + (int64_t)minute * 60 + second;
}

int64_t rtc_unix_time(void)
{
    struct rtc_time t;

    rtc_now(&t);
    if (!t.valid) return 0;

    return rtc_time_from_civil(t.year, t.month, t.day,
                               t.hour, t.minute, t.second);
}

/*
 * **ONE PACKER, BECAUSE 17.6 WANTED THE SAME ARITHMETIC FOR A DIFFERENT
 * INSTANT.** `rtc_fat_stamp` packs NOW, for a file being written; the
 * DOS directory search packs the `mtime` an entry already carries, and a
 * second copy of two shifts is exactly the shape this project has
 * spent milestones undoing. `rtc_from_fat` is the inverse of this.
 */
void rtc_fat_pack(int64_t unix_time, uint16_t *date, uint16_t *time)
{
    struct rtc_time t;

    *date = 0;
    *time = 0;
    if (!unix_time) return;          /* zero is how FAT says "no date" */

    rtc_civil_from_time(unix_time, &t);
    *date = (uint16_t)(((t.year - 1980) << 9) | (t.month << 5) | t.day);
    *time = (uint16_t)((t.hour << 11) | (t.minute << 5) | (t.second / 2));
}

/*
 * ----------------------------------------------------------------------
 * SETTING THE CLOCK, WHICH IS WHAT A DATE/TIME APPLET IS
 * ----------------------------------------------------------------------
 * Milestone 17.6, and the one thing in it that reaches outside this
 * machine's own state: the CMOS clock is the HARDWARE's, so a date set
 * here is the date the firmware reports to whatever boots next.
 *
 * **IT IS DONE, AND THE REASON IT IS NOT GATED THE WAY A DISK WRITE IS
 * MATTERS.** 12.4's write self-check is gated on a volume label because
 * a BOOT performs it, unasked, on whatever disks happen to be attached.
 * Nothing here happens unless somebody types a date into a dialog and
 * presses OK, which is as explicit as a request gets - and a Date &
 * Time applet that cannot set the date is a dead applet rather than a
 * cautious one. 3.x's set the clock; so does this.
 *
 * What IS refused is a value that is not a date. A clock handed month
 * 13 keeps counting and reports it, and every later reading - a file's
 * timestamp, File Manager's listing, `rtc_unix_time` - is then wrong in
 * a way that has nothing to do with the clock.
 */
static int plausible(const struct rtc_time *t)
{
    static const int len[12] = { 31, 29, 31, 30, 31, 30,
                                 31, 31, 30, 31, 30, 31 };

    if (t->year < 1980 || t->year > 2099) return 0;
    if (t->month < 1 || t->month > 12)    return 0;
    if (t->day < 1 || t->day > len[t->month - 1]) return 0;
    if (t->hour > 23 || t->minute > 59 || t->second > 59) return 0;

    /* February, properly: the 29th exists only in a leap year, and
       `len` above admits it so that the month test stays one table. */
    if (t->month == 2 && t->day == 29) {
        int y = t->year;

        if (!(y % 4 == 0 && (y % 100 != 0 || y % 400 == 0))) return 0;
    }
    return 1;
}

int rtc_set(const struct rtc_time *in)
{
    struct rtc_time t = *in;
    uint8_t b;
    int bcd, tries;

    if (!g_present) return -1;
    if (!plausible(&t)) return -2;

    /*
     * **WAIT FOR THE UPDATE TO FINISH BEFORE WRITING, NOT AFTER.** The
     * chip rolls the registers over once a second and a write landing
     * in that window is overwritten or half-applied - the same hazard
     * `rtc_now` reads around, in the other direction. There is no way
     * to ask how long is left, so this is a bounded spin.
     */
    for (tries = 0; tries < 1000000 && updating(); tries++)
        ;

    b   = cmos_read(CMOS_STATUS_B);
    bcd = !(b & STATUS_B_BINARY);

    /*
     * And the hour goes back in whatever form the chip is keeping,
     * which for a 12-hour chip means the high bit of the register is
     * PM. `read_raw` already understands both; writing only the 24-hour
     * form would set a 12-hour clock to a plausible wrong hour.
     */
    {
        uint8_t hour = t.hour;
        int pm = 0;

        if (!(b & STATUS_B_24HOUR)) {
            pm = (hour >= 12);
            hour = (uint8_t)(hour % 12);
            if (!hour) hour = 12;
        }

        cmos_write(CMOS_SECOND, to_bcd(t.second, bcd));
        cmos_write(CMOS_MINUTE, to_bcd(t.minute, bcd));
        cmos_write(CMOS_HOUR,
                   (uint8_t)(to_bcd(hour, bcd) | (pm ? 0x80 : 0)));
        cmos_write(CMOS_DAY,    to_bcd(t.day, bcd));
        cmos_write(CMOS_MONTH,  to_bcd(t.month, bcd));
        cmos_write(CMOS_YEAR,   to_bcd((uint8_t)(t.year % 100), bcd));
        cmos_write(CMOS_CENTURY, to_bcd((uint8_t)(t.year / 100), bcd));
    }

    kprintf("rtc: clock set to %04d-%02d-%02d %02d:%02d:%02d\n",
            t.year, t.month, t.day, t.hour, t.minute, t.second);
    return 0;
}

void rtc_fat_stamp(uint16_t *date, uint16_t *time)
{
    /*
     * And an unreadable clock answers zero, which `rtc_fat_pack` turns
     * into the pair of zeroes that mean "no date" - so the two kinds of
     * not knowing arrive at the same answer by one road.
     */
    rtc_fat_pack(rtc_unix_time(), date, time);
}

/*
 * And the inverse of `days_from_civil`, which is what SHOWING a stored
 * date needs. The algorithm is the same shift-the-year-to-March one run
 * backwards, so the two are a pair and the leap-year rule appears in
 * neither: era arithmetic over a 400-year cycle has it built in.
 *
 * Checked by arithmetic rather than by eye - see `rtc_selftest`, where
 * the round trip has to come home for a handful of dates including a
 * leap day and the epoch itself.
 */
static void civil_from_days(int64_t z, int *y, unsigned *m, unsigned *d)
{
    int64_t era;
    unsigned doe, yoe, doy, mp;

    z += 719468;                      /* shift the epoch to 0000-03-01 */
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = (unsigned)(z - era * 146097);                  /* 0..146096 */
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);       /* 0..365 */
    mp  = (5 * doy + 2) / 153;                           /* 0..11, Mar=0 */

    *d = doy - (153 * mp + 2) / 5 + 1;                   /* 1..31 */
    *m = mp < 10 ? mp + 3 : mp - 9;                      /* 1..12 */
    *y = (int)(yoe + era * 400) + (*m <= 2);
}

void rtc_civil_from_time(int64_t t, struct rtc_time *out)
{
    int64_t days = t / 86400;
    int64_t rem  = t % 86400;
    unsigned m, d;
    int y;

    /* A negative time is before 1970 and floors rather than truncates,
       or the day comes out one too late and the clock negative. */
    if (rem < 0) { rem += 86400; days--; }

    civil_from_days(days, &y, &m, &d);

    out->year   = (uint16_t)y;
    out->month  = (uint8_t)m;
    out->day    = (uint8_t)d;
    out->hour   = (uint8_t)(rem / 3600);
    out->minute = (uint8_t)((rem / 60) % 60);
    out->second = (uint8_t)(rem % 60);
    out->valid  = t != 0;
}

/*
 * The anchor is the CMOS second and the millisecond count it was read
 * at; the time is the anchor plus what the timer says since. It is
 * moved only FORWARDS: when the clock is seen to have ticked past the
 * count, which brings the hundredths onto the clock's own second edge
 * the first time that happens, or when the two disagree by more than a
 * couple of seconds because somebody set the clock - and even then the
 * answer handed out never goes back past the last one.
 */
int rtc_now_cs(struct rtc_time *out)
{
    static int64_t base_s, last_cs;
    static DWORD   base_ms, read_ms;
    static int     anchored;
    int64_t cmos, now_s, now_cs;
    DWORD ms = timer_ms();

    /*
     * **AND THE CLOCK IS READ ONCE A SECOND, NOT ONCE A CALL.** A CMOS
     * read is a dozen port accesses and a wait on the update flag, which
     * under emulation is the slowest thing a program can ask for - and a
     * DOS program polls get-time in a tight loop when it waits. Between
     * readings the anchor answers, which it can because the timer is what
     * moves the hundredths anyway.
     */
    if (anchored && ms - read_ms < 1000) {
        cmos = 0;
    } else {
        cmos = rtc_unix_time();
        read_ms = ms;
        if (!cmos) { rtc_now(out); return 0; }
    }
    now_s = anchored ? base_s + (int64_t)((ms - base_ms) / 1000) : 0;
    if (cmos && (!anchored || cmos > now_s || now_s - cmos > 2)) {
        base_s = cmos;
        base_ms = ms;
        anchored = 1;
    }
    now_cs = base_s * 100 + (int64_t)((ms - base_ms) / 10);
    if (now_cs < last_cs) now_cs = last_cs;
    last_cs = now_cs;
    rtc_civil_from_time(now_cs / 100, out);
    return (int)(now_cs % 100);
}

/*
 * And back, which is what a directory listing wants: FAT stores the two
 * words and `vfs_dirent` carries seconds since 1970, because that is the
 * form the comparison above argues for - a sort by date is one subtract
 * rather than six fields in the right order.
 *
 * **A zero date is "no date" and comes back as zero**, which is what
 * `rtc_fat_stamp` writes when the clock could not be read and what every
 * entry in this project carried before 12.4. Year zero is 1980 in this
 * encoding, so there is no other value that could mean it.
 */
int64_t rtc_from_fat(uint16_t date, uint16_t time)
{
    int year, month, day;

    if (!date) return 0;

    year  = 1980 + ((date >> 9) & 0x7F);
    month = (date >> 5) & 0x0F;
    day   = date & 0x1F;

    /* A month or day of zero is not a date, and the civil arithmetic
       below would happily answer for one. */
    if (month < 1 || month > 12 || day < 1 || day > 31) return 0;

    return rtc_time_from_civil(year, month, day,
                               (time >> 11) & 0x1F,
                               (time >> 5) & 0x3F,
                               (time & 0x1F) * 2);
}

/*
 * The conversions, against numbers worked out on paper.
 *
 * **A ROUND TRIP ON ITS OWN WOULD PASS WITH BOTH DIRECTIONS WRONG THE
 * SAME WAY**, which is why four of the eleven bits are absolute: the
 * epoch is zero, a known date is a known number, and a leap day has to
 * land on the 29th rather than on the 1st of March.
 */
void rtc_selftest(void)
{
    struct rtc_time t;
    int64_t v;
    int bits = 0;

    /* 1 The epoch itself. */
    rtc_civil_from_time(0, &t);
    if (t.year == 1970 && t.month == 1 && t.day == 1 &&
        !t.hour && !t.minute && !t.second) bits |= 1 << 0;

    /* 2 A date with a number anybody can check: 2001-09-09 01:46:40 is
         1000000000, which is the one unix time everyone has seen. */
    rtc_civil_from_time(1000000000LL, &t);
    if (t.year == 2001 && t.month == 9 && t.day == 9 &&
        t.hour == 1 && t.minute == 46 && t.second == 40) bits |= 1 << 1;

    /* 3 And forwards, which is the inverse holding rather than the two
         being wrong together. */
    if (rtc_time_from_civil(2001, 9, 9, 1, 46, 40) == 1000000000LL)
        bits |= 1 << 2;

    /* 4 A LEAP DAY. 2000 is a leap year by the 400 rule, which is the
         one the century rule would get wrong. */
    v = rtc_time_from_civil(2000, 2, 29, 12, 0, 0);
    rtc_civil_from_time(v, &t);
    if (t.year == 2000 && t.month == 2 && t.day == 29) bits |= 1 << 3;

    /* 5 And 1900 is NOT one, so 1900-03-01 is the day after the 28th. */
    v = rtc_time_from_civil(1900, 2, 28, 0, 0, 0);
    rtc_civil_from_time(v + 86400, &t);
    if (t.year == 1900 && t.month == 3 && t.day == 1) bits |= 1 << 4;

    /* 6 Before the epoch, where the remainder has to floor rather than
         truncate or the day comes out one too late. */
    rtc_civil_from_time(-1, &t);
    if (t.year == 1969 && t.month == 12 && t.day == 31 &&
        t.hour == 23 && t.minute == 59 && t.second == 59) bits |= 1 << 5;

    /* 7 The FAT encoding, on the date the 3.11 media carries: 1 November
         1993. Year 13 since 1980 in the top seven bits. */
    v = rtc_from_fat((uint16_t)((13 << 9) | (11 << 5) | 1), 0);
    rtc_civil_from_time(v, &t);
    if (t.year == 1993 && t.month == 11 && t.day == 1) bits |= 1 << 6;

    /* 8 A FAT time, whose seconds are stored halved - so an odd second
         cannot be represented and 59 comes back as 58. */
    v = rtc_from_fat((uint16_t)((13 << 9) | (11 << 5) | 1),
                     (uint16_t)((23 << 11) | (59 << 5) | (59 / 2)));
    rtc_civil_from_time(v, &t);
    if (t.hour == 23 && t.minute == 59 && t.second == 58) bits |= 1 << 7;

    /* 9 A ZERO FAT DATE IS NO DATE, which is what every entry carried
         before 12.4 and what the clock answers when it cannot be read.
         Year zero would otherwise be a perfectly good 1980. */
    if (rtc_from_fat(0, 0) == 0) bits |= 1 << 8;

    /* 10 And so is a date whose month or day is zero, which the civil
          arithmetic would happily answer for. */
    if (rtc_from_fat((uint16_t)(13 << 9), 0) == 0) bits |= 1 << 9;

    /* 11 A zero time is not valid, which is how a listing knows it has
          no date to show rather than showing 1970. */
    rtc_civil_from_time(0, &t);
    if (!t.valid) bits |= 1 << 10;

    kprintf("rtc: selftest %s, %d of %d\n",
            bits == 0x7FF ? "OK" : "FAILED", bits, 0x7FF);
}

/*
 * The clock read before rtc_init has decided it is there: for the boot
 * log's second line, which is printed before anything else is set up so
 * that a log read on another machine says at its top when it was made.
 * Port I/O and nothing else, so it is safe that early; rtc_init still
 * makes the decision every later reader goes by.
 */
void rtc_probe(struct rtc_time *out)
{
    int was = g_present;

    g_present = 1;
    rtc_now(out);
    g_present = was;
}

void rtc_init(void)
{
    struct rtc_time t;

    g_present = 1;
    rtc_now(&t);

    if (!t.valid) {
        g_present = 0;
        kprintf("rtc: no usable clock, written files get no date\n");
        return;
    }

    kprintf("rtc: %u-%02u-%02u %02u:%02u:%02u\n",
            (uint32_t)t.year, (uint32_t)t.month, (uint32_t)t.day,
            (uint32_t)t.hour, (uint32_t)t.minute, (uint32_t)t.second);
}
