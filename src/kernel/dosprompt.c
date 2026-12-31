/*
 * dosprompt.c - the MS-DOS Prompt, written here. Milestone 18.1.
 *
 * **A SHELL PROBLEM RATHER THAN A CPU PROBLEM**, which is what "DOS
 * programs" in CLAUDE.md separated out: the item in Main has had no
 * module behind it since 9.5, and a prompt somebody can type DIR into
 * needs no interpreter, no DPMI and no real mode - only a console window
 * over the VFS and a command interpreter. Running a real-mode program is
 * 18.4, and this says so when asked to.
 *
 * **NATIVE, FOR HELP'S REASON**: WinExec does not return until its
 * program exits, so a console written as a Win16 program would freeze
 * Program Manager behind it. A native window is pumped by whatever loop
 * is running.
 *
 * WHAT IS CHOSEN, AND RECORDED AS SUCH IN CLAUDE.md: the window - 80 by
 * 25 cells of eight by sixteen, light grey on black, the cell the
 * Ctrl+Alt+Del screen already draws the system font into - because no
 * capture of 3.1's windowed DOS box is on hand; the banner and VER, which
 * are this project's words rather than Microsoft's; DIR's layout, which
 * follows DOS 6 from the documentation and leaves out the serial number
 * and the free space, neither of which the VFS can answer. The error
 * messages are COMMAND.COM's ordinary ones.
 *
 * **WRITING IS ON**, decided November 2026 by the person whose project
 * this is, together with File Manager's Delete: MD, RD, DEL, COPY and REN
 * write, and every one goes through `vfs_writable`. Since December 2026
 * that refuses only what cannot be written at all - NTFS, a CD, an image
 * - and the Windows directory on a disk that is not ours, and says which
 * after "Access denied". DOS_WRITES is the one line that reverses it.
 *
 * **AND BATCH FILES HAVE THEIR LANGUAGE**, as of 18.16: %0 to %9 and
 * SHIFT, %NAME%, IF ERRORLEVEL, EXIST and ==, GOTO, CALL, FOR, PAUSE,
 * ECHO. and a batch run from a batch without CALL taking its place - DOS
 * 6's, from the documentation, because a game's launcher is a batch file
 * that runs its setup and then tests the code it ended with.
 */
#include "user.h"
#include "window.h"
#include "gdi.h"
#include "font.h"
#include "icon.h"
#include "dpmi.h"
#include "dosrm.h"
#include "caret.h"
#include "vk.h"
#include "vfs.h"
#include "rtc.h"
#include "kalloc.h"
#include "serial.h"
#include "dosprompt.h"
#include "imgdev.h"
#include "smbfs.h"
#include "netuse.h"
#include "netbrowse.h"

#define COLS      80
#define ROWS      25
#define CW        8
#define CH        16
#define FG        0x00C0C0C0ul
#define LINE_MAX  127
#define PATH_MAX_ 128
#define MAX_CON   4
#define ENV_MAX   16
#define ENV_LEN   128

#ifndef DOS_WRITES
#define DOS_WRITES 1
#endif

enum { ASK_NONE, ASK_DATE, ASK_TIME, ASK_DELALL };

/*
 * One batch file being run: its text, where the next line starts, and
 * its arguments as %0 to %9 see them after SHIFT. Four deep, which is
 * CALL's nesting; a batch that runs another without CALL hands over to
 * it in the same frame, as COMMAND.COM did.
 */
#define BAT_MAX   4
#define BAT_TEXT  8192
#define BAT_ARGS  16
#define ARG_LEN   64

struct batch {
    char text[BAT_TEXT];
    int  n, pos;
    char arg[BAT_ARGS][ARG_LEN];
    int  argc, shift;
};

struct con {
    HWND hwnd;
    char cell[ROWS][COLS];
    int  cx, cy;
    char line[LINE_MAX + 1];
    int  len;
    char last[LINE_MAX + 1];
    char drive;                     /* 'C' */
    char cwd[26][PATH_MAX_];        /* per drive, no leading '\' */
    char env[ENV_MAX][ENV_LEN];
    int  echo;
    int  ask;
    char askarg[PATH_MAX_];
    int  noblank;                   /* CLS: the prompt goes at the top */
    int  depth;                     /* batch nesting */
    struct batch bat[BAT_MAX];
    int  calling;                   /* CALL: run a batch nested */
    char chain[PATH_MAX_];          /* a batch run from a batch, no CALL */
    char chain_args[LINE_MAX + 1];
    int  errorlevel;                /* the last program's exit code */
    int  pausing;                   /* PAUSE waits for a key */

    /* A program the window was opened to run (dosprompt_run), run when
       DP_RUN arrives, and whether the window closes when it ends. */
    char run_path[PATH_MAX_];
    char run_args[LINE_MAX + 1];
    int  close_after;
};

#define DP_RUN 0x0600      /* WM_USER + 0x200: the window is ours alone */

static struct con g_con[MAX_CON];

/* ---- small things -------------------------------------------------- */

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }

static void scopy(char *d, const char *s, int max)
{
    int i;
    for (i = 0; i < max - 1 && s[i]; i++) d[i] = s[i];
    d[i] = 0;
}

static void scat(char *d, const char *s, int max)
{
    int n = slen(d);
    scopy(d + n, s, max - n);
}

static int up(int c) { return (c >= 'a' && c <= 'z') ? c - 32 : c; }

static int sieq(const char *a, const char *b)
{
    while (*a && up((unsigned char)*a) == up((unsigned char)*b)) { a++; b++; }
    return up((unsigned char)*a) == up((unsigned char)*b);
}

static int inieq(const char *a, const char *b, int n)
{
    int i;
    for (i = 0; i < n; i++)
        if (up((unsigned char)a[i]) != up((unsigned char)b[i])) return 0;
    return 1;
}

static void supper(char *s) { for (; *s; s++) *s = (char)up((unsigned char)*s); }

static char *skipsp(char *s) { while (*s == ' ' || *s == '\t') s++; return s; }

static void rtrim(char *s)
{
    int n = slen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r'
                     || s[n - 1] == '\n'))
        s[--n] = 0;
}

/* A decimal, with commas every three digits as DOS 6 wrote sizes. */
static void fmt_num(char *out, uint64_t v, int commas)
{
    char t[24];
    int n = 0, i, k = 0;

    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    for (i = n - 1; i >= 0; i--) {
        out[k++] = t[i];
        if (commas && i > 0 && i % 3 == 0) out[k++] = ',';
    }
    out[k] = 0;
}

/* `s` right-aligned in `w` columns into `out`. */
static void rjust(char *out, const char *s, int w)
{
    int n = slen(s), i, k = 0;
    for (i = n; i < w; i++) out[k++] = ' ';
    for (i = 0; i < n; i++) out[k++] = s[i];
    out[k] = 0;
}

static void two(char *out, int v)
{
    out[0] = (char)('0' + (v / 10) % 10);
    out[1] = (char)('0' + v % 10);
    out[2] = 0;
}

/* ---- the screen ------------------------------------------------------ */

static struct con *con_of(HWND h)
{
    int i;
    for (i = 0; i < MAX_CON; i++)
        if (g_con[i].hwnd == h) return &g_con[i];
    return NULL;
}

static void scroll_up(struct con *c)
{
    int r, k;
    for (r = 1; r < ROWS; r++)
        for (k = 0; k < COLS; k++) c->cell[r - 1][k] = c->cell[r][k];
    for (k = 0; k < COLS; k++) c->cell[ROWS - 1][k] = ' ';
    c->cy = ROWS - 1;
}

static void newline(struct con *c)
{
    c->cx = 0;
    if (++c->cy >= ROWS) scroll_up(c);
}

static void putch(struct con *c, char ch)
{
    unsigned char u = (unsigned char)ch;

    if (ch == '\n') { newline(c); return; }
    if (ch == '\r') { c->cx = 0; return; }
    if (ch == '\b') { if (c->cx > 0) c->cx--; return; }
    if (ch == '\t') {
        do putch(c, ' '); while (c->cx % 8);
        return;
    }
    if (u < 0x20) return;
    c->cell[c->cy][c->cx] = ch;
    if (++c->cx >= COLS) newline(c);
}

static void puts_(struct con *c, const char *s)
{
    while (*s) putch(c, *s++);
}

static void refresh(struct con *c)
{
    InvalidateRect(c->hwnd, NULL, FALSE);
    if (GetFocus() == c->hwnd) SetCaretPos(c->cx * CW, c->cy * CH + CH - 3);
}

static void cls(struct con *c)
{
    int r, k;
    for (r = 0; r < ROWS; r++)
        for (k = 0; k < COLS; k++) c->cell[r][k] = ' ';
    c->cx = c->cy = 0;
}

/* ---- the environment and paths ----------------------------------------- */

static const char *env_get(struct con *c, const char *name)
{
    int i, n = slen(name);
    for (i = 0; i < ENV_MAX; i++)
        if (c->env[i][0] && inieq(c->env[i], name, n) && c->env[i][n] == '=')
            return c->env[i] + n + 1;
    return NULL;
}

static int env_set(struct con *c, const char *name, const char *val)
{
    int i, n = slen(name), free_ = -1;

    for (i = 0; i < ENV_MAX; i++) {
        if (!c->env[i][0]) { if (free_ < 0) free_ = i; continue; }
        if (inieq(c->env[i], name, n) && c->env[i][n] == '=') {
            c->env[i][0] = 0;
            if (free_ < 0) free_ = i;
        }
    }
    if (!val || !val[0]) return 1;
    if (free_ < 0) return 0;
    scopy(c->env[free_], name, ENV_LEN);
    supper(c->env[free_]);
    scat(c->env[free_], "=", ENV_LEN);
    scat(c->env[free_], val, ENV_LEN);
    return 1;
}

