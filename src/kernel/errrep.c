/*
 * errrep.c - ERROR REPORT: a boot that stopped, written up afterwards.
 *
 * Asked for in December 2026 by the person whose project this is, and
 * decided as a no-server version first: the kernel already writes its
 * whole log to the stick or the disk, flushed on a kernel fault and on a
 * stall, so the report is made from that log by the NEXT boot - the one
 * that can still draw a dialog. 3.1's own tool for this was Dr. Watson;
 * this one is only an error report, in its own words.
 *
 * WHAT HAPPENS:
 *
 *   - A boot that stops says so in its log: errrep_mark prints one line,
 *     MARK and the reason, just before the fault reporter's or the stall
 *     watchdog's flush. The mark is the only state there is - no flag
 *     file, no setting - so a report is offered exactly once: the boot
 *     after the one that stopped reads it, and the boot after that reads
 *     a log that has none.
 *   - bootlog_init tells errrep_previous which file the last boot wrote,
 *     before it starts the next. errrep_boot reads it once the desktop is
 *     up and looks for the mark.
 *   - Program Manager's timer asks errrep_poll, which asks the person in
 *     a message box. Yes builds the report, shows ALL of it, and Save
 *     writes it beside the log - REPORTnnnn ... .TXT for BOOTnnnn ... .LOG
 *     - for the person to attach to an issue by hand.
 *
 * NOTHING IS EVER SENT. The rule is in update.h: no telemetry, ever. A
 * report is made only when asked for, shown first, and saved; what
 * happens to it next is the person's business.
 *
 * SCRUBBING IS NOT OPTIONAL, because an issue on GitHub is public and a
 * log is not written for strangers: it carries Wi-Fi network names and
 * the routers' hardware addresses - which public Wi-Fi maps turn into a
 * street address - IP addresses, printer names on the network and the
 * names of documents. errrep_scrub hides those by their SHAPE rather
 * than by which subsystem printed them, so a line nobody thought of when
 * this was written is still scrubbed: anything in double quotes, six hex
 * pairs, a dotted quad, a ".local" name, the host of a URL, and every
 * folder and document name in a path. What it keeps is what a bug report
 * needs: version numbers, addresses inside the kernel, PCI and USB ids,
 * and the names of programs. And the report is shown in full before it
 * is saved, because a rule written by shape will one day miss a shape.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#include "errrep.h"
#include "user.h"
#include "window.h"
#include "dialog.h"
#include "control.h"
#include "font.h"
#include "vfs.h"
#include "kalloc.h"
#include "serial.h"
#include "rtc.h"
#include "fwcfg.h"
#include "version.h"
#include "bootlog.h"

#define MARK        "report: this boot stops here - "
#define LOG_MAX     (1u << 20)      /* the most of a log read back */
#define LOG_HEAD    (192u << 10)    /* of that, from the start */
#define REP_MAX     32000           /* the report, as text */
#define TAIL        250             /* the last lines of the log */
#define HW_MAX      80              /* hardware lines */
#define LINE        240             /* a line, scrubbed */

#define IDC_LIST    100
#define IDC_TEXT    101

static char     g_letter;
static char     g_prev83[16];
static char     g_shown[64];
static char     g_why[120];
static int      g_offer;
static char    *g_log;
static uint32_t g_loglen;
static char    *g_rep;
static uint32_t g_replen;
static char     g_saved[80];
static char     g_suffix[20];       /* " NOTEPAD" for a program's report */
static int      g_app;              /* the report is about a program */
static int      g_app_offer, g_live;
static char     g_app_why[120], g_app_name[16];

/* ------------------------------------------------------------------ */
/* The mark                                                            */

void errrep_mark(const char *why)
{
    kprintf("%s%s\n", MARK, why);
}

void errrep_previous(char letter, const char *name83, const char *shown)
{
    int i;

    g_letter = letter;
    for (i = 0; name83[i] && i < (int)sizeof g_prev83 - 1; i++)
        g_prev83[i] = name83[i];
    g_prev83[i] = 0;
    for (i = 0; shown[i] && i < (int)sizeof g_shown - 1; i++)
        g_shown[i] = shown[i];
    g_shown[i] = 0;
}

/* ------------------------------------------------------------------ */
/* Small string work - there is no libc here                           */

