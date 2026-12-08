/*
 * bootlog.c - the whole log, written back to the stick the machine
 * booted from.
 *
 * The second real boot asked for it: the log painted on the screen goes
 * by faster than a camera, and covers the desktop being debugged. A
 * file can be read afterwards, all of it, on another machine. So the
 * ISO carries a small FAT16 partition labelled MULLIONLOG - appended by
 * the Makefile's `iso` rule, written by Etcher with everything else, and
 * mounted by Windows as a drive of its own - and every boot that finds it
 * writes BOOTnnnn.LOG there, the next number each time.
 *
 * Every character kprintf writes goes into a ring here as well as to the
 * serial port and the screen, from the first line of the boot. Nothing
 * can be written until the stick has been found and mounted, which is a
 * good way into the boot; the ring holds what came before, and the first
 * flush writes it.
 *
 * WHEN it is written is the design. Disk writes cannot happen inside
 * kprintf - it is called from interrupts, and from inside the very
 * drivers a flush goes through - so the ring is flushed:
 *
 *   - about once a second, from PeekMessage, which is where the system
 *     is idle and between programs;
 *   - at a few points of the boot, where a hang would leave nothing else
 *     to do it;
 *   - and on a kernel FAULT or a STALL, best effort, from wherever the
 *     machine was - which is exactly the case the file is for, and
 *     exactly the case where the drivers underneath may be the thing that
 *     broke. A flush already in progress is never entered twice.
 *
 * Each flush opens the file, appends and closes it, because closing is
 * what puts a FAT file's length back into its directory entry - so a
 * machine switched off at the power button leaves a file that ends at
 * the last flush rather than one that reads as empty.
 */

#include "bootlog.h"
#include "vfs.h"
#include "timer.h"
#include "serial.h"
#include "rtc.h"
#include "errrep.h"

#define RING        (1u << 20)              /* a boot is about 160K */
#define KEEP        40                      /* boots kept on the stick */

static char              g_ring[RING];
static volatile uint64_t g_head;            /* characters ever written */
static uint64_t          g_done;            /* of those, on the stick */
static char              g_path[48];     /* C:\BOOTnnnn yyyy-mm-dd hh.mm.LOG */
static int               g_ready, g_busy;
static uint32_t          g_last;

/* Windows' line ending, because the file is read in Notepad: serial_putc
   sends '\r' after '\n' through here as well, and that one is dropped. */
void bootlog_putc(char c)
{
    if (c == '\r') return;
    if (c == '\n') g_ring[g_head++ % RING] = '\r';
    g_ring[g_head++ % RING] = c;
}

/*
 * The ring as a program reads it - Debug Messages (dbwin.c): how many
 * characters have ever been written, and a copy of those from `*from`
 * on. A reader that has fallen more than the ring behind starts from the
 * oldest character still held, so it loses the oldest rather than reads
 * a half-overwritten line as new.
 */
const char *bootlog_path(void)
{
    return g_ready ? g_path : "";
}

uint64_t bootlog_written(void)
{
    return g_head;
}

uint32_t bootlog_copy(uint64_t *from, char *out, uint32_t max)
{
    uint64_t head = g_head, at = *from;
    uint32_t n = 0;

    if (head - at > RING) at = head - RING;
    while (at < head && n < max) out[n++] = g_ring[at++ % RING];
    *from = at;
    return n;
}

static int is_log_volume(const struct vfs_mount *m)
{
    int i;

    /* And WIN311LOG, which a stick made before milestone 22 carries. The
       rest is this boot's own C: - MULLIONLOG on a stick, MULLION on an
       installed disk (milestone 25, see vfs.h). */
    const char *want = m->label[0] == 'W' ? "WIN311LOG" : vfs_home_label();

    for (i = 0; want[i]; i++)
        if (m->label[i] != want[i]) return 0;
    return m->label[i] == 0 && !m->read_only;
}

/*
 * A log's number, or -1 for anything else: BOOTnnnn.LOG, or since
 * December 2026 BOOTnnnn followed by the date and time the boot began -
 * "BOOT0007 2026-12-06 16.21.LOG" - which is a long name, so it is read
 * from the dirent's long name where there is one. The number stays first
 * so that the names still sort in the order the boots happened.
 */
static int log_number(const struct vfs_dirent *de)
{
    const char *n = de->long_name[0] ? de->long_name : de->name;
    int i, v = 0, k = 0;

    if (n[0] != 'B' || n[1] != 'O' || n[2] != 'O' || n[3] != 'T') return -1;
    for (i = 4; i < 8; i++) {
        if (n[i] < '0' || n[i] > '9') return -1;
        v = v * 10 + (n[i] - '0');
    }
    if (n[8] != '.' && n[8] != ' ') return -1;
    while (n[k]) k++;
    if (k < 12 || n[k - 4] != '.' || n[k - 3] != 'L' || n[k - 2] != 'O'
        || n[k - 1] != 'G')
        return -1;
    return v;
}

static int put2(char *out, int n, unsigned v)
{
    out[n++] = (char)('0' + v / 10 % 10);
    out[n++] = (char)('0' + v % 10);
    return n;
}