/* "C:\DIR" - the current directory of the current drive. */
static void cur_dir(struct con *c, char *out, int max)
{
    out[0] = c->drive;
    out[1] = ':';
    out[2] = '\\';
    out[3] = 0;
    scat(out, c->cwd[c->drive - 'A'], max);
}

/*
 * A name as typed, made into "X:\A\B" with "." and ".." applied and the
 * case folded - which is what an 8.3 path is on every volume here.
 */
static int resolve(struct con *c, const char *arg, char *out, int max)
{
    char raw[PATH_MAX_ * 2], comp[16][16];
    int ncomp = 0, i = 0;
    char drive = c->drive;

    if (arg[0] && arg[1] == ':') {
        drive = (char)up((unsigned char)arg[0]);
        if (drive < 'A' || drive > 'Z') return 0;
        arg += 2;
    }
    raw[0] = 0;
    if (arg[0] != '\\' && arg[0] != '/') {
        scopy(raw, c->cwd[drive - 'A'], (int)sizeof(raw));
        if (raw[0]) scat(raw, "\\", (int)sizeof(raw));
    }
    scat(raw, arg, (int)sizeof(raw));

    while (raw[i]) {
        char part[16];
        int n = 0;
        while (raw[i] == '\\' || raw[i] == '/') i++;
        while (raw[i] && raw[i] != '\\' && raw[i] != '/') {
            if (n < 15) part[n++] = (char)up((unsigned char)raw[i]);
            i++;
        }
        part[n] = 0;
        if (!n || (n == 1 && part[0] == '.')) continue;
        if (n == 2 && part[0] == '.' && part[1] == '.') {
            if (ncomp) ncomp--;
            continue;
        }
        if (ncomp == 16) return 0;
        scopy(comp[ncomp++], part, 16);
    }

    if (max < 4) return 0;
    out[0] = drive;
    out[1] = ':';
    out[2] = '\\';
    out[3] = 0;
    for (i = 0; i < ncomp; i++) {
        if (i) scat(out, "\\", max);
        scat(out, comp[i], max);
    }
    return 1;
}

static int is_dir(const char *path)
{
    struct vfs_dirent e;
    if (slen(path) == 3) return vfs_by_letter(path[0]) != NULL;
    return vfs_stat(path, &e) == 0 && (e.attr & VFS_ATTR_DIRECTORY);
}

static int is_file(const char *path)
{
    struct vfs_dirent e;
    return slen(path) > 3 && vfs_stat(path, &e) == 0
           && !(e.attr & VFS_ATTR_DIRECTORY);
}

/* Split "X:\A\B.TXT" into "X:\A" and "B.TXT". */
static void split(const char *full, char *dir, char *name)
{
    int n = slen(full), cut = n;
    while (cut > 0 && full[cut - 1] != '\\') cut--;
    scopy(dir, full, cut + 1 > 4 ? cut : 4);
    if (cut <= 3) { dir[0] = full[0]; dir[1] = ':'; dir[2] = '\\'; dir[3] = 0; }
    else dir[cut - 1] = 0;
    scopy(name, full + cut, 16);
}

static void join(char *out, const char *dir, const char *name, int max)
{
    scopy(out, dir, max);
    if (slen(out) > 3) scat(out, "\\", max);
    scat(out, name, max);
}

/* ---- the prompt ------------------------------------------------------- */

static void show_prompt(struct con *c)
{
    const char *p = env_get(c, "PROMPT");
    char buf[PATH_MAX_];

    if (!p || !p[0]) p = "$P$G";
    for (; *p; p++) {
        if (*p != '$') { putch(c, *p); continue; }
        if (!*++p) break;
        switch (up((unsigned char)*p)) {
        case 'P': cur_dir(c, buf, (int)sizeof(buf)); puts_(c, buf); break;
        case 'N': putch(c, c->drive); break;
        case 'G': putch(c, '>'); break;
        case 'L': putch(c, '<'); break;
        case 'B': putch(c, '|'); break;
        case 'Q': putch(c, '='); break;
        case '$': putch(c, '$'); break;
        case '_': newline(c); break;
        case 'D': case 'T': {
            struct rtc_time t;
            char a[4];
            rtc_now(&t);
            if (up((unsigned char)*p) == 'D') {
                two(a, t.month); puts_(c, a); putch(c, '-');
                two(a, t.day); puts_(c, a); putch(c, '-');
                fmt_num(buf, t.year, 0); puts_(c, buf);
            } else {
                two(a, t.hour); puts_(c, a); putch(c, ':');
                two(a, t.minute); puts_(c, a); putch(c, ':');
                two(a, t.second); puts_(c, a);
            }
            break;
        }
        default: break;
        }
    }
}

/* ---- the commands ------------------------------------------------------- */

static void exec_line(struct con *c, char *line);

static int writes_ok(struct con *c, const char *path)
{
#if DOS_WRITES
    if (vfs_writable(path)) return 1;
    puts_(c, "Access denied - ");
    puts_(c, vfs_why_read_only(path));
    puts_(c, "\n");
    return 0;
#else
    (void)path;
    puts_(c, "Writing to a disk is not enabled in this prompt.\n");
    return 0;
#endif
}

static const char *wday(const struct rtc_time *t)
{
    static const char *const d[7] = {
        "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"
    };
    static const int k[12] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    int y = t->year - (t->month < 3);
    return d[(y + y / 4 - y / 100 + y / 400 + k[(t->month - 1) % 12]
              + t->day) % 7];
}

static void cmd_ver(struct con *c, char *a)
{
    (void)a;
    puts_(c, "\nMullion command interpreter, version 1.0\n");
}

static void cmd_cls(struct con *c, char *a)
{
    (void)a;
    cls(c);
    c->noblank = 1;
}

static void cmd_exit(struct con *c, char *a)
{
    (void)a;
    DestroyWindow(c->hwnd);
}

static void cmd_echo(struct con *c, char *a)
{
    if (!a[0]) { puts_(c, c->echo ? "ECHO is on\n" : "ECHO is off\n"); return; }
    if (sieq(a, "ON")) { c->echo = 1; return; }
    if (sieq(a, "OFF")) { c->echo = 0; return; }
    puts_(c, a);
    putch(c, '\n');
}

static void cmd_rem(struct con *c, char *a) { (void)c; (void)a; }

static void cmd_pause(struct con *c, char *a)
{
    MSG m;

    (void)a;
    puts_(c, "Press a key when ready . . .");
    refresh(c);
    c->pausing = 1;
    while (c->pausing && c->hwnd && IsWindow(c->hwnd)) {
        if (!GetMessage(&m, 0, 0, 0)) {
            PostQuitMessage((int)m.wParam);
            break;
        }
        TranslateMessage(&m);
        DispatchMessage(&m);
    }
    c->pausing = 0;
    if (c->hwnd && IsWindow(c->hwnd)) putch(c, '\n');
}

static void cmd_cd(struct con *c, char *a)
{
    char full[PATH_MAX_];

    if (!a[0]) {
        cur_dir(c, full, (int)sizeof(full));
        puts_(c, full);
        putch(c, '\n');
        return;
    }
    if (a[1] == ':' && !a[2]) {             /* CD D: says where D: is */
        char d = (char)up((unsigned char)a[0]);
        if (d < 'A' || d > 'Z' || !vfs_by_letter(d)) {
            puts_(c, "Invalid drive specification\n");
            return;
        }
        full[0] = d; full[1] = ':'; full[2] = '\\'; full[3] = 0;
        scat(full, c->cwd[d - 'A'], (int)sizeof(full));
        puts_(c, full);
        putch(c, '\n');
        return;
    }
    if (!resolve(c, a, full, (int)sizeof(full)) || !is_dir(full)) {
        puts_(c, "Invalid directory\n");
        return;
    }
    scopy(c->cwd[full[0] - 'A'], full + 3, PATH_MAX_);
}

static void cmd_drive(struct con *c, char d)
{
    d = (char)up((unsigned char)d);
    if (d < 'A' || d > 'Z' || !vfs_by_letter(d)) {
        puts_(c, "Invalid drive specification\n");
        return;
    }
    c->drive = d;
}

static void volume_line(struct con *c, char d)
{
    struct vfs_mount *m = vfs_by_letter(d);
    char b[4] = { 0 };

    puts_(c, " Volume in drive ");
    b[0] = d;
    puts_(c, b);
    if (m && m->label[0]) {
        char lab[12];
        scopy(lab, m->label, (int)sizeof(lab));
        rtrim(lab);
        puts_(c, " is ");
        puts_(c, lab);
    } else {
        puts_(c, " has no label");
    }
    putch(c, '\n');
}

static void cmd_vol(struct con *c, char *a)
{
    char d = c->drive;
    if (a[0] && a[1] == ':') d = (char)up((unsigned char)a[0]);
    if (!vfs_by_letter(d)) { puts_(c, "Invalid drive specification\n"); return; }
    putch(c, '\n');
    volume_line(c, d);
}

/* The 8.3 name of an entry, as the two columns DIR prints. */
static void name_cols(const char *name, char *base, char *ext)
{
    int i = 0, k = 0;

    base[0] = ext[0] = 0;
    if (name[0] == '.') { scopy(base, name, 9); return; }
    while (name[i] && name[i] != '.' && k < 8) base[k++] = name[i++];
    base[k] = 0;
    while (name[i] && name[i] != '.') i++;
    if (name[i] == '.') scopy(ext, name + i + 1, 4);
}