static int up(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static int is_digit(int c) { return c >= '0' && c <= '9'; }
static int is_hex(int c)
{
    return is_digit(c) || (up(c) >= 'A' && up(c) <= 'F');
}
static int is_word(int c)
{
    return is_digit(c) || (up(c) >= 'A' && up(c) <= 'Z') || c == '-'
        || c == '_';
}

static int eq_ci(const char *a, int n, const char *b)
{
    int i;

    for (i = 0; i < n; i++)
        if (!b[i] || up(a[i]) != up(b[i])) return 0;
    return b[n] == 0;
}

static int ends_ci(const char *a, int n, const char *b)
{
    int k = 0;

    while (b[k]) k++;
    return n >= k && eq_ci(a + n - k, k, b);
}

static int starts(const char *s, int n, const char *p)
{
    int i;

    for (i = 0; p[i]; i++)
        if (i >= n || s[i] != p[i]) return 0;
    return 1;
}

static int find(const char *s, int n, const char *p)
{
    int i;

    for (i = 0; i < n; i++)
        if (starts(s + i, n - i, p)) return i;
    return -1;
}

/* ------------------------------------------------------------------ */
/* Scrubbing                                                           */

struct out { char *p; int n, max; };

static void put(struct out *o, const char *s, int n)
{
    int i;

    for (i = 0; i < n && o->n < o->max - 1; i++) o->p[o->n++] = s[i];
}

static void puts_(struct out *o, const char *s)
{
    int n = 0;

    while (s[n]) n++;
    put(o, s, n);
}

#define HIDDEN "(hidden)"

/* A file name this report keeps, by its extension: a program, a driver,
   the system's own settings. A document's name goes; its extension says
   what kind of file was open, which is worth keeping. */
static int keep_ext(const char *e, int n)
{
    static const char *const keep[] = {
        "EXE", "DLL", "DRV", "CPL", "COM", "BAT", "PIF", "INI", "HLP",
        "FON", "FOT", "TTF", "GRP", "CFG", "SYS", "ELF", "MOD", "386", 0
    };
    int i;

    for (i = 0; keep[i]; i++)
        if (eq_ci(e, n, keep[i])) return 1;
    return 0;
}

static int keep_dir(const char *s, int n)
{
    return eq_ci(s, n, "MULLION") || eq_ci(s, n, "WIN311")
        || eq_ci(s, n, "SLOTS") || eq_ci(s, n, "BOOT") || eq_ci(s, n, "GRUB")
        || eq_ci(s, n, "EFI") || eq_ci(s, n, "A") || eq_ci(s, n, "B")
        || eq_ci(s, n, "SYSTEM");
}

/* One name, kept or hidden: a program's name stays, anything else keeps
   only its extension. */
static void name_out(struct out *o, const char *s, int n)
{
    int dot = -1, i;

    for (i = 0; i < n; i++) if (s[i] == '.') dot = i;
    if (dot > 0 && keep_ext(s + dot + 1, n - dot - 1)) { put(o, s, n); return; }
    puts_(o, HIDDEN);
    if (dot >= 0) put(o, s + dot, n - dot);
}

/* Six hex pairs joined by ':' or '-', and nothing hex-like either side. */
static int mac_at(const char *s, int n, int i)
{
    int g;

    if (i > 0 && (is_hex(s[i - 1]) || s[i - 1] == ':' || s[i - 1] == '-'))
        return 0;
    for (g = 0; g < 6; g++) {
        int at = i + g * 3;
        if (at + 1 >= n || !is_hex(s[at]) || !is_hex(s[at + 1])) return 0;
        if (g < 5 && (at + 2 >= n || (s[at + 2] != ':' && s[at + 2] != '-')))
            return 0;
    }
    i += 17;
    return !(i < n && (is_hex(s[i]) || s[i] == ':'));
}

/* A dotted quad, each part at most 255, not inside a longer dotted run
   (2026.12.2.1 is a version and its first part is no octet). Answers its
   length, and the first octet in *first. */
static int ip_at(const char *s, int n, int i, int *first, int *allzero)
{
    int part, at = i;

    if (i > 0 && (is_digit(s[i - 1]) || s[i - 1] == '.')) return 0;
    *allzero = 1;
    for (part = 0; part < 4; part++) {
        int v = 0, d = 0;
        while (at < n && is_digit(s[at]) && d < 4) {
            v = v * 10 + (s[at] - '0'); at++; d++;
        }
        if (d == 0 || d > 3 || v > 255) return 0;
        if (part == 0) *first = v;
        if (v) *allzero = 0;
        if (part < 3) {
            if (at >= n || s[at] != '.') return 0;
            at++;
        }
    }
    if (at < n && (is_digit(s[at])
                   || (s[at] == '.' && at + 1 < n && is_digit(s[at + 1]))))
        return 0;
    return at - i;
}

static void ip_out(struct out *o, const char *s, int len, int first, int zero)
{
    if (first == 127 || zero) put(o, s, len);
    else puts_(o, "n.n.n.n");
}

/* The host of a URL: the project's own and the test sites stay. */
static int keep_host(const char *s, int n)
{
    return ends_ci(s, n, "github.com") || ends_ci(s, n, "githubusercontent.com")
        || ends_ci(s, n, "example.com") || eq_ci(s, n, "localhost");
}

static int path_end(int c)
{
    return c == 0 || c == ' ' || c == '"' || c == '\'' || c == ',' || c == ')'
        || c == '\r' || c == '\n' || c == ';';
}

/*
 * The lines whose quotes hold the system's own names rather than the
 * person's: a window class, a thread, a module. Everything else in them
 * is still scrubbed - a path in quotes is still a path. A window's
 * CAPTION is not on this list, because "Notepad - LETTER.TXT" is one.
 */
static int quotes_kept(const char *s, int n)
{
    static const char *const pre[] = {
        "usr: class ", "sch: thread ", "ne: module ", "ne: running ",
        "dll: ", "help: ", 0
    };
    int i;

    for (i = 0; pre[i]; i++) if (starts(s, n, pre[i])) return 1;
    return 0;
}

void errrep_scrub(const char *in, char *out, int max)
{
    struct out o = { out, 0, max };
    int n = 0, i = 0, keepq;

    if (max <= 0) return;
    while (in[n] && in[n] != '\r' && in[n] != '\n') n++;
    keepq = quotes_kept(in, n);

    while (i < n && o.n < max - 1) {
        char c = in[i];
        int first, zero, len;

        /* Anything quoted: a network's name, a window's caption, a
           printer, a file. A program's own name is the one thing kept. */
        if (c == '"' && !keepq) {
            int j = i + 1, k, dot = -1, plain = 1;
            while (j < n && in[j] != '"') j++;
            for (k = i + 1; k < j; k++) {
                if (in[k] == '.') dot = k;
                if (!is_word(in[k]) && in[k] != '.') plain = 0;
            }
            puts_(&o, "\"");
            if (j > i + 1) {
                if (plain && dot > i + 1 && keep_ext(in + dot + 1, j - dot - 1))
                    put(&o, in + i + 1, j - i - 1);
                else
                    puts_(&o, HIDDEN);
            }
            if (j < n) puts_(&o, "\"");
            i = j + 1;
            continue;
        }

        /* A URL's host. */
        if (c == ':' && i + 2 < n && in[i + 1] == '/' && in[i + 2] == '/') {
            int h = i + 3, e = h;
            put(&o, "://", 3);
            while (e < n && in[e] != '/' && in[e] != ':' && !path_end(in[e]))
                e++;
            if (keep_host(in + h, e - h)) put(&o, in + h, e - h);
            else if ((len = ip_at(in, n, h, &first, &zero)) == e - h)
                ip_out(&o, in + h, len, first, zero);
            else if (e > h) puts_(&o, HIDDEN);
            i = e;
            continue;
        }

        /* A path with a drive letter: the folders this system owns stay,
           every other folder's name goes, and the file keeps its name
           only if it is a program - or if it sits in the Windows
           directory itself, where every file is the system's. */
        if (up(c) >= 'A' && up(c) <= 'Z' && i + 2 < n && in[i + 1] == ':'
            && in[i + 2] == '\\' && (i == 0 || !is_word(in[i - 1]))) {
            int at = i + 3, sys = 0;
            put(&o, in + i, 3);
            for (;;) {
                int st = at;
                while (at < n && in[at] != '\\' && !path_end(in[at])) at++;
                if (at < n && in[at] == '\\') {
                    sys = eq_ci(in + st, at - st, "MULLION")
                       || eq_ci(in + st, at - st, "WIN311")
                       || eq_ci(in + st, at - st, "SYSTEM");
                    if (keep_dir(in + st, at - st)) put(&o, in + st, at - st);
                    else puts_(&o, HIDDEN);
                    puts_(&o, "\\");
                    at++;
                    continue;
                }
                if (at > st) {
                    if (sys) put(&o, in + st, at - st);
                    else name_out(&o, in + st, at - st);
                }
                break;
            }
            i = at;
            continue;
        }

        /* The rest start a word. */
        if (i == 0 || !(is_word(in[i - 1]) || in[i - 1] == '.')) {
            if (mac_at(in, n, i)) {
                puts_(&o, "xx:xx:xx:xx:xx:xx");
                i += 17;
                continue;
            }
            if ((len = ip_at(in, n, i, &first, &zero)) > 0) {
                ip_out(&o, in + i, len, first, zero);
                i += len;
                continue;
            }
            if (is_word(c)) {
                int e = i;
                while (e < n && (is_word(in[e]) || in[e] == '.')) e++;
                if (ends_ci(in + i, e - i, ".local")) {
                    puts_(&o, HIDDEN ".local");
                    i = e;
                    continue;
                }
            }
        }
        put(&o, &c, 1);
        i++;
    }
    out[o.n] = 0;
}

/* ------------------------------------------------------------------ */
/* Reading the last boot's log                                         */

static void path_of(char *out, const char *name)
{
    int n = 0, i;

    out[n++] = g_letter; out[n++] = ':'; out[n++] = '\\';
    for (i = 0; name[i] && n < 62; i++) out[n++] = name[i];
    out[n] = 0;
}

/* The whole file, or its start and its end if it is larger than that:
   the start is who and what, the end is how it stopped. */
static int read_log(void)
{
    struct vfs_file *f;
    char path[64];
    int64_t size;
    uint32_t got = 0;
    int r;

    path_of(path, g_prev83);
    if (vfs_open(path, &f) != 0) return -1;
    size = vfs_seek64(f, 0, VFS_SEEK_END);
    if (size <= 0) { vfs_close(f); return -1; }
    g_log = (char *)kalloc(LOG_MAX + 64);
    if (!g_log) { vfs_close(f); return -1; }
    vfs_seek64(f, 0, VFS_SEEK_SET);
    if (size <= LOG_MAX) {
        while (got < (uint32_t)size
               && (r = vfs_read(f, g_log + got, (uint32_t)size - got)) > 0)
            got += (uint32_t)r;
    } else {
        static const char gap[] = "\r\n[... the middle of the log ...]\r\n";
        uint32_t tail = LOG_MAX - LOG_HEAD;
        int k;
        while (got < LOG_HEAD && (r = vfs_read(f, g_log + got, LOG_HEAD - got)) > 0)
            got += (uint32_t)r;
        for (k = 0; gap[k]; k++) g_log[got++] = gap[k];
        vfs_seek64(f, size - tail, VFS_SEEK_SET);
        while ((r = vfs_read(f, g_log + got, LOG_MAX + 40 - got)) > 0
               && got < LOG_MAX + 40)
            got += (uint32_t)r;
    }
    vfs_close(f);
    g_loglen = got;
    return 0;
}

/* Where MARK begins a line in `s`, and the reason after it; -1 if the
   log has none. */
static int mark_in(const char *s, int n, char *why, int max)
{
    int i = 0, k;

    for (;;) {
        int at = find(s + i, n - i, MARK);
        if (at < 0) return -1;
        at += i;
        if (at == 0 || s[at - 1] == '\n') {
            int j = at + (int)sizeof MARK - 1;
            for (k = 0; j < n && s[j] != '\r' && s[j] != '\n' && k < max - 1; j++)
                why[k++] = s[j];
            why[k] = 0;
            return at;
        }
        i = at + 1;
    }
}

/* ------------------------------------------------------------------ */
/* The report                                                          */

static void rp(const char *s)
{
    while (*s && g_replen < REP_MAX - 4) g_rep[g_replen++] = *s++;
}

static void rp_line(const char *s)
{
    rp(s);
    rp("\r\n");
}

static void rp_scrubbed(const char *s)
{
    char line[LINE];

    errrep_scrub(s, line, (int)sizeof line);
    rp_line(line);
}

/* Each line of the log in turn, from *at on: the line and its length,
   CR and LF left off. 0 at the end. */
static int next_line(int *at, const char **s, int *n)
{
    int i = *at;

    if (i >= (int)g_loglen) return 0;
    *s = g_log + i;
    while (i < (int)g_loglen && g_log[i] != '\n') i++;
    *n = i - *at;
    if (*n && (*s)[*n - 1] == '\r') (*n)--;
    *at = i + 1;
    return 1;
}

static void rp_from_log(const char *s, int n)
{
    char line[LINE];
    int k;

    if (n > LINE - 1) n = LINE - 1;
    for (k = 0; k < n; k++) line[k] = s[k];
    line[k] = 0;
    rp_scrubbed(line);
}

static int is_hw(const char *s, int n)
{
    static const char *const pre[] = {
        "pci:   ", "cpu:", "fb:", "ahci:", "nvme:", "ata:", "hda:", "ac97:",
        "e1000:", "iwn0", "iwm0", "acpi:", "virtio-gpu:", 0
    };
    int i;

    for (i = 0; pre[i]; i++) if (starts(s, n, pre[i])) return 1;
    return starts(s, n, "usb: ") && find(s, n, " device ") >= 0;
}

static void build(void)
{
    static const char *const first[] = {
        "Mullion 0", "date:", "ab: booted", "cmdline:", "boot:", 0
    };
    int done[8] = { 0 };
    const char *s;
    int n, at, i, lines = 0, hw = 0;
    struct rtc_time t;
    char line[LINE];

    if (!g_rep) g_rep = (char *)kalloc(REP_MAX);
    if (!g_rep) return;
    g_replen = 0;

    rp_line("Mullion error report");
    rp_line("--------------------");
    rp_line(g_app ? "This report was made from the log of a program that stopped."
                  : "This report was made from the log of a boot that stopped.");
    rp_line("Names, addresses and file names that could identify you or");
    rp_line("your network have been replaced with (hidden). Read it all");
    rp_line("before you share it.");
    rp_line("");
    rp("The log:       "); rp_line(g_shown);
    rp("How it ended:  "); rp_scrubbed(g_why);
    rtc_now(&t);
    rp("Made by:       "); rp(mullion_identity());
    if (t.valid) {
        line[0] = 0;
        i = 0;
        line[i++] = ','; line[i++] = ' ';
        line[i++] = (char)('0' + t.year / 1000 % 10);
        line[i++] = (char)('0' + t.year / 100 % 10);
        line[i++] = (char)('0' + t.year / 10 % 10);
        line[i++] = (char)('0' + t.year % 10);
        line[i++] = '-';
        line[i++] = (char)('0' + t.month / 10); line[i++] = (char)('0' + t.month % 10);
        line[i++] = '-';
        line[i++] = (char)('0' + t.day / 10); line[i++] = (char)('0' + t.day % 10);
        line[i] = 0;
        rp(line);
    }
    rp_line("");

    rp_line("");
    rp_line("--- The boot that stopped");
    for (at = 0; next_line(&at, &s, &n); )
        for (i = 0; first[i]; i++)
            if (!done[i] && starts(s, n, first[i])) {
                done[i] = 1;
                rp_from_log(s, n);
            }

    rp_line("");
    rp_line("--- The hardware");
    for (at = 0; hw < HW_MAX && next_line(&at, &s, &n); )
        if (is_hw(s, n)) { rp_from_log(s, n); hw++; }

    rp_line("");
    rp_line("--- The last lines of the log");
    for (at = 0; next_line(&at, &s, &n); ) lines++;
    for (at = 0, i = 0; next_line(&at, &s, &n); i++)
        if (i >= lines - TAIL) rp_from_log(s, n);
    if (g_replen >= REP_MAX - 4) rp_line("[... the report is cut off here ...]");
    g_rep[g_replen] = 0;
}

/* REPORTnnnn ... .TXT beside BOOTnnnn ... .LOG, so that the two are
   found together. */
static int save(void)
{
    struct vfs_file *f;
    char name[64];
    int n = 0, i = 0, k;

    if (g_shown[0] == 'B' && g_shown[1] == 'O' && g_shown[2] == 'O'
        && g_shown[3] == 'T') {
        const char *r = "REPORT";
        while (*r) name[n++] = *r++;
        i = 4;
    }
    while (g_shown[i] && n < 50) name[n++] = g_shown[i++];
    if (n >= 4 && eq_ci(name + n - 4, 4, ".LOG")) n -= 4;
    for (k = 0; g_suffix[k] && n < 58; k++) name[n++] = g_suffix[k];
    for (k = 0; ".TXT"[k]; k++) name[n++] = ".TXT"[k];
    name[n] = 0;
    path_of(g_saved, name);

    if (vfs_create(g_saved, &f) != 0) {
        kprintf("report: %s would not be created\n", g_saved);
        return -1;
    }
    k = vfs_write(f, g_rep, g_replen);
    vfs_close(f);
    if (k != (int)g_replen) return -1;
    kprintf("report: saved as %s, %u bytes\n", g_saved, g_replen);
    return 0;
}

/* ------------------------------------------------------------------ */
/* The dialog                                                          */

static int g_list_w;

/* A line broken to the list's width at a space where it can be, each
   continuation indented, because a list box does not wrap. */
static void add_wrapped(HWND lb, const char *s, int n)
{
    char piece[LINE + 8];
    int firstp = 1, i;

    if (n == 0) { listbox_add(lb, ""); return; }
    while (n > 0) {
        int ind = firstp ? 0 : 4, w = font_char_width(' ') * ind;
        int fit = 0, brk = -1, take, k = 0;

        while (fit < n) {
            w += font_char_width(s[fit]);
            if (w > g_list_w) break;
            if (s[fit] == ' ') brk = fit;
            fit++;
        }
        take = fit >= n ? n : brk > 0 ? brk : fit > 0 ? fit : 1;
        for (i = 0; i < ind; i++) piece[k++] = ' ';
        for (i = 0; i < take && k < LINE + 6; i++) piece[k++] = s[i];
        piece[k] = 0;
        listbox_add(lb, piece);
        s += take; n -= take;
        while (n > 0 && *s == ' ') { s++; n--; }
        firstp = 0;
    }
}

static BOOL rep_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)lp;

    switch (msg) {
    case WM_INITDIALOG: {
        HWND lb = GetDlgItem(dlg, IDC_LIST);
        int at = 0;

        while (at < (int)g_replen) {
            int e = at, n;
            while (e < (int)g_replen && g_rep[e] != '\n') e++;
            n = e - at;
            if (n && g_rep[at + n - 1] == '\r') n--;
            add_wrapped(lb, g_rep + at, n);
            at = e + 1;
        }
        return TRUE;
    }
    case WM_COMMAND:
        if ((int)wp == IDOK || (int)wp == IDCANCEL) {
            EndDialog(dlg, (int)wp);
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

#define MARGIN  10
#define BTN_W   70
#define BTN_H   24

static void show(HWND owner)
{
    int cw = wm_metric(SM_CXSCREEN) - 60;
    int ch = wm_metric(SM_CYSCREEN) - 90;
    int lh, y, answer;
    HWND dlg;

    if (cw > 700) cw = 700;
    if (ch > 520) ch = 520;
    lh = ch - MARGIN * 3 - BTN_H - FONT_HEIGHT * 2 - 6;
    g_list_w = cw - MARGIN * 2 - 16 - 8;

    dlg = dlg_open("Error Report", cw, ch, owner, rep_proc);
    if (!dlg) return;
    y = MARGIN;
    CreateWindow("STATIC",
                 "This is everything the report holds. Save puts it beside "
                 "the log, for you to attach to an issue yourself; nothing "
                 "is sent anywhere.",
                 SS_LEFT | WS_CHILD | WS_VISIBLE, MARGIN, y,
                 cw - MARGIN * 2, FONT_HEIGHT * 2 + 2, dlg, (HMENU)IDC_TEXT,
                 0, NULL);
    y += FONT_HEIGHT * 2 + 6;
    CreateWindow("LISTBOX", "",
                 LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_BORDER | WS_TABSTOP
                 | WS_CHILD | WS_VISIBLE,
                 MARGIN, y, cw - MARGIN * 2, lh, dlg, (HMENU)IDC_LIST, 0, NULL);
    y += lh + MARGIN;
    CreateWindow("BUTTON", "&Save", BS_DEFPUSHBUTTON | WS_TABSTOP | WS_GROUP
                 | WS_CHILD | WS_VISIBLE,
                 cw - MARGIN - BTN_W * 2 - 8, y, BTN_W, BTN_H, dlg,
                 (HMENU)IDOK, 0, NULL);
    CreateWindow("BUTTON", "Cancel", BS_PUSHBUTTON | WS_TABSTOP
                 | WS_CHILD | WS_VISIBLE,
                 cw - MARGIN - BTN_W, y, BTN_W, BTN_H, dlg,
                 (HMENU)IDCANCEL, 0, NULL);

    answer = dlg_run(dlg, 0);
    if (answer != IDOK) {
        kprintf("report: shown, and not saved\n");
        return;
    }
    if (save() == 0) {
        static char msg[320];
        struct vfs_mount *m = vfs_by_letter(g_letter);
        int n = 0;
        const char *a = "The report is saved as ", *b =
            ". To send it to the project, open an issue at "
            "github.com/MullionOS/mullion/issues and attach the file.";
        while (*a) msg[n++] = *a++;
        for (a = g_saved; *a && n < 120; ) msg[n++] = *a++;
        /* the letter is this machine's; the label is what another
           machine shows when the stick is plugged into it */
        if (m && m->label[0]) {
            for (a = ", on the volume labelled "; *a; ) msg[n++] = *a++;
            for (a = m->label; *a && n < 180; ) msg[n++] = *a++;
        }
        while (*b && n < (int)sizeof msg - 1) msg[n++] = *b++;
        msg[n] = 0;
        MessageBox(owner, msg, "Error Report", MB_OK);
    } else {
        MessageBox(owner, "The report could not be saved: the disk the log "
                   "is on would not take it.", "Error Report", MB_OK);
    }
}

/* ------------------------------------------------------------------ */
/* At boot                                                             */

void errrep_boot(void)
{
    g_live = 1;

    /* tools/reptest.sh's: a program's fault, recorded as win16_fault
       records one, so the report it leads to can be checked. */
    if (fwcfg_flag("opt/mullion/appfaulttest")) {
        kprintf("report: a test - a program's fault at "
                "file C:\\LETTERS\\PRIVATE.WRI, address 192.168.1.77\n");
        errrep_app_fault("TESTAPP", 13, 0x0017, 0x1234);
    }
    /*
     * `opt/mullion/crashtest` is tools/reptest.sh's first boot: lines a
     * report must not repeat, then a kernel fault on purpose. Only ever
     * set by a harness; a machine nobody configured never sees it.
     */
    if (fwcfg_flag("opt/mullion/crashtest")) {
        kprintf("report: a test - joining \"HomeNetwork\" at "
                "12:34:56:78:9a:bc, address 192.168.1.23, printer "
                "BRN3C2AF4.local at ipp://192.168.1.40:631/ipp/print, "
                "file C:\\TAXES\\BANK.TXT\n");
        __asm__ volatile ("ud2");
    }

    if (!g_prev83[0] || read_log() != 0) return;
    if (mark_in(g_log, (int)g_loglen, g_why, (int)sizeof g_why) < 0) {
        kfree(g_log);
        g_log = 0;
        return;
    }
    kprintf("report: the last boot (%s) stopped - %s\n", g_shown, g_why);
    g_offer = 1;

    if (fwcfg_flag("opt/mullion/autoreport")) {
        g_offer = 0;
        build();
        save();
    }
}

/* ------------------------------------------------------------------ */
/* A program that stopped                                              */

static const char *exception_name(int n)
{
    switch (n) {
    case 0:  return "a division by zero";
    case 6:  return "an instruction the processor does not have";
    case 12: return "a stack fault";
    case 13: return "a general protection fault";
    case 14: return "a page fault";
    default: return "a fault";
    }
}

/*
 * From the fault itself, so it only records: a box cannot be drawn from
 * inside a fault, and the program is still being taken down. One at a
 * time - a second program's fault while the first is still to be asked
 * about is logged and nothing more. Faults before the message loop runs
 * are the boot's own checks, and are only logged.
 */
void errrep_app_fault(const char *program, int exception, int cs, int ip)
{
    static const char hex[] = "0123456789ABCDEF";
    const char *e = exception_name(exception);
    int n = 0, k;

    if (!g_live || g_app_offer) return;
    for (k = 0; program && program[k] && k < (int)sizeof g_app_name - 1; k++)
        g_app_name[k] = program[k];
    g_app_name[k] = 0;
    if (!g_app_name[0]) return;
    while (*e && n < 80) g_app_why[n++] = *e++;
    for (e = " at "; *e; ) g_app_why[n++] = *e++;
    for (k = 12; k >= 0; k -= 4) g_app_why[n++] = hex[(cs >> k) & 15];
    g_app_why[n++] = ':';
    for (k = 12; k >= 0; k -= 4) g_app_why[n++] = hex[(ip >> k) & 15];
    g_app_why[n] = 0;
    g_app_offer = 1;
}

/* The report out of this boot's log, which is in memory: the ring holds
   the whole of a boot, and the file on the stick may be a second behind. */
static int log_from_ring(void)
{
    uint64_t from = 0;

    if (!g_log) g_log = (char *)kalloc(LOG_MAX + 64);
    if (!g_log) return -1;
    g_loglen = bootlog_copy(&from, g_log, LOG_MAX);
    return 0;
}

static int app_poll(HWND owner)
{
    static char msg[320];
    const char *path = bootlog_path(), *a, *b;
    int n = 0, k, automatic;

    if (!g_app_offer) return 0;
    g_app_offer = 0;

    a = " has stopped because of an error (";
    b = "). Do you want to make an error report? You will see all of it "
        "before it is saved, and nothing is sent.";
    for (k = 0; g_app_name[k]; k++) msg[n++] = g_app_name[k];
    while (*a) msg[n++] = *a++;
    for (k = 0; g_app_why[k] && n < 200; k++) msg[n++] = g_app_why[k];
    while (*b && n < (int)sizeof msg - 1) msg[n++] = *b++;
    msg[n] = 0;

    if (!path[0]) {
        /* nowhere to save one: said, and nothing offered */
        kprintf("report: %s stopped, and there is no log volume to keep a "
                "report on\n", g_app_name);
        return 0;
    }
    automatic = fwcfg_flag("opt/mullion/autoreport");
    if (!automatic
        && MessageBox(owner, msg, "Error Report", MB_YESNO) != IDYES) {
        kprintf("report: offered for %s, and declined\n", g_app_name);
        return 1;
    }

    /* this boot's log names the report, with the program after it */
    g_letter = path[0];
    for (k = 0; path[3 + k] && k < (int)sizeof g_shown - 1; k++)
        g_shown[k] = path[3 + k];
    g_shown[k] = 0;
    g_suffix[0] = ' ';
    for (k = 0; g_app_name[k] && k < (int)sizeof g_suffix - 2; k++)
        g_suffix[1 + k] = g_app_name[k];
    g_suffix[1 + k] = 0;
    n = 0;
    for (k = 0; g_app_name[k]; k++) g_why[n++] = g_app_name[k];
    for (a = " stopped: "; *a; ) g_why[n++] = *a++;
    for (k = 0; g_app_why[k] && n < (int)sizeof g_why - 1; k++)
        g_why[n++] = g_app_why[k];
    g_why[n] = 0;
    g_app = 1;
    if (log_from_ring() != 0) return 1;
    build();
    if (automatic) save();
    else show(owner);
    return 1;
}

int errrep_poll(HWND owner)
{
    static char msg[256];
    int n = 0;
    const char *a = "Mullion stopped unexpectedly the last time it ran (",
               *b = "). Do you want to make an error report? You will see "
                    "all of it before it is saved, and nothing is sent.";
    char why[120];

    if (!g_offer) return app_poll(owner);
    g_offer = 0;
    g_app = 0;
    g_suffix[0] = 0;

    errrep_scrub(g_why, why, (int)sizeof why);
    while (*a) msg[n++] = *a++;
    for (a = why; *a && n < 160; ) msg[n++] = *a++;
    while (*b && n < (int)sizeof msg - 1) msg[n++] = *b++;
    msg[n] = 0;

    if (MessageBox(owner, msg, "Error Report", MB_YESNO) != IDYES) {
        kprintf("report: offered, and declined\n");
        return 1;
    }
    build();
    show(owner);
    return 1;
}

/* ------------------------------------------------------------------ */
/* The self-check                                                      */

static int same(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

void errrep_selftest(void)
{
    static const struct { const char *in, *want; } cases[] = {
        { "seen \"Koti\" 12:34:56:ab:cd:ef channel 6",
          "seen \"(hidden)\" xx:xx:xx:xx:xx:xx channel 6" },
        { "wifi: address 192.168.1.23, router 192.168.1.1",
          "wifi: address n.n.n.n, router n.n.n.n" },
        { "update: 2026.12.2.1 is the latest, Mullion 0.19",
          "update: 2026.12.2.1 is the latest, Mullion 0.19" },
        { "net: 127.0.0.1 and 0.0.0.0",
          "net: 127.0.0.1 and 0.0.0.0" },
        { "mdns: BRN3C2AF4.local is here",
          "mdns: (hidden).local is here" },
        { "open C:\\MULLION\\WIN.INI and C:\\TAXES\\BANK.TXT",
          "open C:\\MULLION\\WIN.INI and C:\\(hidden)\\(hidden).TXT" },
        { "ne: running C:\\WORD\\WINWORD.EXE",
          "ne: running C:\\(hidden)\\WINWORD.EXE" },
        { "ipp: ipp://printer.lan/ipp/print and https://github.com/x",
          "ipp: ipp://(hidden)/ipp/print and https://github.com/x" },
        { "pci:   00:1f.3 8086:1c20 rip 0xffffffff80100000 0000:0000",
          "pci:   00:1f.3 8086:1c20 rip 0xffffffff80100000 0000:0000" },
        { "ne: module \"wclock.exe\" loaded",
          "ne: module \"wclock.exe\" loaded" },
        { "ipp: to ipp://192.168.1.5:631/ipp",
          "ipp: to ipp://n.n.n.n:631/ipp" },
        { "usr: class \"Edit\" registered, reg: no C:\\MULLION\\REGISTRY.TXT",
          "usr: class \"Edit\" registered, reg: no C:\\MULLION\\REGISTRY.TXT" },
        { "usr: window 1 \"Notepad - BANK.TXT\" class \"Notepad\"",
          "usr: window 1 \"(hidden)\" class \"(hidden)\"" },
        { "ne: running \"C:\\TAXES\\SECRET.EXE\" at 192.168.0.9",
          "ne: running \"C:\\(hidden)\\SECRET.EXE\" at n.n.n.n" },
    };
    static const char log_with[] =
        "date: 2026-12-08\r\nsomething\r\n" MARK "kernel fault: page fault\r\n"
        "*** halted\r\n";
    static const char log_without[] =
        "date: 2026-12-08\r\nsays " MARK "in the middle\r\n";
    char out[LINE], why[64], small[16];
    unsigned score = 0, total = 0, i;

    for (i = 0; i < sizeof cases / sizeof cases[0]; i++, total++) {
        errrep_scrub(cases[i].in, out, (int)sizeof out);
        if (same(out, cases[i].want)) score |= 1u << i;
        else kprintf("report: scrubbed \"%s\" as \"%s\"\n", cases[i].in, out);
    }
    if (mark_in(log_with, (int)sizeof log_with - 1, why, (int)sizeof why) > 0
        && same(why, "kernel fault: page fault"))
        score |= 1u << total;
    total++;
    if (mark_in(log_without, (int)sizeof log_without - 1, why,
                (int)sizeof why) < 0)
        score |= 1u << total;
    total++;
    errrep_scrub("a line much longer than sixteen bytes", small, (int)sizeof small);
    for (i = 0; i < sizeof small && small[i]; i++) { }
    if (i < sizeof small) score |= 1u << total;
    total++;

    kprintf("report: selftest %s, %u of %u\n",
            score == (1u << total) - 1 ? "OK" : "WRONG", score, (1u << total) - 1);
}