/* The log's path: the number, then the date and time if the clock can
   be read - a dot between hour and minute, a colon being no name. */
static void name_for(char letter, int number, char *out)
{
    const char *tail = ".LOG";
    struct rtc_time t;
    int i, n = 0;

    out[n++] = letter; out[n++] = ':'; out[n++] = '\\';
    out[n++] = 'B'; out[n++] = 'O'; out[n++] = 'O'; out[n++] = 'T';
    n = put2(out, n, (unsigned)number / 100);
    n = put2(out, n, (unsigned)number);
    rtc_now(&t);
    if (t.valid) {
        out[n++] = ' ';
        n = put2(out, n, t.year / 100u);
        n = put2(out, n, t.year);
        out[n++] = '-';
        n = put2(out, n, t.month);
        out[n++] = '-';
        n = put2(out, n, t.day);
        out[n++] = ' ';
        n = put2(out, n, t.hour);
        out[n++] = '.';
        n = put2(out, n, t.minute);
    }
    for (i = 0; tail[i]; i++) out[n++] = tail[i];
    out[n] = 0;
}

void bootlog_init(void)
{
    struct vfs_mount *m = 0;
    struct vfs_file *f;
    struct vfs_dirent de;
    char root[4], path[24], prev83[16], prevshown[64];
    int i, hi = 0, count = 0, v, have = 0;
    char letter;

    for (letter = 'C'; letter <= 'Z'; letter++) {
        struct vfs_mount *c = vfs_by_letter(letter);
        if (c && is_log_volume(c)) { m = c; break; }
    }
    if (!m) {
        kprintf("bootlog: no writable %s volume, the log stays in memory\n",
                vfs_home_label());
        return;
    }

    root[0] = m->letter; root[1] = ':'; root[2] = '\\'; root[3] = 0;
    for (i = 0; vfs_readdir(root, i, &de) == 0; i++) {
        v = log_number(&de);
        if (v < 0) continue;
        count++;
        /* and which file the last boot wrote, for errrep.c */
        if (v > hi || !have) {
            const char *s = de.long_name[0] ? de.long_name : de.name;
            int k;
            for (k = 0; de.name[k] && k < 15; k++) prev83[k] = de.name[k];
            prev83[k] = 0;
            for (k = 0; s[k] && k < 63; k++) prevshown[k] = s[k];
            prevshown[k] = 0;
            have = 1;
        }
        if (v > hi) hi = v;
    }

    /* The oldest go, so the stick never fills: the last KEEP boots are
       what anybody will want, and the numbers keep climbing. A log's
       name carries a time nobody can work out from its number, so each
       is deleted by the name the directory gives it - one at a time, the
       listing starting again after each, since a deletion moves what
       follows it. */
    if (count >= KEEP) {
        int gone;

        do {
            gone = 0;
            for (i = 0; vfs_readdir(root, i, &de) == 0; i++) {
                v = log_number(&de);
                if (v < 0 || v > hi - KEEP) continue;
                path[0] = m->letter; path[1] = ':'; path[2] = '\\';
                for (v = 0; de.name[v] && v < 12; v++) path[3 + v] = de.name[v];
                path[3 + v] = 0;
                if (vfs_unlink(path) == 0) gone = 1;
                break;
            }
        } while (gone);
    }

    name_for(m->letter, (hi + 1) % 10000, g_path);
    if (vfs_create(g_path, &f) != 0) {
        kprintf("bootlog: %s would not be created\n", g_path);
        return;
    }
    vfs_close(f);
    if (have) errrep_previous(m->letter, prev83, prevshown);
    g_ready = 1;
    kprintf("bootlog: writing %s, %d earlier boots kept\n", g_path,
            count < KEEP ? count : KEEP - 1);
    bootlog_flush();
}

void bootlog_flush(void)
{
    struct vfs_file *f;
    uint64_t head;

    if (!g_ready || g_busy) return;
    g_busy = 1;

    head = g_head;
    if (head == g_done) { g_busy = 0; return; }

    if (vfs_open_rw(g_path, &f) != 0) {
        /* Said once: a stick pulled out stays pulled out. */
        g_ready = 0;
        g_busy = 0;
        kprintf("bootlog: %s would not reopen, the log stays in memory\n",
                g_path);
        return;
    }
    vfs_seek(f, 0, VFS_SEEK_END);

    if (head - g_done > RING) {
        static const char gap[] = "\r\n[... the ring overflowed here ...]\r\n";
        vfs_write(f, gap, sizeof gap - 1);
        g_done = head - RING;
    }
    while (g_done < head) {
        uint32_t at = (uint32_t)(g_done % RING);
        uint32_t n = (uint32_t)(head - g_done);

        if (n > RING - at) n = RING - at;
        if (vfs_write(f, g_ring + at, n) != (int)n) break;
        g_done += n;
    }
    vfs_close(f);
    g_busy = 0;
}

void bootlog_tick(void)
{
    uint32_t now;

    if (!g_ready) return;
    now = timer_ms();
    if (now - g_last < 1000) return;
    g_last = now;
    bootlog_flush();
}