static void pad(char *out, const char *s, int w)
{
    int n = 0;
    while (s[n] && n < w) { out[n] = s[n]; n++; }
    while (n < w) out[n++] = ' ';
    out[n] = 0;
}

static void cmd_dir(struct con *c, char *a)
{
    char arg[PATH_MAX_], full[PATH_MAX_], dir[PATH_MAX_], pat[16];
    int wide = 0, i, n = 0, files = 0, col = 0;
    uint64_t bytes = 0;
    struct vfs_dirent e;

    /* the switches anywhere, the path the first thing that is not one */
    arg[0] = 0;
    while (*a) {
        a = skipsp(a);
        if (*a == '/') {
            if (up((unsigned char)a[1]) == 'W') wide = 1;
            a += a[1] ? 2 : 1;
            continue;
        }
        if (!*a) break;
        while (*a && *a != ' ' && *a != '/' && n < PATH_MAX_ - 1) arg[n++] = *a++;
        arg[n] = 0;
    }

    if (!arg[0]) {
        cur_dir(c, dir, (int)sizeof(dir));
        scopy(pat, "*.*", 16);
    } else {
        if (!resolve(c, arg, full, (int)sizeof(full))) {
            puts_(c, "Invalid directory\n");
            return;
        }
        if (is_dir(full)) {
            scopy(dir, full, (int)sizeof(dir));
            scopy(pat, "*.*", 16);
        } else {
            int k, dot = 0;
            split(full, dir, pat);
            for (k = 0; pat[k]; k++) if (pat[k] == '.') dot = 1;
            if (!dot) scat(pat, ".*", 16);
        }
    }
    if (!vfs_by_letter(dir[0])) {
        puts_(c, "Invalid drive specification\n");
        return;
    }

    putch(c, '\n');
    volume_line(c, dir[0]);
    puts_(c, " Directory of ");
    puts_(c, dir);
    puts_(c, "\n\n");

    for (i = 0; vfs_readdir(dir, i, &e) == 0; i++) {
        char base[10], ext[5], line[80], t[24];

        if (e.attr & VFS_ATTR_VOLUME) continue;
        if (!vfs_match_dos(pat, e.name)) continue;
        name_cols(e.name, base, ext);
        files++;

        if (wide) {
            char cell[20];
            if (e.attr & VFS_ATTR_DIRECTORY) {
                scopy(cell, "[", 20);
                scat(cell, e.name, 20);
                scat(cell, "]", 20);
            } else {
                scopy(cell, e.name, 20);
            }
            pad(line, cell, 15);
            puts_(c, line);
            if (++col == 5) { col = 0; putch(c, '\n'); }
            if (!(e.attr & VFS_ATTR_DIRECTORY)) bytes += e.size;
            continue;
        }

        pad(line, base, 8);
        scat(line, " ", 80);
        pad(t, ext, 3);
        scat(line, t, 80);
        if (e.attr & VFS_ATTR_DIRECTORY) {
            scat(line, "     <DIR>    ", 80);
        } else {
            char num[16];
            fmt_num(num, e.size, 1);
            rjust(t, num, 14);
            scat(line, t, 80);
            bytes += e.size;
        }
        if (e.mtime) {
            struct rtc_time d;
            char x[4];
            int h;
            rtc_civil_from_time(e.mtime, &d);
            scat(line, " ", 80);
            two(x, d.month); scat(line, x, 80); scat(line, "-", 80);
            two(x, d.day); scat(line, x, 80); scat(line, "-", 80);
            two(x, d.year % 100); scat(line, x, 80);
            h = d.hour % 12;
            if (!h) h = 12;
            fmt_num(x, (uint32_t)h, 0);
            rjust(t, x, 4);
            scat(line, t, 80);
            scat(line, ":", 80);
            two(x, d.minute); scat(line, x, 80);
            scat(line, d.hour < 12 ? "a" : "p", 80);
        }
        puts_(c, line);
        putch(c, '\n');
    }
    if (wide && col) putch(c, '\n');

    if (!files) {
        puts_(c, "File not found\n");
        return;
    }
    {
        char num[16], line[80], t[24];
        fmt_num(num, (uint32_t)files, 0);
        rjust(line, num, 9);
        scat(line, " file(s)", 80);
        fmt_num(num, bytes, 1);
        rjust(t, num, 15);
        scat(line, t, 80);
        scat(line, " bytes", 80);
        puts_(c, line);
        putch(c, '\n');
    }
}

static void cmd_type(struct con *c, char *a)
{
    char full[PATH_MAX_], buf[512];
    struct vfs_file *f;
    int n, i, total = 0;

    if (!a[0]) { puts_(c, "Required parameter missing\n"); return; }
    if (!resolve(c, a, full, (int)sizeof(full)) || !is_file(full)
        || vfs_open(full, &f) != 0) {
        puts_(c, "File not found - ");
        puts_(c, a);
        putch(c, '\n');
        return;
    }
    while ((n = vfs_read(f, buf, sizeof(buf))) > 0 && total < 65536) {
        for (i = 0; i < n; i++) {
            if (buf[i] == 0x1A) { total = 65536; break; }
            putch(c, buf[i]);
        }
        total += n;
    }
    vfs_close(f);
}

static void date_line(struct con *c)
{
    struct rtc_time t;
    char x[8];

    rtc_now(&t);
    puts_(c, "Current date is ");
    puts_(c, wday(&t));
    putch(c, ' ');
    two(x, t.month); puts_(c, x); putch(c, '-');
    two(x, t.day); puts_(c, x); putch(c, '-');
    fmt_num(x, t.year, 0); puts_(c, x);
    puts_(c, "\nEnter new date (mm-dd-yy): ");
}

static void time_line(struct con *c)
{
    struct rtc_time t;
    char x[8], y[8];
    int h;

    rtc_now(&t);
    h = t.hour % 12;
    if (!h) h = 12;
    puts_(c, "Current time is ");
    fmt_num(x, (uint32_t)h, 0);
    rjust(y, x, 2);
    puts_(c, y); putch(c, ':');
    two(x, t.minute); puts_(c, x); putch(c, ':');
    two(x, t.second); puts_(c, x);
    puts_(c, ".00");
    putch(c, t.hour < 12 ? 'a' : 'p');
    puts_(c, "\nEnter new time: ");
}

/* Up to three numbers, each ended by any of the separators. */
static int numbers(const char *s, int *v, int max, char *ampm)
{
    int n = 0;
    *ampm = 0;
    while (*s && n < max) {
        int x = 0, any = 0;
        while (*s >= '0' && *s <= '9') { x = x * 10 + (*s++ - '0'); any = 1; }
        if (!any) return -1;
        v[n++] = x;
        if (*s == 'a' || *s == 'A' || *s == 'p' || *s == 'P') {
            *ampm = (char)up((unsigned char)*s++);
            break;
        }
        if (*s == '-' || *s == '/' || *s == '.' || *s == ':') s++;
        else break;
    }
    while (*s == ' ') s++;
    return *s ? -1 : n;
}

static int set_date(const char *s)
{
    int v[3];
    char ap;
    struct rtc_time t;

    if (numbers(s, v, 3, &ap) != 3 || ap) return 0;
    if (v[0] < 1 || v[0] > 12 || v[1] < 1 || v[1] > 31) return 0;
    if (v[2] < 100) v[2] += v[2] < 80 ? 2000 : 1900;
    rtc_now(&t);
    t.month = (uint8_t)v[0];
    t.day = (uint8_t)v[1];
    t.year = (uint16_t)v[2];
    return rtc_set(&t) == 0;
}

static int set_time(const char *s)
{
    int v[3] = { 0, 0, 0 }, n;
    char ap;
    struct rtc_time t;

    n = numbers(s, v, 3, &ap);
    if (n < 1) return 0;
    if (ap == 'P' && v[0] < 12) v[0] += 12;
    if (ap == 'A' && v[0] == 12) v[0] = 0;
    if (v[0] > 23 || v[1] > 59 || v[2] > 59) return 0;
    rtc_now(&t);
    t.hour = (uint8_t)v[0];
    t.minute = (uint8_t)v[1];
    t.second = (uint8_t)v[2];
    return rtc_set(&t) == 0;
}

static void cmd_date(struct con *c, char *a)
{
    if (a[0]) {
        if (!set_date(a)) puts_(c, "Invalid date\n");
        return;
    }
    date_line(c);
    c->ask = ASK_DATE;
}

static void cmd_time(struct con *c, char *a)
{
    if (a[0]) {
        if (!set_time(a)) puts_(c, "Invalid time\n");
        return;
    }
    time_line(c);
    c->ask = ASK_TIME;
}

static void cmd_set(struct con *c, char *a)
{
    int i;
    char name[32];
    char *eq;

    if (!a[0]) {
        for (i = 0; i < ENV_MAX; i++)
            if (c->env[i][0]) { puts_(c, c->env[i]); putch(c, '\n'); }
        return;
    }
    for (eq = a; *eq && *eq != '='; eq++)
        ;
    if (!*eq || eq == a || eq - a > 31) { puts_(c, "Syntax error\n"); return; }
    scopy(name, a, (int)(eq - a) + 1);
    rtrim(name);
    if (!env_set(c, name, eq + 1)) puts_(c, "Out of environment space\n");
}

static void cmd_path(struct con *c, char *a)
{
    const char *p;

    if (!a[0]) {
        p = env_get(c, "PATH");
        if (p && p[0]) { puts_(c, "PATH="); puts_(c, p); putch(c, '\n'); }
        else puts_(c, "No Path\n");
        return;
    }
    env_set(c, "PATH", a[0] == ';' ? "" : a);
}

static void cmd_prompt(struct con *c, char *a)
{
    env_set(c, "PROMPT", a[0] ? a : "$P$G");
}

static void cmd_help(struct con *c, char *a)
{
    (void)a;
    puts_(c,
        "\nATTRIB       Shows or changes a file's attributes: +R -R +A -A ...\n"
        "CALL, GOTO, IF, FOR, PAUSE, SHIFT\n"
        "             Run a batch file's lines conditionally, in loops,\n"
        "             and from other batch files.\n"
        "CD or CHDIR  Shows or changes the current directory.\n"
        "CLS          Clears the screen.\n"
        "COPY         Copies files.\n"
        "DATE, TIME   Show or set the date and the time.\n"
        "DEL, ERASE   Delete files.\n"
        "DIR          Lists files. DIR /W lists them across the screen.\n"
        "ECHO         Shows a message, or turns command echoing on or off.\n"
        "EXIT         Closes this window.\n"
        "IMGMOUNT     Mounts a disk image as a drive: IMGMOUNT [X:] FILE,\n"
        "             IMGMOUNT -U X: to take it out, alone to list them.\n"
        "MD, RD       Make and remove a directory.\n"
        "NET USE      Connects a network drive: NET USE X: \\\\PC\\SHARE,\n"
        "             NET USE X: /DELETE to take it away, alone to list them.\n"
        "NET VIEW     Lists the computers on the network.\n"
        "PATH         Shows or sets where programs are looked for.\n"
        "PROMPT       Changes the prompt, $P$G being the usual one.\n"
        "REN          Renames a file.\n"
        "SET          Shows or sets environment variables.\n"
        "TYPE         Shows a text file.\n"
        "VER, VOL     Show the version and a disk's label.\n"
        "X:           Changes the current drive.\n");
}

/*
 * **IMGMOUNT**, which DOS never had: a disk image as a drive, on the word
 * DOSBox uses for it because that is what somebody with a library of
 * images already types. With no arguments it lists them; "-U X:" takes
 * one out. See imgdev.c.
 */
static void cmd_imgmount(struct con *c, char *a)
{
    char full[PATH_MAX_], path[VFS_MAX_PATH], letter = 0, got;
    int i, rc;

    while (*a == ' ') a++;
    if (!a[0]) {
        for (i = 0; img_at(i, &got, path, (int)sizeof path); i++) {
            putch(c, got);
            puts_(c, ":  ");
            puts_(c, path);
            putch(c, '\n');
        }
        if (!i) puts_(c, "No disk images are mounted\n");
        return;
    }
    if ((a[0] == '-' || a[0] == '/') && up((unsigned char)a[1]) == 'U') {
        a += 2;
        while (*a == ' ') a++;
        if (!a[0] || a[1] != ':') {
            puts_(c, "Required parameter missing\n");
            return;
        }
        letter = (char)up((unsigned char)a[0]);
        rc = img_unmount(letter);
        if (rc == -1) { puts_(c, "That drive is not a disk image\n"); return; }
        if (rc == -2) {
            puts_(c, "A file on that drive is open - close it first\n");
            return;
        }
        if (c->drive == letter) c->drive = 'C';
        puts_(c, "Drive ");
        putch(c, letter);
        puts_(c, ": taken out\n");
        return;
    }
    if (a[0] && a[1] == ':' && (a[2] == ' ' || !a[2])) {
        letter = (char)up((unsigned char)a[0]);
        a += 2;
        while (*a == ' ') a++;
    }
    if (!a[0]) { puts_(c, "Required parameter missing\n"); return; }
    if (!resolve(c, a, full, (int)sizeof full)) {
        puts_(c, "File not found\n");
        return;
    }
    rc = img_mount(full, letter, &got);
    if (rc == -1) { puts_(c, "File not found\n"); return; }
    if (rc == -2) { puts_(c, "That drive letter is in use\n"); return; }
    if (rc == -3) {
        puts_(c, "That file is not a disk image this system reads\n");
        return;
    }
    if (rc < 0) { puts_(c, "No more disk images can be mounted\n"); return; }
    puts_(c, full);
    puts_(c, " is now drive ");
    putch(c, got);
    puts_(c, ":\n");
}

/* ---- the writing commands, each asking writes_ok first ------------------ */

static void cmd_md(struct con *c, char *a)
{
    char full[PATH_MAX_];
    if (!a[0]) { puts_(c, "Required parameter missing\n"); return; }
    if (!resolve(c, a, full, (int)sizeof(full))) {
        puts_(c, "Invalid directory\n");
        return;
    }
    if (!writes_ok(c, full)) return;
    if (vfs_mkdir(full) != 0) puts_(c, "Unable to create directory\n");
}

static void cmd_rd(struct con *c, char *a)
{
    char full[PATH_MAX_];
    if (!a[0]) { puts_(c, "Required parameter missing\n"); return; }
    if (!resolve(c, a, full, (int)sizeof(full)) || !is_dir(full)
        || slen(full) <= 3) {
        puts_(c, "Invalid path, not directory,\nor directory not empty\n");
        return;
    }
    if (!writes_ok(c, full)) return;
    if (vfs_unlink(full) != 0)
        puts_(c, "Invalid path, not directory,\nor directory not empty\n");
}

/* Every file in `dir` matching `pat`, into names; the count. */
static int matches(const char *dir, const char *pat, char names[][16], int max)
{
    struct vfs_dirent e;
    int i, n = 0;

    for (i = 0; vfs_readdir(dir, i, &e) == 0 && n < max; i++) {
        if (e.attr & (VFS_ATTR_VOLUME | VFS_ATTR_DIRECTORY)) continue;
        if (vfs_match_dos(pat, e.name)) scopy(names[n++], e.name, 16);
    }
    return n;
}

static void delete_files(struct con *c, const char *full)
{
    static char names[128][16];
    char dir[PATH_MAX_], pat[16], path[PATH_MAX_];
    int n, i;

    split(full, dir, pat);
    n = matches(dir, pat, names, 128);
    if (!n) { puts_(c, "File not found\n"); return; }
    for (i = 0; i < n; i++) {
        join(path, dir, names[i], (int)sizeof(path));
        if (vfs_unlink(path) != 0) puts_(c, "Access denied\n");
    }
}

static void cmd_del(struct con *c, char *a)
{
    char full[PATH_MAX_], dir[PATH_MAX_], pat[16];

    if (!a[0]) { puts_(c, "Required parameter missing\n"); return; }
    if (!resolve(c, a, full, (int)sizeof(full))) {
        puts_(c, "File not found\n");
        return;
    }
    if (is_dir(full)) join(full, full, "*.*", (int)sizeof(full));
    if (!writes_ok(c, full)) return;
    split(full, dir, pat);
    if (sieq(pat, "*.*")) {
        puts_(c, "All files in directory will be deleted!\n"
                 "Are you sure (Y/N)?");
        scopy(c->askarg, full, PATH_MAX_);
        c->ask = ASK_DELALL;
        return;
    }
    delete_files(c, full);
}

/*
 * **ATTRIB**, which DOS shipped as a program and this prompt answers
 * itself, there being no DOS on the disk: +R -R +A -A +H -H +S -S and a
 * file, or just the file to show what it has. Office 4.3's Setup writes a
 * batch file to run once Windows has gone, and every line of it that
 * deletes a file clears its read-only bit first.
 */
static void cmd_attrib(struct con *c, char *a)
{
    char full[PATH_MAX_], line[PATH_MAX_ + 16];
    struct vfs_dirent e;
    uint8_t set = 0, clear = 0;
    char *name = 0;

    while (*a) {
        while (*a == ' ') a++;
        if (!*a) break;
        if ((a[0] == '+' || a[0] == '-') && a[1]) {
            uint8_t bit = 0;

            switch (a[1] & ~0x20) {
            case 'R': bit = VFS_ATTR_READONLY; break;
            case 'A': bit = VFS_ATTR_ARCHIVE;  break;
            case 'H': bit = VFS_ATTR_HIDDEN;   break;
            case 'S': bit = VFS_ATTR_SYSTEM;   break;
            }
            if (!bit) { puts_(c, "Invalid switch\n"); return; }
            if (a[0] == '+') set |= bit; else clear |= bit;
            a += 2;
        } else {
            name = a;
            while (*a && *a != ' ') a++;
            if (*a) *a++ = 0;
        }
    }
    if (!name) { puts_(c, "Required parameter missing\n"); return; }
    if (!resolve(c, name, full, (int)sizeof(full)) || vfs_stat(full, &e) != 0) {
        puts_(c, "File not found\n");
        return;
    }
    if (set || clear) {
        if (!writes_ok(c, full)) return;
        if (vfs_setattr(full, (uint8_t)((e.attr & ~clear) | set)) != 0)
            puts_(c, "Access denied\n");
        return;
    }
    line[0] = (e.attr & VFS_ATTR_ARCHIVE)  ? 'A' : ' ';
    line[1] = ' ';
    line[2] = (e.attr & VFS_ATTR_SYSTEM)   ? 'S' : ' ';
    line[3] = (e.attr & VFS_ATTR_HIDDEN)   ? 'H' : ' ';
    line[4] = (e.attr & VFS_ATTR_READONLY) ? 'R' : ' ';
    line[5] = ' '; line[6] = ' '; line[7] = ' ';
    scopy(line + 8, full, PATH_MAX_);
    puts_(c, line);
    puts_(c, "\n");
}

static int copy_one(const char *from, const char *to)
{
    struct vfs_file *in, *out;
    static char buf[4096];
    int n, ok = 1;

    if (vfs_open(from, &in) != 0) return 0;
    if (vfs_create(to, &out) != 0) { vfs_close(in); return 0; }
    while ((n = vfs_read(in, buf, sizeof(buf))) > 0)
        if (vfs_write(out, buf, (uint32_t)n) != n) { ok = 0; break; }
    vfs_close(in);
    vfs_close(out);
    return ok;
}

static void cmd_copy(struct con *c, char *a)
{
    static char names[128][16];
    char src[PATH_MAX_], dst[PATH_MAX_], sdir[PATH_MAX_], spat[16];
    char from[PATH_MAX_], to[PATH_MAX_], w1[PATH_MAX_], w2[PATH_MAX_];
    int n = 0, k = 0, i, copied = 0, todir;

    while (*a && *a != ' ' && n < PATH_MAX_ - 1) w1[n++] = *a++;
    w1[n] = 0;
    a = skipsp(a);
    while (*a && *a != ' ' && k < PATH_MAX_ - 1) w2[k++] = *a++;
    w2[k] = 0;
    if (!w1[0]) { puts_(c, "Required parameter missing\n"); return; }

    if (!resolve(c, w1, src, (int)sizeof(src))) {
        puts_(c, "File not found\n");
        return;
    }
    if (is_dir(src)) join(src, src, "*.*", (int)sizeof(src));
    if (w2[0]) {
        if (!resolve(c, w2, dst, (int)sizeof(dst))) {
            puts_(c, "Invalid directory\n");
            return;
        }
    } else {
        cur_dir(c, dst, (int)sizeof(dst));
    }
    if (!writes_ok(c, dst)) return;
    todir = is_dir(dst);

    split(src, sdir, spat);
    n = matches(sdir, spat, names, 128);
    if (!n) { puts_(c, "File not found\n"); return; }
    for (i = 0; i < n; i++) {
        join(from, sdir, names[i], (int)sizeof(from));
        if (todir) join(to, dst, names[i], (int)sizeof(to));
        else scopy(to, dst, (int)sizeof(to));
        if (sieq(from, to)) {
            puts_(c, "File cannot be copied onto itself\n");
            continue;
        }
        puts_(c, names[i]);
        putch(c, '\n');
        if (copy_one(from, to)) copied++;
        else puts_(c, "Access denied\n");
        if (!todir) break;
    }
    {
        char num[8], line[40];
        fmt_num(num, (uint32_t)copied, 0);
        rjust(line, num, 9);
        scat(line, " file(s) copied\n", 40);
        puts_(c, line);
    }
}

static void cmd_ren(struct con *c, char *a)
{
    char w1[PATH_MAX_], w2[16], from[PATH_MAX_], dir[PATH_MAX_], name[16];
    char to[PATH_MAX_];
    int n = 0, k = 0;

    while (*a && *a != ' ' && n < PATH_MAX_ - 1) w1[n++] = *a++;
    w1[n] = 0;
    a = skipsp(a);
    while (*a && *a != ' ' && k < 15) w2[k++] = *a++;
    w2[k] = 0;
    if (!w1[0] || !w2[0]) { puts_(c, "Required parameter missing\n"); return; }
    if (!resolve(c, w1, from, (int)sizeof(from)) || !is_file(from)) {
        puts_(c, "Duplicate file name or file not found\n");
        return;
    }
    if (!writes_ok(c, from)) return;
    split(from, dir, name);
    supper(w2);
    join(to, dir, w2, (int)sizeof(to));
    if (vfs_rename(from, to) != 0)
        puts_(c, "Duplicate file name or file not found\n");
}

/* ---- programs ------------------------------------------------------------ */

/*
 * Where a command that is not built in is: the name as typed, in the
 * current directory and then along PATH, trying .COM, .EXE and .BAT in
 * that order - COMMAND.COM's own order.
 */
static int find_program(struct con *c, const char *word, char *out, int max)
{
    static const char *const ext[3] = { ".COM", ".EXE", ".BAT" };
    char dirs[8][PATH_MAX_], try_[PATH_MAX_];
    const char *p = env_get(c, "PATH");
    int nd = 0, i, e, has_ext = 0;

    for (i = 0; word[i]; i++) {
        if (word[i] == '.') has_ext = 1;
        if (word[i] == '\\') has_ext = 0;
    }
    cur_dir(c, dirs[nd++], PATH_MAX_);
    while (p && *p && nd < 8) {
        int n = 0;
        char seg[PATH_MAX_];
        while (*p && *p != ';' && n < PATH_MAX_ - 1) seg[n++] = *p++;
        seg[n] = 0;
        if (*p == ';') p++;
        if (n && resolve(c, seg, dirs[nd], PATH_MAX_)) nd++;
    }
    for (i = 0; i < nd; i++) {
        for (e = 0; e < (has_ext ? 1 : 3); e++) {
            char name[PATH_MAX_];
            scopy(name, word, (int)sizeof(name));
            if (!has_ext) scat(name, ext[e], (int)sizeof(name));
            if (name[0] && (name[1] == ':' || name[0] == '\\')) {
                if (!resolve(c, name, try_, (int)sizeof(try_))) continue;
            } else {
                char rel[PATH_MAX_];
                join(rel, dirs[i], name, (int)sizeof(rel));
                if (!resolve(c, rel, try_, (int)sizeof(try_))) continue;
            }
            if (is_file(try_)) { scopy(out, try_, max); return 1; }
        }
        if (word[0] && (word[1] == ':' || word[0] == '\\')) break;
    }
    return 0;
}

/*
 * A Windows program typed at a DOS prompt runs its own DOS stub, which
 * prints a line and ends - so what is printed here is that line, out of
 * the program's own stub: the '$'-terminated string INT 21h AH=09h would
 * have printed.
 */
/* What a DOS extender's program prints, onto the console. */
static void dos_out(void *ctx, const char *s, int n)
{
    struct con *c = (struct con *)ctx;
    int i;

    for (i = 0; i < n; i++)
        if (s[i] != '\r') putch(c, s[i]);
}

static void run_exe(struct con *c, const char *path, const char *args)
{
    static uint8_t b[2048];
    struct vfs_file *f;
    int n, i;
    uint32_t ne;

    if (vfs_open(path, &f) != 0) { puts_(c, "Access denied\n"); return; }
    n = vfs_read(f, b, sizeof(b));
    vfs_close(f);

    if (n >= 64 && b[0] == 'M' && b[1] == 'Z') {
        ne = (uint32_t)b[0x3C] | ((uint32_t)b[0x3D] << 8);
        if (ne + 2 <= (uint32_t)n && b[ne] == 'N' && b[ne + 1] == 'E') {
            /*
             * The stub's code starts after the MZ header and loads DX
             * with the message's offset - `BA lo hi`, which is a `mov
             * dx, imm16` - before AH=09h. A scan for printable bytes
             * instead starts inside the code, which has some.
             */
            int hdr = ((int)b[8] | ((int)b[9] << 8)) * 16;
            for (i = hdr; i + 2 < (int)ne && i + 2 < n; i++) {
                int m, k;
                if (b[i] != 0xBA) continue;
                m = hdr + ((int)b[i + 1] | ((int)b[i + 2] << 8));
                for (k = m; k < n && k < m + 160; k++)
                    if (b[k] == '$' || ((b[k] < 0x20 || b[k] > 0x7E)
                                        && b[k] != '\r' && b[k] != '\n'))
                        break;
                if (k < n && b[k] == '$' && k - m >= 4) {
                    for (; m < k; m++)
                        if (b[m] != '\r') putch(c, (char)b[m]);
                    if (c->cx) putch(c, '\n');
                    return;
                }
            }
            puts_(c, "This program runs on the Mullion desktop.\n");
            return;
        }
    }
    /*
     * **A 32-BIT DOS EXTENDER'S PROGRAM RUNS NATIVELY**, as of 18.3:
     * dpmi.c recognises the LE behind a DOS/4GW stub and is the extender
     * itself. **And anything else is interpreted**, as of 18.4: a
     * real-mode program, which dpmi.c answers -2 for, goes to dosrm.c.
     */
    {
        char dir[PATH_MAX_];

        cur_dir(c, dir, (int)sizeof(dir));
        int code = dpmi_run(path, args, dir, dos_out, c);

        if (code == -2) code = dosrm_run(path, args, dir, dos_out, c);
        if (code >= 0) c->errorlevel = code & 0xFF;
        if (c->cx) putch(c, '\n');
    }
}

/* A batch file's text and arguments into a frame; 0 if it cannot be read. */
static int bat_load(struct con *c, struct batch *b, const char *path,
                    const char *name, const char *args)
{
    struct vfs_file *f;
    int n;

    if (vfs_open(path, &f) != 0) { puts_(c, "Batch file missing\n"); return 0; }
    n = vfs_read(f, b->text, BAT_TEXT - 1);
    vfs_close(f);
    if (n < 0) n = 0;
    b->text[n] = 0;
    b->n = n;
    b->pos = 0;
    b->shift = 0;
    b->argc = 1;
    scopy(b->arg[0], name, ARG_LEN);
    /* the delimiters COMMAND.COM split a batch file's arguments at */
    while (*args && b->argc < BAT_ARGS) {
        int k = 0;
        while (*args == ' ' || *args == '\t' || *args == ',' || *args == ';'
               || *args == '=')
            args++;
        if (!*args) break;
        while (*args && *args != ' ' && *args != '\t' && *args != ','
               && *args != ';' && *args != '=') {
            if (k < ARG_LEN - 1) b->arg[b->argc][k++] = *args;
            args++;
        }
        b->arg[b->argc++][k] = 0;
    }
    return 1;
}

/*
 * A line as COMMAND.COM saw it before running it: %0 to %9 the batch's
 * arguments after SHIFT, %% one percent sign - which is what leaves a
 * FOR's %v for FOR - and %NAME% the environment's value, nothing if it is
 * not set. A percent sign with nothing after it that means one stays.
 */
static void bat_expand(struct con *c, struct batch *b, const char *in,
                       char *out, int max)
{
    int n = 0;

    while (*in && n < max - 1) {
        if (*in != '%') { out[n++] = *in++; continue; }
        if (in[1] == '%') { out[n++] = '%'; in += 2; continue; }
        if (in[1] >= '0' && in[1] <= '9') {
            int i = in[1] - '0' + b->shift;
            const char *v = i < b->argc ? b->arg[i] : "";
            while (*v && n < max - 1) out[n++] = *v++;
            in += 2;
            continue;
        }
        {
            const char *e = in + 1;
            char name[ENV_LEN];
            int k = 0;

            while (*e && *e != '%' && *e != ' ' && k < ENV_LEN - 1)
                name[k++] = *e++;
            name[k] = 0;
            if (*e == '%' && k) {
                const char *v = env_get(c, name);
                while (v && *v && n < max - 1) out[n++] = *v++;
                in = e + 1;
                continue;
            }
        }
        out[n++] = *in++;
    }
    out[n] = 0;
}

static void run_batch(struct con *c, const char *path, const char *name,
                      const char *args)
{
    struct batch *b;
    int was_calling = c->calling;

    if (c->depth >= BAT_MAX) { puts_(c, "Batch files nested too deeply\n"); return; }
    b = &c->bat[c->depth];
    if (!bat_load(c, b, path, name, args)) return;
    c->depth++;
    c->calling = 0;
    c->chain[0] = 0;

    while (c->hwnd && IsWindow(c->hwnd)) {
        char raw[LINE_MAX + 1], line[2 * LINE_MAX + 1], *s;
        int k = 0, quiet = 0;

        /* a batch run from this one without CALL takes this one's place */
        if (c->chain[0]) {
            char path2[PATH_MAX_], args2[LINE_MAX + 1], name2[ARG_LEN];
            int j, base = 0;

            scopy(path2, c->chain, (int)sizeof(path2));
            scopy(args2, c->chain_args, (int)sizeof(args2));
            for (j = 0; path2[j]; j++)
                if (path2[j] == '\\' || path2[j] == ':') base = j + 1;
            scopy(name2, path2 + base, (int)sizeof(name2));
            c->chain[0] = 0;
            if (!bat_load(c, b, path2, name2, args2)) break;
        }
        if (b->pos >= b->n) break;

        while (b->pos < b->n && b->text[b->pos] != '\n'
               && b->text[b->pos] != 0x1A) {
            if (b->text[b->pos] != '\r' && k < LINE_MAX)
                raw[k++] = b->text[b->pos];
            b->pos++;
        }
        if (b->pos < b->n && b->text[b->pos] == 0x1A) b->n = b->pos;
        b->pos++;
        raw[k] = 0;
        s = skipsp(raw);
        if (*s == '@') { quiet = 1; s++; }
        if (!*s || *s == ':') continue;
        bat_expand(c, b, s, line, LINE_MAX + 1);
        if (c->echo && !quiet) {
            show_prompt(c);
            puts_(c, line);
            putch(c, '\n');
        }
        exec_line(c, line);
    }
    if (!c->hwnd || !IsWindow(c->hwnd)) return;
    c->depth--;
    c->calling = was_calling;
    c->chain[0] = 0;
    if (!c->depth) c->echo = 1;
}

/*
 * GOTO: the line after the label, searched from the top. A label is the
 * word after the colon, and DOS compared eight characters of it.
 */
static void cmd_goto(struct con *c, char *a)
{
    struct batch *b;
    int i = 0, k;

    if (!c->depth) return;
    b = &c->bat[c->depth - 1];
    if (*a == ':') a++;
    for (k = 0; a[k] && a[k] != ' ' && a[k] != '\t'; k++) ;
    if (k > 8) k = 8;
    while (i < b->n) {
        int j = i, m = 0;

        while (j < b->n && (b->text[j] == ' ' || b->text[j] == '\t')) j++;
        if (j < b->n && b->text[j] == ':') {
            j++;
            while (j + m < b->n && b->text[j + m] != ' '
                   && b->text[j + m] != '\t' && b->text[j + m] != '\r'
                   && b->text[j + m] != '\n')
                m++;
            if (m > 8) m = 8;
            if (k && m == k && inieq(b->text + j, a, k)) {
                while (j < b->n && b->text[j] != '\n') j++;
                b->pos = j + 1;
                return;
            }
        }
        while (i < b->n && b->text[i] != '\n') i++;
        i++;
    }
    puts_(c, "No such label in the batch file\n");
    b->pos = b->n;
}

static void cmd_shift(struct con *c, char *a)
{
    (void)a;
    if (c->depth) c->bat[c->depth - 1].shift++;
}

static void cmd_call(struct con *c, char *a)
{
    int was = c->calling;

    c->calling = 1;
    exec_line(c, a);
    c->calling = was;
}

/* The next word of a command line, which the caller may keep. */
static char *next_word(char *s, char *w, int max)
{
    int k = 0;

    s = skipsp(s);
    while (*s && *s != ' ' && *s != '\t') {
        if (k < max - 1) w[k++] = *s;
        s++;
    }
    w[k] = 0;
    return skipsp(s);
}

static int has_wild(const char *s)
{
    for (; *s; s++) if (*s == '*' || *s == '?') return 1;
    return 0;
}

/* Whether a file - or, with wildcards, any file - is there; NUL in a
   directory is the directory, which is how a batch asked about one. */
static int exist(struct con *c, const char *arg)
{
    char full[PATH_MAX_], dir[PATH_MAX_], name[PATH_MAX_];
    static char names[2][16];

    if (!resolve(c, arg, full, (int)sizeof(full))) return 0;
    split(full, dir, name);
    if (sieq(name, "NUL")) return is_dir(dir);
    if (has_wild(name)) return matches(dir, name, names, 1) > 0;
    return is_file(full);
}

/*
 * IF [NOT] ERRORLEVEL n, IF [NOT] EXIST file, IF [NOT] a==b - the three
 * forms DOS 6 had. ERRORLEVEL n is true for a code of n or more.
 */
static void cmd_if(struct con *c, char *a)
{
    char w[PATH_MAX_];
    char *rest;
    int not_ = 0, yes;

    rest = next_word(a, w, (int)sizeof(w));
    if (sieq(w, "NOT")) { not_ = 1; a = rest; rest = next_word(a, w, (int)sizeof(w)); }
    if (sieq(w, "ERRORLEVEL")) {
        int v = 0;
        rest = next_word(rest, w, (int)sizeof(w));
        for (char *p = w; *p >= '0' && *p <= '9'; p++) v = v * 10 + (*p - '0');
        yes = c->errorlevel >= v;
    } else if (sieq(w, "EXIST")) {
        rest = next_word(rest, w, (int)sizeof(w));
        yes = exist(c, w);
    } else {
        /* a==b: either side may be empty, and neither has a space in it */
        char *eq = a, *l;
        char left[PATH_MAX_], right[PATH_MAX_];
        int k = 0;

        a = skipsp(a);
        while (*eq && !(eq[0] == '=' && eq[1] == '=')) eq++;
        if (!*eq) { puts_(c, "Syntax error\n"); return; }
        for (l = a; l < eq && k < PATH_MAX_ - 1; l++) left[k++] = *l;
        while (k && (left[k - 1] == ' ' || left[k - 1] == '\t')) k--;
        left[k] = 0;
        rest = next_word(eq + 2, right, (int)sizeof(right));
        yes = slen(left) == slen(right);
        for (k = 0; yes && left[k]; k++) if (left[k] != right[k]) yes = 0;
    }
    if (yes != not_ && *rest) exec_line(c, rest);
}

/*
 * FOR %v IN (set) DO command: the command once for each word of the
 * set, a word with wildcards being every file it matches. In a batch
 * file the variable is written %%v and arrives here as %v.
 */
static void cmd_for(struct con *c, char *a)
{
    char var[8], w[PATH_MAX_], set[LINE_MAX + 1], cmd[LINE_MAX + 1];
    char *p, *q;
    int k = 0;

    a = next_word(a, var, (int)sizeof(var));
    if (var[0] != '%' || !var[1] || var[2]) { puts_(c, "Syntax error\n"); return; }
    a = next_word(a, w, (int)sizeof(w));
    if (!sieq(w, "IN") || *a != '(') { puts_(c, "Syntax error\n"); return; }
    p = a + 1;
    while (*p && *p != ')' && k < LINE_MAX) set[k++] = *p++;
    set[k] = 0;
    if (*p != ')') { puts_(c, "Syntax error\n"); return; }
    q = next_word(p + 1, w, (int)sizeof(w));
    if (!sieq(w, "DO") || !*q) { puts_(c, "Syntax error\n"); return; }
    scopy(cmd, q, (int)sizeof(cmd));

    p = set;
    while (*p && c->hwnd && IsWindow(c->hwnd)) {
        static char names[64][16];
        char item[PATH_MAX_];
        int n = 1, i, j;

        p = next_word(p, item, (int)sizeof(item));
        if (!item[0]) break;
        if (has_wild(item)) {
            char full[PATH_MAX_], dir[PATH_MAX_], name[PATH_MAX_];
            if (!resolve(c, item, full, (int)sizeof(full))) continue;
            split(full, dir, name);
            n = matches(dir, name, names, 64);
        }
        for (i = 0; i < n; i++) {
            char one[PATH_MAX_], line[LINE_MAX + 1];
            int m = 0;

            if (has_wild(item)) {
                /* the matched name after whatever path the word had */
                int base = 0;
                for (j = 0; item[j]; j++)
                    if (item[j] == '\\' || item[j] == ':') base = j + 1;
                scopy(one, item, base + 1);
                scat(one, names[i], (int)sizeof(one));
            } else {
                scopy(one, item, (int)sizeof(one));
            }
            for (j = 0; cmd[j] && m < LINE_MAX; ) {
                if (cmd[j] == '%' && cmd[j + 1] == var[1]) {
                    const char *v = one;
                    while (*v && m < LINE_MAX) line[m++] = *v++;
                    j += 2;
                } else {
                    line[m++] = cmd[j++];
                }
            }
            line[m] = 0;
            exec_line(c, line);
        }
    }
}

/* ---- the interpreter --------------------------------------------------- */

/*
 * **NET USE**, milestone 42: a network drive from the prompt, as WfW's
 * NET.EXE made one - `NET USE N: \\SERVER\SHARE`, alone to list them,
 * `NET USE N: /DELETE` to take one away. A modern server wants an account
 * as well as a password, so `/USER:name` is ours; with no password given
 * the saved one is tried, and then the Enter Network Password box asks,
 * which is where netuse.c asks for everything else too.
 */
static void cmd_net(struct con *c, char *a)
{
    char word[16], unc[96], user[64], pass[128], *p;
    char letter = 0;
    int i, del = 0, k;
    uint32_t st;

    while (*a == ' ') a++;
    for (i = 0; a[i] && a[i] != ' ' && i < 15; i++) word[i] = (char)up((unsigned char)a[i]);
    word[i] = 0;
    /* NET VIEW: the computers that answer, as Browse in Connect Network
       Drive finds them. */
    if (word[0] == 'V' && word[1] == 'I' && word[2] == 'E' && word[3] == 'W'
        && !word[4]) {
        static struct net_computer pcs[16];
        int n;

        puts_(c, "Looking for computers on the network...\n");
        n = netbrowse(pcs, 16, 2500);
        for (k = 0; k < n; k++) {
            puts_(c, "\\\\");
            puts_(c, pcs[k].name);
            puts_(c, "\n");
        }
        if (!n) puts_(c, "No computer on the network answered.\n");
        return;
    }
    if (word[0] != 'U' || word[1] != 'S' || word[2] != 'E' || word[3]) {
        puts_(c, "NET USE [X: [\\\\COMPUTER\\SHARE [PASSWORD]] [/USER:NAME]]\n"
                 "NET USE X: /DELETE\n"
                 "NET VIEW\n");
        return;
    }
    a += i;
    unc[0] = user[0] = pass[0] = 0;
    while (*a) {
        while (*a == ' ') a++;
        if (!*a) break;
        p = a;
        while (*a && *a != ' ') a++;
        if (*a) *a++ = 0;
        if (p[0] == '/') {
            if (up((unsigned char)p[1]) == 'D') del = 1;
            else if (up((unsigned char)p[1]) == 'U') {
                char *v = p;

                while (*v && *v != ':') v++;
                if (*v) for (k = 0, v++; v[k] && k < 63; k++) user[k] = v[k], user[k + 1] = 0;
            }
        } else if (!letter && p[0] && p[1] == ':' && !p[2]) {
            letter = (char)up((unsigned char)p[0]);
        } else if (!unc[0] && (p[0] == '\\' || p[0] == '/')) {
            for (k = 0; p[k] && k < 95; k++) unc[k] = p[k], unc[k + 1] = 0;
        } else if (!pass[0]) {
            for (k = 0; p[k] && k < 127; k++) pass[k] = p[k], pass[k + 1] = 0;
        }
    }

    if (!letter && !unc[0]) {
        int any = 0;
        char l;

        for (l = 'D'; l <= 'Z'; l++) {
            if (!smb_connection(l, unc, sizeof unc)) continue;
            putch(c, l);
            puts_(c, ":  ");
            puts_(c, unc);
            putch(c, '\n');
            any = 1;
        }
        if (!any) puts_(c, "No network drives are connected\n");
        return;
    }
    if (del) {
        int rc = letter ? netuse_disconnect(letter) : -1;

        if (rc == -1) puts_(c, "That drive is not a network drive\n");
        else if (rc == -2)
            puts_(c, "A file on that drive is open - close it first\n");
        else {
            if (c->drive == letter) c->drive = 'C';
            puts_(c, "Drive ");
            putch(c, letter);
            puts_(c, ": disconnected\n");
        }
        return;
    }
    if (!unc[0]) { puts_(c, "Required parameter missing\n"); return; }
    if (!letter) letter = vfs_free_letter();
    if (!letter || vfs_by_letter(letter)) {
        puts_(c, "That drive letter is already in use\n");
        return;
    }
    if (pass[0] && user[0]) {
        i = smb_use(letter, unc, user, pass, &st);
        for (k = 0; k < (int)sizeof pass; k++) pass[k] = 0;
        if (i != 0) {
            puts_(c, smb_status_text(st));
            putch(c, '\n');
            return;
        }
    } else if (netuse_connect(letter, unc, c->hwnd, 0) != 0) {
        puts_(c, "The drive was not connected\n");
        return;
    }
    puts_(c, "Drive ");
    putch(c, letter);
    puts_(c, ": is now ");
    smb_connection(letter, unc, sizeof unc);
    puts_(c, unc);
    putch(c, '\n');
}

typedef void (*cmd_fn)(struct con *c, char *args);

static const struct { const char *name; cmd_fn fn; } CMDS[] = {
    { "ATTRIB", cmd_attrib },
    { "CALL", cmd_call },
    { "CD", cmd_cd },     { "CHDIR", cmd_cd },  { "CLS", cmd_cls },
    { "COPY", cmd_copy }, { "DATE", cmd_date }, { "DEL", cmd_del },
    { "DIR", cmd_dir },   { "ECHO", cmd_echo }, { "ERASE", cmd_del },
    { "EXIT", cmd_exit }, { "FOR", cmd_for },   { "GOTO", cmd_goto },
    { "HELP", cmd_help }, { "IF", cmd_if },     { "MD", cmd_md },
    { "IMGMOUNT", cmd_imgmount },
    { "MKDIR", cmd_md },  { "NET", cmd_net },
    { "PATH", cmd_path }, { "PAUSE", cmd_pause }, { "PROMPT", cmd_prompt },
    { "RD", cmd_rd },     { "REM", cmd_rem },   { "REN", cmd_ren },
    { "RENAME", cmd_ren },{ "RMDIR", cmd_rd },  { "SET", cmd_set },
    { "SHIFT", cmd_shift },
    { "TIME", cmd_time }, { "TYPE", cmd_type }, { "VER", cmd_ver },
    { "VOL", cmd_vol },
};

static void exec_line(struct con *c, char *line)
{
    char word[PATH_MAX_], path[PATH_MAX_];
    char *s = skipsp(line), *args;
    int n = 0, i;

    rtrim(s);
    if (!*s) return;

    /*
     * The command word ends at a space or a switch - and, for the two
     * directory commands, at the backslash or the dot DOS lets follow
     * them with no space: CD\ and CD.. are both ordinary.
     */
    while (s[n] && s[n] != ' ' && s[n] != '\t' && s[n] != '/'
           && n < PATH_MAX_ - 1) {
        if ((s[n] == '\\' || s[n] == '.')
            && ((n == 2 && inieq(s, "CD", 2))
                || (n == 5 && inieq(s, "CHDIR", 5))))
            break;
        word[n] = s[n];
        n++;
    }
    word[n] = 0;
    args = skipsp(s + n);

    if (n == 2 && word[1] == ':') { cmd_drive(c, word[0]); return; }
    if (n >= 5 && inieq(word, "ECHO", 4) && word[4] == '.') {
        puts_(c, word + 5);
        if (word[5] && *args) putch(c, ' ');
        puts_(c, args);
        putch(c, '\n');
        return;
    }

    for (i = 0; i < (int)(sizeof(CMDS) / sizeof(CMDS[0])); i++)
        if (sieq(word, CMDS[i].name)) {
            CMDS[i].fn(c, args);
            return;
        }

    if (find_program(c, word, path, (int)sizeof(path))) {
        int k = slen(path);
        if (k > 4 && sieq(path + k - 4, ".BAT")) {
            if (c->depth && !c->calling) {
                scopy(c->chain, path, (int)sizeof(c->chain));
                scopy(c->chain_args, args, (int)sizeof(c->chain_args));
            } else {
                run_batch(c, path, word, args);
            }
        } else {
            run_exe(c, path, args);
        }
        return;
    }
    puts_(c, "Bad command or file name\n");
}

/* The answer to a question a command asked. */
static void answer(struct con *c)
{
    int ask = c->ask;

    c->ask = ASK_NONE;
    switch (ask) {
    case ASK_DATE:
        if (c->len && !set_date(c->line)) {
            puts_(c, "Invalid date\n");
            puts_(c, "Enter new date (mm-dd-yy): ");
            c->ask = ASK_DATE;
        }
        break;
    case ASK_TIME:
        if (c->len && !set_time(c->line)) {
            puts_(c, "Invalid time\n");
            puts_(c, "Enter new time: ");
            c->ask = ASK_TIME;
        }
        break;
    case ASK_DELALL:
        if (c->len && up((unsigned char)c->line[0]) == 'Y')
            delete_files(c, c->askarg);
        break;
    }
}

static void enter(struct con *c)
{
    int was_ask = c->ask;

    c->line[c->len] = 0;
    newline(c);
    if (was_ask) {
        answer(c);
        if (c->ask) { c->len = 0; return; }
        putch(c, '\n');
    } else if (c->len) {
        scopy(c->last, c->line, LINE_MAX + 1);
        c->noblank = 0;
        exec_line(c, c->line);
        if (!IsWindow(c->hwnd) || c->hwnd == 0) return;
        /* a command that asked a question waits for its answer on the
           question's own line, with no prompt */
        if (c->ask) { c->len = 0; return; }
        if (!c->noblank) {
            if (c->cx) newline(c);
            newline(c);
        }
    }
    c->noblank = 0;
    c->len = 0;
    show_prompt(c);
}

static void type_char(struct con *c, char ch)
{
    if (c->len >= LINE_MAX || c->cx >= COLS - 1) return;
    c->line[c->len++] = ch;
    putch(c, ch);
}

/* ---- the window ----------------------------------------------------------- */

static LRESULT con_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    struct con *c = con_of(hwnd);

    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        int r, k;

        GetClientRect(hwnd, &rc);
        FillRect(hdc, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
        if (c) {
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, FG);
            for (r = 0; r < ROWS; r++)
                for (k = 0; k < COLS; k++)
                    if (c->cell[r][k] != ' ')
                        TextOut(hdc, k * CW, r * CH + 1, &c->cell[r][k], 1);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_SETFOCUS:
        CreateCaret(hwnd, 0, CW, 2);
        if (c) SetCaretPos(c->cx * CW, c->cy * CH + CH - 3);
        ShowCaret(hwnd);
        return 0;

    case WM_KILLFOCUS:
        DestroyCaret();
        return 0;

    case WM_CHAR:
        if (!c) break;
        if (c->pausing) { c->pausing = 0; return 0; }
        if (wp == '\r') enter(c);
        else if (wp == '\b') {
            if (c->len > 0) {
                c->len--;
                putch(c, '\b');
                c->cell[c->cy][c->cx] = ' ';
            }
        } else if (wp == 27) {
            /* Escape: COMMAND.COM's backslash, and the line starts over
               underneath, the prompt not printed again */
            putch(c, '\\');
            newline(c);
            c->len = 0;
        } else if (wp >= 0x20 && wp < 0x7F) {
            type_char(c, (char)wp);
        }
        if (IsWindow(hwnd)) refresh(c);
        return 0;

    case WM_KEYDOWN:
        if (c && wp == VK_F3) {
            while (c->last[c->len] && c->len < LINE_MAX)
                type_char(c, c->last[c->len]);
            refresh(c);
            return 0;
        }
        break;

    case DP_RUN:
        /*
         * The program the window was opened for, from its own message
         * rather than inside WinExec - so whoever asked has its answer
         * and its window back first, and the program runs from the loop
         * a typed command would have run from.
         */
        if (!c || !c->run_path[0]) return 0;
        {
            int k = slen(c->run_path);

            if (k > 4 && sieq(c->run_path + k - 4, ".BAT"))
                run_batch(c, c->run_path, c->run_path, c->run_args);
            else
                run_exe(c, c->run_path, c->run_args);
            c->run_path[0] = 0;
        }
        if (!IsWindow(hwnd) || c->hwnd != hwnd) return 0;
        if (c->close_after) {
            DestroyWindow(hwnd);
            return 0;
        }
        if (c->cx) newline(c);
        newline(c);
        show_prompt(c);
        refresh(c);
        return 0;

    case WM_DESTROY:
        if (c) c->hwnd = 0;
        kprintf("dos: prompt closed\n");
        return 0;
    }
    return DefWindowProc(hwnd, msg, wp, lp);
}

void dosprompt_init(void)
{
    WNDCLASS wc;

    wc.style         = 0;
    wc.lpfnWndProc   = con_proc;
    wc.cbClsExtra    = 0;
    wc.cbWndExtra    = 0;
    wc.hInstance     = 0;
    wc.hIcon         = IDI_DOS;
    wc.hCursor       = 0;
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszMenuName  = NULL;
    wc.lpszClassName = "DosPrompt";
    RegisterClass(&wc);
}

static struct con *con_open(const char *title, int banner);

void dosprompt_open(void)
{
    con_open("MS-DOS Prompt", 1);
}

/*
 * **A DOS PROGRAM STARTED FROM THE DESKTOP**, which is what 3.1's WinExec
 * did with one: WINOLDAP opened a DOS box titled with the program, ran
 * it, and - _DEFAULT.PIF's "Close Window on Exit" being ticked - closed
 * the box when it ended. So a double click in File Manager, a program
 * item and File - Run all reach a DOS program through here, by way of
 * winexec.c. The program runs from the window's own message, after the
 * caller has its answer.
 */
/* How many prompts are open, which ExitWindowsExec waits on. */
int dosprompt_open_count(void)
{
    int i, n = 0;

    for (i = 0; i < MAX_CON; i++) if (g_con[i].hwnd) n++;
    return n;
}

int dosprompt_run(const char *path, const char *args, const char *dir,
                  const char *title, int close_after)
{
    struct con *c = con_open(title && title[0] ? title : "MS-DOS Prompt", 0);
    char d = dir ? (char)up((unsigned char)dir[0]) : 0;

    if (!c) return -1;
    if (d >= 'A' && d <= 'Z' && dir[1] == ':' && vfs_by_letter(d)) {
        c->drive = d;
        scopy(c->cwd[d - 'A'], dir[2] == '\\' ? dir + 3 : dir + 2, PATH_MAX_);
        rtrim(c->cwd[d - 'A']);
        {
            int k = slen(c->cwd[d - 'A']);
            if (k && c->cwd[d - 'A'][k - 1] == '\\') c->cwd[d - 'A'][k - 1] = 0;
        }
    }
    scopy(c->run_path, path, PATH_MAX_);
    scopy(c->run_args, args ? args : "", LINE_MAX + 1);
    c->close_after = close_after;
    kprintf("dos: running %s%s%s in %c:\\%s%s\n", path, c->run_args[0] ? " " : "",
            c->run_args, c->drive, c->cwd[c->drive - 'A'],
            close_after ? ", closing when it ends" : "");
    PostMessage(c->hwnd, DP_RUN, 0, 0);
    return 0;
}

static struct con *con_open(const char *title, int banner)
{
    struct con *c = NULL;
    RECT wr, cr;
    int i, x, y;

    for (i = 0; i < MAX_CON; i++)
        if (!g_con[i].hwnd) { c = &g_con[i]; break; }
    if (!c) {
        kprintf("dos: all %d prompts are open\n", MAX_CON);
        return NULL;
    }

    for (x = 0; x < (int)sizeof(*c); x++) ((char *)c)[x] = 0;
    cls(c);
    c->drive = vfs_by_letter('C') ? 'C' : 'A';
    for (x = 'A'; x <= 'Z'; x++) c->cwd[x - 'A'][0] = 0;
    env_set(c, "PROMPT", "$P$G");
    {
        /* The Windows directory and its SYSTEM, whichever vfs.c chose. */
        const char *sys = vfs_system_dir();
        char path[40];
        int n = 0, k;

        for (k = 0; sys[k]; k++) path[n++] = sys[k];
        path[n++] = ';';
        for (k = 0; sys[k]; k++) path[n++] = sys[k];
        for (k = 0; "\\SYSTEM"[k]; k++) path[n++] = "\\SYSTEM"[k];
        path[n] = 0;
        env_set(c, "PATH", path);
        env_set(c, "TEMP", sys);
    }
    c->echo = 1;

    x = 24 + 24 * i;
    y = 24 + 24 * i;
    c->hwnd = CreateWindow("DosPrompt", title,
                           WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU
                           | WS_MINIMIZEBOX | WS_VISIBLE,
                           x, y, COLS * CW + 16, ROWS * CH + 40, 0, 0, 0,
                           NULL);
    if (!c->hwnd) return NULL;

    /* the client exactly 80 by 25 cells, whatever the chrome costs */
    GetWindowRect(c->hwnd, &wr);
    GetClientRect(c->hwnd, &cr);
    MoveWindow(c->hwnd, wr.left, wr.top,
               (wr.right - wr.left) + COLS * CW - cr.right,
               (wr.bottom - wr.top) + ROWS * CH - cr.bottom, TRUE);

    if (banner) {
        puts_(c, "\nMullion command interpreter, version 1.0\n");
        puts_(c, " Type HELP for a list of commands, and EXIT to close this "
                 "window.\n\n");
        show_prompt(c);
    }
    SetActiveWindow(c->hwnd);
    SetFocus(c->hwnd);
    refresh(c);
    kprintf("dos: prompt opened\n");
    return c;
}
